#include <cstddef>
#include <cstdio>
#include <iostream>
#include <string>
#include <fstream>
#include <charconv>
#include <cstdint>
#include <iomanip>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <array>
#include <chrono>
#include <cstring>
#include <vector>

#define XXH_INLINE_ALL
#include "xxhash.h"

#ifdef _WIN32
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <iphlpapi.h>
#pragma comment(lib, "Iphlpapi.lib")
#pragma comment(lib, "Ws2_32.lib")
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
void close_socket(Socket sock) { ::closesocket(sock); }
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <poll.h>

using Socket = int;
constexpr Socket invalid_socket = -1;
void close_socket(Socket sock) { ::close(sock); }
#endif

using namespace std;

bool socket_error(const char* operation) {
#ifdef _WIN32
	const int code = ::WSAGetLastError();
	cerr << operation << " failed, (winsock error " << code << ")\n";
#else
	perror(operation);
#endif
	return false;
}

bool send_byte(Socket sock, char byte) {
    const auto count = ::send(sock, &byte, 1, 0);
    if (count < 0) return socket_error("send");
    return count == 1;
}

bool expect_byte(Socket sock, char expected) {
    char byte = '\0';
    const auto count = ::recv(sock, &byte, 1, 0);
    if (count < 0) return socket_error("recv");
    if (count == 0) {
        cerr << "Peer closed socket before sending expected byte.\n";
        return false;
    }
    if (byte != expected) {
        cerr << "Expected byte is " << expected << ", received " << byte << "\n";
        return false;
    }
    return true;
}

using HashSet = std::unordered_set<uint32_t>;
constexpr int hash_size = sizeof(uint32_t);

// string view is a read_only string view that doesn't copy values
bool parse_hash(string_view text, uint32_t& hash) {
    // the hashed value should be 8 characters long
    if (text.size() != 8) return false;
    // stores the end point of the text
    const char* end = text.data() + text.size();
    const auto result = from_chars(text.data(), end, hash, 16);
    return result.ec == errc{} && result.ptr == end;
}

bool send_all(Socket sock, const char* bytes, int remaining) {
    while (remaining > 0)
    {
        const auto sent = send(sock, bytes, remaining, 0);
        if (sent < 0) return socket_error("send"); // report that there was an erroring sending
        if (sent == 0) return false; // send_all is done with nothing sent
        bytes += sent;
        remaining -= static_cast<int>(sent);
    }
    return true;
}

bool recv_exact(Socket sock, char* bytes, int remaining) {
    while (remaining > 0)
    {
        const auto received = recv(sock, bytes, remaining, 0);
        if (received < 0) return socket_error("recv"); // report that there was an erroring receiving
        if (received == 0) return false; // recv_exact is done with nothing received
        bytes += received;
        remaining -= static_cast<int>(received);
    }
    return true;
}

constexpr uint32_t max_message_bytes = 64 * 1024;
constexpr int length_size = sizeof(uint32_t);
constexpr string_view resend_suffix = " (RESEND)"; // message to add to the end of existing messages when they are resent, so we can see that the original attempt failed.

bool load_message(string_view mode, const char* value, string& message) {
    if (mode == "--message") {
        message = value;
    } else if (mode == "--file") {
        ifstream input(value, ios::binary);
        if (!input) {
            cerr << "Cannot open message file: " << value << endl;
            return false;
        }

        message.resize(max_message_bytes + 1);
        input.read(message.data(), static_cast<streamsize>(message.size()));
        if (input.bad() || (input.fail() && !input.eof())) {
            cerr << "Cannot read message file: " << value << endl;
            return false;
        }
        message.resize(static_cast<size_t>(input.gcount()));
    } else {
        cerr << "Use --message or --file.\n";
        return false;
    }

    if (message.size() > max_message_bytes) {
        cerr << "Message exceeds 64 KiB.\n";
        return false;
    }

    return true;
}

// approved workmen are not ashamed:
bool approve_worker(Socket worker, const HashSet& allowed) {
    uint32_t wire_hash{};
    // reinterpret_cast changes how the compiler interprets an expression
    if (!recv_exact(worker, reinterpret_cast<char*>(&wire_hash), hash_size))
    {
        cerr << "Could not read the full worker hash.\n";
        return false;
    }

    if (allowed.count(ntohl(wire_hash)) == 0)
    {
        send_byte(worker, 'N');
        cerr << "Worker hash rejected.\n";
        return false;
    }

    return send_byte(worker, 'Y');
}
bool send_id(Socket sock, uint32_t id) // system for sending IDs that identify messages, so if a message doesn't send to one of the workers, it doesn't resend to EVERYONE
{
    const uint32_t wire_id = htonl(id);
    return send_all(sock, reinterpret_cast<const char*>(&wire_id), sizeof(wire_id));
}

bool recv_id(Socket sock, uint32_t& id) // system for receiving IDs that identify messages, so if a message doesn't send to one of the workers, it doesn't resend to EVERYONE
{
    uint32_t wire_id{};
    if (!recv_exact(sock, reinterpret_cast<char*>(&wire_id), sizeof(wire_id))) // if you didnt' receive what you were supposed to
    {
        return false;
    }
    id = ntohl(wire_id);
    return true;
}
bool send_message(Socket sock, string_view message) {
    const uint32_t wire_size = htonl(static_cast<uint32_t>(message.size()));
    return send_all(sock, reinterpret_cast<const char*>(&wire_size), length_size)
        && send_all(sock, message.data(), static_cast<int>(message.size()));
}

bool recv_message(Socket sock, string& message) 
{
    uint32_t wire_size{};
    if (!recv_exact(sock, reinterpret_cast<char*>(&wire_size), length_size)) 
    {
        return false;
    }

    const uint32_t size = ntohl(wire_size);
    if (size > max_message_bytes + resend_suffix.size()) 
    {
        cerr << "Message frame is too big. bigback message.\n";
        return false;
    }

    message.resize(size);
    return recv_exact(sock, message.data(), static_cast<int>(size));
}

bool send_frame(Socket sock, uint32_t id, string_view payload) // combines ID sending and Message sending into one function
{
    return send_id(sock, id) && send_message(sock, payload);
}

void print_broker_addresses(const in_addr& bound_ip) {
    bool printed = false;

    const auto print_ip = [&](const in_addr& ip) {
        char text[INET_ADDRSTRLEN]{};
        if (::inet_ntop(AF_INET, &ip, text, sizeof(text))) {
            cout << "Worker IPv4: " << text << "\n";
            printed = true;
        }
    };

    if (bound_ip.s_addr != htonl(INADDR_ANY)) {
        print_ip(bound_ip);
        return;
    }

#ifdef _WIN32
    PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
    if (::GetUnicastIpAddressTable(AF_INET, &table) == NO_ERROR) {
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto& row = table->Table[i];
            const auto& ip = row.Address.Ipv4.sin_addr;
            if (row.DadState == IpDadStatePreferred && (ntohl(ip.s_addr) >> 24) != 127) {
                print_ip(ip);
            }
        }
        ::FreeMibTable(table);
    }
#else
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) == 0) {
        for (auto* iface = interfaces; iface; iface = iface->ifa_next) {
            if (iface->ifa_addr && iface->ifa_addr->sa_family == AF_INET && (iface->ifa_flags & IFF_UP) && !(iface->ifa_flags & IFF_LOOPBACK)) {
                const auto* address = reinterpret_cast<const sockaddr_in*>(iface->ifa_addr);
                print_ip(address->sin_addr);
            }
        }
        ::freeifaddrs(interfaces);
    }
#endif
    
    if (!printed) {
        cout << "No LAN IPv4 address found. For a same-computer test, use 127.0.0.1\n";
    }
}

enum class AckResult { received, timed_out, failed }; // class for handling results of ack pings

AckResult wait_for_ack(Socket worker, uint32_t id,
                       array<char, 1 + sizeof(uint32_t)>& ack, size_t& used)
{
    const auto deadline = chrono::steady_clock::now() + chrono::seconds(2); // makes sure that one worker doesn't hold up the program too long, by having a deadline

    for (;;) {
        const auto remaining = chrono::ceil<chrono::milliseconds>( // count down the deadline
            deadline - chrono::steady_clock::now()).count();
        if (remaining <= 0) return AckResult::timed_out; // enforce the deadline

#ifdef _WIN32
        WSAPOLLFD readable{worker, POLLRDNORM, 0};
        const int ready = ::WSAPoll(&readable, 1, static_cast<int>(remaining));
#else
        pollfd readable{worker, POLLIN, 0};
        const int ready = ::poll(&readable, 1, static_cast<int>(remaining));
#endif

        if (ready == 0) return AckResult::timed_out;
        if (ready < 0) {
            socket_error("poll");
            return AckResult::failed;
        }

        const auto count = ::recv(worker, ack.data() + used,
                                  static_cast<int>(ack.size() - used), 0);
        if (count <= 0) return AckResult::failed;

        used += static_cast<size_t>(count);
        if (used < ack.size()) continue;

        uint32_t wire_id{};
        memcpy(&wire_id, ack.data() + 1, sizeof(wire_id));
        const uint32_t ack_id = ntohl(wire_id);

        if (ack[0] != 'A' || ack_id == 0 || ack_id > id) {
            return AckResult::failed;
        }

        used = 0;
        if (ack_id == id) return AckResult::received;

        // An ACK for an earlier message can still be in the stream methinks
    }
}

bool deliver_to_workers(const vector<Socket>& workers, uint32_t id,
                        string_view payload)
{
    if (payload.size() > max_message_bytes) {
        cerr << "Message exceeds 64 KiB.\n";
        return false;
    }

    for (size_t i = 0; i < workers.size(); ++i) // catcher of failed message send attempts
    { 
        if (!send_frame(workers[i], id, payload)) {
            cerr << "Could not send to worker " << i + 1 << ".\n";
            return false;
        }
    }

    constexpr int max_retries = 15;
    for (size_t i = 0; i < workers.size(); ++i)
    {
        const Socket worker = workers[i];
        array<char, 1 + sizeof(uint32_t)> ack{};
        size_t used = 0;
        auto result = wait_for_ack(worker, id, ack, used);

        for (int retry = 0; result == AckResult::timed_out && retry < max_retries; ++retry) // retry until you have hit max retries
        {
            string retry_payload(payload);
            retry_payload += resend_suffix; // add the signifying " (RESEND)" string defined earlier

            cout << "Resending message " << id << " to worker " << i + 1 << endl;

            if (!send_frame(worker, id, retry_payload)) 
            {
                result = AckResult::failed;
                break;
            }

            result = wait_for_ack(worker, id, ack, used);
        }

        if (result != AckResult::received) // if we didn't receive an acknoledgement, say so
        {
            cerr << "Worker " << i + 1 << " did not acknowledge message " << id << endl;
            return false;
        }

        // nothing went wrong! we got acknoledgement, so say so:
        cout << "Worker " << i + 1 << " acknowledged message " << id << endl;
    }

    return true;
}

bool run_broker(Socket listener, const sockaddr* address, int length, const HashSet& allowed, const optional<string>& message, int worker_count, bool read_stdin) {
    if (::bind(listener, address, length) != 0) return socket_error("bind");
    if (::listen(listener, 1) != 0) return socket_error("listen");

    const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address);
    print_broker_addresses(ipv4->sin_addr);

    vector<Socket> workers;
    cout << "Broker waiting for " << worker_count << " worker(s)..." << endl;

    bool ok = true;

    while (workers.size() < static_cast<size_t>(worker_count)) {
        const Socket worker = ::accept(listener, nullptr, nullptr);

        if (worker == invalid_socket)  {
            ok = socket_error("accept");
            break;
        }

        if (!approve_worker(worker, allowed)) {
            close_socket(worker);
            continue;
        }

        workers.push_back(worker);
        cout << "Approved worker number " << workers.size() << endl;

    }
    
    uint32_t id = 1;
    
    if (ok && (message || !read_stdin)) {
        const string_view first_message = message ? string_view(*message) : "P";
        ok = deliver_to_workers(workers, id++, first_message);
    }


    string line;

    if (ok && read_stdin) {
        cout << "Enter one message per line, End input to quit." << endl;
    }

    while (ok && read_stdin && getline(cin, line)) {
        if (id == 0) {
            cerr << "Ran out of message IDs\n";
            ok = false;
            break;
        }
        ok = deliver_to_workers(workers, id++, line);
    }

    if (read_stdin && cin.bad()) ok = false;

    bool finished = ok;

    for (const Socket worker : workers) {
        if (ok && !send_frame(worker, 0, "")) {
            cerr << "Could not finish worker session\n";
            finished = false;
        }
        close_socket(worker);
    }

    return finished;
}

bool run_worker(Socket broker, const sockaddr* address, int length, uint32_t worker_hash) {
    if (connect(broker, address, length) != 0) 
    {
    return socket_error("connect");
    }
    // Offer the hash before waiting for the broker to send a command.
    const uint32_t wire_hash = htonl(worker_hash); // htonl turns a 32-bit local byte order for an unsigned local int into network byte order
    if (!send_all(broker, reinterpret_cast<const char*>(&wire_hash), hash_size) || !expect_byte(broker, 'Y')) 
    {
        return false;
    }

    uint32_t last_processed_id = 0;

    for (;;)
    {
        uint32_t id{};
        string message;

        if (!recv_id(broker, id) || !recv_message(broker, message)) // if we didn't get a message, failure
        {
            return false;
        }

        if (id == 0) // if the id isn't appended with it, the message is empty
        {
            return message.empty();
        }

        if (id > last_processed_id) // if we are moving in the positive id direction, it's not a resend.
        {
            cout << "Worker received message " << id << ":" << endl << message << endl;
            last_processed_id = id; // keep moving
        }
        else // everything is normal
        {
            cout << "Worker received message " << id << " again (RESEND)" << endl;
        }

        if (!send_byte(broker, 'A') || !send_id(broker, id))
        {
            return false;
        }
    }

}

int main(int argc, char* argv[]) {
    const string_view role = argc >= 2 ? argv[1] : "";
    if (role == "hash" && argc == 3)
    {
		const string_view token = argv[2];
		const auto hash = XXH32(token.data(), token.size(), 0);
		cout << hex << setfill('0') << setw(8) << hash << endl;
        return 0;
    }
    const bool is_broker = role == "broker";
    const bool is_worker = role == "worker";

    const auto usage = [] // essentially a help command for usage of the program, output when things aren't used correctly
    {
        cerr << "Usage:\n"
             << " loopback_ack hash <text>\n"
             << " loopback_ack broker [password] [--bind-ip <ipv4>]\n"
             << "     [--message <text> | --file <path>] [--hash <hex> ...]\n"
             << " loopback_ack worker <broker-ip> [password | --hash <hex>]\n";
        return 1;
    };

    if (!is_broker && (!is_worker || argc < 3)) return usage(); // if used incorrectly, show them how to use it
 
    // the worker's first argument is the broker IP
    // the broker only gets an IP if you specify --bind-ip, otherwise it just works on all open ports, which are printed so the worker is able to be set up through one of those ports
    const char* ip = is_worker ? argv[2] : nullptr; // if its a worker, use the ip passed to it for ip, otherwise null
    int next = is_worker ? 3 : 2; // keep working through arguments of terminal command, next on 3 if its a worker, or 2 if its not

    HashSet allowed;
    uint32_t worker_hash{};
    bool has_password = false;
    optional<string> message;
    int worker_count = 1;
    bool read_stdin = false;

    const auto set_hash = [&](uint32_t hash)
    {
        //assign hashes appropriately based on role
        if (is_broker)
        {
            allowed.insert(hash);
        }
        else
        {
            worker_hash = hash;
        }
        has_password = true;
    };

    if (next < argc && string_view(argv[next]).substr(0,2) != "--") //processes command
    {
        const string_view password = argv[next++];
        if (password.empty())
        {
            cerr << "Empty a non-empty shared password.\n";
            return 1;
        }
        set_hash(XXH32(password.data(), password.size(), 0));
    }

    while (next < argc)
    {
        const string_view option = argv[next++];
        if (is_broker && option == "--stdin") {
            read_stdin = true;
            continue;
        }
        if (next == argc) return usage();
        const char* value = argv[next++];

        if (is_broker && option == "--workers") {
            const string_view count = value;
            const char* end = count.data() + count.size();
            const auto parsed = from_chars(count.data(), end, worker_count);

            if (parsed.ec != errc{} ||| parsed.ptr != end || worker_count < 1) {
                cerr << "--workers flag requires a positive integer chud\n";
                return 1;
            }
        }
        else if (is_broker && option == "--bind-ip" && ip == nullptr)
        {
            ip = value; // set ip before it's too late if it doesn't have the ip it should
        }
        else if (is_broker && !message && (option == "--message" || option == "--file")) // if there's no message, but we are trying to send something
        {
            if (!load_message(option, value, message.emplace())) return 1; // and there is no message to load, try again
        }
        else if (option == "--hash" && (is_broker || !has_password))
        {
            uint32_t hash{};
            if (!parse_hash(value, hash))
            {
                cerr << "Expected exactly eight hexademical deigits. lock in\n";
                return 1;
            }
            set_hash(hash);
        }
        else
        {
            return usage();
        }
    }
    
    sockaddr_in endpoint{}; // declares an address structure for our ipv4 data, which is where we are going to store our address, 
    // so the user doesn't have to find their ip on the same computer running this code.
    endpoint.sin_family = AF_INET; // configures that structure to use ipv4 specifically (sockaddr_in can do other things too)
    endpoint.sin_port = htons(50555); // htons turns a 16-bit local byte order into network byte order
    endpoint.sin_addr.s_addr = htonl(INADDR_ANY);

    if (ip != nullptr && ::inet_pton(AF_INET, ip, &endpoint.sin_addr) != 1)
    {
        cerr << "Expected a numeric IPv4 address.\n";
        return 1;
    }

    if (!has_password)
    {
        cout << "Shared password: " << flush;
        string password;
        if (!getline(cin, password) || password.empty())
        {
            cerr << "Enter a non-empty shared password.\n";
            return 1;
        }
        set_hash(XXH32(password.data(), password.size(), 0));
    }


#ifdef _WIN32
    WSADATA data{};
    const int status = WSAStartup(MAKEWORD(2, 2), &data);
    if (status != 0) {
        cerr << "WSAStartup failed with error code " << status << "\n";
        return 1;
    }
#else
    signal(SIGPIPE, SIG_IGN);
#endif

    

    const auto* address = reinterpret_cast<const sockaddr*>(&endpoint);
    const int length = static_cast<int>(sizeof(endpoint));

    bool ok = false;
    const Socket sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == invalid_socket) {
        socket_error("socket");
    }
    else {
        if (role == "broker") {
            ok = run_broker(sock, address, length, allowed, message, worker_count, read_stdin);
        } else {
            ok = run_worker(sock, address, length, worker_hash);
        }
        close_socket(sock);
    }
#ifdef _WIN32
    ::WSACleanup();
#endif
    return ok ? 0 : 1;
}