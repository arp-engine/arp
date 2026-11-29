#pragma once

#include "script/interpreter/bytecode.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <tracy/Tracy.hpp>

namespace arp::script {

extern thread_local bool vmProfilingEnabled;
extern thread_local std::string_view vmProfilingRootFilter;
extern thread_local unsigned vmProfilingDepth;
inline constexpr std::string_view vmProfileHostPrefix = "ARP host: ";
inline constexpr std::string_view vmProfileAotPrefix = "ARP AOT: ";
const void* prepareVmProfileLocation(const Function& function, bool aot = false) noexcept;
const tracy::SourceLocationData* cachedVmHostProfileLocation(
    const SourcePos& position, std::string_view binding) noexcept;

class VmProfileZone final {
public:
    VmProfileZone(const SourcePos& position, std::string_view name)
    {
        if (!vmProfilingEnabled || !TracyIsConnected
            || (!vmProfilingRootFilter.empty() && vmProfilingDepth == 0))
            return;
        if (const auto* location = cachedVmHostProfileLocation(position, name))
            zone_.emplace(location);
        else
            begin(position, name, vmProfileHostPrefix);
    }

    explicit VmProfileZone(
        const Function& function, std::string_view prefix = {}, const void* aotLocation = nullptr)
    {
        if (!vmProfilingEnabled || !TracyIsConnected)
            return;
        const auto* location = prefix.empty() ? function.profileLocation() : aotLocation;
        const auto* source = function.profileSource();
        if (!source && !location) {
            // Direct VM calls may execute bytecode without a prepared snapshot.
            const auto instruction = std::find_if(function.code.begin(), function.code.end(),
                [](const auto& entry) { return entry.pos.valid(); });
            if (instruction != function.code.end())
                source = &instruction->pos;
        }
        if (!vmProfilingRootFilter.empty() && vmProfilingDepth == 0) {
            if (std::string_view(function.name).find(vmProfilingRootFilter)
                    == std::string_view::npos
                && (!source
                    || std::string_view(source->file).find(vmProfilingRootFilter)
                        == std::string_view::npos))
                return;
        }
        if (location)
            zone_.emplace(static_cast<const tracy::SourceLocationData*>(location));
        else if (source)
            begin(*source, function.name, prefix);
        else
            begin(SourcePos{}, function.name, prefix);
        ++vmProfilingDepth;
        counted_ = true;
    }

    ~VmProfileZone()
    {
        if (counted_)
            --vmProfilingDepth;
    }

private:
    void begin(const SourcePos& position, std::string_view name, std::string_view prefix)
    {
        std::array<char, 512> label;
        if (!prefix.empty()) {
            std::copy(prefix.begin(), prefix.end(), label.begin());
            const auto size = std::min(name.size(), label.size() - prefix.size());
            std::copy_n(name.data(), size, label.data() + prefix.size());
            name = {label.data(), prefix.size() + size};
        }
        constexpr std::string_view unknownFile = "<ARPScript>";
        const std::string_view file =
            position.file.empty() ? unknownFile : std::string_view(position.file);
        zone_.emplace(position.valid() ? position.line : 0,
            file.data(),
            file.size(),
            name.data(),
            name.size(),
            name.data(),
            name.size(),
            0,
            -1,
            true);
    }

    std::optional<tracy::ScopedZone> zone_;
    bool counted_ = false;
};

} // namespace arp::script
