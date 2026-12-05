#include <cstdio>
#include <iostream>
#include <string>
#include <charconv>
#include <cstdint>
#include <iomanip>
#include <string_view>
#include <unordered_set>

#define XXH_INLINE_ALL
#include "xxhash.h"

#ifdef _WIN32
#include <WinSock2.h>
#include <WS2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
void close_socket(Socket sock) { ::closesocket(sock); }
#else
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

bool run_broker(Socket listener, const sockaddr* address, int length, const HashSet& allowed) 
{
    if (::bind(listener, address, length) != 0) return socket_error("bind");
    if (::listen(listener, 1) != 0) return socket_error("listen");

    cout << "Broker waiting for a worker..." << endl;
    const Socket worker = ::accept(listener, nullptr, nullptr);
    if (worker == invalid_socket) return socket_error("accept");

    const bool acknowledged = approve_worker(worker, allowed)
                       && send_byte(worker, 'P')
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
    // handshake happens AFTER connection, otherwise on successful connection, the broker waits for the hash while the worker waits for 'P'.
    const uint32_t wire_hash = htonl(worker_hash); // htonl turns a 32-bit local byte order for an unsigned local int into network byte order
    if (!send_all(broker, reinterpret_cast<const char*>(&wire_hash), hash_size) || !expect_byte(broker, 'Y')) 
    {
        return false;
    }
    if (!expect_byte(broker, 'P')) return false;
    cout << "Worker received P\n";

    if (!send_byte(broker, 'A')) return false;
    cout << "Worker sent A (ACK)\n";
    return true;
}

int main(int argc, char* argv[])
{
    const string_view role = argc >= 2 ? argv[1] : ""; // extracts the command in terminal for our role, storing an empty string if nothing was passed
    if (role == "hash" && argc == 3) // hashes if asked to hash instead of being given a role in terminal usage
    {
		const string_view token = argv[2];
		const auto hash = XXH32(token.data(), token.size(), 0);
		cout << hex << setfill('0') << setw(8) << hash << endl;
        return 0;
    }
    const bool is_broker = role == "broker" && (argc == 2 || argc >= 4);
    const bool is_worker = role == "worker" && (argc == 3 || argc == 4);
    const bool prompt_for_password = argc < 4;

    if (!is_broker && !is_worker) 
    {
        cerr << "Usage:\n"
             << " loopback_ack hash (string to be hashed)\n"
             << " loopback_ack broker <ip-to-be-bound> <hash> [<other-hashs>...]\n"
             << " loopback_ack worker <broker-ip> <worker-hash>\n";
        return 1;
	}

    HashSet allowed;
    uint32_t worker_hash{};

    // easy password method: put in a text password, and have broker and worker hash that password in the background
    if (prompt_for_password)
    {
        cout << "Shared password: " << flush;

        string password;
        // input sanitation
        if (!getline(cin, password) || password.empty()) 
        {
            cerr << "Enter a non-empty shared password.\n";
            // try again, user!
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
        for (int i = 3; i < argc; i++) 
        {
            uint32_t hash{};
            if (!parse_hash(argv[i], hash)) 
            {
                cerr << "Expected exactly eight hexadecimals and DID NOT receive that amount. try again chud\n";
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
            ok = run_broker(sock, address, length, allowed);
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

