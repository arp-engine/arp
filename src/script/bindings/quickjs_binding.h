#pragma once

#include "core/memory/cpu_allocator.h"

#include <chrono>
#include <initializer_list>
#include <string_view>

namespace arp::reflection {
class class_info;
class object;
} // namespace arp::reflection

namespace arp::script {

// Owns the QuickJS realm and its reflected export surface on the host thread.
class QuickJsBinding final {
public:
    struct Member {
        std::string_view name;
        bool nullableResult = false;
    };

    struct Type {
        const reflection::class_info* reflection;
        bool engineOwned;
        std::initializer_list<Member> members;
    };

    QuickJsBinding(std::initializer_list<Type> types,
        std::size_t memoryBytes,
        std::chrono::milliseconds executionBudget);
    ~QuickJsBinding();

    QuickJsBinding(const QuickJsBinding&) = delete;
    QuickJsBinding& operator=(const QuickJsBinding&) = delete;

    core::pmr::String declarations() const;
    bool load(std::string_view source, const char* filename);
    bool update(const reflection::object& entity, double dt);
    std::string_view diagnostic() const;

private:
    class Realm;
    core::UniquePtr<Realm> realm_;
};

} // namespace arp::script
