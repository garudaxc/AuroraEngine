#pragma once

#include "tinygltf/json.hpp"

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
};

class NamedPipeServer
{
public:
    explicit NamedPipeServer(const NamedPipeOptions& options);
    ~NamedPipeServer();

    // Returns an empty string on success or a startup error on failure.
    std::string Start();
    void DispatchPendingRequest();

private:
    class State;
    std::unique_ptr<State> state_;
};

} // namespace Aurora
