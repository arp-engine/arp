#pragma once

#include "core/memory/cpu_allocator.h"
#include "script/runtime/value.h"

#include <memory>

namespace arp::script {

struct ScriptModuleGlobalStorage {
    core::pmr::Vector<Value> values{&core::defaultCpuMemoryResource()};
};

} // namespace arp::script
