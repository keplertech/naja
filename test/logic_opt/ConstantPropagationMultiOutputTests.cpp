// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"
#include "SNLSVConstructor.h"
#include "VHDLConstructor.h"
#include <filesystem>
#include <fstream>

#include "../nl/formats/vhdl/VHDLTestUtils.h"

#include "ConstantPropagation.h"
#include "NLLibraryTruthTables.h"
#include "NLDB0.h"
#include "Reduction.h"
#include "RemoveLoadlessLogic.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesignModeling.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"
#include "SNLRTLPrimitives.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"

using namespace naja::NL;
using namespace naja::NAJA_OPT;

namespace {

class MultiOutputConstantPropagationTests : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    auto* universe = NLUniverse::create();
    auto* db = NLDB::create(universe);
    primitives = NLLibrary::create(db, NLLibrary::Type::Primitives);
    for (bool value : {false, true}) {
      auto* model = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
      SNLScalarTerm::create(model, SNLTerm::Direction::Output);
      SNLDesignModeling::setTruthTable(model,
          value ? SNLTruthTable::Logic1() : SNLTruthTable::Logic0());
    }
    auto* buffer = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
    SNLScalarTerm::create(buffer, SNLTerm::Direction::Input);
    SNLScalarTerm::create(buffer, SNLTerm::Direction::Output);
    SNLDesignModeling::setTruthTable(buffer, SNLTruthTable::Buf());
    NLLibraryTruthTables::construct(primitives);
    top = SNLDesign::create(NLLibrary::create(db));
    universe->setTopDesign(top);
  }
  void TearDown() override {
    naja::DNL::destroy();
    NLUniverse::get()->destroy();
  }
  SNLInstance* cell(SNLDesign* model, const std::vector<int>& inputs) {
    auto* instance = SNLInstance::create(top, model);
    size_t index = 0;
    for (auto* term : model->getBitTerms()) {
      auto* net = SNLScalarNet::create(top);
      instance->setTermNet(term, net);
      if (term->getDirection() == SNLTerm::Direction::Input) {
        const auto value = inputs.at(index++);
        if (value >= 0) net->setType(value ? SNLNet::Type::Assign1 : SNLNet::Type::Assign0);
        else {
          SNLScalarTerm::create(top, SNLTerm::Direction::Input)->setNet(net);
          freeInputs.push_back(net);
        }
      } else {
        auto* output = SNLScalarTerm::create(top, SNLTerm::Direction::Output);
        output->setNet(net);
        outputs.push_back(output);
      }
    }
    return instance;
  }
  void optimize(bool engine = true, bool removeLoadless = true) {
    ConstantPropagation propagation;
    propagation.setTruthTableEngine(engine);
    propagation.setNormalizedUniquification(GetParam());
    propagation.run();
    // All cells in these designs have several outputs. None may reach Reduction.
    EXPECT_TRUE(propagation.getPartialConstantReaders().empty());
    ReductionOptimization reduction(propagation.getPartialConstantReaders());
    reduction.setNormalizedUniquification(GetParam());
    reduction.run();
    if (removeLoadless) {
      LoadlessLogicRemover remover;
      remover.setNormalizedUniquification(GetParam());
      remover.process();
    }
  }
  void expectOutputs(const std::vector<int>& expected) {
    ASSERT_EQ(expected.size(), outputs.size());
    for (size_t i = 0; i < expected.size(); ++i) {
      ASSERT_NE(nullptr, outputs[i]->getNet());
      EXPECT_EQ(expected[i] >= 0, outputs[i]->getNet()->isConstant()) << i;
      if (expected[i] >= 0)
        EXPECT_EQ(bool(expected[i]), outputs[i]->getNet()->isConstant1()) << i;
    }
  }
  std::vector<std::vector<bool>> sample() {
    std::vector<std::vector<bool>> result;
    for (unsigned row = 0; row < (1u << freeInputs.size()); ++row) {
      std::unordered_map<SNLBitNet*, bool> values;
      std::unordered_set<SNLBitNet*> visiting;
      for (size_t i = 0; i < freeInputs.size(); ++i) values[freeInputs[i]] = (row >> i) & 1;
      std::vector<bool> outputValues;
      for (auto* output : outputs) outputValues.push_back(test::evaluateRTL(output->getNet(), values, visiting));
      result.push_back(outputValues);
    }
    return result;
  }
  NLLibrary* primitives = nullptr;
  SNLDesign* top = nullptr;
  std::vector<SNLScalarTerm*> outputs;
  std::vector<SNLBitNet*> freeInputs;
};

TEST_P(MultiOutputConstantPropagationTests, BitwiseMasksAndScalarReduction) {
  // Use the word constructor, including width one, without any frontend.
  const auto create = [&](size_t width, unsigned mask) {
    auto* a = SNLBusNet::create(top, width - 1, 0);
    auto* b = SNLBusNet::create(top, width - 1, 0);
    auto* y = SNLBusNet::create(top, width - 1, 0);
    for (size_t bit = 0; bit < width; ++bit) {
      SNLScalarTerm::create(top, SNLTerm::Direction::Input)->setNet(a->getBit(bit));
      freeInputs.push_back(a->getBit(bit));
      b->getBit(bit)->setType((mask >> bit) & 1 ? SNLNet::Type::Assign1 : SNLNet::Type::Assign0);
      auto* output = SNLScalarTerm::create(top, SNLTerm::Direction::Output);
      output->setNet(y->getBit(bit));
      outputs.push_back(output);
    }
    return SNLRTLPrimitives::createWordBitwiseGate(top, SNLRTLPrimitives::GateKind::And, {a, b}, y);
  };
  auto* partial = create(4, 3);
  auto* zero = create(4, 0);
  auto zeroID = zero->getID();
  auto partialID = partial->getID();
  auto* scalar = create(1, 1);
  scalar->setName(NLName("word_scalar"));
  auto scalarID = scalar->getID();
  // Compare the scalar path with the legacy and_2 in the same pass.
  auto* legacy = cell(NLDB0::getOrCreateNInputScalarGate(NLDB0::GateType::And, 2), {-1, 1});
  legacy->setName(NLName("legacy_scalar"));
  auto legacyID = legacy->getID();
  const auto before = sample();
  ConstantPropagation propagation;
  propagation.setTruthTableEngine(true);
  propagation.setNormalizedUniquification(GetParam());
  propagation.run();
  EXPECT_EQ(2u, propagation.getPartialConstantReaders().size());
  ReductionOptimization reduction(propagation.getPartialConstantReaders());
  reduction.setNormalizedUniquification(GetParam());
  reduction.run();
  LoadlessLogicRemover remover;
  remover.setNormalizedUniquification(GetParam());
  remover.process();
  expectOutputs({-1, -1, 0, 0, 0, 0, 0, 0, -1, -1});
  EXPECT_NE(nullptr, top->getInstance(partialID));
  EXPECT_EQ(nullptr, top->getInstance(zeroID));
  EXPECT_EQ(nullptr, top->getInstance(scalarID));
  EXPECT_EQ(nullptr, top->getInstance(legacyID));
  EXPECT_EQ(before, sample());
}

TEST_P(MultiOutputConstantPropagationTests, MuxConstantsAndLoadlessRemoval) {
  auto* model = NLDB0::getOrCreateMux2(4);
  // Bus inputs and outputs are enumerated most significant bit first.
  auto* first = cell(model, {1, 0, 1, 0, 0, 1, 0, 1, 0});
  auto* second = cell(model, {1, 0, 1, 0, 0, 1, 0, 1, 1});
  const auto firstID = first->getID();
  const auto secondID = second->getID();
  const auto before = sample();
  ASSERT_EQ((std::vector<bool>{1, 0, 1, 0, 0, 1, 0, 1}), before.front());
  optimize(true, false);
  expectOutputs({1, 0, 1, 0, 0, 1, 0, 1});
  EXPECT_NE(nullptr, top->getInstance(firstID));
  EXPECT_NE(nullptr, top->getInstance(secondID));
  LoadlessLogicRemover remover;
  remover.setNormalizedUniquification(GetParam());
  remover.process();
  EXPECT_EQ(nullptr, top->getInstance(firstID));
  EXPECT_EQ(nullptr, top->getInstance(secondID));
  EXPECT_EQ(before, sample());
}

TEST_P(MultiOutputConstantPropagationTests, MuxPartialBitsSurviveFullPipeline) {
  auto* model = NLDB0::getOrCreateMux2(4);
  auto* instance = cell(model, {1, -1, 0, -1, -1, -1, -1, -1, 0});
  const auto id = instance->getID();
  const auto before = sample();
  std::vector<SNLBitNet*> originalOutputs;
  for (auto* output : outputs) originalOutputs.push_back(output->getNet());
  optimize();
  expectOutputs({1, -1, 0, -1});
  ASSERT_EQ(instance, top->getInstance(id));
  EXPECT_EQ(model, instance->getModel());
  // Dynamic outputs retain their original driver and net.
  for (size_t i : {1u, 3u}) EXPECT_EQ(originalOutputs[i], outputs[i]->getNet());
  EXPECT_EQ(before, sample());
}

TEST_P(MultiOutputConstantPropagationTests, MuxSelectedConstantWordOnly) {
  auto* model = NLDB0::getOrCreateMux2(4);
  cell(model, {1, 0, 0, 1, -1, -1, -1, -1, 0});
  cell(model, {1, 0, 0, 1, -1, -1, -1, -1, 1});
  const auto before = sample();
  optimize();
  expectOutputs({1, 0, 0, 1, -1, -1, -1, -1});
  EXPECT_EQ(before, sample());
}

TEST_P(MultiOutputConstantPropagationTests, FullAdderPartialAndCompleteConstants) {
  auto* model = NLDB0::getFA();
  auto* partial = cell(model, {0, 0, -1});
  const auto id = partial->getID();
  cell(model, {1, 1, 0});
  cell(model, {0, 1, 0});
  const auto before = sample();
  ASSERT_EQ((std::vector<std::vector<bool>>{{0, 0, 0, 1, 1, 0}, {1, 0, 0, 1, 1, 0}}), before);
  optimize();
  expectOutputs({-1, 0, 0, 1, 1, 0});
  ASSERT_EQ(partial, top->getInstance(id));
  EXPECT_EQ(model, partial->getModel());
  EXPECT_EQ(before, sample());
}

TEST_P(MultiOutputConstantPropagationTests, VectorSelectAndUpdateKnownInputs) {
  cell(NLDB0::getOrCreateVectorSelect({4, 2, 3, false}),
      {1, 0, 1, 0, 0, 0, 1});
  cell(NLDB0::getOrCreateVectorUpdate({3, 2, 2, false}),
      {1, 0, 1, 1, 0, 0, 1, 1});
  optimize();
  expectOutputs({0, 1, 1, 0, 1});
}

TEST_P(MultiOutputConstantPropagationTests, VectorPartialAndInvalidReadStayDynamic) {
  cell(NLDB0::getOrCreateVectorSelect({3, 2, 2, false}),
      {1, 0, 1, 1, 1});
  cell(NLDB0::getOrCreateVectorUpdate({2, 1, 1, false}),
      {0, 1, -1, 0, 1});
  optimize();
  expectOutputs({-1, -1, -1, -1});
}

TEST_P(MultiOutputConstantPropagationTests, MetadataOnlyArithmeticStaysDynamic) {
  // Word arithmetic, divmod and table-select currently have metadata-only
  // tables with no constant-reduction evaluator, even for fully known inputs.
  for (auto* model : {NLDB0::getOrCreateAddSub(3, false),
                     NLDB0::getOrCreateMultiply(3),
                     NLDB0::getOrCreateShift({3, 2, false, false}),
                     NLDB0::getOrCreateDivMod({3, false}),
                     NLDB0::getOrCreateTableSelect({2, 2, 1})}) {
    size_t inputs = 0;
    for (auto* term : model->getBitTerms())
      inputs += term->getDirection() == SNLTerm::Direction::Input;
    cell(model, std::vector<int>(inputs, 0));
  }
  optimize();
  expectOutputs(std::vector<int>(outputs.size(), -1));
}

TEST_P(MultiOutputConstantPropagationTests, NoConstantInputsStayDynamic) {
  cell(NLDB0::getFA(), {-1, -1, -1});
  cell(NLDB0::getOrCreateMux2(2), {-1, -1, -1, -1, -1});
  optimize();
  expectOutputs(std::vector<int>(outputs.size(), -1));
}

TEST_P(MultiOutputConstantPropagationTests, DisabledEngineDoesNotUsePerOutputTables) {
  cell(NLDB0::getFA(), {0, 0, 0});
  cell(NLDB0::getOrCreateMux2(2), {0, 0, 0, 0, 0});
  optimize(false);
  expectOutputs(std::vector<int>(outputs.size(), -1));
}

TEST_P(MultiOutputConstantPropagationTests, WordFlopRemainsSequential) {
  auto* flop = NLDB0::getOrCreateDFF(3);
  size_t inputs = 0;
  for (auto* term : flop->getBitTerms())
    inputs += term->getDirection() == SNLTerm::Direction::Input;
  auto* instance = cell(flop, std::vector<int>(inputs, 0));
  const auto id = instance->getID();
  optimize();
  expectOutputs({-1, -1, -1});
  ASSERT_EQ(instance, top->getInstance(id));
  EXPECT_EQ(flop, instance->getModel());
}

TEST_P(MultiOutputConstantPropagationTests, LegacyQDispatchPreservesResults) {
  auto* model = SNLDesign::create(primitives, SNLDesign::Type::Primitive, NLName("AND"));
  SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("A"));
  SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("B"));
  SNLScalarTerm::create(model, SNLTerm::Direction::Output, NLName("Q"));
  SNLScalarTerm::create(model, SNLTerm::Direction::Output, NLName("other"));
  // Deliberately different from the legacy classifier: Q must still use that
  // evaluator. A partially constant multi-output Q cell must also avoid Reduction.
  SNLDesignModeling::setTruthTables(model, {SNLTruthTable::Logic1(), SNLTruthTable::Logic1()});
  cell(model, {0, -1});
  cell(model, {1, -1});
  optimize();
  expectOutputs({0, -1, -1, -1});
}

TEST_P(MultiOutputConstantPropagationTests, MissingTablesStayDynamic) {
  auto* model = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
  SNLScalarTerm::create(model, SNLTerm::Direction::Input);
  SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  cell(model, {0});
  optimize();
  expectOutputs({-1, -1});
}

TEST_P(MultiOutputConstantPropagationTests, SequentialModelWithoutQStaysDynamic) {
  auto* model = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
  auto* clock = SNLScalarTerm::create(model, SNLTerm::Direction::Input);
  auto* data = SNLScalarTerm::create(model, SNLTerm::Direction::Input);
  auto* first = SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  auto* second = SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  SNLDesignModeling::setTruthTables(model, {SNLTruthTable::Logic1(), SNLTruthTable::Logic1()});
  SNLDesignModeling::addClockToOutputsArcs(clock, {first, second});
  SNLDesignModeling::addInputsToClockArcs({data}, clock);
  ASSERT_TRUE(SNLDesignModeling::isSequential(model));
  cell(model, {0, 0});
  optimize();
  expectOutputs({-1, -1});
}

TEST_P(MultiOutputConstantPropagationTests, ReadOnlyMemoryStaysDynamic) {
  cell(NLDB0::getOrCreateMemory({2, 2, 1, 1, 0}), {0});
  optimize();
  expectOutputs({-1, -1});
}

TEST_P(MultiOutputConstantPropagationTests, PropagatesIntoAnotherMultiOutputCell) {
  auto* consumer = cell(NLDB0::getFA(), {-1, -1, -1});
  auto* producer = cell(NLDB0::getFA(), {0, 0, -1});
  auto* carry = producer->getInstTerm(NLDB0::getFAOutputCO())->getNet();
  consumer->setTermNet(NLDB0::getFAInputA(), carry);
  consumer->setTermNet(NLDB0::getFAInputB(), carry);
  optimize();
  expectOutputs({-1, 0, -1, 0});
}

TEST_P(MultiOutputConstantPropagationTests, MultiChunkTablesReducePerOutput) {
  auto* model = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
  for (unsigned i = 0; i < 7; ++i)
    SNLScalarTerm::create(model, SNLTerm::Direction::Input);
  SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  SNLScalarTerm::create(model, SNLTerm::Direction::Output);
  std::vector<bool> conjunction(128, false), disjunction(128, true);
  conjunction.back() = true;
  disjunction.front() = false;
  const auto deps = SNLTruthTable::fullDependencies(7);
  SNLDesignModeling::setTruthTables(model,
      {SNLTruthTable(7, conjunction, deps), SNLTruthTable(7, disjunction, deps)});
  cell(model, {0, -1, -1, -1, -1, -1, -1});
  optimize();
  expectOutputs({0, -1});
}

INSTANTIATE_TEST_SUITE_P(Uniquification, MultiOutputConstantPropagationTests, ::testing::Bool());

}  // namespace

TEST_P(MultiOutputConstantPropagationTests, FrontendWordMasksReductionAndLoadlessLogic) {
  for (bool vhdl : {false, true}) {
    SCOPED_TRACE(vhdl);
    top->destroy();
    auto* library = NLLibrary::create(primitives->getDB());
    if (vhdl) {
      top = VHDLConstructor(library).construct(R"(
entity leaf is port(a : in bit_vector(3 downto 0); y : out bit_vector(3 downto 0)); end;
architecture rtl of leaf is signal unused_value : bit_vector(3 downto 0); begin
 y <= a and "0011"; unused_value <= a xor "0101"; end;
entity top is port(a : in bit_vector(3 downto 0); y,z : out bit_vector(3 downto 0)); end;
architecture rtl of top is begin
 first : entity work.leaf port map(a,y); second : entity work.leaf port map(a,z); end;
)", "top");
    } else {
      const auto path = std::filesystem::path("word_propagation_" + std::to_string(GetParam()) + ".sv");
      { std::ofstream out(path); out << R"(
module leaf(input [3:0] a, output [3:0] y);
 wire [3:0] unused_value;
 assign y = a & 4'b0011; assign unused_value = a ^ 4'b0101;
endmodule
module top(input [3:0] a, output [3:0] y,z);
 leaf first(a,y), second(a,z);
endmodule
)"; }
      SNLSVConstructor(library).construct(path);
      std::filesystem::remove(path);
      top = library->getSNLDesign(NLName("top"));
    }
    NLUniverse::get()->setTopDesign(top);
    const auto assertWordGates = [&](const auto& self, SNLDesign* design) -> void {
      for (auto* instance : design->getInstances()) {
        EXPECT_FALSE(NLDB0::isScalarGate(instance->getModel()));
        if (!instance->getModel()->isPrimitive()) self(self, instance->getModel());
      }
    };
    assertWordGates(assertWordGates, top);
    const auto sampleTop = [&] {
      std::vector<std::vector<bool>> result;
      for (unsigned sample = 0; sample < 16; ++sample) {
        std::unordered_map<SNLBitNet*, bool> values;
        std::unordered_set<SNLBitNet*> visiting;
        for (size_t bit = 0; bit < 4; ++bit)
          values[top->getBusTerm(NLName("a"))->getBit(bit)->getNet()] = (sample >> bit) & 1;
        std::vector<bool> row;
        for (const auto* name : {"y", "z"}) for (size_t bit = 0; bit < 4; ++bit) {
          const bool value = test::evaluateRTL(top->getBusTerm(NLName(name))->getBit(bit)->getNet(), values, visiting);
          EXPECT_EQ(bit < 2 && ((sample >> bit) & 1), value);
          row.push_back(value);
        }
        result.push_back(row);
      }
      return result;
    };
    const auto before = sampleTop();
    ConstantPropagation propagation;
    propagation.setTruthTableEngine(true);
    propagation.setNormalizedUniquification(GetParam());
    propagation.run();
    ReductionOptimization reduction(propagation.getPartialConstantReaders());
    reduction.setNormalizedUniquification(GetParam());
    reduction.run();
    LoadlessLogicRemover remover;
    remover.setNormalizedUniquification(GetParam());
    remover.process();
    EXPECT_EQ(before, sampleTop());
    assertWordGates(assertWordGates, top);
  }
}

// An elaborated SystemVerilog design has no primitive library: its gates live
// in NLDB0 and its constants are Assign0/Assign1 nets. Constant
// propagation dereferenced the first primitive library unconditionally and
// crashed (najaeda's applyConstantPropagation segfaulted on any SV load).
TEST(ConstantPropagationWithoutPrimitives, SystemVerilogDesign) {
  for (bool normalized : {false, true}) {
    SCOPED_TRACE(normalized);
    auto* universe = NLUniverse::create();
    auto* db = NLDB::create(universe);
    auto* library = NLLibrary::create(db);
    const auto path = std::filesystem::path(
        "no_primitives_" + std::to_string(normalized) + ".sv");
    { std::ofstream out(path); out << R"(
module leaf(input [3:0] a, input en, output [3:0] y, output z);
 assign y = a & {4{en}};
 assign z = en | a[0];
endmodule
module top(input [3:0] a, output [3:0] y0, y1, output z0, z1, k, output logic inc,
           output [4:0] s);
 leaf off(.a(a), .en(1'b0), .y(y0), .z(z0));
 leaf on(.a(a), .en(1'b1), .y(y1), .z(z1));
 assign k = a[3] < 1'b0;
 assign s = {1'b0, a} + 5'd0;
 // A 1-bit adder with a constant operand, as in CVA6's lsu_bypass
 // (read_pointer++): it is ~a[2], not a constant.
 always_comb begin
  automatic logic r;
  r = a[2];
  r++;
  inc = r;
 end
endmodule
)"; }
    SNLSVConstructor(library).construct(path);
    std::filesystem::remove(path);
    auto* top = library->getSNLDesign(NLName("top"));
    ASSERT_NE(nullptr, top);
    universe->setTopDesign(top);
    ASSERT_TRUE(db->getPrimitiveLibraries().empty());

    const std::vector<std::string> outputs{"y0", "y1", "z0", "z1", "k", "inc", "s"};
    const auto sampleTop = [&] {
      std::vector<std::vector<bool>> result;
      for (unsigned sample = 0; sample < 16; ++sample) {
        std::unordered_map<SNLBitNet*, bool> values;
        std::unordered_set<SNLBitNet*> visiting;
        for (size_t bit = 0; bit < 4; ++bit)
          values[top->getBusTerm(NLName("a"))->getBit(bit)->getNet()] = (sample >> bit) & 1;
        std::vector<bool> row;
        for (const auto& name : outputs)
          for (auto* bit : top->getTerm(NLName(name))->getBits())
            row.push_back(test::evaluateRTL(bit->getNet(), values, visiting));
        result.push_back(row);
      }
      return result;
    };
    const auto before = sampleTop();
    ConstantPropagation propagation;
    propagation.setTruthTableEngine(true);
    propagation.setNormalizedUniquification(normalized);
    propagation.run();
    ReductionOptimization reduction(propagation.getPartialConstantReaders());
    reduction.setNormalizedUniquification(normalized);
    reduction.run();
    LoadlessLogicRemover remover;
    remover.setNormalizedUniquification(normalized);
    remover.process();
    EXPECT_EQ(before, sampleTop());
    // The constant outputs are now Assign0/Assign1 nets, as the elaborator
    // emits them (the Verilog dumper writes them as literals), not new cells.
    EXPECT_TRUE(db->getPrimitiveLibraries().empty());
    for (const auto* name : {"z1", "k"}) {
      auto* net = top->getScalarTerm(NLName(name))->getNet();
      EXPECT_TRUE(net->isAssign0() || net->isAssign1()) << name;
    }
    auto* inc = top->getScalarTerm(NLName("inc"))->getNet();
    EXPECT_FALSE(inc->isConstant0() || inc->isConstant1());
    naja::DNL::destroy();
    universe->destroy();
  }
}
