# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

INCLUDE(GoogleTest)

SET(core_tests
    NajaPrivatePropertyTest.cpp
    NajaSharedPropertyTest.cpp
    NajaRelationPropertyTest.cpp
    NajaPerfTests.cpp
    NajaLogTests.cpp
    NajaTextFileTest.cpp
)

ADD_EXECUTABLE(najaCoreTests ${core_tests})

target_compile_definitions(najaCoreTests PRIVATE
    NAJA_CORE_TESTS_PATH="${CMAKE_CURRENT_BINARY_DIR}"
)

TARGET_LINK_LIBRARIES(najaCoreTests PRIVATE naja_core ZLIB::ZLIB gmock gtest_main)

GTEST_DISCOVER_TESTS(najaCoreTests)
