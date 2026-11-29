#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/frontend/command/render_pass_sections.h"
#include "rhi/gpu_commands.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <variant>

namespace arp::rhi {

// CPU recording for an ordered, single-subpass direct-draw section. The caller
// keeps bound resources alive and immutable from recording through replay. Scalar
// values are copied. Native validation and resource custody happen on replay.
class PortableRenderPassCommands final : public rhi::RenderPassEncoder {
    using Result = rhi::CommandValidationResult;

    struct Pipeline {
        const rhi::RenderPipeline* pipeline;
    };

    struct Viewport {
        rhi::ViewportState viewport;
    };

    struct Scissor {
        rhi::ScissorState scissor;
    };

    struct Vertex {
        std::uint32_t slot;
        const rhi::GpuBuffer* buffer;
        std::uint64_t offset;
    };

    struct Index {
        const rhi::GpuBuffer* buffer;
        rhi::IndexFormat format;
        std::uint64_t offset;
    };

    struct IndexedDraw {
        std::uint32_t count, instances, firstIndex;
        std::int32_t vertexOffset;
        std::uint32_t firstInstance;
    };

    struct Draw {
        std::uint32_t count, instances, firstVertex, firstInstance;
    };

    struct Descriptors {
        std::uint32_t slot, count;
        std::size_t firstOffset;
        const rhi::DescriptorSet* set;
    };

    struct Constants {
        rhi::ShaderStage stages;
        std::uint32_t offset, size;
        std::size_t firstByte;
    };

    using Command = std::variant<Pipeline,
        Viewport,
        Scissor,
        Vertex,
        Index,
        IndexedDraw,
        Draw,
        Descriptors,
        Constants>;

public:
    explicit PortableRenderPassCommands(std::uint32_t capacity) : capacity_(capacity) {}

    void clear()
    {
        commands_.clear();
        constants_.clear();
        offsets_.clear();
        rejected_ = {};
    }

    rhi::Status status() const
    {
        return rejected_.empty() ? rhi::Status::success() : rhi::Status::failure(rejected_);
    }

    rhi::Status replay(rhi::RenderPassEncoder& pass) const
    {
        if (const auto recorded = status(); !recorded)
            return recorded;
        for (const auto& entry : commands_) {
            const auto result = std::visit(
                [&](const auto& command) -> Result {
                    using T = std::decay_t<decltype(command)>;
                    if constexpr (std::is_same_v<T, Pipeline>)
                        return pass.setPipeline(*command.pipeline);
                    else if constexpr (std::is_same_v<T, Viewport>)
                        return pass.setViewport(command.viewport);
                    else if constexpr (std::is_same_v<T, Scissor>)
                        return pass.setScissor(command.scissor);
                    else if constexpr (std::is_same_v<T, Vertex>)
                        return pass.bindVertexBuffer(command.slot, *command.buffer, command.offset);
                    else if constexpr (std::is_same_v<T, Index>)
                        return pass.bindIndexBuffer(
                            *command.buffer, command.format, command.offset);
                    else if constexpr (std::is_same_v<T, IndexedDraw>)
                        return pass.drawIndexed(command.count,
                            command.instances,
                            command.firstIndex,
                            command.vertexOffset,
                            command.firstInstance);
                    else if constexpr (std::is_same_v<T, Draw>)
                        return pass.draw(command.count,
                            command.instances,
                            command.firstVertex,
                            command.firstInstance);
                    else if constexpr (std::is_same_v<T, Descriptors>)
                        return pass.bindDescriptorSet(command.slot,
                            *command.set,
                            command.count ? offsets_.data() + command.firstOffset : nullptr,
                            command.count);
                    else
                        return pass.pushConstants(command.stages,
                            command.offset,
                            command.size,
                            constants_.data() + command.firstByte);
                },
                entry);
            if (!result)
                return result.status();
        }
        return rhi::Status::success();
    }

    Result setPipeline(const rhi::RenderPipeline& pipeline) override
    {
        return append(Pipeline{&pipeline});
    }

    Result setViewport(const rhi::ViewportState& viewport) override
    {
        return append(Viewport{viewport});
    }

    Result setScissor(const rhi::ScissorState& scissor) override
    {
        return append(Scissor{scissor});
    }

    Result bindVertexBuffer(
        std::uint32_t slot, const rhi::GpuBuffer& buffer, std::uint64_t offset) override
    {
        return append(Vertex{slot, &buffer, offset});
    }

    Result bindIndexBuffer(
        const rhi::GpuBuffer& buffer, rhi::IndexFormat format, std::uint64_t offset) override
    {
        return append(Index{&buffer, format, offset});
    }

    Result drawIndexed(std::uint32_t count,
        std::uint32_t instances,
        std::uint32_t firstIndex,
        std::int32_t vertexOffset,
        std::uint32_t firstInstance) override
    {
        return append(IndexedDraw{count, instances, firstIndex, vertexOffset, firstInstance});
    }

    Result draw(std::uint32_t count,
        std::uint32_t instances,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        return append(Draw{count, instances, firstVertex, firstInstance});
    }

    Result bindDescriptorSet(std::uint32_t slot,
        const rhi::DescriptorSet& descriptors,
        const std::uint32_t* offsets,
        std::uint32_t count) override
    {
        constexpr std::uint32_t maxDynamicOffsets = 16;
        if (count > maxDynamicOffsets || (count && !offsets))
            return reject("RHI-PORTABLE-SECTION-DYNAMIC-OFFSETS");
        if (full())
            return exhausted();
        const auto first = offsets_.size();
        if (count)
            offsets_.insert(offsets_.end(), offsets, offsets + count);
        return append(Descriptors{slot, count, first, &descriptors});
    }

    Result pushConstants(rhi::ShaderStage stages,
        std::uint32_t offset,
        std::uint32_t size,
        const void* data) override
    {
        if (size > rhi::kL2AtomicPushConstantLimitBytes || !size || !data)
            return reject("RHI-PORTABLE-SECTION-PUSH-CONSTANTS");
        if (full())
            return exhausted();
        const auto* bytes = static_cast<const std::byte*>(data);
        const auto first = constants_.size();
        constants_.insert(constants_.end(), bytes, bytes + size);
        return append(Constants{stages, offset, size, first});
    }

    Result bindDescriptorTable(std::uint32_t, const rhi::DescriptorTable&) override
    {
        return unsupported();
    }

    Result executeSecondary(const rhi::SecondaryCommandBuffer&) override { return unsupported(); }

    Result executeRenderBundle(const rhi::RenderBundle&) override { return unsupported(); }

    Result drawIndexedIndirect(
        const rhi::GpuBuffer&, std::uint64_t, std::uint32_t, std::uint32_t) override
    {
        return unsupported();
    }

    Result drawIndexedIndirectCount(const rhi::GpuBuffer&,
        std::uint64_t,
        const rhi::GpuBuffer&,
        std::uint64_t,
        std::uint32_t,
        std::uint32_t) override
    {
        return unsupported();
    }

    Result writeTimestamp(const rhi::QueryPool&, std::uint32_t) override { return unsupported(); }

    Result nextSubpass() override { return unsupported(); }

    std::uint32_t currentSubpassIndex() const override { return 0; }

    Result end() override { return unsupported(); }

private:
    Result unsupported() { return reject("RHI-PORTABLE-SECTION-COMMAND"); }

    bool full() const { return commands_.size() >= capacity_; }

    Result exhausted() { return reject("RHI-PORTABLE-SECTION-CAPACITY"); }

    Result reject(std::string_view id)
    {
        if (rejected_.empty())
            rejected_ = id;
        return Result::failure(id, static_cast<std::uint32_t>(commands_.size()));
    }

    Result append(Command command)
    {
        if (full())
            return exhausted();
        commands_.push_back(command);
        return Result::recorded(static_cast<std::uint32_t>(commands_.size()));
    }

    std::uint32_t capacity_;
    std::string_view rejected_;
    core::pmr::Vector<Command> commands_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::byte> constants_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint32_t> offsets_{&core::defaultCpuMemoryResource()};
};

// Explicit CPU section lowering. The pass and its resource/state journals are
// touched by the owner only, after all section producers have joined.
class PortableRenderPassSections final : public RenderPassSections {
    enum class State { Empty, Recording, Sealed, Failed };

    struct Section {
        std::optional<PortableRenderPassCommands> commands;
        std::atomic<State> state{State::Empty};
    };

public:
    static bool validBudget(const RenderPassSectionBudget& budget) noexcept
    {
        return budget.count > 0 && budget.count <= RenderPassSectionBudget::maxSections
            && budget.commandsPerSection > 0;
    }

    PortableRenderPassSections(RenderPassEncoder& target, const RenderPassSectionBudget& budget)
        : target_(target), count_(budget.count)
    {
        for (std::uint32_t index = 0; index < count_; ++index)
            sections_[index].commands.emplace(budget.commandsPerSection);
    }

    Status recordSection(std::uint32_t index, Record callback, void* data) override
    {
        if (index >= count_ || !callback)
            return Status::failure("RHI-PORTABLE-SECTION-INDEX");
        auto& section = sections_[index];
        auto initial = State::Empty;
        if (!section.state.compare_exchange_strong(initial, State::Recording))
            return Status::failure("RHI-PORTABLE-SECTION-ALREADY-STARTED");
        try {
            callback(*section.commands, data);
            const auto status = section.commands->status();
            section.state.store(status ? State::Sealed : State::Failed);
            return status;
        } catch (...) {
            section.state.store(State::Failed);
            throw;
        }
    }

    Status executeSections() override
    {
        if (consumed_)
            return Status::failure("RHI-PORTABLE-SECTIONS-ALREADY-CONSUMED");
        for (std::uint32_t index = 0; index < count_; ++index)
            if (sections_[index].state.load() != State::Sealed)
                return Status::failure("RHI-PORTABLE-SECTIONS-NOT-SEALED");
        consumed_ = true;
        for (std::uint32_t index = 0; index < count_; ++index)
            if (const auto status = sections_[index].commands->replay(target_); !status)
                return status;
        completed_ = true;
        return Status::success();
    }

    bool completed() const noexcept { return completed_; }

private:
    RenderPassEncoder& target_;
    std::uint32_t count_;
    std::array<Section, RenderPassSectionBudget::maxSections> sections_{};
    bool consumed_ = false;
    bool completed_ = false;
};

} // namespace arp::rhi
