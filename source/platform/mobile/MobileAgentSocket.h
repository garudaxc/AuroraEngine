#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace Aurora
{

// Shared POSIX stream socket server for Android and HarmonyOS.
// Supported endpoint formats:
//   - "tcp:<port>"            -> AF_INET bound strictly to 127.0.0.1:<port>
//   - "localabstract:<name>"  -> AF_UNIX Linux abstract namespace socket
//   - "<name>"                -> shorthand for "localabstract:<name>"
class MobileAgentSocketServer
{
public:
    using RequestHandler = std::function<std::string(const std::string& requestLine)>;

    MobileAgentSocketServer() = default;
    ~MobileAgentSocketServer();

    MobileAgentSocketServer(const MobileAgentSocketServer&) = delete;
    MobileAgentSocketServer& operator=(const MobileAgentSocketServer&) = delete;

    bool Start(const std::string& endpoint, RequestHandler handler);
    // Two-phase shutdown to avoid deadlocking with worker-thread teardown.
    void SignalStop();
    void Join();

    bool IsRunning() const { return running_.load(std::memory_order_relaxed); }
    const std::string& Endpoint() const { return endpoint_; }

private:
    void ServerLoop();
    void HandleClient(int clientFd);
    void CloseDescriptors();

    std::string endpoint_;
    RequestHandler handler_;
    int listenFd_ = -1;
    int stopPipe_[2] = {-1, -1};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> running_{false};
    std::thread serverThread_;
};

} // namespace Aurora
