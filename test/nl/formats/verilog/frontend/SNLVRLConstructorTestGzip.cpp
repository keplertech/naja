// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <zlib.h>

#include "NLUniverse.h"
#include "SNLDesign.h"

#include "SNLVRLConstructor.h"
#include "SNLVRLConstructorException.h"

using namespace naja::NL;

#ifndef SNL_VRL_BENCHMARKS_PATH
#define SNL_VRL_BENCHMARKS_PATH "Undefined"
#endif

namespace {

// A fresh directory for one test's files.
std::filesystem::path scratchDir(const std::string& name) {
  auto dir = std::filesystem::temp_directory_path() / ("naja_vrl_gzip_" + name);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

std::string readFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void writeGzip(const std::filesystem::path& path, const std::string& text) {
  gzFile file = gzopen(path.string().c_str(), "wb");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<int>(text.size()),
            gzwrite(file, text.data(), static_cast<unsigned>(text.size())));
  ASSERT_EQ(Z_OK, gzclose(file));
}

} // namespace

class SNLVRLConstructorTestGzip: public ::testing::Test {
  protected:
    void SetUp() override {
      NLUniverse* universe = NLUniverse::create();
      auto db = NLDB::create(universe);
      library_ = NLLibrary::create(db, NLName("MYLIB"));
    }
    void TearDown() override {
      if (NLUniverse::get()) {
        NLUniverse::get()->destroy();
      }
      library_ = nullptr;
    }
  protected:
    NLLibrary* library_ {nullptr};
};

TEST_F(SNLVRLConstructorTestGzip, gzipNetlist) {
  std::filesystem::path benchmarksPath(SNL_VRL_BENCHMARKS_PATH);
  auto text = readFile(benchmarksPath/"implicit_nets.v");
  ASSERT_FALSE(text.empty());
  auto dir = scratchDir("netlist");
  writeGzip(dir/"implicit_nets.v.gz", text);

  SNLVRLConstructor constructor(library_);
  constructor.construct(dir/"implicit_nets.v.gz");
  auto design = library_->getSNLDesign(NLName("implicit_net0"));
  ASSERT_NE(nullptr, design);
  EXPECT_EQ(6, design->getNets().size());
}

TEST_F(SNLVRLConstructorTestGzip, truncatedGzipNetlistIsAnError) {
  std::string text;
  for (int i = 0; i < 500; ++i) {
    text += "module m" + std::to_string(1000 + i) + "(input a, output y);\n"
            "  assign y = a;\nendmodule\n";
  }
  auto dir = scratchDir("truncated");
  auto path = dir/"many.v.gz";
  writeGzip(path, text);
  std::filesystem::resize_file(path, std::filesystem::file_size(path) / 2);

  SNLVRLConstructor constructor(library_);
  try {
    constructor.construct(path);
    FAIL() << "a truncated gzip netlist must not load";
  } catch (const SNLVRLConstructorException& e) {
    EXPECT_NE(std::string::npos,
              std::string(e.what()).find("failed to decompress gzip input"))
      << e.what();
  }
}
