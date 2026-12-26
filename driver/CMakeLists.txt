# The run driver of one program shape, built by `cmdatl run` in its cache from the sources cmdatl carries and the
# program's `atlc build` output; never built from a checkout.
cmake_minimum_required(VERSION 3.20)
project(cmdatl_driver LANGUAGES CXX)

# Only the algotradelib package cmdatl itself was built against, never another one CMake could find: the run's journal
# and recovery must be the library cmdatl reads.
# When that package is gone, as with a downloaded cmdatl, cmdatl names its version instead, and CMake finds it.
if(NOT CMDATL_ALGOTRADELIB_DIR)
  find_package(algotradelib ${CMDATL_ALGOTRADELIB_VERSION} EXACT CONFIG REQUIRED)
  set(CMDATL_ALGOTRADELIB_DIR "${algotradelib_DIR}")
endif()
set(algotradelib_DIR "${CMDATL_ALGOTRADELIB_DIR}" CACHE PATH "The algotradelib package cmdatl was built against" FORCE)
# Boost, which the package finds, and Eigen, which the driver finds itself, are found first in the package's own prefix
# (<prefix>/lib/cmake/algotradelib), where an installed prefix may hold them, unless Boost_ROOT, BOOST_ROOT or
# Eigen3_ROOT names another, which CMake searches before it.
# Only an installed layout, <prefix>/lib*/cmake/algotradelib: a build tree's directory has no prefix above it to search.
# Read without trailing slashes, which would hide the layout; the package path itself is used as given.
string(REGEX REPLACE "/+$" "" cmdatl_package_dir "${CMDATL_ALGOTRADELIB_DIR}")
get_filename_component(cmdatl_package_name "${cmdatl_package_dir}" NAME)
get_filename_component(cmdatl_package_cmake "${cmdatl_package_dir}/.." ABSOLUTE)
get_filename_component(cmdatl_package_cmake_name "${cmdatl_package_cmake}" NAME)
get_filename_component(cmdatl_package_lib "${cmdatl_package_cmake}/.." ABSOLUTE)
get_filename_component(cmdatl_package_lib_name "${cmdatl_package_lib}" NAME)
if(cmdatl_package_name STREQUAL "algotradelib" AND cmdatl_package_cmake_name STREQUAL "cmake" AND cmdatl_package_lib_name MATCHES "^lib")
  get_filename_component(cmdatl_package_prefix "${cmdatl_package_lib}/.." ABSOLUTE)
  list(PREPEND CMAKE_PREFIX_PATH "${cmdatl_package_prefix}")
endif()
find_package(algotradelib CONFIG REQUIRED NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
get_filename_component(cmdatl_found_package "${algotradelib_DIR}" REALPATH)
get_filename_component(cmdatl_expected_package "${CMDATL_ALGOTRADELIB_DIR}" REALPATH)
if(NOT cmdatl_found_package STREQUAL cmdatl_expected_package)
  message(FATAL_ERROR "algotradelib was found in ${algotradelib_DIR}, not in ${CMDATL_ALGOTRADELIB_DIR}")
endif()
# Eigen, for atlc's naive roll_ols and a spec's header that includes it; optional, as a program may need neither.
# A forwarded CMAKE_TOOLCHAIN_FILE may define the target already, and a config lookup would then fail under
# CMAKE_FIND_REQUIRED.
if(NOT TARGET Eigen3::Eigen)
  find_package(Eigen3 CONFIG QUIET)
endif()

add_executable(driver main.cpp)
target_compile_features(driver PRIVATE cxx_std_17)
set_target_properties(driver PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(driver SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
# toml++ is used header-only, as cmdatl itself uses it.
target_compile_definitions(driver PRIVATE TOML_HEADER_ONLY=1)
target_link_libraries(driver PRIVATE algotradelib::algotradelib)
if(CMDATL_EIGEN_DIR AND NOT TARGET Eigen3::Eigen)
  target_include_directories(driver SYSTEM PRIVATE "${CMDATL_EIGEN_DIR}")
elseif(TARGET Eigen3::Eigen)
  target_link_libraries(driver PRIVATE Eigen3::Eigen)
endif()
if(WIN32)
  # Arguments and paths in UTF-8, and one place for the driver whatever the generator.
  target_sources(driver PRIVATE utf-8.manifest)
  set_target_properties(driver PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}>")
  target_compile_options(driver PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
endif()
# A run on a built-in broker's account: the driver compiles the one client cmdatl wrote into broker.hpp, named by
# CMDATL_DRIVER_BROKER (the library's name for it), which the driver asserts at compile time; never named by a run's
# arguments.
# A broker folder's account: its adapter is copied into this source directory as adapter/, and named by
# CMDATL_DRIVER_ADAPTER (a folder's name, [a-z][a-z0-9-]*, checked by cmdatl).
if(CMDATL_DRIVER_BROKER)
  if(NOT CMDATL_DRIVER_BROKER MATCHES "^[a-z][a-z0-9-]*$")
    message(FATAL_ERROR "CMDATL_DRIVER_BROKER must be a built-in broker's name, not ${CMDATL_DRIVER_BROKER}")
  endif()
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/broker.hpp")
    message(FATAL_ERROR "CMDATL_DRIVER_BROKER needs broker.hpp beside main.cpp, written by cmdatl")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_DRIVER_BUILTIN=1 CMDATL_DRIVER_BROKER="${CMDATL_DRIVER_BROKER}")
elseif(CMDATL_DRIVER_ADAPTER)
  if(NOT CMDATL_DRIVER_ADAPTER MATCHES "^[a-z][a-z0-9-]*$")
    message(FATAL_ERROR "CMDATL_DRIVER_ADAPTER must be a broker folder's name, not ${CMDATL_DRIVER_ADAPTER}")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_DRIVER_USER=1 CMDATL_ADAPTER_NAME="${CMDATL_DRIVER_ADAPTER}")
endif()
# A run spec's build.order_stream, on a broker's account: a built-in's driver compiles the library's order stream; a
# broker folder's driver only says it has none.
if(CMDATL_ORDER_STREAM AND (CMDATL_DRIVER_BROKER OR CMDATL_DRIVER_ADAPTER))
  target_compile_definitions(driver PRIVATE CMDATL_ORDER_STREAM=1)
endif()
# A run spec's build.trade_stream (which implies the order stream), on a built-in broker's account: the driver picks the
# broker's stream that carries trades (trade_stream_t).
if(CMDATL_TRADE_STREAM)
  if(NOT CMDATL_ORDER_STREAM OR NOT CMDATL_DRIVER_BROKER)
    message(FATAL_ERROR "CMDATL_TRADE_STREAM needs CMDATL_ORDER_STREAM and a built-in broker's CMDATL_DRIVER_BROKER")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_TRADE_STREAM=1)
endif()
# A run spec's build.depth_stream, on a built-in broker's account: the driver picks the broker's stream that carries
# books (depth_stream_t) and reads the book fields.
if(CMDATL_DEPTH_STREAM)
  if(NOT CMDATL_DRIVER_BROKER)
    message(FATAL_ERROR "CMDATL_DEPTH_STREAM needs a built-in broker's CMDATL_DRIVER_BROKER")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_DEPTH_STREAM=1)
endif()
# As atlc compiles its exported strategies: no floating-point contraction on GCC.
target_compile_options(driver PRIVATE $<$<CXX_COMPILER_ID:GNU>:-ffp-contract=off>)
target_link_options(driver PRIVATE
  $<$<PLATFORM_ID:Darwin>:LINKER:-dead_strip_dylibs>
  $<$<PLATFORM_ID:Linux>:LINKER:--as-needed>
)
