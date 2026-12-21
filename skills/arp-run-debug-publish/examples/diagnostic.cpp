#include <cstdio>
#include <string_view>
#include <thread>

// A deliberate debugger stop, never part of a game or normal smoke launch.
[[gnu::noinline]] void diagnosticStop()
{
    __builtin_trap();
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--diagnostic-trap")
        diagnosticStop();
    std::thread task([] {
        std::puts("ARP-RELEASE-READY");
    });
    task.join();
}
