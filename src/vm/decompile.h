#pragma once

// Prints compiled UnrealScript as readable text, for working out what the
// game's scripts do when a package carries no source.

#include <string>

#include "vm/runtime.h"

namespace lapifors::vm {

// One function or state: its signature, locals and statements, each statement
// prefixed by its bytecode offset so jumps ("goto 0x1a") can be followed.
std::string decompile(Runtime& rt, const Struct& s);

// A whole class: variables, functions and states.
std::string decompile_class(Runtime& rt, const Class& c);

}  // namespace lapifors::vm
