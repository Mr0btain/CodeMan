#include "TerminalSession.hpp"

namespace cm {

TerminalSession::TerminalSession(PtyOptions options, std::size_t scrollback, std::function<void()> onData)
    : screen_(options.rows, options.cols, scrollback), startDir_(options.workingDir), onData_(std::move(onData))
{
    if (options.argv.empty())
        options.argv = Pty::defaultShell();
    pty_ = Pty::start(options, error_);
    if (!pty_) {
        screen_.write("\x1b[31m" + error_ + "\x1b[0m\r\n");
        return;
    }
    screen_.onOutput = [this](std::string_view bytes) {
        if (pty_ && !exited_)
            pty_->write(bytes);
    };
    reader_ = std::thread([this] { readLoop(); });
}

TerminalSession::~TerminalSession()
{
    screen_.onOutput = nullptr;
    if (pty_)
        pty_->terminate();
    if (reader_.joinable())
        reader_.join();
    pty_.reset(); // hangs up, then kills, a program that's still there
}

void TerminalSession::readLoop()
{
    char buffer[16384];
    for (;;) {
        const std::size_t n = pty_->read(buffer, sizeof(buffer));
        if (n == 0)
            break;
        bool first;
        {
            std::lock_guard lock(mutex_);
            first = pending_.empty();
            pending_.append(buffer, n);
        }
        // Once until the UI thread takes it, so a flood of output is one wake-up a frame
        if (first && onData_)
            onData_();
    }
    ended_ = true;
    if (onData_)
        onData_();
}

bool TerminalSession::poll()
{
    std::string bytes;
    {
        std::lock_guard lock(mutex_);
        bytes.swap(pending_);
    }
    const bool any = !bytes.empty();
    screen_.write(bytes);
    if (ended_ && !exited_ && pty_) {
        {
            std::lock_guard lock(mutex_);
            bytes.swap(pending_);
        }
        screen_.write(bytes);
        exitCode_ = pty_->wait();
        exited_ = true;
        screen_.write("\r\n\x1b[2m[Process exited with code " + std::to_string(exitCode_) + "]\x1b[0m");
        return true;
    }
    return any;
}

void TerminalSession::resize(int rows, int cols)
{
    if (rows == screen_.rows() && cols == screen_.cols())
        return;
    screen_.resize(rows, cols);
    if (pty_ && !exited_)
        pty_->resize(rows, cols);
}

std::filesystem::path TerminalSession::currentDirectory() const
{
    if (pty_ && !exited_)
        return pty_->currentDirectory();
    return startDir_;
}

void TerminalSession::send(std::string_view bytes)
{
    if (pty_ && !exited_)
        pty_->write(bytes);
}

} // namespace cm
