#include "script/bindings/quickjs_binding.h"

#include "reflection/reflection.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <quickjs.h>
#include <stdexcept>
#include <utility>

namespace arp::script {
namespace {

using reflection::class_info;
using reflection::object;
using reflection::typeinfo;
using Clock = std::chrono::steady_clock;

class JsValue {
public:
    JsValue(JSContext* context, JSValue value) : context_(context), value_(value) {}

    ~JsValue() { JS_FreeValue(context_, value_); }

    JsValue(const JsValue&) = delete;
    JsValue& operator=(const JsValue&) = delete;

    JSValue get() const { return value_; }

    JSValue release() { return std::exchange(value_, JS_UNDEFINED); }

private:
    JSContext* context_;
    JSValue value_;
};

class JsAllocator {
public:
    static constexpr std::size_t alignment = alignof(std::max_align_t);

    static void* allocate(void*, std::size_t bytes)
    {
        if (bytes > (std::numeric_limits<std::size_t>::max)() - alignment)
            return nullptr;
        try {
            auto* header = static_cast<std::byte*>(
                core::defaultCpuMemoryResource().allocate(bytes + alignment, alignment));
            std::memcpy(header, &bytes, sizeof(bytes));
            return header + alignment;
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    static std::size_t size(const void* data)
    {
        if (!data)
            return 0;
        std::size_t bytes;
        std::memcpy(&bytes, static_cast<const std::byte*>(data) - alignment, sizeof(bytes));
        return bytes;
    }

    static void free(void*, void* data)
    {
        if (data)
            core::defaultCpuMemoryResource().deallocate(
                static_cast<std::byte*>(data) - alignment, size(data) + alignment, alignment);
    }

    static void* calloc(void* user, std::size_t count, std::size_t bytes)
    {
        if (count && bytes > (std::numeric_limits<std::size_t>::max)() / count)
            return nullptr;
        auto* data = allocate(user, count * bytes);
        if (data)
            std::memset(data, 0, count * bytes);
        return data;
    }

    static void* resize(void* user, void* old, std::size_t bytes)
    {
        if (!bytes) {
            free(user, old);
            return nullptr;
        }
        auto* data = allocate(user, bytes);
        if (data && old) {
            std::memcpy(data, old, (std::min)(size(old), bytes));
            free(user, old);
        }
        return data;
    }
};

// These are the scalar representations admitted by the prototype.
template <typename F> bool visitScalar(const class_info* type, F&& visitor)
{
    return [&]<typename... T>(std::type_identity<T>...) {
        return (
            (type == reflection::type_of<T>()->class_() && (visitor.template operator()<T>(), true))
            || ...);
    }(std::type_identity<bool>{},
               std::type_identity<core::pmr::String>{},
               std::type_identity<float>{},
               std::type_identity<double>{},
               std::type_identity<std::int8_t>{},
               std::type_identity<std::uint8_t>{},
               std::type_identity<std::int16_t>{},
               std::type_identity<std::uint16_t>{},
               std::type_identity<std::int32_t>{},
               std::type_identity<std::uint32_t>{},
               std::type_identity<std::int64_t>{},
               std::type_identity<std::uint64_t>{});
}

template <typename T> constexpr bool bigInteger = std::is_integral_v<T> && sizeof(T) == 8;

template <typename T> JSValue encodeScalar(JSContext* ctx, const object& value)
{
    auto* data = value.ptr<T>();
    if (!data)
        return JS_ThrowTypeError(ctx, "ARP_TS_RESULT: invalid native scalar");
    if constexpr (std::is_same_v<T, bool>)
        return JS_NewBool(ctx, *data);
    else if constexpr (std::is_same_v<T, core::pmr::String>)
        return JS_NewStringLen(ctx, data->data(), data->size());
    else if constexpr (bigInteger<T> && std::is_signed_v<T>)
        return JS_NewBigInt64(ctx, *data);
    else if constexpr (bigInteger<T>)
        return JS_NewBigUint64(ctx, *data);
    else
        return JS_NewFloat64(ctx, static_cast<double>(*data));
}

template <typename T> object decodeScalar(JSContext* ctx, JSValue input)
{
    if constexpr (std::is_same_v<T, bool>) {
        if (JS_IsBool(input))
            return object(JS_ToBool(ctx, input) != 0);
    } else if constexpr (std::is_same_v<T, core::pmr::String> || bigInteger<T>) {
        if (std::is_same_v<T, core::pmr::String> ? JS_IsString(input) : JS_IsBigInt(input)) {
            std::size_t size = 0;
            const char* text = JS_ToCStringLen(ctx, &size, input);
            if (text) {
                if constexpr (std::is_same_v<T, core::pmr::String>) {
                    struct StringLease {
                        JSContext* ctx;
                        const char* text;

                        ~StringLease() { JS_FreeCString(ctx, text); }
                    } lease{ctx, text};

                    return object(core::pmr::String(text, size, &core::defaultCpuMemoryResource()));
                } else {
                    T number{};
                    const auto parsed = std::from_chars(text, text + size, number);
                    const bool valid = parsed.ec == std::errc{} && parsed.ptr == text + size;
                    JS_FreeCString(ctx, text);
                    if (valid)
                        return object(number);
                }
            }
        }
    } else {
        double number = 0;
        if (JS_IsNumber(input) && JS_ToFloat64(ctx, &number, input) == 0 && std::isfinite(number)
            && number >= static_cast<double>((std::numeric_limits<T>::lowest)())
            && number <= static_cast<double>((std::numeric_limits<T>::max)())) {
            if constexpr (std::is_integral_v<T>) {
                if (std::trunc(number) == number)
                    return object(static_cast<T>(number));
            } else {
                return object(static_cast<T>(number));
            }
        }
    }
    return object::undefined();
}

} // namespace

class QuickJsBinding::Realm {
public:
    explicit Realm(std::chrono::milliseconds budget) : budget_(budget) {}

    ~Realm()
    {
        if (ctx_) {
            JS_FreeValue(ctx_, update_);
            for (auto& type : types_)
                JS_FreeValue(ctx_, type.prototype);
            JS_FreeContext(ctx_);
        }
        if (runtime_)
            JS_FreeRuntime(runtime_);
    }

    void initialize(std::initializer_list<Type> specs, std::size_t memoryBytes)
    {
        static const JSMallocFunctions allocator{JsAllocator::calloc,
            JsAllocator::allocate,
            JsAllocator::free,
            JsAllocator::resize,
            JsAllocator::size};
        runtime_ = JS_NewRuntime2(&allocator, nullptr);
        if (!runtime_)
            throw std::bad_alloc();
        JS_SetMemoryLimit(runtime_, memoryBytes);
        ctx_ = JS_NewContext(runtime_);
        if (!ctx_)
            throw std::bad_alloc();
        JS_SetContextOpaque(ctx_, this);
        JS_SetInterruptHandler(
            runtime_,
            [](JSRuntime*, void* self) -> int {
                auto& realm = *static_cast<Realm*>(self);
                realm.interrupted_ = Clock::now() >= realm.deadline_;
                return realm.interrupted_;
            },
            this);
        JS_NewClassID(runtime_, &classId_);
        JSClassDef wrapper{};
        wrapper.class_name = "ArpReflection";
        wrapper.finalizer = [](JSRuntime*, JSValue value) {
            auto* native = static_cast<object*>(JS_GetOpaque(value, JS_GetClassID(value)));
            if (native)
                core::destroyCpuAllocatedUnique<object>(native);
        };
        if (JS_NewClass(runtime_, classId_, &wrapper) < 0)
            throw std::bad_alloc();

        types_.reserve(specs.size());
        for (const auto& spec : specs) {
            if (!spec.reflection || findType(spec.reflection))
                throw std::invalid_argument("ARP_TS_EXPORT: missing or duplicate reflected class");
            types_.emplace_back(spec.reflection, spec.engineOwned);
        }
        auto* registered = types_.data();
        for (const auto& spec : specs)
            prepare(*registered++, spec.members);
        for (auto& type : types_)
            install(type);
    }

    core::pmr::String declarations() const
    {
        core::pmr::String text(&core::defaultCpuMemoryResource());
        text += "// Generated from ARP runtime reflection.\n";
        for (const auto& type : types_) {
            text += "declare const __arp";
            text += type.info->name();
            text += ": unique symbol;\ninterface ";
            text += type.info->name();
            text += " {\n  readonly [__arp";
            text += type.info->name();
            text += "]: true;\n";
            for (const auto& member : type.members) {
                text += "  ";
                if (member.readOnly)
                    text += "readonly ";
                text += member.name;
                if (member.method) {
                    text += '(';
                    for (std::size_t i = 0; i < member.parameters.size(); ++i) {
                        if (i)
                            text += ", ";
                        char number[32];
                        auto index = std::to_chars(number, number + sizeof(number), i);
                        text += "arg";
                        text.append(number, index.ptr);
                        text += ": ";
                        text += typeName(member.parameters[i].ti);
                    }
                    text += ')';
                }
                text += ": ";
                text += typeName(member.result);
                if (member.nullable)
                    text += " | null";
                text += ";\n";
            }
            text += "}\n";
        }
        return text;
    }

    bool load(std::string_view source, const char* filename)
    {
        if (!JS_IsUndefined(update_))
            return fail("ARP_TS_MODULE: this realm already has a module");
        begin();
        core::pmr::String terminated(source, &core::defaultCpuMemoryResource());
        JsValue compiled(ctx_,
            JS_Eval(ctx_,
                terminated.c_str(),
                terminated.size(),
                filename,
                JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
        if (JS_IsException(compiled.get()))
            return exception();
        auto* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled.get()));
        JsValue evaluated(ctx_, JS_EvalFunction(ctx_, JS_DupValue(ctx_, compiled.get())));
        if (JS_IsException(evaluated.get()))
            return exception();
        if (JS_PromiseState(ctx_, evaluated.get()) == JS_PROMISE_REJECTED)
            return exception(JS_PromiseResult(ctx_, evaluated.get()));
        if (JS_PromiseState(ctx_, evaluated.get()) == JS_PROMISE_PENDING
            || JS_IsJobPending(runtime_))
            return fail("ARP_TS_ASYNC: module initialization must be synchronous");
        JsValue exports(ctx_, JS_GetModuleNamespace(ctx_, module));
        if (JS_IsException(exports.get()))
            return exception();
        JsValue hook(ctx_, JS_GetPropertyStr(ctx_, exports.get(), "on_update"));
        if (JS_IsException(hook.get()))
            return exception();
        if (!JS_IsFunction(ctx_, hook.get()))
            return fail("ARP_TS_MODULE: expected an exported on_update function");
        update_ = hook.release();
        return true;
    }

    bool update(const object& entity, double dt)
    {
        if (JS_IsUndefined(update_) || !std::isfinite(dt))
            return fail("ARP_TS_UPDATE: module or delta time is invalid");
        begin();
        JsValue receiver(ctx_, wrap(entity));
        if (JS_IsException(receiver.get()))
            return exception();
        JSValue arguments[]{receiver.get(), JS_NewFloat64(ctx_, dt)};
        JsValue result(ctx_, JS_Call(ctx_, update_, JS_UNDEFINED, 2, arguments));
        if (JS_IsException(result.get()))
            return exception();
        if (JS_PromiseState(ctx_, result.get()) != JS_PROMISE_NOT_A_PROMISE
            || JS_IsJobPending(runtime_))
            return fail("ARP_TS_ASYNC: on_update must complete synchronously");
        if (!JS_IsUndefined(result.get()))
            return fail("ARP_TS_UPDATE: on_update must return void");
        return true;
    }

    const auto& diagnostic() const { return diagnostic_; }

private:
    struct Binding {
        core::pmr::String name{&core::defaultCpuMemoryResource()};
        const class_info* owner = nullptr;
        object field;
        const typeinfo* result = nullptr;
        core::pmr::Vector<reflection::parameter> parameters{&core::defaultCpuMemoryResource()};
        bool method = false;
        bool readOnly = false;
        bool nullable = false;
    };

    struct BoundType {
        BoundType(const class_info* reflection, bool owned) : info(reflection), engineOwned(owned)
        {}

        const class_info* info;
        bool engineOwned;
        JSValue prototype = JS_UNDEFINED;
        core::pmr::Vector<Binding> members{&core::defaultCpuMemoryResource()};
    };

    enum Access { Invoke, Get, Set };

    const BoundType* findType(const class_info* info) const
    {
        const auto found = std::ranges::find(types_, info, &BoundType::info);
        return found == types_.end() ? nullptr : &*found;
    }

    const std::string_view typeName(const typeinfo* reflected) const
    {
        if (reflected->is<void>())
            return "void";
        if (!reflected->is_pointer()) {
            std::string_view name;
            if (visitScalar(reflected->class_(), [&]<typename T> {
                    if constexpr (std::is_same_v<T, bool>)
                        name = "boolean";
                    else if constexpr (std::is_same_v<T, core::pmr::String>)
                        name = "string";
                    else
                        name = bigInteger<T> ? "bigint" : "number";
                }))
                return name;
        }
        if (const auto* bound = findType(reflected->class_()))
            return bound->info->name();
        return {};
    }

    void prepare(BoundType& type, std::initializer_list<Member> specs)
    {
        for (const auto& spec : specs) {
            auto& member = type.members.emplace_back();
            member.name = spec.name;
            member.owner = type.info;
            member.field = type.info->get_field(spec.name);
            member.nullable = spec.nullableResult;
            if (member.field.is<reflection::function>()) {
                const auto* function = member.field.ptr<reflection::function>();
                if (function->is_static())
                    invalidMember(member);
                member.method = true;
                member.result = function->return_type();
                member.parameters = function->params_info();
                for (const auto& parameter : member.parameters) {
                    const auto* valueType = findType(parameter.ti->class_());
                    if (parameter.is_volatile || parameter.ti->is_pointer()
                        || parameter.ti->is_rvalue_reference()
                        || (parameter.ti->is_reference() && !parameter.is_const)
                        || (valueType && valueType->engineOwned) || typeName(parameter.ti).empty())
                        invalidMember(member);
                }
            } else if (member.field.is<reflection::property>()) {
                const auto* property = member.field.ptr<reflection::property>();
                member.readOnly = property->is_readonly();
                member.result = property->type();
                if (member.result->is_pointer())
                    invalidMember(member);
            } else {
                invalidMember(member);
            }
            const auto* resultType = findType(member.result->class_());
            if (typeName(member.result).empty() || member.result->is_pointer() != member.nullable
                || (member.nullable && (!resultType || !resultType->engineOwned))
                || (resultType && resultType->engineOwned && !member.nullable))
                invalidMember(member);
        }
    }

    [[noreturn]] static void invalidMember(const Binding& member)
    {
        core::pmr::String message(
            "ARP_TS_EXPORT: unsupported or missing member ", &core::defaultCpuMemoryResource());
        message += member.owner->name();
        message += '.';
        message += member.name;
        throw std::invalid_argument(message.c_str());
    }

    void install(BoundType& type)
    {
        type.prototype = JS_NewObjectProto(ctx_, JS_NULL);
        if (JS_IsException(type.prototype))
            throw std::bad_alloc();
        for (auto& member : type.members) {
            auto closure = [&](Access access, int arity) {
                return JS_NewCClosure(
                    ctx_, dispatch, member.name.c_str(), nullptr, arity, access, &member);
            };
            if (member.method) {
                JsValue method(ctx_, closure(Invoke, static_cast<int>(member.parameters.size())));
                if (JS_IsException(method.get())
                    || JS_DefinePropertyValueStr(ctx_,
                           type.prototype,
                           member.name.c_str(),
                           method.release(),
                           JS_PROP_ENUMERABLE)
                        < 0)
                    throw std::bad_alloc();
                continue;
            }
            JsValue getter(ctx_, closure(Get, 0));
            JsValue setter(ctx_, member.readOnly ? JS_UNDEFINED : closure(Set, 1));
            if (JS_IsException(getter.get()) || JS_IsException(setter.get()))
                throw std::bad_alloc();
            const JSAtom name = JS_NewAtom(ctx_, member.name.c_str());
            if (name == JS_ATOM_NULL)
                throw std::bad_alloc();
            const int result = JS_DefinePropertyGetSet(
                ctx_, type.prototype, name, getter.release(), setter.release(), JS_PROP_ENUMERABLE);
            JS_FreeAtom(ctx_, name);
            if (result < 0)
                throw std::bad_alloc();
        }
        if (JS_PreventExtensions(ctx_, type.prototype) < 0)
            throw std::bad_alloc();
    }

    static JSValue dispatch(
        JSContext* ctx, JSValue receiver, int argc, JSValue* argv, int access, void* opaque)
    {
        auto& realm = *static_cast<Realm*>(JS_GetContextOpaque(ctx));
        try {
            return realm.invoke(*static_cast<const Binding*>(opaque),
                receiver,
                argc,
                argv,
                static_cast<Access>(access));
        } catch (const std::bad_alloc&) {
            return JS_ThrowOutOfMemory(ctx);
        } catch (const std::exception& error) {
            return JS_ThrowInternalError(ctx, "ARP_TS_NATIVE: %s", error.what());
        } catch (...) {
            return JS_ThrowInternalError(ctx, "ARP_TS_NATIVE: native call failed");
        }
    }

    JSValue invoke(const Binding& member, JSValue receiver, int argc, JSValue* argv, Access access)
    {
        auto* native = static_cast<object*>(JS_GetOpaque(receiver, classId_));
        if (!native
            || (native->class_() != member.owner
                && (!native->is_native_reference() || !member.owner->is_base_of(native->class_()))))
            return JS_ThrowTypeError(
                ctx_, "ARP_TS_RECEIVER: invalid receiver for %s", member.name.c_str());
        if (native->is_native_reference() && !native->native_reference_alive())
            return JS_ThrowReferenceError(ctx_, "ARP_TS_EXPIRED: %s", member.name.c_str());

        if (access != Invoke) {
            const auto& property = member.field.cast<const reflection::property&>();
            if (argc != (access == Set ? 1 : 0))
                return JS_ThrowTypeError(
                    ctx_, "ARP_TS_ARGUMENT: invalid accessor arity for %s", member.name.c_str());
            if (access == Get)
                return encode(property.get_value(*native), member);
            auto value = decode(argv[0], member.result);
            if (value.is_undefined())
                return JS_ThrowTypeError(
                    ctx_, "ARP_TS_ARGUMENT: invalid property value for %s", member.name.c_str());
            property.set_value(*native, value);
            return JS_UNDEFINED;
        }

        if (static_cast<std::size_t>(argc) != member.parameters.size())
            return JS_ThrowTypeError(
                ctx_, "ARP_TS_ARGUMENT: wrong number of arguments for %s", member.name.c_str());
        core::pmr::Vector<object> arguments{&core::defaultCpuMemoryResource()};
        arguments.reserve(member.parameters.size());
        for (int i = 0; i < argc; ++i) {
            auto value = decode(argv[i], member.parameters[static_cast<std::size_t>(i)].ti);
            if (value.is_undefined())
                return JS_ThrowTypeError(
                    ctx_, "ARP_TS_ARGUMENT: invalid argument %d to %s", i + 1, member.name.c_str());
            arguments.push_back(std::move(value));
        }
        return encode(
            member.field.cast<const reflection::function&>().call_v(*native, arguments), member);
    }

    object decode(JSValue input, const typeinfo* target)
    {
        object decoded = object::undefined();
        if (visitScalar(target->class_(), [&]<typename T> {
                decoded = decodeScalar<T>(ctx_, input);
            }))
            return decoded;
        auto* payload = static_cast<object*>(JS_GetOpaque(input, classId_));
        if (payload && !payload->is_native_reference() && payload->class_() == target->class_())
            return *payload;
        return decoded;
    }

    JSValue encode(object value, const Binding& member)
    {
        if (value.is_undefined()) {
            if (member.result->is<void>())
                return JS_UNDEFINED;
            if (member.nullable)
                return JS_NULL;
            return JS_ThrowTypeError(
                ctx_, "ARP_TS_RESULT: missing value from %s", member.name.c_str());
        }
        if (member.nullable)
            return wrap(std::move(value), member.result->class_());
        if (value.class_() != member.result->class_())
            return JS_ThrowTypeError(
                ctx_, "ARP_TS_RESULT: wrong native type from %s", member.name.c_str());
        JSValue scalar = JS_UNDEFINED;
        if (visitScalar(value.class_(), [&]<typename T> {
                scalar = encodeScalar<T>(ctx_, value);
            }))
            return scalar;
        return wrap(std::move(value));
    }

    JSValue wrap(object value, const class_info* exportedAs = nullptr)
    {
        const auto* type = findType(exportedAs ? exportedAs : value.class_());
        if (!type || value.is_native_reference() != type->engineOwned
            || (type->info != value.class_() && !type->info->is_base_of(value.class_())))
            return JS_ThrowTypeError(ctx_, "ARP_TS_EXPORT: native value has no matching export");
        if (type->engineOwned && !value.native_reference_alive())
            return JS_ThrowReferenceError(ctx_, "ARP_TS_EXPIRED: native object was destroyed");
        JsValue wrapper(ctx_, JS_NewObjectProtoClass(ctx_, type->prototype, classId_));
        if (JS_IsException(wrapper.get()))
            return JS_EXCEPTION;
        if (JS_PreventExtensions(ctx_, wrapper.get()) < 0)
            return JS_EXCEPTION;
        auto payload = core::makeUnique<object>(std::move(value));
        if (JS_SetOpaque(wrapper.get(), payload.get()) < 0)
            return JS_ThrowInternalError(ctx_, "ARP_TS_EXPORT: failed to attach native value");
        (void)payload.release();
        return wrapper.release();
    }

    void begin()
    {
        diagnostic_.clear();
        deadline_ = Clock::now() + budget_;
        interrupted_ = false;
    }

    bool fail(std::string_view diagnostic)
    {
        diagnostic_ = diagnostic;
        return false;
    }

    bool exception() { return exception(JS_GetException(ctx_)); }

    bool exception(JSValue value)
    {
        JsValue error(ctx_, value);
        if (interrupted_)
            return fail("ARP_TS_TIMEOUT: execution budget exceeded");
        const char* message = JS_ToCString(ctx_, error.get());
        if (!message)
            return fail("ARP_TS_EXCEPTION: unable to format exception");
        fail(message);
        JS_FreeCString(ctx_, message);
        return false;
    }

    const std::chrono::milliseconds budget_;
    Clock::time_point deadline_{};
    bool interrupted_ = false;
    JSRuntime* runtime_ = nullptr;
    JSContext* ctx_ = nullptr;
    JSClassID classId_ = 0;
    JSValue update_ = JS_UNDEFINED;
    core::pmr::Vector<BoundType> types_{&core::defaultCpuMemoryResource()};
    core::pmr::String diagnostic_{&core::defaultCpuMemoryResource()};
};

QuickJsBinding::QuickJsBinding(std::initializer_list<Type> types,
    std::size_t memoryBytes,
    std::chrono::milliseconds executionBudget)
    : realm_(core::makeUnique<Realm>(executionBudget))
{
    realm_->initialize(types, memoryBytes);
}

QuickJsBinding::~QuickJsBinding() = default;

core::pmr::String QuickJsBinding::declarations() const
{
    return realm_->declarations();
}

bool QuickJsBinding::load(std::string_view source, const char* filename)
{
    return realm_->load(source, filename);
}

bool QuickJsBinding::update(const object& entity, double dt)
{
    return realm_->update(entity, dt);
}

std::string_view QuickJsBinding::diagnostic() const
{
    return realm_->diagnostic();
}

} // namespace arp::script
