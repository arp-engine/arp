#pragma once

#include "core/container/array_view.h"
#include "script/runtime/diagnostics.h"

#include <cstdint>

namespace arp::script {

struct Program;

inline constexpr std::size_t kBytecodeArchiveLimit = 96u * 1024u * 1024u;

// Portable IR only: no native addresses, VM objects or derived execution plans.
ARP_API core::pmr::Vector<std::uint8_t> writeBytecodeArchive(const Program&);
// Decoding checks the archive format; the interpreter must still validate Program before execution.
ARP_API ScriptResult readBytecodeArchive(core::ArrayView<const std::uint8_t>, Program&);

} // namespace arp::script
