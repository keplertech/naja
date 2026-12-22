// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"
#include "NLDB.h"
#include "NLDB0.h"
#include "NLLibrary.h"
#include "NLUniverse.h"
#include "SNLBusNet.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLScalarTerm.h"
#include "SNLSVConstructor.h"
#include "SNLVRLConstructor.h"
#include "SNLVRLDumper.h"
#include "VHDLConstructor.h"
#include "VHDLRTLBitwiseEvaluation.h"
#include "../vhdl/VHDLTestUtils.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

using namespace naja::NL;

class HDLWordBitwiseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto* universe = NLUniverse::create();
    library_ = NLLibrary::create(NLDB::create(universe));
  }
  void TearDown() override { if (auto* universe = NLUniverse::get()) universe->destroy(); }
  SNLDesign* load(bool vhdl, const std::string& source) {
    if (vhdl) return VHDLConstructor(library_).construct(source);
    const auto name = std::string(::testing::UnitTest::GetInstance()->current_test_info()->name());
    const auto path = std::filesystem::path(BITWISE_TEST_PATH) / ("word_lowering_" + name + ".sv");
    { std::ofstream out(path); out << source; }
    SNLSVConstructor(library_).construct(path);
    std::filesystem::remove(path);
    return library_->getSNLDesign(NLName("top"));
  }
  static SNLBitNet* bit(SNLDesign* design, const char* name, size_t position, size_t width) {
    auto* term = design->getTerm(NLName(name));
    if (auto* scalar = dynamic_cast<SNLScalarTerm*>(term)) return scalar->getNet();
    return static_cast<SNLBusTerm*>(term)->getBitAtPosition(width - 1 - position)->getNet();
  }
  static void noScalarGates(SNLDesign* design) {
    for (auto* instance : design->getInstances()) {
      EXPECT_FALSE(NLDB0::isScalarGate(instance->getModel()));
      if (!instance->getModel()->isPrimitive()) noScalarGates(instance->getModel());
    }
  }
  NLLibrary* library_ {};
};

TEST_F(HDLWordBitwiseTest, OperationsWidthsPositionsAndRoundTrip) {
  std::mt19937_64 random(47);
  for (bool vhdl : {false, true}) for (size_t width : {1u, 4u, 33u}) {
    for (const std::string op : {"and", "nand", "or", "nor", "xor", "xnor", "not", "buf"}) {
      SCOPED_TRACE(std::to_string(vhdl) + ":" + std::to_string(width) + ":" + op);

      const std::string svOp = op == "and" || op == "nand" ? "&" : op == "or" || op == "nor" ? "|" : "^";
      const std::string expression = op == "buf" ? "a" : op == "not" ? (vhdl ? "not a" : "~a") :
          vhdl ? "a " + op + " b" : (op == "nand" || op == "nor" || op == "xnor" ? "~(a " + svOp + " b)" : "a " + svOp + " b");
      // Deliberately use opposite directions and nonzero bounds. Hardware lane
      // zero is each declaration's rightmost position in both languages.
      const std::string source = vhdl ?
          "entity top is port(a : in bit_vector(7 to " + std::to_string(6 + width) +
          "); b : in bit_vector(" + std::to_string(10 + width) + " downto 11); y : out bit_vector(" +
          std::to_string(3 + width) + " downto 4)); end; architecture rtl of top is begin y <= " + expression + "; end;" :
          "module top(input [7:" + std::to_string(6 + width) + "] a, input [" + std::to_string(10 + width) +
          ":11] b, output [" + std::to_string(3 + width) + ":4] y); assign y = " + expression + "; endmodule";
      auto* design = load(vhdl, source);
      ASSERT_NE(nullptr, design);
      noScalarGates(design);
      size_t gates = 0;
      for (auto* instance : design->getInstances()) if (NLDB0::isWordBitwiseGate(instance->getModel())) {
        ++gates;
        auto* model = instance->getModel();
        const auto signature = NLDB0::getWordBitwiseGateSignature(model);
        EXPECT_EQ(width, signature.width);
        EXPECT_EQ(op, signature.type.getString());
        EXPECT_EQ(signature.type.isNOutput() ? 1u : 2u, signature.nbOperands);
        EXPECT_EQ(0, NLDB0::getWordBitwiseGateOutput(model)->getID());
        for (size_t operand = 0; operand < signature.nbOperands; ++operand) {
          auto* term = NLDB0::getWordBitwiseGateOperand(model, operand);
          EXPECT_EQ(operand + 1, term->getID());
          EXPECT_EQ(NLName("A" + std::to_string(operand)), term->getName());
          for (size_t lane = 0; lane < width; ++lane)
            EXPECT_EQ(bit(design, operand == 0 ? "a" : "b", lane, width),
                instance->getInstTerm(term->getBit(lane))->getNet());
        }
      }
      EXPECT_EQ(op == "buf" ? 0u : 1u, gates);
      const auto path = std::filesystem::path(BITWISE_TEST_PATH) / "word_reload.v";
      { std::ofstream out(path); SNLVRLDumper().dumpDesign(design, out); }
      auto* reloadLibrary = NLLibrary::create(library_->getDB());
      SNLVRLConstructor(reloadLibrary).construct(path);
      auto* reloaded = reloadLibrary->getSNLDesign(NLName("top"));
      ASSERT_NE(nullptr, reloaded);
      // Gate-level reload deliberately uses the retained structural scalar family.
      size_t scalarGates = 0;
      for (auto* instance : reloaded->getInstances()) {
        if (NLDB0::isAssign(instance->getModel())) continue;
        ASSERT_TRUE(NLDB0::isScalarGate(instance->getModel()));
        EXPECT_EQ(op, NLDB0::getScalarGateName(instance->getModel()));
        ++scalarGates;
      }
      EXPECT_EQ(op == "buf" ? 0u : width, scalarGates);
      const size_t samples = width == 1 ? 4 : width == 4 ? 256 : 256;
      for (size_t sample = 0; sample < samples; ++sample) {
        std::unordered_map<SNLBitNet*, bool> values, reloadValues;
        std::unordered_set<SNLBitNet*> visiting, reloadVisiting;
        for (size_t lane = 0; lane < width; ++lane) {
          const bool a = width <= 4 ? (sample >> lane) & 1 : random() & 1;
          const bool b = width <= 4 ? (sample >> (width + lane)) & 1 : random() & 1;
          values[bit(design, "a", lane, width)] = reloadValues[bit(reloaded, "a", lane, width)] = a;
          values[bit(design, "b", lane, width)] = reloadValues[bit(reloaded, "b", lane, width)] = b;
        }
        for (size_t lane = 0; lane < width; ++lane) {
          const bool a = values.at(bit(design, "a", lane, width)), b = values.at(bit(design, "b", lane, width));
          bool expected = op == "buf" || op == "not" ? a : op == "and" || op == "nand" ? a && b : op == "or" || op == "nor" ? a || b : a != b;
          if (op == "nand" || op == "nor" || op == "xnor" || op == "not") expected = !expected;
          EXPECT_EQ(expected, test::evaluateRTL(bit(design, "y", lane, width), values, visiting));
          EXPECT_EQ(expected, test::evaluateRTL(bit(reloaded, "y", lane, width), reloadValues, reloadVisiting));
        }
      }
      reloadLibrary->destroy();
      design->destroy();
      std::filesystem::remove(path);
    }
  }
}

TEST_F(HDLWordBitwiseTest, GeneratedConditionsAndReductions) {
  for (bool vhdl : {false, true}) {
    auto* design = load(vhdl, vhdl ? R"(
entity top is port(a,b : in bit_vector(3 downto 0); s : in bit; y : out bit); end;
architecture rtl of top is begin
 process(all) begin
   if (or a) = '1' and (and b) = '1' then y <= not s;
   elsif a = b then y <= xor a; else y <= '0'; end if;
 end process;
end;
)" : R"(
module top(input [3:0] a,b, input s, output logic y);
 always_comb if ((|a) && (&b)) y = !s;
 else if (a == b) y = ^a; else y = 0;
endmodule
)");
    noScalarGates(design);
    for (unsigned sample = 0; sample < 512; ++sample) {
      std::unordered_map<SNLBitNet*, bool> values;
      std::unordered_set<SNLBitNet*> visiting;
      for (size_t i = 0; i < 4; ++i) {
        values[bit(design, "a", i, 4)] = (sample >> i) & 1;
        values[bit(design, "b", i, 4)] = (sample >> (4+i)) & 1;
      }
      values[bit(design, "s", 0, 1)] = sample & 256;
      const auto a = sample & 15, b = (sample >> 4) & 15;
      const bool expected = a && b == 15 ? !(sample & 256) : a == b ? (__builtin_popcount(a) & 1) : false;
      EXPECT_EQ(expected, test::evaluateRTL(bit(design, "y", 0, 1), values, visiting));
    }
    design->destroy();
  }
}

TEST_F(HDLWordBitwiseTest, VHDLStartupEvaluationUsesWordOutputLane) {
  VHDLConstructor::ConstructOptions options;
  options.diagnosticsReportPath.reset();
  const std::string warning = "[ignored-combinational-initializer]";
  for (const auto& [op, expected] : std::vector<std::pair<std::string, std::string>>{
      {"and", "0000"}, {"nand", "1111"}, {"or", "1111"}, {"nor", "0000"},
      {"xor", "1111"}, {"xnor", "0000"}, {"not", "1010"}}) {
    for (bool matchesStartup : {true, false}) {
      SCOPED_TRACE(op + ":" + std::to_string(matchesStartup));
      auto initial = expected;
      if (!matchesStartup) initial[0] = initial[0] == '0' ? '1' : '0';
      const auto expression = op == "not" ? "not stored" : "stored " + op + " \"1010\"";
      const auto source = "entity top is port(clk : in bit; d : in bit_vector(3 downto 0); "
          "y : out bit_vector(3 downto 0)); end; architecture rtl of top is "
          "signal stored : bit_vector(3 downto 0) := \"0101\"; "
          "signal next_value : bit_vector(3 downto 0) := \"" + initial + "\"; begin "
          "process(clk) begin if rising_edge(clk) then stored <= d; end if; end process; "
          "next_value <= " + expression + "; y <= next_value; end;";
      auto* target = NLLibrary::create(library_->getDB());
      testing::internal::CaptureStdout();
      auto* design = VHDLConstructor(target, options).construct(source);
      const auto console = testing::internal::GetCapturedStdout();
      EXPECT_EQ(console.find(warning) == std::string::npos, matchesStartup);
      ASSERT_NE(nullptr, design);
      noScalarGates(design);
      size_t count = 0;
      for (auto* instance : design->getInstances()) if (NLDB0::isWordBitwiseGate(instance->getModel())) {
        ++count;
        EXPECT_EQ(4, NLDB0::getWordBitwiseGateSignature(instance).width);
      }
      EXPECT_EQ(1, count);
      target->destroy();
    }
  }
  for (const auto& [op, mask, initial] : std::vector<std::tuple<std::string, std::string, std::string>>{
      {"and", "0000", "0000"}, {"nand", "0000", "1111"},
      {"or", "1111", "1111"}, {"nor", "1111", "0000"}}) {
    auto* target = NLLibrary::create(library_->getDB());
    testing::internal::CaptureStdout();
    auto* design = VHDLConstructor(target, options).construct(
        "entity top is port(a : in bit_vector(3 downto 0); y : out bit_vector(3 downto 0)); end; "
        "architecture rtl of top is signal next_value : bit_vector(3 downto 0) := \"" + initial +
        "\"; begin next_value <= a " + op + " \"" + mask + "\"; y <= next_value; end;");
    const auto console = testing::internal::GetCapturedStdout();
    EXPECT_EQ(console.find(warning), std::string::npos);
    ASSERT_NE(nullptr, design);
    noScalarGates(design);
    target->destroy();
  }
}

TEST_F(HDLWordBitwiseTest, FourStateMasksPreserveDecisiveAndUnknownLanes) {
  for (bool vhdl : {false, true}) {
    auto* design = load(vhdl, vhdl ? R"(
library ieee; use ieee.std_logic_1164.all;
entity top is port(a : in std_logic_vector(3 downto 0); y : out std_logic_vector(3 downto 0)); end;
architecture rtl of top is begin y <= a and "0XZ1"; end;
)" : R"(
module top(input [3:0] a, output [3:0] y); assign y = a & 4'b0xz1; endmodule
)");
    noScalarGates(design);
    SNLInstance* gate = nullptr;
    for (auto* instance : design->getInstances()) if (NLDB0::isWordBitwiseGate(instance->getModel())) {
      EXPECT_EQ(nullptr, gate);
      gate = instance;
    }
    ASSERT_NE(nullptr, gate);
    EXPECT_EQ(4, NLDB0::getWordBitwiseGateSignature(gate).width);
    for (unsigned sample = 0; sample < 16; ++sample) {
      const auto read = [&](SNLBitTerm* term) -> std::optional<bool> {
        auto* net = gate->getInstTerm(term)->getNet();
        if (net->isConstant0()) return false;
        if (net->isConstant1()) return true;
        if (net->isConstantX() || net->isConstantZ()) return std::nullopt;
        for (size_t lane = 0; lane < 4; ++lane) if (net == bit(design, "a", lane, 4)) return (sample >> lane) & 1;
        ADD_FAILURE() << "unexpected operand connection";
        return std::nullopt;
      };
      for (size_t lane = 0; lane < 4; ++lane) {
        const std::optional<bool> expected = lane == 3 || !(sample & (1u << lane)) ?
            std::optional<bool>(false) : lane == 0 ? std::optional<bool>(true) : std::nullopt;
        EXPECT_EQ(expected, vhdl_detail::evaluateBitwiseGate(
            gate->getInstTerm(NLDB0::getWordBitwiseGateOutput(gate->getModel())->getBit(lane)), read));
      }
    }
    design->destroy();
  }
}

TEST_F(HDLWordBitwiseTest, SignedSizingAndMixedUnsignedContext) {
  auto* design = load(false, R"(
module top(input signed [3:0] a, input signed [0:0] b, input [0:0] u,
 output signed [32:0] y,n, output [32:0] z,l, output [3:0] t);
 assign y = a ^ b;
 assign z = a | u;
 assign t = a & 33'sh155555555;
 assign n = ~a;
 assign l = ~(a && u);
endmodule
)");
  noScalarGates(design);
  for (unsigned sample = 0; sample < 64; ++sample) {
    std::unordered_map<SNLBitNet*, bool> values;
    std::unordered_set<SNLBitNet*> visiting;
    for (size_t lane = 0; lane < 4; ++lane) values[bit(design, "a", lane, 4)] = (sample >> lane) & 1;
    values[bit(design, "b", 0, 1)] = sample & 16;
    values[bit(design, "u", 0, 1)] = sample & 32;
    for (size_t lane = 0; lane < 33; ++lane) {
      const bool signedBit = (sample >> std::min(lane, size_t(3))) & 1;
      EXPECT_EQ(signedBit != bool(sample & 16), test::evaluateRTL(bit(design, "y", lane, 33), values, visiting));
      EXPECT_EQ(!signedBit, test::evaluateRTL(bit(design, "n", lane, 33), values, visiting));
      const bool invertedLogical = lane != 0 || !((sample & 15) && (sample & 32));
      EXPECT_EQ(invertedLogical, test::evaluateRTL(bit(design, "l", lane, 33), values, visiting));
      const bool unsignedBit = lane < 4 && ((sample >> lane) & 1);
      EXPECT_EQ(unsignedBit || (lane == 0 && (sample & 32)), test::evaluateRTL(bit(design, "z", lane, 33), values, visiting));
    }
    for (size_t lane = 0; lane < 4; ++lane)
      EXPECT_EQ((lane % 2 == 0) && ((sample >> lane) & 1), test::evaluateRTL(bit(design, "t", lane, 4), values, visiting));
  }
}

TEST_F(HDLWordBitwiseTest, MultiOperandExpressionsKeepOperandPositions) {
  std::mt19937_64 random(29);
  for (bool vhdl : {false, true}) for (size_t width : {1u, 4u, 33u}) {
    for (const std::string op : {"and", "or", "xor", "xnor"}) {
      const auto range = std::to_string(width - 1);
      auto* design = load(vhdl, vhdl ?
          "entity top is port(a,b,c : in bit_vector(" + range + " downto 0); y : out bit_vector(" + range +
          " downto 0)); end; architecture rtl of top is begin y <= a " + op + " b " + op + " c; end;" :
          "module top(input [" + range + ":0] a,b,c, output [" + range + ":0] y); assign y = a " +
          (op == "and" ? "&" : op == "or" ? "|" : op == "xnor" ? "~^" : "^") + " b " +
          (op == "and" ? "&" : op == "or" ? "|" : op == "xnor" ? "~^" : "^") + " c; endmodule");
      noScalarGates(design);
      size_t count = 0;
      for (auto* gate : design->getInstances()) if (NLDB0::isWordBitwiseGate(gate->getModel())) {
        ++count;
        const auto signature = NLDB0::getWordBitwiseGateSignature(gate);
        EXPECT_EQ(width, signature.width);
        EXPECT_EQ(!vhdl && op == "xnor" ? "xor" : op, signature.type.getString());
        EXPECT_EQ(vhdl ? 2 : 3, signature.nbOperands);
        if (!vhdl) for (size_t operand = 0; operand < 3; ++operand) for (size_t lane = 0; lane < width; ++lane)
          EXPECT_EQ(bit(design, operand == 0 ? "a" : operand == 1 ? "b" : "c", lane, width),
              gate->getInstTerm(NLDB0::getWordBitwiseGateOperand(gate->getModel(), operand)->getBit(lane))->getNet());
      }
      EXPECT_EQ(vhdl ? 2 : 1, count);
      const size_t samples = width == 1 ? 8 : width == 4 ? 4096 : 256;
      for (size_t sample = 0; sample < samples; ++sample) {
        std::unordered_map<SNLBitNet*, bool> values;
        std::unordered_set<SNLBitNet*> visiting;
        for (size_t lane = 0; lane < width; ++lane) {
          for (size_t operand = 0; operand < 3; ++operand)
            values[bit(design, operand == 0 ? "a" : operand == 1 ? "b" : "c", lane, width)] =
                width < 5 ? (sample >> (operand * width + lane)) & 1 : random() & 1;
        }
        for (size_t lane = 0; lane < width; ++lane) {
          const bool a = values.at(bit(design, "a", lane, width)), b = values.at(bit(design, "b", lane, width)),
              c = values.at(bit(design, "c", lane, width));
          const bool expected = op == "and" ? a && b && c : op == "or" ? a || b || c : a ^ b ^ c;
          EXPECT_EQ(expected, test::evaluateRTL(bit(design, "y", lane, width), values, visiting));
        }
      }
      design->destroy();
    }
  }
}
