#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdint>
#include <windows.h>

namespace arp::player {

// An explicitly inherited pair, unique to one Editor child process.
class WindowsSession final {
public:
    WindowsSession() = default;

    WindowsSession(std::uintptr_t ready, std::uintptr_t stop)
        : ready_(reinterpret_cast<HANDLE>(ready)), stop_(reinterpret_cast<HANDLE>(stop))
    {}

    bool ready() const { return !ready_ || SetEvent(ready_) != FALSE; }

    bool stopping() const { return stop_ && WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0; }

    bool valid() const
    {
        DWORD flags = 0;
        return ready_ && stop_ && ready_ != stop_ && GetHandleInformation(ready_, &flags)
            && GetHandleInformation(stop_, &flags);
    }

private:
    HANDLE ready_ = nullptr, stop_ = nullptr;
};

} // namespace arp::player
