# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

add_subdirectory(netlist)
add_subdirectory(formats)
if(BUILD_NAJA_NETLIST_ONLY)
  return()
endif()
add_subdirectory(python)
if(NOT BUILD_NAJA_PYTHON)
  add_subdirectory(snippets)
endif(NOT BUILD_NAJA_PYTHON)
