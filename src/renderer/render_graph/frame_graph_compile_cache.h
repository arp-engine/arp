#pragma once

#include "core/memory/cpu_allocator.h"

namespace arp::rhi {
class GpuDevice;
}

namespace arp::render_graph {
class FrameGraph;
class CompiledFrameGraph;
class FrameGraphDependencyWorker;

// FrameGraphCompilationCache/1. CPU metadata memoization for exact flat,
// ordinary graph recipes on one live device. No callback, submission token,
// native resource or completion authority is retained. Non-cacheable graphs
// use the unchanged compiler and all execution checks remain mandatory.
class ARP_API FrameGraphCompileCache final {
public:
    // A cooperative caller may suspend the owner until an event-loop turn.
    // It must resume this call without reentering or mutating the graph/cache.
    using DependencyWorkerYield = void (*)() noexcept;

    explicit FrameGraphCompileCache(rhi::GpuDevice& device, std::size_t maxEntries);
    FrameGraphCompileCache(
        rhi::GpuDevice& device, std::size_t maxEntries, bool parallelDependencies);
    FrameGraphCompileCache(rhi::GpuDevice& device,
        std::size_t maxEntries,
        bool parallelDependencies,
        DependencyWorkerYield yield);
    ~FrameGraphCompileCache();
    FrameGraphCompileCache(const FrameGraphCompileCache&) = delete;
    FrameGraphCompileCache& operator=(const FrameGraphCompileCache&) = delete;
    core::SharedPtr<const CompiledFrameGraph> compile(FrameGraph& graph);

    std::uint64_t hits() const { return hits_; }

    std::uint64_t misses() const { return misses_; }

    std::uint64_t uncached() const { return uncached_; }

    std::uint64_t parallelDependencyCompiles() const { return parallelDependencyCompiles_; }

    std::size_t entryCount() const { return entries_.size(); }

    void clear();

private:
    struct Entry {
        core::pmr::Vector<std::uint8_t> key{&core::defaultCpuMemoryResource()};
        core::SharedPtr<const CompiledFrameGraph> compiled;
        std::uint64_t touched = 0;
    };

    bool makeKey(const FrameGraph& graph);
    rhi::GpuDevice& device_;
    std::size_t capacity_ = 0;
    std::uint64_t clock_ = 0, hits_ = 0, misses_ = 0, uncached_ = 0;
    core::pmr::Vector<std::uint8_t> key_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Entry> entries_{&core::defaultCpuMemoryResource()};
    core::UniquePtr<FrameGraphDependencyWorker> dependencyWorker_;
    std::uint64_t parallelDependencyCompiles_ = 0;
};
} // namespace arp::render_graph
