// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>

#include "NLUniverse.h"
#include "NLException.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLDesignModeling.h"
#include "SNLLibertyConstructor.h"
#include "SNLVRLConstructor.h"
#include "SNLSVConstructor.h"
#include "VHDLConstructor.h"

using namespace naja::NL;

namespace {

const std::filesystem::path data(NETLIST_ONLY_DATA);

size_t countLeaves(const SNLDesign* design) {
  size_t count = 0;
  for (auto* instance: design->getInstances()) {
    auto* model = instance->getModel();
    count += model->isLeaf() ? 1 : countLeaves(model);
  }
  return count;
}

}

class NetlistOnlyTest: public ::testing::Test {
  protected:
    void SetUp() override {
      db_ = NLDB::create(NLUniverse::create());
    }
    void TearDown() override {
      NLUniverse::get()->destroy();
    }
    NLDB* db_ {nullptr};
};

TEST_F(NetlistOnlyTest, LibertyAndGateLevelVerilog) {
  auto primitives = NLLibrary::create(db_, NLLibrary::Type::Primitives, NLName("cells"));
  SNLLibertyConstructor liberty(primitives);
  liberty.construct(data / "cells.lib");

  auto aoi = primitives->getSNLDesign(NLName("AOI6"));
  ASSERT_NE(nullptr, aoi);
  auto table = SNLDesignModeling::getTruthTable(aoi);
  ASSERT_EQ(6, table.size());
  // Y = !((A&B) | (C&D) | (E&F)), A the most significant row bit.
  for (uint64_t row = 0; row < 64; ++row) {
    bool a = row & 32, b = row & 16, c = row & 8, d = row & 4, e = row & 2, f = row & 1;
    EXPECT_EQ(!((a && b) || (c && d) || (e && f)), table.bits().bit(row)) << "row " << row;
  }
  EXPECT_TRUE(SNLDesignModeling::isSequential(primitives->getSNLDesign(NLName("DFF"))));

  auto work = NLLibrary::create(db_, NLName("work"));
  SNLVRLConstructor verilog(work);
  verilog.construct(data / "gates.v");
  auto top = work->getSNLDesign(NLName("gates"));
  ASSERT_NE(nullptr, top);
  EXPECT_EQ(3, countLeaves(top));
}

TEST_F(NetlistOnlyTest, SystemVerilog) {
  auto work = NLLibrary::create(db_, NLName("work"));
  SNLSVConstructor sv(work);
  SNLSVConstructor::ConstructOptions options;
  options.diagnosticsReportPath.reset();
  sv.construct(data / "counter.sv", options);
  auto top = work->getSNLDesign(NLName("counter"));
  ASSERT_NE(nullptr, top);
  EXPECT_NE(nullptr, top->getInstance(NLName("u_stage")));
  EXPECT_GT(countLeaves(top), 0);
}

TEST_F(NetlistOnlyTest, VHDL) {
  auto work = NLLibrary::create(db_, NLName("work"));
  VHDLConstructor::ConstructOptions options;
  options.diagnosticsReportPath.reset();
  VHDLConstructor vhdl(work, options);
  auto top = vhdl.constructFiles({data / "top.vhd", data / "leaf.vhd"});
  ASSERT_NE(nullptr, top);
  EXPECT_EQ("top", top->getName().getString());
  EXPECT_NE(nullptr, top->getInstance(NLName("u_leaf")));
}

// A load error reaches the caller as an exception, also under WebAssembly.
TEST_F(NetlistOnlyTest, MissingFileThrows) {
  auto work = NLLibrary::create(db_, NLName("work"));
  SNLVRLConstructor verilog(work);
  EXPECT_ANY_THROW(verilog.construct(data / "missing.v"));
}
