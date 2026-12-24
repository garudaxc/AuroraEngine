#pragma once

#include "tinygltf/json.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

namespace Aurora
{

struct NamedPipeError
{
    std::string code;
    std::string message;
};

using NamedPipeResponse = std::variant<nlohmann::json, NamedPipeError>;

struct NamedPipeOptions
{
    std::wstring name;
    // Called on the application thread with the command and its JSON parameters.
    std::function<NamedPipeResponse(std::string_view, const nlohmann::json&)> handleRequest;
    // Optional raw JSON envelope handler. When set, receives the parsed JSON request object
    // and returns the complete JSON response envelope directly.
    std::function<nlohmann::json(const nlohmann::json&)> handleEnvelope;
};

class NamedPipeServer
{
public:
    // UTF-8 request envelope, excluding the terminating newline.
    static constexpr std::size_t MaxRequestBytes = 4u * 1024u * 1024u;

    explicit NamedPipeServer(const NamedPipeOptions& options);
    ~NamedPipeServer();

    // Returns an empty string on success or a startup error on failure.
    std::string Start();
    // Returns true if a pending request was dispatched.
    bool DispatchPendingRequest();

private:
    class State;
    std::unique_ptr<State> state_;
};

} // namespace Aurora
