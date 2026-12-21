// ArpScript VM unit tests (Phase 1).
//
// These tests build hand-authored bytecode Programs and exercise the VM
// execution loop: scalar arithmetic, control flow, function calls,
// closures, list/dict construction and access.
//
// Test style follows the repo convention (tests/unit/poisson_scatter_tests.cpp):
// self-contained main() + require() helpers, no third-party framework.

#include "core/memory/cpu_allocator.h"
#include "reflection/reflection.h"
#include "script/interpreter/bytecode.h"
#include "script/interpreter/eval.h"
#include "script/interpreter/vm_profiling.h"
#include "script/plugin/plugin_registrar.h"
#include "script/runtime/module_registry.h"
#include "script/runtime/semantic_runtime.h"
#include "script/runtime/value.h"
#include "tests/script_interpreter_test_fixture.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace arp::script;

namespace {

void addDelegationSite(Function& function,
    int sourcePc,
    int initPc,
    int rangePc,
    int branchPc,
    int loadPc,
    int yieldPc,
    int backEdgePc,
    int exitPc)
{
    function.delegationSites.push_back(DelegationSiteMetadata{
        sourcePc, initPc, rangePc, branchPc, loadPc, yieldPc, backEdgePc, exitPc, 0, 1, 2});
}

struct ReflectedScalar {
    int value = 0;
};

struct ReflectedConstructible {
    explicit ReflectedConstructible(int initial) : value(initial) {}

    int value = 0;
};

struct StoreReleaseProbe {
    int* releases;
    arp::reflection::instance* receiver;

    StoreReleaseProbe(int& count, arp::reflection::instance& target)
        : releases(&count), receiver(&target)
    {}

    StoreReleaseProbe(const StoreReleaseProbe&) = default;

    StoreReleaseProbe(StoreReleaseProbe&& other) noexcept
        : releases(std::exchange(other.releases, nullptr)), receiver(other.receiver)
    {}

    ~StoreReleaseProbe()
    {
        if (releases)
            receiver->__setitem__("release_marker", Value{++*releases});
    }
};

void registerReflectedScalar()
{
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    arp::reflection::registration::class_<ReflectedScalar>("ScriptVmReflectedScalar")
        .method("__add__",
            [](const ReflectedScalar& lhs, const ReflectedScalar& rhs) {
                return ReflectedScalar{lhs.value + rhs.value + 1000};
            })
        .method("__eq__",
            [](const ReflectedScalar& lhs, const ReflectedScalar& rhs) {
                return lhs.value == rhs.value;
            })
        .method("__lt__",
            [](const ReflectedScalar& lhs, const ReflectedScalar& rhs) {
                return lhs.value < rhs.value;
            })
        .method("__int__",
            [](const ReflectedScalar& value) {
                return value.value + 2000;
            })
        .method("__float__",
            [](const ReflectedScalar& value) {
                return static_cast<double>(value.value + 3000);
            })
        .method("__bool__",
            [](const ReflectedScalar& value) {
                return value.value != 0;
            })
        .method("__str__", [](const ReflectedScalar& value) {
            return arp::core::toPmrString(std::to_string(value.value + 4000));
        });
}

void registerReflectedConstructible()
{
    static bool registered = false;
    if (registered)
        return;
    registered = true;
    arp::reflection::registration::class_<ReflectedConstructible>("ScriptVmReflectedConstructible")
        .construct<int>()
        .property("value", &ReflectedConstructible::value);
}

int g_failures = 0;

void require(bool cond, const char* label)
{
    if (!cond) {
        std::printf("FAIL: %s\n", label);
        ++g_failures;
    }
}

void testFunctionIndexBorrowedLookup()
{
    namespace core = arp::core;
    static constexpr char binaryName[] = "namespace_longer_than_inline_storage\0suffix";
    constexpr std::string_view names[]{"",
        "a",
        "a.prefix",
        "z.last",
        "namespace_longer_than_inline_storage",
        {binaryName, sizeof(binaryName) - 1},
        "\x80.high"};
    Program program;
    core::pmr::Map<core::pmr::String, int> reference{&core::defaultCpuMemoryResource()};
    for (int i = 6; i >= 0; --i) {
        core::pmr::String key(names[i], &core::defaultCpuMemoryResource());
        program.funcIndex.emplace(key, i);
        program.functionIdIndex.emplace(key, i);
        reference.emplace(key, i);
    }
    const auto fingerprint = computeInterpreterBytecodeFingerprint(program);
    const std::string foreignName(names[4]);
    const std::string_view boundedName(binaryName, names[4].size());
    const auto before = core::defaultCpuAllocator().stats();
    {
        // Catch accidental PMR temporary keys as well as allocations through core.
        struct RestoreDefaultResource {
            std::pmr::memory_resource* previous =
                std::pmr::set_default_resource(std::pmr::null_memory_resource());

            ~RestoreDefaultResource() { std::pmr::set_default_resource(previous); }
        } restore;

        for (auto* index : {&program.funcIndex, &program.functionIdIndex}) {
            const auto& readonly = *index;
            auto old = reference.begin();
            for (const auto& [key, value] : readonly) {
                require(old != reference.end() && old->first == key && old->second == value,
                    "borrowed lookup retains legacy owned-key ordering");
                ++old;
            }
            for (int repeat = 0; repeat < 1000; ++repeat) {
                for (int i = 0; i < 7; ++i) {
                    const auto found = readonly.find(names[i]);
                    const auto range = index->equal_range(names[i]);
                    const auto lower = index->lower_bound(names[i]);
                    require(found != readonly.end() && found->second == i
                            && index->count(names[i]) == 1 && range.first != index->end()
                            && range.first->second == i && lower != index->end()
                            && lower->second == i,
                        "borrowed function lookup preserves exact length and index");
                }
                const auto foreign = readonly.find(foreignName);
                const auto bounded = readonly.find(boundedName);
                const auto terminated = readonly.find(binaryName);
                require(
                    readonly.find("missing_function_longer_than_inline_storage") == readonly.end()
                        && foreign != readonly.end() && foreign->second == 4
                        && bounded != readonly.end() && bounded->second == 4
                        && terminated != readonly.end() && terminated->second == 4,
                    "lookup accepts foreign strings, bounded views, and C strings");
            }
        }
    }
    const auto after = core::defaultCpuAllocator().stats();
    require(after.allocationCount == before.allocationCount,
        "function-name and stable-ID lookup allocate no core memory");
    require(computeInterpreterBytecodeFingerprint(program) == fingerprint,
        "borrowed lookups do not mutate fingerprinted program data");

    auto compiled =
        test::buildInterpreter("def first_function_with_long_name() -> int:\n    return 1\n"
                               "def second_function_with_long_name() -> int:\n    return 2\n",
            "function-index.arp",
            "function-index");
    require(compiled.ok(), "function index identity fixture compiles");
    if (!compiled.ok())
        return;
    ValidatedInterpreterProgram snapshot;
    require(ValidatedInterpreterProgram::create(compiled.program, snapshot).ok(),
        "transparent function indices survive validated snapshot copying");
    for (int stableId = 0; stableId < 2; ++stableId) {
        auto corrupt = compiled.program;
        auto& index = stableId ? corrupt.functionIdIndex : corrupt.funcIndex;
        auto first = index.begin();
        auto second = std::next(first);
        std::swap(first->second, second->second);
        corrupt.bytecodeFingerprint = computeInterpreterBytecodeFingerprint(corrupt);
        ValidatedInterpreterProgram rejected;
        require(!ValidatedInterpreterProgram::create(corrupt, rejected).ok(),
            "recomputed fingerprint cannot authorize a name or ID mapped to another function");
    }
    std::printf("PASSED: testFunctionIndexBorrowedLookup (zero allocation; exact identity)\n");
}

void requireInt(const Value& v, int expected, const char* label)
{
    int actual = 0;
    if (!tryGetInt(v, actual)) {
        std::printf("FAIL: %s (not an int: type=%d)\n", label, static_cast<int>(v.type()));
        ++g_failures;
        return;
    }
    if (actual != expected) {
        std::printf("FAIL: %s (got %d, want %d)\n", label, actual, expected);
        ++g_failures;
    }
}

void requireBool(const Value& v, bool expected, const char* label)
{
    bool actual = false;
    if (!tryGetBool(v, actual)) {
        std::printf("FAIL: %s (not a bool)\n", label);
        ++g_failures;
        return;
    }
    if (actual != expected) {
        std::printf("FAIL: %s (got %d, want %d)\n", label, actual, expected);
        ++g_failures;
    }
}

void testMakeInstanceUsesReflectedConstructor()
{
    registerReflectedConstructible();

    Program program;
    Function fn("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 41);
    fn.code.emplace_back(Opcode::MakeInstance,
        0,
        1,
        0,
        arp::core::pmr::String(
            "ScriptVmReflectedConstructible", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::LoadField,
        0,
        0,
        0,
        arp::core::pmr::String("value", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::Return, 1);
    program.functions.push_back(std::move(fn));
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "MakeInstance reflected constructor ok");
    requireInt(result.value, 41, "MakeInstance uses reflected __new__/__init__");
}

void testScriptInstanceMethodsReleaseWithoutReferenceCycle()
{
    registerScriptObjectReflection();

    constexpr const char* className = "ScriptVmLifetimeCounter";
    constexpr const char* fieldName = "value";
    constexpr const char* methodName = "getValue";
    auto* cls = arp::reflection::db::instance().find_class(className);
    if (cls == nullptr) {
        cls = arp::reflection::db::instance().register_class(
            className, arp::reflection::instance_t, 0, 0, nullptr);
    }
    require(cls != nullptr, "lifetime class registration");

    Program program;
    program.classSchemas[arp::core::pmr::String(className, &arp::core::defaultCpuMemoryResource())]
        .push_back(arp::core::pmr::String(fieldName, &arp::core::defaultCpuMemoryResource()));

    Function main{arp::core::pmr::String("main", &arp::core::defaultCpuMemoryResource())};
    main.results = 1;
    main.maxStack = 2;
    main.code.emplace_back(Opcode::MakeInstance,
        0,
        0,
        0,
        arp::core::pmr::String(className, &arp::core::defaultCpuMemoryResource()));
    main.code.emplace_back(Opcode::LoadField,
        0,
        0,
        0,
        arp::core::pmr::String(methodName, &arp::core::defaultCpuMemoryResource()));
    main.code.emplace_back(Opcode::CallValue, 0, 0);
    main.code.emplace_back(Opcode::Return, 1);
    program.functions.push_back(std::move(main));

    Function value{arp::core::pmr::String(
        "ScriptVmLifetimeCounter.value", &arp::core::defaultCpuMemoryResource())};
    value.params = 1;
    value.results = 1;
    value.locals = 1;
    value.maxStack = 1;
    value.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
    value.code.emplace_back(Opcode::Return, 1);
    program.functions.push_back(std::move(value));
    program.entry = 0;
    program.funcIndex[arp::core::pmr::String("main", &arp::core::defaultCpuMemoryResource())] = 0;
    program.methodSets[arp::core::pmr::String(className, &arp::core::defaultCpuMemoryResource())]
                      [arp::core::pmr::String("getValue", &arp::core::defaultCpuMemoryResource())] =
        1;

    // Warm up reflection registration before taking the allocator baseline.
    {
        auto warmup = runProgram(program);
        require(warmup.ok(), "lifetime warmup run");
    }
    const auto before = arp::core::defaultCpuAllocator().stats();
    for (int i = 0; i < 32; ++i) {
        auto result = runProgram(program);
        require(result.ok(), "script instance lifecycle run");
        requireInt(result.value, 7, "script method lookup and call");
    }
    const auto after = arp::core::defaultCpuAllocator().stats();
    require(after.liveBytes == before.liveBytes,
        "script instances release all method receiver storage");
}

template <typename Fn>
void requireStableScriptValueLifetime(const char* label, Fn&& createAndRelease)
{
    const auto before = arp::core::defaultCpuAllocator().stats();
    createAndRelease();
    const auto after = arp::core::defaultCpuAllocator().stats();
    require(after.liveBytes == before.liveBytes, label);
}

void testAllScriptValueKindsRelease()
{
    registerScriptObjectReflection();
    registerModuleReflection();
    registerReflectedConstructible();

    constexpr const char* className = "ScriptVmAllValueKinds";
    auto* cls = arp::reflection::db::instance().find_class(className);
    if (cls == nullptr) {
        cls = arp::reflection::db::instance().register_class(
            className, arp::reflection::instance_t, 0, 0, nullptr);
    }
    require(cls != nullptr, "all value kinds class registration");

    // Primitive reflection values, including both nil representations.
    requireStableScriptValueLifetime("undefined value releases", [] {
        Value value = Value::undefined();
    });
    requireStableScriptValueLifetime("null value releases", [] {
        Value value{nullptr};
    });
    requireStableScriptValueLifetime("bool value releases", [] {
        Value value{true};
    });
    requireStableScriptValueLifetime("integer value releases", [] {
        Value value{17};
    });
    requireStableScriptValueLifetime("int64 value releases", [] {
        Value value{std::int64_t{17}};
    });
    requireStableScriptValueLifetime("float value releases", [] {
        Value value{17.5};
    });
    requireStableScriptValueLifetime("string value releases", [] {
        Value value{
            arp::core::pmr::String("script string", &arp::core::defaultCpuMemoryResource())};
    });
    requireStableScriptValueLifetime("buffer value releases", [] {
        arp::reflection::ByteBuffer buffer{&arp::core::defaultCpuMemoryResource()};
        buffer.resize(256, 0x5a);
        Value value{std::move(buffer)};
    });

    requireStableScriptValueLifetime("list value releases", [] {
        arp::reflection::hlist list{
            arp::reflection::hlist::allocator_type(&arp::core::defaultCpuMemoryResource())};
        list.push_back(makeInt(1));
        list.push_back(makeString(std::string_view("list item")));
        Value value{std::move(list)};
    });
    requireStableScriptValueLifetime("dict value releases", [] {
        arp::reflection::hdict dict{&arp::core::defaultCpuMemoryResource()};
        dict[makeString(std::string_view("key"))] = makeInt(2);
        dict[makeString(std::string_view("nested"))] =
            Value{arp::reflection::hlist{&arp::core::defaultCpuMemoryResource()}};
        Value value{std::move(dict)};
    });

    requireStableScriptValueLifetime("instance value releases", [cls] {
        arp::reflection::instance instance{cls};
        instance.slot("field") = makeString(std::string_view("instance field"));
        Value value{instance};
    });
    requireStableScriptValueLifetime("script method value releases", [cls] {
        arp::reflection::instance instance{cls};
        Value receiver{instance};
        Value method{ScriptMethod{0, receiver}};
    });

    requireStableScriptValueLifetime("script cell value releases", [] {
        Value captured = makeString(std::string_view("captured"));
        Value value{ScriptCell{std::move(captured)}};
    });
    requireStableScriptValueLifetime("script pointer value releases", [] {
        auto cell = arp::core::makeShared<ScriptCell>(makeInt(3));
        Value value{ScriptPointer{std::move(cell)}};
    });
    requireStableScriptValueLifetime("script closure value releases", [] {
        auto cell = arp::core::makeShared<ScriptCell>(makeInt(4));
        arp::core::pmr::Vector<std::shared_ptr<ScriptCell>> captures{
            &arp::core::defaultCpuMemoryResource()};
        captures.push_back(std::move(cell));
        Value value{ScriptClosure{0, std::move(captures)}};
    });

    requireStableScriptValueLifetime("reflection function value releases", [] {
        Value value{arp::reflection::function{"script lifetime function", [](int input) {
                                                  return input + 1;
                                              }}};
    });
    requireStableScriptValueLifetime("reflected C++ object value releases", [] {
        Value value{ReflectedConstructible{9}};
    });
    requireStableScriptValueLifetime("host callable value releases", [] {
        Value value{HostCallable{[](const arp::core::pmr::Vector<Value>&) {
            return makeInt(1);
        }}};
    });
    requireStableScriptValueLifetime("module object value releases", [] {
        auto exports = arp::core::makeShared<ModuleExports>();
        exports
            ->symbols[arp::core::pmr::String("exported", &arp::core::defaultCpuMemoryResource())] =
            Value{5};
        Value value{ModuleObject{std::move(exports)}};
    });
    requireStableScriptValueLifetime("execution slot owned payloads release", [] {
        Value receiver{100000};
        ExecutionSlot slot(ScriptMethod{3, receiver});
        auto alias = slot;
        slot = ScriptScalar(100001);
        slot = std::move(alias);
        const arp::core::pmr::String text(
            "literal lifetime", &arp::core::defaultCpuMemoryResource());
        slot = ExecutionSlot::borrowLiteral(text);
        (void)slot.boxed();
        slot = ExecutionSlot(ScriptMethod{7, receiver});
    });
}

// Build a simple function that returns its single int param + 1.
// func inc(x: int) -> int:
//     return x + 1
//
// slot 0: x (param)
// slot 1: result temp
// code:
//   LoadLocal 0
//   LoadInt 1
//   Add
//   Return 1
Function makeIncFunction()
{
    Function fn{"inc"};
    fn.params = 1;
    fn.results = 1;
    fn.locals = 1; // param
    fn.maxStack = 2;
    fn.code.emplace_back(Opcode::LoadLocal, 0);
    fn.code.emplace_back(Opcode::LoadInt, 1, 0, 1);
    fn.code.emplace_back(Opcode::Add);
    fn.code.emplace_back(Opcode::Return, 1);
    return fn;
}

void testScalarArithmetic()
{
    // Compute (3 + 4) * 2 - 1 = 13
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::Add);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 2);
    fn.code.emplace_back(Opcode::Mul);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    fn.code.emplace_back(Opcode::Sub);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    if (!result.ok()) {
        std::printf("ERROR: scalar arithmetic: code=%d msg=%s\n",
            static_cast<int>(result.error.code),
            result.error.message.c_str());
        if (!result.error.traceback.empty()) {
            std::printf("  %s\n", result.error.traceback.c_str());
        }
    }
    require(result.ok(), "scalar arithmetic ok");
    requireInt(result.value, 13, "scalar arithmetic == 13");
}

void testControlFlowIf()
{
    // if 5 > 3: return 1 else return 0
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    // LoadInt 5, LoadInt 3, CmpGt, JumpIfFalse L1, LoadInt 1, Return 1
    // L1: LoadInt 0, Return 1
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 5);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::CmpGt);
    // JumpIfFalse target=6 (the else branch)
    fn.code.emplace_back(Opcode::JumpIfFalse, 6);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    fn.code.emplace_back(Opcode::Return, 1);
    // else:
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 0);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "if ok");
    requireInt(result.value, 1, "if 5>3 -> 1");
}

void testLoopSum()
{
    // var sum = 0; for i in range(0,5): sum = sum + i; return sum
    // sum = 0+1+2+3+4 = 10
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 3; // slot0=range list, slot1=index, slot2=sum
    fn.maxStack = 4;
    // sum = 0
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 0);
    fn.code.emplace_back(Opcode::StoreLocal, 2);
    // Build range list [0,1,2,3,4]
    // I64 = (0<<32)|5 -> start=0, end=5
    fn.code.emplace_back(Opcode::MakeRange, 0, 0, (static_cast<std::int64_t>(0) << 32) | 5u);
    // RangeInit source=0, index=1
    // pc=3
    fn.code.emplace_back(Opcode::RangeInit, 0, 1);
    // loop start pc=4: RangeNext source=0 index=1, packed(2=-1 unused, 2=sum) -> keySlot=-1 (none), valSlot=...
    // We want value -> slot 2 is sum, but we need a temp for i. Let's use slot 0 for range, 1 for index, 2 for sum, and we need i somewhere.
    // Actually for integer range we just need sum. Let's pack keySlot=0 (unused, will be range source -- bad).
    // Simpler: keySlot = -1 won't work (must be valid slot). Use a dummy slot 0? No, 0 is range.
    // Let's add a 4th local for i: locals=4, slots: 0=range,1=index,2=sum,3=i
    // Rebuild with locals=4.
    fn.locals = 4;
    // RangeNext: source=0, index=1, I64=pack(keySlot=3, valueSlot=3) -- both key and value get i.
    // Actually for range over list, key=index, value=elem. We want the elem.
    fn.code.emplace_back(Opcode::RangeNext, 0, 1, packRangeTargets(3, 3));
    // pc=5: JumpIfFalse to end (pc=11 = LoadLocal for return)
    fn.code.emplace_back(Opcode::JumpIfFalse, 11);
    // pc=6: sum = sum + i  (LoadLocal 2, LoadLocal 3, Add, StoreLocal 2)
    fn.code.emplace_back(Opcode::LoadLocal, 2);
    fn.code.emplace_back(Opcode::LoadLocal, 3);
    fn.code.emplace_back(Opcode::Add);
    fn.code.emplace_back(Opcode::StoreLocal, 2);
    // pc=10: Jump back to loop start (pc=4)
    fn.code.emplace_back(Opcode::Jump, 4);
    // pc=11: end: return sum
    fn.code.emplace_back(Opcode::LoadLocal, 2);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "loop sum ok");
    if (!result.ok()) {
        std::printf("  error: %s\n", result.error.message.c_str());
        std::printf("  traceback:\n%s\n", result.error.traceback.c_str());
    }
    requireInt(result.value, 10, "loop sum 0..4 == 10");
}

void testFunctionCall()
{
    // main calls inc(41) -> 42
    Program program;
    program.functions.push_back(makeIncFunction());
    Function& mainFn = program.functions.emplace_back("main");
    mainFn.params = 0;
    mainFn.results = 1;
    mainFn.locals = 0;
    mainFn.maxStack = 2;
    mainFn.code.emplace_back(Opcode::LoadInt, 0, 0, 41);
    mainFn.code.emplace_back(Opcode::Call, 0, 1); // call inc with 1 arg
    mainFn.code.emplace_back(Opcode::Return, 1);
    program.entry = 1;
    program.funcIndex["inc"] = 0;
    program.funcIndex["main"] = 1;

    auto result = runProgram(program);
    require(result.ok(), "function call ok");
    if (!result.ok()) {
        std::printf("  error: %s\n", result.error.message.c_str());
        std::printf("  traceback:\n%s\n", result.error.traceback.c_str());
    }
    requireInt(result.value, 42, "inc(41) == 42");
}

void testFibonacci()
{
    // Recursive fibonacci.
    // func fib(n: int) -> int:
    //     if n < 2: return n
    //     return fib(n-1) + fib(n-2)
    Program program;
    Function& fib = program.functions.emplace_back("fib");
    fib.params = 1; // slot 0 = n
    fib.results = 1;
    fib.locals = 1;
    fib.maxStack = 4;
    // LoadLocal 0; LoadInt 2; CmpLt; JumpIfFalse L1
    fib.code.emplace_back(Opcode::LoadLocal, 0);     // pc 0
    fib.code.emplace_back(Opcode::LoadInt, 0, 0, 2); // pc 1
    fib.code.emplace_back(Opcode::CmpLt);            // pc 2
    // JumpIfFalse to pc=6 (the else branch)
    fib.code.emplace_back(Opcode::JumpIfFalse, 6); // pc 3
    // return n
    fib.code.emplace_back(Opcode::LoadLocal, 0); // pc 4
    fib.code.emplace_back(Opcode::Return, 1);    // pc 5
    // else: fib(n-1) + fib(n-2)
    fib.code.emplace_back(Opcode::LoadLocal, 0);     // pc 6
    fib.code.emplace_back(Opcode::LoadInt, 0, 0, 1); // pc 7
    fib.code.emplace_back(Opcode::Sub);              // pc 8
    fib.code.emplace_back(Opcode::Call, 0, 1);       // pc 9
    fib.code.emplace_back(Opcode::LoadLocal, 0);     // pc 10
    fib.code.emplace_back(Opcode::LoadInt, 0, 0, 2); // pc 11
    fib.code.emplace_back(Opcode::Sub);              // pc 12
    fib.code.emplace_back(Opcode::Call, 0, 1);       // pc 13
    fib.code.emplace_back(Opcode::Add);              // pc 14
    fib.code.emplace_back(Opcode::Return, 1);        // pc 15
    program.entry = 0;
    program.funcIndex["fib"] = 0;

    Function& mainFn = program.functions.emplace_back("main");
    mainFn.params = 0;
    mainFn.results = 1;
    mainFn.locals = 0;
    mainFn.maxStack = 2;
    mainFn.code.emplace_back(Opcode::LoadInt, 0, 0, 10);
    mainFn.code.emplace_back(Opcode::Call, 0, 1);
    mainFn.code.emplace_back(Opcode::Return, 1);
    program.entry = 1;
    program.funcIndex["main"] = 1;

    auto result = runProgram(program);
    require(result.ok(), "fib ok");
    if (!result.ok()) {
        std::printf("  error: %s\n", result.error.message.c_str());
        std::printf("  traceback:\n%s\n", result.error.traceback.c_str());
    }
    // fib(10) = 55
    requireInt(result.value, 55, "fib(10) == 55");
}

void testComparisonAndLogic()
{
    // Test all comparison ops: 3==3, 3!=4, 3<4, 3<=3, 4>3, 4>=4
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    // We'll return a single bool: (3==3) && (3!=4) && (3<4) && (3<=3) && (4>3) && (4>=4)
    // Build as: each comparison leaves a bool; AND them via Not+JumpIfTrue short-circuit.
    // Simpler: just test CmpEq and CmpLt and return combined via bitwise on bools won't work.
    // Instead, test one comparison at a time in sequence, return last.
    // Test CmpEq: 3==3 -> true
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::CmpEq);
    fn.code.emplace_back(Opcode::Pop);
    // Test CmpNe: 3!=4 -> true
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::CmpNe);
    fn.code.emplace_back(Opcode::Pop);
    // Test CmpLt: 3<4 -> true
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 3);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::CmpLt);
    fn.code.emplace_back(Opcode::Pop);
    // Test CmpGe: 4>=4 -> true
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::CmpGe);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "comparison ok");
    requireBool(result.value, true, "4>=4 -> true");
}

void testListConstruction()
{
    // Build [10, 20, 30], len == 3, [1] == 20
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 1; // slot 0 = list
    fn.maxStack = 4;
    // Push 10, 20, 30, MakeList 3
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 10);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 20);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 30);
    fn.code.emplace_back(Opcode::MakeList, 0, 3);
    fn.code.emplace_back(Opcode::StoreLocal, 0);
    // len(list)
    fn.code.emplace_back(Opcode::LoadLocal, 0);
    fn.code.emplace_back(Opcode::BuiltinLen);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "list construction ok");
    requireInt(result.value, 3, "len([10,20,30]) == 3");

    // Now test index access: [1] == 20
    Function& fn2 = program.functions.emplace_back("main2");
    fn2.params = 0;
    fn2.results = 1;
    fn2.locals = 1;
    fn2.maxStack = 4;
    fn2.code.emplace_back(Opcode::LoadInt, 0, 0, 10);
    fn2.code.emplace_back(Opcode::LoadInt, 0, 0, 20);
    fn2.code.emplace_back(Opcode::LoadInt, 0, 0, 30);
    fn2.code.emplace_back(Opcode::MakeList, 0, 3);
    fn2.code.emplace_back(Opcode::StoreLocal, 0);
    // list[1]
    fn2.code.emplace_back(Opcode::LoadLocal, 0);
    fn2.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    fn2.code.emplace_back(Opcode::LoadIndex);
    fn2.code.emplace_back(Opcode::Return, 1);
    program.entry = 1;
    program.funcIndex["main2"] = 1;

    auto result2 = runProgram(program);
    require(result2.ok(), "list index ok");
    requireInt(result2.value, 20, "[10,20,30][1] == 20");
}

void testClosureCapture()
{
    // Closure that captures a cell and increments it.
    // func outer() -> int:
    //     var count: int = 0
    //     var inc = func() -> int: count = count + 1; return count
    //     inc()  -> 1
    //     inc()  -> 2
    //     return inc()  -> 3
    //
    // Layout:
    //   func 0 = inner (the closure body), params=0, results=1
    //     captures[0] -> count cell
    //     code: LoadCapture 0; LoadInt 1; Add; StoreCapture 0;
    //           LoadCapture 0; Return 1
    //   func 1 = outer, params=0, results=1
    //     slot 0 = count (local, will be promoted to pointer on capture)
    //     slot 1 = inc (closure value)
    //     code:
    //       LoadInt 0; StoreLocal 0        # count = 0
    //       AddrLocal 0; MakeClosure 0,1   # push closure capturing count
    //       StoreLocal 1                   # inc = closure
    //       CallValue 0                     # inc() -- need to push inc first
    //       ...
    // The issue: CallValue pops callee then args. So we need: LoadLocal 1; CallValue 0; Pop (discard).
    // Then again, then return third.

    Program program;

    // func 0: inner
    Function& inner = program.functions.emplace_back("inner");
    inner.params = 0;
    inner.results = 1;
    inner.locals = 0;
    inner.maxStack = 2;
    // captures[0] = count cell
    inner.code.emplace_back(Opcode::LoadCapture, 0);
    inner.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    inner.code.emplace_back(Opcode::Add);
    inner.code.emplace_back(Opcode::StoreCapture, 0);
    inner.code.emplace_back(Opcode::LoadCapture, 0);
    inner.code.emplace_back(Opcode::Return, 1);

    // func 1: outer
    Function& outer = program.functions.emplace_back("outer");
    outer.params = 0;
    outer.results = 1;
    outer.locals = 2; // slot0=count, slot1=inc
    outer.maxStack = 2;
    // count = 0
    outer.code.emplace_back(Opcode::LoadInt, 0, 0, 0);
    outer.code.emplace_back(Opcode::StoreLocal, 0);
    // inc = make closure capturing slot 0
    outer.code.emplace_back(Opcode::AddrLocal, 0);
    outer.code.emplace_back(Opcode::MakeClosure, 0, 1); // func 0, 1 capture
    outer.code.emplace_back(Opcode::StoreLocal, 1);
    // inc() -> discard
    outer.code.emplace_back(Opcode::LoadLocal, 1);
    outer.code.emplace_back(Opcode::CallValue, 0, 0);
    outer.code.emplace_back(Opcode::Pop);
    // inc() -> discard
    outer.code.emplace_back(Opcode::LoadLocal, 1);
    outer.code.emplace_back(Opcode::CallValue, 0, 0);
    outer.code.emplace_back(Opcode::Pop);
    // return inc()
    outer.code.emplace_back(Opcode::LoadLocal, 1);
    outer.code.emplace_back(Opcode::CallValue, 0, 0);
    outer.code.emplace_back(Opcode::Return, 1);

    // main calls outer
    Function& mainFn = program.functions.emplace_back("main");
    mainFn.params = 0;
    mainFn.results = 1;
    mainFn.locals = 0;
    mainFn.maxStack = 1;
    mainFn.code.emplace_back(Opcode::Call, 1, 0);
    mainFn.code.emplace_back(Opcode::Return, 1);

    program.entry = 2;
    program.funcIndex["inner"] = 0;
    program.funcIndex["outer"] = 1;
    program.funcIndex["main"] = 2;

    auto result = runProgram(program);
    require(result.ok(), "closure ok");
    if (!result.ok()) {
        std::printf("  error: %s\n", result.error.message.c_str());
        std::printf("  traceback:\n%s\n", result.error.traceback.c_str());
    }
    requireInt(result.value, 3, "closure inc()x3 == 3");
}

void testStringConcat()
{
    // "hello" + " " + "world" == "hello world", len == 11
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String("hello", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String(" ", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::Add);
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String("world", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::Add);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "string concat ok");
    arp::core::pmr::String s;
    if (tryGetString(result.value, s)) {
        require(s == "hello world", "string concat == 'hello world'");
    } else {
        require(false, "string concat result is string");
    }
}

void testReflectionMagicDispatch()
{
    registerReflectedScalar();

    Program program;
    Function& add = program.functions.emplace_back("add");
    add.params = 2;
    add.results = 1;
    add.locals = 2;
    add.maxStack = 2;
    add.code.emplace_back(Opcode::LoadLocal, 0);
    add.code.emplace_back(Opcode::LoadLocal, 1);
    add.code.emplace_back(Opcode::Add);
    add.code.emplace_back(Opcode::Return, 1);

    Function& convert = program.functions.emplace_back("convert");
    convert.params = 1;
    convert.results = 1;
    convert.locals = 1;
    convert.maxStack = 1;
    convert.code.emplace_back(Opcode::LoadLocal, 0);
    convert.code.emplace_back(Opcode::ConvertInt);
    convert.code.emplace_back(Opcode::Return, 1);

    Function& compare = program.functions.emplace_back("compare");
    compare.params = 2;
    compare.results = 1;
    compare.locals = 2;
    compare.maxStack = 2;
    compare.code.emplace_back(Opcode::LoadLocal, 0);
    compare.code.emplace_back(Opcode::LoadLocal, 1);
    compare.code.emplace_back(Opcode::CmpLt);
    compare.code.emplace_back(Opcode::Return, 1);

    arp::core::pmr::Vector<Value> args{&arp::core::defaultCpuMemoryResource()};
    args.emplace_back(ReflectedScalar{2});
    args.emplace_back(ReflectedScalar{3});
    auto addResult = runFunction(program, 0, args);
    require(addResult.ok(), "reflection __add__ dispatch ok");
    require(addResult.value.cast<ReflectedScalar>().value == 1005,
        "reflection __add__ dispatch uses host magic");

    arp::core::pmr::Vector<Value> oneArg{&arp::core::defaultCpuMemoryResource()};
    oneArg.emplace_back(ReflectedScalar{7});
    auto intResult = runFunction(program, 1, oneArg);
    require(intResult.ok(), "reflection __int__ dispatch ok");
    requireInt(intResult.value, 2007, "reflection __int__ dispatch uses host magic");

    auto compareResult = runFunction(program, 2, args);
    require(compareResult.ok(), "reflection __lt__ dispatch ok");
    requireBool(compareResult.value, true, "reflection __lt__ dispatch uses host magic");
}

void testDiscardedEntryReturn()
{
    namespace core = arp::core;
    const auto source = test::buildInterpreter(
        "def hook():\n    return\ndef outer() -> int:\n    hook()\n    return 3\n",
        "procedures.arp",
        "procedures");
    require(source.ok(), "procedure fixture compiles");
    if (!source.ok())
        return;
    ValidatedInterpreterProgram snapshot;
    const auto valid = ValidatedInterpreterProgram::create(source.program, snapshot);
    require(valid.ok(), "procedure fixture validates");
    if (!valid.ok())
        return;
    const auto& program = snapshot.program();
    const auto hook = program.funcIndex.at("hook");
    const auto outer = program.funcIndex.at("outer");
    std::uint64_t required = 0;
    for (int scenario = 0; scenario < 4; ++scenario) {
        const int index = scenario == 3 ? outer : hook;
        const auto limit = scenario == 1 ? required - 1 : 1u << 20;
        std::uint64_t allocations[2]{}, peaks[2]{};
        for (int discard = 0; discard <= 1; ++discard) {
            // Quota rejection can retire a pooled frame. Start each trial
            // with the same successful warmup and no inherited failures.
            Vm vm;
            require(vm.bindProgram(snapshot).ok(), "bind procedure fixture");
            VmError warmup;
            vm.runFunction(program, index, {}, &warmup);
            require(warmup.code == ScriptDiagnosticCode::None, "warm procedure frames");
            vm.setInstructionBudget(scenario == 2 ? 0 : -1);
            auto quota = core::makeShared<core::CpuMemoryQuota>(limit);
            vm.setMemoryQuota(quota);
            {
                VmError error;
                const auto before = core::defaultCpuAllocator().stats().allocationCount;
                if (discard)
                    vm.runProcedure(program, index, {}, error);
                else {
                    const auto result = vm.runFunction(program, index, {}, &error);
                    if (scenario == 3)
                        requireInt(result, 3, "ordinary non-void result survives nested call");
                    else if (error.code == ScriptDiagnosticCode::None)
                        require(result.is<arp::reflection::hlist>()
                                && result.ptr<arp::reflection::hlist>()->empty(),
                            "observed void return remains an owned list");
                }
                allocations[discard] = core::defaultCpuAllocator().stats().allocationCount - before;
                const auto expected = scenario == 1 ? ScriptDiagnosticCode::ResourceLimitExceeded
                    : scenario == 2                 ? ScriptDiagnosticCode::ExecutionBudgetExceeded
                                                    : ScriptDiagnosticCode::None;
                require(error.code == expected,
                    "discarded result preserves memory and instruction limits");
            }
            peaks[discard] = quota->peakBytes();
            require(quota->liveBytes() == 0, "discarded result quota retires with the entry");
            vm.setMemoryQuota(nullptr);
        }
        require(
            peaks[0] == peaks[1], "empty result has the same logical peak with or without boxing");
        if (scenario == 0) {
            required = peaks[0];
            require(required > 1 && allocations[0] == allocations[1] + 2,
                "only the unused empty result's carrier and list disappear");
        }
        if (scenario == 3)
            require(allocations[0] == allocations[1],
                "nested calls cannot inherit discarded result mode");
    }
    // Compare a real Call/Pop against the unvalidated interpreter at every
    // instruction boundary, including exhaustion immediately before Pop.
    const auto steps = program.functions[outer].code.size() + program.functions[hook].code.size();
    for (int budget = -1; budget <= int(steps); ++budget) {
        for (const auto limit : {required, required - 1, std::uint64_t{1} << 20}) {
            core::SharedPtr<core::CpuMemoryQuota> quotas[2];
            {
                VmError errors[2];
                std::uint64_t allocations[2]{};
                for (int fast = 0; fast <= 1; ++fast) {
                    Vm vm;
                    if (fast)
                        require(vm.bindProgram(snapshot).ok(), "bind nested procedure");
                    VmError warm;
                    vm.runFunction(program, outer, {}, &warm);
                    require(warm.code == ScriptDiagnosticCode::None, "warm nested call");
                    quotas[fast] = core::makeShared<core::CpuMemoryQuota>(limit);
                    vm.setMemoryQuota(quotas[fast]);
                    vm.setInstructionBudget(budget);
                    {
                        const auto before = core::defaultCpuAllocator().stats().allocationCount;
                        const auto result = vm.runFunction(program, outer, {}, &errors[fast]);
                        allocations[fast] =
                            core::defaultCpuAllocator().stats().allocationCount - before;
                        if (errors[fast].code == ScriptDiagnosticCode::None)
                            requireInt(result, 3, "nested discard preserves subsequent return");
                    }
                }
                require(errors[0].code == errors[1].code && errors[0].message == errors[1].message
                        && errors[0].traceback == errors[1].traceback
                        && quotas[0]->peakBytes() == quotas[1]->peakBytes(),
                    "nested discard matches ordinary pop errors and peak charge");
                if (budget == -1 && limit == required)
                    require(errors[1].code == ScriptDiagnosticCode::None && allocations[1] == 0
                            && quotas[1]->peakBytes() == required,
                        "immediate pop charges the empty list without allocating");
                if (budget == -1 && limit < required)
                    require(errors[1].code == ScriptDiagnosticCode::ResourceLimitExceeded,
                        "nested discard still rejects one byte below the list charge");
            }
            // The diagnostic strings also own charged storage until destruction.
            require(!quotas[0]->liveBytes() && !quotas[1]->liveBytes(),
                "nested discard quota retires on every exit");
        }
    }
}

void testReflectedFloatMembers()
{
    using namespace arp;

    struct Point {
        float x = 0.0f;
        float y = 2.5f;
    };

    auto binding = reflection::registration::class_<Point>("DirectPoint");
    binding.property("x", &Point::x).property("y", &Point::y);
    ScriptPluginRegistrar registrar("direct_point");
    require(registrar.bindType("DirectPoint", binding.info()), "register direct float fixture");
    ModuleRegistry registry;
    require(
        registry.installPluginModule("direct_point", registrar.build()), "install direct point");
    const auto compiled =
        test::buildInterpreter("from direct_point import DirectPoint\n"
                               "class PointSample:\n"
                               "    height: float\n"
                               "    width: float\n"
                               "    def copy_offset(self, dt: float):\n"
                               "        self.width = self.height - dt\n"
                               "    def take(self, p: DirectPoint):\n"
                               "        self.height = p.y\n"
                               "    def project(self, p: DirectPoint):\n"
                               "        p.x = self.height\n"
                               "    def advance(self, p: DirectPoint, dt: float):\n"
                               "        self.height += p.y\n"
                               "        self.height -= dt\n"
                               "        self.height *= dt\n"
                               "def write(p: DirectPoint):\n"
                               "    p.x = 0.125\n"
                               "    p.x = 3.0 + p.y\n"
                               "    p.y = 4.0 - p.x\n"
                               "    p.x = 2.0 * p.y\n"
                               "def read(p: DirectPoint) -> float:\n    return p.y\n",
            "direct-point.arp",
            "direct-point",
            &registry);
    ValidatedInterpreterProgram validated;
    require(compiled.ok() && ValidatedInterpreterProgram::create(compiled.program, validated).ok(),
        "direct float program validates");
    if (!validated.valid())
        return;
    const auto& program = validated.program();
    const int index = program.funcIndex.at("write");
    Vm raw, fast;
    raw.setModuleRegistry(&registry);
    fast.setModuleRegistry(&registry);
    require(fast.bindProgram(validated).ok(), "bind direct float program");
    const int instructions = static_cast<int>(program.functions[index].code.size());
    for (int budget = 0; budget <= instructions; ++budget) {
        const Value left{Point{}}, right{Point{}};
        raw.setInstructionBudget(budget);
        fast.setInstructionBudget(budget);
        VmError expected, actual;
        raw.runProcedure(program, index, {left}, expected);
        fast.runProcedure(program, index, {right}, actual);
        require(expected.code == actual.code && expected.message == actual.message
                && expected.traceback == actual.traceback
                && left.ptr<Point>()->x == right.ptr<Point>()->x
                && left.ptr<Point>()->y == right.ptr<Point>()->y,
            "float members match unfused execution across instruction boundaries");
    }
    fast.setInstructionBudget(-1);
    const core::pmr::Vector<Value> args{Value{Point{}}};
    auto* point = args[0].ptr<Point>();
    require(binding.info()->directFloatMember(args[0], "x") == &point->x,
        "float metadata is bound to the exact owner and member");
    VmError warm;
    fast.runProcedure(program, index, args, warm);
    *point = {};
    auto quota = core::makeShared<core::CpuMemoryQuota>();
    fast.setMemoryQuota(quota);
    VmError error;
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    fast.runProcedure(program, index, args, error);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount - before;
    require(error.code == ScriptDiagnosticCode::None && point->x == -3.0f && point->y == -1.5f,
        "registered float arithmetic uses independent member addresses");
    if constexpr (reflection::isStackAllocV<double>)
        require(allocations == 0, "closed arithmetic and float writes avoid temporary carriers");
    require(!quota->liveBytes() && quota->peakBytes() > 0, "temporary control charges retire");
    using Carrier = reflection::detail::ObjectRef<reflection::variant>;
    quota->setLimitBytes(Carrier::controlBytes() - 1);
    VmError rejected;
    fast.runProcedure(program, index, args, rejected);
    require(rejected.code == ScriptDiagnosticCode::ResourceLimitExceeded && point->x == -3.0f,
        "float write fails before mutation if boxing would exceed quota");
    fast.setMemoryQuota(nullptr);
    VmError observed;
    const auto result = fast.runFunction(program, program.funcIndex.at("read"), args, &observed);
    require(observed.code == ScriptDiagnosticCode::None && result.is<float>()
            && *result.ptr<float>() == -1.5f && result.ptr<float>() != &point->y,
        "escaping member keeps its reflected float carrier and independent lifetime");
    auto sample = ScriptSemanticRuntime::makeScriptInstance(
        "PointSample", {}, validated.fieldLayout("PointSample"));
    auto& height = sample.value.ptr<reflection::instance>()->slot("height");
    const int take = program.methodSets.at("PointSample").at("take");
    const auto& body = program.functions[take].code;
    require(std::adjacent_find(body.begin(),
                body.end(),
                [](const auto& load, const auto& store) {
                    return load.op == Opcode::LoadField && load.s == "y"
                        && store.op == Opcode::StoreField && store.s == "height";
                })
            != body.end(),
        "sample must project directly into a script field");
    const core::pmr::Vector<Value> inputs{sample.value, args.front()};
    const int advance = program.methodSets.at("PointSample").at("advance");
    height = Value{7.0};
    VmError copied;
    fast.runProcedure(program,
        program.methodSets.at("PointSample").at("copy_offset"),
        {sample.value, Value{0.5}},
        copied);
    require(copied.code == ScriptDiagnosticCode::None && *height.ptr<double>() == 7.0
            && *sample.value.ptr<reflection::instance>()->slot("width").ptr<double>() == 6.5,
        "a different field is not a compound update of the source");
    const auto& updates = program.functions[advance].code;
    require(std::count_if(updates.begin(),
                updates.end(),
                [](const auto& op) {
                    return op.op == Opcode::StoreField && op.s == "height";
                })
            == 3,
        "compound test exercises all three field writes");
    const core::pmr::Vector<Value> motion{sample.value, args.front(), Value{0.5}};
    point->y = 2.5f;
    for (int step = 0; step <= static_cast<int>(updates.size()); ++step) {
        raw.setInstructionBudget(step);
        fast.setInstructionBudget(step);
        height = Value{5.0};
        VmError expected, actual;
        raw.runProcedure(program, advance, motion, expected);
        const auto reference = *height.ptr<double>();
        height = Value{5.0};
        fast.runProcedure(program, advance, motion, actual);
        require(expected.code == actual.code && expected.message == actual.message
                && expected.traceback == actual.traceback && *height.ptr<double>() == reference,
            "compound float writes match the original VM at every instruction limit");
    }
    fast.setInstructionBudget(-1);
    raw.setInstructionBudget(-1);
    height = Value{5.0};
    const Value retained = height;
    VmError advanced;
    fast.runProcedure(program, advance, motion, advanced);
    require(advanced.code == ScriptDiagnosticCode::None && *height.ptr<double>() == 3.5
            && *retained.ptr<double>() == 5.0
            && height.storageIdentity() != retained.storageIdentity(),
        "compound writes preserve the value retained by another owner");
    const auto previous = height.storageIdentity();
    fast.runProcedure(program, advance, motion, advanced);
    require(advanced.code == ScriptDiagnosticCode::None && *height.ptr<double>() == 2.75
            && height.storageIdentity() == previous,
        "unaliased float retains its carrier");
    for (const auto limit : {Carrier::controlBytes() - 1, Carrier::controlBytes()}) {
        for (auto* vm : {&raw, &fast}) {
            // A failed trial can retire the frame. Exclude cold frame allocation.
            height = Value{5.0};
            VmError ready;
            vm->runProcedure(program, advance, motion, ready);
            require(ready.code == ScriptDiagnosticCode::None, "warm compound update frame");
            auto owner = core::makeShared<core::CpuMemoryQuota>();
            owner->setLimitBytes(limit);
            height = Value{5.0};
            vm->setMemoryQuota(owner);
            VmError limited;
            vm->runProcedure(program, advance, motion, limited);
            vm->setMemoryQuota(nullptr);
            require(limited.code == ScriptDiagnosticCode::ResourceLimitExceeded
                    && *height.ptr<double>() == (limit < Carrier::controlBytes() ? 5.0 : 7.5),
                "getter or replacement quota rejects before the next field write");
        }
    }
    height = Value::undefined();
    VmError missing;
    fast.runProcedure(program, advance, motion, missing);
    require(missing.code == ScriptDiagnosticCode::NoMember && height.is_undefined(),
        "an absent field must not be initialized by a compound update");
    const auto project = program.methodSets.at("PointSample").at("project");
    const auto& projection = program.functions[project].code;
    require(std::adjacent_find(projection.begin(),
                projection.end(),
                [](const auto& read, const auto& write) {
                    return read.op == Opcode::LoadField && read.s == "height"
                        && write.op == Opcode::StoreField && write.s == "x";
                })
            != projection.end(),
        "script float is projected into a direct member");
    const Value source{16777217.0};
    const auto destination = inputs.back();
    for (const auto& value : {source, Value{2.5f}, Value::undefined()}) {
        height = value;
        for (int step = 0; step <= static_cast<int>(projection.size()); ++step) {
            raw.setInstructionBudget(step);
            fast.setInstructionBudget(step);
            point->x = -1;
            VmError expected, actual;
            raw.runProcedure(program, project, inputs, expected);
            const float reference = point->x;
            point->x = -1;
            fast.runProcedure(program, project, inputs, actual);
            require(expected.code == actual.code && expected.message == actual.message
                    && expected.traceback == actual.traceback
                    && destination.ptr<Point>()->x == reference
                    && height.storageIdentity() == value.storageIdentity(),
                "member projection preserves aliases and instruction failures");
        }
    }
    height = source;
    fast.setInstructionBudget(-1);
    raw.setInstructionBudget(-1);
    const std::size_t resultCharge = Carrier::controlBytes() + sizeof(reflection::hlist);
    for (const auto limit : {std::size_t{1}, resultCharge}) {
        for (auto* vm : {&raw, &fast}) {
            // A rejected return can retire the frame. Warm each trial alike.
            VmError ready;
            vm->runProcedure(program, project, inputs, ready);
            require(ready.code == ScriptDiagnosticCode::None, "warm projection frame");
            point->x = -1;
            auto tight = core::makeShared<core::CpuMemoryQuota>(limit);
            vm->setMemoryQuota(tight);
            VmError projected;
            vm->runProcedure(program, project, inputs, projected);
            const bool fits = limit == resultCharge;
            require(projected.code
                        == (fits ? ScriptDiagnosticCode::None
                                 : ScriptDiagnosticCode::ResourceLimitExceeded)
                    && tight->peakBytes() == (fits ? resultCharge : 0) && point->x == 16777216.0f
                    && *source.ptr<double>() == 16777217.0,
                "owned input narrows before the discarded result's quota admission");
            vm->setMemoryQuota(nullptr);
        }
    }
    for (int step = 0; step <= static_cast<int>(body.size()); ++step) {
        raw.setInstructionBudget(step);
        fast.setInstructionBudget(step);
        height = Value{9.0f};
        VmError expected, actual;
        raw.runProcedure(program, take, inputs, expected);
        if (expected.code == ScriptDiagnosticCode::None)
            require(exactValuePayload<const float>(height) && !exactValuePayload<float>(height),
                "the reflected getter stores its own cv-qualified float selector");
        const float reference = *height.ptr<float>();
        height = Value{9.0f};
        fast.runProcedure(program, take, inputs, actual);
        require(expected.code == actual.code && expected.message == actual.message
                && expected.traceback == actual.traceback && *height.ptr<float>() == reference,
            "direct field projection preserves partial execution and failure location");
    }
    fast.setInstructionBudget(-1);
    auto fieldQuota = core::makeShared<core::CpuMemoryQuota>();
    fast.setMemoryQuota(fieldQuota);
    VmError stored;
    fast.runProcedure(program, take, inputs, stored);
    const auto bytes = fieldQuota->liveBytes();
    const auto original = height.storageIdentity();
    point->y = 6.0f;
    const auto calls = core::defaultCpuAllocator().stats().allocationCount;
    fast.runProcedure(program, take, inputs, stored);
    const auto added = core::defaultCpuAllocator().stats().allocationCount - calls;
    require(stored.code == ScriptDiagnosticCode::None && exactValuePayload<const float>(height)
            && *height.ptr<float>() == 6.0f,
        "projected value keeps its float type");
    require(bytes == Carrier::controlBytes(), "projected value retains one control charge");
    require(height.storageIdentity() == original,
        "a unique projected float reuses storage under its original quota");
    require(added == 0, "warmed projection allocates no temporary carriers");
    point->y = 7.5f;
    fieldQuota->setLimitBytes(2 * bytes - 1);
    VmError insufficient;
    fast.runProcedure(program, take, inputs, insufficient);
    require(insufficient.code == ScriptDiagnosticCode::ResourceLimitExceeded
            && *height.ptr<float>() == 6.0f,
        "getter and previous field overlap must fit before mutation");
    fieldQuota->setLimitBytes(0);
    const auto alias = height;
    fast.runProcedure(program, take, inputs, stored);
    require(stored.code == ScriptDiagnosticCode::None && *height.ptr<float>() == 7.5f
            && *alias.ptr<float>() == 6.0f && alias.storageIdentity() != height.storageIdentity(),
        "shared float projections do not mutate a retained result");
    fast.setMemoryQuota(nullptr);
    Point native;
    auto ref = Value::native_reference(&native);
    require(
        !binding.info()->directFloatMember(ref, "x"), "native controls never expose raw fields");
    ref.invalidate_native_reference();
    require(!binding.info()->directFloatMember(ref, "x"), "stale controls stay rejected");
    binding.property("x", &Point::y);
    require(binding.info()->directFloatMember(args[0], "x") == &point->y,
        "re-registration replaces the member binding");
    binding.method("__getitem__", [](Point*, const core::pmr::String&) {
        return 7.0f;
    });
    require(!binding.info()->directFloatMember(args[0], "x"),
        "custom item access takes precedence over direct reads");
    height = Value{5.0};
    VmError custom;
    fast.runProcedure(program, advance, motion, custom);
    require(custom.code == ScriptDiagnosticCode::None && *height.ptr<double>() == 5.75,
        "compound update honors a replacement getter");
}

void testStaticReflectionArguments()
{
    using namespace arp;
    const auto source = test::buildInterpreter(
        "def run(f: (float) -> float, x: float) -> float:\n    return f(x)\n",
        "static.arp",
        "static_call");
    ValidatedInterpreterProgram snapshot;
    require(source.ok() && ValidatedInterpreterProgram::create(source.program, snapshot).ok(),
        "static call validates");
    if (!snapshot.valid())
        return;
    const auto entry = snapshot.program().funcIndex.at("run");
    std::uint64_t charged = 0;
    const Value target{reflection::function("square", [&charged](double value) {
        if (const auto owner = core::currentCpuMemoryQuota())
            charged = owner->liveBytes();
        if (value < 0)
            throw std::runtime_error("negative");
        return value * value;
    })};
    // Plugin registration copies the function out of a const module binding.
    const Value exported{target.cast<const reflection::function&>()};
    require(exactValuePayload<const reflection::function>(exported)
            && !exactValuePayload<reflection::function>(exported),
        "module export preserves the const function selector");
    const auto call =
        [&](Vm& vm, const Value& fn, double number, std::uint64_t limit, VmError& error) {
            const auto quota = core::makeShared<core::CpuMemoryQuota>(limit);
            vm.setMemoryQuota(quota);
            const core::pmr::Vector<Value> args{fn, Value{number}};
            charged = 0;
            const auto before = core::defaultCpuAllocator().stats().allocationCount;
            std::uint64_t allocations;
            {
                VmError observed;
                auto result = vm.runFunction(snapshot.program(), entry, args, &observed);
                allocations = core::defaultCpuAllocator().stats().allocationCount - before;
                if (observed.code == ScriptDiagnosticCode::None)
                    require(*result.ptr<double>() == number * number, "static reflected result");
                error = observed;
            }
            vm.setMemoryQuota(nullptr);
            require(!quota->liveBytes(), "static arguments retire after return or error");
            return std::array<std::uint64_t, 3>{charged, quota->peakBytes(), allocations};
        };
    for (const auto* fn : {&target, &exported}) {
        Vm raw, fast;
        require(fast.bindProgram(snapshot).ok(), "static call binds");
        VmError a, b;
        // Warm both frames outside the argument quota for each selector.
        const core::pmr::Vector<Value> args{*fn, Value{2.0}};
        raw.runFunction(snapshot.program(), entry, args, &a);
        fast.runFunction(snapshot.program(), entry, args, &b);
        for (int scenario = 0; scenario < 3; ++scenario) {
            const auto limit = scenario == 2 ? sizeof(Value) - 1 : 0;
            const auto number = scenario == 1 ? -2.0 : 2.0;
            const auto slow = call(raw, *fn, number, limit, a);
            VmTimingScope::Totals costs;
            const auto optimized = [&] {
                VmTimingScope scope(costs);
                return call(fast, *fn, number, limit, b);
            }();
            require(costs.entry.visits == 1 && costs.bytecode.visits == 1
                    && costs.reflection.visits == (scenario == 2 ? 0u : 1u)
                    && costs.host.visits == 0,
                "timings count the reflected call only after argument admission");
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback
                    && slow[0] == optimized[0] && slow[1] == optimized[1],
                "static reflection keeps argument admission, peak and diagnostics");
            if (!scenario) {
                require(a.code == ScriptDiagnosticCode::None && slow[0] == sizeof(Value),
                    "static callback sees the full argument reservation");
                if constexpr (reflection::isStackAllocV<double>)
                    require(optimized[2] == 1 && optimized[2] < slow[2],
                        "only the escaping reflected result allocates after warmup");
            } else if (scenario == 1)
                require(a.code == ScriptDiagnosticCode::HostError && slow[0] == sizeof(Value),
                    "throwing static callback sees the argument charge");
            else
                require(a.code == ScriptDiagnosticCode::ResourceLimitExceeded && !slow[0],
                    "low static argument budget fails before dispatch");
        }
    }
}

void testInlineReflectionOperand()
{
    using namespace arp;
    const auto source = test::buildInterpreter(
        "def run(f: (float) -> float, x: float) -> float:\n    return f(x * 2.0)\n",
        "operand.arp",
        "inline_operand");
    ValidatedInterpreterProgram snapshot;
    require(source.ok() && ValidatedInterpreterProgram::create(source.program, snapshot).ok(),
        "inline reflected operand validates");
    if (!snapshot.valid())
        return;
    const auto entry = snapshot.program().funcIndex.at("run");
    static std::uint64_t inCall;
    const auto square = +[](double value) -> double {
        if (auto owner = core::currentCpuMemoryQuota())
            inCall = owner->liveBytes();
        if (value < 0)
            throw std::runtime_error("negative");
        return value * value;
    };
    const reflection::function registered("square", square);
    const Value exported{registered};
    using Carrier = reflection::detail::ObjectRef<reflection::variant>;
    constexpr auto input = sizeof(Value) + Carrier::controlBytes();
    constexpr auto peak = input + Carrier::controlBytes();
    for (const auto limit : {sizeof(Value) - 1, input - 1, peak - 1, peak, std::size_t(0)}) {
        for (const double x : {1.5, -1.5}) {
            Vm raw, fast;
            require(fast.bindProgram(snapshot).ok(), "inline reflected operand binds");
            const core::pmr::Vector<Value> args{exported, Value{x}};
            const auto run = [&](Vm& vm, VmError& error) {
                VmError warm;
                // Warm the same cv-qualified input and reflection metadata outside the quota.
                vm.runFunction(snapshot.program(), entry, args, &warm);
                require(warm.code
                        == (x < 0 ? ScriptDiagnosticCode::HostError : ScriptDiagnosticCode::None),
                    "inline operand warmup");
                const auto quota = core::makeShared<core::CpuMemoryQuota>(limit);
                vm.setMemoryQuota(quota);
                inCall = 0;
                const auto before = core::defaultCpuAllocator().stats().allocationCount;
                std::uint64_t allocations;
                {
                    VmError observed;
                    auto result = vm.runFunction(snapshot.program(), entry, args, &observed);
                    allocations = core::defaultCpuAllocator().stats().allocationCount - before;
                    error = observed;
                    if (error.code == ScriptDiagnosticCode::None)
                        require(result.is<double>() && *result.ptr<double>() == 9
                                && quota->liveBytes() == Carrier::controlBytes(),
                            "only the escaped result retains a quota charge");
                }
                vm.setMemoryQuota(nullptr);
                require(!quota->liveBytes(), "inline call releases all reservations");
                return std::array<std::uint64_t, 3>{inCall, quota->peakBytes(), allocations};
            };
            VmError a, b;
            const auto slow = run(raw, a);
            const auto optimized = run(fast, b);
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback
                    && slow[0] == optimized[0] && slow[1] == optimized[1],
                "inline reflected value preserves admission order, peak and diagnostics");
            if (!limit || limit == peak) {
                require(slow[0] == input
                        && a.code
                            == (x < 0 ? ScriptDiagnosticCode::HostError
                                      : ScriptDiagnosticCode::None),
                    "callback sees original argument charge");
                if (x > 0)
                    require(optimized[2] == 1 && slow[2] >= optimized[2] + 2,
                        "inline arguments require neither an array nor a temporary carrier");
            } else if (limit < input || x > 0)
                require(a.code == ScriptDiagnosticCode::ResourceLimitExceeded,
                    "argument and result limits remain observable");
        }
    }
}

void testImmediateReflectedMethodCall()
{
    using arp::reflection::registration::class_;

    struct Pose {
        int x = 0;
    };

    struct Receiver {
        int value = 0;
        Pose pose{42};
        mutable std::uint64_t chargedAtCall = 0;

        int combine(int first, int second) const
        {
            if (const auto quota = arp::core::currentCpuMemoryQuota())
                chargedAtCall = quota->liveBytes();
            if (first < 0)
                throw std::runtime_error("native exception");
            return value + first * 10 + second;
        }
    };

    auto pose = class_<Pose>("ImmediatePose");
    pose.construct<>().property("x", &Pose::x);
    auto reflected = class_<Receiver>("ImmediateReflectedReceiver");
    reflected.property("value", &Receiver::value)
        .property("pose", &Receiver::pose)
        .method("combine", &Receiver::combine);
    ScriptPluginRegistrar registrar("immediate_reflection");
    require(registrar.bindType("ImmediatePose", pose.info()), "bind pose value");
    require(
        registrar.bindType("ImmediateReflectedReceiver", reflected.info()), "bind receiver type");
    ModuleRegistry registry;
    require(registry.installPluginModule("immediate_reflection", registrar.build()),
        "install receiver type");
    {
        Receiver receiver;
        receiver.value = 13;
        const auto reference = Value::native_reference(&receiver);
        auto read = ScriptSemanticRuntime::findField(reference, "value");
        require(read.ok(), "native field lookup succeeds");
        requireInt(read.value, 13, "native getter reads the live receiver");
        auto missing = ScriptSemanticRuntime::findField(reference, "absent");
        require(missing.ok() && missing.value.is_undefined(), "missing native field is undefined");
        auto callable = ScriptSemanticRuntime::findField(reference, "combine");
        require(callable.ok() && callable.value.is<arp::reflection::function>(),
            "native method lookup preserves the unbound function");
        auto alias = reference;
        alias.invalidate_native_reference();
        auto stale = ScriptSemanticRuntime::findField(reference, "value");
        require(stale.ok() && stale.value.is_undefined(), "invalidated native field is not read");
    }
    const auto badRead =
        test::buildInterpreter("from immediate_reflection import ImmediateReflectedReceiver\n"
                               "def run(receiver: ImmediateReflectedReceiver) -> int:\n"
                               "    return receiver.pose().x\n",
            "property-call.arp",
            "property-call",
            &registry);
    require(badRead.error.code == ScriptDiagnosticCode::NotCallable
            && badRead.error.message.find("pose") != arp::core::pmr::String::npos,
        "calling a class-valued property cannot silently construct a fresh instance");
    const auto read =
        test::buildInterpreter("import immediate_reflection as api\n"
                               "from immediate_reflection import ImmediateReflectedReceiver\n"
                               "def run(receiver: ImmediateReflectedReceiver) -> int:\n"
                               "    return receiver.pose.x + api.ImmediatePose().x\n",
            "property-read.arp",
            "property-read",
            &registry);
    require(read.ok(), "a module-qualified reflected constructor remains callable");
    if (read.ok()) {
        Receiver receiver;
        Vm vm;
        vm.setModuleRegistry(&registry);
        VmError error;
        auto result =
            vm.runFunctionByName(read.program, "run", {Value::native_reference(&receiver)}, &error);
        require(error.code == ScriptDiagnosticCode::None, "property and constructor execute");
        requireInt(result, 42, "class property preserves receiver state");
    }
    const auto compiled =
        test::buildInterpreter("from immediate_reflection import ImmediateReflectedReceiver\n"
                               "def run(receiver: ImmediateReflectedReceiver, first: int) -> int:\n"
                               "    receiver.value = 9\n"
                               "    return receiver.combine(first, 3)\n",
            "immediate-reflection.arp",
            "immediate-reflection",
            &registry);
    require(compiled.ok(), "immediate reflected call compiles");
    ValidatedInterpreterProgram validated;
    require(ValidatedInterpreterProgram::create(compiled.program, validated).ok(),
        "immediate reflected call validates");
    const auto& program = validated.program();
    const int index = program.funcIndex.at("run");
    const auto& code = program.functions[index].code;
    require(std::adjacent_find(code.begin(),
                code.end(),
                [](const auto& load, const auto& call) {
                    return load.op == Opcode::LoadField && load.s == "combine"
                        && call.op == Opcode::CallValue;
                })
            != code.end(),
        "fixture exercises the adjacent instructions");
    Vm reference, optimized;
    reference.setModuleRegistry(&registry);
    optimized.setModuleRegistry(&registry);
    require(optimized.bindProgram(validated).ok(), "bind the validated reflected call");
    for (int first : {2, -1}) {
        for (int budget = 0; budget <= static_cast<int>(code.size()); ++budget) {
            Receiver left, right;
            const auto leftRef = Value::native_reference(&left);
            const auto rightRef = Value::native_reference(&right);
            reference.setInstructionBudget(budget);
            optimized.setInstructionBudget(budget);
            VmError referenceError, optimizedError;
            const auto expected =
                reference.runFunction(program, index, {leftRef, Value{first}}, &referenceError);
            const auto actual =
                optimized.runFunction(program, index, {rightRef, Value{first}}, &optimizedError);
            require(referenceError.code == optimizedError.code
                    && referenceError.message == optimizedError.message
                    && referenceError.traceback == optimizedError.traceback
                    && left.value == right.value,
                "immediate reflected call preserves limits, side effects and traceback");
            if (referenceError.code == ScriptDiagnosticCode::None) {
                requireInt(expected, 32, "reference call receives ordered arguments");
                requireInt(actual, 32, "optimized call receives ordered arguments");
            }
        }
    }
    // Compare warmed, quota-bound execution against unfused bytecode, including
    // the point where the receiver could first observe a native side effect.
    reference.setInstructionBudget(-1);
    optimized.setInstructionBudget(-1);
    auto quotaCall = [&](Vm& vm,
                         Receiver& target,
                         int first,
                         std::uint64_t limit,
                         VmError& failure,
                         std::uint64_t& allocations) {
        auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(limit);
        vm.setMemoryQuota(quota);
        const arp::core::pmr::Vector<Value> args{Value::native_reference(&target), Value{first}};
        const auto before = arp::core::defaultCpuAllocator().stats().allocationCount;
        {
            // A thrown host call may retain its charged diagnostic until the
            // error itself dies. Copy it out before checking for leaked bytes.
            VmError observed;
            const auto value = vm.runFunction(program, index, args, &observed);
            allocations = arp::core::defaultCpuAllocator().stats().allocationCount - before;
            failure = observed;
            if (failure.code == ScriptDiagnosticCode::None)
                requireInt(value, 32, "quota-bound reflected return value");
        }
        vm.setMemoryQuota(nullptr);
        require(quota->liveBytes() == 0, "temporary reflected call charges retire");
        return quota->peakBytes();
    };
    std::uint64_t required = 0;
    for (int scenario = 0; scenario < 3; ++scenario) {
        const auto limit = scenario == 2 ? required - 1 : 1u << 20u;
        const int first = scenario == 1 ? -1 : 2;
        Receiver left, right;
        VmError rawError, fastError;
        std::uint64_t rawAllocations, fastAllocations;
        const auto rawPeak = quotaCall(reference, left, first, limit, rawError, rawAllocations);
        const auto fastPeak = quotaCall(optimized, right, first, limit, fastError, fastAllocations);
        require(rawError.code == fastError.code && rawError.message == fastError.message
                && rawError.traceback == fastError.traceback && left.value == right.value
                && left.chargedAtCall == right.chargedAtCall && rawPeak == fastPeak,
            "fused calls preserve quota, diagnostic and mutation boundaries");
        if (scenario == 0) {
            required = left.chargedAtCall;
            require(required > 1 && rawError.code == ScriptDiagnosticCode::None
                    && fastAllocations + 3 <= rawAllocations,
                "quota-bound immediate call avoids binding and argument buffer allocations");
        } else if (scenario == 1) {
            require(rawError.code == ScriptDiagnosticCode::HostError && left.chargedAtCall,
                "throwing native call observes the same binding charge");
        } else {
            require(
                rawError.code == ScriptDiagnosticCode::ResourceLimitExceeded && !left.chargedAtCall,
                "insufficient binding and argument budget rejects before the native call");
        }
    }
    reflected.method("combine", [](const Receiver& receiver, int first, int second) {
        return receiver.value + first + second;
    });
    Receiver receiver;
    const auto live = Value::native_reference(&receiver);
    VmError error;
    optimized.setInstructionBudget(-1);
    auto result = optimized.runFunction(program, index, {live, Value{2}}, &error);
    require(error.code == ScriptDiagnosticCode::None, "reflection replacement dispatch succeeds");
    requireInt(result, 14, "immediate call sees replacement and forwards static receiver");
    receiver.value = 0;
    live.invalidate_native_reference();
    error = {};
    result = optimized.runFunction(program, index, {live, Value{2}}, &error);
    require(result.is_undefined() && receiver.value == 0,
        "expired native receiver cannot invoke the member or property setter");

    // A lookup may override a registered method per receiver. Never reuse
    // the function observed at the previous invocation of this bytecode.
    const Value overrideMethod{arp::reflection::function(
        "overrideCombine", [](const Receiver& target, int first, int second) {
            return target.value + first - second;
        })};
    reflected.method("__getitem__",
        [overrideMethod](const Receiver& target, const arp::core::pmr::String& name) -> Value {
            if (name != "combine")
                return Value::undefined();
            if (target.pose.x < 0)
                throw std::runtime_error("native getter failure");
            return target.pose.x == 0 ? overrideMethod : Value::undefined();
        });
    Receiver dynamic;
    const auto dynamicRef = Value::native_reference(&dynamic);
    for (int selector : {0, 1, -1, 0}) {
        dynamic.pose.x = selector;
        error = {};
        result = optimized.runFunction(program, index, {dynamicRef, Value{2}}, &error);
        if (selector < 0)
            require(result.is_undefined() && error.code == ScriptDiagnosticCode::HostError
                    && error.message == "field getter threw",
                "getter diagnostics precede method binding");
        else {
            require(error.code == ScriptDiagnosticCode::None, "dynamic method lookup succeeds");
            requireInt(result, selector == 0 ? 8 : 14, "getter or registered method selected");
        }
    }
}

void testBitwiseAndShift()
{
    // 0xF0 & 0x0F == 0; 1 << 4 == 16; 256 >> 3 == 32
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 0;
    fn.maxStack = 2;
    // 1 << 4
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    fn.code.emplace_back(Opcode::ShiftLeft);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "shift ok");
    requireInt(result.value, 16, "1 << 4 == 16");
}

void testFastPathLocalAddIntConst()
{
    // var x = 5; x += 3 (via LocalAddIntConst); return x -> 8
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 1;
    fn.maxStack = 1;
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 5);
    fn.code.emplace_back(Opcode::StoreLocal, 0);
    fn.code.emplace_back(Opcode::LocalAddIntConst, 0, 0, 3);
    fn.code.emplace_back(Opcode::LoadLocal, 0);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "fastpath LocalAddIntConst ok");
    requireInt(result.value, 8, "5+3(fast) == 8");
}

void testDictConstruction()
{
    // {"a": 1, "b": 2}, len == 2, dict["b"] == 2
    Program program;
    Function& fn = program.functions.emplace_back("main");
    fn.params = 0;
    fn.results = 1;
    fn.locals = 1;
    fn.maxStack = 4;
    // Push "a", 1, "b", 2, MakeDict 2
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String("a", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String("b", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::LoadInt, 0, 0, 2);
    fn.code.emplace_back(Opcode::MakeDict, 0, 2);
    fn.code.emplace_back(Opcode::StoreLocal, 0);
    // dict["b"]
    fn.code.emplace_back(Opcode::LoadLocal, 0);
    fn.code.emplace_back(Opcode::LoadString,
        0,
        0,
        0,
        arp::core::pmr::String("b", &arp::core::defaultCpuMemoryResource()));
    fn.code.emplace_back(Opcode::LoadIndex);
    fn.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;

    auto result = runProgram(program);
    require(result.ok(), "dict ok");
    requireInt(result.value, 2, "dict['b'] == 2");
}

void testGeneratorAwaitContinuation(arp::core::storage::Storage storage = {})
{
    Program program;
    Function& generator = program.functions.emplace_back("generator_await");
    generator.params = 1;
    generator.locals = 1;
    generator.maxStack = 1;
    generator.isGenerator = true;
    generator.code.emplace_back(Opcode::LoadLocal, 0);
    generator.code.emplace_back(Opcode::Await);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 9);
    generator.code.emplace_back(Opcode::Return, 1);

    Function& maker = program.functions.emplace_back("make_generator_await");
    maker.params = 1;
    maker.locals = 1;
    maker.maxStack = 1;
    maker.code.emplace_back(Opcode::LoadLocal, 0);
    maker.code.emplace_back(Opcode::Call, 0, 1);
    maker.code.emplace_back(Opcode::Return, 1);

    bool ready = false;
    ScriptAwaitable awaitable;
    awaitable.poll = [&ready](Value& value, arp::core::pmr::String&) {
        if (!ready)
            return ScriptAwaitStatus::Pending;
        value = makeInt(77);
        return ScriptAwaitStatus::Ready;
    };
    arp::core::pmr::Vector<Value> args{&arp::core::defaultCpuMemoryResource()};
    args.push_back(Value{awaitable});

    Vm vm(std::move(storage));
    VmError error;
    Value generatorValue = vm.runFunction(program, 1, args, &error);
    require(error.code == ScriptDiagnosticCode::None && generatorValue.is<ScriptGenerator>(),
        "VM generator-await function materializes a generator");
    auto* state = generatorValue.ptr<ScriptGenerator>();
    int value = 0;
    require(isNil(vm.resumeGeneratorValue(*state, error))
            && error.code == ScriptDiagnosticCode::Suspended && state->suspendedFrame != nullptr,
        "VM generator stores a pending await continuation");
    require(isNil(vm.resumeGeneratorValue(*state, error))
            && error.code == ScriptDiagnosticCode::Suspended,
        "VM generator await remains pending without replay");
    ready = true;
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), value) && value == 77
            && error.code == ScriptDiagnosticCode::None && state->suspendedFrame == nullptr,
        "VM generator resumes through await and yields its result");
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), value) && value == 9
            && error.code == ScriptDiagnosticCode::None && state->done,
        "VM generator continues after an awaited yield");
}

void testGeneratorFailedAwaitUnwindsCallerHandler(arp::core::storage::Storage storage = {})
{
    Program program;
    Function& awaitChild = program.functions.emplace_back("await_child");
    awaitChild.params = 1;
    awaitChild.locals = 1;
    awaitChild.maxStack = 1;
    awaitChild.results = 1;
    awaitChild.code.emplace_back(Opcode::LoadLocal, 0);
    awaitChild.code.emplace_back(Opcode::Await);
    awaitChild.code.emplace_back(Opcode::Return, 1);

    // The await lives in an ordinary callee. A failed poll must discard that
    // child frame, inject into the generator caller's handler, and continue
    // without replaying the awaitable.
    Function& generator = program.functions.emplace_back("caller_handler");
    generator.params = 1;
    generator.locals = 1;
    generator.maxStack = 1;
    generator.results = 1;
    generator.isGenerator = true;
    generator.code.emplace_back(Opcode::PushHandler, 7);
    generator.code.emplace_back(Opcode::LoadLocal, 0);
    generator.code.emplace_back(Opcode::Call, 0, 1);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::PopHandler);
    generator.code.emplace_back(Opcode::Jump, 10);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, -1);
    generator.code.emplace_back(Opcode::Pop);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 99);
    generator.code.emplace_back(Opcode::Return, 1);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
    generator.code.emplace_back(Opcode::Return, 1);

    Function& maker = program.functions.emplace_back("make_caller_handler");
    maker.params = 1;
    maker.locals = 1;
    maker.maxStack = 1;
    maker.results = 1;
    maker.code.emplace_back(Opcode::LoadLocal, 0);
    maker.code.emplace_back(Opcode::Call, 1, 1);
    maker.code.emplace_back(Opcode::Return, 1);

    bool failed = false;
    int polls = 0;
    ScriptAwaitable awaitable;
    awaitable.poll = [&failed, &polls](Value&, arp::core::pmr::String& diagnostics) {
        ++polls;
        if (!failed)
            return ScriptAwaitStatus::Pending;
        diagnostics = "caller handler await failed";
        return ScriptAwaitStatus::Failed;
    };
    arp::core::pmr::Vector<Value> args{&arp::core::defaultCpuMemoryResource()};
    args.push_back(Value{awaitable});

    Vm vm(std::move(storage));
    VmError error;
    Value value = vm.runFunction(program, 2, args, &error);
    require(error.code == ScriptDiagnosticCode::None && value.is<ScriptGenerator>(),
        "failed-await caller fixture creates a generator");
    auto* state = value.ptr<ScriptGenerator>();
    require(isNil(vm.resumeGeneratorValue(*state, error))
            && error.code == ScriptDiagnosticCode::Suspended && state->suspendedFrame != nullptr
            && state->suspendedCallers.size() == 1u && polls == 1,
        "failed-await caller fixture retains child and generator frames");

    failed = true;
    int result = 0;
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), result) && result == 99
            && error.code == ScriptDiagnosticCode::None && state->done && polls == 2,
        "failed await unwinds into the generator caller handler without replay");
}

void testGlobalStorageBindingLifetime()
{
    auto program = arp::core::makeShared<Program>();
    program->globalCount = 1;
    Function& main = program->functions.emplace_back("main");
    main.maxStack = 1;
    main.code.emplace_back(Opcode::LoadGlobal, 0);
    main.code.emplace_back(Opcode::Return, 1);
    program->entry = 0;
    program->funcIndex["main"] = 0;
    arp::core::pmr::Vector<Value> shared{&arp::core::defaultCpuMemoryResource()};
    shared.push_back(makeInt(9));
    Vm vm;
    vm.setSharedGlobals(&shared);
    const auto expect = [&](int value) {
        VmError error;
        const auto result = vm.run(*program, &error);
        require(error.code == ScriptDiagnosticCode::None, "bound global access succeeds");
        requireInt(result, value, "global read follows the current program binding");
    };
    auto storage = arp::core::makeShared<ScriptModuleGlobalStorage>();
    storage->values.push_back(makeInt(42));
    storage->initialized = true;
    std::weak_ptr<ScriptModuleGlobalStorage> previous = storage;
    vm.setProgramGlobalStorage(program, storage);
    storage.reset();
    expect(42);
    storage = arp::core::makeShared<ScriptModuleGlobalStorage>();
    storage->values.push_back(makeInt(73));
    storage->initialized = true;
    vm.setProgramGlobalStorage(program, storage, true);
    require(previous.expired(), "rebinding releases owned storage");
    expect(73);
    storage.reset();
    expect(9);
}

void testProgramOwnerAcrossHostReentry()
{
    auto program = arp::core::makeShared<Program>();
    program->globalCount = 1;
    program->entry = 0;
    program->funcIndex["main"] = 0;
    auto& main = program->functions.emplace_back("main");
    main.maxStack = 1;
    main.code.emplace_back(Opcode::LoadGlobal, 0);
    main.code.emplace_back(Opcode::CallValue, 0, 0);
    main.code.emplace_back(Opcode::Return, 1);
    main.id = "arp-fn:test/main";
    program->functions.push_back(main);
    program->functions.back().name = "inner";
    program->functions.back().id = "arp-fn:test/inner";
    program->funcIndex["inner"] = 1;
    auto globals = arp::core::makeShared<ScriptModuleGlobalStorage>();
    Vm vm;
    vm.setProgramGlobalStorage(program, globals);
    long outer = 0, inner = 0, restored = 0;
    bool nested = false;
    globals->values.push_back(Value{HostCallable{[&](const arp::core::pmr::Vector<Value>&) {
        if (nested) {
            inner = program.use_count();
            return makeInt(37);
        }
        outer = program.use_count();
        nested = true;
        VmError error;
        auto value = vm.runFunction(*program, 1, {}, &error);
        nested = false;
        restored = program.use_count();
        require(error.code == ScriptDiagnosticCode::None, "nested host reentry succeeds");
        return value;
    }}});
    VmError error;
    VmTimingScope::Totals parent, child;
    VmTimingScope::Entries entries{{"arp-fn:test/main", {}}, {"arp-fn:test/inner", {}}};
    VmTimingScope::Entries wrong{{"arp-fn:test/moved", {}}};
    const auto start = std::chrono::steady_clock::now();
    {
        VmTimingScope timing(parent, &entries);
        {
            VmTimingScope nestedTiming(child, &wrong);
            vm.runProcedure(*program, 0, {}, error);
        }
        vm.runProcedure(*program, 0, {}, error);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start)
                             .count();
    std::uint64_t accounted = 0;
    for (const auto* costs : {&parent, &child}) {
        require(costs->outside.visits == 1 && costs->entry.visits == 2
                && costs->bytecode.visits == 2 && costs->host.visits == 2
                && costs->reflection.visits == 0,
            "nested scopes and host reentry count each call once");
        accounted += costs->outside.nanoseconds + costs->entry.nanoseconds
            + costs->bytecode.nanoseconds + costs->host.nanoseconds;
    }
    require(accounted <= static_cast<std::uint64_t>(elapsed), "elapsed time is not counted twice");
    require(!wrong[0].totals.entry.visits && !wrong[0].totals.host.visits,
        "unknown and mismatched function IDs are never attributed to stale entries");
    for (const auto& row : entries)
        require(row.totals.entry.visits == 1 && row.totals.bytecode.visits == 1
                && row.totals.host.visits == 1 && row.totals.outside.visits == 0,
            "reentry starts a new entry and restores its parent on return");
    for (auto phase : {&VmTimingScope::Totals::entry,
             &VmTimingScope::Totals::bytecode,
             &VmTimingScope::Totals::host})
        require((entries[0].totals.*phase).nanoseconds + (entries[1].totals.*phase).nanoseconds
                == (parent.*phase).nanoseconds,
            "entry costs exactly partition the enclosing scope");
    require(error.code == ScriptDiagnosticCode::None, "bound procedure returns");
    const auto idle = program.use_count();
    requireInt(vm.runFunction(*program, 0, {}, &error), 37, "nested entry publishes its result");
    require(parent.host.visits == 2 && child.host.visits == 2,
        "unscoped calls cannot modify previous measurements");
    require(
        outer == idle + 1 && inner == outer + 1 && restored == outer && program.use_count() == idle,
        "one retained program per active frame, restored on exit");
}

void testMetadataHostCallableWrongArity()
{
    HostCallableContract contract;
    contract.bindingId = "vm.host.v1";
    contract.signatureHash = "sha256:vm-host";
    contract.fixedArity = 1;
    contract.lifetimeVersion = 1;
    int calls = 0;
    Program program;
    Function& main = program.functions.emplace_back("main");
    main.maxStack = 1;
    main.code.emplace_back(Opcode::LoadGlobal, 0);
    main.code.emplace_back(Opcode::CallValue, 0, 0);
    main.code.emplace_back(Opcode::Return, 1);
    program.entry = 0;
    program.funcIndex["main"] = 0;
    arp::core::pmr::Vector<Value> globals{&arp::core::defaultCpuMemoryResource()};
    globals.push_back(Value{HostCallable{[&calls](const arp::core::pmr::Vector<Value>&) {
                                             ++calls;
                                             return makeInt(1);
                                         },
        contract}});
    Vm vm;
    vm.setSharedGlobals(&globals);
    VmError error;
    vm.run(program, &error);
    require(error.code == ScriptDiagnosticCode::WrongArgCount && calls == 0,
        "Interpreter metadata-bound HostCallable rejects wrong arity before invocation");
}

void testGeneratorSendAndClose()
{
    Program program;
    Function& generator = program.functions.emplace_back("generator_send");
    generator.locals = 1;
    generator.maxStack = 1;
    generator.isGenerator = true;
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::StoreLocal, 0);
    generator.code.emplace_back(Opcode::LoadLocal, 0);
    generator.code.emplace_back(Opcode::Return, 1);
    Function& maker = program.functions.emplace_back("make_generator_send");
    maker.locals = 1;
    maker.maxStack = 1;
    maker.code.emplace_back(Opcode::Call, 0, 0);
    maker.code.emplace_back(Opcode::Return, 1);

    Vm vm;
    VmError error;
    Value value = vm.runFunction(program, 1, {}, &error);
    require(error.code == ScriptDiagnosticCode::None && value.is<ScriptGenerator>(),
        "VM generator send fixture creates a generator");
    auto* state = value.ptr<ScriptGenerator>();
    int result = 0;
    require(isNil(vm.resumeGeneratorValueSend(*state, makeInt(1), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM generator send rejects the first resume deterministically");
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), result) && result == 7
            && error.code == ScriptDiagnosticCode::None,
        "VM generator send fixture yields before input");
    require(tryGetInt(vm.resumeGeneratorValueSend(*state, makeInt(42), error), result)
            && result == 42 && error.code == ScriptDiagnosticCode::None,
        "VM generator send injects one value at the yield boundary");
    vm.closeGenerator(*state);
    require(isNil(vm.resumeGeneratorValue(*state, error))
            && error.code == ScriptDiagnosticCode::None && state->done,
        "VM generator close exhausts and discards continuation state");

    Program delegatedProgram;
    Function& delegated = delegatedProgram.functions.emplace_back("delegated");
    delegated.locals = 0;
    delegated.maxStack = 1;
    delegated.isGenerator = true;
    delegated.hasYieldFrom = true;
    delegated.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    delegated.code.emplace_back(Opcode::Yield);
    delegated.code.emplace_back(Opcode::Return, 0);
    Function& delegatedMaker = delegatedProgram.functions.emplace_back("delegated_maker");
    delegatedMaker.locals = 0;
    delegatedMaker.maxStack = 1;
    delegatedMaker.code.emplace_back(Opcode::Call, 0, 0);
    delegatedMaker.code.emplace_back(Opcode::Return, 1);
    Vm delegatedVm;
    Value delegatedValue = delegatedVm.runFunction(delegatedProgram, 1, {}, &error);
    require(error.code == ScriptDiagnosticCode::None && delegatedValue.is<ScriptGenerator>(),
        "VM delegated generator fixture creates a generator");
    auto* delegatedState = delegatedValue.ptr<ScriptGenerator>();
    require(tryGetInt(delegatedVm.resumeGeneratorValue(*delegatedState, error), result)
            && result == 1 && error.code == ScriptDiagnosticCode::None,
        "VM delegated generator yields before send forwarding");
    require(isNil(delegatedVm.resumeGeneratorValueSend(*delegatedState, makeInt(42), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM delegated generator rejects child send forwarding deterministically");

    Program forwardingProgram;
    Function& child = forwardingProgram.functions.emplace_back("child_forward");
    child.locals = 1;
    child.maxStack = 1;
    child.isGenerator = true;
    child.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    child.code.emplace_back(Opcode::Yield);
    child.code.emplace_back(Opcode::StoreLocal, 0);
    child.code.emplace_back(Opcode::LoadInt, 0, 0, 5);
    child.code.emplace_back(Opcode::Yield);
    child.code.emplace_back(Opcode::LoadLocal, 0);
    child.code.emplace_back(Opcode::Return, 1);
    Function& parent = forwardingProgram.functions.emplace_back("parent_forward");
    parent.locals = 3;
    parent.maxStack = 1;
    parent.isGenerator = true;
    parent.hasYieldFrom = true;
    parent.code.emplace_back(Opcode::Call, 0, 0);
    parent.code.emplace_back(Opcode::RangeInit, 0, 1);
    parent.code.emplace_back(Opcode::RangeNext, 0, 1, packRangeTargets(-1, 2));
    parent.code.emplace_back(Opcode::JumpIfFalse, 7);
    parent.code.emplace_back(Opcode::LoadLocal, 2);
    parent.code.emplace_back(Opcode::Yield);
    parent.code.emplace_back(Opcode::Jump, 2);
    parent.code.emplace_back(Opcode::LoadInt, 0, 0, 6);
    parent.code.emplace_back(Opcode::Return, 1);
    addDelegationSite(parent, 0, 1, 2, 3, 4, 5, 6, 7);
    Function& forwardingMaker = forwardingProgram.functions.emplace_back("make_parent_forward");
    forwardingMaker.maxStack = 1;
    forwardingMaker.code.emplace_back(Opcode::Call, 1, 0);
    forwardingMaker.code.emplace_back(Opcode::Return, 1);
    Vm forwardingVm;
    error = VmError{};
    Value forwardingValue = forwardingVm.runFunction(forwardingProgram, 2, {}, &error);
    auto* forwardingState = forwardingValue.ptr<ScriptGenerator>();
    require(tryGetInt(forwardingVm.resumeGeneratorValue(*forwardingState, error), result)
            && result == 4 && error.code == ScriptDiagnosticCode::None,
        "VM yield from forwarding fixture yields the child value");
    require(tryGetInt(
                forwardingVm.resumeGeneratorValueSend(*forwardingState, makeInt(42), error), result)
            && result == 5 && error.code == ScriptDiagnosticCode::None,
        "VM yield from forwards send() to the delegated child");
    require(tryGetInt(forwardingVm.resumeGeneratorValue(*forwardingState, error), result)
            && result == 6 && error.code == ScriptDiagnosticCode::None && forwardingState->done,
        "VM yield from continues after delegated child exhaustion");

    error = VmError{};
    Value throwValue = forwardingVm.runFunction(forwardingProgram, 2, {}, &error);
    auto* throwState = throwValue.ptr<ScriptGenerator>();
    require(tryGetInt(forwardingVm.resumeGeneratorValue(*throwState, error), result) && result == 4
            && error.code == ScriptDiagnosticCode::None,
        "VM yield from throw fixture yields before forwarding");
    require(isNil(forwardingVm.resumeGeneratorValueThrow(
                *throwState, makeString(std::string_view("child-error")), error))
            && error.code == ScriptDiagnosticCode::UserRaise && error.message == "child-error",
        "VM yield from forwards throw() to the delegated child");

    error = VmError{};
    Value closeValue = forwardingVm.runFunction(forwardingProgram, 2, {}, &error);
    auto* closeState = closeValue.ptr<ScriptGenerator>();
    require(tryGetInt(forwardingVm.resumeGeneratorValue(*closeState, error), result) && result == 4
            && error.code == ScriptDiagnosticCode::None,
        "VM yield from close fixture yields before closing");
    auto* closeChild = asScriptGenerator(closeState->frame.locals[0]);
    forwardingVm.closeGenerator(*closeState);
    require(closeState->done && closeChild != nullptr && closeChild->done,
        "VM yield from close() forwards close to the delegated child");

    Program delegatedAwaitProgram;
    delegatedAwaitProgram.globalCount = 1;
    Function& awaitChild = delegatedAwaitProgram.functions.emplace_back("delegated_await_child");
    awaitChild.params = 1;
    awaitChild.locals = 1;
    awaitChild.maxStack = 1;
    awaitChild.isGenerator = true;
    awaitChild.code.emplace_back(Opcode::LoadLocal, 0);
    awaitChild.code.emplace_back(Opcode::Await);
    awaitChild.code.emplace_back(Opcode::Yield);
    awaitChild.code.emplace_back(Opcode::LoadInt, 0, 0, 99);
    awaitChild.code.emplace_back(Opcode::Return, 1);
    Function& awaitParent = delegatedAwaitProgram.functions.emplace_back("delegated_await_parent");
    awaitParent.locals = 3;
    awaitParent.maxStack = 1;
    awaitParent.isGenerator = true;
    awaitParent.hasYieldFrom = true;
    awaitParent.code.emplace_back(Opcode::LoadGlobal, 0);
    awaitParent.code.emplace_back(Opcode::RangeInit, 0, 1);
    awaitParent.code.emplace_back(Opcode::RangeNext, 0, 1, packRangeTargets(-1, 2));
    awaitParent.code.emplace_back(Opcode::JumpIfFalse, 8);
    awaitParent.code.emplace_back(Opcode::LoadLocal, 2);
    awaitParent.code.emplace_back(Opcode::Yield);
    awaitParent.code.emplace_back(Opcode::Jump, 2);
    awaitParent.code.emplace_back(Opcode::LoadInt, 0, 0, 77);
    awaitParent.code.emplace_back(Opcode::Return, 1);
    addDelegationSite(awaitParent, 0, 1, 2, 3, 4, 5, 6, 8);
    Function& awaitChildMaker =
        delegatedAwaitProgram.functions.emplace_back("make_delegated_await_child");
    awaitChildMaker.params = 1;
    awaitChildMaker.locals = 1;
    awaitChildMaker.maxStack = 1;
    awaitChildMaker.code.emplace_back(Opcode::LoadLocal, 0);
    awaitChildMaker.code.emplace_back(Opcode::Call, 0, 1);
    awaitChildMaker.code.emplace_back(Opcode::Return, 1);
    Function& awaitParentMaker =
        delegatedAwaitProgram.functions.emplace_back("make_delegated_await_parent");
    awaitParentMaker.maxStack = 1;
    awaitParentMaker.code.emplace_back(Opcode::Call, 1, 0);
    awaitParentMaker.code.emplace_back(Opcode::Return, 1);

    std::size_t delegatedAwaitPolls = 0u;
    ScriptAwaitable delegatedAwaitable;
    delegatedAwaitable.poll = [&delegatedAwaitPolls](Value&, arp::core::pmr::String&) {
        ++delegatedAwaitPolls;
        return ScriptAwaitStatus::Pending;
    };
    delegatedAwaitable.inject = [](ScriptAwaitInjectionKind kind,
                                    const Value& value,
                                    Value& result,
                                    arp::core::pmr::String&) {
        if (kind != ScriptAwaitInjectionKind::Send && kind != ScriptAwaitInjectionKind::Throw)
            return ScriptAwaitInjectionStatus::Rejected;
        int injected = 0;
        if (!tryGetInt(value, injected))
            return ScriptAwaitInjectionStatus::Failed;
        result = makeInt(injected + 1);
        return ScriptAwaitInjectionStatus::Ready;
    };
    arp::core::pmr::Vector<Value> awaitChildArgs{&arp::core::defaultCpuMemoryResource()};
    awaitChildArgs.push_back(Value{std::move(delegatedAwaitable)});
    Vm delegatedAwaitVm;
    error = VmError{};
    Value awaitChildValue =
        delegatedAwaitVm.runFunction(delegatedAwaitProgram, 2, awaitChildArgs, &error);
    require(error.code == ScriptDiagnosticCode::None && awaitChildValue.is<ScriptGenerator>(),
        "VM delegated-await fixture creates an Interpreter child");
    arp::core::pmr::Vector<Value> awaitGlobals{&arp::core::defaultCpuMemoryResource()};
    awaitGlobals.push_back(std::move(awaitChildValue));
    delegatedAwaitVm.setSharedGlobals(&awaitGlobals);
    Value awaitParentValue = delegatedAwaitVm.runFunction(delegatedAwaitProgram, 3, {}, &error);
    require(error.code == ScriptDiagnosticCode::None && awaitParentValue.is<ScriptGenerator>(),
        "VM delegated-await fixture creates an Interpreter parent");
    auto* awaitParentState = awaitParentValue.ptr<ScriptGenerator>();
    require(isNil(delegatedAwaitVm.resumeGeneratorValue(*awaitParentState, error))
            && error.code == ScriptDiagnosticCode::Suspended && delegatedAwaitPolls == 1u
            && awaitParentState->delegatedChildPending
            && awaitParentState->delegatedPendingYieldPc == 5,
        "VM yield from preserves a pending child await without replay");
    const Value delegatedAwaitSend =
        delegatedAwaitVm.resumeGeneratorValueSend(*awaitParentState, makeInt(41), error);
    require(tryGetInt(delegatedAwaitSend, result) && result == 42
            && error.code == ScriptDiagnosticCode::None && delegatedAwaitPolls == 1u
            && !awaitParentState->delegatedChildPending
            && awaitParentState->delegatedPendingYieldPc < 0,
        "VM yield from forwards send() into a pending child await once");
    delegatedAwaitVm.closeGenerator(*awaitParentState);
    require(awaitParentState->done && asScriptGenerator(awaitGlobals[0]) != nullptr
            && asScriptGenerator(awaitGlobals[0])->done,
        "VM yield from close() closes a child with a pending await");

    delegatedAwaitPolls = 0u;
    ScriptAwaitable throwAwaitable;
    throwAwaitable.poll = [&delegatedAwaitPolls](Value&, arp::core::pmr::String&) {
        ++delegatedAwaitPolls;
        return ScriptAwaitStatus::Pending;
    };
    throwAwaitable.inject = [](ScriptAwaitInjectionKind kind,
                                const Value& value,
                                Value& result,
                                arp::core::pmr::String&) {
        if (kind != ScriptAwaitInjectionKind::Throw)
            return ScriptAwaitInjectionStatus::Rejected;
        int injected = 0;
        if (!tryGetInt(value, injected))
            return ScriptAwaitInjectionStatus::Failed;
        result = makeInt(injected + 1);
        return ScriptAwaitInjectionStatus::Ready;
    };
    arp::core::pmr::Vector<Value> throwAwaitArgs{&arp::core::defaultCpuMemoryResource()};
    throwAwaitArgs.push_back(Value{std::move(throwAwaitable)});
    Vm delegatedThrowVm;
    error = VmError{};
    Value throwAwaitChild =
        delegatedThrowVm.runFunction(delegatedAwaitProgram, 2, throwAwaitArgs, &error);
    arp::core::pmr::Vector<Value> throwAwaitGlobals{&arp::core::defaultCpuMemoryResource()};
    throwAwaitGlobals.push_back(std::move(throwAwaitChild));
    delegatedThrowVm.setSharedGlobals(&throwAwaitGlobals);
    Value throwAwaitParent = delegatedThrowVm.runFunction(delegatedAwaitProgram, 3, {}, &error);
    auto* throwAwaitState = throwAwaitParent.ptr<ScriptGenerator>();
    require(
        tryGetInt(delegatedThrowVm.resumeGeneratorValue(*throwAwaitState, error), result) == false
            && error.code == ScriptDiagnosticCode::Suspended && delegatedAwaitPolls == 1u,
        "VM delegated-await throw fixture reaches pending child state");
    const Value delegatedAwaitThrow =
        delegatedThrowVm.resumeGeneratorValueThrow(*throwAwaitState, makeInt(4), error);
    require(tryGetInt(delegatedAwaitThrow, result) && result == 5
            && error.code == ScriptDiagnosticCode::None && delegatedAwaitPolls == 1u,
        "VM yield from forwards throw() into a pending child await once");

    Program collectionProgram;
    Function& collectionChild = collectionProgram.functions.emplace_back("collection_child");
    collectionChild.maxStack = 2;
    collectionChild.code.emplace_back(Opcode::LoadInt, 0, 0, 4);
    collectionChild.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
    collectionChild.code.emplace_back(Opcode::MakeList, 0, 2);
    collectionChild.code.emplace_back(Opcode::Return, 1);
    Function& collectionParent = collectionProgram.functions.emplace_back("collection_parent");
    collectionParent.locals = 3;
    collectionParent.maxStack = 3;
    collectionParent.isGenerator = true;
    collectionParent.hasYieldFrom = true;
    collectionParent.code.emplace_back(Opcode::PushHandler, 11);
    collectionParent.code.emplace_back(Opcode::Call, 0, 0);
    collectionParent.code.emplace_back(Opcode::RangeInit, 0, 1);
    collectionParent.code.emplace_back(Opcode::RangeNext, 0, 1, packRangeTargets(-1, 2));
    collectionParent.code.emplace_back(Opcode::JumpIfFalse, 8);
    collectionParent.code.emplace_back(Opcode::LoadLocal, 2);
    collectionParent.code.emplace_back(Opcode::Yield);
    collectionParent.code.emplace_back(Opcode::Jump, 3);
    collectionParent.code.emplace_back(Opcode::PopHandler);
    collectionParent.code.emplace_back(Opcode::LoadInt, 0, 0, 9);
    collectionParent.code.emplace_back(Opcode::Return, 1);
    collectionParent.code.emplace_back(Opcode::StoreLocal, 0);
    collectionParent.code.emplace_back(Opcode::LoadInt, 0, 0, 8);
    collectionParent.code.emplace_back(Opcode::Return, 1);
    addDelegationSite(collectionParent, 1, 2, 3, 4, 5, 6, 7, 8);
    Function& collectionMaker = collectionProgram.functions.emplace_back("make_collection_parent");
    collectionMaker.maxStack = 1;
    collectionMaker.code.emplace_back(Opcode::Call, 1, 0);
    collectionMaker.code.emplace_back(Opcode::Return, 1);

    Vm collectionVm;
    error = VmError{};
    Value collectionValue = collectionVm.runFunction(collectionProgram, 2, {}, &error);
    require(error.code == ScriptDiagnosticCode::None && collectionValue.is<ScriptGenerator>(),
        "VM collection yield-from fixture creates a generator");
    auto* collectionState = collectionValue.ptr<ScriptGenerator>();
    require(tryGetInt(collectionVm.resumeGeneratorValue(*collectionState, error), result)
            && result == 4 && error.code == ScriptDiagnosticCode::None,
        "VM collection yield-from yields the first value");
    require(
        tryGetInt(collectionVm.resumeGeneratorValueSend(*collectionState, makeNil(), error), result)
            && result == 7 && error.code == ScriptDiagnosticCode::None,
        "VM collection yield-from accepts nil send() and continues");
    require(isNil(collectionVm.resumeGeneratorValueSend(*collectionState, makeInt(2), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM collection yield-from rejects non-nil send() deterministically");
    require(
        tryGetInt(collectionVm.resumeGeneratorValueSend(*collectionState, makeNil(), error), result)
            && result == 9 && error.code == ScriptDiagnosticCode::None && collectionState->done,
        "VM collection yield-from remains resumable after rejected send()");

    error = VmError{};
    Value collectionThrowValue = collectionVm.runFunction(collectionProgram, 2, {}, &error);
    auto* collectionThrowState = collectionThrowValue.ptr<ScriptGenerator>();
    require(tryGetInt(collectionVm.resumeGeneratorValue(*collectionThrowState, error), result)
            && result == 4 && error.code == ScriptDiagnosticCode::None,
        "VM collection yield-from throw fixture yields before injection");
    require(tryGetInt(
                collectionVm.resumeGeneratorValueThrow(
                    *collectionThrowState, makeString(std::string_view("collection-error")), error),
                result)
            && result == 8 && error.code == ScriptDiagnosticCode::None
            && collectionThrowState->done,
        "VM collection yield-from throw() enters the parent handler");
}

void testGeneratorThrow()
{
    Program program;
    Function& generator = program.functions.emplace_back("generator_throw");
    generator.locals = 1;
    generator.maxStack = 1;
    generator.isGenerator = true;
    generator.code.emplace_back(Opcode::PushHandler, 5);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::PopHandler);
    generator.code.emplace_back(Opcode::Jump, 9);
    generator.code.emplace_back(Opcode::StoreLocal, 0);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 8);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 9);
    generator.code.emplace_back(Opcode::Return, 1);
    Function& maker = program.functions.emplace_back("make_generator_throw");
    maker.locals = 1;
    maker.maxStack = 1;
    maker.code.emplace_back(Opcode::Call, 0, 0);
    maker.code.emplace_back(Opcode::Return, 1);

    Vm vm;
    VmError error;
    Value value = vm.runFunction(program, 1, {}, &error);
    require(error.code == ScriptDiagnosticCode::None && value.is<ScriptGenerator>(),
        "VM generator throw fixture creates a generator");
    auto* state = value.ptr<ScriptGenerator>();
    int result = 0;
    require(
        isNil(vm.resumeGeneratorValueThrow(*state, makeString(std::string_view("early")), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM generator throw rejects the first resume deterministically");
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), result) && result == 7
            && error.code == ScriptDiagnosticCode::None,
        "VM generator throw fixture yields before injection");
    require(tryGetInt(vm.resumeGeneratorValueThrow(
                          *state, makeString(std::string_view("handled")), error),
                result)
            && result == 8 && error.code == ScriptDiagnosticCode::None,
        "VM generator throw is caught and resumes at the handler yield");
    require(tryGetInt(vm.resumeGeneratorValue(*state, error), result) && result == 9
            && error.code == ScriptDiagnosticCode::None && state->done,
        "VM generator throw handler continues to the return");

    Program uncaughtProgram;
    Function& uncaught = uncaughtProgram.functions.emplace_back("uncaught_throw");
    uncaught.locals = 0;
    uncaught.maxStack = 1;
    uncaught.isGenerator = true;
    uncaught.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    uncaught.code.emplace_back(Opcode::Yield);
    uncaught.code.emplace_back(Opcode::LoadInt, 0, 0, 2);
    uncaught.code.emplace_back(Opcode::Return, 1);
    Function& uncaughtMaker = uncaughtProgram.functions.emplace_back("make_uncaught");
    uncaughtMaker.maxStack = 1;
    uncaughtMaker.code.emplace_back(Opcode::Call, 0, 0);
    uncaughtMaker.code.emplace_back(Opcode::Return, 1);
    Vm uncaughtVm;
    Value uncaughtValue = uncaughtVm.runFunction(uncaughtProgram, 1, {}, &error);
    auto* uncaughtState = uncaughtValue.ptr<ScriptGenerator>();
    require(tryGetInt(uncaughtVm.resumeGeneratorValue(*uncaughtState, error), result) && result == 1
            && error.code == ScriptDiagnosticCode::None,
        "VM uncaught throw fixture yields before injection");
    require(isNil(uncaughtVm.resumeGeneratorValueThrow(
                *uncaughtState, makeString(std::string_view("uncaught")), error))
            && error.code == ScriptDiagnosticCode::UserRaise && error.message == "uncaught",
        "VM generator throw reports an uncaught UserRaise");

    bool ready = false;
    ScriptAwaitable awaitable;
    awaitable.poll = [&ready](Value& awaited, arp::core::pmr::String&) {
        if (!ready)
            return ScriptAwaitStatus::Pending;
        awaited = makeInt(4);
        return ScriptAwaitStatus::Ready;
    };
    Program pendingProgram;
    Function& pendingGenerator = pendingProgram.functions.emplace_back("pending_throw");
    pendingGenerator.params = 1;
    pendingGenerator.locals = 1;
    pendingGenerator.maxStack = 1;
    pendingGenerator.isGenerator = true;
    pendingGenerator.code.emplace_back(Opcode::LoadLocal, 0);
    pendingGenerator.code.emplace_back(Opcode::Await);
    pendingGenerator.code.emplace_back(Opcode::Yield);
    pendingGenerator.code.emplace_back(Opcode::Return, 0);
    Function& pendingMaker = pendingProgram.functions.emplace_back("make_pending");
    pendingMaker.params = 1;
    pendingMaker.locals = 1;
    pendingMaker.maxStack = 1;
    pendingMaker.code.emplace_back(Opcode::LoadLocal, 0);
    pendingMaker.code.emplace_back(Opcode::Call, 0, 1);
    pendingMaker.code.emplace_back(Opcode::Return, 1);
    arp::core::pmr::Vector<Value> awaitArgs{&arp::core::defaultCpuMemoryResource()};
    awaitArgs.push_back(Value{awaitable});
    Vm pendingVm;
    error = VmError{};
    Value pendingValue = pendingVm.runFunction(pendingProgram, 1, awaitArgs, &error);
    auto* pendingState = pendingValue.ptr<ScriptGenerator>();
    require(isNil(pendingVm.resumeGeneratorValue(*pendingState, error))
            && error.code == ScriptDiagnosticCode::Suspended,
        "VM pending throw fixture suspends at await");
    require(isNil(pendingVm.resumeGeneratorValueSend(*pendingState, makeInt(7), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM generator send rejects a pending await");
    require(isNil(pendingVm.resumeGeneratorValueThrow(
                *pendingState, makeString(std::string_view("pending")), error))
            && error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "VM generator throw rejects a pending await");
}

void testGeneratorBridgeIdentityV3()
{
    Program program;
    Function& generator = program.functions.emplace_back("bridge_generator");
    generator.isGenerator = true;
    generator.maxStack = 1;
    generator.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
    generator.code.emplace_back(Opcode::Yield);
    generator.code.emplace_back(Opcode::Return, 0);
    Function& maker = program.functions.emplace_back("make_bridge_generator");
    maker.maxStack = 1;
    maker.code.emplace_back(Opcode::Call, 0, 0);
    maker.code.emplace_back(Opcode::Return, 1);

    Vm vm;
    vm.setModuleIdentity("bridge-module", 7u);
    vm.setBridgeArtifactIdentity("bridge-artifact");
    VmError error;
    Value value = vm.runFunction(program, 1, {}, &error);
    require(value.is<ScriptGenerator>() && error.code == ScriptDiagnosticCode::None,
        "Interpreter generator is created for V3 identity query");
    const auto* bridge = generatorBridgeV3();
    const auto* capability = generatorBridgeV3Capability();
    GeneratorIdentityV3 identity;
    require(bridge != nullptr && bridge->queryIdentity != nullptr && capability != nullptr
            && capability->supportsPendingAwaitInjection != nullptr
            && bridge->queryIdentity(value, identity) && identity.complete()
            && std::string_view(identity.moduleId) == "bridge-module"
            && identity.moduleVersion == 7u
            && std::string_view(identity.artifactIdentity) == "bridge-artifact",
        "Interpreter V3 provider exposes complete owner identity");

    Vm noIdentityVm;
    noIdentityVm.setModuleIdentity("bridge-module", 7u);
    error = VmError{};
    Value noIdentity = noIdentityVm.runFunction(program, 1, {}, &error);
    GeneratorIdentityV3 incomplete;
    require(noIdentity.is<ScriptGenerator>() && !bridge->queryIdentity(noIdentity, incomplete),
        "Interpreter V3 provider rejects missing artifact identity");
    require(!capability->supportsPendingAwaitInjection(value),
        "Interpreter V3 provider reports no pending await injection at yield");
}

void testGeneratorBridgeDelegatedAwaitDepthBudget()
{
    Vm vm;

    ScriptGenerator leaf;
    Value current{std::move(leaf)};
    for (int depth = 0; depth < 4; ++depth) {
        ScriptGenerator parent;
        parent.delegatedChildPending = true;
        parent.delegatedSourceSlot = 0;
        parent.frame.locals.push_back(current);
        current = Value{std::move(parent)};
    }

    const auto* bridge = generatorBridgeV2();
    require(bridge != nullptr && bridge->delegatedAwaitDepth != nullptr
            && bridge->delegatedAwaitDepth(current, 8) == 4,
        "Interpreter generator bridge traverses delegated await depth beyond the old fixed limit");
    require(bridge != nullptr && bridge->delegatedAwaitDepth != nullptr
            && bridge->delegatedAwaitDepth(current, 2) > 2,
        "Interpreter generator bridge reports deterministic bounded-depth overflow");
}

void testDeepDelegatedAwaitContinuationBudget()
{
    Program program;
    program.globalCount = 1;

    Function& leaf = program.functions.emplace_back("await_leaf");
    leaf.maxStack = 1;
    leaf.isGenerator = true;
    leaf.code.emplace_back(Opcode::LoadGlobal, 0);
    leaf.code.emplace_back(Opcode::Await);
    leaf.code.emplace_back(Opcode::Yield);
    leaf.code.emplace_back(Opcode::Return, 0);

    // Each parent uses the compiler's canonical yield-from lowering shape.
    // The chain is intentionally deeper than the former fixed depth-two gate.
    for (int childIndex = 0; childIndex < 4; ++childIndex) {
        Function& parent = program.functions.emplace_back("delegated_parent");
        parent.locals = 3;
        parent.maxStack = 1;
        parent.isGenerator = true;
        parent.hasYieldFrom = true;
        parent.code.emplace_back(Opcode::Call, childIndex, 0);
        parent.code.emplace_back(Opcode::RangeInit, 0, 1);
        parent.code.emplace_back(Opcode::RangeNext, 0, 1, packRangeTargets(-1, 2));
        parent.code.emplace_back(Opcode::JumpIfFalse, 8);
        parent.code.emplace_back(Opcode::LoadLocal, 2);
        parent.code.emplace_back(Opcode::Yield);
        parent.code.emplace_back(Opcode::Jump, 2);
        parent.code.emplace_back(Opcode::LoadInt, 0, 0, 99);
        parent.code.emplace_back(Opcode::Return, 1);
        addDelegationSite(parent, 0, 1, 2, 3, 4, 5, 6, 8);
    }

    Function& maker = program.functions.emplace_back("make_deep_parent");
    maker.maxStack = 1;
    maker.code.emplace_back(Opcode::Call, 4, 0);
    maker.code.emplace_back(Opcode::Return, 1);

    std::size_t polls = 0u;
    ScriptAwaitable awaitable;
    awaitable.poll = [&polls](Value&, arp::core::pmr::String&) {
        ++polls;
        return ScriptAwaitStatus::Pending;
    };
    awaitable.inject = [](ScriptAwaitInjectionKind kind,
                           const Value& input,
                           Value& output,
                           arp::core::pmr::String&) {
        if (kind != ScriptAwaitInjectionKind::Send)
            return ScriptAwaitInjectionStatus::Rejected;
        int sent = 0;
        if (!tryGetInt(input, sent))
            return ScriptAwaitInjectionStatus::Failed;
        output = makeInt(sent + 1);
        return ScriptAwaitInjectionStatus::Ready;
    };

    arp::core::pmr::Vector<Value> globals{&arp::core::defaultCpuMemoryResource()};
    globals.push_back(Value{awaitable});
    Vm vm;
    vm.setMaxContinuationFrames(8u);
    vm.setSharedGlobals(&globals);
    VmError error;
    Value root = vm.runFunction(program, 5, {}, &error);
    auto* generator = root.ptr<ScriptGenerator>();
    require(generator != nullptr && error.code == ScriptDiagnosticCode::None,
        "deep delegated-await fixture creates an Interpreter generator");
    require(isNil(vm.resumeGeneratorValue(*generator, error))
            && error.code == ScriptDiagnosticCode::Suspended && polls == 1u,
        "deep delegated-await chain suspends after one poll");
    int result = 0;
    require(tryGetInt(vm.resumeGeneratorValueSend(*generator, makeInt(41), error), result)
            && result == 42 && error.code == ScriptDiagnosticCode::None && polls == 1u,
        "deep delegated-await send crosses all bounded Interpreter parents without replay");

    polls = 0u;
    globals.clear();
    globals.push_back(Value{awaitable});
    Vm limitedVm;
    limitedVm.setMaxContinuationFrames(2u);
    limitedVm.setSharedGlobals(&globals);
    error = VmError{};
    Value limitedRoot = limitedVm.runFunction(program, 5, {}, &error);
    auto* limitedGenerator = limitedRoot.ptr<ScriptGenerator>();
    require(limitedGenerator != nullptr && error.code == ScriptDiagnosticCode::None,
        "limited deep delegated-await fixture creates an Interpreter generator");
    limitedVm.resumeGeneratorValue(*limitedGenerator, error);
    require(error.code == ScriptDiagnosticCode::AotSwitchUnsupported,
        "delegated-await chain above the VM continuation budget fails closed");
}

void testBytesRuntimeValue()
{
    const std::string_view source("\x01\xFF", 2);
    auto value = makeBytes(source);
    require(value.is<ScriptBytes>(), "bytes runtime value has ScriptBytes type");
    require(asScriptBytes(value) != nullptr, "bytes runtime value is inspectable");
    arp::core::pmr::Vector<std::uint8_t> copied{&arp::core::defaultCpuMemoryResource()};
    require(tryGetBytes(value, copied), "bytes runtime value can be read");
    require(copied.size() == 2 && copied[0] == 0x01u && copied[1] == 0xFFu,
        "bytes runtime value preserves binary payload");
}

void testPointerAddressingParitySurface()
{
    {
        Program program;
        Function& fn = program.functions.emplace_back("index_pointer");
        fn.results = 1;
        fn.locals = 2;
        fn.maxStack = 3;
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 10);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 20);
        fn.code.emplace_back(Opcode::MakeList, 0, 2);
        fn.code.emplace_back(Opcode::StoreLocal, 0);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
        fn.code.emplace_back(Opcode::AddrIndex);
        fn.code.emplace_back(Opcode::StoreLocal, 1);
        fn.code.emplace_back(Opcode::LoadLocal, 1);
        fn.code.emplace_back(Opcode::Deref);
        fn.code.emplace_back(Opcode::Pop);
        fn.code.emplace_back(Opcode::LoadLocal, 1);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 99);
        fn.code.emplace_back(Opcode::StoreIndirect);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 1);
        fn.code.emplace_back(Opcode::LoadIndex);
        fn.code.emplace_back(Opcode::Return, 1);
        program.entry = 0;
        auto result = runProgram(program);
        require(result.ok(), "VM index pointer execution succeeds");
        requireInt(result.value, 99, "VM index pointer writes through to the list");
    }

    registerReflectedConstructible();
    {
        Program program;
        Function& fn = program.functions.emplace_back("field_pointer");
        fn.results = 1;
        fn.locals = 2;
        fn.maxStack = 2;
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 41);
        fn.code.emplace_back(Opcode::MakeInstance,
            0,
            1,
            0,
            arp::core::pmr::String(
                "ScriptVmReflectedConstructible", &arp::core::defaultCpuMemoryResource()));
        fn.code.emplace_back(Opcode::StoreLocal, 0);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::AddrField,
            0,
            0,
            0,
            arp::core::pmr::String("value", &arp::core::defaultCpuMemoryResource()));
        fn.code.emplace_back(Opcode::StoreLocal, 1);
        fn.code.emplace_back(Opcode::LoadLocal, 1);
        fn.code.emplace_back(Opcode::Deref);
        fn.code.emplace_back(Opcode::Pop);
        fn.code.emplace_back(Opcode::LoadLocal, 1);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 55);
        fn.code.emplace_back(Opcode::StoreIndirect);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::LoadField,
            0,
            0,
            0,
            arp::core::pmr::String("value", &arp::core::defaultCpuMemoryResource()));
        fn.code.emplace_back(Opcode::Return, 1);
        program.entry = 0;
        auto result = runProgram(program);
        require(result.ok(), "VM field pointer execution succeeds");
        requireInt(result.value, 55, "VM field pointer writes through to the instance");
    }

    {
        Program program;
        Function& fn = program.functions.emplace_back("global_pointer");
        fn.results = 1;
        fn.locals = 1;
        fn.maxStack = 2;
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 7);
        fn.code.emplace_back(Opcode::StoreGlobal, 0);
        fn.code.emplace_back(Opcode::AddrGlobal, 0);
        fn.code.emplace_back(Opcode::StoreLocal, 0);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::Deref);
        fn.code.emplace_back(Opcode::Pop);
        fn.code.emplace_back(Opcode::LoadLocal, 0);
        fn.code.emplace_back(Opcode::LoadInt, 0, 0, 11);
        fn.code.emplace_back(Opcode::StoreIndirect);
        fn.code.emplace_back(Opcode::LoadGlobal, 0);
        fn.code.emplace_back(Opcode::Return, 1);
        program.globalCount = 1;
        program.entry = 0;
        auto result = runProgram(program);
        require(result.ok(), "VM global pointer execution succeeds");
        requireInt(result.value, 11, "VM global pointer writes through to the global");
    }
}

void testInlineFloatOverwrite()
{
    using namespace arp;
    auto compiled = test::buildInterpreter(
        "class FloatingPointReceiver:\n"
        "    x: float\n"
        "    def __init__(self):\n        self.x = 1.0\n"
        "def create() -> FloatingPointReceiver:\n    return FloatingPointReceiver()\n"
        "def change(p: FloatingPointReceiver):\n    p.x = 2.75\n",
        "float-write.arp",
        "float-write");
    ValidatedInterpreterProgram snapshot;
    require(compiled.ok() && ValidatedInterpreterProgram::create(compiled.program, snapshot).ok(),
        "float overwrite program validates");
    if (!snapshot.valid())
        return;
    const auto& program = snapshot.program();
    const int index = program.funcIndex.at("change");
    auto made = runFunctionByName(snapshot, "create", {});
    require(made.ok(), "float receiver constructs");
    auto* receiver = made.value.ptr<reflection::instance>();
    auto& field = receiver->slot("x");
    core::pmr::Vector<Value> args{made.value};
    Vm vm;
    require(vm.bindProgram(snapshot).ok(), "bind float overwrite");
    const auto run = [&] {
        VmError err;
        vm.runProcedure(program, index, args, err);
        return err.code;
    };
    // The constructor may group its allocations; the first write must leave that group.
    require(run() == ScriptDiagnosticCode::None && *field.ptr<double>() == 2.75,
        "initial float write succeeds");
    const auto* original = field.storageIdentity();
    require(core::inspectCpuAllocationCharge(original).found, "standalone float storage");
    *field.ptr<double>() = 1.25;
    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    require(run() == ScriptDiagnosticCode::None && field.storageIdentity() == original
            && *field.ptr<double>() == 2.75
            && core::defaultCpuAllocator().stats().allocationCount == before,
        "validated long-name receiver and inline field write allocate nothing after warmup");
    *field.ptr<double>() = 3.25;
    Value alias = field;
    require(run() == ScriptDiagnosticCode::None
            && field.storageIdentity() != alias.storageIdentity() && *alias.ptr<double>() == 3.25
            && *field.ptr<double>() == 2.75,
        "external alias retains the old value");

    auto quota = core::makeShared<core::CpuMemoryQuota>();
    vm.setMemoryQuota(quota);
    require(run() == ScriptDiagnosticCode::None, "write under new quota");
    const auto* charged = field.storageIdentity();
    const auto owner = core::inspectCpuAllocationCharge(charged);
    require(owner.found && owner.quota == quota.get(), "new owner receives a real allocation");
    *field.ptr<double>() = 4.5;
    quota->setLimitBytes(quota->liveBytes() + owner.sizeBytes - 1);
    require(run() == ScriptDiagnosticCode::ResourceLimitExceeded
            && field.storageIdentity() == charged && *field.ptr<double>() == 4.5,
        "insufficient overlap leaves the original value intact");
    quota->setLimitBytes(0);
    require(run() == ScriptDiagnosticCode::None && field.storageIdentity() == charged
            && *field.ptr<double>() == 2.75,
        "successful retry keeps the same charged carrier");
    const auto beforeRelease = quota->liveBytes();
    vm.setMemoryQuota(nullptr);
    require(run() == ScriptDiagnosticCode::None && field.storageIdentity() != charged
            && !core::inspectCpuAllocationCharge(field.storageIdentity()).quota
            && quota->liveBytes() + owner.sizeBytes == beforeRelease,
        "returning to uncharged execution retires the carrier");
    args[0] = makeInt(5);
    require(
        run() == ScriptDiagnosticCode::TypeMismatch, "borrowed receiver name still checks type");
}

void testConstructionSnapshotAndFieldSpans()
{
    auto compiled = test::buildInterpreter(
        "class FieldSpanPair:\n"
        "    left: float\n    right: float\n    active: bool\n"
        "    def __init__(self, value: float):\n"
        "        self.left = value\n        self.right = value\n"
        "    def read_left(self) -> float:\n        return self.left\n"
        "class FieldSpanHolder:\n    target: FieldSpanPair\n    origin: float\n"
        "    def read(self) -> float:\n        return self.target.left\n"
        "    def via_local(self) -> float:\n"
        "        var captured: float = self.target.left\n        return captured\n"
        "    def select(self) -> float:\n"
        "        if self.target.active:\n            return 1.0\n        return 2.0\n"
        "    def inverse(self) -> bool:\n        return not self.target.active\n"
        "    def distance(self) -> float:\n"
        "        return self.target.left - self.target.right\n"
        "    def offset(self) -> float:\n"
        "        var dx: float = self.origin - self.target.left\n"
        "        var dy: float = self.target.right - self.origin\n"
        "        return dx + dy\n"
        "    def scaled(self) -> float:\n"
        "        var sum: float = self.target.left + self.target.right\n"
        "        var product: float = self.origin * self.target.right\n"
        "        return sum + product\n"
        "    def step(self, dt: float) -> float:\n"
        "        return self.target.right * dt\n"
        "    def math(self) -> float:\n"
        "        return (2.0 + self.target.left) * self.target.right - self.target.left\n"
        "def build() -> FieldSpanPair:\n    return FieldSpanPair(2.5)\n",
        "field-spans.arp",
        "field-spans");
    require(compiled.ok(), "field span source compiles");
    if (!compiled.ok())
        return;
    auto source = std::move(compiled.program);
    ValidatedInterpreterProgram snapshot;
    const auto validation = ValidatedInterpreterProgram::create(source, snapshot);
    require(validation.ok(), "construction snapshot validates");
    if (!validation.ok()) {
        std::fprintf(
            stderr, "construction snapshot: %s\n", validation.diagnostic().message.c_str());
        return;
    }
    const auto fingerprint = computeInterpreterBytecodeFingerprint(snapshot.program());
    source.classSchemas.clear();
    source.functions[source.funcIndex.at("build")].code.clear();
    auto made = runFunctionByName(snapshot, "build", {});
    require(made.ok(), "construction uses immutable schema and instructions");
    auto* pair = made.value.ptr<arp::reflection::instance>();
    auto& left = pair->slot("left");
    auto& right = pair->slot("right");
    require(*left.ptr<double>() == 2.5 && *right.ptr<double>() == 2.5,
        "field spans preserve inline scalar values");
    require(left.storageIdentity() != right.storageIdentity(),
        "separate inline float loads create independent mutable carriers");
    *left.ptr<double>() = 7.0;
    require(*right.ptr<double>() == 2.5, "float source materialization never introduces aliases");
    require(computeInterpreterBytecodeFingerprint(snapshot.program()) == fingerprint,
        "construction plans leave bytecode identity unchanged");
    const int read = snapshot.program().methodSets.at("FieldSpanHolder").at("read");
    const auto& instructions = snapshot.program().functions[read].code;
    require(instructions.size() >= 3 && instructions[0].op == Opcode::LoadLocal
            && instructions[1].op == Opcode::LoadField && instructions[2].op == Opcode::LoadField,
        "nested field test exercises consecutive loads");
    auto holder = ScriptSemanticRuntime::makeScriptInstance(
        "FieldSpanHolder", {}, snapshot.fieldLayout("FieldSpanHolder"));
    auto& target = holder.value.ptr<arp::reflection::instance>()->slot("target");
    Vm reference, validated;
    require(validated.bindProgram(snapshot).ok(), "nested fields bind snapshot");
    reference.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20));
    validated.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20));
    const auto checkNested = [&](const Value* expected) {
        for (int budget = 0; budget <= static_cast<int>(instructions.size()); ++budget) {
            reference.setInstructionBudget(budget);
            validated.setInstructionBudget(budget);
            VmError a, b;
            const auto raw = reference.runFunction(snapshot.program(), read, {holder.value}, &a);
            const auto fast = validated.runFunction(snapshot.program(), read, {holder.value}, &b);
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback,
                "nested load preserves quota, instruction boundary and stale diagnostics");
            if (a.code == ScriptDiagnosticCode::None)
                require(expected && fast.storageIdentity() == expected->storageIdentity()
                        && raw.storageIdentity() == fast.storageIdentity(),
                    "nested field preserves the mutable result carrier");
            if (budget == static_cast<int>(instructions.size()))
                require((a.code == ScriptDiagnosticCode::None) == (expected != nullptr),
                    "only a live defined field can complete a nested read");
        }
    };
    checkNested(nullptr);
    target = made.value;
    checkNested(&left);
    const int viaLocal = snapshot.program().methodSets.at("FieldSpanHolder").at("via_local");
    const auto& localCode = snapshot.program().functions[viaLocal].code;
    require(localCode.size() >= 4 && localCode[3].op == Opcode::StoreLocal,
        "nested read is stored in a local");
    for (int budget = 0; budget <= static_cast<int>(localCode.size()); ++budget) {
        reference.setInstructionBudget(budget);
        validated.setInstructionBudget(budget);
        VmError a, b;
        const auto raw = reference.runFunction(snapshot.program(), viaLocal, {holder.value}, &a);
        const auto fast = validated.runFunction(snapshot.program(), viaLocal, {holder.value}, &b);
        require(a.code == b.code && a.message == b.message && a.traceback == b.traceback,
            "direct local store preserves partial instruction budgets");
        if (budget == static_cast<int>(localCode.size()))
            require(a.code == ScriptDiagnosticCode::None
                    && raw.storageIdentity() == left.storageIdentity()
                    && fast.storageIdentity() == raw.storageIdentity(),
                "local assignment retains the actual field carrier");
    }
    const auto checkCondition = [&](const char* method, const bool* expected) {
        const int entry = snapshot.program().methodSets.at("FieldSpanHolder").at(method);
        const auto& code = snapshot.program().functions[entry].code;
        const bool inverse = std::string_view(method) == "inverse";
        require(code.size() > 3 && code[0].op == Opcode::LoadLocal
                && code[1].op == Opcode::LoadField && code[2].op == Opcode::LoadField
                && code[3].op == (inverse ? Opcode::Not : Opcode::JumpIfFalse),
            "condition consumes the nested field immediately");
        for (int budget = 0; budget <= static_cast<int>(code.size()); ++budget) {
            reference.setInstructionBudget(budget);
            validated.setInstructionBudget(budget);
            VmError a, b;
            const auto raw = reference.runFunction(snapshot.program(), entry, {holder.value}, &a);
            const auto fast = validated.runFunction(snapshot.program(), entry, {holder.value}, &b);
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback,
                "field condition preserves every instruction boundary and diagnostic");
            if (a.code == ScriptDiagnosticCode::None) {
                if (inverse)
                    require(expected && *fast.ptr<bool>() == !*expected
                            && fast.storageIdentity() == raw.storageIdentity(),
                        "logical not keeps the runtime boolean carrier");
                else
                    require(expected && *raw.ptr<double>() == *fast.ptr<double>()
                            && *fast.ptr<double>() == (*expected ? 1.0 : 2.0),
                        "both field branch outcomes agree");
            }
            if (budget == static_cast<int>(code.size()))
                require((a.code == ScriptDiagnosticCode::None) == (expected != nullptr),
                    "only live, convertible conditions succeed");
        }
    };
    auto& active = pair->slot("active");
    for (const char* method : {"select", "inverse"}) {
        active = Value::undefined();
        checkCondition(method, nullptr);
        for (const bool enabled : {false, true}) {
            active = Value{enabled ? 2.5 : 0.0};
            checkCondition(method, &enabled);
        }
        active = Value{false};
        auto alias = active;
        for (const bool enabled : {false, true}) {
            *alias.ptr<bool>() = enabled;
            checkCondition(method, &enabled);
            require(active.storageIdentity() == alias.storageIdentity()
                    && *alias.ptr<bool>() == enabled,
                "field condition observes alias writes and never changes the carrier");
        }
    }
    const int math = snapshot.program().methodSets.at("FieldSpanHolder").at("math");
    const int total = static_cast<int>(snapshot.program().functions[math].code.size());
    const auto original = left.storageIdentity();
    for (int budget = 0; budget <= total; ++budget) {
        reference.setInstructionBudget(budget);
        validated.setInstructionBudget(budget);
        VmError a, b;
        const auto raw = reference.runFunction(snapshot.program(), math, {holder.value}, &a);
        const auto fast = validated.runFunction(snapshot.program(), math, {holder.value}, &b);
        require(a.code == b.code && a.message == b.message && a.traceback == b.traceback,
            "closed field arithmetic preserves every instruction budget boundary");
        if (a.code == ScriptDiagnosticCode::None)
            require(*fast.ptr<double>() == *raw.ptr<double>() && *fast.ptr<double>() == 15.5
                    && fast.storageIdentity() != original,
                "field arithmetic produces a fresh result");
        if (budget == total)
            require(a.code == ScriptDiagnosticCode::None, "field arithmetic completes");
        require(left.storageIdentity() == original && *left.ptr<double>() == 7.0,
            "closed arithmetic never mutates a borrowed field");
    }
    const auto checkPair = [&](const char* method,
                               const arp::core::pmr::Vector<Value>& arguments,
                               double expected,
                               bool completes) {
        const int entry = snapshot.program().methodSets.at("FieldSpanHolder").at(method);
        const auto& body = snapshot.program().functions[entry].code;
        require(body.size() >= 6 && body[0].op == Opcode::LoadLocal
                && body[1].op == Opcode::LoadField && body[2].op == Opcode::LoadField
                && body[3].op == Opcode::LoadLocal,
            "paired read has a closed operand prefix");
        for (int budget = 0; budget <= static_cast<int>(body.size()); ++budget) {
            reference.setInstructionBudget(budget);
            validated.setInstructionBudget(budget);
            VmError a, b;
            const auto raw = reference.runFunction(snapshot.program(), entry, arguments, &a);
            const auto fast = validated.runFunction(snapshot.program(), entry, arguments, &b);
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback,
                "paired operands preserve every partial budget and lookup failure");
            if (a.code == ScriptDiagnosticCode::None)
                require(completes && *raw.ptr<double>() == expected
                        && *fast.ptr<double>() == expected
                        && fast.storageIdentity() != left.storageIdentity()
                        && fast.storageIdentity() != right.storageIdentity(),
                    "paired operands never expose a borrowed reference");
            if (budget == static_cast<int>(body.size()))
                require(
                    (a.code == ScriptDiagnosticCode::None) == completes, "paired read completion");
        }
    };
    checkPair("distance", {holder.value}, 4.5, true);
    checkPair("step", {holder.value, Value{0.5}}, 1.25, true);
    const auto offset = snapshot.program().methodSets.at("FieldSpanHolder").at("offset");
    const auto& offsets = snapshot.program().functions[offset].code;
    require(offsets.size() >= 14 && offsets[5].op == Opcode::Sub
            && offsets[6].op == Opcode::StoreLocal && offsets[12].op == Opcode::Sub
            && offsets[13].op == Opcode::StoreLocal,
        "offset computes both field orders directly into locals");
    auto& origin = holder.value.ptr<arp::reflection::instance>()->slot("origin");
    const auto checkOffset = [&](bool completes, bool scaled = false) {
        const int index =
            scaled ? snapshot.program().methodSets.at("FieldSpanHolder").at("scaled") : offset;
        const int count = static_cast<int>(snapshot.program().functions[index].code.size());
        const auto original = origin.storageIdentity();
        for (int budget = 0; budget <= count; ++budget) {
            reference.setInstructionBudget(budget);
            validated.setInstructionBudget(budget);
            VmError a, b;
            const auto raw = reference.runFunction(snapshot.program(), index, {holder.value}, &a);
            const auto fast = validated.runFunction(snapshot.program(), index, {holder.value}, &b);
            require(a.code == b.code && a.message == b.message && a.traceback == b.traceback
                    && origin.storageIdentity() == original,
                "local differences preserve partial-budget errors, lookup and source alias");
            if (budget == count) {
                require((a.code == ScriptDiagnosticCode::None) == completes,
                    "only live and defined field chains complete");
                if (completes)
                    require(raw.is<double>() && fast.is<double>()
                            && *raw.ptr<double>() == (scaled ? 12.625 : -4.5)
                            && *fast.ptr<double>() == *raw.ptr<double>(),
                        "mixed field carriers preserve operand order");
            }
        }
    };
    origin = left;
    checkOffset(true);
    origin = Value{1.25f};
    checkOffset(true);
    checkOffset(true, true);
    origin = makeInt(5);
    checkOffset(true);
    origin = makeString(std::string_view("bad"));
    checkOffset(false);
    origin = Value::undefined();
    checkOffset(false);
    origin = Value{3.25};
    const auto savedRight = right;
    right = left;
    checkPair("distance", {holder.value}, 0.0, true);
    right = Value::undefined();
    checkPair("distance", {holder.value}, 0.0, false);
    checkOffset(false);
    right = savedRight;
    target = Value{arp::reflection::instance{pair->class_()}};
    checkNested(nullptr);
    target.ptr<arp::reflection::instance>()->slot("left") = right;
    checkNested(&right);
    target.ptr<arp::reflection::instance>()->invalidate();
    checkOffset(false);
    checkNested(nullptr);
    checkCondition("select", nullptr);
    checkCondition("inverse", nullptr);
    for (int cleanupCase = 0; cleanupCase < 2; ++cleanupCase) {
        // Overwriting a field may run native cleanup which reenters the same
        // instance and inserts a dynamic field. Match the reflection setter's
        // cleanup count, ordering and incoming carrier identity.
        int referenceReleases = 0, vmReleases = 0;
        Value reference{
            arp::reflection::instance{pair->class_(), snapshot.fieldLayout("FieldSpanPair")}};
        Value target{
            arp::reflection::instance{pair->class_(), snapshot.fieldLayout("FieldSpanPair")}};
        auto* referencePair = reference.ptr<arp::reflection::instance>();
        auto* targetPair = target.ptr<arp::reflection::instance>();
        for (const char* field : {"left", "right"}) {
            if (cleanupCase == 1 && std::string_view(field) == "left")
                continue;
            referencePair->__setitem__(
                field, Value{StoreReleaseProbe{referenceReleases, *referencePair}});
            targetPair->__setitem__(field, Value{StoreReleaseProbe{vmReleases, *targetPair}});
        }
        require(referenceReleases == 0 && vmReleases == 0,
            "overwrite probes remain owned until their fields are replaced");
        const Value supplied{8.5};
        referencePair->__setitem__("left", supplied);
        referencePair->__setitem__("right", supplied);
        arp::core::pmr::Vector<Value> args{&arp::core::defaultCpuMemoryResource()};
        args.push_back(target);
        args.push_back(supplied);
        const auto result =
            runFunction(snapshot, snapshot.program().constructorIndex.at("FieldSpanPair"), args);
        require(result.ok(), "existing-field overwrite survives native cleanup reentry");
        require(referenceReleases == 2 - cleanupCase && vmReleases == referenceReleases,
            "existing-field overwrite releases each old payload exactly once");
        requireInt(targetPair->__getitem__("release_marker"),
            2 - cleanupCase,
            "existing-field overwrite preserves cleanup writes into the same instance");
        for (const char* field : {"left", "right"})
            require(targetPair->__getitem__(field).storageIdentity() == supplied.storageIdentity(),
                "existing-field overwrite preserves the incoming mutable carrier");
    }
    for (int layoutCase = 0; layoutCase < 4; ++layoutCase) {
        for (int budget = 0; budget <= 7; ++budget) {
            auto layout = snapshot.fieldLayout("FieldSpanPair");
            if (layoutCase == 1)
                layout =
                    arp::core::makeShared<arp::reflection::InstanceFieldLayout>(layout->names());
            else if (layoutCase >= 2) {
                arp::core::pmr::Vector<arp::core::pmr::String> fields{
                    &arp::core::defaultCpuMemoryResource()};
                fields.emplace_back("a_different_declared_field");
                if (layoutCase == 2) {
                    fields.emplace_back("left");
                    fields.emplace_back("right");
                }
                layout = arp::core::makeShared<arp::reflection::InstanceFieldLayout>(fields);
            }
            Value baseline{arp::reflection::instance{pair->class_(), layout}};
            Value candidate{arp::reflection::instance{pair->class_(), layout}};
            const Value supplied{3.5};
            arp::core::pmr::Vector<Value> rawArgs{&arp::core::defaultCpuMemoryResource()};
            arp::core::pmr::Vector<Value> fastArgs{&arp::core::defaultCpuMemoryResource()};
            rawArgs.push_back(baseline);
            rawArgs.push_back(supplied);
            fastArgs.push_back(candidate);
            fastArgs.push_back(supplied);
            Vm raw, fast;
            require(fast.bindProgram(snapshot).ok(), "field span test binds snapshot");
            raw.setInstructionBudget(budget);
            fast.setInstructionBudget(budget);
            VmError rawError, fastError;
            const int index = snapshot.program().constructorIndex.at("FieldSpanPair");
            raw.runFunction(snapshot.program(), index, rawArgs, &rawError);
            fast.runFunction(snapshot.program(), index, fastArgs, &fastError);
            require(rawError.code == fastError.code && rawError.message == fastError.message,
                "field span budget boundaries preserve diagnostics");
            for (const char* field : {"left", "right"}) {
                const auto rawValue = baseline.ptr<arp::reflection::instance>()->__getitem__(field);
                const auto fastValue =
                    candidate.ptr<arp::reflection::instance>()->__getitem__(field);
                require(
                    isNil(rawValue) == isNil(fastValue), "budget failure preserves partial writes");
                if (!isNil(rawValue))
                    require(rawValue.storageIdentity() == supplied.storageIdentity()
                            && fastValue.storageIdentity() == supplied.storageIdentity(),
                        "imported mutable float aliases survive field spans");
            }
            const int reader = snapshot.program().methodSets.at("FieldSpanPair").at("read_left");
            raw.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20));
            fast.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20));
            baseline.ptr<arp::reflection::instance>()->__setitem__("left", supplied);
            candidate.ptr<arp::reflection::instance>()->__setitem__("left", supplied);
            for (bool stale : {false, true}) {
                if (stale) {
                    baseline.ptr<arp::reflection::instance>()->invalidate();
                    candidate.ptr<arp::reflection::instance>()->invalidate();
                }
                VmError refError, spanError;
                const auto ref = raw.runFunction(snapshot.program(), reader, {baseline}, &refError);
                const auto span =
                    fast.runFunction(snapshot.program(), reader, {candidate}, &spanError);
                require(refError.code == spanError.code && refError.message == spanError.message
                        && refError.traceback == spanError.traceback,
                    "quota-bound field load preserves instruction and stale-instance failures");
                if (refError.code == ScriptDiagnosticCode::None)
                    require(!stale && span.storageIdentity() == ref.storageIdentity()
                            && span.storageIdentity() == supplied.storageIdentity(),
                        "quota-bound field load preserves dynamic and declared carrier identity");
                if (budget == 7)
                    require(spanError.code
                            == (stale ? ScriptDiagnosticCode::HostError
                                      : ScriptDiagnosticCode::None),
                        "only live field receivers can succeed with full instruction budget");
            }
        }
    }
    // A bytecode function may be shared by multiple class method/constructor
    // tables. Its local zero cannot certify one unique declared-field layout.
    Program shared = snapshot.program();
    const int sharedConstructor = shared.constructorIndex.at("FieldSpanPair");
    shared.classSchemas["FieldSpanOther"] = {"a_sentinel", "left", "right"};
    shared.constructorIndex["FieldSpanOther"] = sharedConstructor;
    shared.methodSets["FieldSpanOther"]["initialize"] = sharedConstructor;
    shared.bytecodeFingerprint = computeInterpreterBytecodeFingerprint(shared);
    ValidatedInterpreterProgram sharedSnapshot;
    const auto sharedValidation = ValidatedInterpreterProgram::create(shared, sharedSnapshot);
    require(sharedValidation.ok(), "shared constructor and method mapping validates");
    if (!sharedValidation.ok())
        return;
    for (const char* name : {"FieldSpanPair", "FieldSpanOther"}) {
        Value receiver{arp::reflection::instance{pair->class_(), sharedSnapshot.fieldLayout(name)}};
        auto* instance = receiver.ptr<arp::reflection::instance>();
        instance->slot("a_sentinel") = makeInt(91);
        const Value supplied{6.25};
        arp::core::pmr::Vector<Value> args{&arp::core::defaultCpuMemoryResource()};
        args.push_back(receiver);
        args.push_back(supplied);
        const auto result = runFunction(sharedSnapshot, sharedConstructor, args);
        require(result.ok(), "shared field plan preserves either receiver layout");
        for (const char* field : {"left", "right"})
            require(instance->__getitem__(field).storageIdentity() == supplied.storageIdentity(),
                "shared field plan stores into the named slot with carrier identity");
        requireInt(instance->__getitem__("a_sentinel"),
            91,
            "shared field plan leaves unrelated declared or dynamic slots unchanged");
    }
    ValidatedInterpreterProgram empty;
    require(!runFunction(empty, 0, {}).ok(), "invalid immutable snapshot fails safely");
}

void testLocalNilComparison()
{
    namespace core = arp::core;
    registerReflectedScalar();
    const auto compiled =
        test::buildInterpreter("def local_nil(value: any) -> bool:\n    return value == nil\n",
            "local-nil.arp",
            "local-nil");
    require(compiled.ok(), "local nil comparison template compiles");
    if (!compiled.ok()) {
        std::printf("local nil template: %s\n", compiled.error.message.c_str());
        return;
    }
    const int functionIndex = compiled.program.funcIndex.at("local_nil");
    core::pmr::Vector<Value> inputs{makeNil(),
        Value{nullptr},
        Value{12},
        Value{2.5},
        makeBool(false),
        makeString(std::string_view("text")),
        Value{arp::reflection::makeEmptyHList()},
        Value{arp::reflection::hdict{}},
        Value{ReflectedScalar{4}}};
    for (const auto comparison : {Opcode::CmpEq, Opcode::CmpNe}) {
        for (int sourceKind = 0; sourceKind < 4; ++sourceKind) {
            for (int prefix = 0; prefix < 2; ++prefix) {
                Program program = compiled.program;
                auto& function = program.functions[functionIndex];
                function.code.clear();
                function.locals = 2;
                function.results = 1;
                function.maxStack = 3;
                if (sourceKind == 1) {
                    const double value = 3.5;
                    std::int64_t bits = 0;
                    std::memcpy(&bits, &value, sizeof(bits));
                    function.code.emplace_back(Opcode::LoadFloat, 0, 0, bits);
                    function.code.emplace_back(Opcode::StoreLocal, 0);
                } else if (sourceKind == 2) {
                    function.code.emplace_back(
                        Opcode::LoadString, 0, 0, 0, core::pmr::String("literal"));
                    function.code.emplace_back(Opcode::StoreLocal, 0);
                } else if (sourceKind == 3) {
                    function.code.emplace_back(Opcode::LoadLocal, 0);
                    function.code.emplace_back(Opcode::MakeMethodValue, functionIndex);
                    function.code.emplace_back(Opcode::StoreLocal, 0);
                }
                if (prefix)
                    function.code.emplace_back(Opcode::LoadInt, 0, 0, 37);
                function.code.emplace_back(Opcode::LoadLocal, 0);
                function.code.emplace_back(Opcode::LoadNil);
                function.code.emplace_back(comparison);
                if (prefix) {
                    function.code.emplace_back(Opcode::StoreLocal, 1);
                    function.code.emplace_back(Opcode::Pop);
                    function.code.emplace_back(Opcode::LoadLocal, 1);
                }
                function.code.emplace_back(Opcode::Return, 1);
                program.bytecodeFingerprint = computeInterpreterBytecodeFingerprint(program);
                ValidatedInterpreterProgram snapshot;
                require(ValidatedInterpreterProgram::create(program, snapshot).ok(),
                    "local nil comparison validates");
                if (!snapshot.valid())
                    continue;
                const int codeSize = static_cast<int>(function.code.size());
                for (const auto& input : inputs) {
                    const void* identity = input.storageIdentity();
                    for (int quotaCase = 0; quotaCase < 3; ++quotaCase) {
                        for (int budget = 0; budget <= codeSize; ++budget) {
                            Vm raw, fast;
                            require(fast.bindProgram(snapshot).ok(),
                                "local nil comparison binds immutable program");
                            raw.setInstructionBudget(budget);
                            fast.setInstructionBudget(budget);
                            auto quota = core::makeShared<core::CpuMemoryQuota>(1u << 20u);
                            if (quotaCase == 1) {
                                raw.setMemoryQuota(quota);
                                fast.setMemoryQuota(quota);
                            }
                            core::CpuMemoryQuotaScope scope(quotaCase == 2 ? quota : nullptr);
                            core::pmr::Vector<Value> arguments{input};
                            VmError rawError, fastError;
                            const auto a = raw.runFunction(
                                snapshot.program(), functionIndex, arguments, &rawError);
                            const auto b = fast.runFunction(
                                snapshot.program(), functionIndex, arguments, &fastError);
                            require(rawError.code == fastError.code
                                    && rawError.message == fastError.message
                                    && rawError.traceback == fastError.traceback,
                                "local nil comparison preserves every budget diagnostic and PC");
                            if (budget == codeSize) {
                                require(rawError.code == ScriptDiagnosticCode::None,
                                    "complete local nil comparison succeeds");
                                const bool nil = sourceKind == 0 && isNil(input);
                                const bool expected = comparison == Opcode::CmpEq ? nil : !nil;
                                requireBool(a, expected, "raw local nil comparison value");
                                requireBool(b, expected, "validated local nil comparison value");
                            }
                            require(input.storageIdentity() == identity
                                    && arguments[0].storageIdentity() == identity,
                                "local nil comparison preserves imported carrier identity");
                        }
                    }
                }
            }
        }
    }
}

void testContiguousFieldInitialization()
{
    auto compiled = test::buildInterpreter("class StoreRun:\n"
                                           "    first: float\n    second: float\n    count: int\n"
                                           "    def fill(self, other: StoreRun, value: float):\n"
                                           "        self.first = value\n        self.second = 2.5\n"
                                           "        self.count = 7\n        other.first = value\n"
                                           "        self.count = 9\n        self.second = 3.5\n"
                                           "def build() -> StoreRun:\n    return StoreRun()\n",
        "store-runs.arp",
        "store-runs");
    require(compiled.ok(), "contiguous initialization source compiles");
    if (!compiled.ok())
        return;
    ValidatedInterpreterProgram snapshot;
    require(ValidatedInterpreterProgram::create(compiled.program, snapshot).ok(),
        "contiguous initialization snapshot validates");
    if (!snapshot.valid())
        return;
    const int function = snapshot.program().methodSets.at("StoreRun").at("fill");
    const auto layout = snapshot.fieldLayout("StoreRun");
    auto seed = runFunctionByName(snapshot, "build", {});
    require(seed.ok(), "store runs create the registered receiver class");
    if (!seed.ok())
        return;
    const auto* receiverClass = seed.value.ptr<arp::reflection::instance>()->class_();
    const int codeSize = static_cast<int>(snapshot.program().functions[function].code.size());
    // Exhaust every original instruction boundary, including the transition
    // to another receiver and the repeated stores into non-nil destinations.
    for (int quotaCase = 0; quotaCase < 2; ++quotaCase) {
        for (int budget = 0; budget <= codeSize; ++budget) {
            Value rawSelf{arp::reflection::instance{receiverClass, layout}};
            Value rawOther{arp::reflection::instance{receiverClass, layout}};
            Value fastSelf{arp::reflection::instance{receiverClass, layout}};
            Value fastOther{arp::reflection::instance{receiverClass, layout}};
            const Value supplied{8.5};
            arp::core::pmr::Vector<Value> rawArgs{rawSelf, rawOther, supplied};
            arp::core::pmr::Vector<Value> fastArgs{fastSelf, fastOther, supplied};
            Vm raw, fast;
            require(fast.bindProgram(snapshot).ok(), "store runs bind immutable program");
            raw.setInstructionBudget(budget);
            fast.setInstructionBudget(budget);
            if (quotaCase != 0) {
                raw.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20u));
                fast.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1u << 20u));
            }
            VmError rawError, fastError;
            raw.runFunction(snapshot.program(), function, rawArgs, &rawError);
            fast.runFunction(snapshot.program(), function, fastArgs, &fastError);
            if (budget == codeSize)
                require(rawError.code == ScriptDiagnosticCode::None
                        && fastError.code == ScriptDiagnosticCode::None,
                    "the complete mixed store sequence executes successfully");
            require(rawError.code == fastError.code && rawError.message == fastError.message
                    && rawError.traceback == fastError.traceback,
                "store runs preserve every budget diagnostic and traceback PC");
            for (int receiver = 0; receiver < 2; ++receiver) {
                auto* reference = rawArgs[receiver].ptr<arp::reflection::instance>();
                auto* candidate = fastArgs[receiver].ptr<arp::reflection::instance>();
                for (const char* field : {"first", "second", "count"}) {
                    const auto a = reference->findSlot(field);
                    const auto b = candidate->findSlot(field);
                    require(isNil(*a) == isNil(*b),
                        "store runs preserve partial field writes across receivers");
                    if (isNil(*a))
                        continue;
                    if (std::string_view(field) == "count") {
                        int left = 0, right = 0;
                        require(tryGetInt(*a, left) && tryGetInt(*b, right) && left == right,
                            "store runs preserve repeated integer stores");
                    } else {
                        require(*a->ptr<double>() == *b->ptr<double>(),
                            "store runs preserve inline and boxed float values");
                        if (std::string_view(field) == "first")
                            require(a->storageIdentity() == supplied.storageIdentity()
                                    && b->storageIdentity() == supplied.storageIdentity(),
                                "store runs retain imported mutable carrier aliases");
                        else
                            require(a->storageIdentity() != supplied.storageIdentity()
                                    && b->storageIdentity() != supplied.storageIdentity(),
                                "inline float stores remain independent carriers");
                    }
                }
            }
        }
    }
}

// The test owns all physical backing up front. Rejection cannot allocate from
// a global fallback, and outstanding requests must retire before the owner.
class ExecutionStorageProbe final : public std::pmr::memory_resource {
public:
    std::size_t used = 0, peak = 0, calls = 0, failures = 0;
    int remaining = -1;

private:
    std::array<std::byte, 4 * 1024 * 1024> bytes_{};
    std::pmr::monotonic_buffer_resource region_{
        bytes_.data(), bytes_.size(), std::pmr::null_memory_resource()};

    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        if (remaining == 0) {
            ++failures;
            throw std::bad_alloc();
        }
        if (remaining > 0)
            --remaining;
        auto* result = region_.allocate(bytes, alignment);
        ++calls;
        used += bytes;
        peak = std::max(peak, used);
        return result;
    }

    void do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) override
    {
        require(used >= bytes, "execution storage never retires an unowned request");
        used -= bytes;
        region_.deallocate(ptr, bytes, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override
    {
        return this == &other;
    }
};

void testPublicArgumentReuse()
{
    const auto compiled =
        test::buildInterpreter("def tick(dt: float, count: int) -> float:\n    return dt\n"
                               "class Actor:\n    x: float\n"
                               "def update(actor: Actor, dt: float) -> Actor:\n"
                               "    actor.x = dt\n    return actor\n",
            "public-arguments.arp",
            "public-arguments");
    ValidatedInterpreterProgram validated;
    require(compiled.ok() && ValidatedInterpreterProgram::create(compiled.program, validated).ok(),
        "typed entry point validates");
    if (!validated.valid())
        return;
    auto storage = arp::core::makeShared<ExecutionStorageProbe>();
    Vm vm(storage);
    vm.setMemoryQuota(arp::core::makeShared<arp::core::CpuMemoryQuota>(1024 * 1024));
    require(vm.bindProgram(validated).ok(), "bind typed entry point");
    const auto& program = validated.program();
    const auto index = program.funcIndex.at("tick");
    arp::core::pmr::Vector<Value> args{makeInt(1), makeInt(2)};
    VmError error;
    const auto first = vm.runFunction(program, index, args, &error);
    require(error.code == ScriptDiagnosticCode::None && first.is<double>()
            && *first.ptr<double>() == 1.0 && args[0].is<int>(),
        "typed entry normalizes without modifying the caller");
    args[1] = makeBool(false);
    vm.runFunction(program, index, args, &error);
    require(error.code == ScriptDiagnosticCode::TypeMismatch
            && error.message == "argument 2 argument does not match the function parameter type"
            && args[0].is<int>() && args[1].is<bool>(),
        "second argument failure preserves ordinal");
    args[1] = makeInt(7);
    const auto before = storage->calls;
    for (int i = 0; i < 256; ++i) {
        args[0] = makeInt(i);
        VmError callError;
        const auto value = vm.runFunction(program, index, args, &callError);
        require(callError.code == ScriptDiagnosticCode::None && value.is<double>()
                && *value.ptr<double>() == i,
            "typed entry does not retain values after failure or return");
    }
    require(storage->calls == before, "warmed typed scalar calls do not allocate argument vectors");
    const auto caller = arp::core::makeShared<arp::core::CpuMemoryQuota>(sizeof(Value));
    bool refused = false;
    {
        arp::core::CpuMemoryQuotaScope scope(caller);
        try {
            VmError bounded;
            vm.runFunction(program, index, args, &bounded);
        } catch (const std::bad_alloc&) {
            refused = true;
        }
    }
    require(refused && !caller->liveBytes(),
        "a warmed entry must not bypass the caller's argument storage quota");

    const auto update = program.funcIndex.at("update");
    auto receiver = ScriptSemanticRuntime::makeScriptInstance("Actor", {"x"});
    auto other = ScriptSemanticRuntime::makeScriptInstance("OtherActor", {"x"});
    require(receiver.ok() && other.ok(), "typed entry receivers");
    for (int n = 0; n < 4; ++n) {
        const bool correct = n % 2 == 0;
        args[0] = correct ? receiver.value : other.value;
        args[1] = makeFloat(n + 0.5);
        VmError status;
        const auto result = vm.runFunction(program, update, args, &status);
        if (correct)
            require(status.code == ScriptDiagnosticCode::None
                    && result.storageIdentity() == args[0].storageIdentity()
                    && *result.ptr<arp::reflection::instance>()->findSlot("x")->ptr<double>()
                        == n + 0.5,
                "typed entry mutates and returns the original receiver after a rejected call");
        else
            require(status.code == ScriptDiagnosticCode::TypeMismatch
                    && status.message.find("argument 1") != arp::core::pmr::String::npos
                    && other.value.ptr<arp::reflection::instance>()->findSlot("x")->is_undefined(),
                "typed entry checks each class before executing the body");
    }
}

void testPhysicalExecutionStorage()
{
    namespace core = arp::core;
    auto root = core::makeShared<ExecutionStorageProbe>();
    const auto quota = core::makeShared<core::CpuMemoryQuota>(64);
    {
        auto resource = core::storage::makeStored<core::CpuQuotaMemoryResource>(root, root);
        void* allocation;
        {
            core::CpuMemoryQuotaScope scope(quota);
            allocation = resource->allocate(32, 256);
            require(
                quota->liveBytes() == 32 && reinterpret_cast<std::uintptr_t>(allocation) % 256 == 0,
                "physical resource retains one aligned logical quota charge");
            const auto calls = root->calls;
            try {
                auto* unexpected = resource->allocate(33, 64);
                resource->deallocate(unexpected, 33, 64);
                require(false, "physical resource must reject logical quota exhaustion");
            } catch (const std::bad_alloc&) {
            }
            require(root->calls == calls && quota->liveBytes() == 32,
                "quota refusal does not touch backing or lose the existing charge");
        }
        resource->deallocate(allocation, 32, 256);
        require(!quota->liveBytes(), "retirement after execution scope releases the exact quota");
        {
            core::CpuMemoryQuotaScope scope(quota);
            root->remaining = 0;
            try {
                auto* unexpected = resource->allocate(32, 64);
                resource->deallocate(unexpected, 32, 64);
                require(false, "physical backend refusal cannot fall back");
            } catch (const std::bad_alloc&) {
            }
            root->remaining = -1;
            require(
                !quota->liveBytes(), "physical refusal rolls back its tentative logical charge");
        }
    }
    require(!root->used, "quota resource and its control block physically retire");
    {
        auto other = core::makeShared<ExecutionStorageProbe>();
        Function function("frame");
        function.locals = 2;
        function.maxStack = 4;
        Frame source(&function, root), target(&function, other);
        source.locals[0] = makeInt(19);
        const auto calls = root->calls;
        target = std::move(source);
        require(target.locals.get_allocator().resource() == root.get()
                && target.stack.get_allocator().resource() == root.get() && root->calls == calls
                && !other->used,
            "cross-resource Frame move transfers the owner without allocating or retaining the old buffers");
        Frame copied(target);
        require(copied.locals.get_allocator().resource() == root.get(),
            "Frame copy retains a real backing owner");
        Frame unchanged(&function, other);
        unchanged.locals[0] = makeInt(23);
        other->remaining = 0;
        try {
            unchanged = target;
            require(false, "Frame copy must expose destination physical exhaustion");
        } catch (const std::bad_alloc&) {
        }
        other->remaining = -1;
        requireInt(unchanged.locals[0].boxed(),
            23,
            "failed Frame copy does not replace the destination state");
    }
    require(!root->used, "copied and moved Frame requests all retire");
    testGeneratorAwaitContinuation(root);
    require(!root->used, "generator await and resume retire their real storage");
    testGeneratorFailedAwaitUnwindsCallerHandler(root);
    require(!root->used, "failed child await retires the caller chain without replay");

    auto compiled = test::buildInterpreter(
        "def nested(depth: int) -> int:\n    if depth == 0:\n        return 7\n    return nested(depth - 1) + 1\n",
        "physical-vm.arp",
        "physical-vm");
    require(compiled.ok(), "physical VM recursion fixture compiles");
    if (!compiled.ok())
        return;
    ValidatedInterpreterProgram artifact;
    require(ValidatedInterpreterProgram::create(compiled.program, artifact).ok(),
        "physical VM snapshot");
    core::pmr::Vector<Value> args{&core::defaultCpuMemoryResource()};
    args.emplace_back(8);
    Value retained;
    {
        Vm vm(root);
        require(vm.bindProgram(artifact).ok(), "physical VM binds its global owner");
        VmError error;
        retained = vm.runFunctionByName(artifact.program(), "nested", args, &error);
        require(error.code == ScriptDiagnosticCode::None, "physical VM nested execution");
        requireInt(retained, 15, "physical VM nested return");
        Vm moved(std::move(vm));
        requireInt(moved.runFunctionByName(artifact.program(), "nested", args, &error),
            15,
            "inactive VM move preserves its physical buffers");
        const auto baseline = quota->liveBytes();
        moved.setMemoryQuota(quota);
        args[0] = makeInt(50);
        moved.runFunctionByName(artifact.program(), "nested", args, &error);
        require(error.code == ScriptDiagnosticCode::ResourceLimitExceeded
                && quota->liveBytes() == baseline,
            "custom physical storage does not bypass the existing VM logical quota");
    }
    require(
        !root->used, "VM globals, frames and call scratch retire before retained scalar output");
    std::weak_ptr<ExecutionStorageProbe> lifetime = root;
    root.reset();
    require(lifetime.expired(), "retained scalar result does not pin execution-only storage");
    requireInt(retained, 15, "retained result remains independent of retired execution storage");
    {
        auto owner = core::makeShared<ExecutionStorageProbe>();
        std::weak_ptr<ExecutionStorageProbe> weakOwner = owner;
        std::optional<Vm> destination;
        {
            Vm source(owner);
            require(source.bindProgram(artifact).ok(), "owned VM handoff bind");
            VmError error;
            args[0] = makeInt(8);
            requireInt(source.runFunctionByName(artifact.program(), "nested", args, &error),
                15,
                "owned VM before handoff");
            destination.emplace(std::move(source));
        }
        owner.reset();
        require(!weakOwner.expired(),
            "moved VM retains backing after source and external owner retire");
        VmError error;
        requireInt(destination->runFunctionByName(artifact.program(), "nested", args, &error),
            15,
            "moved VM executes after original owner retires");
        destination.reset();
        require(weakOwner.expired(), "last moved VM releases actual backing");
    }
    std::puts(
        "PASSED: testPhysicalExecutionStorage (quota, move/copy, recursive call, await, retirement)");
}

} // namespace

int main()
{
    try {
        testPhysicalExecutionStorage();
        testFunctionIndexBorrowedLookup();
        testGlobalStorageBindingLifetime();
        testProgramOwnerAcrossHostReentry();
        testPublicArgumentReuse();
        testConstructionSnapshotAndFieldSpans();
        testInlineFloatOverwrite();
        testContiguousFieldInitialization();
        testLocalNilComparison();
        testScalarArithmetic();
        std::printf("PASSED: testScalarArithmetic\n");
        testControlFlowIf();
        std::printf("PASSED: testControlFlowIf\n");
        testLoopSum();
        std::printf("PASSED: testLoopSum\n");
        testFunctionCall();
        std::printf("PASSED: testFunctionCall\n");
        testFibonacci();
        std::printf("PASSED: testFibonacci\n");
        testComparisonAndLogic();
        std::printf("PASSED: testComparisonAndLogic\n");
        testListConstruction();
        std::printf("PASSED: testListConstruction\n");
        testClosureCapture();
        std::printf("PASSED: testClosureCapture\n");
        testStringConcat();
        std::printf("PASSED: testStringConcat\n");
        testReflectionMagicDispatch();
        std::printf("PASSED: testReflectionMagicDispatch\n");
        testDiscardedEntryReturn();
        testStaticReflectionArguments();
        testInlineReflectionOperand();
        testImmediateReflectedMethodCall();
        testReflectedFloatMembers();
        std::printf("PASSED: testImmediateReflectedMethodCall\n");
        testMakeInstanceUsesReflectedConstructor();
        std::printf("PASSED: testMakeInstanceUsesReflectedConstructor\n");
        testScriptInstanceMethodsReleaseWithoutReferenceCycle();
        std::printf("PASSED: testScriptInstanceMethodsReleaseWithoutReferenceCycle\n");
        testAllScriptValueKindsRelease();
        std::printf("PASSED: testAllScriptValueKindsRelease\n");
        testBitwiseAndShift();
        std::printf("PASSED: testBitwiseAndShift\n");
        testFastPathLocalAddIntConst();
        std::printf("PASSED: testFastPathLocalAddIntConst\n");
        testDictConstruction();
        std::printf("PASSED: testDictConstruction\n");
        testMetadataHostCallableWrongArity();
        std::printf("PASSED: testMetadataHostCallableWrongArity\n");
        testBytesRuntimeValue();
        std::printf("PASSED: testBytesRuntimeValue\n");
        testPointerAddressingParitySurface();
        std::printf("PASSED: testPointerAddressingParitySurface\n");
        testGeneratorAwaitContinuation();
        std::printf("PASSED: testGeneratorAwaitContinuation\n");
        testGeneratorFailedAwaitUnwindsCallerHandler();
        std::printf("PASSED: testGeneratorFailedAwaitUnwindsCallerHandler\n");
        testGeneratorSendAndClose();
        std::printf("PASSED: testGeneratorSendAndClose\n");
        testGeneratorThrow();
        std::printf("PASSED: testGeneratorThrow\n");
        testGeneratorBridgeIdentityV3();
        std::printf("PASSED: testGeneratorBridgeIdentityV3\n");
        testGeneratorBridgeDelegatedAwaitDepthBudget();
        std::printf("PASSED: testGeneratorBridgeDelegatedAwaitDepthBudget\n");
        testDeepDelegatedAwaitContinuationBudget();
        std::printf("PASSED: testDeepDelegatedAwaitContinuationBudget\n");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what());
        return 1;
    }

    if (g_failures > 0) {
        std::printf("\n%d test(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nAll ArpScript VM tests passed\n");
    return 0;
}
