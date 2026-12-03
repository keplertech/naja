# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

# What a netlist-only build (BUILD_NAJA_NETLIST_ONLY) holds: every format
# reader loading a design. Under Emscripten, ctest runs it with node.
add_executable(netlistOnlyTests NetlistOnlyTest.cpp)
target_link_libraries(netlistOnlyTests
  naja_snl_liberty naja_snl_verilog naja_snl_systemverilog naja_snl_vhdl
  gtest_main)
target_compile_definitions(netlistOnlyTests PRIVATE
  NETLIST_ONLY_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
if(EMSCRIPTEN)
  # NODERAWFS: node reads the fixtures from the host file system.
  target_link_options(netlistOnlyTests PRIVATE
    -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=8MB)
endif()
add_test(NAME netlistOnlyTests COMMAND netlistOnlyTests)
