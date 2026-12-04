// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <zlib.h>

#include "NajaException.h"
#include "NajaTextFile.h"

using namespace naja;

namespace {

// A fresh directory for one test's files.
std::filesystem::path scratchDir(const std::string& name) {
  auto dir = std::filesystem::temp_directory_path() / ("naja_text_file_" + name);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

void writeText(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary);
  file << text;
}

void writeGzip(const std::filesystem::path& path, const std::string& text) {
  gzFile file = gzopen(path.string().c_str(), "wb");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<int>(text.size()),
            gzwrite(file, text.data(), static_cast<unsigned>(text.size())));
  ASSERT_EQ(Z_OK, gzclose(file));
}

std::string readAll(std::istream& stream) {
  std::ostringstream text;
  text << stream.rdbuf();
  return text.str();
}

std::string manyLines(int count) {
  std::string text;
  for (int i = 0; i < count; ++i) {
    text += "line " + std::to_string(i) + " of a text file\n";
  }
  return text;
}

} // namespace

TEST(NajaTextFileTest, plainFile) {
  auto dir = scratchDir("plain");
  writeText(dir / "a.txt", "hello\nworld\n");
  EXPECT_FALSE(isGzipFile(dir / "a.txt"));
  auto stream = openTextFile(dir / "a.txt");
  ASSERT_NE(nullptr, stream);
  EXPECT_EQ("hello\nworld\n", readAll(*stream));
  EXPECT_NO_THROW(checkTextFile(*stream, dir / "a.txt"));
  EXPECT_EQ("hello\nworld\n", readTextFile(dir / "a.txt"));
}

TEST(NajaTextFileTest, plainFileKeepsItsBytes) {
  auto dir = scratchDir("bytes");
  writeText(dir / "crlf.txt", "a\r\nb\r\n");
  EXPECT_EQ("a\r\nb\r\n", readTextFile(dir / "crlf.txt"));
}

TEST(NajaTextFileTest, gzipFileDetectedByContent) {
  auto dir = scratchDir("gzip");
  auto text = manyLines(10);
  // No .gz extension: the content says it's gzip.
  writeGzip(dir / "a.txt", text);
  EXPECT_TRUE(isGzipFile(dir / "a.txt"));
  auto stream = openTextFile(dir / "a.txt");
  ASSERT_NE(nullptr, stream);
  EXPECT_EQ(text, readAll(*stream));
  EXPECT_NO_THROW(checkTextFile(*stream, dir / "a.txt"));
  EXPECT_EQ(text, readTextFile(dir / "a.txt"));
}

TEST(NajaTextFileTest, gzipLargerThanOneBuffer) {
  auto dir = scratchDir("large");
  auto text = manyLines(20000);
  ASSERT_GT(text.size(), 4u << 16);
  writeGzip(dir / "large.txt.gz", text);
  EXPECT_EQ(text, readTextFile(dir / "large.txt.gz"));
}

TEST(NajaTextFileTest, concatenatedGzipMembers) {
  // `cat a.gz b.gz > ab.gz` is one valid gzip file of both texts.
  auto dir = scratchDir("members");
  writeGzip(dir / "a.gz", "first\n");
  writeGzip(dir / "b.gz", "second\n");
  {
    std::ofstream both(dir / "ab.gz", std::ios::binary);
    for (const char* name: {"a.gz", "b.gz"}) {
      std::ifstream part(dir / name, std::ios::binary);
      both << part.rdbuf();
    }
  }
  EXPECT_EQ("first\nsecond\n", readTextFile(dir / "ab.gz"));
}

TEST(NajaTextFileTest, truncatedGzipIsAnError) {
  auto dir = scratchDir("truncated");
  auto path = dir / "cut.txt.gz";
  writeGzip(path, manyLines(500));
  std::filesystem::resize_file(path, std::filesystem::file_size(path) / 2);

  auto stream = openTextFile(path);
  ASSERT_NE(nullptr, stream);
  auto text = readAll(*stream);
  EXPECT_FALSE(text.empty());  // the part before the cut is read...
  try {
    checkTextFile(*stream, path);  // ...and the cut reported
    FAIL() << "a truncated gzip file must be reported";
  } catch (const NajaException& e) {
    EXPECT_NE(std::string::npos,
              std::string(e.what()).find("failed to decompress gzip input"))
      << e.what();
  }
  EXPECT_THROW(readTextFile(path), NajaException);
}

TEST(NajaTextFileTest, corruptGzipIsAnError) {
  auto dir = scratchDir("corrupt");
  auto path = dir / "bad.txt.gz";
  writeGzip(path, manyLines(50));
  {
    // Damage the deflate data after the 10-byte header.
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(12);
    const char junk[8] = {'\xff', '\xff', '\xff', '\xff', '\xff', '\xff', '\xff', '\xff'};
    file.write(junk, sizeof(junk));
  }
  EXPECT_THROW(readTextFile(path), NajaException);
}

TEST(NajaTextFileTest, missingFile) {
  auto dir = scratchDir("missing");
  EXPECT_EQ(nullptr, openTextFile(dir / "nothing.txt"));
  EXPECT_FALSE(isGzipFile(dir / "nothing.txt"));
  EXPECT_THROW(readTextFile(dir / "nothing.txt"), NajaException);
}
