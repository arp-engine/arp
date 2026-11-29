#pragma once

#include "core/memory/cpu_allocator.h"
#include "core/memory/shared_storage.h"
#include "script/runtime/value.h"

#include <memory>

namespace arp::script {

struct ScriptModuleGlobalStorage {
    core::storage::StorageAllocator<std::byte> storage;
    bool initialized = false;
    core::pmr::Vector<Value> values;

    explicit ScriptModuleGlobalStorage(core::storage::Storage memory = {})
        : storage(memory ? std::move(memory)
                         : core::storage::Storage(
                               core::storage::Storage{}, &core::defaultCpuMemoryResource())),
          values(storage.resource())
    {}
};

} // namespace arp::script
