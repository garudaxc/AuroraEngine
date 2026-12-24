#include "NamedPipe.h"

#include <Windows.h>

#include <chrono>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace Aurora
{
namespace
{

using nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr DWORD IoTimeoutMs = 5000;
constexpr DWORD DispatchTimeoutMs = 30000;
constexpr DWORD ShutdownReplyTimeoutMs = 1000;
constexpr DWORD PipeBufferBytes = 64 * 1024;

struct CloseHandleDeleter
{
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};

using Handle = std::unique_ptr<void, CloseHandleDeleter>;

Handle CreateUserPipe(const std::wstring& path, DWORD& error)
{
    HANDLE processToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &processToken))
    {
        error = GetLastError();
        return {};
    }
    const Handle token(processToken);

    DWORD tokenBytes = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &tokenBytes);
    if (tokenBytes == 0)
    {
        error = GetLastError();
        return {};
    }
    std::vector<BYTE> tokenBuffer(tokenBytes);
    if (!GetTokenInformation(token.get(), TokenUser, tokenBuffer.data(), tokenBytes, &tokenBytes))
    {
        error = GetLastError();
        return {};
    }
    const PSID user = reinterpret_cast<const TOKEN_USER*>(tokenBuffer.data())->User.Sid;

    constexpr DWORD aclBytes = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + SECURITY_MAX_SID_SIZE;
    alignas(ACL) BYTE aclBuffer[aclBytes];
    auto* acl = reinterpret_cast<ACL*>(aclBuffer);
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeAcl(acl, aclBytes, ACL_REVISION)
        || !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, user)
        || !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION)
        || !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE))
    {
        error = GetLastError();
        return {};
    }

    SECURITY_ATTRIBUTES security{sizeof(security), &descriptor, FALSE};
    const HANDLE pipe = CreateNamedPipeW(path.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1,
        PipeBufferBytes, PipeBufferBytes, 0, &security);
    if (pipe == INVALID_HANDLE_VALUE)
    {
        error = GetLastError();
        return {};
    }
    return Handle{pipe};
}

bool IsPipeName(std::wstring_view name)
{
    return !name.empty() && name.size() <= 200
        && name.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") == name.npos;
}

std::string EncodeEnvelope(const json& envelope)
{
    return envelope.dump(-1, ' ', false, json::error_handler_t::replace) + '\n';
}

std::string EncodeResponse(const NamedPipeResponse& response)
{
    const auto* error = std::get_if<NamedPipeError>(&response);
    const json envelope = error
        ? json{{"ok", false}, {"error", {{"code", error->code}, {"message", error->message}}}}
        : json{{"ok", true}, {"result", std::get<json>(response)}};
    return EncodeEnvelope(envelope);
}

} // namespace

class NamedPipeServer::State
{
public:
    explicit State(const NamedPipeOptions& options) : options_(options) {}

    ~State()
    {
        if (worker_.joinable())
        {
            // sim.quit posts WM_QUIT while its reply is still in flight. Allow the worker
            // to send it and the reader to close, but never wait indefinitely on a peer.
            WaitForSingleObject(replyDrained_.get(), ShutdownReplyTimeoutMs);
            SetEvent(stopping_.get());
            worker_.join();
        }
    }

    std::string Start()
    {
        if (worker_.joinable())
            return "The named pipe server is already running.";
        if (!IsPipeName(options_.name) || (!options_.handleRequest && !options_.handleEnvelope))
            return "Invalid named pipe name or missing request handler.";

        DWORD windowsError = 0;
        pipe_ = CreateUserPipe(L"\\\\.\\pipe\\" + options_.name, windowsError);
        if (!pipe_)
            return "Could not create the named pipe (Windows error " + std::to_string(windowsError) + ").";
        stopping_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        ioReady_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        replyDrained_.reset(CreateEventW(nullptr, TRUE, TRUE, nullptr));
        if (!stopping_ || !ioReady_ || !replyDrained_)
        {
            pipe_.reset();
            return "Could not create named pipe events.";
        }

        try
        {
            worker_ = std::thread(&State::Serve, this);
        }
        catch (const std::system_error& error)
        {
            pipe_.reset();
            return error.what();
        }
        return {};
    }

    bool DispatchPendingRequest()
    {
        std::shared_ptr<Request> request;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            request = std::exchange(pending_, nullptr);
            if (request)
                ResetEvent(replyDrained_.get());
        }
        if (!request)
            return false;

        if (options_.handleEnvelope)
        {
            json responseEnvelope;
            try
            {
                responseEnvelope = options_.handleEnvelope(request->envelope);
            }
            catch (const std::exception& error)
            {
                responseEnvelope = json{
                    {"ok", false},
                    {"error", {{"code", "handler_error"}, {"message", error.what()}}},
                };
            }
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                request->rawResponse = EncodeEnvelope(responseEnvelope);
            }
            SetEvent(request->ready.get());
            return true;
        }

        NamedPipeResponse response;
        try
        {
            response = options_.handleRequest(request->command, request->params);
        }
        catch (const std::exception& error)
        {
            response = NamedPipeError{"handler_error", error.what()};
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            request->response = std::move(response);
        }
        SetEvent(request->ready.get());
        return true;
    }

private:
    struct Request
    {
        Handle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        std::string command;
        json params;
        json envelope;
        NamedPipeResponse response;
        std::string rawResponse;
    };

    OVERLAPPED BeginIo() const
    {
        ResetEvent(ioReady_.get());
        OVERLAPPED operation{};
        operation.hEvent = ioReady_.get();
        return operation;
    }

    bool AwaitIo(OVERLAPPED& operation, DWORD timeout, DWORD& transferred) const
    {
        const HANDLE events[] = {stopping_.get(), ioReady_.get()};
        if (WaitForMultipleObjects(2, events, FALSE, timeout) == WAIT_OBJECT_0 + 1)
            return GetOverlappedResult(pipe_.get(), &operation, &transferred, FALSE) != FALSE;

        CancelIoEx(pipe_.get(), &operation);
        // The buffer and OVERLAPPED must remain alive until cancellation completes.
        GetOverlappedResult(pipe_.get(), &operation, &transferred, TRUE);
        return false;
    }

    bool Connect() const
    {
        auto operation = BeginIo();
        if (ConnectNamedPipe(pipe_.get(), &operation))
            return true;
        const DWORD error = GetLastError();
        DWORD transferred = 0;
        return error == ERROR_PIPE_CONNECTED
            || (error == ERROR_IO_PENDING && AwaitIo(operation, INFINITE, transferred));
    }

    bool Read(char* buffer, DWORD size, DWORD timeout, DWORD& transferred) const
    {
        auto operation = BeginIo();
        if (ReadFile(pipe_.get(), buffer, size, &transferred, &operation))
            return true;
        return GetLastError() == ERROR_IO_PENDING && AwaitIo(operation, timeout, transferred);
    }

    bool Write(const std::string& response) const
    {
        auto operation = BeginIo();
        const DWORD size = static_cast<DWORD>(response.size());
        DWORD transferred = 0;
        if (!WriteFile(pipe_.get(), response.data(), size, &transferred, &operation)
            && (GetLastError() != ERROR_IO_PENDING || !AwaitIo(operation, IoTimeoutMs, transferred)))
        {
            return false;
        }
        return transferred == size;
    }

    bool ReadRequest(std::string& message, bool& oversized) const
    {
        oversized = false;
        const auto deadline = Clock::now() + std::chrono::milliseconds(IoTimeoutMs);
        char buffer[PipeBufferBytes];
        for (;;)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            DWORD transferred = 0;
            if (remaining.count() <= 0 || !Read(buffer, sizeof(buffer), static_cast<DWORD>(remaining.count()), transferred)
                || transferred == 0)
            {
                return false;
            }
            const std::string_view chunk(buffer, transferred);
            const auto end = chunk.find('\n');
            // Drain an oversized request through its newline so that a synchronous
            // writer can finish and read the error without allocating a 4 MiB sentinel buffer.
            if (!oversized)
            {
                const auto part = chunk.substr(0, end);
                if (part.size() > MaxRequestBytes - message.size())
                {
                    oversized = true;
                    message.clear();
                }
                else
                {
                    message.append(part);
                }
            }
            if (end != chunk.npos)
                break;
        }
        return true;
    }

    std::string HandleRequestEncoded(const std::string& message, bool oversized)
    {
        if (oversized || message.size() > MaxRequestBytes)
            return EncodeResponse(NamedPipeError{"request_too_large", "The request exceeds 4 MiB."});

        auto envelope = json::parse(message, nullptr, false);
        if (!envelope.is_object())
            return EncodeResponse(NamedPipeError{"invalid_request", "Expected a JSON request object."});
        const auto command = envelope.find("command");
        const auto params = envelope.find("params");
        if (command == envelope.end() || !command->is_string() || command->get_ref<const std::string&>().empty()
            || (params != envelope.end() && !params->is_object()))
        {
            return EncodeResponse(NamedPipeError{"invalid_request", "Expected a command string and optional params object."});
        }

        auto request = std::make_shared<Request>();
        if (!request->ready)
            return EncodeResponse(NamedPipeError{"internal_error", "Could not create a request completion event."});
        if (options_.handleEnvelope)
            request->envelope = std::move(envelope);
        else
        {
            request->command = command->get<std::string>();
            request->params = params == envelope.end() ? json::object() : std::move(*params);
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            pending_ = request;
        }

        const HANDLE events[] = {stopping_.get(), request->ready.get()};
        const auto waited = WaitForMultipleObjects(2, events, FALSE, DispatchTimeoutMs);
        const std::lock_guard<std::mutex> lock(mutex_);
        if (waited == WAIT_OBJECT_0 + 1)
            return options_.handleEnvelope ? std::move(request->rawResponse) : EncodeResponse(request->response);
        if (pending_ == request)
            pending_.reset();
        return EncodeResponse(NamedPipeError{"request_timeout", "The application did not complete the request in time."});
    }

    void Serve()
    {
        while (WaitForSingleObject(stopping_.get(), 0) == WAIT_TIMEOUT)
        {
            if (!Connect())
            {
                if (GetLastError() == ERROR_NO_DATA)
                {
                    DisconnectNamedPipe(pipe_.get());
                    continue;
                }
                break;
            }

            std::string message;
            bool oversized = false;
            if (ReadRequest(message, oversized) && Write(HandleRequestEncoded(message, oversized)))
            {
                // Let the client read the reply and close before discarding the pipe buffers.
                char ignored;
                DWORD transferred = 0;
                Read(&ignored, 1, IoTimeoutMs, transferred);
            }
            DisconnectNamedPipe(pipe_.get());
            SetEvent(replyDrained_.get());
        }
    }

    const NamedPipeOptions options_;
    Handle pipe_;
    Handle stopping_;
    Handle ioReady_;
    Handle replyDrained_;
    std::mutex mutex_;
    std::shared_ptr<Request> pending_;
    std::thread worker_;
};

NamedPipeServer::NamedPipeServer(const NamedPipeOptions& options) : state_(std::make_unique<State>(options)) {}
NamedPipeServer::~NamedPipeServer() = default;
std::string NamedPipeServer::Start() { return state_->Start(); }
bool NamedPipeServer::DispatchPendingRequest() { return state_->DispatchPendingRequest(); }

} // namespace Aurora
