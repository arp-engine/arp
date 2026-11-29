#pragma once

#if defined(TRACY_ENABLE)
#include <tracy/Tracy.hpp>
#define ARP_CPU_TRACE(name) ZoneScopedN(name)
#define ARP_CPU_TRACE_TEXT(data, size) ZoneText(data, size)
#else
#define ARP_CPU_TRACE(name) ((void)0)
#define ARP_CPU_TRACE_TEXT(data, size) ((void)0)
#endif
