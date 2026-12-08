#pragma once

#include <span>

namespace lapifors {

// `lapifors launcher` (and `lapifors` on its own): the launcher window.
int run_launcher(std::span<char*> args);

}  // namespace lapifors
