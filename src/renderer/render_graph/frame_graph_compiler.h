#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "core/runtime/work_service.h"
#include "renderer/render_graph/compiled_frame_graph.h"

#include <exception>

namespace arp::render_graph {

class FrameGraph;

class FrameGraphDependencyWorker final {
public:
    explicit FrameGraphDependencyWorker(void (*yield)() noexcept) : yield_(yield) {}

    bool canSuspendOwner() const noexcept { return yield_ != nullptr; }

    template <class TextureWork, class BufferWork>
    void run(TextureWork& textures, BufferWork& buffers)
    {
        using namespace core::runtime;

        struct Job {
            TextureWork& textures;
            std::exception_ptr error;
            WorkStatus result = WorkStatus::Failed;
        } job{textures, {}};

        const auto submitted = worker_.submit({[](void* data) {
                                                   auto& task = *static_cast<Job*>(data);
                                                   try {
                                                       task.textures();
                                                       return WorkStatus::Completed;
                                                   } catch (...) {
                                                       task.error = std::current_exception();
                                                       return WorkStatus::Failed;
                                                   }
                                               },
            &job,
            [](void* data, WorkResult result) {
                static_cast<Job*>(data)->result = result.status;
            },
            &job,
            {}});
        if (!submitted.accepted())
            throw core::DiagnosticError("RG-PARALLEL-DEPENDENCIES-DISPATCH");
        std::exception_ptr ownerError;
        try {
            buffers();
        } catch (...) {
            ownerError = std::current_exception();
        }
        // Neither path can leave the stack job before its terminal callback.
        if (yield_) {
            while (!completions_.dispatch(1u).dispatched)
                yield_();
        } else {
            while (!completions_.waitUntil(
                std::chrono::steady_clock::now() + std::chrono::seconds(1))) {
            }
            completions_.dispatch(1u);
        }
        if (ownerError)
            std::rethrow_exception(ownerError);
        if (job.error)
            std::rethrow_exception(job.error);
        if (job.result != WorkStatus::Completed)
            throw core::DiagnosticError("RG-PARALLEL-DEPENDENCIES-WORKER");
    }

private:
    void (*const yield_)() noexcept;
    core::runtime::CompletionQueue completions_{{1u}};
    core::runtime::WorkService worker_{{&completions_, 1u, 1u, false, true, yield_}};
};

class FrameGraphCompiler {
public:
    CompiledFrameGraph compile(const FrameGraph& graph,
        FrameGraphDependencyWorker* dependencyWorker = nullptr,
        bool* parallelDependenciesUsed = nullptr) const;

private:
    void validateGraph(const FrameGraph& graph) const;
};

} // namespace arp::render_graph
