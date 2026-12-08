#pragma once

// Fonts built into the launcher (both SIL Open Font License; downloaded by
// CMake and turned into arrays by cmake/Embed.cmake).

#include <cstddef>

namespace lapifors::launcher::fonts {

extern const unsigned char cinzel[];  // Cinzel (titles)
extern const std::size_t cinzel_size;
extern const unsigned char lato_regular[];  // Lato (text)
extern const std::size_t lato_regular_size;
extern const unsigned char lato_bold[];
extern const std::size_t lato_bold_size;

}  // namespace lapifors::launcher::fonts
