#pragma once

namespace Aurora
{
class AgentServer;

namespace RenderDocWin
{
// Main-thread API. The optional DLL must be loaded before the renderer is created.
bool Initialize(bool requested);
void Attach(AgentServer& server);
void Detach(AgentServer& server);
bool OnHotkey();
void DrawControls();

// Only advanced frames enter this scope. Resource uploads and diagnostic redraws
// don't consume queued frames, even while the simulation is paused.
class Frame
{
public:
    Frame();
    ~Frame();
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    void Finish(bool success);

private:
    bool started_ = false;
};
}
}
