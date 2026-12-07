#include "Socket.hpp"

#include <chrono>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace cm {

namespace {

#ifdef _WIN32
bool startWinsock()
{
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started;
}
using SocketHandle = SOCKET;
const SocketHandle none = INVALID_SOCKET;
void closeHandle(SocketHandle s) { closesocket(s); }
#else
using SocketHandle = int;
const SocketHandle none = -1;
void closeHandle(SocketHandle s) { ::close(s); }
#endif

} // namespace

std::unique_ptr<TcpConnection> TcpConnection::connectLocal(int port, int timeoutMs)
{
#ifdef _WIN32
    if (!startWinsock())
        return nullptr;
#endif
    if (port <= 0 || port > 65535)
        return nullptr;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const SocketHandle s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == none)
            return nullptr;
        if (::connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0) {
            // Small messages go at once
            int on = 1;
            ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
            std::unique_ptr<TcpConnection> connection(new TcpConnection());
            connection->socket_ = Handle(s);
            return connection;
        }
        closeHandle(s);
        // The server may not be listening yet
        if (std::chrono::steady_clock::now() >= deadline)
            return nullptr;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

TcpConnection::~TcpConnection()
{
    close();
    if (SocketHandle(socket_) != none)
        closeHandle(SocketHandle(socket_));
}

bool TcpConnection::write(std::string_view data)
{
    const SocketHandle s = SocketHandle(socket_);
    while (!data.empty()) {
        if (s == none || closed_)
            return false;
#ifdef _WIN32
        const int sent = ::send(s, data.data(), int(std::min<std::size_t>(data.size(), 1 << 20)), 0);
#else
        const ssize_t sent = ::send(s, data.data(), data.size(), MSG_NOSIGNAL);
#endif
        if (sent <= 0)
            return false;
        data.remove_prefix(std::size_t(sent));
    }
    return true;
}

std::size_t TcpConnection::read(char* buffer, std::size_t size)
{
    const SocketHandle s = SocketHandle(socket_);
    if (s == none)
        return 0;
#ifdef _WIN32
    const int got = ::recv(s, buffer, int(size), 0);
#else
    const ssize_t got = ::recv(s, buffer, size, 0);
#endif
    return got > 0 ? std::size_t(got) : 0;
}

void TcpConnection::close()
{
    // Shut down only: a read on another thread returns 0, and the handle stays valid until the destructor
    if (closed_.exchange(true) || SocketHandle(socket_) == none)
        return;
#ifdef _WIN32
    ::shutdown(SocketHandle(socket_), SD_BOTH);
#else
    ::shutdown(SocketHandle(socket_), SHUT_RDWR);
#endif
}

} // namespace cm
