// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>

#include "gtest/gtest.h"
#include "gmock/gmock.h"
using ::testing::ElementsAre;
using ::testing::UnorderedElementsAre;

#include "NLUniverse.h"
#include "NLDB0.h"
#include "NLException.h"
#include "NajaDumpableProperty.h"

#include "SNLDesignModeling.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"
#include "SNLInstTerm.h"
#include "SNLInstParameter.h"
#include "SNLParameter.h"
using namespace naja::NL;

class SNLDesignModelingTest0: public ::testing::Test {
  protected:
    void TearDown() override {
      if (NLUniverse::get()) {
        NLUniverse::get()->destroy();
      }
    }
};

TEST_F(SNLDesignModelingTest0, GroupedCombinatorialArcsPreserveOrderingAndParameters) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* designs = NLLibrary::create(db);
  auto* top = SNLDesign::create(designs, NLName("top"));
  auto* model = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("grouped"));
  auto* input = SNLBusTerm::create(model, SNLTerm::Direction::Input, 31, 0, NLName("I"));
  auto* output = SNLBusTerm::create(model, SNLTerm::Direction::Output, 63, 0, NLName("O"));
  auto* unused = SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("unused"));
  auto* parameter = SNLParameter::create(model, NLName("MODE"), SNLParameter::Type::String, "ALL");
  SNLDesignModeling::setParameter(model, "MODE", "ALL");
  SNLDesignModeling::BitTerms inputs, odd, even;
  for (auto* bit : input->getBits()) {
    inputs.push_front(bit);
  }
  for (int bit = 1; bit < 64; ++bit) {
    (bit % 2 ? odd : even).push_back(output->getBit(bit));
  }
  // Interleave two compact declarations and a sparse one in ID order.
  SNLDesignModeling::addCombinatorialArcs(inputs, odd);
  SNLDesignModeling::addCombinatorialArcs(inputs, {output->getBit(0)});
  SNLDesignModeling::addCombinatorialArcs(inputs, even);
  SNLDesignModeling::addCombinatorialArcs("PART", inputs, odd);
  std::vector<SNLBitTerm*> expectedOutputs(output->getBits().begin(), output->getBits().end());
  std::vector<SNLBitTerm*> expectedInputs(input->getBits().begin(), input->getBits().end());
  std::sort(expectedOutputs.begin(), expectedOutputs.end(), SNLBitTerm::InDesignLess());
  std::sort(expectedInputs.begin(), expectedInputs.end(), SNLBitTerm::InDesignLess());
  auto* instance = SNLInstance::create(top, model, NLName("full"));
  for (auto* bit : input->getBits()) {
    auto outputs = SNLDesignModeling::getCombinatorialOutputs(bit);
    EXPECT_EQ(64, outputs.size());
    EXPECT_FALSE(outputs.empty());
    auto copy = outputs.getSubCollection([](SNLBitTerm*) { return true; });
    auto it = copy.begin();
    auto next = it;
    ++next;
    EXPECT_NE(it, next);
    EXPECT_EQ(expectedOutputs, std::vector(outputs.begin(), outputs.end()));
    std::vector<SNLBitTerm*> actual;
    for (auto* term : SNLDesignModeling::getCombinatorialOutputs(instance->getInstTerm(bit))) {
      actual.push_back(term->getBitTerm());
    }
    EXPECT_EQ(expectedOutputs, actual);
  }
  for (auto* bit : output->getBits()) {
    auto inputs = SNLDesignModeling::getCombinatorialInputs(bit);
    EXPECT_EQ(expectedInputs, std::vector(inputs.begin(), inputs.end()));
    EXPECT_EQ(32, SNLDesignModeling::getCombinatorialInputs(instance->getInstTerm(bit)).size());
  }
  auto* partial = SNLInstance::create(top, model, NLName("partial"));
  SNLInstParameter::create(partial, parameter, "PART");
  EXPECT_EQ(odd.size(), SNLDesignModeling::getCombinatorialOutputs(partial->getInstTerm(input->getBit(0))).size());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(partial->getInstTerm(output->getBit(0))).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(unused).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(output->getBit(0)).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(input->getBit(0)).empty());
  // Reject duplicates within and across grouped/sparse declarations.
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs(inputs, odd), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs(inputs, {output->getBit(0), output->getBit(2), output->getBit(4)}), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({input->getBit(0)}, {output->getBit(1)}), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({unused, unused}, odd), NLException);
  auto duplicateOutputs = odd;
  duplicateOutputs.push_back(odd.front());
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs(inputs, duplicateOutputs), NLException);
}

TEST_F(SNLDesignModelingTest0, WideCombinatorialGroupCanBeQueriedWithoutExpansion) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive);
  auto* input = SNLBusTerm::create(model, SNLTerm::Direction::Input, 8191, 0);
  auto* output = SNLBusTerm::create(model, SNLTerm::Direction::Output, 16383, 0);
  SNLDesignModeling::addCombinatorialArcs(
      {input->getBits().begin(), input->getBits().end()},
      {output->getBits().begin(), output->getBits().end()});
  for (int bit : {0, 4095, 8191}) {
    auto outputs = SNLDesignModeling::getCombinatorialOutputs(input->getBit(bit));
    EXPECT_EQ(16384, outputs.size());
    EXPECT_EQ(16384, std::distance(outputs.begin(), outputs.end()));
  }
  EXPECT_EQ(8192, SNLDesignModeling::getCombinatorialInputs(output->getBit(0)).size());
}

TEST_F(SNLDesignModelingTest0, testCombinatorial) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto lut = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("LUT"));
  auto luti0 = SNLScalarTerm::create(lut, SNLTerm::Direction::Input, NLName("I0"));
  auto luti1 = SNLScalarTerm::create(lut, SNLTerm::Direction::Input, NLName("I1"));
  auto luti2 = SNLScalarTerm::create(lut, SNLTerm::Direction::Input, NLName("I2"));
  auto luti3 = SNLScalarTerm::create(lut, SNLTerm::Direction::Input, NLName("I3"));
  auto luto = SNLScalarTerm::create(lut, SNLTerm::Direction::Output, NLName("O"));
  EXPECT_FALSE(SNLDesignModeling::hasModeling(lut));
  SNLDesignModeling::addCombinatorialArcs({luti0, luti1, luti2, luti3}, {luto});
  EXPECT_TRUE(SNLDesignModeling::hasModeling(lut));
  EXPECT_FALSE(SNLDesignModeling::isSequential(lut));
  auto lutIns0 = SNLInstance::create(top, lut, NLName("ins0"));
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(luto).empty());
  ASSERT_EQ(4, SNLDesignModeling::getCombinatorialInputs(luto).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialInputs(luto).begin(),
      SNLDesignModeling::getCombinatorialInputs(luto).end()),
    ElementsAre(luti0, luti1, luti2, luti3));
  //lutIns0/luto
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(lutIns0->getInstTerm(luto)).empty());
  ASSERT_EQ(4, SNLDesignModeling::getCombinatorialInputs(lutIns0->getInstTerm(luto)).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialInputs(lutIns0->getInstTerm(luto)).begin(),
      SNLDesignModeling::getCombinatorialInputs(lutIns0->getInstTerm(luto)).end()),
    ElementsAre(
      lutIns0->getInstTerm(luti0),
      lutIns0->getInstTerm(luti1),
      lutIns0->getInstTerm(luti2),
      lutIns0->getInstTerm(luti3)));
  
  //luti0
  ASSERT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(luti0).size());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(luti0).empty());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialOutputs(luti0).begin(),
      SNLDesignModeling::getCombinatorialOutputs(luti0).end()),
    ElementsAre(luto));
  //lutIns0/luti0
  ASSERT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(lutIns0->getInstTerm(luti0)).size());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(lutIns0->getInstTerm(luti0)).empty());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialOutputs(lutIns0->getInstTerm(luti0)).begin(),
      SNLDesignModeling::getCombinatorialOutputs(lutIns0->getInstTerm(luti0)).end()),
    ElementsAre(lutIns0->getInstTerm(luto)));

  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(luti1).empty());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialOutputs(luti1).begin(),
      SNLDesignModeling::getCombinatorialOutputs(luti1).end()),
    ElementsAre(luto));
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(luti2).empty());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialOutputs(luti2).begin(),
      SNLDesignModeling::getCombinatorialOutputs(luti2).end()),
    ElementsAre(luto));
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialInputs(luti3).empty());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getCombinatorialOutputs(luti3).begin(),
      SNLDesignModeling::getCombinatorialOutputs(luti3).end()),
    ElementsAre(luto));
}

TEST_F(SNLDesignModelingTest0, testSequential) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto reg = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("REG"));
  auto regD = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("D"));
  auto regQ = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("Q"));
  auto regC = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("C"));

  EXPECT_FALSE(SNLDesignModeling::hasModeling(reg));
  SNLDesignModeling::addInputsToClockArcs({regD}, regC);
  SNLDesignModeling::addClockToOutputsArcs(regC, {regQ});
  EXPECT_TRUE(SNLDesignModeling::hasModeling(reg));
  EXPECT_TRUE(SNLDesignModeling::isSequential(reg));

  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regD).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regQ).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regC).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(regC).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(regD).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(regC).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(regQ).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedInputs(regQ).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedInputs(regD).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedOutputs(regQ).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedOutputs(regD).empty());

  EXPECT_EQ(1, SNLDesignModeling::getClockRelatedInputs(regC).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getClockRelatedInputs(regC).begin(),
      SNLDesignModeling::getClockRelatedInputs(regC).end()),
    ElementsAre(regD));
  EXPECT_EQ(1, SNLDesignModeling::getClockRelatedOutputs(regC).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getClockRelatedOutputs(regC).begin(),
      SNLDesignModeling::getClockRelatedOutputs(regC).end()),
    ElementsAre(regQ));
  EXPECT_EQ(1, SNLDesignModeling::getInputRelatedClocks(regD).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getInputRelatedClocks(regD).begin(),
      SNLDesignModeling::getInputRelatedClocks(regD).end()),
    ElementsAre(regC));
  EXPECT_EQ(1, SNLDesignModeling::getOutputRelatedClocks(regQ).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getOutputRelatedClocks(regQ).begin(),
      SNLDesignModeling::getOutputRelatedClocks(regQ).end()),
    ElementsAre(regC));

  auto regIns = SNLInstance::create(top, reg, NLName("regIns"));
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regIns->getInstTerm(regD)).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regIns->getInstTerm(regQ)).empty());
  EXPECT_TRUE(SNLDesignModeling::getCombinatorialOutputs(regIns->getInstTerm(regC)).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(regIns->getInstTerm(regC)).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(regIns->getInstTerm(regD)).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(regIns->getInstTerm(regC)).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(regIns->getInstTerm(regQ)).empty());

  EXPECT_EQ(1, SNLDesignModeling::getClockRelatedInputs(regIns->getInstTerm(regC)).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getClockRelatedInputs(regIns->getInstTerm(regC)).begin(),
      SNLDesignModeling::getClockRelatedInputs(regIns->getInstTerm(regC)).end()),
    ElementsAre(regIns->getInstTerm(regD)));
  EXPECT_EQ(1, SNLDesignModeling::getClockRelatedOutputs(regIns->getInstTerm(regC)).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getClockRelatedOutputs(regIns->getInstTerm(regC)).begin(),
      SNLDesignModeling::getClockRelatedOutputs(regIns->getInstTerm(regC)).end()),
    ElementsAre(regIns->getInstTerm(regQ)));
  EXPECT_EQ(1, SNLDesignModeling::getInputRelatedClocks(regIns->getInstTerm(regD)).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getInputRelatedClocks(regIns->getInstTerm(regD)).begin(),
      SNLDesignModeling::getInputRelatedClocks(regIns->getInstTerm(regD)).end()),
    ElementsAre(regIns->getInstTerm(regC)));
  EXPECT_EQ(1, SNLDesignModeling::getOutputRelatedClocks(regIns->getInstTerm(regQ)).size());
  EXPECT_THAT(
    std::vector(
      SNLDesignModeling::getOutputRelatedClocks(regIns->getInstTerm(regQ)).begin(),
      SNLDesignModeling::getOutputRelatedClocks(regIns->getInstTerm(regQ)).end()),
    ElementsAre(regIns->getInstTerm(regC)));
}

TEST_F(SNLDesignModelingTest0, testExplicitTermRolesAndSafeDefaults) {
  using Role = SNLDesignModeling::SNLTermRole;
  using Level = SNLDesignModeling::SNLActiveLevel;
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* designs = NLLibrary::create(db);
  auto* top = SNLDesign::create(designs, NLName("top"));
  auto* reg = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("REG"));
  auto* clock = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("CLK"));
  auto* data = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("DIN"));
  auto* reset = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("RESET_B"));
  auto* set = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("SET"));
  auto* syncReset = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("SYNC_RESET"));
  auto* syncSet = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("SYNC_SET_B"));
  auto* output = SNLScalarTerm::create(reg, SNLTerm::Direction::Output, NLName("DOUT"));
  auto* other = SNLScalarTerm::create(reg, SNLTerm::Direction::Input, NLName("UNMODELED"));

  SNLDesignModeling::setTermRole(clock, Role::Clock);
  SNLDesignModeling::setTermRole(data, Role::DataInput);
  SNLDesignModeling::setTermRole(reset, Role::AsyncReset, Level::Low);
  SNLDesignModeling::setTermRole(set, Role::AsyncSet, Level::High);
  SNLDesignModeling::setTermRole(syncReset, Role::SyncReset, Level::High);
  SNLDesignModeling::setTermRole(syncSet, Role::SyncSet, Level::Low);
  SNLDesignModeling::setTermRole(output, Role::DataOutput);

  EXPECT_TRUE(SNLDesignModeling::isClock(clock));
  EXPECT_TRUE(SNLDesignModeling::isDataInput(data));
  EXPECT_TRUE(SNLDesignModeling::isAsyncReset(reset));
  EXPECT_TRUE(SNLDesignModeling::isAsyncSet(set));
  EXPECT_TRUE(SNLDesignModeling::isSyncReset(syncReset));
  EXPECT_TRUE(SNLDesignModeling::isSyncSet(syncSet));
  EXPECT_TRUE(SNLDesignModeling::isReset(reset));
  EXPECT_TRUE(SNLDesignModeling::isReset(syncReset));
  EXPECT_EQ(Level::Low, SNLDesignModeling::getResetActiveLevel(reset));
  EXPECT_EQ(Level::High, SNLDesignModeling::getResetActiveLevel(set));
  EXPECT_EQ(Level::High, SNLDesignModeling::getResetActiveLevel(syncReset));
  EXPECT_EQ(Level::Low, SNLDesignModeling::getResetActiveLevel(syncSet));
  EXPECT_TRUE(SNLDesignModeling::isDataOutput(output));
  EXPECT_EQ(Role::Other, SNLDesignModeling::getTermRole(other));
  EXPECT_EQ(Level::NA, SNLDesignModeling::getResetActiveLevel(other));

  EXPECT_THAT(std::vector(SNLDesignModeling::getClockTerms(reg).begin(),
                          SNLDesignModeling::getClockTerms(reg).end()),
              ElementsAre(clock));
  EXPECT_THAT(std::vector(SNLDesignModeling::getAsyncResetTerms(reg).begin(),
                          SNLDesignModeling::getAsyncResetTerms(reg).end()),
              ElementsAre(reset));
  EXPECT_THAT(std::vector(SNLDesignModeling::getAsyncSetTerms(reg).begin(),
                          SNLDesignModeling::getAsyncSetTerms(reg).end()),
              ElementsAre(set));
  EXPECT_THAT(std::vector(SNLDesignModeling::getSyncResetTerms(reg).begin(),
                          SNLDesignModeling::getSyncResetTerms(reg).end()),
              ElementsAre(syncReset));
  EXPECT_THAT(std::vector(SNLDesignModeling::getSyncSetTerms(reg).begin(),
                          SNLDesignModeling::getSyncSetTerms(reg).end()),
              ElementsAre(syncSet));
  EXPECT_THAT(std::vector(SNLDesignModeling::getDataInputTerms(reg).begin(),
                          SNLDesignModeling::getDataInputTerms(reg).end()),
              ElementsAre(data));
  EXPECT_THAT(std::vector(SNLDesignModeling::getOutputTerms(reg).begin(),
                          SNLDesignModeling::getOutputTerms(reg).end()),
              ElementsAre(output));

  auto* instance = SNLInstance::create(top, reg, NLName("reg"));
  EXPECT_TRUE(SNLDesignModeling::isClock(instance->getInstTerm(clock)));
  EXPECT_TRUE(SNLDesignModeling::isAsyncReset(instance->getInstTerm(reset)));
  EXPECT_TRUE(SNLDesignModeling::isAsyncSet(instance->getInstTerm(set)));
  EXPECT_TRUE(SNLDesignModeling::isSyncReset(instance->getInstTerm(syncReset)));
  EXPECT_TRUE(SNLDesignModeling::isSyncSet(instance->getInstTerm(syncSet)));
  EXPECT_TRUE(SNLDesignModeling::isReset(instance->getInstTerm(reset)));
  EXPECT_TRUE(SNLDesignModeling::isReset(instance->getInstTerm(syncReset)));
  EXPECT_TRUE(SNLDesignModeling::isDataInput(instance->getInstTerm(data)));
  EXPECT_TRUE(SNLDesignModeling::isDataOutput(instance->getInstTerm(output)));
  EXPECT_EQ(Level::Low,
            SNLDesignModeling::getResetActiveLevel(instance->getInstTerm(reset)));

  auto* gate = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("GATE"));
  auto* gateInput = SNLScalarTerm::create(gate, SNLTerm::Direction::Input, NLName("A"));
  EXPECT_EQ(Role::Other, SNLDesignModeling::getTermRole(gateInput));
  EXPECT_TRUE(SNLDesignModeling::getClockTerms(gate).empty());
  EXPECT_TRUE(SNLDesignModeling::getAsyncResetTerms(gate).empty());
  EXPECT_TRUE(SNLDesignModeling::getSyncResetTerms(gate).empty());
  EXPECT_TRUE(SNLDesignModeling::getSyncSetTerms(gate).empty());
  EXPECT_TRUE(SNLDesignModeling::getDataInputTerms(gate).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputTerms(gate).empty());
}

TEST_F(SNLDesignModelingTest0, testReadOnlyMemoryInterfaceIsCombinatorial) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive, NLName("lookup"));
  auto* address = SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("A"));
  auto* data = SNLScalarTerm::create(model, SNLTerm::Direction::Output, NLName("Y"));
  SNLDesignModeling::MemoryInterface memory;
  memory.width = 1; memory.depth = 2; memory.abits = 1;
  memory.readPorts.push_back({{address}, {data}, {}});
  ASSERT_TRUE(memory.isValid());
  SNLDesignModeling::setMemoryInterface(model, memory);
  EXPECT_TRUE(SNLDesignModeling::hasMemoryInterface(model));
  EXPECT_FALSE(SNLDesignModeling::isSequential(model));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryReadAddress, SNLDesignModeling::getTermRole(address));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryReadData, SNLDesignModeling::getTermRole(data));
}

TEST_F(SNLDesignModelingTest0, testManualMemoryInterfaceSurvivesOnInstances) {
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto mem = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("MEM1P"));

  auto clk = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("CLK"));
  auto ce = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("CE"));
  auto we = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WE"));
  auto addr = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("ADDR"));
  auto wdata = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("WDATA"));
  auto wmask = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("WMASK"));
  auto rdata = SNLBusTerm::create(mem, SNLTerm::Direction::Output, 3, 0, NLName("RDATA"));

  SNLDesignModeling::BitTerms readDataBits;
  SNLDesignModeling::BitTerms updateInputs;
  for (int bit = 0; bit <= 3; ++bit) {
    readDataBits.push_back(static_cast<SNLBitTerm*>(rdata->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(wdata->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(wmask->getBit(bit)));
    if (bit <= 1) {
      updateInputs.push_back(static_cast<SNLBitTerm*>(addr->getBit(bit)));
    }
  }
  updateInputs.push_back(ce);
  updateInputs.push_back(we);

  SNLDesignModeling::addClockToOutputsArcs(clk, readDataBits);
  SNLDesignModeling::addInputsToClockArcs(updateInputs, clk);

  SNLDesignModeling::MemoryInterface interface;
  interface.width = 4;
  interface.depth = 4;
  interface.abits = 2;
  interface.clock = clk;
  SNLDesignModeling::MemoryReadPort readPort;
  readPort.address.push_back(static_cast<SNLBitTerm*>(addr->getBit(0)));
  readPort.address.push_back(static_cast<SNLBitTerm*>(addr->getBit(1)));
  readPort.data.push_back(static_cast<SNLBitTerm*>(rdata->getBit(0)));
  readPort.data.push_back(static_cast<SNLBitTerm*>(rdata->getBit(1)));
  readPort.data.push_back(static_cast<SNLBitTerm*>(rdata->getBit(2)));
  readPort.data.push_back(static_cast<SNLBitTerm*>(rdata->getBit(3)));
  interface.readPorts.push_back(readPort);

  SNLDesignModeling::MemoryWritePort writePort;
  writePort.address.push_back(static_cast<SNLBitTerm*>(addr->getBit(0)));
  writePort.address.push_back(static_cast<SNLBitTerm*>(addr->getBit(1)));
  writePort.data.push_back(static_cast<SNLBitTerm*>(wdata->getBit(0)));
  writePort.data.push_back(static_cast<SNLBitTerm*>(wdata->getBit(1)));
  writePort.data.push_back(static_cast<SNLBitTerm*>(wdata->getBit(2)));
  writePort.data.push_back(static_cast<SNLBitTerm*>(wdata->getBit(3)));
  writePort.mask.push_back(static_cast<SNLBitTerm*>(wmask->getBit(0)));
  writePort.mask.push_back(static_cast<SNLBitTerm*>(wmask->getBit(1)));
  writePort.mask.push_back(static_cast<SNLBitTerm*>(wmask->getBit(2)));
  writePort.mask.push_back(static_cast<SNLBitTerm*>(wmask->getBit(3)));
  writePort.enables.push_back(ce);
  writePort.enables.push_back(we);
  interface.writePorts.push_back(writePort);
  SNLDesignModeling::setMemoryInterface(mem, interface);

  EXPECT_TRUE(SNLDesignModeling::hasMemoryInterface(mem));
  const auto modelInterface = SNLDesignModeling::getMemoryInterface(mem);
  EXPECT_EQ(4u, modelInterface.width);
  EXPECT_EQ(4u, modelInterface.depth);
  EXPECT_EQ(2u, modelInterface.abits);

  auto inst = SNLInstance::create(top, mem, NLName("mem0"));
  // Guard the connected-instance path: once a memory interface is projected to
  // a concrete instance, fully wired ports must remain visible.
  auto* clkNet = SNLScalarNet::create(top, NLName("clk"));
  auto* ceNet = SNLScalarNet::create(top, NLName("ce"));
  auto* weNet = SNLScalarNet::create(top, NLName("we"));
  inst->getInstTerm(clk)->setNet(clkNet);
  inst->getInstTerm(ce)->setNet(ceNet);
  inst->getInstTerm(we)->setNet(weNet);
  for (int bit = 0; bit <= 1; ++bit) {
    auto* addrNet =
        SNLScalarNet::create(top, NLName("addr_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(addr->getBit(bit)))->setNet(addrNet);
  }
  for (int bit = 0; bit <= 3; ++bit) {
    auto* wdataNet =
        SNLScalarNet::create(top, NLName("wdata_" + std::to_string(bit)));
    auto* wmaskNet =
        SNLScalarNet::create(top, NLName("wmask_" + std::to_string(bit)));
    auto* rdataNet =
        SNLScalarNet::create(top, NLName("rdata_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(wdata->getBit(bit)))->setNet(wdataNet);
    inst->getInstTerm(static_cast<SNLBitTerm*>(wmask->getBit(bit)))->setNet(wmaskNet);
    inst->getInstTerm(static_cast<SNLBitTerm*>(rdata->getBit(bit)))->setNet(rdataNet);
  }
  EXPECT_TRUE(SNLDesignModeling::hasMemoryInterface(inst->getModel()));
  const auto instInterface = SNLDesignModeling::getMemoryInterface(inst);
  EXPECT_EQ(1u, instInterface.readPorts.size());
  EXPECT_EQ(1u, instInterface.writePorts.size());
  EXPECT_EQ(4u, instInterface.readPorts.front().data.size());
  EXPECT_EQ(4u, instInterface.writePorts.front().mask.size());
  EXPECT_EQ(2u, instInterface.writePorts.front().enables.size());

  for (int bit = 0; bit <= 3; ++bit) {
    auto* instReadBit =
        inst->getInstTerm(static_cast<SNLBitTerm*>(rdata->getBit(bit)));
    EXPECT_EQ(1, SNLDesignModeling::getOutputRelatedClocks(instReadBit).size());
    EXPECT_EQ(inst->getInstTerm(clk),
              *SNLDesignModeling::getOutputRelatedClocks(instReadBit).begin());
  }
}

TEST_F(SNLDesignModelingTest0,
       testMemoryInterfaceProvidesSequentialRelationsWithoutExplicitArcs) {
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto mem = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("MEM1P"));

  auto clk = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("CLK"));
  auto rst = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("RST"));
  auto we = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WE"));
  auto addr = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("ADDR"));
  auto wdata = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("WDATA"));
  auto wmask = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("WMASK"));
  auto wextra = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 0, 0, NLName("WEXTRA"));
  auto rdata = SNLBusTerm::create(mem, SNLTerm::Direction::Output, 1, 0, NLName("RDATA"));

  auto* addr0 = static_cast<SNLBitTerm*>(addr->getBit(0));
  auto* addr1 = static_cast<SNLBitTerm*>(addr->getBit(1));
  auto* wdata0 = static_cast<SNLBitTerm*>(wdata->getBit(0));
  auto* wdata1 = static_cast<SNLBitTerm*>(wdata->getBit(1));
  auto* wmask0 = static_cast<SNLBitTerm*>(wmask->getBit(0));
  auto* wmask1 = static_cast<SNLBitTerm*>(wmask->getBit(1));
  auto* wextra0 = static_cast<SNLBitTerm*>(wextra->getBit(0));
  auto* rdata0 = static_cast<SNLBitTerm*>(rdata->getBit(0));
  auto* rdata1 = static_cast<SNLBitTerm*>(rdata->getBit(1));

  SNLDesignModeling::MemoryInterface interface;
  interface.width = 2;
  interface.depth = 4;
  interface.abits = 2;
  interface.resetMode = SNLDesignModeling::MemoryResetMode::AsyncHigh;
  interface.clock = clk;
  interface.reset = rst;
  interface.readPorts.push_back(
      {.address = {addr0, addr1}, .data = {rdata0, rdata1}, .enables = {we}});
  interface.writePorts.push_back(
      {.address = {addr0, addr1},
       .data = {wdata0, wdata1},
       .mask = {wmask0, wmask1},
       .enables = {we},
       .extraWriteInputs = {{wextra0}}});
  SNLDesignModeling::setMemoryInterface(mem, interface);

  // The memory interface itself is enough to describe the sequential timing
  // surface. SEC relies on these generic relations so memory read data is a
  // state output and write/read controls are next-state dependencies without
  // hardcoded primitive pin names.
  EXPECT_TRUE(SNLDesignModeling::hasModeling(mem));
  EXPECT_TRUE(SNLDesignModeling::isSequential(mem));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::Clock,
            SNLDesignModeling::getTermRole(clk));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::AsyncReset,
            SNLDesignModeling::getTermRole(rst));
  EXPECT_EQ(SNLDesignModeling::SNLActiveLevel::High,
            SNLDesignModeling::getResetActiveLevel(rst));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryReadAddress,
            SNLDesignModeling::getTermRole(addr0));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryReadData,
            SNLDesignModeling::getTermRole(rdata0));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryWriteData,
            SNLDesignModeling::getTermRole(wdata0));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::MemoryWriteEnable,
            SNLDesignModeling::getTermRole(wmask0));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::Enable,
            SNLDesignModeling::getTermRole(we));
  EXPECT_EQ(SNLDesignModeling::SNLTermRole::Other,
            SNLDesignModeling::getTermRole(wextra0));
  EXPECT_TRUE(SNLDesignModeling::isClock(clk));
  EXPECT_TRUE(SNLDesignModeling::isAsyncReset(rst));
  EXPECT_TRUE(SNLDesignModeling::isReset(rst));
  EXPECT_TRUE(SNLDesignModeling::isEnable(we));
  EXPECT_TRUE(SNLDesignModeling::isDataInput(wdata1));
  EXPECT_TRUE(SNLDesignModeling::isDataOutput(rdata1));
  EXPECT_THAT(std::vector(SNLDesignModeling::getClockTerms(mem).begin(),
                          SNLDesignModeling::getClockTerms(mem).end()),
              ElementsAre(clk));
  EXPECT_THAT(std::vector(SNLDesignModeling::getAsyncResetTerms(mem).begin(),
                          SNLDesignModeling::getAsyncResetTerms(mem).end()),
              ElementsAre(rst));
  EXPECT_THAT(std::vector(SNLDesignModeling::getDataInputTerms(mem).begin(),
                          SNLDesignModeling::getDataInputTerms(mem).end()),
              UnorderedElementsAre(wdata0, wdata1));
  EXPECT_THAT(std::vector(SNLDesignModeling::getOutputTerms(mem).begin(),
                          SNLDesignModeling::getOutputTerms(mem).end()),
              UnorderedElementsAre(rdata0, rdata1));
  EXPECT_THAT(
      std::vector(SNLDesignModeling::getClockRelatedOutputs(clk).begin(),
                  SNLDesignModeling::getClockRelatedOutputs(clk).end()),
      UnorderedElementsAre(rdata0, rdata1));
  EXPECT_THAT(
      std::vector(SNLDesignModeling::getClockRelatedInputs(clk).begin(),
                  SNLDesignModeling::getClockRelatedInputs(clk).end()),
      UnorderedElementsAre(
          rst, we, addr0, addr1, wdata0, wdata1, wmask0, wmask1, wextra0));
  EXPECT_THAT(
      std::vector(SNLDesignModeling::getOutputRelatedClocks(rdata0).begin(),
                  SNLDesignModeling::getOutputRelatedClocks(rdata0).end()),
      ElementsAre(clk));
  EXPECT_THAT(
      std::vector(SNLDesignModeling::getInputRelatedClocks(wdata1).begin(),
                  SNLDesignModeling::getInputRelatedClocks(wdata1).end()),
      ElementsAre(clk));
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedInputs(wdata0).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedOutputs(wdata0).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(rdata0).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(wdata0).empty());

  auto inst = SNLInstance::create(top, mem, NLName("mem0"));
  size_t netIndex = 0;
  for (auto* term : std::vector<SNLBitTerm*>{
           clk, rst, we, addr0, addr1, wdata0, wdata1, wmask0, wmask1, rdata0,
           wextra0, rdata1}) {
    auto* net = SNLScalarNet::create(
        top, NLName(std::string("n") + std::to_string(netIndex++)));
    inst->getInstTerm(term)->setNet(net);
  }

  EXPECT_THAT(
      std::vector(
          SNLDesignModeling::getClockRelatedOutputs(inst->getInstTerm(clk)).begin(),
          SNLDesignModeling::getClockRelatedOutputs(inst->getInstTerm(clk)).end()),
      UnorderedElementsAre(inst->getInstTerm(rdata0), inst->getInstTerm(rdata1)));
  EXPECT_THAT(
      std::vector(
          SNLDesignModeling::getClockRelatedInputs(inst->getInstTerm(clk)).begin(),
          SNLDesignModeling::getClockRelatedInputs(inst->getInstTerm(clk)).end()),
      UnorderedElementsAre(
          inst->getInstTerm(rst), inst->getInstTerm(we),
          inst->getInstTerm(addr0), inst->getInstTerm(addr1),
          inst->getInstTerm(wdata0), inst->getInstTerm(wdata1),
          inst->getInstTerm(wmask0), inst->getInstTerm(wmask1),
          inst->getInstTerm(wextra0)));
  EXPECT_TRUE(
      SNLDesignModeling::getClockRelatedInputs(inst->getInstTerm(wdata0)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getClockRelatedOutputs(inst->getInstTerm(wdata0)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(rdata0)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getOutputRelatedClocks(inst->getInstTerm(wdata0)).empty());
  EXPECT_THAT(
      std::vector(
          SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(wmask0)).begin(),
          SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(wmask0)).end()),
      ElementsAre(inst->getInstTerm(clk)));
  EXPECT_THAT(
      std::vector(
          SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(wextra0)).begin(),
          SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(wextra0)).end()),
      ElementsAre(inst->getInstTerm(clk)));
  EXPECT_THAT(
      std::vector(
          SNLDesignModeling::getOutputRelatedClocks(inst->getInstTerm(rdata1)).begin(),
          SNLDesignModeling::getOutputRelatedClocks(inst->getInstTerm(rdata1)).end()),
      ElementsAre(inst->getInstTerm(clk)));
  EXPECT_TRUE(SNLDesignModeling::isClock(inst->getInstTerm(clk)));
  EXPECT_TRUE(SNLDesignModeling::isAsyncReset(inst->getInstTerm(rst)));
  EXPECT_TRUE(SNLDesignModeling::isReset(inst->getInstTerm(rst)));
  EXPECT_TRUE(SNLDesignModeling::isEnable(inst->getInstTerm(we)));
  EXPECT_TRUE(SNLDesignModeling::isDataInput(inst->getInstTerm(wdata0)));
  EXPECT_TRUE(SNLDesignModeling::isDataOutput(inst->getInstTerm(rdata0)));

  using Mode = SNLDesignModeling::MemoryResetMode;
  using Role = SNLDesignModeling::SNLTermRole;
  using Level = SNLDesignModeling::SNLActiveLevel;
  struct ResetCase { Mode mode; Role role; Level level; };
  for (const auto& resetCase : {
           ResetCase{Mode::None, Role::Other, Level::NA},
           ResetCase{Mode::AsyncLow, Role::AsyncReset, Level::Low},
           ResetCase{Mode::AsyncHigh, Role::AsyncReset, Level::High},
           ResetCase{Mode::SyncLow, Role::SyncReset, Level::Low},
           ResetCase{Mode::SyncHigh, Role::SyncReset, Level::High}}) {
    SCOPED_TRACE(static_cast<int>(resetCase.mode));
    interface.resetMode = resetCase.mode;
    SNLDesignModeling::setMemoryInterface(mem, interface);
    EXPECT_EQ(resetCase.role, SNLDesignModeling::getTermRole(rst));
    EXPECT_EQ(resetCase.level, SNLDesignModeling::getResetActiveLevel(rst));
    EXPECT_EQ(resetCase.role, SNLDesignModeling::getTermRole(inst->getInstTerm(rst)));
    EXPECT_EQ(resetCase.level,
              SNLDesignModeling::getResetActiveLevel(inst->getInstTerm(rst)));
    EXPECT_EQ(resetCase.role != Role::Other, SNLDesignModeling::isReset(rst));
    EXPECT_EQ(resetCase.role == Role::SyncReset, SNLDesignModeling::isSyncReset(rst));
  }

  auto plain = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("PLAIN"));
  auto plainIn = SNLScalarTerm::create(
      plain, SNLTerm::Direction::Input, NLName("I"));
  auto plainOut = SNLScalarTerm::create(
      plain, SNLTerm::Direction::Output, NLName("O"));
  auto plainInst = SNLInstance::create(top, plain, NLName("plain0"));
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedInputs(plainIn).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedOutputs(plainIn).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(plainIn).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(plainOut).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getClockRelatedInputs(plainInst->getInstTerm(plainIn)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getClockRelatedOutputs(plainInst->getInstTerm(plainIn)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getInputRelatedClocks(plainInst->getInstTerm(plainIn)).empty());
  EXPECT_TRUE(
      SNLDesignModeling::getOutputRelatedClocks(plainInst->getInstTerm(plainOut)).empty());
}

TEST_F(SNLDesignModelingTest0,
       testInstanceMemoryInterfaceDropsDisconnectedPorts) {
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto mem = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("MEM2W"));

  auto clk = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("CLK"));
  auto rst = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("RST"));
  auto raddr = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("RADDR"));
  auto rdata = SNLBusTerm::create(mem, SNLTerm::Direction::Output, 3, 0, NLName("RDATA"));
  auto w0addr = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("W0_ADDR"));
  auto w0data = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("W0_DATA"));
  auto w0mask = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("W0_MASK"));
  auto we0 = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WE0"));
  auto w1addr = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 1, 0, NLName("W1_ADDR"));
  auto w1data = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("W1_DATA"));
  auto w1mask = SNLBusTerm::create(mem, SNLTerm::Direction::Input, 3, 0, NLName("W1_MASK"));
  auto we1 = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WE1"));
  auto w1extra = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("W1_EXTRA"));

  SNLDesignModeling::BitTerms readDataBits;
  SNLDesignModeling::BitTerms updateInputs;
  for (int bit = 0; bit <= 3; ++bit) {
    readDataBits.push_back(static_cast<SNLBitTerm*>(rdata->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(w0data->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(w0mask->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(w1data->getBit(bit)));
    updateInputs.push_back(static_cast<SNLBitTerm*>(w1mask->getBit(bit)));
    if (bit <= 1) {
      updateInputs.push_back(static_cast<SNLBitTerm*>(raddr->getBit(bit)));
      updateInputs.push_back(static_cast<SNLBitTerm*>(w0addr->getBit(bit)));
      updateInputs.push_back(static_cast<SNLBitTerm*>(w1addr->getBit(bit)));
    }
  }
  updateInputs.push_back(we0);
  updateInputs.push_back(we1);

  SNLDesignModeling::addClockToOutputsArcs(clk, readDataBits);
  SNLDesignModeling::addInputsToClockArcs(updateInputs, clk);

  SNLDesignModeling::MemoryInterface interface;
  interface.width = 4;
  interface.depth = 4;
  interface.abits = 2;
  interface.clock = clk;
  interface.reset = rst;
  interface.readPorts.push_back(
      {.address = {static_cast<SNLBitTerm*>(raddr->getBit(0)),
                   static_cast<SNLBitTerm*>(raddr->getBit(1))},
       .data = {static_cast<SNLBitTerm*>(rdata->getBit(0)),
                static_cast<SNLBitTerm*>(rdata->getBit(1)),
                static_cast<SNLBitTerm*>(rdata->getBit(2)),
                static_cast<SNLBitTerm*>(rdata->getBit(3))}});
  interface.writePorts.push_back(
      {.address = {static_cast<SNLBitTerm*>(w0addr->getBit(0)),
                   static_cast<SNLBitTerm*>(w0addr->getBit(1))},
       .data = {static_cast<SNLBitTerm*>(w0data->getBit(0)),
                static_cast<SNLBitTerm*>(w0data->getBit(1)),
                static_cast<SNLBitTerm*>(w0data->getBit(2)),
                static_cast<SNLBitTerm*>(w0data->getBit(3))},
       .mask = {static_cast<SNLBitTerm*>(w0mask->getBit(0)),
                static_cast<SNLBitTerm*>(w0mask->getBit(1)),
                static_cast<SNLBitTerm*>(w0mask->getBit(2)),
                static_cast<SNLBitTerm*>(w0mask->getBit(3))},
       .enables = {we0}});
  interface.writePorts.push_back(
      {.address = {static_cast<SNLBitTerm*>(w1addr->getBit(0)),
                   static_cast<SNLBitTerm*>(w1addr->getBit(1))},
       .data = {static_cast<SNLBitTerm*>(w1data->getBit(0)),
                static_cast<SNLBitTerm*>(w1data->getBit(1)),
                static_cast<SNLBitTerm*>(w1data->getBit(2)),
                static_cast<SNLBitTerm*>(w1data->getBit(3))},
       .mask = {static_cast<SNLBitTerm*>(w1mask->getBit(0)),
                static_cast<SNLBitTerm*>(w1mask->getBit(1)),
                static_cast<SNLBitTerm*>(w1mask->getBit(2)),
                static_cast<SNLBitTerm*>(w1mask->getBit(3))},
       .enables = {we1},
       .extraWriteInputs = {{w1extra}}});
  SNLDesignModeling::setMemoryInterface(mem, interface);

  auto inst = SNLInstance::create(top, mem, NLName("mem0"));
  const auto disconnectedInterface = SNLDesignModeling::getMemoryInterface(inst);
  EXPECT_EQ(nullptr, disconnectedInterface.clock);
  EXPECT_EQ(nullptr, disconnectedInterface.reset);
  EXPECT_TRUE(disconnectedInterface.readPorts.empty());
  EXPECT_TRUE(disconnectedInterface.writePorts.empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedInputs(inst->getInstTerm(clk)).empty());
  EXPECT_TRUE(SNLDesignModeling::getClockRelatedOutputs(inst->getInstTerm(clk)).empty());
  EXPECT_TRUE(SNLDesignModeling::getInputRelatedClocks(inst->getInstTerm(we0)).empty());
  EXPECT_TRUE(SNLDesignModeling::getOutputRelatedClocks(
      inst->getInstTerm(rdata->getBit(0))).empty());

  auto* clkNet = SNLScalarNet::create(top, NLName("clk"));
  inst->getInstTerm(clk)->setNet(clkNet);
  for (int bit = 0; bit <= 1; ++bit) {
    auto* net = SNLScalarNet::create(top, NLName("raddr_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(raddr->getBit(bit)))->setNet(net);
  }
  for (int bit = 0; bit <= 3; ++bit) {
    auto* net = SNLScalarNet::create(top, NLName("rdata_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(rdata->getBit(bit)))->setNet(net);
  }

  for (int bit = 0; bit <= 1; ++bit) {
    auto* net = SNLScalarNet::create(top, NLName("w0addr_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(w0addr->getBit(bit)))->setNet(net);
  }
  for (int bit = 0; bit <= 3; ++bit) {
    auto* dataNet =
        SNLScalarNet::create(top, NLName("w0data_" + std::to_string(bit)));
    auto* maskNet =
        SNLScalarNet::create(top, NLName("w0mask_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(w0data->getBit(bit)))->setNet(dataNet);
    inst->getInstTerm(static_cast<SNLBitTerm*>(w0mask->getBit(bit)))->setNet(maskNet);
  }
  auto* we0Net = SNLScalarNet::create(top, NLName("we0"));
  inst->getInstTerm(we0)->setNet(we0Net);
  for (int bit = 0; bit <= 1; ++bit) {
    auto* net = SNLScalarNet::create(top, NLName("w1addr_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(w1addr->getBit(bit)))->setNet(net);
  }
  for (int bit = 0; bit <= 3; ++bit) {
    auto* dataNet =
        SNLScalarNet::create(top, NLName("w1data_" + std::to_string(bit)));
    auto* maskNet =
        SNLScalarNet::create(top, NLName("w1mask_" + std::to_string(bit)));
    inst->getInstTerm(static_cast<SNLBitTerm*>(w1data->getBit(bit)))->setNet(dataNet);
    inst->getInstTerm(static_cast<SNLBitTerm*>(w1mask->getBit(bit)))->setNet(maskNet);
  }
  auto* we1Net = SNLScalarNet::create(top, NLName("we1"));
  inst->getInstTerm(we1)->setNet(we1Net);

  // Guard a real SEC regression: instance-level memory consumers should only
  // see connected ports, otherwise disconnected formal write ports become
  // fake no-driver dependencies downstream.
  const auto instInterface = SNLDesignModeling::getMemoryInterface(inst);
  ASSERT_EQ(1u, instInterface.readPorts.size());
  ASSERT_EQ(1u, instInterface.writePorts.size());
  EXPECT_EQ(1u, instInterface.writePorts.front().enables.size());
  EXPECT_EQ(we0, instInterface.writePorts.front().enables.front());
  EXPECT_THAT(
      std::vector(instInterface.writePorts.front().address.begin(),
                  instInterface.writePorts.front().address.end()),
      ElementsAre(static_cast<SNLBitTerm*>(w0addr->getBit(0)),
                  static_cast<SNLBitTerm*>(w0addr->getBit(1))));
}

TEST_F(SNLDesignModelingTest0, testMemoryInterfaceValidationErrors) {
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto mem = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("MEM1P"));
  auto other = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("OTHER"));

  auto clk = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("CLK"));
  auto addr = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("ADDR"));
  auto wdata = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WDATA"));
  auto we = SNLScalarTerm::create(mem, SNLTerm::Direction::Input, NLName("WE"));
  auto rdata = SNLScalarTerm::create(mem, SNLTerm::Direction::Output, NLName("RDATA"));
  auto otherTerm = SNLScalarTerm::create(other, SNLTerm::Direction::Input, NLName("OTHER"));

  auto makeInterface = [&]() {
    SNLDesignModeling::MemoryInterface interface;
    interface.width = 1;
    interface.depth = 2;
    interface.abits = 1;
    interface.clock = clk;
    interface.readPorts.push_back({.address = {addr}, .data = {rdata}});
    interface.writePorts.push_back(
        {.address = {addr}, .data = {wdata}, .enables = {we}});
    return interface;
  };

  EXPECT_THROW(
      SNLDesignModeling::setMemoryInterface(top, makeInterface()),
      NLException);
  EXPECT_THROW(
      SNLDesignModeling::setMemoryInterface(
          mem, SNLDesignModeling::MemoryInterface{}),
      NLException);

  auto invalidClock = makeInterface();
  invalidClock.clock = otherTerm;
  EXPECT_THROW(SNLDesignModeling::setMemoryInterface(mem, invalidClock), NLException);

  auto invalidWriteClock = makeInterface();
  invalidWriteClock.writePorts.front().clock = otherTerm;
  EXPECT_THROW(
      SNLDesignModeling::setMemoryInterface(mem, invalidWriteClock),
      NLException);
  EXPECT_FALSE(SNLDesignModeling::hasMemoryInterface(mem));

  auto invalidReset = makeInterface();
  invalidReset.reset = otherTerm;
  EXPECT_THROW(SNLDesignModeling::setMemoryInterface(mem, invalidReset), NLException);

  auto invalidReadAddress = makeInterface();
  invalidReadAddress.readPorts.front().address = {otherTerm};
  EXPECT_THROW(
      SNLDesignModeling::setMemoryInterface(mem, invalidReadAddress),
      NLException);

  auto invalidExtraWrite = makeInterface();
  invalidExtraWrite.writePorts.front().extraWriteInputs.push_back({otherTerm});
  EXPECT_THROW(
      SNLDesignModeling::setMemoryInterface(mem, invalidExtraWrite),
      NLException);

  EXPECT_THROW(
      SNLDesignModeling::getMemoryInterface(static_cast<const SNLDesign*>(nullptr)),
      NLException);
  EXPECT_FALSE(SNLDesignModeling::hasMemoryInterface(static_cast<const SNLDesign*>(nullptr)));
  EXPECT_THROW(SNLDesignModeling::getMemoryInterface(top), NLException);
  EXPECT_THROW(SNLDesignModeling::getMemoryInterface(static_cast<SNLInstance*>(nullptr)), NLException);
}

TEST_F(SNLDesignModelingTest0, testCombiWithParameter) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto gate = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("LUT"));
  auto mode = SNLParameter::create(gate, NLName("MODE"), SNLParameter::Type::String, "NORMAL");
  auto luti0 = SNLScalarTerm::create(gate, SNLTerm::Direction::Input, NLName("I0"));
  auto luti1 = SNLScalarTerm::create(gate, SNLTerm::Direction::Input, NLName("I1"));
  auto luto0 = SNLScalarTerm::create(gate, SNLTerm::Direction::Output, NLName("O0"));
  auto luto1 = SNLScalarTerm::create(gate, SNLTerm::Direction::Output, NLName("O1"));
  SNLDesignModeling::setParameter(gate, "MODE", "NORMAL");
  //no parameter arg so default mode
  SNLDesignModeling::addCombinatorialArcs({luti0}, {luto0});
  SNLDesignModeling::addCombinatorialArcs({luti1}, {luto1});
  SNLDesignModeling::addCombinatorialArcs("CROSS", {luti1}, {luto0});
  SNLDesignModeling::addCombinatorialArcs("CROSS", {luti0}, {luto1});
  EXPECT_TRUE(SNLDesignModeling::hasModeling(gate));

  //Default parameter
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(luti0).size());
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(luti1).size());
  EXPECT_EQ(luto0, *SNLDesignModeling::getCombinatorialOutputs(luti0).begin());
  EXPECT_EQ(luto1, *SNLDesignModeling::getCombinatorialOutputs(luti1).begin());

  //instance with no parameter => default parameter
  auto ins0 = SNLInstance::create(top, gate, NLName("ins0")); 
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(luti0)).size());
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(luti1)).size());
  EXPECT_EQ(ins0->getInstTerm(luto0), *SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(luti0)).begin());
  EXPECT_EQ(ins0->getInstTerm(luto1), *SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(luti1)).begin());

  //instance with default parameter value
  auto ins1 = SNLInstance::create(top, gate, NLName("ins1")); 
  SNLInstParameter::create(ins1, mode, "NORMAL");
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins1->getInstTerm(luti0)).size());
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins1->getInstTerm(luti1)).size());
  EXPECT_EQ(ins1->getInstTerm(luto0), *SNLDesignModeling::getCombinatorialOutputs(ins1->getInstTerm(luti0)).begin());
  EXPECT_EQ(ins1->getInstTerm(luto1), *SNLDesignModeling::getCombinatorialOutputs(ins1->getInstTerm(luti1)).begin());

  //instance with non default parameter value
  auto ins2 = SNLInstance::create(top, gate, NLName("ins2")); 
  SNLInstParameter::create(ins2, mode, "CROSS");
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins2->getInstTerm(luti0)).size());
  EXPECT_EQ(1, SNLDesignModeling::getCombinatorialOutputs(ins2->getInstTerm(luti1)).size());
  EXPECT_EQ(ins2->getInstTerm(luto1), *SNLDesignModeling::getCombinatorialOutputs(ins2->getInstTerm(luti0)).begin());
  EXPECT_EQ(ins2->getInstTerm(luto0), *SNLDesignModeling::getCombinatorialOutputs(ins2->getInstTerm(luti1)).begin());

  //Error for non existing parameter
  auto ins3 = SNLInstance::create(top, gate, NLName("ins3")); 
  SNLInstParameter::create(ins3, mode, "UNKNOWN");
  EXPECT_THROW(SNLDesignModeling::getCombinatorialOutputs(ins3->getInstTerm(luti0)), NLException);
}

TEST_F(SNLDesignModelingTest0, testErrors0) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto designs = NLLibrary::create(db);
  //not a primitive
  auto design = SNLDesign::create(designs, NLName("design"));
  auto designD = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("D"));
  auto designC = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("C"));
  EXPECT_THROW(SNLDesignModeling::addInputsToClockArcs({designD}, designC), NLException);
}

TEST_F(SNLDesignModelingTest0, testErrors1) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto designD = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("D"));
  auto designC = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("C"));
  auto designA = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("A"));
  auto designB = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("B"));
  EXPECT_THROW(SNLDesignModeling::addInputsToClockArcs({}, designC), NLException);
  EXPECT_THROW(SNLDesignModeling::addClockToOutputsArcs(designC, {}), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({designA}, {}), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({}, {designB}), NLException);

  auto design1 = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design1"));
  auto design1A = SNLScalarTerm::create(design1, SNLTerm::Direction::Input, NLName("A"));
  auto design1B = SNLScalarTerm::create(design1, SNLTerm::Direction::Output, NLName("B"));
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({designA}, {design1B}), NLException);
  EXPECT_THROW(SNLDesignModeling::addCombinatorialArcs({designA, design1A}, {design1B}), NLException);
}

TEST_F(SNLDesignModelingTest0, testNonExistingParameterError) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto prim = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("prim"));
  EXPECT_THROW(SNLDesignModeling::setParameter(prim, "MODE", "NORMAL"), NLException);
}

TEST_F(SNLDesignModelingTest0, testGetCombiDepsFromTT) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto i0 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I0"));
  auto i1 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I1"));
  auto o = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O"));
  //set truth table
  std::vector<u_int64_t> deps;
  deps.push_back(3);
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 0x5, deps));
  EXPECT_THROW(SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 0x1, deps)), NLException);
  auto inputArcs = SNLDesignModeling::getCombinatorialInputs(o);
  EXPECT_EQ(inputArcs.size(), 2);
  auto outputArcs = SNLDesignModeling::getCombinatorialOutputs(i0);
  EXPECT_EQ(outputArcs.size(), 1);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto ins0 = SNLInstance::create(top, design, NLName("ins0"));
  auto insInputArcs = SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o));
  EXPECT_EQ(insInputArcs.size(), 2);
  EXPECT_THAT(
    std::vector(insInputArcs.begin(), insInputArcs.end()),
    ElementsAre(ins0->getInstTerm(i0), ins0->getInstTerm(i1)));
  auto insOutputArcs = SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0));
  EXPECT_EQ(insOutputArcs.size(), 1);
  EXPECT_THAT(
    std::vector(insOutputArcs.begin(), insOutputArcs.end()),
    ElementsAre(ins0->getInstTerm(o)));
}

TEST_F(SNLDesignModelingTest0, testGetCombiDepsFromTTs) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto i0 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I0"));
  auto i1 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I1"));
  auto o = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O"));
  auto o1 = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O1"));
  //set truth table
  std::vector<u_int64_t> deps;
  deps.push_back(3);
  SNLDesignModeling::setTruthTables(design, { SNLTruthTable(2, 0x5, deps) , SNLTruthTable(2, 0x5, deps)});
  EXPECT_THROW(SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 0x1, deps)), NLException);
  auto inputArcs = SNLDesignModeling::getCombinatorialInputs(o);
  EXPECT_EQ(inputArcs.size(), 2);
  auto outputArcs = SNLDesignModeling::getCombinatorialOutputs(i0);
  EXPECT_EQ(outputArcs.size(), 2);
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  auto ins0 = SNLInstance::create(top, design, NLName("ins0"));
  auto insInputArcs = SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o));
  EXPECT_EQ(insInputArcs.size(), 2);
  EXPECT_THAT(
    std::vector(insInputArcs.begin(), insInputArcs.end()),
    ElementsAre(ins0->getInstTerm(i0), ins0->getInstTerm(i1)));
  auto insOutputArcs = SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0));
  EXPECT_EQ(insOutputArcs.size(), 2);
  EXPECT_THAT(
    std::vector(insOutputArcs.begin(), insOutputArcs.end()),
    ElementsAre(ins0->getInstTerm(o), ins0->getInstTerm(o1)));
}

TEST_F(SNLDesignModelingTest0, testNoDepsFromTT) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto i0 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I0"));
  auto i1 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I1"));
  auto o = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O"));
  auto o1 = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O1"));
  // create a top
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  // create an instance of the design
  auto ins0 = SNLInstance::create(top, design, NLName("ins0"));
  std::vector<u_int64_t> deps;
  EXPECT_THROW(
      SNLDesignModeling::setTruthTables(
          design, {SNLTruthTable(2, 0x5, deps), SNLTruthTable(2, 0x5, deps)}),
      NLException);
  auto property = naja::NajaDumpableProperty::create(
      static_cast<naja::NajaObject*>(design), "SNLDesignTruthTableProperty");
  property->addUInt64Value(2);
  property->addUInt64Value(0x5);
  property->addUInt64Value(0);
  property->addUInt64Value(2);
  property->addUInt64Value(0x5);
  property->addUInt64Value(0);
  // Test all inputs are returned for combinatorial quarie for each output
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(o).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(o1).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o)).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o1)).size(), 2);
  // Test all outputs are returned for combinatorial quarie for each input
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i0).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i1).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0)).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i1)).size(), 2);
}

TEST_F(SNLDesignModelingTest0, testNoDepsFromSingleTT) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto i0 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I0"));
  auto i1 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I1"));
  auto o = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O"));
  // create a top
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  // create an instance of the design
  auto ins0 = SNLInstance::create(top, design, NLName("ins0"));
  //set truth table
  std::vector<u_int64_t> deps;
  deps.push_back(1);
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 0x5, deps));
  // Test all inputs are returned for combinatorial quarie for each output
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(o).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o)).size(), 1);
  // Test all outputs are returned for combinatorial quarie for each input
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i0).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i1).size(), 0);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0)).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i1)).size(), 0);
  auto inputArcs = SNLDesignModeling::getCombinatorialInputs(o);
  EXPECT_THAT(
    std::vector(inputArcs.begin(), inputArcs.end()),
    ElementsAre(i0));
  auto outputArcs = SNLDesignModeling::getCombinatorialOutputs(i0);
  EXPECT_THAT(
    std::vector(outputArcs.begin(), outputArcs.end()),
    ElementsAre(o));
  auto ouputArcsI1 = SNLDesignModeling::getCombinatorialOutputs(i1);
  EXPECT_TRUE(ouputArcsI1.empty());
}

TEST_F(SNLDesignModelingTest0, testNoDepsFromSingleTTWithEmptyDeps) {
  //Create primitives
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("design"));
  auto i0 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I0"));
  auto i1 = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I1"));
  auto o = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O"));
  // create a top
  auto designs = NLLibrary::create(db);
  auto top = SNLDesign::create(designs, NLName("top"));
  // create an instance of the design
  auto ins0 = SNLInstance::create(top, design, NLName("ins0"));
  //set truth table
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(o).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o)).size(), 2);
  // Test all outputs are returned for combinatorial quarie for each input
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i0).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i1).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0)).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i1)).size(), 1);
  std::vector<u_int64_t> deps;
  EXPECT_THROW(
      SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 0x5, deps)),
      NLException);
  auto property = naja::NajaDumpableProperty::create(
      static_cast<naja::NajaObject*>(design), "SNLDesignTruthTableProperty");
  property->addUInt64Value(2);
  property->addUInt64Value(0x5);
  property->addUInt64Value(0);
  // Test all inputs are returned for combinatorial quarie for each output
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(o).size(), 2);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialInputs(ins0->getInstTerm(o)).size(), 2);
  // Test all outputs are returned for combinatorial quarie for each input
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i0).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(i1).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i0)).size(), 1);
  EXPECT_EQ(SNLDesignModeling::getCombinatorialOutputs(ins0->getInstTerm(i1)).size(), 1);
}

TEST_F(SNLDesignModelingTest0, testSequentialModelAPI) {
  using Expression = SNLDesignModeling::BooleanExpression;
  using Model = SNLDesignModeling::SequentialModel;

  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* primitives = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* designs = NLLibrary::create(db);
  auto* top = SNLDesign::create(designs, NLName("top"));
  auto* primitive = SNLDesign::create(
      primitives, SNLDesign::Type::Primitive, NLName("FF"));
  auto* clock = SNLScalarTerm::create(
      primitive, SNLTerm::Direction::Input, NLName("CK"));
  auto* output = SNLScalarTerm::create(
      primitive, SNLTerm::Direction::Output, NLName("Q"));

  EXPECT_FALSE(SNLDesignModeling::hasSequentialModel(nullptr));
  EXPECT_FALSE(SNLDesignModeling::hasSequentialModel(primitive));
  EXPECT_FALSE(SNLDesignModeling::isSequential(primitive));
  EXPECT_THROW(
      SNLDesignModeling::getSequentialModel(nullptr), NLException);
  EXPECT_THROW(
      SNLDesignModeling::getSequentialModel(primitive), NLException);

  Model invalidModel;
  EXPECT_THROW(
      SNLDesignModeling::setSequentialModel(primitive, invalidModel),
      NLException);

  Model model;
  model.clockedOn.root = model.clockedOn.addTerm(clock);
  SNLDesignModeling::SequentialState state;
  const auto constant0 = state.nextState.addConstant(false);
  const auto constant1 = state.nextState.addConstant(true);
  state.nextState.root = state.nextState.addOperation(
      Expression::Operator::Or, {constant0, constant1});
  model.states.push_back(std::move(state));
  SNLDesignModeling::SequentialOutput sequentialOutput;
  sequentialOutput.term = output;
  sequentialOutput.function.root = sequentialOutput.function.addState(0);
  model.outputs.push_back(std::move(sequentialOutput));
  ASSERT_TRUE(model.isValid());

  EXPECT_THROW(
      SNLDesignModeling::setSequentialModel(nullptr, model), NLException);
  EXPECT_THROW(
      SNLDesignModeling::setSequentialModel(top, model), NLException);
  SNLDesignModeling::setSequentialModel(primitive, model);

  EXPECT_TRUE(SNLDesignModeling::hasSequentialModel(primitive));
  EXPECT_TRUE(SNLDesignModeling::isSequential(primitive));
  const auto& stored = SNLDesignModeling::getSequentialModel(primitive);
  ASSERT_EQ(3u, stored.states[0].nextState.nodes.size());
  EXPECT_FALSE(stored.states[0].nextState.nodes[constant0].constant);
  EXPECT_TRUE(stored.states[0].nextState.nodes[constant1].constant);
  EXPECT_EQ(Expression::Operator::State,
            stored.outputs[0].function.nodes[0].operation);
}

TEST_F(SNLDesignModelingTest0, testParameterizedSequentialModel) {
  using Modeling = SNLDesignModeling;
  using Expression = Modeling::BooleanExpression;
  using Op = Expression::Operator;
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* primitives = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* designs = NLLibrary::create(db);
  auto* top = SNLDesign::create(designs, NLName("top"));
  auto* primitive = SNLDesign::create(primitives, SNLDesign::Type::Primitive, NLName("PARAM_DFF"));
  auto input = [primitive](const char* name) {
    return SNLScalarTerm::create(primitive, SNLTerm::Direction::Input, NLName(name));
  };
  auto* data = input("I");
  auto* clock = input("CK");
  auto* load = input("L");
  auto* reset = input("R");
  auto* output = SNLScalarTerm::create(primitive, SNLTerm::Direction::Output, NLName("O"));
  std::vector<std::string> names {"FALLING_EDGE", "USE_RESET", "USE_ENABLE", "SYNC_RESET", "RESET_VALUE"};
  std::vector<SNLParameter*> parameters;
  for (const auto& name : names) {
    parameters.push_back(SNLParameter::create(primitive, NLName(name), SNLParameter::Type::Binary, "0"));
  }
  Modeling::addClockToOutputsArcs(clock, {output});
  Modeling::addInputsToClockArcs({data, load, reset}, clock);
  Modeling::SequentialModelTable models;
  // Cover all 32 configurations, including falling edges.
  for (uint64_t bits = 0; bits < 32; ++bits) {
    std::vector<uint64_t> values;
    for (size_t i = 0; i < 5; ++i) values.push_back((bits >> i) & 1);
    Modeling::SequentialModel model;
    auto clk = model.clockedOn.addTerm(clock);
    model.clockedOn.root = values[0] ? model.clockedOn.addOperation(Op::Not, {clk}) : clk;
    Modeling::SequentialState state;
    auto& next = state.nextState;
    auto d = next.addTerm(data);
    next.root = d;
    if (values[2]) {
      auto l = next.addTerm(load);
      auto q = next.addState(0);
      auto nl = next.addOperation(Op::Not, {l});
      auto ld = next.addOperation(Op::And, {l, d});
      auto hold = next.addOperation(Op::And, {nl, q});
      next.root = next.addOperation(Op::Or, {ld, hold});
    }
    if (values[1]) {
      if (values[3]) {
        auto r = next.addTerm(reset);
        auto nr = next.addOperation(Op::Not, {r});
        auto update = next.addOperation(Op::And, {nr, next.root});
        next.root = values[4] ? next.addOperation(Op::Or, {r, update}) : update;
      } else {
        Expression control;
        control.root = control.addTerm(reset);
        if (values[4]) state.preset = control;
        else state.clear = control;
      }
    }
    model.states.push_back(state);
    Expression q;
    q.root = q.addState(0);
    model.outputs.push_back({output, q});
    models.emplace(values, model);
  }
  Modeling::setSequentialModelFromParameters(primitive, names, models);
  EXPECT_TRUE(Modeling::hasSequentialModel(primitive));
  EXPECT_TRUE(Modeling::hasSequentialModelFromParameters(primitive));
  EXPECT_TRUE(Modeling::isSequential(primitive));
  EXPECT_THROW(Modeling::getSequentialModel(primitive), NLException);
  EXPECT_THROW(Modeling::getSequentialModel(static_cast<const SNLInstance*>(nullptr)), NLException);
  auto* instance = SNLInstance::create(top, primitive, NLName("default"));
  auto* defaultModel = &Modeling::getSequentialModel(instance);
  EXPECT_EQ(defaultModel, &Modeling::getSequentialModel(instance));
  EXPECT_FALSE(defaultModel->states[0].clear);
  EXPECT_EQ(Op::Term, defaultModel->states[0].nextState.nodes[0].operation);
  std::vector<SNLInstParameter*> overrides;
  for (auto* parameter : parameters) overrides.push_back(SNLInstParameter::create(instance, parameter, "0"));
  for (const auto& [values, ignored] : models) {
    for (size_t i = 0; i < values.size(); ++i) overrides[i]->setValue(values[i] ? "1'b1" : "1'b0");
    const auto& model = Modeling::getSequentialModel(instance);
    EXPECT_EQ(&model, &Modeling::getSequentialModel(instance));
    EXPECT_EQ(values[0] ? Op::Not : Op::Term, model.clockedOn.nodes[model.clockedOn.root].operation);
    EXPECT_EQ(bool(values[1] && !values[3] && !values[4]), model.states[0].clear.has_value());
    EXPECT_EQ(bool(values[1] && !values[3] && values[4]), model.states[0].preset.has_value());
    for (unsigned assignment = 0; assignment < 16; ++assignment) {
      bool d = assignment & 1, l = assignment & 2, r = assignment & 4, q = assignment & 8;
      auto evaluate = [&](const auto& self, const Expression& expression, size_t id) -> bool {
        const auto& node = expression.nodes[id];
        switch (node.operation) {
          case Op::Constant: return node.constant;
          case Op::Term: return node.term == data ? d : node.term == load ? l : r;
          case Op::State: return q;
          case Op::Not: return !self(self, expression, node.operands[0]);
          case Op::And: return self(self, expression, node.operands[0]) && self(self, expression, node.operands[1]);
          case Op::Or: return self(self, expression, node.operands[0]) || self(self, expression, node.operands[1]);
          case Op::Xor: return self(self, expression, node.operands[0]) != self(self, expression, node.operands[1]);
        }
        return false;
      };
      bool expected = values[2] && !l ? q : d;
      if (values[1] && values[3] && r) expected = values[4];
      const auto& next = model.states[0].nextState;
      EXPECT_EQ(expected, evaluate(evaluate, next, next.root));
      if (model.states[0].clear) EXPECT_EQ(r, evaluate(evaluate, *model.states[0].clear, model.states[0].clear->root));
      if (model.states[0].preset) EXPECT_EQ(r, evaluate(evaluate, *model.states[0].preset, model.states[0].preset->root));
    }
  }
  // Timing arcs stay conservative even when L or R is unused.
  EXPECT_EQ(3, Modeling::getClockRelatedInputs(instance->getInstTerm(clock)).size());
  EXPECT_EQ(1, Modeling::getOutputRelatedClocks(instance->getInstTerm(output)).size());
  auto* cloned = top->clone(NLName("clone"));
  EXPECT_EQ(&Modeling::getSequentialModel(instance), &Modeling::getSequentialModel(cloned->getInstance(NLName("default"))));
  for (auto* override : overrides) override->destroy();
  EXPECT_EQ(defaultModel, &Modeling::getSequentialModel(instance));
  auto* required = SNLParameter::create(primitive, NLName("required"), SNLParameter::Type::Boolean);
  Modeling::setSequentialModelFromParameters(primitive, {"required"}, {{{0}, models.begin()->second}});
  EXPECT_THROW(Modeling::getSequentialModel(instance), NLException);
  auto* override = SNLInstParameter::create(instance, required, "0");
  EXPECT_NO_THROW(Modeling::getSequentialModel(instance));
  override->setValue("1");
  EXPECT_THROW(Modeling::getSequentialModel(instance), NLException);
  override->setValue("1'bx");
  EXPECT_THROW(Modeling::getSequentialModel(instance), NLException);
  override->destroy();
  EXPECT_THROW(Modeling::getSequentialModel(instance), NLException);
  EXPECT_THROW(Modeling::setSequentialModelFromParameters(primitive, {"absent"}, models), NLException);
  EXPECT_THROW(Modeling::setSequentialModelFromParameters(primitive, {"required", "required"}, models), NLException);
  EXPECT_THROW(Modeling::setSequentialModelFromParameters(primitive, {"required"}, {}), NLException);
  auto invalid = models.begin()->second;
  auto* foreign = SNLScalarTerm::create(top, SNLTerm::Direction::Input, NLName("foreign"));
  invalid.clockedOn.nodes[0].term = foreign;
  EXPECT_THROW(Modeling::setSequentialModelFromParameters(primitive, {"required"}, {{{0}, invalid}}), NLException);
  auto checkDiagnostic = [&](const Modeling::SequentialModel& model,
      const std::vector<std::string>& details) {
    try {
      Modeling::setSequentialModelFromParameters(primitive, {"required"}, {{{0}, model}});
      FAIL() << "Invalid model declaration unexpectedly accepted";
    } catch (const NLException& error) {
      for (const auto& detail : details) {
        EXPECT_THAT(error.getReason(), ::testing::HasSubstr(detail));
      }
    }
  };
  checkDiagnostic(invalid, {"PARAM_DFF", "required=0", "clocked_on", "nodes[0]", "foreign", "belongs to"});
  invalid = models.begin()->second;
  invalid.states[0].nextState.root = Expression::InvalidNode;
  checkDiagnostic(invalid, {"states[0].next_state", "root node index", "node array of size 1"});
  invalid = models.begin()->second;
  invalid.states[0].nextState.nodes[0].operation = Op::State;
  invalid.states[0].nextState.nodes[0].state = 7;
  checkDiagnostic(invalid, {"states[0].next_state", "nodes[0]", "state index 7", "states array of size 1"});
  invalid = models.begin()->second;
  invalid.clockedOn.nodes[0].operation = Op::Not;
  invalid.clockedOn.nodes[0].operands = {0};
  checkDiagnostic(invalid, {"clocked_on", "nodes[0]", "operands[0]=0", "index < 0", "cyclic/forward"});
  invalid = models.begin()->second;
  invalid.kind = static_cast<Modeling::SequentialModel::Kind>(99);
  checkDiagnostic(invalid, {"required=0", "invalid kind enum value 99", "FlipFlop or Latch"});
  invalid = models.begin()->second;
  invalid.clockedOn.nodes[0].operation = static_cast<Op>(99);
  checkDiagnostic(invalid, {"clocked_on", "nodes[0]", "invalid operator enum value 99"});
  for (auto operation : {Op::Term, Op::Not, Op::And}) {
    invalid = models.begin()->second;
    invalid.clockedOn.nodes[0].operation = operation;
    invalid.clockedOn.nodes[0].operands = operation == Op::Term ? std::vector<size_t>{0} : std::vector<size_t>{};
    checkDiagnostic(invalid, {"clocked_on", "nodes[0]", "operands; expected"});
  }
  invalid = models.begin()->second;
  invalid.states[0].clearPresetValue = static_cast<Modeling::SequentialState::ClearPresetValue>(99);
  checkDiagnostic(invalid, {"states[0].clear_preset_value", "invalid enum value 99", "Zero, One, Hold, Toggle, or Unknown"});
  invalid = models.begin()->second;
  invalid.outputs[0].term = foreign;
  checkDiagnostic(invalid, {"outputs[0]", "foreign", "belongs to", "destination primitive"});
  invalid.outputs[0].term = data;
  checkDiagnostic(invalid, {"outputs[0]", "expected direction Output"});
  auto* stringSelector = SNLParameter::create(primitive, NLName("string_selector"), SNLParameter::Type::String, "zero");
  try {
    Modeling::setSequentialModelFromParameters(primitive, {stringSelector->getName().getString()}, {{{0}, models.begin()->second}});
    FAIL() << "String selector unexpectedly accepted";
  } catch (const NLException& error) {
    EXPECT_THAT(error.getReason(), ::testing::HasSubstr("parameters[0] <string_selector>"));
    EXPECT_THAT(error.getReason(), ::testing::HasSubstr("type String is unsupported; expected Binary, Boolean, or Decimal"));
  }
  // Failed declarations preserve the previously installed table.
  EXPECT_TRUE(Modeling::hasSequentialModelFromParameters(primitive));
  auto* restored = SNLInstParameter::create(instance, required, "0");
  EXPECT_EQ(Op::Term, Modeling::getSequentialModel(instance).states[0].nextState.nodes[0].operation);
  restored->destroy();
  Modeling::setSequentialModel(primitive, models.begin()->second);
  EXPECT_FALSE(Modeling::hasSequentialModelFromParameters(primitive));
  EXPECT_EQ(&Modeling::getSequentialModel(primitive), &Modeling::getSequentialModel(instance));
  auto* noModel = SNLDesign::create(primitives, SNLDesign::Type::Primitive, NLName("NO_MODEL"));
  auto* unmodeledInstance = SNLInstance::create(top, noModel, NLName("unmodeled"));
  try {
    Modeling::getSequentialModel(unmodeledInstance);
    FAIL() << "Instance without a sequential model unexpectedly accepted";
  } catch (const NLException& error) {
    EXPECT_THAT(error.getReason(), ::testing::HasSubstr("unmodeled"));
    EXPECT_THAT(error.getReason(), ::testing::HasSubstr("NO_MODEL"));
    EXPECT_THAT(error.getReason(), ::testing::HasSubstr("has no sequential model; attach a static model or parameter table first"));
  }
}

TEST_F(SNLDesignModelingTest0, testMultiOutputGatePredicates) {
  NLUniverse::create();
  auto db = NLDB::create(NLUniverse::get());
  auto prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto design = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("multi"));
  SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("I"));
  SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O0"));
  SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("O1"));
  SNLDesignModeling::setTruthTables(design, {SNLTruthTable(1, 0b10, {1}), SNLTruthTable(1, 0b01, {1})});
  auto parameterDesign = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("parameters"));
  auto parameterInput = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Input, NLName("I"));
  auto parameterOutput0 = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Output, NLName("O0"));
  auto parameterOutput1 = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Output, NLName("O1"));
  auto init = SNLParameter::create(parameterDesign, NLName("INIT"), SNLParameter::Type::Binary, "2'b10");
  SNLDesignModeling::setTruthTableFromParameter(parameterDesign, parameterOutput0, {parameterInput}, init);
  SNLDesignModeling::setTruthTableFromParameter(parameterDesign, parameterOutput1, {parameterInput}, init);
  const std::vector<bool (*)(const SNLDesign*)> predicates = {
    SNLDesignModeling::isConst0, SNLDesignModeling::isConst1, SNLDesignModeling::isConst,
    SNLDesignModeling::isInv, SNLDesignModeling::isBuf, SNLDesignModeling::isAnd,
    SNLDesignModeling::isNand, SNLDesignModeling::isOr, SNLDesignModeling::isNor,
    SNLDesignModeling::isXor, SNLDesignModeling::isXnor, SNLDesignModeling::isMux,
    SNLDesignModeling::isSequential
  };
  for (auto model : {NLDB0::getFA(), NLDB0::getOrCreateTableSelect({2, 2, 1}), design, parameterDesign}) {
    EXPECT_THROW(SNLDesignModeling::getTruthTable(model), NLException);
    for (auto predicate : predicates) {
      EXPECT_NO_THROW(EXPECT_FALSE(predicate(model)));
    }
  }
}

TEST_F(SNLDesignModelingTest0, testParameterizedTermRoles) {
  using Modeling = SNLDesignModeling;
  using Role = Modeling::SNLTermRole;
  using Level = Modeling::SNLActiveLevel;
  auto* universe = NLUniverse::create();
  auto* db = NLDB::create(universe);
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* designs = NLLibrary::create(db);
  auto* top = SNLDesign::create(designs, NLName("top"));
  auto* model = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("TEST_DFF"));
  auto* reset = SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("R"));
  auto* load = SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("L"));
  auto* clock = SNLScalarTerm::create(model, SNLTerm::Direction::Input, NLName("CK"));
  auto* mode = SNLParameter::create(model, NLName("mode"), SNLParameter::Type::Decimal, "0");
  Modeling::setTermRole(reset, Role::AsyncReset, Level::Low);
  Modeling::setTermRole(load, Role::Enable);
  Modeling::setTermRole(clock, Role::Clock, Level::Low);
  Modeling::TermRoleTable table {
    {{0}, {{reset, {}}, {load, {}}}},
    {{1}, {{reset, {Role::AsyncReset, Level::High}}, {load, {Role::Enable, Level::NA}}}},
    {{2}, {{reset, {Role::SyncReset, Level::Low}}, {load, {}}}},
    {{3}, {{reset, {Role::AsyncSet, Level::High}}, {load, {}}}},
    {{4}, {{reset, {Role::SyncSet, Level::Low}}, {load, {}}}}
  };
  auto* instance = SNLInstance::create(top, model, NLName("ff"));
  auto* r = instance->getInstTerm(reset);
  EXPECT_EQ(Role::AsyncReset, Modeling::getTermRole(r));
  EXPECT_FALSE(Modeling::hasRolesFromParameters(model));
  Modeling::setRolesFromParameters(model, {"mode"}, table);
  EXPECT_TRUE(Modeling::hasRolesFromParameters(model));
  EXPECT_EQ(Role::Other, Modeling::getTermRole(r));
  EXPECT_FALSE(Modeling::isEnable(instance->getInstTerm(load)));
  auto* override = SNLInstParameter::create(instance, mode, "0");
  for (const auto& [key, roles] : table) {
    override->setValue(std::to_string(key[0]));
    EXPECT_EQ(roles.at(reset).role, Modeling::getTermRole(r));
    EXPECT_EQ(roles.at(reset).activeLevel, Modeling::getResetActiveLevel(r));
    EXPECT_EQ(roles.at(reset).activeLevel, Modeling::getActiveLevel(r));
    EXPECT_EQ(Level::Low, Modeling::getActiveLevel(instance->getInstTerm(clock)));
    EXPECT_EQ(Level::NA, Modeling::getResetActiveLevel(instance->getInstTerm(clock)));
    EXPECT_TRUE(Modeling::isClock(instance->getInstTerm(clock)));
  }
  override->setValue("5");
  EXPECT_THROW(Modeling::getTermRole(r), NLException);
  override->destroy();
  EXPECT_EQ(Role::Other, Modeling::getTermRole(r));
  EXPECT_EQ(Role::AsyncReset, Modeling::getTermRole(reset));
  EXPECT_THROW(Modeling::setRolesFromParameters(nullptr, {"mode"}, table), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(top, {"mode"}, table), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {}, table), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode"}, {}), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"absent"}, table), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode", "mode"}, table), NLException);
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode", "extra"}, table), NLException);
  auto invalid = table;
  invalid.begin()->second[reset] = {static_cast<Role>(999), Level::NA};
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode"}, invalid), NLException);
  invalid.begin()->second[reset] = {Role::Other, static_cast<Level>(999)};
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode"}, invalid), NLException);
  invalid.clear();
  invalid[{0}][nullptr] = {};
  EXPECT_THROW(Modeling::setRolesFromParameters(model, {"mode"}, invalid), NLException);
  EXPECT_EQ(Role::Other, Modeling::getTermRole(r));
  EXPECT_FALSE(Modeling::hasRolesFromParameters(nullptr));
}

TEST_F(SNLDesignModelingTest0, GatePolarityFunctions) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  using Gate = SNLTruthTable::GenericType;
  struct Expected { Gate type; std::vector<size_t> inverted; };
  const std::vector<Expected> twoInput = {
    {Gate::NONE, {}}, {Gate::NOR, {}}, {Gate::AND, {1}}, {Gate::NONE, {}},
    {Gate::AND, {0}}, {Gate::NONE, {}}, {Gate::XOR, {}}, {Gate::NAND, {}},
    {Gate::AND, {}}, {Gate::XNOR, {}}, {Gate::NONE, {}}, {Gate::NAND, {0}},
    {Gate::NONE, {}}, {Gate::NAND, {1}}, {Gate::OR, {}}, {Gate::NONE, {}}
  };
  const std::map<uint64_t, Expected> threeInput = {
    {0x01, {Gate::NOR, {}}}, {0x02, {Gate::NOR, {0}}},
    {0x04, {Gate::NOR, {1}}}, {0x08, {Gate::AND, {2}}},
    {0x10, {Gate::NOR, {2}}}, {0x20, {Gate::AND, {1}}},
    {0x40, {Gate::AND, {0}}}, {0x80, {Gate::AND, {}}},
    {0xfe, {Gate::OR, {}}}, {0xfd, {Gate::OR, {0}}},
    {0xfb, {Gate::OR, {1}}}, {0xf7, {Gate::NAND, {2}}},
    {0xef, {Gate::OR, {2}}}, {0xdf, {Gate::NAND, {1}}},
    {0xbf, {Gate::NAND, {0}}}, {0x7f, {Gate::NAND, {}}},
    {0x96, {Gate::XOR, {}}}, {0x69, {Gate::XNOR, {}}}
  };
  // Exhaust all two- and three-input functions, including constants,
  // single-variable functions, MUX and majority.
  for (size_t width : {2, 3}) {
    for (uint64_t mask = 0; mask < (1ULL << (1ULL << width)); ++mask) {
      SCOPED_TRACE(std::to_string(width) + ":" + std::to_string(mask));
      auto* cell = SNLDesign::create(prims, SNLDesign::Type::Primitive);
      std::vector<SNLBitTerm*> inputs;
      for (size_t i = 0; i < width; ++i) {
        inputs.push_back(SNLScalarTerm::create(cell, SNLTerm::Direction::Input));
      }
      SNLScalarTerm::create(cell, SNLTerm::Direction::Output);
      SNLDesignModeling::setTruthTable(cell,
          SNLTruthTable(width, mask, SNLTruthTable::fullDependencies(width)));
      const Expected expected = width == 2 ? twoInput[mask] :
          (threeInput.count(mask) ? threeInput.at(mask) : Expected{Gate::NONE, {}});
      auto polarity = SNLDesignModeling::getGatePolarity(cell);
      ASSERT_EQ(expected.type != Gate::NONE, polarity.has_value());
      if (polarity) {
        EXPECT_EQ(expected.type, polarity->type);
        std::vector<SNLBitTerm*> inverted;
        for (auto index : expected.inverted) inverted.push_back(inputs[index]);
        EXPECT_EQ(inverted, polarity->invertedInputs);
      }
      auto gate = SNLDesignModeling::getInvertedInputGate(cell);
      const bool basic = expected.type != Gate::NONE && expected.type != Gate::XOR && expected.type != Gate::XNOR;
      ASSERT_EQ(basic, gate.has_value());
      if (gate) {
        EXPECT_EQ(expected.type, gate->type);
        EXPECT_EQ(polarity->invertedInputs, gate->invertedInputs);
        for (auto* input : inputs) {
          const bool inverted = std::find(gate->invertedInputs.begin(), gate->invertedInputs.end(), input) != gate->invertedInputs.end();
          EXPECT_EQ(inverted, SNLDesignModeling::isInvertedInput(input));
        }
      }
    }
  }
}

TEST_F(SNLDesignModelingTest0, GatePolarityGenericAndExclusions) {
  NLUniverse::create();
  using Gate = SNLTruthTable::GenericType;
  using Kind = NLDB0::GateType;
  for (const auto& [kind, type] : std::vector<std::pair<Kind, Gate>>{
      {Kind::And, Gate::AND}, {Kind::Nand, Gate::NAND},
      {Kind::Or, Gate::OR}, {Kind::Nor, Gate::NOR},
      {Kind::Xor, Gate::XOR}, {Kind::Xnor, Gate::XNOR}}) {
    auto* cell = NLDB0::getOrCreateNInputScalarGate(kind, 10);
    ASSERT_TRUE(SNLDesignModeling::getTruthTable(cell).isGeneric());
    auto polarity = SNLDesignModeling::getGatePolarity(cell);
    ASSERT_TRUE(polarity);
    EXPECT_FALSE(SNLDesignModeling::getInvertedInputGate(cell));
    EXPECT_EQ(type, polarity->type);
    EXPECT_TRUE(polarity->invertedInputs.empty());
  }
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* cell = SNLDesign::create(prims, SNLDesign::Type::Primitive);
  auto* a = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  auto* b = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  auto* y = SNLScalarTerm::create(cell, SNLTerm::Direction::Output);
  EXPECT_FALSE(SNLDesignModeling::getGatePolarity(cell));
  auto* init = SNLParameter::create(cell, NLName("INIT"), SNLParameter::Type::Binary, "4'b1000");
  SNLDesignModeling::setTruthTableFromParameter(cell, y, {a, b}, init);
  EXPECT_FALSE(SNLDesignModeling::getGatePolarity(cell));
  auto* sequential = SNLDesign::create(prims, SNLDesign::Type::Primitive);
  auto* d = SNLScalarTerm::create(sequential, SNLTerm::Direction::Input);
  auto* clock = SNLScalarTerm::create(sequential, SNLTerm::Direction::Input);
  SNLScalarTerm::create(sequential, SNLTerm::Direction::Output);
  SNLDesignModeling::setTruthTable(sequential, SNLTruthTable(2, 8, {3}));
  SNLDesignModeling::addInputsToClockArcs({d}, clock);
  EXPECT_TRUE(SNLDesignModeling::isSequential(sequential));
  EXPECT_FALSE(SNLDesignModeling::getGatePolarity(sequential));
  for (auto kind : {Kind::Buf, Kind::Not}) {
    EXPECT_FALSE(SNLDesignModeling::getGatePolarity(NLDB0::getOrCreateNOutputScalarGate(kind, 1)));
  }
  auto* multi = SNLDesign::create(prims, SNLDesign::Type::Primitive);
  SNLScalarTerm::create(multi, SNLTerm::Direction::Input);
  SNLScalarTerm::create(multi, SNLTerm::Direction::Input);
  SNLScalarTerm::create(multi, SNLTerm::Direction::Output);
  SNLScalarTerm::create(multi, SNLTerm::Direction::Output);
  SNLDesignModeling::setTruthTables(multi, {SNLTruthTable(2, 8, {3}), SNLTruthTable(2, 7, {3})});
  EXPECT_FALSE(SNLDesignModeling::getGatePolarity(multi));
  EXPECT_FALSE(SNLDesignModeling::getGatePolarity(NLDB0::getFA()));
}

TEST_F(SNLDesignModelingTest0, GatePolarityBusAndMultichunkOrder) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  using Gate = SNLTruthTable::GenericType;
  // Interleave an output, use a descending bus, and invert multiple inputs.
  auto* cell = SNLDesign::create(prims, SNLDesign::Type::Primitive);
  auto* first = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  SNLScalarTerm::create(cell, SNLTerm::Direction::Output);
  auto* bus = SNLBusTerm::create(cell, SNLTerm::Direction::Input, 2, 0);
  SNLDesignModeling::setTruthTable(cell, SNLTruthTable(4, 0xffbf, {29}));
  auto polarity = SNLDesignModeling::getGatePolarity(cell);
  ASSERT_TRUE(polarity);
  EXPECT_EQ(Gate::NAND, polarity->type);
  EXPECT_EQ((std::vector<SNLBitTerm*>{first, bus->getBit(0)}),
      polarity->invertedInputs);

  auto* wide = SNLDesign::create(prims, SNLDesign::Type::Primitive);
  auto* wideBus = SNLBusTerm::create(wide, SNLTerm::Direction::Input, 6, 0);
  SNLScalarTerm::create(wide, SNLTerm::Direction::Output);
  std::vector<bool> bits(128, false);
  bits[125] = true;  // All inputs high except input index 1.
  SNLDesignModeling::setTruthTable(wide, SNLTruthTable(7, bits, {127}));
  auto widePolarity = SNLDesignModeling::getGatePolarity(wide);
  ASSERT_TRUE(widePolarity);
  EXPECT_EQ(Gate::AND, widePolarity->type);
  EXPECT_EQ(std::vector<SNLBitTerm*>{wideBus->getBit(5)}, widePolarity->invertedInputs);
  EXPECT_FALSE(SNLDesignModeling::getInvertedInputGate(wide));
}

TEST_F(SNLDesignModelingTest0, MergeAssociativeOperators) {
  using Model = SNLDesignModeling;
  using Expression = Model::BooleanExpression;
  using Op = Expression::Operator;
  for (auto operation : {Op::And, Op::Or, Op::Xor}) {
    Expression expression;
    auto a = expression.addConstant(false);
    auto b = expression.addConstant(true);
    auto c = expression.addConstant(false);
    auto d = expression.addConstant(true);
    auto left = expression.addOperation(operation, {a,b});
    auto right = expression.addOperation(operation, {c,d});
    expression.root = expression.addOperation(operation, {left,right});
    auto merged = Model::mergeAssociativeOperators(expression);
    const auto& root = merged.nodes[merged.root];
    EXPECT_EQ(operation, root.operation);
    ASSERT_EQ(4, root.operands.size());
    for (size_t i = 0; i < 4; ++i) EXPECT_EQ(i % 2 == 1, merged.nodes[root.operands[i]].constant);
    expression.root = expression.addOperation(operation, {left,c});
    merged = Model::mergeAssociativeOperators(expression);
    EXPECT_EQ(3, merged.nodes[merged.root].operands.size());
    auto negation = expression.addOperation(Op::Not, {left});
    expression.root = expression.addOperation(operation, {negation,c});
    merged = Model::mergeAssociativeOperators(expression);
    ASSERT_EQ(2, merged.nodes[merged.root].operands.size());
    EXPECT_EQ(Op::Not, merged.nodes[merged.nodes[merged.root].operands[0]].operation);
    auto mixed = expression.addOperation(operation == Op::And ? Op::Or : Op::And, {left,c});
    expression.root = mixed;
    merged = Model::mergeAssociativeOperators(expression);
    ASSERT_EQ(2, merged.nodes[merged.root].operands.size());
    EXPECT_EQ(operation, merged.nodes[merged.nodes[merged.root].operands[0]].operation);
  }
}

TEST_F(SNLDesignModelingTest0, CombinationalFunctionValidation) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto make = [&](const char* name) { return SNLDesign::create(library, SNLDesign::Type::Primitive, NLName(name)); };
  auto* design = make("logic");
  auto* a = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("A"));
  auto* b = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("B"));
  auto* y = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("Y"));
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  Expression expression;
  expression.root = expression.addOperation(Op::And, {expression.addTerm(a), expression.addTerm(b)});
  EXPECT_FALSE(SNLDesignModeling::getFunction(y));
  EXPECT_THROW(SNLDesignModeling::setFunction(y, expression), NLException);
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 8, {3}));
  EXPECT_NO_THROW(SNLDesignModeling::setFunction(y, expression));
  EXPECT_TRUE(SNLDesignModeling::getFunction(y));
  EXPECT_THROW(SNLDesignModeling::setFunction(a, expression), NLException);
  EXPECT_THROW(SNLDesignModeling::setFunction(nullptr, expression), NLException);
  auto invalid = expression;
  invalid.root = invalid.addOperation(Op::Not, {invalid.root});
  EXPECT_THROW(SNLDesignModeling::setFunction(y, invalid), NLException);
  invalid = expression;
  invalid.addState(0);
  EXPECT_THROW(SNLDesignModeling::setFunction(y, invalid), NLException);
  auto* foreign = SNLScalarTerm::create(make("other"), SNLTerm::Direction::Input, NLName("X"));
  invalid = expression;
  invalid.nodes[0].term = foreign;
  EXPECT_THROW(SNLDesignModeling::setFunction(y, invalid), NLException);
  invalid.nodes[0].term = y;
  EXPECT_THROW(SNLDesignModeling::setFunction(y, invalid), NLException);
  invalid = expression;
  invalid.nodes[invalid.root].operands[0] = invalid.root;
  EXPECT_THROW(SNLDesignModeling::setFunction(y, invalid), NLException);
  SNLDesignModeling::addInputsToClockArcs({a}, b);
  EXPECT_THROW(SNLDesignModeling::setFunction(y, expression), NLException);
  EXPECT_FALSE(SNLDesignModeling::getFunction(y));
  auto* parameterDesign = make("parameter");
  auto* input = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Input, NLName("I"));
  auto* output = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Output, NLName("O"));
  auto* parameter = SNLParameter::create(parameterDesign, NLName("INIT"), SNLParameter::Type::Binary, "10");
  SNLDesignModeling::setTruthTableFromParameter(parameterDesign, output, {input}, parameter);
  Expression identity;
  identity.root = identity.addTerm(input);
  EXPECT_THROW(SNLDesignModeling::setFunction(output, identity), NLException);
}

TEST_F(SNLDesignModelingTest0, FunctionWithReducedDependencies) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive, NLName("reduced"));
  auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output, NLName("Y"));
  auto* input = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("P"));
  auto* unused = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName("Q"));
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(1, 2, {2}));
  SNLDesignModeling::BooleanExpression expression;
  expression.root = expression.addTerm(input);
  EXPECT_NO_THROW(SNLDesignModeling::setFunction(output, expression));
  auto extra = expression.addTerm(unused);
  expression.root = expression.addOperation(SNLDesignModeling::BooleanExpression::Operator::And, {expression.root, extra});
  EXPECT_THROW(SNLDesignModeling::setFunction(output, expression), NLException);
}

TEST_F(SNLDesignModelingTest0, FunctionRejectsIncompleteTableDependencies) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive, NLName("incomplete"));
  auto* input = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
  // The first two rows look like the identity; the unbound variable's rows
  // contradict it. Never validate only the prefix covered by dependencies.
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(2, 2, {1}));
  SNLDesignModeling::BooleanExpression expression;
  expression.root = expression.addTerm(input);
  EXPECT_THROW(SNLDesignModeling::setFunction(output, expression), NLException);
}

TEST_F(SNLDesignModelingTest0, WrittenFunctionsPreserveDependencyQueries) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* primitives = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* design = SNLDesign::create(primitives, SNLDesign::Type::Primitive);
  auto* p = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  auto* q = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  auto* r = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  auto* y = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
  auto* z = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
  SNLDesignModeling::setTruthTables(design, {SNLTruthTable(2, 8, {3}), SNLTruthTable(1, 1, {4})});
  auto* top = SNLDesign::create(NLLibrary::create(db));
  auto* instance = SNLInstance::create(top, design);
  auto terms = [](const auto& collection) { return std::vector(collection.begin(), collection.end()); };
  auto check = [&]() {
    EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialInputs(y)), ElementsAre(p,q));
    EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialInputs(z)), ElementsAre(r));
    for (auto* input : {p,q,r}) {
      auto* output = input == r ? z : y;
      EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialOutputs(input)), ElementsAre(output));
      EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialOutputs(instance->getInstTerm(input))),
          ElementsAre(instance->getInstTerm(output)));
    }
    EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialInputs(instance->getInstTerm(y))),
        ElementsAre(instance->getInstTerm(p),instance->getInstTerm(q)));
    EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialInputs(instance->getInstTerm(z))),
        ElementsAre(instance->getInstTerm(r)));
  };
  check();
  using Expression = SNLDesignModeling::BooleanExpression;
  Expression product, inverter;
  product.root = product.addOperation(Expression::Operator::And, {product.addTerm(p), product.addTerm(q)});
  inverter.root = inverter.addOperation(Expression::Operator::Not, {inverter.addTerm(r)});
  SNLDesignModeling::setFunction(y, product);
  check();
  SNLDesignModeling::setFunction(z, inverter);
  check();
  // Explicit timing modeling continues to take precedence over table dependencies.
  SNLDesignModeling::addCombinatorialArcs({r}, {y});
  SNLDesignModeling::setFunction(y, product);
  EXPECT_THAT(terms(SNLDesignModeling::getCombinatorialInputs(y)), ElementsAre(r));
}

TEST_F(SNLDesignModelingTest0, FunctionValidationRowBoundaries) {
  NLUniverse::create();
  auto* library = NLLibrary::create(NLDB::create(NLUniverse::get()), NLLibrary::Type::Primitives);
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  for (size_t count : {0, 1, 5, 6, 7, 8, 12, 20}) {
    auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive);
    auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
    std::vector<size_t> dependencies;
    std::vector<Expression::NodeID> terms;
    Expression expression;
    for (size_t i = 0; i < count; ++i) {
      auto* input = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
      dependencies.push_back(input->getOrderID());
      auto term = expression.addTerm(input);
      terms.push_back(term);
      expression.root = i == 0 ? term : expression.addOperation(Op::Xor, {expression.root, term});
    }
    if (count == 0) expression.root = expression.addConstant(false);
    std::vector<bool> rows(size_t{1} << count);
    uint64_t mask = 0;
    for (size_t row = 0; row < rows.size(); ++row) {
      bool parity = false;
      for (size_t bit = 0; bit < count; ++bit) parity ^= (row >> bit) & 1;
      rows[row] = parity;
      if (parity && row < 64) mask |= uint64_t{1} << row;
    }
    auto deps = NLBitDependencies::encodeBits(dependencies);
    SNLDesignModeling::setTruthTable(design, count <= 6 ? SNLTruthTable(count, mask, deps) : SNLTruthTable(count, rows, deps));
    ASSERT_NO_THROW(SNLDesignModeling::setFunction(output, expression)) << count;
    // For six inputs this differs only in bit 63; for seven, only in bit 127.
    auto mismatch = expression;
    if (count >= 2) {
      auto all = mismatch.addOperation(Op::And, terms);
      mismatch.root = mismatch.addOperation(Op::Xor, {mismatch.root, all});
    } else {
      mismatch.root = mismatch.addOperation(Op::Not, {mismatch.root});
    }
    EXPECT_THROW(SNLDesignModeling::setFunction(output, mismatch), NLException) << count;
  }
}

TEST_F(SNLDesignModelingTest0, FunctionValidationExpandsReducedTable) {
  NLUniverse::create();
  auto* library = NLLibrary::create(NLDB::create(NLUniverse::get()), NLLibrary::Type::Primitives);
  auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive);
  auto* p = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
  auto* q = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
  // Only the low two bits belong to this one-input table.
  SNLDesignModeling::setTruthTable(design, SNLTruthTable(1, ~uint64_t{1}, {1}));
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  Expression expression;
  auto first = expression.addTerm(p);
  auto extra = expression.addTerm(q);
  expression.root = expression.addOperation(Op::Xor, {first,extra,extra});
  EXPECT_NO_THROW(SNLDesignModeling::setFunction(output, expression));
  expression.root = expression.addOperation(Op::Xor, {first,extra});
  EXPECT_THROW(SNLDesignModeling::setFunction(output, expression), NLException);
}

TEST_F(SNLDesignModelingTest0, WideFunctionValidation) {
  NLUniverse::create();
  auto* library = NLLibrary::create(NLDB::create(NLUniverse::get()), NLLibrary::Type::Primitives);
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  for (size_t count : {7, 8, 12, 20}) {
    for (bool mux : {false, true}) {
      SCOPED_TRACE(count);
      SCOPED_TRACE(mux);
      auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive);
      std::vector<size_t> dependencies;
      std::vector<Expression::NodeID> terms;
      Expression expression;
      for (size_t i = 0; i < count; ++i) {
        auto* input = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
        dependencies.push_back(input->getOrderID());
        terms.push_back(expression.addTerm(input));
      }
      auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
      if (mux) {
        // A mux tree with the final input selecting the outermost branch.
        expression.root = terms[0];
        for (size_t i = 2; i < count; i += 2) {
          auto inverted = expression.addOperation(Op::Not, {terms[i]});
          auto low = expression.addOperation(Op::And, {inverted, expression.root});
          auto high = expression.addOperation(Op::And, {terms[i], terms[i - 1]});
          expression.root = expression.addOperation(Op::Or, {low, high});
        }
      } else {
        // True only at the final row, far beyond the first block.
        expression.root = expression.addOperation(Op::And, terms);
      }
      // Constants and double negations must retain their written structure.
      expression.root = expression.addOperation(Op::Not, {expression.root});
      expression.root = expression.addOperation(Op::Not, {expression.root});
      expression.root = expression.addOperation(Op::And, {expression.root, expression.addConstant(true)});
      std::vector<bool> rows(size_t{1} << count);
      for (size_t row = 0; row < rows.size(); ++row) {
        bool value = (row & 1) != 0;
        if (mux) {
          for (size_t i = 2; i < count; i += 2)
            if ((row >> i) & 1) value = (row >> (i - 1)) & 1;
        } else value = row == rows.size() - 1;
        rows[row] = value;
      }
      auto deps = NLBitDependencies::encodeBits(dependencies);
      SNLDesignModeling::setTruthTable(design, SNLTruthTable(count, rows, deps));
      ASSERT_NO_THROW(SNLDesignModeling::setFunction(output, expression));
      auto stored = SNLDesignModeling::getFunction(output);
      ASSERT_TRUE(stored);
      EXPECT_EQ(Op::Not, stored->nodes[stored->nodes[stored->root].operands[0]].operation);

      auto* incorrect = SNLDesign::create(library, SNLDesign::Type::Primitive);
      for (auto& node : expression.nodes) {
        if (node.operation == Op::Term)
          node.term = SNLScalarTerm::create(incorrect, SNLTerm::Direction::Input);
      }
      auto* incorrectOutput = SNLScalarTerm::create(incorrect, SNLTerm::Direction::Output);
      rows[rows.size() - 2] = !rows[rows.size() - 2];
      SNLDesignModeling::setTruthTable(incorrect, SNLTruthTable(count, rows, deps));
      try {
        SNLDesignModeling::setFunction(incorrectOutput, expression);
        FAIL() << "accepted a mismatch beyond row 64";
      } catch (const NLException& error) {
        EXPECT_STREQ("SNLDesignModeling::setFunction: expression contradicts truth table", error.what());
      }
    }
  }
}

TEST_F(SNLDesignModelingTest0, WideReducedAndReorderedFunctions) {
  NLUniverse::create();
  auto* library = NLLibrary::create(NLDB::create(NLUniverse::get()), NLLibrary::Type::Primitives);
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  for (bool reordered : {false, true}) {
    auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive);
    std::vector<SNLScalarTerm*> inputs;
    for (size_t i = 0; i < 10; ++i)
      inputs.push_back(SNLScalarTerm::create(design, SNLTerm::Direction::Input));
    auto* output = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
    // Explicitly permute order IDs to exercise dependency order independently
    // of traversal order, crossing the low/high column boundary.
    if (reordered) {
      inputs[0]->setOrderID(8);
      inputs[8]->setOrderID(0);
    }
    std::vector<size_t> dependencies;
    Expression expression;
    std::vector<Expression::NodeID> operands;
    for (size_t i : {0, 2, 3, 4, 5, 6, 7, 8}) {
      dependencies.push_back(inputs[i]->getOrderID());
      auto term = expression.addTerm(inputs[i]);
      operands.push_back(i == 0 ? expression.addOperation(Op::Not, {term}) : term);
    }
    expression.root = expression.addOperation(Op::And, operands);
    std::vector<bool> rows(256, false);
    rows[reordered ? 127 : 254] = true;
    SNLDesignModeling::setTruthTable(design,
        SNLTruthTable(8, rows, NLBitDependencies::encodeBits(dependencies)));
    ASSERT_NO_THROW(SNLDesignModeling::setFunction(output, expression));
    // Omitted inputs must still be enumerated if the expression mentions them.
    auto extra = expression.addTerm(inputs[1]);
    auto other = expression.addTerm(inputs[9]);
    auto unchanged = expression.root;
    expression.root = expression.addOperation(Op::Xor, {unchanged, extra, extra, other, other});
    EXPECT_NO_THROW(SNLDesignModeling::setFunction(output, expression));
    expression.root = expression.addOperation(Op::Xor, {unchanged, extra});
    EXPECT_THROW(SNLDesignModeling::setFunction(output, expression), NLException);
    expression.root = expression.addOperation(Op::Xor, {unchanged, other});
    EXPECT_THROW(SNLDesignModeling::setFunction(output, expression), NLException);
  }
}

TEST_F(SNLDesignModelingTest0, FunctionRejectsGenericTableWithNonLocalDependencies) {
  NLUniverse::create();
  using Expression = SNLDesignModeling::BooleanExpression;
  using Op = Expression::Operator;
  for (auto type : {NLDB0::GateType::And, NLDB0::GateType::Or, NLDB0::GateType::Xor}) {
    auto* design = NLDB0::getOrCreateNInputScalarGate(type, 7);
    auto* output = NLDB0::getScalarGateSingleTerm(design);
    const auto table = SNLDesignModeling::getTruthTable(design, output->getOrderID());
    ASSERT_TRUE(table.isGeneric());
    ASSERT_FALSE(NLBitDependencies::isSimple(table.getDependencies()));
    Expression expression;
    std::vector<Expression::NodeID> terms;
    for (auto* input : NLDB0::getScalarGateNTerms(design)->getBusBits())
      terms.push_back(expression.addTerm(input));
    const auto operation = type == NLDB0::GateType::And ? Op::And :
        type == NLDB0::GateType::Or ? Op::Or : Op::Xor;
    expression.root = expression.addOperation(operation, terms);
    expression.root = expression.addOperation(Op::Not, {expression.root});
    expression.root = expression.addOperation(Op::Not, {expression.root});
    auto zero = expression.addConstant(false);
    auto one = expression.addConstant(true);
    expression.root = expression.addOperation(Op::Or, {expression.root, zero});
    expression.root = expression.addOperation(Op::And, {expression.root, one});
    expression.root = expression.addOperation(Op::Xor, {expression.root, zero});
    // Generic gates number their output before their inputs. Preserve the
    // existing reduction diagnostic, without installing a partially checked tree.
    try {
      SNLDesignModeling::setFunction(output, expression);
      FAIL() << "accepted generic reduction with non-local dependencies";
    } catch (const NLException& error) {
      EXPECT_STREQ("getReducedWithConstants() does not support non full dependencies", error.what());
    }
    EXPECT_FALSE(SNLDesignModeling::getFunction(output));
  }
}

TEST_F(SNLDesignModelingTest0, RecordedGateValidation) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* cell = SNLDesign::create(library, SNLDesign::Type::Primitive);
  auto* a = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  auto* y = SNLScalarTerm::create(cell, SNLTerm::Direction::Output);
  auto* b = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  using Gate = SNLTruthTable::GenericType;
  SNLDesignModeling::setTruthTable(cell, SNLTruthTable(2, 14, {5}));
  EXPECT_EQ(Gate::OR, SNLDesignModeling::getInvertedInputGate(cell)->type);
  EXPECT_FALSE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::AND, {a}}));
  EXPECT_FALSE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::NAND, {a,a}}));
  EXPECT_FALSE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::NAND, {a,y}}));
  EXPECT_FALSE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::XOR, {}}));
  EXPECT_TRUE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::NAND, {b,a}}));
  auto gate = SNLDesignModeling::getInvertedInputGate(cell);
  ASSERT_TRUE(gate);
  EXPECT_EQ(Gate::NAND, gate->type);
  EXPECT_EQ((std::vector<SNLBitTerm*>{a,b}), gate->invertedInputs);
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(y));
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(static_cast<const SNLBitTerm*>(nullptr)));
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(static_cast<const SNLInstTerm*>(nullptr)));
  EXPECT_TRUE(SNLDesignModeling::setInvertedInputGate(cell, {Gate::OR, {}}));
  EXPECT_TRUE(SNLDesignModeling::getInvertedInputGate(cell)->invertedInputs.empty());
}

TEST_F(SNLDesignModelingTest0, InvertedGateSparseDependencyOrder) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* cell = SNLDesign::create(library, SNLDesign::Type::Primitive);
  auto* bus = SNLBusTerm::create(cell, SNLTerm::Direction::Input, 68, 0);
  auto* output = SNLScalarTerm::create(cell, SNLTerm::Direction::Output);
  auto* last = SNLScalarTerm::create(cell, SNLTerm::Direction::Input);
  // Only bus bit 66 (flat position 2) and the final scalar (position 70)
  // participate. Row bit zero is the first SET dependency bit, not term 0.
  SNLDesignModeling::setTruthTable(cell, SNLTruthTable(2, 11, {4, 64}));
  auto gate = SNLDesignModeling::getInvertedInputGate(cell);
  ASSERT_TRUE(gate);
  EXPECT_EQ(SNLTruthTable::GenericType::NAND, gate->type);
  EXPECT_EQ((std::vector<SNLBitTerm*>{bus->getBit(66)}), gate->invertedInputs);
  EXPECT_TRUE(SNLDesignModeling::isInvertedInput(bus->getBit(66)));
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(bus->getBit(68)));
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(last));
  EXPECT_FALSE(SNLDesignModeling::isInvertedInput(output));
}

TEST_F(SNLDesignModelingTest0, PowerGroundTerms) {
  NLUniverse::create();
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives);
  auto* cell = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName("cell"));
  SNLScalarTerm::create(cell, SNLTerm::Direction::Input, NLName("A"));
  using PowerGroundTerms = SNLDesignModeling::PowerGroundTerms;
  const std::string propertyName = "SNLPowerGroundTerms";

  EXPECT_TRUE(SNLDesignModeling::getPowerGroundTerms(nullptr).empty());
  EXPECT_FALSE(SNLDesignModeling::isPowerGroundTerm(nullptr, "VDD"));
  EXPECT_TRUE(SNLDesignModeling::getPowerGroundTerms(cell).empty());
  EXPECT_FALSE(SNLDesignModeling::isPowerGroundTerm(cell, "VDD"));

  // Stored as alternating name and pg_type strings, in name order, so the
  // property survives snapshot dump/load like any other dumpable property.
  const PowerGroundTerms terms {{"VSS", "primary_ground"}, {"VDD", "primary_power"}};
  SNLDesignModeling::setPowerGroundTerms(cell, terms);
  EXPECT_EQ(terms, SNLDesignModeling::getPowerGroundTerms(cell));
  EXPECT_TRUE(SNLDesignModeling::isPowerGroundTerm(cell, "VDD"));
  EXPECT_TRUE(SNLDesignModeling::isPowerGroundTerm(cell, "VSS"));
  EXPECT_FALSE(SNLDesignModeling::isPowerGroundTerm(cell, "A"));
  auto* property = dynamic_cast<naja::NajaDumpableProperty*>(cell->getProperty(propertyName));
  ASSERT_NE(nullptr, property);
  ASSERT_EQ(4u, property->getValues().size());
  EXPECT_EQ("VDD", property->getStringValue(0));
  EXPECT_EQ("primary_power", property->getStringValue(1));
  EXPECT_EQ("VSS", property->getStringValue(2));
  EXPECT_EQ("primary_ground", property->getStringValue(3));

  // Setting again replaces the previous terms; an empty map clears them.
  const PowerGroundTerms nwell {{"VNW", "nwell"}};
  SNLDesignModeling::setPowerGroundTerms(cell, nwell);
  EXPECT_EQ(nwell, SNLDesignModeling::getPowerGroundTerms(cell));
  EXPECT_FALSE(SNLDesignModeling::isPowerGroundTerm(cell, "VDD"));
  SNLDesignModeling::setPowerGroundTerms(cell, {});
  EXPECT_EQ(nullptr, cell->getProperty(propertyName));
  EXPECT_TRUE(SNLDesignModeling::getPowerGroundTerms(cell).empty());

  // A malformed property is ignored rather than partially read.
  auto* odd = naja::NajaDumpableProperty::create(cell, propertyName);
  odd->addStringValue("VDD");
  EXPECT_TRUE(SNLDesignModeling::getPowerGroundTerms(cell).empty());
  EXPECT_FALSE(SNLDesignModeling::isPowerGroundTerm(cell, "VDD"));
  odd->destroy();
  auto* wrongType = naja::NajaDumpableProperty::create(cell, propertyName);
  wrongType->addStringValue("VDD");
  wrongType->addUInt64Value(1);
  EXPECT_TRUE(SNLDesignModeling::getPowerGroundTerms(cell).empty());
}

TEST_F(SNLDesignModelingTest0, AdderCells) {
  NLUniverse::create();
  using Kind = SNLDesignModeling::AdderCell::Kind;
  auto full = SNLDesignModeling::getAdderCell(NLDB0::getFA());
  ASSERT_TRUE(full);
  EXPECT_EQ(Kind::FullAdder, full->kind);
  EXPECT_THAT(full->inputs, ElementsAre(NLDB0::getFAInputA(), NLDB0::getFAInputB(), NLDB0::getFAInputCI()));
  EXPECT_EQ(NLDB0::getFAOutputS(), full->sum);
  EXPECT_EQ(NLDB0::getFAOutputCO(), full->carry);
  EXPECT_FALSE(full->sumInverted);
  EXPECT_FALSE(full->carryInverted);
  EXPECT_FALSE(SNLDesignModeling::getAdderCell(nullptr));
  auto* db = NLDB::create(NLUniverse::get());
  auto* library = NLLibrary::create(db, NLLibrary::Type::Primitives);
  // Exercise every output polarity and both declaration orders, with interleaved pins.
  for (size_t n : {2, 3}) {
    for (unsigned variant = 0; variant < 8; ++variant) {
      auto* design = SNLDesign::create(library, SNLDesign::Type::Primitive);
      auto* p = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
      auto* first = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
      auto* q = SNLScalarTerm::create(design, SNLTerm::Direction::Input);
      auto* second = SNLScalarTerm::create(design, SNLTerm::Direction::Output);
      std::vector<SNLBitTerm*> inputs{p,q};
      if (n == 3) inputs.push_back(SNLScalarTerm::create(design, SNLTerm::Direction::Input));
      std::vector<size_t> ids;
      for (auto* input : inputs) ids.push_back(input->getOrderID());
      const auto deps = NLBitDependencies::encodeBits(ids);
      const uint64_t allRows = n == 2 ? 0xf : 0xff;
      const auto sum = SNLTruthTable(n, (n == 2 ? 0x6 : 0x96) ^ ((variant & 1) ? allRows : 0), deps);
      const auto carry = SNLTruthTable(n, (n == 2 ? 0x8 : 0xe8) ^ ((variant & 2) ? allRows : 0), deps);
      const bool carryFirst = variant & 4;
      SNLDesignModeling::setTruthTables(design, carryFirst ? std::vector{carry,sum} : std::vector{sum,carry});
      auto adder = SNLDesignModeling::getAdderCell(design);
      ASSERT_TRUE(adder);
      EXPECT_EQ(n == 2 ? Kind::HalfAdder : Kind::FullAdder, adder->kind);
      EXPECT_EQ(inputs, adder->inputs);
      EXPECT_EQ(carryFirst ? second : first, adder->sum);
      EXPECT_EQ(carryFirst ? first : second, adder->carry);
      EXPECT_EQ(bool(variant & 1), adder->sumInverted);
      EXPECT_EQ(bool(variant & 2), adder->carryInverted);
      SNLDesignModeling::addInputsToClockArcs({p}, q);
      EXPECT_FALSE(SNLDesignModeling::getAdderCell(design));
    }
  }
  auto* parameterDesign = SNLDesign::create(library, SNLDesign::Type::Primitive);
  auto* p = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Input);
  auto* q = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Input);
  auto* sum = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Output);
  auto* carry = SNLScalarTerm::create(parameterDesign, SNLTerm::Direction::Output);
  auto* init = SNLParameter::create(parameterDesign, NLName("INIT"), SNLParameter::Type::Binary, "0110");
  SNLDesignModeling::setTruthTableFromParameter(parameterDesign, sum, {p,q}, init);
  SNLDesignModeling::setTruthTableFromParameter(parameterDesign, carry, {p,q}, init);
  EXPECT_FALSE(SNLDesignModeling::getAdderCell(parameterDesign));
  auto* unused = SNLDesign::create(library, SNLDesign::Type::Primitive);
  SNLScalarTerm::create(unused, SNLTerm::Direction::Input);
  SNLScalarTerm::create(unused, SNLTerm::Direction::Input);
  SNLScalarTerm::create(unused, SNLTerm::Direction::Input);
  SNLScalarTerm::create(unused, SNLTerm::Direction::Output);
  SNLScalarTerm::create(unused, SNLTerm::Direction::Output);
  // Dependency metadata says three inputs, but these masks ignore the third.
  SNLDesignModeling::setTruthTables(unused, {SNLTruthTable(3, 0x66, {7}), SNLTruthTable(3, 0x88, {7})});
  EXPECT_FALSE(SNLDesignModeling::getAdderCell(unused));
}
