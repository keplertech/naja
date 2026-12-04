// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <istream>
#include <memory>
#include <string>

namespace naja {

// Text input files (Liberty, SystemVerilog, VHDL), plain or gzip-compressed:
// a gzip file is recognized by its content (gzip's magic bytes), never by
// its extension, and read as the text it holds. A truncated or corrupt gzip
// file is an error with every zlib version, never read as if it ended early.

// True if the file starts with gzip's magic bytes.
bool isGzipFile(const std::filesystem::path& path);

// Opens a text file for reading: a plain file in text mode, a gzip file
// inflated a chunk at a time (never held whole in memory). Returns nullptr
// if the file can't be opened. A gzip read error ends the stream as if at its end: call
// checkTextFile() once it's read.
std::unique_ptr<std::istream> openTextFile(const std::filesystem::path& path);

// Throws a NajaException if reading a stream openTextFile() returned
// failed (a truncated or corrupt gzip file). Call it once the stream is
// read, and before reporting an error found in what was read: the read
// error explains it.
void checkTextFile(const std::istream& stream, const std::filesystem::path& path);

// The whole text of a file, plain (its bytes, line endings included) or
// gzip. Throws a NajaException if it can't be opened or read.
std::string readTextFile(const std::filesystem::path& path);

} // namespace naja
