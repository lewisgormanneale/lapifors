#pragma once

// Fonts built into the launcher (both SIL Open Font License; downloaded by
// CMake and turned into arrays by cmake/Embed.cmake).

#include <cstddef>

namespace lapifors::launcher::fonts {

extern const unsigned char garamond[];  // EB Garamond (titles)
extern const std::size_t garamond_size;
extern const unsigned char fira_regular[];  // Fira Sans (text)
extern const std::size_t fira_regular_size;
extern const unsigned char fira_medium[];
extern const std::size_t fira_medium_size;

}  // namespace lapifors::launcher::fonts
