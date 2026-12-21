#pragma once

// property -- mirrors ae::hybrid/property.h + arp indirect value extensions.
//
// The original property has: type_, hints_, name_, doc_, getter_, setter_.
// arp adds: pointerSetter_, indirectGetter_, indirectSetter_, indirectClass_,
// indirectAllowDerived_, indirectResultOwned_ -- to support pointer/smart-ptr
// properties (indirectValueTraits).

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "reflection/def.h"
#include "reflection/function.h"
#include "reflection/object.h"

#include <cstdint>

namespace arp::reflection {

namespace registration {
template <class C> class class_;
}

class typeinfo;

enum class PropertyHint : std::uint8_t {
    None = 0,
    Editor = 1u << 0,
    Serialize = 1u << 1,
    Runtime = 1u << 2,
};

constexpr PropertyHint operator|(PropertyHint lhs, PropertyHint rhs) noexcept
{
    return static_cast<PropertyHint>(
        static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

enum class ReferenceKind { None, SceneObject, Resource };

struct ReferenceMetadata {
    ReferenceKind kind = ReferenceKind::None;
    core::pmr::String targetType{&core::defaultCpuMemoryResource()};
    bool required = true;
};

class ARP_API property final {
public:
    property(NameView name,
        const typeinfo* type,
        NameView doc,
        const object& getter,
        const object& setter,
        const object& pointerSetter,
        const object& indirectGetter,
        const object& indirectSetter,
        const class_info* indirectClass,
        bool indirectAllowDerived,
        bool indirectResultOwned,
        std::uint8_t hints);
    property(NameView name,
        const typeinfo* type,
        NameView doc,
        const object& getter,
        const object& setter,
        std::uint8_t hints);
    property(NameView name,
        const typeinfo* type,
        NameView doc,
        const object& getter,
        std::uint8_t hints);

    bool is_readonly() const;
    bool can_set_pointer_value() const;
    bool has_indirect_value() const;
    bool indirect_allows_derived() const;
    bool indirect_uses_result_ownership() const;
    object get_value(const object& inst) const;
    object set_value(const object& inst, const object& value) const;
    object set_pointer_value(const object& inst, void* value) const;
    object get_indirect_value(const object& inst) const;
    object set_indirect_value(const object& inst, const object& value) const;
    void set_hints(std::uint8_t value);
    bool check_hints(std::uint8_t value) const;
    const typeinfo* type() const;
    const class_info* indirect_class() const;
    const core::pmr::String& name() const;
    const core::pmr::String& doc() const;

    const ReferenceMetadata& reference() const { return reference_; }

    void setReference(ReferenceKind kind, NameView targetType, bool required = true)
    {
        reference_.kind = kind;
        reference_.targetType.assign(targetType);
        reference_.required = required;
    }

private:
    friend class db;
    friend class class_info;
    template <class C> friend class registration::class_;

    // Only registration of an actual mutable data member may supply this
    // binding. Custom accessors and readonly properties have no direct path.
    core::SharedPtr<const void> floatMember_;
    float* (*floatAddress_)(const object&, const void*) noexcept = nullptr;
    const typeinfo* type_ = nullptr;
    std::uint8_t hints_ = 0;
    core::pmr::String name_{&core::defaultCpuMemoryResource()};
    core::pmr::String doc_{&core::defaultCpuMemoryResource()};
    object getter_;
    object setter_;
    // arp extensions for indirect (pointer/smart-ptr) properties.
    object pointerSetter_;
    object indirectGetter_;
    object indirectSetter_;
    const class_info* indirectClass_ = nullptr;
    bool indirectAllowDerived_ = false;
    bool indirectResultOwned_ = false;
    ReferenceMetadata reference_;
};

} // namespace arp::reflection
