#pragma once

#include <span>

namespace lapifors {

int run_import(std::span<char*> args);
int run_pkg(std::span<char*> args);
int run_tex(std::span<char*> args);

}  // namespace lapifors
