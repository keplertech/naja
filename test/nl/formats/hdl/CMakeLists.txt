# SPDX-License-Identifier: Apache-2.0

add_executable(snlRTLPrimitivesTests SNLRTLPrimitivesTest.cpp)
target_link_libraries(snlRTLPrimitivesTests naja_snl_hdl naja_snl_systemverilog naja_snl_verilog gtest_main)
gtest_discover_tests(snlRTLPrimitivesTests)

target_compile_definitions(snlRTLPrimitivesTests PRIVATE BITWISE_TEST_PATH="${CMAKE_CURRENT_BINARY_DIR}")
