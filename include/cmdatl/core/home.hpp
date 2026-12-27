#pragma once

// Where cmdatl's folders are when no `XDG` variable is set, by system.

namespace cmdatl {

#if defined(_WIN32)
/** @brief The variable that names the user's folder where no `XDG` one is set. */
inline constexpr const char* HOME_VARIABLE = "LOCALAPPDATA";
/** @brief The state's folder in the user's. */
inline constexpr const char* STATE_BELOW_HOME = "";
/** @brief cmdatl's folder in the state's. */
inline constexpr const char* STATE_FOLDER = "cmdatl/state";
/** @brief cmdatl's cache in the user's folder, as the help shows it. */
inline constexpr const char* CACHE_SHOWN = "%LOCALAPPDATA%/cmdatl";
#else
/** @brief The variable that names the user's folder where no `XDG` one is set. */
inline constexpr const char* HOME_VARIABLE = "HOME";
/** @brief The state's folder in the user's. */
inline constexpr const char* STATE_BELOW_HOME = ".local/state";
/** @brief cmdatl's folder in the state's. */
inline constexpr const char* STATE_FOLDER = "cmdatl";
/** @brief cmdatl's cache in the user's folder, as the help shows it. */
inline constexpr const char* CACHE_SHOWN = "~/.cache/cmdatl";
#endif

} // namespace cmdatl
