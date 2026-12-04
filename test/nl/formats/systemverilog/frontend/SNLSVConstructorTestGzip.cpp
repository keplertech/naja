// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>
#include <fstream>
#include <string>

#include <zlib.h>

#include "NLUniverse.h"
#include "NLDB0.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstParameter.h"
#include "SNLScalarTerm.h"

#include "SNLSVConstructor.h"
#include "SNLSVConstructorException.h"

using namespace naja::NL;

namespace {

// A fresh directory for one test's files.
std::filesystem::path scratchDir(const std::string& name) {
  auto dir = std::filesystem::temp_directory_path() / ("naja_sv_gzip_" + name);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

void writeGzip(const std::filesystem::path& path, const std::string& text) {
  gzFile file = gzopen(path.string().c_str(), "wb");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<int>(text.size()),
            gzwrite(file, text.data(), static_cast<unsigned>(text.size())));
  ASSERT_EQ(Z_OK, gzclose(file));
}

const char* kLeaf =
  "module leaf(input logic a, input logic b, output logic y);\n"
  "  assign y = a & b;\n"
  "endmodule\n";

const char* kTop =
  "module top(input logic a, input logic b, output logic y);\n"
  "  leaf u(.a(a), .b(b), .y(y));\n"
  "endmodule\n";

} // namespace

class SNLSVConstructorTestGzip: public ::testing::Test {
  protected:
    void SetUp() override {
      NLUniverse* universe = NLUniverse::create();
      auto db = NLDB::create(universe);
      library_ = NLLibrary::create(db, NLName("SVLIB"));
    }
    void TearDown() override {
      NLUniverse::get()->destroy();
      library_ = nullptr;
    }
    SNLSVConstructor::ConstructOptions options() const {
      SNLSVConstructor::ConstructOptions options;
      options.diagnosticsReportPath.reset();
      return options;
    }
  protected:
    NLLibrary* library_ {nullptr};
};

TEST_F(SNLSVConstructorTestGzip, gzipSources) {
  auto dir = scratchDir("sources");
  writeGzip(dir / "leaf.sv.gz", kLeaf);
  // Gzip is recognized by content: an .sv name does not hide it.
  writeGzip(dir / "top.sv", kTop);
  SNLSVConstructor constructor(library_);
  constructor.construct(
    SNLSVConstructor::Paths{dir / "leaf.sv.gz", dir / "top.sv"}, options());
  auto top = library_->getSNLDesign(NLName("top"));
  ASSERT_NE(nullptr, top);
  EXPECT_NE(nullptr, top->getScalarTerm(NLName("y")));
  EXPECT_NE(nullptr, library_->getSNLDesign(NLName("leaf")));
}

TEST_F(SNLSVConstructorTestGzip, gzipSourcesInCommandFile) {
  auto dir = scratchDir("flist");
  writeGzip(dir / "leaf.sv.gz", kLeaf);
  {
    std::ofstream top(dir / "top.sv");
    top << kTop;
  }
  {
    std::ofstream flist(dir / "sources.f");
    flist << "\"" << (dir / "leaf.sv.gz").string() << "\"\n";
    flist << "\"" << (dir / "top.sv").string() << "\"\n";
  }
  SNLSVConstructor constructor(library_);
  constructor.construct(SNLSVConstructor::Paths{"-f", dir / "sources.f"}, options());
  EXPECT_NE(nullptr, library_->getSNLDesign(NLName("top")));
  EXPECT_NE(nullptr, library_->getSNLDesign(NLName("leaf")));
}

TEST_F(SNLSVConstructorTestGzip, gzipSourceWithGuardedReadMemoryInitialization) {
  auto dir = scratchDir("readmem");
  writeGzip(dir / "top.sv.gz", R"(
module top(input clk, we, input [1:0] address, input [4:0] data, output [4:0] q);
  reg [4:0] storage [0:3];
  localparam string IMAGE="image.mem";
  initial if (IMAGE != "") $readmemh(IMAGE, storage);
  always @(posedge clk) if (we) storage[address] <= data;
  assign q=storage[address];
endmodule
)");
  std::ofstream(dir / "image.mem") << "01 07 0a 1c\n";
  SNLSVConstructor constructor(library_);
  constructor.construct(dir / "top.sv.gz", options());
  auto* top = library_->getSNLDesign(NLName("top"));
  ASSERT_NE(nullptr, top);
  SNLInstance* memory = nullptr;
  for (auto* instance : top->getInstances()) {
    if (NLDB0::isMemory(instance->getModel())) {
      EXPECT_EQ(nullptr, memory);
      memory = instance;
    }
  }
  ASSERT_NE(nullptr, memory);
  ASSERT_NE(nullptr, memory->getInstParameter(NLName("INIT")));
  EXPECT_EQ("20'b11100010100011100001", memory->getInstParameter(NLName("INIT"))->getValue());
}

TEST_F(SNLSVConstructorTestGzip, truncatedGzipSourceIsAnError) {
  auto dir = scratchDir("truncated");
  std::string text;
  for (int i = 0; i < 200; ++i) {
    text += "module m" + std::to_string(i) + "(input logic a, output logic y);\n"
            "  assign y = ~a;\nendmodule\n";
  }
  auto path = dir / "many.sv.gz";
  writeGzip(path, text);
  std::filesystem::resize_file(path, std::filesystem::file_size(path) / 2);
  SNLSVConstructor constructor(library_);
  try {
    constructor.construct(path, options());
    FAIL() << "a truncated gzip source must not load";
  } catch (const SNLSVSyntaxError& e) {
    EXPECT_NE(std::string::npos,
              std::string(e.what()).find("failed to decompress gzip input"))
      << e.what();
  }
}
