// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include "NLDB.h"
#include "NLDB0.h"
#include "NLException.h"
#include "NLLibrary.h"
#include "NLUniverse.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLInstParameter.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"
#include "SNLRTLPrimitives.h"
#include "SNLHDLMuxSelection.h"
#include "../vhdl/VHDLTestUtils.h"
#include "SNLVRLDumper.h"
#include "SNLSVConstructor.h"
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

using namespace naja::NL;

class SNLRTLPrimitivesTest: public ::testing::Test {
  protected:
    void SetUp() override {
      auto* db = NLDB::create(NLUniverse::create());
      library_ = NLLibrary::create(db, NLLibrary::Type::Standard);
      design_ = SNLDesign::create(library_, NLName("top"));
    }
    void TearDown() override { NLUniverse::get()->destroy(); }
    NLLibrary* library_ {};
    SNLDesign* design_ {};
};

TEST_F(SNLRTLPrimitivesTest, ROMStoresInstanceContentsAndPreservesBitOrder) {
  auto* zero = SNLScalarNet::create(design_); zero->setType(SNLNet::Type::Assign0);
  auto* one = SNLScalarNet::create(design_); one->setType(SNLNet::Type::Assign1);
  auto* x = SNLScalarNet::create(design_); x->setType(SNLNet::Type::AssignX);
  auto* z = SNLScalarNet::create(design_); z->setType(SNLNet::Type::AssignZ);
  auto* address = SNLBusNet::create(design_, 4, 5);
  auto* output = SNLBusNet::create(design_, 7, 9);
  SNLRTLPrimitives::Bits data{one,zero,one, zero,one,one, one,one,zero};
  SNLRTLPrimitives::Bits select{address->getBit(5),address->getBit(4)};
  auto* rom = SNLRTLPrimitives::createROM(design_, data, select, output);
  const NLDB0::MemorySignature expected{3,3,2,1,0};
  EXPECT_EQ(expected, NLDB0::getMemorySignature(rom));
  EXPECT_EQ("9'h0f5", rom->getInstParameter(NLName("INIT"))->getValue());
  EXPECT_EQ("1", rom->getInstParameter(NLName("INIT_ENABLE"))->getValue());
  EXPECT_EQ(address->getBit(5), rom->getInstTerm(NLDB0::getMemoryReadAddress(rom->getModel())->getBit(0))->getNet());
  EXPECT_EQ(output->getBit(9), rom->getInstTerm(NLDB0::getMemoryReadData(rom->getModel())->getBit(0))->getNet());
  data[0] = x; data[1] = z;
  auto* other = SNLRTLPrimitives::createROM(design_, data, select, SNLBusNet::create(design_,2,0));
  EXPECT_EQ(rom->getModel(), other->getModel());
  EXPECT_EQ("9'b0111101zx", other->getInstParameter(NLName("INIT"))->getValue());
  const auto count = design_->getInstances().size();
  data[0] = address->getBit(4);
  EXPECT_THROW(SNLRTLPrimitives::createROM(design_, data, select, output), NLException);
  EXPECT_EQ(count, design_->getInstances().size());
}

TEST_F(SNLRTLPrimitivesTest, MuxPreservesReorderedInputsAndAscendingOutput) {
  auto* select = SNLScalarNet::create(design_);
  auto* a = SNLBusNet::create(design_, 7, 4);
  auto* b = SNLBusNet::create(design_, 2, 5);
  auto* out = SNLBusNet::create(design_, 10, 13);
  SNLRTLPrimitives::Bits aBits {a->getBit(6), a->getBit(4), a->getBit(7), a->getBit(5)};
  SNLRTLPrimitives::Bits bBits {b->getBit(5), b->getBit(4), b->getBit(3), b->getBit(2)};
  auto* instance = SNLRTLPrimitives::createMux(design_, select, aBits, bBits, out);
  auto* model = NLDB0::getOrCreateMux2(4);
  ASSERT_EQ(model, instance->getModel());
  EXPECT_EQ(select, instance->getInstTerm(NLDB0::getMux2Select(model))->getNet());
  for (NLID::Bit bit = 0; bit < 4; ++bit) {
    EXPECT_EQ(aBits[bit], instance->getInstTerm(NLDB0::getMux2InputA(model)->getBit(bit))->getNet());
    EXPECT_EQ(bBits[bit], instance->getInstTerm(NLDB0::getMux2InputB(model)->getBit(bit))->getNet());
    EXPECT_EQ(out->getBit(13 - bit),
      instance->getInstTerm(NLDB0::getMux2Output(model)->getBit(bit))->getNet());
  }
}

TEST_F(SNLRTLPrimitivesTest, MuxAcceptsScalarOutputAndConstantInput) {
  auto* select = SNLScalarNet::create(design_);
  auto* a = SNLScalarNet::create(design_);
  a->setType(SNLNet::Type::Assign0);
  auto* b = SNLScalarNet::create(design_);
  auto* out = SNLScalarNet::create(design_);
  auto* instance = SNLRTLPrimitives::createMux(design_, select, {a}, {b}, out);
  EXPECT_EQ(a, instance->getInstTerm(NLDB0::getMux2InputA()->getBit(0))->getNet());
  EXPECT_EQ(out, instance->getInstTerm(NLDB0::getMux2Output()->getBit(0))->getNet());
}

TEST_F(SNLRTLPrimitivesTest, DFFAcceptsOneBitBusesWithoutFrontendState) {
  auto* clock = SNLScalarNet::create(design_);
  auto* data = SNLBusNet::create(design_, 7, 7);
  auto* out = SNLBusNet::create(design_, -2, -2);
  auto* instance = SNLRTLPrimitives::createDFF(design_, clock, data, out);
  EXPECT_EQ(NLDB0::getDFF(), instance->getModel());
  EXPECT_EQ(clock, instance->getInstTerm(NLDB0::getDFFClock())->getNet());
  EXPECT_EQ(data->getBit(7), instance->getInstTerm(NLDB0::getDFFData())->getNet());
  EXPECT_EQ(out->getBit(-2), instance->getInstTerm(NLDB0::getDFFOutput())->getNet());
}

TEST_F(SNLRTLPrimitivesTest, DFFEUsesCanonicalActiveHighEnableModel) {
  auto* clock = SNLScalarNet::create(design_);
  auto* data = SNLScalarNet::create(design_);
  auto* enable = SNLScalarNet::create(design_);
  auto* out = SNLScalarNet::create(design_);
  auto* instance = SNLRTLPrimitives::createDFFE(
      design_, clock, data, enable, out);
  EXPECT_EQ(NLDB0::getDFFE(), instance->getModel());
  EXPECT_EQ(clock, instance->getInstTerm(NLDB0::getDFFEClock())->getNet());
  EXPECT_EQ(data, instance->getInstTerm(NLDB0::getDFFEData())->getNet());
  EXPECT_EQ(enable, instance->getInstTerm(NLDB0::getDFFEEnable())->getNet());
  EXPECT_EQ(out, instance->getInstTerm(NLDB0::getDFFEOutput())->getNet());
}

TEST_F(SNLRTLPrimitivesTest, DFFSRUsesCanonicalSynchronousResetModel) {
  auto* clock = SNLScalarNet::create(design_);
  auto* data = SNLScalarNet::create(design_);
  auto* reset = SNLScalarNet::create(design_);
  auto* out = SNLScalarNet::create(design_);
  auto* instance = SNLRTLPrimitives::createDFFSR(
      design_, clock, data, reset, out);
  EXPECT_EQ(NLDB0::getDFFSR(), instance->getModel());
  EXPECT_EQ(clock, instance->getInstTerm(NLDB0::getDFFSRClock())->getNet());
  EXPECT_EQ(data, instance->getInstTerm(NLDB0::getDFFSRData())->getNet());
  EXPECT_EQ(reset, instance->getInstTerm(NLDB0::getDFFSRReset())->getNet());
  EXPECT_EQ(out, instance->getInstTerm(NLDB0::getDFFSROutput())->getNet());
}

TEST_F(SNLRTLPrimitivesTest, DFFSREUsesCanonicalResetAndEnableModel) {
  auto* clock = SNLScalarNet::create(design_);
  auto* data = SNLScalarNet::create(design_);
  auto* enable = SNLScalarNet::create(design_);
  auto* reset = SNLScalarNet::create(design_);
  auto* out = SNLScalarNet::create(design_);
  auto* instance = SNLRTLPrimitives::createDFFSRE(
      design_, clock, data, enable, reset, out);
  auto* model = NLDB0::getDFFSRE();
  EXPECT_EQ(model, instance->getModel());
  EXPECT_EQ(clock, instance->getInstTerm(model->getScalarTerm(NLName("C")))->getNet());
  EXPECT_EQ(data, instance->getInstTerm(model->getScalarTerm(NLName("D")))->getNet());
  EXPECT_EQ(enable, instance->getInstTerm(model->getScalarTerm(NLName("E")))->getNet());
  EXPECT_EQ(reset, instance->getInstTerm(model->getScalarTerm(NLName("R")))->getNet());
  EXPECT_EQ(out, instance->getInstTerm(model->getScalarTerm(NLName("Q")))->getNet());
}

TEST_F(SNLRTLPrimitivesTest, GatesUseCanonicalModelsAndCallerOutput) {
  auto* a = SNLScalarNet::create(design_);
  auto* b = SNLScalarNet::create(design_);
  auto* andOut = SNLScalarNet::create(design_);
  auto* notOut = SNLScalarNet::create(design_);
  auto* andInstance = SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::And, {a, b}, andOut);
  auto* andModel = NLDB0::getOrCreateNInputScalarGate(NLDB0::GateType::And, 2);
  EXPECT_EQ(andInstance->getModel(), andModel);
  EXPECT_EQ(andInstance->getInstTerm(
                NLDB0::getScalarGateNTerms(andModel)->getBitAtPosition(0))->getNet(), a);
  EXPECT_EQ(andInstance->getInstTerm(
                NLDB0::getScalarGateNTerms(andModel)->getBitAtPosition(1))->getNet(), b);
  EXPECT_EQ(andInstance->getInstTerm(NLDB0::getScalarGateSingleTerm(andModel))->getNet(), andOut);

  auto* notInstance = SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::Not, {andOut}, notOut);
  auto* notModel = NLDB0::getOrCreateNOutputScalarGate(NLDB0::GateType::Not, 1);
  EXPECT_EQ(notInstance->getModel(), notModel);
  EXPECT_EQ(notInstance->getInstTerm(NLDB0::getScalarGateSingleTerm(notModel))->getNet(), andOut);
  EXPECT_EQ(notInstance->getInstTerm(
                NLDB0::getScalarGateNTerms(notModel)->getBitAtPosition(0))->getNet(), notOut);
}

TEST_F(SNLRTLPrimitivesTest, BitwiseGateMapsRightmostBitsToHardwarePositionZero) {
  auto* input = SNLBusNet::create(design_, -1, 2);
  auto* output = SNLBusNet::create(design_, 5, 2);
  const auto instances = SNLRTLPrimitives::createScalarBitwiseGates(
      design_, SNLRTLPrimitives::GateKind::Buf, {input}, output);
  ASSERT_EQ(instances.size(), 4);
  auto* model = NLDB0::getOrCreateNOutputScalarGate(NLDB0::GateType::Buf, 1);
  for (size_t position = 0; position < instances.size(); ++position) {
    auto* instance = instances[position];
    EXPECT_EQ(instance->getModel(), model);
    EXPECT_EQ(instance->getInstTerm(NLDB0::getScalarGateSingleTerm(model))->getNet(),
              input->getBitAtPosition(3 - position));
    EXPECT_EQ(instance->getInstTerm(
                  NLDB0::getScalarGateNTerms(model)->getBitAtPosition(0))->getNet(),
              output->getBitAtPosition(3 - position));
  }
}

TEST_F(SNLRTLPrimitivesTest, RejectsInvalidInputsBeforeCreatingInstances) {
  auto* bit = SNLScalarNet::create(design_);
  auto* bus = SNLBusNet::create(design_, 1, 0);
  auto* other = SNLDesign::create(library_, NLName("other"));
  auto* foreign = SNLScalarNet::create(other);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {}, {}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {bit}, {bit, bit}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, nullptr, {bit}, {bit}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {nullptr}, {bit}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {bit}, {foreign}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {bit}, {bit}, bus), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createMux(design_, bit, {bit}, {bit}, foreign), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFF(nullptr, bit, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFF(design_, bit, bus, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFF(design_, foreign, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFF(design_, bit, bit, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFE(nullptr, bit, bit, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFE(design_, bit, bus, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFE(design_, bit, bit, foreign, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFE(design_, bit, bit, bit, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSR(nullptr, bit, bit, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSR(design_, bit, bus, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSR(design_, bit, bit, foreign, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSR(design_, bit, bit, bit, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSRE(nullptr, bit, bit, bit, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSRE(design_, bit, bus, bit, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSRE(design_, bit, bit, foreign, bit, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSRE(design_, bit, bit, bit, foreign, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createDFFSRE(design_, bit, bit, bit, bit, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::And, {}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::Not, {bit, bit}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::And, {bit, foreign}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarGate(
      design_, SNLRTLPrimitives::GateKind::And, {bit}, bus), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarGate(
      design_, static_cast<SNLRTLPrimitives::GateKind>(-1), {bit}, bit), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createScalarBitwiseGates(
      design_, SNLRTLPrimitives::GateKind::And, {bus, bit}, bus), NLException);
  EXPECT_TRUE(design_->getInstances().empty());
}

TEST_F(SNLRTLPrimitivesTest, AssignRejectsInvalidNetsBeforeCreatingInstances) {
  auto* input = SNLBusNet::create(design_, 3, 0);
  auto* output = SNLBusNet::create(design_, 0, 3);
  auto* scalar = SNLScalarNet::create(design_);
  auto* other = SNLDesign::create(library_, NLName("other"));
  auto* foreign = SNLBusNet::create(other, 3, 0);
  EXPECT_THROW(SNLRTLPrimitives::createAssign(design_, nullptr, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createAssign(design_, input, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createAssign(design_, scalar, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createAssign(design_, foreign, output), NLException);
  EXPECT_TRUE(design_->getInstances().empty());
  const auto instances = SNLRTLPrimitives::createAssign(design_, input, output);
  ASSERT_EQ(instances.size(), 4);
  for (size_t position = 0; position < instances.size(); ++position) {
    EXPECT_EQ(instances[position]->getModel(), NLDB0::getAssign());
    EXPECT_EQ(instances[position]->getInstTerm(NLDB0::getAssignInput())->getNet(), input->getBit(position));
    EXPECT_EQ(instances[position]->getInstTerm(NLDB0::getAssignOutput())->getNet(), output->getBit(3 - position));
  }
}

TEST_F(SNLRTLPrimitivesTest, VectorUpdateFactoryPreservesBitOrderAndValidatesInputs) {
  auto* base = SNLBusNet::create(design_, 7, 0);
  auto* data = SNLBusNet::create(design_, 2, 0);
  auto* offset = SNLBusNet::create(design_, 39, 0);
  auto* enable = SNLScalarNet::create(design_);
  auto* output = SNLBusNet::create(design_, 0, 7);
  SNLRTLPrimitives::Bits b, d, a;
  for (unsigned bit = 0; bit < 8; ++bit) b.push_back(base->getBit(bit));
  for (unsigned bit = 0; bit < 3; ++bit) d.push_back(data->getBit(bit));
  for (unsigned bit = 0; bit < 40; ++bit) a.push_back(offset->getBit(bit));
  auto* instance = SNLRTLPrimitives::createVectorUpdate(design_, b, d, a, true, enable, output);
  auto* model = instance->getModel();
  EXPECT_EQ((NLDB0::VectorUpdateSignature{8, 3, 40, true}), NLDB0::getVectorUpdateSignature(instance));
  for (unsigned bit = 0; bit < 8; ++bit) {
    EXPECT_EQ(b[bit], instance->getInstTerm(NLDB0::getVectorUpdateBase(model)->getBit(bit))->getNet());
    EXPECT_EQ(output->getBit(7-bit),
        instance->getInstTerm(NLDB0::getVectorUpdateOutput(model)->getBit(bit))->getNet());
  }
  const auto count = design_->getInstances().size();
  EXPECT_THROW(SNLRTLPrimitives::createVectorUpdate(design_, {}, d, a, true, enable, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createVectorUpdate(design_, b, {}, a, true, enable, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createVectorUpdate(design_, b, d, {}, true, enable, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createVectorUpdate(design_, b, d, a, true, nullptr, output), NLException);
  auto foreign = b;
  auto* other = SNLDesign::create(library_, NLName("other"));
  foreign[0] = SNLScalarNet::create(other);
  EXPECT_THROW(SNLRTLPrimitives::createVectorUpdate(design_, foreign, d, a, true, enable, output), NLException);
  EXPECT_EQ(count, design_->getInstances().size());
  SNLInstParameter::create(instance, model->getParameter(NLName("SIGNED")), "0");
  EXPECT_THROW(NLDB0::getVectorUpdateSignature(instance), NLException);
}

TEST_F(SNLRTLPrimitivesTest, VectorSelectFactoryPreservesBitOrderAndValidatesInputs) {
  auto* data = SNLBusNet::create(design_, 7, 0);
  auto* offset = SNLBusNet::create(design_, 79, 0);
  auto* output = SNLBusNet::create(design_, 0, 2);
  SNLRTLPrimitives::Bits d, a;
  for (unsigned bit = 0; bit < 8; ++bit) d.push_back(data->getBit(bit));
  for (unsigned bit = 0; bit < 80; ++bit) a.push_back(offset->getBit(bit));
  auto* instance = SNLRTLPrimitives::createVectorSelect(design_, d, a, true, output);
  auto* model = instance->getModel();
  EXPECT_EQ((NLDB0::VectorSelectSignature{8, 3, 80, true}), NLDB0::getVectorSelectSignature(instance));
  for (unsigned bit = 0; bit < 3; ++bit)
    EXPECT_EQ(output->getBit(2-bit),
        instance->getInstTerm(NLDB0::getVectorSelectOutput(model)->getBit(bit))->getNet());
  const auto count = design_->getInstances().size();
  EXPECT_THROW(SNLRTLPrimitives::createVectorSelect(design_, {}, a, true, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createVectorSelect(design_, d, {}, true, output), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createVectorSelect(design_, d, a, true, nullptr), NLException);
  auto* other = SNLDesign::create(library_, NLName("other_select"));
  d[0] = SNLScalarNet::create(other);
  EXPECT_THROW(SNLRTLPrimitives::createVectorSelect(design_, d, a, true, output), NLException);
  EXPECT_EQ(count, design_->getInstances().size());
  SNLInstParameter::create(instance, model->getParameter(NLName("SIGNED")), "0");
  EXPECT_THROW(NLDB0::getVectorSelectSignature(instance), NLException);
}

TEST_F(SNLRTLPrimitivesTest, PendingMuxSelectionsAllocateOnlyTheFinalMux) {
  using Selection = SNLHDLMuxSelection<unsigned>;
  using Bits = Selection::Bits;
  for (bool commonFalse : {false, true}) for (bool sameGuard : {false, true})
      for (bool identicalBit : {false, true}) for (unsigned width : {1u, 2u, 7u}) {
    auto* design = SNLDesign::create(library_);
    Bits a{SNLScalarNet::create(design)};
    Bits b{SNLScalarNet::create(design)};
    for (unsigned bit = 1; bit < width; ++bit) {
      a.push_back(SNLScalarNet::create(design));
      b.push_back(identicalBit && bit % 2 ? a.back() : SNLScalarNet::create(design));
    }
    auto* guard = SNLScalarNet::create(design);
    unsigned muxCount = 0, gateCount = 0;
    const auto emit = [&](auto* condition, const Bits& no, const Bits& yes, const auto& sources) {
      ++muxCount;
      EXPECT_EQ(32u, sources.size());
      for (unsigned i = 0; i < sources.size(); ++i) EXPECT_EQ(i, sources[i]);
      if (width == 1) {
        auto* output = SNLScalarNet::create(design);
        SNLRTLPrimitives::createMux(design, condition, no, yes, output);
        return Bits{output};
      }
      auto* output = SNLBusNet::create(design, width - 1, 0);
      SNLRTLPrimitives::createMux(design, condition, no, yes, output);
      Bits result;
      for (unsigned bit = 0; bit < width; ++bit) result.push_back(output->getBit(bit));
      return result;
    };
    const auto gate = [&](bool isAnd, auto* left, auto* right, const auto&) {
      ++gateCount;
      EXPECT_EQ(commonFalse, isAnd);
      auto* output = SNLScalarNet::create(design);
      SNLRTLPrimitives::createScalarGate(design, isAnd ? SNLRTLPrimitives::GateKind::And :
          SNLRTLPrimitives::GateKind::Or, {left, right}, output);
      return output;
    };
    auto value = Selection::merge(guard, Selection(a), Selection(b), 0, gate, emit);
    for (unsigned i = 1; i < 32; ++i) {
      auto* next = sameGuard ? guard : SNLScalarNet::create(design);
      value = commonFalse ? Selection::merge(next, Selection(a), std::move(value), i, gate, emit)
          : Selection::merge(next, std::move(value), Selection(b), i, gate, emit);
      EXPECT_EQ(0u, muxCount);
    }
    EXPECT_EQ(width, value.width());
    EXPECT_EQ(width, value.materialize(emit).size());
    EXPECT_EQ(1u, muxCount);
    EXPECT_EQ(sameGuard ? 0u : 31u, gateCount);
    value.materialize(emit);
    EXPECT_EQ(1u, muxCount);
  }
}

TEST_F(SNLRTLPrimitivesTest, PendingMuxSelectionsMaterializeAtFallbackBoundaries) {
  using Selection = SNLHDLMuxSelection<unsigned>;
  using Bits = Selection::Bits;
  const Bits a{SNLScalarNet::create(design_), SNLScalarNet::create(design_)};
  const Bits b{SNLScalarNet::create(design_), SNLScalarNet::create(design_)};
  auto* s = SNLScalarNet::create(design_);
  auto* t = SNLScalarNet::create(design_);
  unsigned emitted = 0;
  const auto emit = [&](auto* condition, const Bits& no, const Bits& yes, const auto&) {
    ++emitted;
    auto* output = SNLBusNet::create(design_, 1, 0);
    SNLRTLPrimitives::createMux(design_, condition, no, yes, output);
    return Bits{output->getBit(0), output->getBit(1)};
  };
  const auto gate = [&](bool, auto*, auto*, const auto&) -> SNLBitNet* {
    ADD_FAILURE() << "fallback must not combine guards";
    return nullptr;
  };
  // A partly identical vector remains private until its owning merge reads it.
  auto partial = Selection::merge(s, Selection(a), Selection({a[0], b[1]}), 0, gate, emit);
  EXPECT_EQ(0u, emitted);
  partial.materialize(emit);
  EXPECT_EQ(1u, emitted);
  // A permuted common arm must not match a whole-vector chain.
  auto inner = Selection::merge(s, Selection(a), Selection(b), 1, gate, emit);
  auto outer = Selection::merge(t, std::move(inner), Selection({b[1], b[0]}), 2, gate, emit);
  EXPECT_EQ(2u, emitted);
  auto shared = outer.materialize(emit);
  EXPECT_EQ(3u, emitted);
  // Once read/shared, even equal values are materialized boundaries.
  auto read = Selection::merge(s, Selection(shared), Selection({b[1], b[0]}), 3, gate, emit);
  read.materialize(emit);
  EXPECT_EQ(4u, emitted);
  // Matching only the changed positions would silently drop the outer update
  // to the position that was identical in the inner selection.
  auto mixed = Selection::merge(s, Selection(a), Selection({a[0], b[1]}), 4, gate, emit);
  auto changedCommon = Selection::merge(t, std::move(mixed), Selection(b), 5, gate, emit);
  EXPECT_EQ(5u, emitted);
  changedCommon.materialize(emit);
  EXPECT_EQ(6u, emitted);
}

TEST_F(SNLRTLPrimitivesTest, WordBitwiseEquivalenceAndVerilogRoundTrip) {
  using K = SNLRTLPrimitives::GateKind;
  std::mt19937_64 random(17);
  for (auto kind : {K::And, K::Nand, K::Or, K::Nor, K::Xor, K::Xnor, K::Buf, K::Not}) {
    const bool unary = kind == K::Buf || kind == K::Not;
    for (size_t operands : unary ? std::vector<size_t>{1} : std::vector<size_t>{2, 3}) {
      for (size_t width : {1u, 4u, 33u}) {
        auto* design = SNLDesign::create(library_, NLName("word_test"));
        std::vector<SNLNet*> inputs;
        for (size_t operand = 0; operand < operands; ++operand) {
          auto name = NLName("a" + std::to_string(operand));
          auto* net = SNLBusNet::create(design, width - 1, 0, name);
          SNLBusTerm::create(design, SNLTerm::Direction::Input, width - 1, 0, name)->setNet(net);
          inputs.push_back(net);
        }
        auto* y = SNLBusNet::create(design, width - 1, 0, NLName("y"));
        SNLBusTerm::create(design, SNLTerm::Direction::Output, width - 1, 0, NLName("y"))->setNet(y);
        auto* word = SNLRTLPrimitives::createWordBitwiseGate(design, kind, inputs, y);
        EXPECT_TRUE(NLDB0::isWordBitwiseGate(word->getModel()));
        const auto path = std::filesystem::path(BITWISE_TEST_PATH) / "bitwise_roundtrip.v";
        {
          std::ofstream out(path);
          SNLVRLDumper dumper;
          dumper.dumpDesign(design, out);
        }
        auto* reloadedLibrary = NLLibrary::create(library_->getDB());
        SNLSVConstructor constructor(reloadedLibrary);
        ASSERT_NO_THROW(constructor.construct(path));
        auto* reloaded = reloadedLibrary->getSNLDesign(NLName("word_test"));
        ASSERT_NE(nullptr, reloaded);
        const auto reloadedNet = [&](const NLName& name, size_t bit) -> SNLBitNet* {
          auto* term = reloaded->getTerm(name);
          if (auto* scalar = dynamic_cast<SNLScalarTerm*>(term)) return scalar->getNet();
          return static_cast<SNLBusTerm*>(term)->getBit(bit)->getNet();
        };
        auto* z = SNLBusNet::create(design, width - 1, 0);
        SNLRTLPrimitives::createScalarBitwiseGates(design, kind, inputs, z);
        const size_t inputBits = width * operands;
        const size_t samples = inputBits <= 12 ? (size_t(1) << inputBits) : 256;
        for (size_t sample = 0; sample < samples; ++sample) {
          std::unordered_map<SNLBitNet*, bool> values, reloadedValues;
          std::unordered_set<SNLBitNet*> visiting, reloadedVisiting;
          for (size_t operand = 0; operand < operands; ++operand) {
            for (size_t bit = 0; bit < width; ++bit) {
              const bool value = inputBits <= 12 ? (sample >> (operand * width + bit)) & 1 : random() & 1;
              values[static_cast<SNLBusNet*>(inputs[operand])->getBit(bit)] = value;
              reloadedValues[reloadedNet(NLName("a" + std::to_string(operand)), bit)] = value;
            }
          }
          for (size_t bit = 0; bit < width; ++bit) {
            const auto expected = test::evaluateRTL(z->getBit(bit), values, visiting);
            EXPECT_EQ(expected, test::evaluateRTL(y->getBit(bit), values, visiting));
            EXPECT_EQ(expected, test::evaluateRTL(reloadedNet(NLName("y"), bit),
                reloadedValues, reloadedVisiting));
          }
        }
        reloadedLibrary->destroy();
        design->destroy();
        std::filesystem::remove(path);
      }
    }
  }
}

TEST_F(SNLRTLPrimitivesTest, WordBitwiseHardwareOrderAndValidation) {
  auto* a = SNLBusNet::create(design_, -1, 2);
  auto* b = SNLBusNet::create(design_, 6, 3);
  auto* y = SNLBusNet::create(design_, 5, 2);
  auto* instance = SNLRTLPrimitives::createWordBitwiseGate(design_, SNLRTLPrimitives::GateKind::And, {a, b}, y);
  auto* model = instance->getModel();
  for (size_t position = 0; position < 4; ++position) {
    EXPECT_EQ(a->getBitAtPosition(3 - position), instance->getInstTerm(NLDB0::getWordBitwiseGateOperand(model, 0)->getBit(position))->getNet());
    EXPECT_EQ(b->getBitAtPosition(3 - position), instance->getInstTerm(NLDB0::getWordBitwiseGateOperand(model, 1)->getBit(position))->getNet());
    EXPECT_EQ(y->getBitAtPosition(3 - position), instance->getInstTerm(NLDB0::getWordBitwiseGateOutput(model)->getBit(position))->getNet());
  }
  const auto count = design_->getInstances().size();
  using K = SNLRTLPrimitives::GateKind;
  auto* bit = SNLScalarNet::create(design_);
  auto* other = SNLDesign::create(library_);
  auto* foreign = SNLBusNet::create(other, 3, 0);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a, bit}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a, foreign}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a, nullptr}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a, b}, nullptr), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K::Not, {a, b}, y), NLException);
  EXPECT_THROW(SNLRTLPrimitives::createWordBitwiseGate(design_, K(99), {a, b}, y), NLException);
  EXPECT_EQ(count, design_->getInstances().size());
}

TEST_F(SNLRTLPrimitivesTest, WordBitwiseDumpHandlesDisconnectedPins) {
  auto* a = SNLBusNet::create(design_, 3, 0);
  auto* b = SNLBusNet::create(design_, 3, 0);
  auto* y = SNLBusNet::create(design_, 3, 0);
  auto* instance = SNLRTLPrimitives::createWordBitwiseGate(design_, SNLRTLPrimitives::GateKind::And, {a, b}, y);
  auto* model = instance->getModel();
  instance->getInstTerm(NLDB0::getWordBitwiseGateOperand(model, 0)->getBit(2))->setNet(nullptr);
  instance->getInstTerm(NLDB0::getWordBitwiseGateOutput(model)->getBit(1))->setNet(nullptr);
  std::ostringstream stream;
  SNLVRLDumper dumper;
  ASSERT_NO_THROW(dumper.dumpDesign(design_, stream));
  EXPECT_NE(std::string::npos, stream.str().find("assign "));
  EXPECT_NE(std::string::npos, stream.str().find(" & "));
  EXPECT_NE(std::string::npos, stream.str().find("wire "));
}

TEST_F(SNLRTLPrimitivesTest, ConstructorCompatibilityAliasesKeepTermShape) {
  auto* a = SNLScalarNet::create(design_);
  auto* b = SNLScalarNet::create(design_);
  using K = SNLRTLPrimitives::GateKind;
  auto* scalar = SNLRTLPrimitives::createScalarGate(design_, K::And, {a, b}, SNLScalarNet::create(design_));
  auto* oldScalar = SNLRTLPrimitives::createGate(design_, K::And, {a, b}, SNLScalarNet::create(design_));
  EXPECT_EQ(scalar->getModel(), oldScalar->getModel());
  auto* word = SNLRTLPrimitives::createWordBitwiseGate(design_, K::And, {a, b}, SNLScalarNet::create(design_));
  auto* oldWord = SNLRTLPrimitives::createBitwiseGate(design_, K::And, {a, b}, SNLScalarNet::create(design_));
  EXPECT_EQ(word->getModel(), oldWord->getModel());
  EXPECT_NE(scalar->getModel(), word->getModel());
  EXPECT_EQ(a, oldWord->getInstTerm(NLDB0::getWordBitwiseGateOperand(word->getModel(), 0)->getBit(0))->getNet());
  EXPECT_EQ(b, oldWord->getInstTerm(NLDB0::getWordBitwiseGateOperand(word->getModel(), 1)->getBit(0))->getNet());
  EXPECT_EQ(1u, NLDB0::getWordBitwiseGateOutput(word->getModel())->getWidth());
}
