#pragma once

#include <span>

namespace lapifors {

int run_import(std::span<char*> args);
int run_pkg(std::span<char*> args);
int run_tex(std::span<char*> args);
int run_mesh(std::span<char*> args);
int run_anim(std::span<char*> args);
int run_level(std::span<char*> args);
int run_sound(std::span<char*> args);
int run_movie(std::span<char*> args);
int run_script(std::span<char*> args);
int run_vm(std::span<char*> args);
#ifdef LAPIFORS_HAVE_VIEWER
int run_view(std::span<char*> args);
int run_fly(std::span<char*> args);
int run_run(std::span<char*> args);
#endif

}  // namespace lapifors
