#pragma once

// Compatibility include for Interpreter consumers. The canonical suspended
// continuation contract belongs to the Script runtime so DirectNative does
// not depend on the Interpreter include hierarchy.
#include "script/runtime/suspended_frame.h"
