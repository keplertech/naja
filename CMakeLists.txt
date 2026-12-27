# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.21)

message(STATUS "CMake version: ${CMAKE_VERSION}")

project(naja
  VERSION 1.0.0
  HOMEPAGE_URL https://github.com/keplertech/naja
)

cmake_policy(SET CMP0048 NEW)
if(${CMAKE_VERSION} VERSION_GREATER_EQUAL "3.30")
  cmake_policy(SET CMP0167 OLD)
  cmake_policy(SET CMP0144 NEW)
endif()

include(GNUInstallDirs)

option(BUILD_NAJA_PYTHON "Build Naja Python package" OFF)
# The netlist core and its format readers only (Verilog, Liberty,
# SystemVerilog, VHDL), with neither TBB, Cap'n Proto nor Python: no DNL,
# optimizations, NajaIF serialization, Python bindings, tools or test suites.
# What a WebAssembly build can hold, hence on by default under Emscripten.
set(naja_netlist_only_default OFF)
if(EMSCRIPTEN)
  set(naja_netlist_only_default ON)
endif()
option(BUILD_NAJA_NETLIST_ONLY
  "Build only the netlist core and its format readers"
  ${naja_netlist_only_default})
option(BUILD_NAJA_SERIALIZATION_TESTS
  "Build native serialization tests alongside the Python package" OFF)
set(NAJA_EMBEDDED_LIBRARY_TYPE STATIC)
if(BUILD_NAJA_PYTHON AND WIN32)
  # Put these objects in their owning DLL's input list so CMake's automatic
  # export generation includes SDK entry points from the embedded components.
  set(NAJA_EMBEDDED_LIBRARY_TYPE OBJECT)
endif()
if(BUILD_NAJA_PYTHON AND WIN32)
  # Make imported targets from find_package() globally visible so parent
  # directories can consume fmt exported by thirdparty/slang.
  set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL TRUE)
endif()

#RPATH settings
if(BUILD_NAJA_PYTHON)
  set(CMAKE_BUILD_RPATH_USE_ORIGIN TRUE)
  set(CMAKE_SKIP_BUILD_RPATH FALSE)
  set(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)
  if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path")
  else()
    set(CMAKE_INSTALL_RPATH "$ORIGIN")
  endif()
  #set(CMAKE_INSTALL_RPATH "$ORIGIN/lib:$ORIGIN")
  set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
else()
  set(CMAKE_MACOSX_RPATH TRUE)
  # use, i.e. don't skip the full RPATH for the build tree
  set(CMAKE_SKIP_BUILD_RPATH FALSE)
  # when building, don't use the install RPATH already
  # (but later on when installing)
  set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
  if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path;@loader_path/../lib;@loader_path/../..")
  else()
    set(CMAKE_INSTALL_RPATH "$ORIGIN;$ORIGIN/../lib;$ORIGIN/../..")
  endif()
  set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
  ######
endif()

######

set(CMAKE_CXX_STANDARD 20)

option(BUILD_ONLY_DOC "Only configure to build Doxygen documentation" OFF)
option(BUILD_BENCHMARKS "Build performance benchmarks" OFF)
option(ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  "Enable internal SystemVerilog constructor performance reporting instrumentation" OFF)

set(ARGPARSE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/argparse-3.1/include)
set(SPDLOG_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/spdlog-1.17.0/include)
set(LEFDEF_DIR ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/lefdef)

add_library(coverage_config INTERFACE)
option(CODE_COVERAGE "Enable coverage reporting" OFF)
if(CODE_COVERAGE)
  # Add required flags (GCC & LLVM/Clang)
  target_compile_options(coverage_config INTERFACE
    -O0        # no optimization
    -g         # generate debug info
    --coverage # sets all required flags
  )
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Avoid corrupt profile counters when coverage data is updated from parallel code paths.
    target_compile_options(coverage_config INTERFACE -fprofile-update=atomic)
  endif()
  target_link_options(coverage_config INTERFACE --coverage)
  target_compile_definitions(coverage_config INTERFACE SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_INFO)
endif(CODE_COVERAGE)

add_library(sanitizers_config INTERFACE)
option(ENABLE_SANITIZERS "Enable sanitizers in compilation" OFF)
option(ENABLE_THREAD_SANITIZER "Enable ThreadSanitizer in compilation" OFF)
if(ENABLE_SANITIZERS AND ENABLE_THREAD_SANITIZER)
  message(FATAL_ERROR "ENABLE_SANITIZERS and ENABLE_THREAD_SANITIZER cannot both be enabled")
endif()
if(ENABLE_SANITIZERS)
  target_compile_options(sanitizers_config INTERFACE
    -fsanitize=address
    -fno-omit-frame-pointer
  )
  target_link_options(sanitizers_config INTERFACE
    -fsanitize=address
  )
endif(ENABLE_SANITIZERS)
if(ENABLE_THREAD_SANITIZER)
  target_compile_options(sanitizers_config INTERFACE
    -fsanitize=thread
    -fno-omit-frame-pointer
  )
  target_link_options(sanitizers_config INTERFACE
    -fsanitize=thread
  )
endif(ENABLE_THREAD_SANITIZER)

if(NOT BUILD_ONLY_DOC)
  # Do not call find_package(Boost) here because thirdparty/slang can
  # intentionally provide its own Boost::headers target fallback when Boost
  # >= 1.87 is unavailable. Creating Boost::headers in the top-level project
  # causes a target-name collision in that fallback path.
  find_path(Boost_INCLUDE_DIR
    NAMES boost/version.hpp
    REQUIRED)
  set(Boost_INCLUDE_DIRS "${Boost_INCLUDE_DIR}")
  if(EMSCRIPTEN)
    # Emscripten's own zlib port, which find_package(ZLIB) does not see.
    add_library(ZLIB::ZLIB INTERFACE IMPORTED)
    target_compile_options(ZLIB::ZLIB INTERFACE -sUSE_ZLIB=1)
    target_link_options(ZLIB::ZLIB INTERFACE -sUSE_ZLIB=1)
  else()
    find_package(ZLIB REQUIRED)
  endif()
  if(NOT BUILD_NAJA_NETLIST_ONLY)
    find_package(TBB REQUIRED)
    find_package(CapnProto REQUIRED)
    if (NOT ${BUILD_NAJA_PYTHON})
      find_package(Python3 3.9...<3.99 COMPONENTS Interpreter Development.Embed Development.Module REQUIRED)
    else()
      find_package(Python3 3.9...<3.99 COMPONENTS Interpreter Development.Module REQUIRED)
    endif()
    # Keep the exact interpreter used during configure and reuse it in test commands.
    set(NAJA_PYTHON_EXECUTABLE "${Python3_EXECUTABLE}" CACHE INTERNAL "Python interpreter for Naja tests")
    message(STATUS "Naja test Python interpreter: ${NAJA_PYTHON_EXECUTABLE}")
  endif()
endif(NOT BUILD_ONLY_DOC)

if(PROJECT_IS_TOP_LEVEL AND BUILD_NAJA_NETLIST_ONLY AND NOT BUILD_ONLY_DOC)
  include(CTest)
  enable_testing()
  add_subdirectory(test/netlist_only)
elseif(PROJECT_IS_TOP_LEVEL AND NOT BUILD_NAJA_PYTHON)
  option(LONG_TESTS "Enable long tests" OFF)
  include(CTest)
  enable_testing()
  add_subdirectory(test)
endif()

if(WIN32)
  set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()
  
if(BUILD_ONLY_DOC)
  option(BUILD_SPHINX_DOCUMENTATION "Build Sphinx documentation" OFF)
  
  set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
  # Doxygen
  # look for Doxygen package
  find_package(Doxygen)
  if(DOXYGEN_FOUND)
    add_subdirectory(docs)
  endif(DOXYGEN_FOUND)
  
  if(BUILD_SPHINX_DOCUMENTATION)
    #Sphinx
    #look for Sphinx package
    find_package(Sphinx)
    if (NOT (DOXYGEN_FOUND AND SPHINX_FOUND))
      message(SEND_ERROR "Doxygen and Sphinx must be available to build Sphinx documentation")
    endif(NOT (DOXYGEN_FOUND AND SPHINX_FOUND))
  endif(BUILD_SPHINX_DOCUMENTATION)
endif()

if(NOT BUILD_ONLY_DOC)
  if(SLANG_USE_SYSTEM_FMT)
    find_package(fmt 12 REQUIRED)
  endif()
  add_subdirectory(thirdparty)
  add_library(naja_fmt INTERFACE)
  # spdlog's bundled fmt and slang's fmt share a symbol namespace even when
  # their versions differ. Use slang's fmt for logging on every platform.
  if(TARGET fmt AND NOT TARGET fmt::fmt)
    add_library(fmt::fmt ALIAS fmt)
  endif()
  target_link_libraries(naja_fmt INTERFACE fmt::fmt)
  target_compile_definitions(naja_fmt INTERFACE SPDLOG_FMT_EXTERNAL)
  # Other dependencies can add an include directory containing a different fmt.
  include_directories(BEFORE SYSTEM "$<TARGET_PROPERTY:fmt::fmt,INTERFACE_INCLUDE_DIRECTORIES>")
  add_subdirectory(src)
  if(PROJECT_IS_TOP_LEVEL AND BUILD_NAJA_PYTHON AND BUILD_NAJA_SERIALIZATION_TESTS)
    enable_testing()
    add_subdirectory(test/nl/snl/serialization/capnp)
    # This executable runs from the retained build tree, outside the wheel.
    set_target_properties(snlCapnPTests PROPERTIES BUILD_WITH_INSTALL_RPATH FALSE)
    if(WIN32)
      set_target_properties(snlCapnPTests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:naja_nl>")
    endif()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/db0_audit_binary_$<CONFIG>.txt"
      CONTENT "$<TARGET_FILE:snlCapnPTests>\n")
  endif()
  if(PROJECT_IS_TOP_LEVEL AND BUILD_BENCHMARKS)
    add_subdirectory(bench)
  endif()
  if(NOT BUILD_NAJA_PYTHON AND NOT BUILD_NAJA_NETLIST_ONLY)
    add_subdirectory(cmake)
    add_subdirectory(primitives)
  endif()
endif(NOT BUILD_ONLY_DOC)
