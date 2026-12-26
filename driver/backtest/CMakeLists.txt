# The backtest driver of one program shape, built by `cmdatl strategy backtest` in its cache from the program's
# `atlc build` output, the main and the replay module cmdatl carries; never built from a checkout.
cmake_minimum_required(VERSION 3.20)
project(cmdatl_backtest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Only the algotradelib package cmdatl itself was built against, never another one CMake could find.
# When that package is gone, as with a downloaded cmdatl, cmdatl names its version instead, and CMake finds it.
if(NOT CMDATL_ALGOTRADELIB_DIR)
  find_package(algotradelib ${CMDATL_ALGOTRADELIB_VERSION} EXACT CONFIG REQUIRED)
  set(CMDATL_ALGOTRADELIB_DIR "${algotradelib_DIR}")
endif()
set(algotradelib_DIR "${CMDATL_ALGOTRADELIB_DIR}" CACHE PATH "The algotradelib package cmdatl was built against" FORCE)
# The package's dependencies and Eigen are found first in the package's own prefix (<prefix>/lib*/cmake/algotradelib),
# unless a <Package>_ROOT such as Eigen3_ROOT names another, as the run driver finds them.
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

# Threads for an evaluation's `evaluate.jobs`: some toolchains need a flag, others none.
find_package(Threads REQUIRED)

add_executable(driver main.cpp)
target_include_directories(driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(driver PRIVATE algotradelib::algotradelib Threads::Threads)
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
# Floating-point contraction off: Clang by the runtime's pragmas, GCC by a flag, as atlc compiles its strategies.
target_compile_options(driver PRIVATE $<$<CXX_COMPILER_ID:GNU>:-ffp-contract=off>)

# A store backtest: DuckDB's prebuilt C library, from CMDATL_DUCKDB_DIR alone when cmdatl names it (`build.duckdb`), else
# DUCKDB_ROOT, then the system's paths; the executable finds the library by an rpath to its directory.
# A broker folder's history: its adapter is copied into this source directory as adapter/, and named by
# CMDATL_DRIVER_ADAPTER (a folder's name, checked by cmdatl); the fetch writes the store, so DuckDB is linked too.
# A built-in broker's history: the client cmdatl wrote into broker.hpp, named by CMDATL_DRIVER_BROKER, which the driver
# asserts at compile time.
if(CMDATL_DRIVER_BROKER)
  if(NOT CMDATL_DRIVER_BROKER MATCHES "^[a-z][a-z0-9-]*$")
    message(FATAL_ERROR "CMDATL_DRIVER_BROKER must be a built-in broker's name, not ${CMDATL_DRIVER_BROKER}")
  endif()
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/broker.hpp")
    message(FATAL_ERROR "CMDATL_DRIVER_BROKER needs broker.hpp beside main.cpp, written by cmdatl")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_FETCH_BUILTIN=1 CMDATL_DRIVER_BROKER="${CMDATL_DRIVER_BROKER}")
elseif(CMDATL_DRIVER_ADAPTER)
  if(NOT CMDATL_DRIVER_ADAPTER MATCHES "^[a-z][a-z0-9-]*$")
    message(FATAL_ERROR "CMDATL_DRIVER_ADAPTER must be a broker folder's name, not ${CMDATL_DRIVER_ADAPTER}")
  endif()
  target_compile_definitions(driver PRIVATE CMDATL_FETCH_ADAPTER=1)
endif()

if(CMDATL_STORE)
  if(CMDATL_DUCKDB_DIR)
    set(cmdatl_duckdb_hints PATHS "${CMDATL_DUCKDB_DIR}" PATH_SUFFIXES include lib bin NO_DEFAULT_PATH)
    set(cmdatl_duckdb_where "in ${CMDATL_DUCKDB_DIR}, the settings' build.duckdb")
  else()
    set(cmdatl_duckdb_hints HINTS ENV DUCKDB_ROOT PATH_SUFFIXES include lib bin)
    set(cmdatl_duckdb_where "in DUCKDB_ROOT or the system's paths: set build.duckdb, or DUCKDB_ROOT, to the directory of DuckDB's C library")
  endif()
  find_path(CMDATL_DUCKDB_INCLUDE duckdb.h ${cmdatl_duckdb_hints})
  find_library(CMDATL_DUCKDB_LIBRARY duckdb ${cmdatl_duckdb_hints})
  if(NOT CMDATL_DUCKDB_INCLUDE OR NOT CMDATL_DUCKDB_LIBRARY)
    message(FATAL_ERROR "no DuckDB (duckdb.h and its library) ${cmdatl_duckdb_where}")
  endif()
  add_library(cmdatl_duckdb SHARED IMPORTED)
  set_target_properties(cmdatl_duckdb PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${CMDATL_DUCKDB_INCLUDE}"
    IMPORTED_LOCATION "${CMDATL_DUCKDB_LIBRARY}"
  )
  if(WIN32)
    # cmdatl reads the DLL's folder from the cache, for the driver.
    find_file(CMDATL_DUCKDB_DLL duckdb.dll ${cmdatl_duckdb_hints})
    if(NOT CMDATL_DUCKDB_DLL)
      message(FATAL_ERROR "no duckdb.dll ${cmdatl_duckdb_where}")
    endif()
    set_target_properties(cmdatl_duckdb PROPERTIES
      IMPORTED_IMPLIB "${CMDATL_DUCKDB_LIBRARY}"
      IMPORTED_LOCATION "${CMDATL_DUCKDB_DLL}"
    )
  endif()
  get_filename_component(cmdatl_duckdb_dir "${CMDATL_DUCKDB_LIBRARY}" DIRECTORY)
  set_target_properties(driver PROPERTIES BUILD_RPATH "${cmdatl_duckdb_dir}")
  target_link_libraries(driver PRIVATE cmdatl_duckdb)
  target_compile_definitions(driver PRIVATE CMDATL_DUCKDB=1)
endif()
