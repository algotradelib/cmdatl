# The run driver of one program shape, built by `cmdatl run` in its cache from the sources cmdatl carries and the
# program's `atlc build` output; never built from a checkout.
cmake_minimum_required(VERSION 3.20)
project(cmdatl_driver LANGUAGES CXX)

# Only the algotradelib package cmdatl itself was built against, never another one CMake could find: the run's journal
# and recovery must be the library cmdatl reads.
if(NOT CMDATL_ALGOTRADELIB_DIR)
  message(FATAL_ERROR "CMDATL_ALGOTRADELIB_DIR must name the algotradelib package cmdatl was built against")
endif()
set(algotradelib_DIR "${CMDATL_ALGOTRADELIB_DIR}" CACHE PATH "The algotradelib package cmdatl was built against" FORCE)
# Boost, which the package finds, and Eigen, which the driver finds itself, are found first in the package's own prefix
# (<prefix>/lib/cmake/algotradelib), where an installed prefix may hold them, unless Boost_ROOT, BOOST_ROOT or
# Eigen3_ROOT names another, which CMake searches before it; cmdatl's build strips CMAKE_PREFIX_PATH from this build's
# environment, so without this a prefix holding them all would not be searched at all.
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
# The package reports one version before and after the runner learned to drop a decision at a phase change and to name
# the session a pass was decided in, which every run's driver calls: an older package is named here, before anything
# is compiled, rather than by a compiler error.
get_target_property(cmdatl_package_includes algotradelib::algotradelib INTERFACE_INCLUDE_DIRECTORIES)
set(cmdatl_runner_feature "")
foreach(cmdatl_include IN LISTS cmdatl_package_includes)
  if(EXISTS "${cmdatl_include}/algotradelib/src/runner/runner.hpp")
    file(STRINGS "${cmdatl_include}/algotradelib/src/runner/runner.hpp" cmdatl_runner_feature
      REGEX "batch_session\\(\\) const")
  endif()
endforeach()
if(NOT cmdatl_runner_feature)
  message(FATAL_ERROR "the algotradelib package in ${CMDATL_ALGOTRADELIB_DIR} is older than this cmdatl: it has no "
    "Runner::batch_session; upgrade algotradelib (brew upgrade algotradelib) and run again")
endif()

add_executable(driver main.cpp)
target_compile_features(driver PRIVATE cxx_std_17)
set_target_properties(driver PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(driver SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
# toml++ is used header-only, as cmdatl itself uses it.
target_compile_definitions(driver PRIVATE TOML_HEADER_ONLY=1)
target_link_libraries(driver PRIVATE algotradelib::algotradelib)
if(TARGET Eigen3::Eigen)
  target_link_libraries(driver PRIVATE Eigen3::Eigen)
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
# A run spec's build.order_stream, on a broker's account: a built-in's driver compiles the library's order stream,
# which an algotradelib from before it lacks (named here, before anything is compiled); a broker folder's driver only
# says it has none. Without it no driver names a stream, and every package that built it before still does.
if(CMDATL_ORDER_STREAM AND (CMDATL_DRIVER_BROKER OR CMDATL_DRIVER_ADAPTER))
  if(CMDATL_DRIVER_BROKER)
    set(cmdatl_stream_found FALSE)
    foreach(cmdatl_include IN LISTS cmdatl_package_includes)
      if(EXISTS "${cmdatl_include}/algotradelib/src/core/order_stream.hpp")
        set(cmdatl_stream_found TRUE)
      endif()
    endforeach()
    if(NOT cmdatl_stream_found)
      message(FATAL_ERROR "the order stream needs a newer algotradelib than the one in ${CMDATL_ALGOTRADELIB_DIR}: "
        "brew upgrade algotradelib, or remove build.order_stream from the run spec")
    endif()
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_ORDER_STREAM=1)
endif()
# A run spec's build.trade_stream (which implies the order stream), on a built-in broker's account: the driver picks the
# broker's stream that carries trades (trade_stream_t), which an algotradelib from before it lacks.
if(CMDATL_TRADE_STREAM)
  if(NOT CMDATL_ORDER_STREAM OR NOT CMDATL_DRIVER_BROKER)
    message(FATAL_ERROR "CMDATL_TRADE_STREAM needs CMDATL_ORDER_STREAM and a built-in broker's CMDATL_DRIVER_BROKER")
  endif()
  set(cmdatl_trades_feature "")
  foreach(cmdatl_include IN LISTS cmdatl_package_includes)
    if(EXISTS "${cmdatl_include}/algotradelib/src/core/order_stream.hpp")
      file(STRINGS "${cmdatl_include}/algotradelib/src/core/order_stream.hpp" cmdatl_trades_feature
        REGEX "using trade_stream_t")
    endif()
  endforeach()
  if(NOT cmdatl_trades_feature)
    message(FATAL_ERROR "the trade stream needs a newer algotradelib than the one in ${CMDATL_ALGOTRADELIB_DIR}: "
      "brew upgrade algotradelib, or remove build.trade_stream from the run spec")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_TRADE_STREAM=1)
endif()
# A run spec's build.depth_stream, on a built-in broker's account: the driver picks the broker's stream that carries
# books (depth_stream_t) and reads the book fields, which an algotradelib from before them lacks.
if(CMDATL_DEPTH_STREAM)
  if(NOT CMDATL_DRIVER_BROKER)
    message(FATAL_ERROR "CMDATL_DEPTH_STREAM needs a built-in broker's CMDATL_DRIVER_BROKER")
  endif()
  set(cmdatl_books_feature "")
  foreach(cmdatl_include IN LISTS cmdatl_package_includes)
    if(EXISTS "${cmdatl_include}/algotradelib/src/strategy/event.hpp")
      file(STRINGS "${cmdatl_include}/algotradelib/src/strategy/event.hpp" cmdatl_books_feature REGEX "top_of_book_")
    endif()
  endforeach()
  if(NOT cmdatl_books_feature)
    message(FATAL_ERROR "the depth stream needs a newer algotradelib than the one in ${CMDATL_ALGOTRADELIB_DIR}: "
      "brew upgrade algotradelib, or remove build.depth_stream from the run spec")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_DEPTH_STREAM=1)
endif()
# As atlc compiles its exported strategies: no floating-point contraction on GCC.
target_compile_options(driver PRIVATE $<$<CXX_COMPILER_ID:GNU>:-ffp-contract=off>)
target_link_options(driver PRIVATE
  $<$<PLATFORM_ID:Darwin>:LINKER:-dead_strip_dylibs>
  $<$<PLATFORM_ID:Linux>:LINKER:--as-needed>
)
