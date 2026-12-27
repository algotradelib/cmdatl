#pragma once

// The system's own credential store: the keychain on macOS, none elsewhere in this version.

#if defined(__APPLE__)
#include "./system_store_macos.hpp"
#else
#include "./system_store_none.hpp"
#endif
