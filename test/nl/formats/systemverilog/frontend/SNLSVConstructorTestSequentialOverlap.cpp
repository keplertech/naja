// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "NLDB0.h"
#include "NLDB.h"
#include "NLUniverse.h"
#include "NLLibrary.h"
#include "SNLBitNet.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLNet.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"

#include "SNLSVConstructor.h"

using namespace naja::NL;

#ifndef SNL_SV_DUMPER_TEST_PATH
#define SNL_SV_DUMPER_TEST_PATH "Undefined"
#endif

namespace {

std::filesystem::path createTestDirectory(const char* name) {
  std::filesystem::path outPath(SNL_SV_DUMPER_TEST_PATH);
  outPath = outPath / name;
  if (std::filesystem::exists(outPath)) {
    std::filesystem::remove_all(outPath);
  }
  std::filesystem::create_directory(outPath);
  return outPath;
}

SNLNet* getSingleDFFInputDriving(SNLBitNet* drivenNet) {
  if (!drivenNet) {
    ADD_FAILURE() << "Missing driven net";
    return nullptr;
  }

  std::vector<SNLInstance*> dffDrivers;
  for (auto* instTerm : drivenNet->getInstTerms()) {
    if (!instTerm || instTerm->getBitTerm() != NLDB0::getDFFOutput()) {
      continue;
    }
    auto* instance = instTerm->getInstance();
    if (instance && instance->getModel() == NLDB0::getDFF()) {
      dffDrivers.push_back(instance);
    }
  }

  EXPECT_EQ(1u, dffDrivers.size()) << drivenNet->getString();
  if (dffDrivers.size() != 1) {
    return nullptr;
  }

  auto* inputTerm = dffDrivers.front()->getInstTerm(NLDB0::getDFFData());
  if (!inputTerm) {
    ADD_FAILURE() << "DFF driver has no data term";
    return nullptr;
  }
  return inputTerm->getNet();
}

SNLNet* resolveSingleAssignInput(SNLNet* net) {
  auto* bitNet = dynamic_cast<SNLBitNet*>(net);
  if (!bitNet) {
    return net;
  }

  std::vector<SNLInstance*> assignDrivers;
  for (auto* instTerm : bitNet->getInstTerms()) {
    if (!instTerm || instTerm->getBitTerm() != NLDB0::getAssignOutput()) {
      continue;
    }
    auto* instance = instTerm->getInstance();
    if (instance && NLDB0::isAssign(instance->getModel())) {
      assignDrivers.push_back(instance);
    }
  }

  if (assignDrivers.size() != 1) {
    return net;
  }
  auto* inputTerm = assignDrivers.front()->getInstTerm(NLDB0::getAssignInput());
  return inputTerm ? inputTerm->getNet() : net;
}

SNLNet* getSingleDFFRNInputDriving(SNLBitNet* drivenNet) {
  if (!drivenNet) {
    ADD_FAILURE() << "Missing driven net";
    return nullptr;
  }

  std::vector<SNLNet*> dffrnDriverInputs;
  for (auto* instTerm : drivenNet->getInstTerms()) {
    if (!instTerm || instTerm->getDirection() != SNLTerm::Direction::Output) {
      continue;
    }
    auto* instance = instTerm->getInstance();
    if (!instance || !NLDB0::isDFFRN(instance->getModel())) {
      continue;
    }

    SNLBitTerm* dataTerm = nullptr;
    if (instTerm->getBitTerm() == NLDB0::getDFFRNOutput()) {
      dataTerm = NLDB0::getDFFRNData();
    } else if (auto* qBusBit =
                 dynamic_cast<SNLBusTermBit*>(instTerm->getBitTerm())) {
      auto* qBus = qBusBit->getBus();
      if (qBus && qBus->getName() == NLName("Q")) {
        if (auto* dBus = instance->getModel()->getBusTerm(NLName("D"))) {
          dataTerm = dBus->getBit(qBusBit->getBit());
        }
      }
    }

    if (!dataTerm) {
      ADD_FAILURE() << "DFFRN driver has no matching data term";
      return nullptr;
    }
    auto* inputTerm = instance->getInstTerm(dataTerm);
    if (!inputTerm) {
      ADD_FAILURE() << "DFFRN driver has no data inst term";
      return nullptr;
    }
    dffrnDriverInputs.push_back(resolveSingleAssignInput(inputTerm->getNet()));
  }

  EXPECT_EQ(1u, dffrnDriverInputs.size()) << drivenNet->getString();
  if (dffrnDriverInputs.size() != 1) {
    return nullptr;
  }
  return dffrnDriverInputs.front();
}

// Value of a net for given values of the module inputs and register outputs,
// through the assigns, muxes, gates and equality tests that drive it.
bool evaluateNet(
  SNLBitNet* net,
  const std::unordered_map<SNLBitNet*, bool>& leaves,
  unsigned depth = 0) {
  if (!net || depth > 100) {
    ADD_FAILURE() << "Missing net or cyclic logic";
    return false;
  }
  if (auto leaf = leaves.find(net); leaf != leaves.end()) {
    return leaf->second;
  }
  if (net->isConstant0() || net->isConstant1()) {
    return net->isConstant1();
  }
  SNLInstTerm* driver = nullptr;
  for (auto* term : net->getInstTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Output) {
      driver = term;
    }
  }
  if (!driver) {
    ADD_FAILURE() << "Undriven net: " << net->getString();
    return false;
  }
  auto* instance = driver->getInstance();
  auto* model = instance->getModel();
  const auto read = [&](SNLBitTerm* term) {
    return evaluateNet(instance->getInstTerm(term)->getNet(), leaves, depth + 1);
  };
  if (NLDB0::isAssign(model)) {
    return read(NLDB0::getAssignInput());
  }
  if (NLDB0::isMux2(model)) {
    auto* term = read(NLDB0::getMux2Select(model))
      ? NLDB0::getMux2InputB(model) : NLDB0::getMux2InputA(model);
    return read(term->getBit(driver->getBitTerm()->getBit()));
  }
  if (NLDB0::isWordBitwiseGate(model)) {
    const auto name = NLDB0::getWordBitwiseGateType(model).getString();
    const auto bit = driver->getBitTerm()->getBit();
    bool result = name == "and" || name == "nand";
    for (size_t operand = 0;
         operand < NLDB0::getWordBitwiseGateSignature(model).nbOperands; ++operand) {
      const bool value =
        read(NLDB0::getWordBitwiseGateOperand(model, operand)->getBit(bit));
      if (name == "and" || name == "nand") result &= value;
      else if (name == "or" || name == "nor") result |= value;
      else if (name == "xor" || name == "xnor") result ^= value;
      else result = value;
    }
    return name == "nand" || name == "nor" || name == "xnor" || name == "not"
      ? !result : result;
  }
  if (NLDB0::isEquality(model)) {
    bool equal = true;
    for (size_t bit = 0; bit < NLDB0::getCompareWidth(model); ++bit) {
      equal &= read(NLDB0::getCompareInputA(model)->getBit(bit)) ==
        read(NLDB0::getCompareInputB(model)->getBit(bit));
    }
    return equal;
  }
  ADD_FAILURE() << "Unexpected primitive: " << model->getName().getString();
  return false;
}

// Checks the next value of scalar registers of `top` for every value of the
// scalar nets named in `leaves` (module inputs and register outputs). The
// argument given to an expected function holds the leaf values, the first
// leaf in its lowest bit.
void expectNextValues(
  SNLDesign* top,
  const std::vector<std::string>& leaves,
  const std::vector<std::pair<std::string, std::function<bool(unsigned)>>>& expected) {
  ASSERT_NE(nullptr, top);
  std::vector<SNLBitNet*> leafNets;
  for (const auto& name : leaves) {
    leafNets.push_back(top->getScalarNet(NLName(name)));
    ASSERT_NE(nullptr, leafNets.back()) << name;
  }
  for (const auto& [name, next] : expected) {
    auto* data = dynamic_cast<SNLBitNet*>(
      getSingleDFFInputDriving(top->getScalarNet(NLName(name))));
    ASSERT_NE(nullptr, data) << name;
    for (unsigned values = 0; values < (1u << leaves.size()); ++values) {
      std::unordered_map<SNLBitNet*, bool> leafValues;
      for (size_t leaf = 0; leaf < leafNets.size(); ++leaf) {
        leafValues[leafNets[leaf]] = (values >> leaf) & 1u;
      }
      EXPECT_EQ(next(values), evaluateNet(data, leafValues))
        << name << " for leaf values " << values;
    }
  }
}

} // namespace

class SNLSVConstructorTestSequentialOverlap: public ::testing::Test {
  protected:
    void SetUp() override {
      NLUniverse* universe = NLUniverse::create();
      auto* db = NLDB::create(universe);
      library_ = NLLibrary::create(db, NLName("SVLIB"));
    }

    void TearDown() override {
      NLUniverse::get()->destroy();
      library_ = nullptr;
    }

    NLLibrary* library_ {nullptr};
};

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialWholeVectorThenConstantBitOverride) {
  SNLSVConstructor constructor(library_);
  auto outPath = createTestDirectory(
    "sequential_whole_vector_then_constant_bit_override");

  const auto svPath =
    outPath / "sequential_whole_vector_then_constant_bit_override.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile
    << R"(module sequential_whole_vector_then_constant_bit_override(
  input  logic       clk_i,
  input  logic [3:0] a,
  output logic [3:0] y
);
  always_ff @(posedge clk_i) begin
    y <= a;
    y[1] <= 1'b1;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);

  auto* top = library_->getSNLDesign(
    NLName("sequential_whole_vector_then_constant_bit_override"));
  ASSERT_NE(top, nullptr);
  auto* a = top->getBusNet(NLName("a"));
  auto* y = top->getBusNet(NLName("y"));
  ASSERT_NE(a, nullptr);
  ASSERT_NE(y, nullptr);

  EXPECT_EQ(a->getBit(0), getSingleDFFInputDriving(y->getBit(0)));
  EXPECT_EQ(a->getBit(2), getSingleDFFInputDriving(y->getBit(2)));
  EXPECT_EQ(a->getBit(3), getSingleDFFInputDriving(y->getBit(3)));

  auto* y1Driver = getSingleDFFInputDriving(y->getBit(1));
  ASSERT_NE(y1Driver, nullptr);
  EXPECT_NE(a->getBit(1), y1Driver);
  EXPECT_TRUE(y1Driver->isAssign1());
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialOverlappingConstantRangesLastWriteWins) {
  SNLSVConstructor constructor(library_);
  auto outPath = createTestDirectory(
    "sequential_overlapping_constant_ranges_last_write_wins");

  const auto svPath =
    outPath / "sequential_overlapping_constant_ranges_last_write_wins.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile
    << R"(module sequential_overlapping_constant_ranges_last_write_wins(
  input  logic       clk_i,
  input  logic [2:0] a,
  input  logic [2:0] b,
  output logic [3:0] y
);
  always_ff @(posedge clk_i) begin
    y[3:1] <= a;
    y[2:0] <= b;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);

  auto* top = library_->getSNLDesign(
    NLName("sequential_overlapping_constant_ranges_last_write_wins"));
  ASSERT_NE(top, nullptr);
  auto* a = top->getBusNet(NLName("a"));
  auto* b = top->getBusNet(NLName("b"));
  auto* y = top->getBusNet(NLName("y"));
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  ASSERT_NE(y, nullptr);

  EXPECT_EQ(b->getBit(0), getSingleDFFInputDriving(y->getBit(0)));
  EXPECT_EQ(b->getBit(1), getSingleDFFInputDriving(y->getBit(1)));
  EXPECT_EQ(b->getBit(2), getSingleDFFInputDriving(y->getBit(2)));
  EXPECT_EQ(a->getBit(2), getSingleDFFInputDriving(y->getBit(3)));
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialResetOverlappingConstantRangesLastWriteWins) {
  SNLSVConstructor constructor(library_);
  auto outPath = createTestDirectory(
    "sequential_reset_overlapping_constant_ranges_last_write_wins");

  const auto svPath =
    outPath / "sequential_reset_overlapping_constant_ranges_last_write_wins.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile
    << R"(module sequential_reset_overlapping_constant_ranges_last_write_wins(
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic [2:0] a,
  input  logic [2:0] b,
  output logic [3:0] y
);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (~rst_ni) begin
      y[3:1] <= '0;
      y[2:0] <= '0;
    end else begin
      y[3:1] <= a;
      y[2:0] <= b;
    end
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);

  auto* top = library_->getSNLDesign(
    NLName("sequential_reset_overlapping_constant_ranges_last_write_wins"));
  ASSERT_NE(top, nullptr);
  auto* a = top->getBusNet(NLName("a"));
  auto* b = top->getBusNet(NLName("b"));
  auto* y = top->getBusNet(NLName("y"));
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  ASSERT_NE(y, nullptr);

  EXPECT_EQ(b->getBit(0), getSingleDFFRNInputDriving(y->getBit(0)));
  EXPECT_EQ(b->getBit(1), getSingleDFFRNInputDriving(y->getBit(1)));
  EXPECT_EQ(b->getBit(2), getSingleDFFRNInputDriving(y->getBit(2)));
  EXPECT_EQ(a->getBit(2), getSingleDFFRNInputDriving(y->getBit(3)));
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialBlockingWriteInOneBranchKeepsStoredValue) {
  // A blocking write under one branch only: a later read by another variable
  // sees the written value on that branch and the stored value on the other.
  SNLSVConstructor constructor(library_);
  const auto svPath =
    createTestDirectory("sequential_blocking_one_branch_keeps_stored") / "top.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile << R"(module top (
  input  logic clk, sel, d,
  output logic a, b, c, e, f, g
);
  always_ff @(posedge clk) begin
    if (sel) a = d;
    b = a;
    if (sel) begin end else c = d;
    e = c;
    case (sel)
      1'b1: f = d;
    endcase
    g = f;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);
  const auto sel = [](unsigned v) { return (v & 1u) != 0; };
  const auto d = [](unsigned v) { return (v & 2u) != 0; };
  const auto a = [](unsigned v) { return (v & 4u) != 0; };
  const auto c = [](unsigned v) { return (v & 8u) != 0; };
  const auto f = [](unsigned v) { return (v & 16u) != 0; };
  expectNextValues(
    library_->getSNLDesign(NLName("top")), {"sel", "d", "a", "c", "f"},
    {{"a", [&](unsigned v) { return sel(v) ? d(v) : a(v); }},
     {"b", [&](unsigned v) { return sel(v) ? d(v) : a(v); }},
     {"c", [&](unsigned v) { return sel(v) ? c(v) : d(v); }},
     {"e", [&](unsigned v) { return sel(v) ? c(v) : d(v); }},
     {"f", [&](unsigned v) { return sel(v) ? d(v) : f(v); }},
     {"g", [&](unsigned v) { return sel(v) ? d(v) : f(v); }}});
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialBlockingReadOfOwnEarlierWrite) {
  // A variable read after its own blocking write of the same activation,
  // with no other variable reading it: on the right side and in a condition.
  SNLSVConstructor constructor(library_);
  const auto svPath =
    createTestDirectory("sequential_blocking_own_earlier_write") / "top.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile << R"(module top (
  input  logic clk, sel, d,
  output logic a, b
);
  always_ff @(posedge clk) begin
    if (sel) a = d;
    a = ~a;
  end
  always_ff @(posedge clk) begin
    if (sel) b = d;
    if (b) b = 1'b0;
    else b = 1'b1;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);
  const auto sel = [](unsigned v) { return (v & 1u) != 0; };
  const auto d = [](unsigned v) { return (v & 2u) != 0; };
  const auto a = [](unsigned v) { return (v & 4u) != 0; };
  const auto b = [](unsigned v) { return (v & 8u) != 0; };
  expectNextValues(
    library_->getSNLDesign(NLName("top")), {"sel", "d", "a", "b"},
    {{"a", [&](unsigned v) { return !(sel(v) ? d(v) : a(v)); }},
     {"b", [&](unsigned v) { return !(sel(v) ? d(v) : b(v)); }}});
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialBlockingReadOfOwnEarlierWriteInCaseLoopAndCompound) {
  // The read of the earlier write sits in a case selector, in a loop body
  // and in a compound assignment.
  SNLSVConstructor constructor(library_);
  const auto svPath =
    createTestDirectory("sequential_blocking_own_earlier_write_forms") / "top.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile << R"(module top (
  input  logic clk, sel, d,
  output logic a, b, c
);
  always_ff @(posedge clk) begin
    case (sel)
      1'b1: a = d;
      default: ;
    endcase
    case (a)
      1'b1: a = 1'b0;
      default: a = 1'b1;
    endcase
  end
  always_ff @(posedge clk) begin
    if (sel) b = d;
    for (int step = 0; step < 3; step++) b = ~b;
  end
  always_ff @(posedge clk) begin
    if (sel) c = d;
    c ^= 1'b1;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);
  const auto sel = [](unsigned v) { return (v & 1u) != 0; };
  const auto d = [](unsigned v) { return (v & 2u) != 0; };
  const auto a = [](unsigned v) { return (v & 4u) != 0; };
  const auto b = [](unsigned v) { return (v & 8u) != 0; };
  const auto c = [](unsigned v) { return (v & 16u) != 0; };
  expectNextValues(
    library_->getSNLDesign(NLName("top")), {"sel", "d", "a", "b", "c"},
    {{"a", [&](unsigned v) { return !(sel(v) ? d(v) : a(v)); }},
     {"b", [&](unsigned v) { return !(sel(v) ? d(v) : b(v)); }},
     {"c", [&](unsigned v) { return !(sel(v) ? d(v) : c(v)); }}});
}

TEST_F(
  SNLSVConstructorTestSequentialOverlap,
  parseSequentialReplayNonBlockingReadsStoredValue) {
  // In a block replayed for its blocking assignment, a non-blocking variable
  // read after its own non-blocking write still has its stored value: on the
  // right side and in a condition.
  SNLSVConstructor constructor(library_);
  const auto svPath =
    createTestDirectory("sequential_replay_nonblocking_reads_stored") / "top.sv";
  std::ofstream svFile(svPath);
  ASSERT_TRUE(svFile.good());
  svFile << R"(module top (
  input  logic clk, d,
  output logic t, q, r
);
  always_ff @(posedge clk) begin
    t = d;
    q <= 1'b0;
    if (t) q <= ~q;
    r <= 1'b1;
    if (r & t) r <= 1'b0;
  end
endmodule
)";
  svFile.close();

  constructor.construct(svPath);
  const auto d = [](unsigned v) { return (v & 1u) != 0; };
  const auto q = [](unsigned v) { return (v & 2u) != 0; };
  const auto r = [](unsigned v) { return (v & 4u) != 0; };
  expectNextValues(
    library_->getSNLDesign(NLName("top")), {"d", "q", "r"},
    {{"t", [&](unsigned v) { return d(v); }},
     {"q", [&](unsigned v) { return d(v) && !q(v); }},
     {"r", [&](unsigned v) { return !(r(v) && d(v)); }}});
}
