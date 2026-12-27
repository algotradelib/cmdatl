#pragma once

// The system's own credential store: the keychain on macOS, Credential Manager on Windows, the Secret Service on Linux.

#if defined(__APPLE__)
#include "./system_store_macos.hpp"
#elif defined(_WIN32)
#include "./system_store_windows.hpp"
#else
#include "./system_store_linux.hpp"
#endif
