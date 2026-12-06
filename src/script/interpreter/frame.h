#pragma once

// ArpScript: VM call frame.
//
// Stack-based VM with local variable slots (same hybrid model as goes).
// Each frame owns:
//   - locals: inline scalar/reference slots (params at 0..params-1)
//   - captures: Vector<SharedPtr<ScriptCell>> for closure captures
//   - stack: inline scalar/reference operand slots; Value at ABI boundaries
//
// Capture cells are shared_ptr so multiple closures capturing the same
// outer variable share one cell (upvalue sharing, like goes/Lua).

#include "core/memory/cpu_allocator.h"
#include "core/memory/shared_storage.h"
#include "script/interpreter/bytecode.h"
#include "script/runtime/execution_slot.h"
#include "script/runtime/value.h"

#include <cassert>
#include <vector>

namespace arp::script {

class Vm;

namespace detail {
struct FrameReferenceContract;
}

struct Frame {
private:
    friend class Vm;
    friend struct detail::FrameReferenceContract;
    core::storage::StorageAllocator<std::byte> storage_;
    // Declared first: root metadata outlives every slot during destruction.
    std::shared_ptr<detail::ExecutionReferenceDomain> referenceDomain_;
    detail::ExecutionReferenceDomain* activeReferenceDomain_ = nullptr;

    void enablePrivateReferences(const std::shared_ptr<core::CpuMemoryQuota>* quota)
    {
        assert(!activeReferenceDomain_);
        if ((quota && *quota) || core::currentCpuMemoryQuota())
            return;
        if (!referenceDomain_) {
            try {
                referenceDomain_ = core::storage::makeStored<detail::ExecutionReferenceDomain>(
                    storage_.storage(), quota, storage_.resource());
            } catch (const std::bad_alloc&) {
                return;
            }
        }
        assert(referenceDomain_->empty());
        if (locals.size() == std::numeric_limits<std::size_t>::max()
            || stack.capacity() > std::numeric_limits<std::size_t>::max() - locals.size() - 1)
            return;
        const auto count = locals.size() + stack.capacity() + 1;
        if (referenceDomain_->prepare(count, quota))
            activeReferenceDomain_ = referenceDomain_.get();
    }

    void assignLocalForVm(std::size_t index, ExecutionSlot&& value)
    {
        locals[index].assignForVm(activeReferenceDomain_, std::move(value));
    }

    const Function* publishForMove() noexcept
    {
        for (auto& slot : locals)
            if (slot.kind_ == ExecutionSlot::Kind::Private)
                slot.boxed();
        for (auto& slot : stack)
            if (slot.kind_ == ExecutionSlot::Kind::Private)
                slot.boxed();
        if (returnValue.kind_ == ExecutionSlot::Kind::Private)
            returnValue.boxed();
        activeReferenceDomain_ = nullptr;
        assert(!referenceDomain_ || referenceDomain_->empty());
        return function;
    }

public:
    struct HandlerInfo {
        int handlerPc = 0;
        std::size_t stackDepth = 0;
    };

    const Function* function = nullptr;
    int ip = 0;     // instruction pointer
    int lastIp = 0; // last executed instruction (for traceback)
    ExecutionSlotBuffer locals{storage_.resource()};
    arp::core::pmr::Vector<std::shared_ptr<ScriptCell>> captures{storage_.resource()};
    ExecutionSlotBuffer stack{storage_.resource()};
    // Ephemeral evaluation workspace, not continuation/Value state. A pooled
    // frame retains capacity; copied/adopted frames may start with it empty.
    core::pmr::Vector<int> integerScratch{storage_.resource()};
    core::pmr::Vector<double> floatScratch{storage_.resource()};
    PrivateDictionaryWriteScratch dictionaryScratch{storage_.resource()};
    core::pmr::Vector<Value> hostArgumentScratch{storage_.resource()};
    arp::core::pmr::Vector<HandlerInfo> handlers{storage_.resource()};
    // MakeInstance may need a script constructor's internal return to be
    // replaced by its preallocated receiver. This travels with a suspended
    // constructor frame so resumption and backend adoption preserve it.
    bool replaceReturnValue = false;
    // Most frames never replace their return. Keep that empty state inline;
    // a real receiver/imported override retains its exact Value carrier.
    ExecutionSlot returnValue;

    // Lazy per-slot cell cache: when a local is captured (AddrLocal), the
    // current value is moved into a shared ScriptCell and the slot is
    // replaced with a ScriptPointer to that cell. Subsequent AddrLocal on
    // the same slot reuses the cell so multiple closures share one upvalue.
    // (Go-style upvalue hoisting would migrate the cell into captures; here
    //  we keep it on the stack for simplicity -- the slot holds a Pointer.)

    explicit Frame(core::storage::Storage storage = {})
        : storage_(storage ? std::move(storage)
                           : core::storage::Storage(
                                 core::storage::Storage{}, &core::defaultCpuMemoryResource()))
    {}

    Frame(const Frame& other) : Frame(other, other.storage_.storage()) {}

    Frame(const Frame& other, core::storage::Storage storage) : Frame(std::move(storage))
    {
        function = other.function;
        ip = other.ip;
        lastIp = other.lastIp;
        locals = other.locals;
        captures = other.captures;
        stack = other.stack;
        handlers = other.handlers;
        replaceReturnValue = other.replaceReturnValue;
        returnValue = other.returnValue;
    }

    Frame(Frame&& other) noexcept
        : storage_(other.storage_), function(other.publishForMove()), ip(other.ip),
          lastIp(other.lastIp), locals(std::move(other.locals)),
          captures(std::move(other.captures)), stack(std::move(other.stack)),
          integerScratch(std::move(other.integerScratch)),
          floatScratch(std::move(other.floatScratch)),
          dictionaryScratch(std::move(other.dictionaryScratch)),
          handlers(std::move(other.handlers)), replaceReturnValue(other.replaceReturnValue),
          returnValue(std::move(other.returnValue))
    {}

    Frame& operator=(const Frame& other)
    {
        if (this != &other) {
            Frame candidate(other, storage_.storage());
            *this = std::move(candidate);
        }
        return *this;
    }

    Frame& operator=(Frame&& other) noexcept
    {
        if (this != &other) {
            // PMR assignment cannot propagate its resource. Move the whole
            // frame instead: the old Values retire only after the new owner
            // and all buffers are installed, so release callbacks see live state.
            Frame retired(std::move(*this));
            this->~Frame();
            ::new (static_cast<void*>(this)) Frame(std::move(other));
        }
        return *this;
    }

    explicit Frame(const Function* fn, core::storage::Storage storage = {})
        : Frame(std::move(storage))
    {
        reset(fn);
    }

    void reset(const Function* fn)
    {
        function = fn;
        ip = 0;
        lastIp = 0;
        locals.clear();
        stack.clear();
        captures.clear();
        handlers.clear();
        dictionaryScratch.clear();
        replaceReturnValue = false;
        returnValue = ScriptScalar();
        activeReferenceDomain_ = nullptr;
        assert(!referenceDomain_ || referenceDomain_->empty());
        if (fn) {
            locals.resize(fn->locals);
            stack.reserve(fn->maxStack);
        }
    }

    void push(Value v)
    {
        if (!activeReferenceDomain_) {
            stack.emplace_back(std::move(v));
            return;
        }
        stack.emplace_back();
        stack.back().assignForVm(activeReferenceDomain_, std::move(v));
    }

    void push(const ExecutionSlot& slot)
    {
        if (!activeReferenceDomain_) {
            stack.emplace_back(slot);
            return;
        }
        // slot may point into stack; reserve can relocate it, so pin first.
        ExecutionSlot pending;
        pending.assignForVm(activeReferenceDomain_, slot);
        stack.emplace_back();
        if (pending.kind_ == ExecutionSlot::Kind::Private) {
            stack.back().storage_.reference = pending.storage_.reference;
            stack.back().kind_ = ExecutionSlot::Kind::Private;
            pending.kind_ = ExecutionSlot::Kind::Scalar;
            std::uninitialized_copy_n(&ExecutionSlot::emptyScalar_, 1, &pending.storage_.scalar);
        } else
            stack.back() = std::move(pending);
    }

    void push(ExecutionSlot&& slot)
    {
        if (!activeReferenceDomain_) {
            stack.emplace_back(std::move(slot));
            return;
        }
        ExecutionSlot pending(std::move(slot));
        stack.emplace_back();
        stack.back().assignForVm(activeReferenceDomain_, std::move(pending));
    }

    void push(ScriptScalar scalar) { stack.emplace_back(scalar); }

    // Inspect operands in place. Only a successful scalar semantic operation
    // consumes them; dynamic operators retain the original reference carriers.
    template <bool StackProven = false>
    bool peekScalarPair(ScriptScalar& lhs, ScriptScalar& rhs) const
    {
        if constexpr (StackProven)
            assert(stack.size() >= 2u);
        else if (stack.size() < 2u)
            return false;
        return stack[stack.size() - 2u].scalar(lhs) && stack.back().scalar(rhs);
    }

    // Replace two already-read operands with an independent immutable result.
    // Replacing a boxed slot releases our carrier without mutating its aliases.
    template <bool StackProven = false> void replaceScalarPair(ScriptScalar result)
    {
        if constexpr (StackProven)
            assert(stack.size() >= 2u);
        else {
            assert(stack.size() >= 2u);
            if (stack.size() < 2u)
                return;
        }
        stack[stack.size() - 2u] = result;
        stack.pop_back();
    }

    template <bool StackProven = false> ExecutionSlot popSlot()
    {
        if constexpr (StackProven)
            assert(!stack.empty());
        else if (stack.empty())
            return {};
        auto slot = std::move(stack.back());
        stack.pop_back();
        return slot;
    }

    template <bool StackProven = false> Value pop(const IntegerValueCacheBorrow* cache = nullptr)
    {
        if constexpr (StackProven)
            assert(!stack.empty());
        else if (stack.empty())
            return Value::undefined();
        Value v = cache ? stack.back().takeValue(*cache) : stack.back().takeValue();
        stack.pop_back();
        return v;
    }

    Value& top() { return stack.back().boxed(); }

    const Value& top() const { return stack.back().boxed(); }

    std::size_t stackSize() const { return stack.size(); }

    // Peek at a value below the top (0 = top, 1 = below top, ...).
    Value& peekFromTop(std::size_t depth) { return stack[stack.size() - 1 - depth].boxed(); }
};

// A suspended script function. The Program is owned by the caller of the VM;
// the generator therefore remains valid only while that Program is alive.
struct ScriptGenerator {
private:
    core::storage::StorageAllocator<std::byte> storage_;

public:
    Frame frame;
    const Program* program = nullptr;
    std::shared_ptr<ScriptModuleRetentionLease> retentionLease;
    std::shared_ptr<const Program> programOwner;
    Vm* ownerVm = nullptr;
    std::shared_ptr<Vm> ownerVmOwner;
    std::shared_ptr<void> retainedValueMemory;
    core::pmr::String moduleId{storage_.resource()};
    std::uint32_t moduleVersion = 0;
    // Explicit cross-backend identity token supplied by the owning VM. An
    // Interpreter generator without this token cannot be adopted by a native
    // parent, even when module id/version happen to match.
    core::pmr::String bridgeArtifactIdentity{storage_.resource()};
    int funcIndex = -1;
    std::shared_ptr<Frame> suspendedFrame;
    Value suspendedAwaitable;
    // A backend may inject send()/throw() into a pending awaitable only when
    // the awaitable explicitly exposes the injection contract.  The result
    // is consumed once by resumeGenerator() without polling the awaitable a
    // second time, preserving the no-replay boundary.
    Value suspendedAwaitInjection;
    bool suspendedAwaitInjectionReady = false;
    // Per-frame program ownership for a bounded cross-module Interpreter
    // continuation. The root `program` remains the generator owner; these
    // hints identify the active/caller programs after validated adoption.
    const Program* suspendedFrameProgram = nullptr;
    std::shared_ptr<const Program> suspendedFrameProgramOwner;
    core::pmr::Vector<const Program*> suspendedCallerPrograms{storage_.resource()};
    core::pmr::Vector<std::shared_ptr<const Program>> suspendedCallerProgramOwners{
        storage_.resource()};
    Value yieldedValue;
    // Caller frames are ordered from the immediate caller outward. They are
    // populated when a generator suspends inside an ordinary callee.
    core::pmr::Vector<Frame> suspendedCallers{storage_.resource()};
    core::pmr::Vector<std::uint8_t> suspendedCallerPushResults{storage_.resource()};
    bool resumingSuspendedCallers = false;
    // Bounded yield-from protocol state. The source slot and the last parent
    // Yield PC let send/close forward to a delegated child without guessing a
    // native instruction pointer.
    int delegatedSourceSlot = -1;
    int delegatedYieldPc = -1;
    bool delegatedActive = false;
    int delegatedPendingRangePc = -1;
    // Exact parent Yield continuation for a pending delegated child await.
    // This is derived from the validated bytecode lowering shape.
    int delegatedPendingYieldPc = -1;
    bool delegatedChildPending = false;
    bool done = false;
    bool started = false;

    explicit ScriptGenerator(const Function* fn = nullptr, core::storage::Storage storage = {})
        : storage_(storage ? std::move(storage)
                           : core::storage::Storage(
                                 core::storage::Storage{}, &core::defaultCpuMemoryResource())),
          frame(fn, storage_.storage())
    {}

    ScriptGenerator(ScriptGenerator&&) noexcept = default;

    ScriptGenerator(const ScriptGenerator& other)
        : ScriptGenerator(nullptr, other.storage_.storage())
    {
        frame = other.frame;
        program = other.program;
        retentionLease = other.retentionLease;
        programOwner = other.programOwner;
        ownerVm = other.ownerVm;
        ownerVmOwner = other.ownerVmOwner;
        retainedValueMemory = other.retainedValueMemory;
        moduleId = other.moduleId;
        moduleVersion = other.moduleVersion;
        bridgeArtifactIdentity = other.bridgeArtifactIdentity;
        funcIndex = other.funcIndex;
        suspendedFrame = other.suspendedFrame;
        suspendedAwaitable = other.suspendedAwaitable;
        suspendedAwaitInjection = other.suspendedAwaitInjection;
        suspendedAwaitInjectionReady = other.suspendedAwaitInjectionReady;
        suspendedFrameProgram = other.suspendedFrameProgram;
        suspendedFrameProgramOwner = other.suspendedFrameProgramOwner;
        suspendedCallerPrograms = other.suspendedCallerPrograms;
        suspendedCallerProgramOwners = other.suspendedCallerProgramOwners;
        yieldedValue = other.yieldedValue;
        suspendedCallers = other.suspendedCallers;
        suspendedCallerPushResults = other.suspendedCallerPushResults;
        resumingSuspendedCallers = other.resumingSuspendedCallers;
        delegatedSourceSlot = other.delegatedSourceSlot;
        delegatedYieldPc = other.delegatedYieldPc;
        delegatedActive = other.delegatedActive;
        delegatedPendingRangePc = other.delegatedPendingRangePc;
        delegatedPendingYieldPc = other.delegatedPendingYieldPc;
        delegatedChildPending = other.delegatedChildPending;
        done = other.done;
        started = other.started;
    }

    ScriptGenerator& operator=(const ScriptGenerator& other)
    {
        if (this != &other) {
            ScriptGenerator candidate(other);
            *this = std::move(candidate);
        }
        return *this;
    }

    ScriptGenerator& operator=(ScriptGenerator&& other) noexcept
    {
        if (this != &other) {
            ScriptGenerator retired(std::move(*this));
            this->~ScriptGenerator();
            ::new (static_cast<void*>(this)) ScriptGenerator(std::move(other));
        }
        return *this;
    }
};

} // namespace arp::script
