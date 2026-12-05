#pragma once

// The VM's global name table: case-insensitive interned strings, as Unreal's
// FName. Index 0 is "None".

#include <string>
#include <string_view>

#include "vm/value.h"

namespace lapifors::vm {

NameId intern(std::string_view text);
const std::string& name_text(NameId id);
// Looks a name up without adding it; -1 if it was never interned.
NameId find_name(std::string_view text);

}  // namespace lapifors::vm
