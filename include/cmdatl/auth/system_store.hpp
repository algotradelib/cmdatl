#pragma once

#if defined(__APPLE__)
#include "./system_store_macos.hpp"
#elif defined(_WIN32)
#include "./system_store_windows.hpp"
#else
#include "./system_store_linux.hpp"
#endif
