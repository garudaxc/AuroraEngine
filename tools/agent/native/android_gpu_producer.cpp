// Android shell helper for one Perfetto session. The public AGI launcher
// (google/agi cmd/launch_producer/main.cpp) identifies the vendor ABI as
// void start(). Only this process owns the library and the lifetime timer.
#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

namespace {
void* WaitForStop(void* interval) {
    pollfd input{STDIN_FILENO, POLLIN, 0};
    const int result = poll(&input, 1, *static_cast<int*>(interval));
    // Exit the whole helper on parent EOF, stop byte, poll error or timeout,
    // even when dlopen/start blocks or creates native threads.
    _exit(result > 0 ? 0 : 124);
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    char* end = nullptr;
    const long seconds = strtol(argv[1], &end, 10);
    if (*end || seconds < 1 || seconds > 660) return 2;
    int timeoutMs = static_cast<int>(seconds) * 1000;
    pthread_t monitor;
    if (pthread_create(&monitor, nullptr, WaitForStop, &timeoutMs) != 0) return 3;

    void* module = dlopen("/vendor/lib64/libgpudataproducer.so", RTLD_NOW | RTLD_GLOBAL);
    if (!module) {
        fprintf(stderr, "Cannot load vendor GPU producer: %s\n", dlerror());
        return 4;
    }
    using Start = void (*)();
    const auto start = reinterpret_cast<Start>(dlsym(module, "start"));
    if (!start) {
        fprintf(stderr, "Missing GPU producer entry point: %s\n", dlerror());
        return 5;
    }
    fprintf(stderr, "Starting vendor GPU producer\n");
    start();
    // Some implementations return after spawning their worker. Keep the
    // library loaded only until the same stop condition as a blocking start.
    pthread_join(monitor, nullptr);
    return 0;
}
