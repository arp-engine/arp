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
#include "script/plugin/plugin_registrar.h"
#include "script/runtime/module_registry.h"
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

void testImmediateReflectedMethodCall()
{
    using arp::reflection::registration::class_;

    struct Receiver {
        int value = 0;

        int combine(int first, int second) const
        {
            if (first < 0)
                throw std::runtime_error("native exception");
            return value + first * 10 + second;
        }
    };

    auto reflected = class_<Receiver>("ImmediateReflectedReceiver");
    reflected.property("value", &Receiver::value).method("combine", &Receiver::combine);
    ScriptPluginRegistrar registrar("immediate_reflection");
    require(
        registrar.bindType("ImmediateReflectedReceiver", reflected.info()), "bind receiver type");
    ModuleRegistry registry;
    require(registry.installPluginModule("immediate_reflection", registrar.build()),
        "install receiver type");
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

void testConstructionSnapshotAndFieldSpans()
{
    auto compiled =
        test::buildInterpreter("class FieldSpanPair:\n"
                               "    left: float\n    right: float\n"
                               "    def __init__(self, value: float):\n"
                               "        self.left = value\n        self.right = value\n"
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
        testConstructionSnapshotAndFieldSpans();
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
        testImmediateReflectedMethodCall();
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
