# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

add_subdirectory(yosys-liberty)
# Wheels built from sdists use bundled parser sources. Git checkouts generate them.
set(naja_pregenerated_parser_default ON)
foreach(parser_file VerilogParser.cpp VerilogParser.hpp VerilogScanner.cpp FlexLexer.h)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/naja-verilog/src/generated/${parser_file}")
    set(naja_pregenerated_parser_default OFF)
  endif()
endforeach()
option(PREGENERATED_PARSER_SOURCES
  "Use bundled Verilog Flex/Bison output instead of regenerating it"
  ${naja_pregenerated_parser_default})
if(EMSCRIPTEN AND NOT PREGENERATED_PARSER_SOURCES AND NOT DEFINED CACHE{FLEX_INCLUDE_DIR})
  # The generated scanner includes flex's FlexLexer.h, a host header that
  # Emscripten's toolchain, searching only its sysroot, does not find. Copy
  # it into the build tree: adding its host directory (/usr/include on
  # Linux) to the include path would put the host's libc headers before
  # Emscripten's.
  find_file(NAJA_HOST_FLEXLEXER FlexLexer.h
    PATHS /opt/homebrew/opt/flex/include /usr/local/opt/flex/include
          /usr/local/include /usr/include
    NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
  file(COPY ${NAJA_HOST_FLEXLEXER} DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/flex_include)
  set(FLEX_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/flex_include CACHE PATH
    "Directory holding FlexLexer.h")
endif()
add_subdirectory(naja-verilog)
# libnaja_python is dlopened by Python, so embedded static libraries must use
# position-independent code. On musl (Alpine), slang+mimalloc can also trigger
# "initial-exec TLS resolves to dynamic definition" relocation errors.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(SLANG_USE_MIMALLOC OFF CACHE BOOL "Disable mimalloc in embedded slang" FORCE)
if(EMSCRIPTEN)
  # A WebAssembly build has no threads unless built for them: slang then
  # parses on the calling thread. A cache default, so -D can still set it.
  set(SLANG_USE_THREADS OFF CACHE BOOL "Enable use of threads")
endif()
add_subdirectory(slang)
if(BUILD_NAJA_PYTHON AND NOT WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
  # A native consumer of the wheel reads the elaborated design that the
  # SystemVerilog frontend keeps on request (keepASTLink), through slang's own
  # API. libnaja_python holds the only copy of slang, so it exports that API.
  # Keeping the whole library needs LINK_LIBRARY_OVERRIDE (CMake 3.24).
  set_target_properties(slang_slang PROPERTIES
    CXX_VISIBILITY_PRESET default
    VISIBILITY_INLINES_HIDDEN NO)
endif()
if(TARGET boost_unordered)
  # Slang's Boost fallback combines a vendored boost_unordered.hpp with a
  # standalone Boost.Regex checkout. If an older system Boost is also present,
  # Boost.Regex can otherwise include system Boost.Exception and collide with
  # the Boost.Exception copy embedded in boost_unordered.hpp.
  target_compile_definitions(boost_unordered INTERFACE BOOST_REGEX_STANDALONE)
  # Slang's FlatMap/ConcurrentMap headers use __has_include to decide whether
  # to include boost/unordered headers. Old system Boost installs can satisfy
  # that check but still miss APIs used by current slang, so make those include
  # paths resolve to slang's vendored Boost.Unordered snapshot in fallback mode.
  target_include_directories(
    boost_unordered BEFORE
    INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/slang-boost-shims/include>")
endif()
add_subdirectory(googletest EXCLUDE_FROM_ALL)
if (NOT BUILD_EMSCRIPTEN AND NOT BUILD_NAJA_PYTHON AND NOT BUILD_NAJA_NETLIST_ONLY)
  add_subdirectory(lefdef EXCLUDE_FROM_ALL)
endif()
#set(CPPTRACE_GET_SYMBOLS_WITH_LIBDWARF OFF CACHE BOOL "" FORCE)
#add_subdirectory(cpptrace EXCLUDE_FROM_ALL)
