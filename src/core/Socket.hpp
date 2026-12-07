#pragma once

// A TCP connection to this machine, for debug adapters that listen on a port (java-debug in JDT LS) rather than
// speak on stdio. Blocking reads, as a Process's are; close() from another thread ends a read that waits.

#include <atomic>
#include <cstddef>
#include <memory>
#include <string_view>

namespace cm {

class TcpConnection {
public:
    /** Connects to 127.0.0.1:[port], trying for up to [timeoutMs]; null if it can't */
    static std::unique_ptr<TcpConnection> connectLocal(int port, int timeoutMs = 5000);
    ~TcpConnection();

    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;

    /** Writes everything; false once the connection is gone */
    bool write(std::string_view data);
    /** Blocks until some data arrives; 0 when the connection ends */
    std::size_t read(char* buffer, std::size_t size);
    /** Ends the connection both ways: a read waiting returns 0 */
    void close();

private:
    TcpConnection() = default;
#ifdef _WIN32
    using Handle = unsigned long long; // SOCKET
#else
    using Handle = int;
#endif
    Handle socket_ = Handle(-1);
    std::atomic<bool> closed_{false};
};

} // namespace cm
