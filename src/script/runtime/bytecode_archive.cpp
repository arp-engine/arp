#include "script/runtime/bytecode_archive.h"

#include "core/encoding/binary_stream.h"
#include "script/interpreter/bytecode.h"

#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace arp::script {
namespace {

constexpr std::uint64_t magic = 0x32434254505241ull;
constexpr std::uint32_t maxItems = 2u * 1024u * 1024u;
constexpr std::uint32_t maxString = 1024u * 1024u;

template <class A, class T> void fields(A& a, T& v)
{
    using U = std::remove_cv_t<T>;
    if constexpr (std::is_same_v<U, Program>)
        a(v.bytecodeVersion,
            v.bytecodeFingerprint,
            v.artifactIdentity,
            v.functions,
            v.funcIndex,
            v.functionIdIndex,
            v.methodSets,
            v.constructorIndex,
            v.entry,
            v.init,
            v.globalCount,
            v.globalSlots,
            v.classSchemas);
    else if constexpr (std::is_same_v<U, ScriptArtifactIdentity>)
        a(v.moduleId,
            v.moduleVersion,
            v.semanticAbiVersion,
            v.typedIrVersion,
            v.sourceHash,
            v.dependencyGraphHash,
            v.reflectionRegistryHash,
            v.typedIrFingerprint);
    else if constexpr (std::is_same_v<U, Function>)
        a(v.id,
            v.name,
            v.params,
            v.fixedParams,
            v.isVariadic,
            v.isGenerator,
            v.hasYieldFrom,
            v.results,
            v.locals,
            v.captureCount,
            v.maxStack,
            v.resultType,
            v.paramTypes,
            v.nullableParams,
            v.paramClassNames,
            v.variadicElementType,
            v.variadicElementNullable,
            v.variadicElementClassName,
            v.code,
            v.debugLocals,
            v.safepoints,
            v.exceptionRegions,
            v.delegationSites);
    else if constexpr (std::is_same_v<U, Instruction>)
        a(v.op, v.a, v.b, v.i64, v.s, v.pos);
    else if constexpr (std::is_same_v<U, SourcePos>)
        a(v.file, v.line, v.column);
    else if constexpr (std::is_same_v<U, DebugLocal>)
        a(v.name, v.slot, v.kind, v.typeName, v.startPc, v.endPc);
    else if constexpr (std::is_same_v<U, BytecodeSafepoint>)
        a(v.id, v.pc, v.resumeLabel, v.source, v.canonicalSlots);
    else if constexpr (std::is_same_v<U, BytecodeExceptionRegion>)
        a(v.id, v.startPc, v.endPc, v.handlerPc, v.handlerBlockId, v.catchType, v.source);
    else if constexpr (std::is_same_v<U, DelegationSiteMetadata>)
        a(v.sourcePc,
            v.initPc,
            v.rangePc,
            v.branchPc,
            v.loadPc,
            v.yieldPc,
            v.backEdgePc,
            v.exitPc,
            v.sourceSlot,
            v.indexSlot,
            v.valueSlot);
    else
        static_assert(!sizeof(T), "Unmapped bytecode archive field");
}

void writeUnsigned(core::encoding::BinaryWriter& stream, std::uint64_t value)
{
    while (value >= 0x80) {
        stream.integer((value & 0x7f) | 0x80, 1);
        value >>= 7;
    }
    stream.integer(value, 1);
}

std::uint64_t readUnsigned(core::encoding::BinaryReader& stream, std::uint64_t max)
{
    std::uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        const auto byte = stream.integer(1);
        const auto payload = byte & 0x7f;
        if (payload > (max >> shift))
            break;
        value |= payload << shift;
        if (value <= max && byte < 0x80 && (shift == 0 || payload != 0))
            return value;
        if (byte < 0x80)
            break;
    }
    throw std::runtime_error("BYTECODE-ARCHIVE-INTEGER");
}

class Writer {
public:
    core::encoding::BinaryWriter stream{kBytecodeArchiveLimit};

    template <class... T> void operator()(const T&... values) { (field(values), ...); }

private:
    core::pmr::Map<core::pmr::String, std::uint32_t, std::less<>> strings_{
        &core::defaultCpuMemoryResource()};

    void count(std::size_t size)
    {
        if (size > maxItems)
            throw std::runtime_error("BYTECODE-ARCHIVE-COUNT");
        writeUnsigned(stream, size);
    }

    void field(const core::pmr::String& value)
    {
        if (value.empty()) {
            writeUnsigned(stream, 0);
            return;
        }
        const auto found = strings_.find(value);
        if (found != strings_.end()) {
            writeUnsigned(stream, found->second);
            return;
        }
        if (value.size() > maxString || strings_.size() == maxItems)
            throw std::runtime_error("BYTECODE-ARCHIVE-STRING");
        const auto id = static_cast<std::uint32_t>(strings_.size() + 1);
        strings_.emplace(value, id);
        writeUnsigned(stream, id);
        stream.text(value);
    }

    template <class T> void field(const core::pmr::Vector<T>& values)
    {
        count(values.size());
        for (const auto& v : values)
            field(v);
    }

    template <class K, class V, class C> void field(const core::pmr::Map<K, V, C>& values)
    {
        count(values.size());
        for (const auto& item : values)
            (*this)(item.first, item.second);
    }

    template <class T> void field(const T& value)
    {
        if constexpr (std::is_enum_v<T> || std::is_same_v<T, bool>) {
            writeUnsigned(stream, static_cast<std::uint64_t>(value));
        } else if constexpr (std::is_signed_v<T>) {
            const auto bits = static_cast<std::uint64_t>(value);
            writeUnsigned(stream, (bits << 1) ^ (value < 0 ? UINT64_MAX : 0));
        } else if constexpr (std::is_integral_v<T>) {
            writeUnsigned(stream, value);
        } else {
            fields(*this, value);
        }
    }
};

class Reader {
public:
    explicit Reader(core::ArrayView<const std::uint8_t> bytes) : stream(bytes) {}

    core::encoding::BinaryReader stream;

    template <class... T> void operator()(T&... values) { (field(values), ...); }

private:
    core::pmr::Vector<core::pmr::String> strings_{&core::defaultCpuMemoryResource()};
    std::size_t remainingItems_ = maxItems;
    std::size_t remainingStringBytes_ = kBytecodeArchiveLimit;

    std::size_t count()
    {
        const auto n = readUnsigned(stream, remainingItems_);
        if (n > remainingItems_ || n > stream.remaining())
            throw std::runtime_error("BYTECODE-ARCHIVE-COUNT");
        remainingItems_ -= static_cast<std::size_t>(n);
        return static_cast<std::size_t>(n);
    }

    void field(core::pmr::String& value)
    {
        const auto id = readUnsigned(stream, strings_.size() + 1);
        if (!id)
            return;
        if (id == strings_.size() + 1) {
            if (strings_.size() == maxItems)
                throw std::runtime_error("BYTECODE-ARCHIVE-STRING-COUNT");
            strings_.push_back(stream.text(maxString));
        }
        if (id > strings_.size())
            throw std::runtime_error("BYTECODE-ARCHIVE-STRING-ID");
        const auto& text = strings_[static_cast<std::size_t>(id - 1)];
        if (text.size() > remainingStringBytes_)
            throw std::runtime_error("BYTECODE-ARCHIVE-STRING-BUDGET");
        remainingStringBytes_ -= text.size();
        value = text;
    }

    template <class T> void field(core::pmr::Vector<T>& values)
    {
        const auto n = count();
        for (std::size_t i = 0; i < n; ++i)
            field(values.emplace_back());
    }

    template <class K, class V, class C> void field(core::pmr::Map<K, V, C>& values)
    {
        const auto n = count();
        for (std::size_t i = 0; i < n; ++i) {
            K key;
            field(key);
            auto inserted = values.try_emplace(std::move(key));
            if (!inserted.second)
                throw std::runtime_error("BYTECODE-ARCHIVE-DUPLICATE");
            field(inserted.first->second);
        }
    }

    template <class T> void field(T& value)
    {
        if constexpr (std::is_same_v<T, bool>) {
            const auto n = stream.integer(1);
            if (n > 1)
                throw std::runtime_error("BYTECODE-ARCHIVE-BOOL");
            value = n != 0;
        } else if constexpr (std::is_enum_v<T>) {
            const auto n = readUnsigned(stream,
                std::numeric_limits<std::make_unsigned_t<std::underlying_type_t<T>>>::max());
            if ((std::is_same_v<T, Opcode> && n >= static_cast<unsigned>(Opcode::OpcodeCount))
                || (std::is_same_v<T, RuntimeType> && n > static_cast<unsigned>(RuntimeType::Class))
                || (std::is_same_v<T, LocalKind> && n > static_cast<unsigned>(LocalKind::Capture)))
                throw std::runtime_error("BYTECODE-ARCHIVE-ENUM");
            value = static_cast<T>(n);
        } else if constexpr (std::is_integral_v<T>) {
            using Bits = std::make_unsigned_t<T>;
            const auto encoded = readUnsigned(stream, std::numeric_limits<Bits>::max());
            const auto n = static_cast<Bits>(
                std::is_signed_v<T> ? (encoded >> 1) ^ (encoded & 1 ? UINT64_MAX : 0) : encoded);
            std::memcpy(&value, &n, sizeof(value));
        } else
            fields(*this, value);
    }
};

} // namespace

core::pmr::Vector<std::uint8_t> writeBytecodeArchive(const Program& program)
{
    if (program.bytecodeVersion != kInterpreterBytecodeVersion || !program.hostFunctions.empty()
        || !program.hostIndex.empty())
        throw std::runtime_error("BYTECODE-ARCHIVE-UNSUPPORTED-PROGRAM");
    Writer writer;
    writer.stream.integer(magic);
    writer(program);
    return writer.stream.take();
}

ScriptResult readBytecodeArchive(core::ArrayView<const std::uint8_t> bytes, Program& program)
{
    try {
        Reader reader(bytes);
        if (bytes.size() > kBytecodeArchiveLimit || reader.stream.integer() != magic)
            throw std::runtime_error("BYTECODE-ARCHIVE-VERSION");
        Program decoded;
        reader(decoded);
        if (reader.stream.remaining())
            throw std::runtime_error("BYTECODE-ARCHIVE-TRAILING");
        program = std::move(decoded);
        return ScriptResult::success();
    } catch (const std::exception& error) {
        return ScriptResult::failure(
            ScriptDiagnosticCode::TypedIrInvalid, core::pmr::String(error.what()));
    }
}

} // namespace arp::script
