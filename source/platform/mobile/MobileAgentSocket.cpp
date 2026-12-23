#include "MobileAgentSocket.h"

#include "Core/Log.h"

#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace Aurora
{
namespace
{

constexpr std::size_t kMaxRequestBytes = 4u * 1024u * 1024u;
constexpr int kClientTimeoutSeconds = 30;
constexpr std::string_view kTcpPrefix = "tcp:";
constexpr std::string_view kAbstractPrefix = "localabstract:";

void SetCloseOnExec(int fd)
{
    if (fd < 0)
        return;
    const int flags = fcntl(fd, F_GETFD);
    if (flags >= 0)
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

bool SendAll(int fd, const char* data, std::size_t size)
{
    std::size_t sent = 0;
    while (sent < size)
    {
        const ssize_t n = send(fd, data + sent, size - sent, MSG_NOSIGNAL);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool ParsePort(std::string_view text, std::uint16_t& outPort)
{
    if (text.empty())
        return false;
    unsigned int value = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto res = std::from_chars(begin, end, value);
    if (res.ec != std::errc{} || res.ptr != end || value == 0 || value > 65535u)
        return false;
    outPort = static_cast<std::uint16_t>(value);
    return true;
}

} // namespace

MobileAgentSocketServer::~MobileAgentSocketServer()
{
    SignalStop();
    Join();
}

bool MobileAgentSocketServer::Start(const std::string& endpoint, RequestHandler handler)
{
    if (running_.load(std::memory_order_relaxed))
        return false;
    if (endpoint.empty() || !handler)
        return false;

    std::string normalizedEndpoint;
    bool isTcp = false;
    std::uint16_t tcpPort = 0;
    std::string abstractName;

    const std::string_view view(endpoint);
    if (view.size() > kTcpPrefix.size() && view.substr(0, kTcpPrefix.size()) == kTcpPrefix)
    {
        isTcp = true;
        if (!ParsePort(view.substr(kTcpPrefix.size()), tcpPort))
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: invalid tcp endpoint '%s'", endpoint.c_str());
            return false;
        }
        normalizedEndpoint = "tcp:" + std::to_string(tcpPort);
    }
    else
    {
        if (view.size() > kAbstractPrefix.size() &&
            view.substr(0, kAbstractPrefix.size()) == kAbstractPrefix)
        {
            abstractName.assign(view.substr(kAbstractPrefix.size()));
        }
        else
        {
            abstractName = endpoint;
        }

        sockaddr_un tmp{};
        if (abstractName.empty() || abstractName.size() >= sizeof(tmp.sun_path) - 1)
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: invalid abstract socket name '%s'", endpoint.c_str());
            return false;
        }
        normalizedEndpoint = "localabstract:" + abstractName;
    }

    if (pipe(stopPipe_) != 0)
    {
        if (GLog)
            GLog->Error("MobileAgentSocketServer: pipe() failed: %s", std::strerror(errno));
        return false;
    }
    SetCloseOnExec(stopPipe_[0]);
    SetCloseOnExec(stopPipe_[1]);
    fcntl(stopPipe_[0], F_SETFL, O_NONBLOCK);
    fcntl(stopPipe_[1], F_SETFL, O_NONBLOCK);

    if (isTcp)
    {
        listenFd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listenFd_ < 0)
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: socket(AF_INET) failed: %s", std::strerror(errno));
            CloseDescriptors();
            return false;
        }
        SetCloseOnExec(listenFd_);

        const int reuse = 1;
        setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(tcpPort);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // Loopback only; never expose externally

        if (bind(listenFd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: bind('%s') failed: %s",
                            normalizedEndpoint.c_str(), std::strerror(errno));
            CloseDescriptors();
            return false;
        }
    }
    else
    {
        listenFd_ = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listenFd_ < 0)
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: socket(AF_UNIX) failed: %s", std::strerror(errno));
            CloseDescriptors();
            return false;
        }
        SetCloseOnExec(listenFd_);

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        addr.sun_path[0] = '\0'; // Linux/OHOS abstract namespace
        std::memcpy(addr.sun_path + 1, abstractName.data(), abstractName.size());
        const socklen_t addrLen = static_cast<socklen_t>(
            offsetof(sockaddr_un, sun_path) + 1 + abstractName.size());

        if (bind(listenFd_, reinterpret_cast<const sockaddr*>(&addr), addrLen) != 0)
        {
            if (GLog)
                GLog->Error("MobileAgentSocketServer: bind('%s') failed: %s",
                            normalizedEndpoint.c_str(), std::strerror(errno));
            CloseDescriptors();
            return false;
        }
    }

    if (listen(listenFd_, 8) != 0)
    {
        if (GLog)
            GLog->Error("MobileAgentSocketServer: listen('%s') failed: %s",
                        normalizedEndpoint.c_str(), std::strerror(errno));
        CloseDescriptors();
        return false;
    }

    endpoint_ = std::move(normalizedEndpoint);
    handler_ = std::move(handler);
    stopRequested_.store(false, std::memory_order_relaxed);
    running_.store(true, std::memory_order_relaxed);
    serverThread_ = std::thread(&MobileAgentSocketServer::ServerLoop, this);

    if (GLog)
        GLog->Info("MobileAgentSocketServer: listening on %s", endpoint_.c_str());
    return true;
}

void MobileAgentSocketServer::SignalStop()
{
    stopRequested_.store(true, std::memory_order_relaxed);
    if (stopPipe_[1] >= 0)
    {
        const unsigned char byte = 1;
        const ssize_t ignored = write(stopPipe_[1], &byte, 1);
        (void)ignored;
    }
}

void MobileAgentSocketServer::Join()
{
    if (serverThread_.joinable())
    {
        serverThread_.join();
    }
    running_.store(false, std::memory_order_relaxed);
    CloseDescriptors();
    handler_ = nullptr;
}

void MobileAgentSocketServer::CloseDescriptors()
{
    if (listenFd_ >= 0)
    {
        close(listenFd_);
        listenFd_ = -1;
    }
    if (stopPipe_[0] >= 0)
    {
        close(stopPipe_[0]);
        stopPipe_[0] = -1;
    }
    if (stopPipe_[1] >= 0)
    {
        close(stopPipe_[1]);
        stopPipe_[1] = -1;
    }
}

void MobileAgentSocketServer::ServerLoop()
{
    while (!stopRequested_.load(std::memory_order_relaxed))
    {
        struct pollfd fds[2]{};
        fds[0].fd = listenFd_;
        fds[0].events = POLLIN;
        fds[1].fd = stopPipe_[0];
        fds[1].events = POLLIN;

        const int ret = poll(fds, 2, -1);
        if (ret < 0)
        {
            if (errno == EINTR)
                continue;
            if (GLog)
                GLog->Error("MobileAgentSocketServer: poll() failed: %s", std::strerror(errno));
            break;
        }

        if ((fds[1].revents & POLLIN) != 0 || stopRequested_.load(std::memory_order_relaxed))
        {
            break;
        }

        if ((fds[0].revents & POLLIN) != 0)
        {
            const int clientFd = accept(listenFd_, nullptr, nullptr);
            if (clientFd < 0)
            {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                    continue;
                if (stopRequested_.load(std::memory_order_relaxed))
                    break;
                if (GLog)
                    GLog->Warning("MobileAgentSocketServer: accept() failed: %s", std::strerror(errno));
                continue;
            }
            SetCloseOnExec(clientFd);
            HandleClient(clientFd);
            close(clientFd);
        }
    }

    if (GLog)
        GLog->Info("MobileAgentSocketServer: stopped %s", endpoint_.c_str());
}

void MobileAgentSocketServer::HandleClient(int clientFd)
{
    struct timeval tv{};
    tv.tv_sec = kClientTimeoutSeconds;
    tv.tv_usec = 0;
    setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(clientFd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::string requestLine;
    requestLine.reserve(512);
    char buffer[4096];
    bool tooLarge = false;

    for (;;)
    {
        const ssize_t n = recv(clientFd, buffer, sizeof(buffer), 0);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            if (GLog)
                GLog->Warning("MobileAgentSocketServer: recv() failed: %s", std::strerror(errno));
            return;
        }
        if (n == 0)
            break;

        const char* nl = static_cast<const char*>(std::memchr(buffer, '\n', static_cast<std::size_t>(n)));
        const std::size_t appendCount = nl ? static_cast<std::size_t>(nl - buffer) : static_cast<std::size_t>(n);
        if (requestLine.size() + appendCount > kMaxRequestBytes)
        {
            tooLarge = true;
            break;
        }
        requestLine.append(buffer, appendCount);
        if (nl != nullptr)
            break;
    }

    while (!requestLine.empty() && (requestLine.back() == '\r' || requestLine.back() == '\n'))
    {
        requestLine.pop_back();
    }

    std::string response;
    if (tooLarge)
    {
        response = R"({"ok":false,"error":{"code":"request_too_large","message":"Agent request exceeded 4 MiB limit."}})";
    }
    else if (requestLine.empty())
    {
        response = R"({"ok":false,"error":{"code":"empty_request","message":"Received empty request line."}})";
    }
    else if (handler_)
    {
        response = handler_(requestLine);
    }
    else
    {
        response = R"({"ok":false,"error":{"code":"unavailable","message":"Agent request handler is not bound."}})";
    }

    response.push_back('\n');
    SendAll(clientFd, response.data(), response.size());
}

} // namespace Aurora
