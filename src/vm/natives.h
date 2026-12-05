#pragma once

#include "vm/runtime.h"

namespace lapifors::vm {

// Registers the native functions of Core.Object.
void register_core_natives(Runtime& rt);

}  // namespace lapifors::vm
