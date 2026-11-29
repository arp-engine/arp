#pragma once

#include "platform/window.h"

#include <iterator>

namespace arp::platform {

// The frame owner usually supplies an empty batch backed by the same resource.
// Exchange its reusable storage with the producer, preserving FIFO on append.
inline std::size_t drainWindowEvents(WindowEventBatch& queued, WindowEventBatch& out)
{
    const auto count = queued.windowEvents.size() + queued.inputEvents.size();
    const auto drain = [](auto& source, auto& destination) {
        if (source.empty())
            return;
        if (destination.empty() && source.get_allocator() == destination.get_allocator()) {
            destination.swap(source);
            return;
        }
        destination.insert(destination.end(),
            std::make_move_iterator(source.begin()),
            std::make_move_iterator(source.end()));
        source.clear();
    };
    drain(queued.windowEvents, out.windowEvents);
    drain(queued.inputEvents, out.inputEvents);
    return count;
}

} // namespace arp::platform
