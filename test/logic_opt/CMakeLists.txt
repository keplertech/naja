# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

INCLUDE(GoogleTest)

SET(sources
  LoadlessLogicRemoverTests.cpp
)

ADD_EXECUTABLE(loadlessLogicRemoverTests ${sources})

if(ENABLE_TEST_DOT)
  target_compile_definitions(loadlessLogicRemoverTests PRIVATE
    NAJA_ENABLE_TEST_DOT)
endif()

TARGET_LINK_LIBRARIES(loadlessLogicRemoverTests naja_dnl naja_opt gmock gtest_main naja_snl_visual)

GTEST_DISCOVER_TESTS(loadlessLogicRemoverTests)

SET(constantPropagationSources
  ConstantPropagationTestMain.cpp
  ConstantPropagationTests.cpp
  ConstantPropagationLibertyTests.cpp
  ConstantPropagationMultiOutputTests.cpp
)

ADD_EXECUTABLE(constantPropagationTests ${constantPropagationSources})

if(ENABLE_TEST_DOT)
  target_compile_definitions(constantPropagationTests PRIVATE
    NAJA_ENABLE_TEST_DOT)
endif()

TARGET_LINK_LIBRARIES(constantPropagationTests naja_snl_hdl naja_snl_systemverilog naja_snl_vhdl naja_opt naja_snl_visual naja_snl_liberty TBB::tbb gmock gtest)

GTEST_DISCOVER_TESTS(constantPropagationTests)

SET(reductionOptSources
  ReductionOptTests.cpp
)

ADD_EXECUTABLE(reductionOptTests ${reductionOptSources})

target_compile_definitions(reductionOptTests PRIVATE
  SNL_PRIMITIVES_TEST_PATH="${CMAKE_CURRENT_SOURCE_DIR}")

if(ENABLE_TEST_DOT)
  target_compile_definitions(reductionOptTests PRIVATE
    NAJA_ENABLE_TEST_DOT)
endif()

TARGET_LINK_LIBRARIES(reductionOptTests naja_opt naja_snl_pyloader gmock gtest_main)

gtest_discover_tests(
  reductionOptTests
  PROPERTIES ENVIRONMENT
  PYTHONPATH=${PROJECT_BINARY_DIR}/src/nl/python/naja_wrapping
)
