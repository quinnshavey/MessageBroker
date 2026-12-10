# Message Broker (Pub-Sub)

This program connects from terminal to terminal on the same computer, and computer to computer, as well as across operating systems. Then, one broker/control computer sends (publishes) out a message to all the different worker computers connected (subscribed). The worker computers also need to send back an acknowledgement message or signal to the control computer that they received the message. The broker can have multiple workers connected to it at the same time, giving out messages to all of them. The broker can send messages from text files or from the command line arguments.

# Authors
- Quinn Shavey
- Christian Hains

# Features
- Simple hashing for passwords, so that only certain computers can connect, granted they provide a proper hash.
- Makes connection locally, or remotely through Tailscale, with robust handshake/acknoledgement system.
- Cross-Platform
- Terminal-typed messages or files can determine the content being sent.

# Requirements
- Operating System: Windows, macOS, or Linux.

- Compiler: A C++17-compatible or newer compiler (GCC, Clang, or MSVC), with support for std::from_chars.

- Windows Libraries: Winsock2 (Ws2_32.lib) and IP Helper (Iphlpapi.lib). Not required on macOS or Linux.

- Network: An IPv4 network connection between the broker and worker computers, or a loopback connection for testing on a single computer.

- Port: TCP port 50555 must be available on the broker and accessible to workers.

# Installation

1. Either download from github, or clone:

```bash
git clone https://github.com/quinnshavey/MessageBroker.git
```

2. Use cd to get to the folder

```bash
cd MessageBroker
```

```bash
cd finalporject
```

3. Build using c++17, either in terminal, or in a program like Visual Studio Code.

#### MacOS:
```bash
g++ -std=c++17 loopback_ack.cpp -o loopback_ack
```

#### Windows:
```bash
g++ -std=c++17 loopback_ack.cpp -o loopback_ack.exe -lws2_32 -liphlpapi
```


# Usage

## 1. Use cd to get the folder

```bash
cd MessageBroker
```

```bash
cd finalporject
```

## 2. Run it, which will give you instructions for usage

#### MacOS:
```bash
./loopback_ack
```

#### Windows:
```bash
.\loopback_ack.exe
```

### Example

On broker:
```bash
./loopback_ack broker --workers 3 --message "hi"
```

```python
Shared password: password

Worker IPv4: 10.251.110.99
Worker IPv4: 100.124.149.84

Broker waiting for 3 worker(s)...

Approved worker number 1
Approved worker number 2
Approved worker number 3

Worker 1 acknowledged message 1
Worker 2 acknowledged message 1
Worker 3 acknowledged message 1
```

On worker(s):
```python
.\finalporject.exe worker 10.251.110.99
```

```bash
Shared password: password

Worker received message 1:
hi
```

## How It Works

```mermaid
flowchart TD
    A[Broker]
    A[Broker] -- MacOS --> X(Password that is hashed in backend) --> C[MacOS's worker that input the same password]
    A[Broker] -- Windows --> Y(Password that is hashed in backend) --> D[Windows' worker that input the same password]
    A[Broker] -- Linux --> Z(Password that is hashed in backend) --> E[Linux's worker that input the same password]
```
## Operating System Concepts

The main concept that we used was sockets. This was used so that our program could work, requiring one terminal on one computer to connect to another terminal on a separate computer or the same computer. Sockets allow a defined connection to happen, being continuous until the connection is killed, either by the program, user, or network. We also used synchronization, as all of the computers and terminals using the program have to be synchronized to each other for the program to work well. If one computer is behind, then it cannot receive the message or signal, which is why synchronization is important. I/O and I/O blocking is also used, since there are block and accept commands used, to either wait for a command and get it, or block other incoming ones.

## Known Limitations
- You have to run the program on all the computers every time you send a message, since it does not stay open after it receives acknoledgement for successful message sending and receival.
- There is a cooldown of about 30 seconds before the network allows you to run the program on it's port after a previous run.

## Future Improvements
- Make it so that it stays open on all the computers after finishing a message.
- Fix the network cooldown if possible, but this won't be as important if the first improvement is implemented.

## References

- [xxHash](https://github.com/Cyan4973/xxHash)
  - Used for password hashing through the XXH32 function.

- [C++ Standard Library](https://en.cppreference.com/w/cpp)
  - Used for standard data structures, file I/O, string manipulation,
    argument parsing, and acknowledgment timeout calculations.

- [Microsoft Winsock2](https://learn.microsoft.com/en-us/windows/win32/winsock/windows-sockets-start-page-2)
  - Used for TCP socket communication on Windows.

- [Microsoft IP Helper](https://learn.microsoft.com/en-us/windows/win32/iphlp/ip-helper-start-page)
  - Used for automatic IPv4 address discovery on Windows.

- [POSIX Socket API](https://man7.org/linux/man-pages/man7/socket.7.html)
  - Used for TCP socket communication on macOS and Linux.

- [POSIX poll()](https://man7.org/linux/man-pages/man2/poll.2.html)
  - Used for monitoring sockets and handling acknowledgment timeouts.

- [getifaddrs()](https://man7.org/linux/man-pages/man3/getifaddrs.3.html)
  - Used for automatic IPv4 address discovery on macOS and Linux.