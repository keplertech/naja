# SPDX-FileCopyrightText: 2024 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

if(BUILD_NAJA_PYTHON)
  # Ship the headers matching this wheel's libraries so native consumers can
  # link the installed runtime instead of building a second copy of Naja.
  install(DIRECTORY ${PROJECT_SOURCE_DIR}/src/
    DESTINATION najaeda/sdk/include/naja
    FILES_MATCHING PATTERN "*.h")
  install(FILES ${PROJECT_BINARY_DIR}/src/core/NajaVersion.h
    DESTINATION najaeda/sdk/include/naja/core)
  install(FILES
    ${PROJECT_SOURCE_DIR}/thirdparty/naja-verilog/src/VerilogConstructor.h
    ${PROJECT_SOURCE_DIR}/thirdparty/naja-verilog/src/VerilogTypes.h
    DESTINATION najaeda/sdk/include/naja/verilog)
  install(DIRECTORY ${SPDLOG_DIR}/spdlog ${ARGPARSE_DIR}/argparse
    DESTINATION najaeda/sdk/include
    PATTERN "bundled" EXCLUDE
    PATTERN "tweakme.h" EXCLUDE)
  install(DIRECTORY "$<TARGET_PROPERTY:fmt::fmt,INTERFACE_INCLUDE_DIRECTORIES>/fmt"
    DESTINATION najaeda/sdk/include)
  # Native consumers use the wheel's fmt headers with spdlog, without having
  # to link a separate fmt library.
  file(READ "${SPDLOG_DIR}/spdlog/tweakme.h" spdlog_tweakme)
  string(REPLACE "// #define SPDLOG_FMT_EXTERNAL"
    "#ifndef SPDLOG_FMT_EXTERNAL\n#define SPDLOG_FMT_EXTERNAL\n#endif\n#ifndef FMT_HEADER_ONLY\n#define FMT_HEADER_ONLY\n#endif"
    spdlog_tweakme "${spdlog_tweakme}")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/spdlog-tweakme.h" "${spdlog_tweakme}")
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/spdlog-tweakme.h"
    DESTINATION najaeda/sdk/include/spdlog RENAME tweakme.h)
  if(NOT WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    # slang's headers and the definitions it was built with, for a consumer of
    # the elaborated design the SystemVerilog frontend keeps (keepASTLink).
    # They stay apart from the Naja headers: only such a consumer needs them.
    get_target_property(slang_source_dir slang_slang SOURCE_DIR)
    get_target_property(slang_binary_dir slang_slang BINARY_DIR)
    install(DIRECTORY ${slang_source_dir}/../include/slang ${slang_binary_dir}/slang
      DESTINATION najaeda/sdk/slang/include
      FILES_MATCHING PATTERN "*.h")
    install(FILES
      ${slang_source_dir}/../external/boost_unordered.hpp
      ${slang_source_dir}/../external/boost_concurrent.hpp
      ${slang_source_dir}/../external/expected.hpp
      ${slang_source_dir}/../external/BS_thread_pool.hpp
      DESTINATION najaeda/sdk/slang/include)
    # One file per configuration: the definitions differ between them.
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/slang_definitions_$<CONFIG>.txt
      CONTENT "$<JOIN:$<TARGET_PROPERTY:slang_slang,INTERFACE_COMPILE_DEFINITIONS>,\n>\n")
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/slang_definitions_$<CONFIG>.txt
      DESTINATION najaeda/sdk/slang RENAME slang_definitions.txt)
  endif()
  if(WIN32)
    foreach(runtime IN ITEMS naja_nl naja_dnl naja_bne naja_opt naja_metrics naja_python)
      install(FILES "$<TARGET_LINKER_FILE:${runtime}>" DESTINATION najaeda/sdk/lib)
    endforeach()
  endif()
  install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/najaeda
    DESTINATION .
    PATTERN "*~" EXCLUDE
    PATTERN "__pycache__" EXCLUDE 
  )
else(BUILD_NAJA_PYTHON)
  install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/najaeda
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/python
    PATTERN "*~" EXCLUDE
    PATTERN "__pycache__" EXCLUDE 
  )
endif(BUILD_NAJA_PYTHON)
