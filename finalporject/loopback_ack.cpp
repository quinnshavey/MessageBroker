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

#define XXH_INLINE_ALL
#include "xxhash.h"

#ifdef _WIN32
#include <WinSock2.h>
#include <iphlpapi.h>
#pragma comment(lib, "Iphlpapi.lib")
#include <WS2tcpip.h>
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
bool parse_hash(string_view text, uint32_t& hash)
{
    // the hashed value should be 8 characters long
    if (text.size() != 8) return false;
    // stores the end point of the text
    const char* end = text.data() + text.size();
    const auto result = from_chars(text.data(), end, hash, 16);
    return result.ec == errc{} && result.ptr == end;
}

bool send_all(Socket sock, const char* bytes, int remaining)
{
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

bool recv_exact(Socket sock, char* bytes, int remaining)
{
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
bool approve_worker(Socket worker, const HashSet& allowed)
{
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

bool send_message(Socket sock, string_view message) {
    const uint32_t wire_size = htonl(static_cast<uint32_t>(message.size()));
    return send_all(sock, reinterpret_cast<const char*>(&wire_size), length_size)
        && send_all(sock, message.data(), static_cast<int>(message.size()));
}

bool recv_message(Socket sock, string& message) {
    uint32_t wire_size{};
    auto* length_bytes = reinterpret_cast<char*>(&wire_size);
    if (!recv_exact(sock, length_bytes, 1)) {
        cerr << "Could not read the command.\n";
        return false;
    }

    // A framed length starts with a zero byte under the 64 KiB limit.
    if (length_bytes[0] == 'P') {
        message = "P";
        return true;
    }

    if (!recv_exact(sock, length_bytes + 1, length_size - 1)) {
        cerr << "Incomplete message length.\n";
        return false;
    }

    const uint32_t size = ntohl(wire_size);
    if (size > max_message_bytes) {
        cerr << "Message exceeds 64 KiB.\n";
        return false;
    }

    message.resize(size);
    if (!recv_exact(sock, message.data(), static_cast<int>(size))) {
        cerr << "Incomplete message body.\n";
        return false;
    }
    return true;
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


bool run_broker(Socket listener, const sockaddr* address, int length,
                const HashSet& allowed, const optional<string>& message)
{
    if (::bind(listener, address, length) != 0) return socket_error("bind");
    if (::listen(listener, 1) != 0) return socket_error("listen");

    const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address);
    print_broker_addresses(ipv4->sin_addr);

    cout << "Broker waiting for a worker..." << endl;
    const Socket worker = ::accept(listener, nullptr, nullptr);
    if (worker == invalid_socket) return socket_error("accept");

    const bool acknowledged = approve_worker(worker, allowed)
                       && (message ? send_message(worker, *message) : send_byte(worker, 'P'))
                       && expect_byte(worker, 'A');
    close_socket(worker);
    if (acknowledged) cout << "Broker received A (ACK)\n";
    return acknowledged;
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
    string message;
    if (!recv_message(broker, message)) return false;

    cout << "Worker received " << message.size() << " bytes:\n" << message << "\n";

    if (!send_byte(broker, 'A')) return false;
    cout << "Worker sent A (ACK)\n";
    return true;
}

int main(int argc, char* argv[])
{
    const string_view role = argc >= 2 ? argv[1] : "";
    if (role == "hash" && argc == 3)
    {
		const string_view token = argv[2];
		const auto hash = XXH32(token.data(), token.size(), 0);
		cout << hex << setfill('0') << setw(8) << hash << endl;
        return 0;
    }
    const string_view message_option = role == "broker" && argc >= 4 ? argv[3] : "";
    const bool has_message = message_option == "--message" || message_option == "--file";
    const int first_hash = has_message ? 5 : 3;
    const bool is_broker = role == "broker" && (argc == 2 || argc > first_hash);
    const bool is_worker = role == "worker" && (argc == 3 || argc == 4);
    const bool prompt_for_password = argc < 4;

    if (!is_broker && !is_worker) 
    {
        cerr << "Usage:\n"
             << " loopback_ack hash (string to be hashed)\n"
             << " loopback_ack broker\n"
             << " loopback_ack broker <bind-ip> <hash> [<hash> ...]\n"
             << " loopback_ack broker <bind-ip> --message <text> <hash> [<hash> ...]\n"
             << " loopback_ack broker <bind-ip> --file <path> <hash> [<hash> ...]\n"
             << " loopback_ack worker <broker-ip> [<worker-hash>]\n";
        return 1;
	}

    optional<string> message;
    if (has_message && !load_message(message_option, argv[4], message.emplace())) return 1;

    HashSet allowed;
    uint32_t worker_hash{};

    // In prompt mode, both sides hash the shared password locally.
    if (prompt_for_password)
    {
        cout << "Shared password: " << flush;

        string password;
        // input sanitation
        if (!getline(cin, password) || password.empty()) 
        {
            cerr << "Enter a non-empty shared password.\n";
            return 1;
        }

        // hashes for you
        const uint32_t hash = XXH32(password.data(), password.size(), 0);
        // uses hash in whatever way this role is supposed to
        if (is_broker) 
        {
            allowed.insert(hash);
        } 
        else 
        {
            worker_hash = hash;
        }
    }
    // og password method: run the hash command, and then both broker and worker input that hash
    else 
    {
        for (int i = first_hash; i < argc; i++)
        {
            uint32_t hash{};
            if (!parse_hash(argv[i], hash)) 
            {
                cerr << "Expected exactly eight hexadecimal digits.\n";
                return 1;
            }

            if (is_broker) 
            {
                allowed.insert(hash);
            }
            else 
            {
                worker_hash = hash;
            }
        }
    }

    
    

    sockaddr_in endpoint{}; // declares an address structure for our ipv4 data, which is where we are going to store our address, 
    // so the user doesn't have to find their ip on the same computer running this code.
    
    endpoint.sin_family = AF_INET; // configures that structure to use ipv4 specifically (sockaddr_in can do other things too)
    endpoint.sin_port = htons(50555); // htons turns a 16-bit local byte order into network byte order
    if (is_broker && prompt_for_password) 
    {
    endpoint.sin_addr.s_addr = htonl(INADDR_ANY); // finds our ips
    }
    else if (::inet_pton(AF_INET, argv[2], &endpoint.sin_addr) != 1) 
    {
        cerr << "Expected a numeric IPv4 address.\n";
        return 1;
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
            ok = run_broker(sock, address, length, allowed, message);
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

