#pragma once

#include "core/memory/cpu_allocator.h"

#include <array>
#include <map>
#include <memory>
#include <memory_resource>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace arp::core::storage {
using Storage = std::shared_ptr<std::pmr::memory_resource>;

// Offline callers borrow the static core resource. An explicit owner is never
// replaced, and allocation failure never selects another resource.
inline Storage cpuStorage(Storage storage = {}) noexcept
{
    return storage ? std::move(storage) : Storage(Storage{}, &defaultCpuMemoryResource());
}

// Explicit, propagating ownership for containers backed by a shared resource. A moved-from or
// empty container still owns its resource. Copies retain the source resource;
// copy assignment preserves the destination. No global/TLS resource switching.
template <class T> class StorageAllocator {
public:
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    using is_always_equal = std::false_type;
    StorageAllocator() noexcept = default;

    StorageAllocator(Storage storage) noexcept : storage_(std::move(storage)) {}

    StorageAllocator(const StorageAllocator&) noexcept = default;

    StorageAllocator(StorageAllocator&& other) noexcept : storage_(other.storage_) {}

    StorageAllocator& operator=(const StorageAllocator&) noexcept = default;

    StorageAllocator& operator=(StorageAllocator&& other) noexcept
    {
        storage_ = other.storage_;
        return *this;
    }

    template <class U>
    StorageAllocator(const StorageAllocator<U>& other) noexcept : storage_(other.storage())
    {}

    T* allocate(std::size_t count)
    {
        if (count > std::size_t(-1) / sizeof(T))
            throw std::bad_array_new_length();
        return static_cast<T*>(resource()->allocate(count * sizeof(T), alignof(T)));
    }

    void deallocate(T* p, std::size_t count) noexcept
    {
        resource()->deallocate(p, count * sizeof(T), alignof(T));
    }

    template <class U, class... Args> void construct(U* p, Args&&... args)
    {
        if constexpr (!std::uses_allocator_v<U, StorageAllocator>)
            ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
        else if constexpr (std::is_constructible_v<U,
                               std::allocator_arg_t,
                               StorageAllocator,
                               Args...>)
            ::new (static_cast<void*>(p)) U(std::allocator_arg, *this, std::forward<Args>(args)...);
        else
            ::new (static_cast<void*>(p)) U(std::forward<Args>(args)..., *this);
    }

    template <class U> void destroy(U* p) noexcept { p->~U(); }

    Storage storage() const noexcept { return storage_; }

    std::pmr::memory_resource* resource() const noexcept
    {
        return storage_ ? storage_.get() : std::pmr::new_delete_resource();
    }

    template <class U> bool operator==(const StorageAllocator<U>& other) const noexcept
    {
        return resource() == other.resource();
    }

    template <class U> bool operator!=(const StorageAllocator<U>& other) const noexcept
    {
        return !(*this == other);
    }

private:
    Storage storage_;
};

template <class T, class Compare = std::less<T>>
using Set = std::set<T, Compare, StorageAllocator<T>>;
template <class T, class Compare = std::less<T>>
using MultiSet = std::multiset<T, Compare, StorageAllocator<T>>;

using String = std::basic_string<char, std::char_traits<char>, StorageAllocator<char>>;

template <class T> using Vector = std::vector<T, StorageAllocator<T>>;
template <class K, class V, class Compare = std::less<K>>
using Map = std::map<K, V, Compare, StorageAllocator<std::pair<const K, V>>>;

template <class K, class V, class Hash = std::hash<K>, class Equal = std::equal_to<K>>
using UnorderedMap = std::unordered_map<K, V, Hash, Equal, StorageAllocator<std::pair<const K, V>>>;

template <class Container, std::size_t N, std::size_t... I>
std::array<Container, N> storageArray(const Storage& storage, std::index_sequence<I...>)
{
    return {{(static_cast<void>(I), Container(typename Container::allocator_type(storage)))...}};
}

template <class Container, std::size_t N>
std::array<Container, N> storageArray(const Storage& storage)
{
    return storageArray<Container, N>(storage, std::make_index_sequence<N>{});
}

template <class T, std::size_t N, std::size_t... I>
std::array<Vector<T>, N> storageVectors(const Storage& storage, std::index_sequence<I...>)
{
    return {{(static_cast<void>(I), Vector<T>(StorageAllocator<T>(storage)))...}};
}

template <class T, std::size_t N> std::array<Vector<T>, N> storageVectors(const Storage& storage)
{
    return storageVectors<T, N>(storage, std::make_index_sequence<N>{});
}

template <class T, class... Args>
std::shared_ptr<T> makeStored(const Storage& storage, Args&&... args)
{
    return core::allocateShared<T>(StorageAllocator<T>{storage}, std::forward<Args>(args)...);
}
} // namespace arp::core::storage
