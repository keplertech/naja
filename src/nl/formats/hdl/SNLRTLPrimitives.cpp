// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "SNLRTLPrimitives.h"

#include <algorithm>
#include <unordered_set>
#include "NLDB0.h"
#include "NLException.h"
#include "SNLBitNet.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstParameter.h"
#include "SNLInstTerm.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"

namespace naja::NL {

namespace {

bool validNet(SNLDesign* design, SNLNet* net, size_t width) {
  return design && net && net->getDesign() == design &&
    static_cast<size_t>(net->getWidth()) == width;
}

void connectBits(
  SNLInstance* instance, SNLBusTerm* term, const SNLRTLPrimitives::Bits& bits) {
  SNLInstance::Terms terms;
  terms.reserve(bits.size());
  // Canonical bus terminals are [width-1:0].
  for (size_t bit = 0; bit < bits.size(); ++bit) {
    terms.push_back(term->getBit(static_cast<NLID::Bit>(bit)));
  }
  instance->setTermsNets(terms, bits);
}

NLDB0::GateType gateType(SNLRTLPrimitives::GateKind kind) {
  switch (kind) {
    case SNLRTLPrimitives::GateKind::And: return NLDB0::GateType::And;
    case SNLRTLPrimitives::GateKind::Nand: return NLDB0::GateType::Nand;
    case SNLRTLPrimitives::GateKind::Or: return NLDB0::GateType::Or;
    case SNLRTLPrimitives::GateKind::Nor: return NLDB0::GateType::Nor;
    case SNLRTLPrimitives::GateKind::Xor: return NLDB0::GateType::Xor;
    case SNLRTLPrimitives::GateKind::Xnor: return NLDB0::GateType::Xnor;
    case SNLRTLPrimitives::GateKind::Buf: return NLDB0::GateType::Buf;
    case SNLRTLPrimitives::GateKind::Not: return NLDB0::GateType::Not;
  }
  throw NLException("SNLRTLPrimitives: invalid gate kind");
}

SNLBitNet* bitAtHardwarePosition(SNLNet* net, size_t position) {
  if (auto* bit = dynamic_cast<SNLBitNet*>(net))
    return position == 0 ? bit : nullptr;
  auto* bus = dynamic_cast<SNLBusNet*>(net);
  if (!bus || position >= static_cast<size_t>(bus->getWidth()))
    return nullptr;  // LCOV_EXCL_LINE: caller validates matching net widths.
  return bus->getBitAtPosition(static_cast<size_t>(bus->getWidth()) - 1 - position);
}

}  // namespace

SNLInstance* SNLRTLPrimitives::createArithmetic(
  SNLDesign* design, ArithmeticKind kind, const Bits& a, const Bits& b, const Bits& output) {
  const auto valid = [&](const Bits& bits) {
    return bits.size() == output.size() && std::all_of(bits.begin(), bits.end(),
        [design](auto* bit) { return validNet(design, bit, 1); });
  };
  if (output.empty() || !valid(a) || !valid(b) || !valid(output))
    throw NLException("SNLRTLPrimitives::createArithmetic: invalid nets or widths");
  const bool multiply = kind == ArithmeticKind::Multiply;
  auto* model = multiply ? NLDB0::getOrCreateMultiply(output.size()) :
      NLDB0::getOrCreateAddSub(output.size(), kind == ArithmeticKind::Subtract);
  auto* instance = SNLInstance::create(design, model);
  connectBits(instance, multiply ? NLDB0::getMultiplyInputA(model) : NLDB0::getAddSubInputA(model), a);
  connectBits(instance, multiply ? NLDB0::getMultiplyInputB(model) : NLDB0::getAddSubInputB(model), b);
  connectBits(instance, multiply ? NLDB0::getMultiplyOutput(model) : NLDB0::getAddSubOutput(model), output);
  return instance;
}

namespace {

using Bits = SNLRTLPrimitives::Bits;
using GateKind = SNLRTLPrimitives::GateKind;

struct ArithmeticCell {
  SNLInstance* instance;
  Bits a, b, y;
};

ArithmeticCell readArithmetic(SNLInstance* instance) {
  auto* model = instance->getModel();
  const bool multiply = NLDB0::isMultiply(model);
  const auto width = multiply ? NLDB0::getMultiplyWidth(instance) : NLDB0::getAddSubWidth(instance);
  auto read = [&](SNLBusTerm* term) {
    Bits bits;
    for (size_t bit = 0; bit < width; ++bit) {
      auto* net = instance->getInstTerm(term->getBit(bit))->getNet();
      if (term->getDirection() == SNLTerm::Direction::Input &&
          (!net || net->isConstantX() || net->isConstantZ()))
        throw NLException("lowerArithmetic requires connected binary operands");
      bits.push_back(net);
    }
    return bits;
  };
  return {instance,
      read(multiply ? NLDB0::getMultiplyInputA(model) : NLDB0::getAddSubInputA(model)),
      read(multiply ? NLDB0::getMultiplyInputB(model) : NLDB0::getAddSubInputB(model)),
      read(multiply ? NLDB0::getMultiplyOutput(model) : NLDB0::getAddSubOutput(model))};
}

class ArithmeticLowering {
 public:
  explicit ArithmeticLowering(SNLDesign* design): design_(design) {}

  void lower(const ArithmeticCell& cell) {
    auto* model = cell.instance->getModel();
    if (NLDB0::isMultiply(model)) {
      multiply(cell.a, cell.b, cell.y);
    } else {
      add(cell.a, cell.b, cell.y, NLDB0::isSubtract(model));
    }
    cell.instance->destroy();
  }

 private:
  SNLBitNet* constant(bool value) {
    auto*& net = value ? one_ : zero_;
    if (!net) {
      net = SNLScalarNet::create(design_);
      net->setType(value ? SNLNet::Type::Assign1 : SNLNet::Type::Assign0);
    }
    return net;
  }

  void add(const Bits& a, const Bits& b, const Bits& y, bool subtract) {
    auto* carry = constant(subtract);
    for (size_t i = 0; i < a.size(); ++i) {
      auto* rhs = b[i];
      if (subtract) {
        auto* inverted = SNLScalarNet::create(design_);
        SNLRTLPrimitives::createWordBitwiseGate(design_, GateKind::Not, {rhs}, inverted);
        rhs = inverted;
      }
      auto* next = i + 1 < a.size() ? SNLScalarNet::create(design_) : nullptr;
      auto* fa = SNLInstance::create(design_, NLDB0::getFA());
      fa->setTermNet(NLDB0::getFAInputA(), a[i]);
      fa->setTermNet(NLDB0::getFAInputB(), rhs);
      fa->setTermNet(NLDB0::getFAInputCI(), carry);
      if (y[i]) fa->setTermNet(NLDB0::getFAOutputS(), y[i]);
      if (next) fa->setTermNet(NLDB0::getFAOutputCO(), next);
      carry = next;
    }
  }

  void multiply(const Bits& a, const Bits& b, const Bits& y) {
    // Drop partial products above the result width and skip zero rows.
    auto* zero = constant(false);
    Bits product;
    for (size_t shift = 0; shift < b.size(); ++shift) {
      if (b[shift]->isConstant0()) continue;
      Bits row(y.size(), zero);
      for (size_t i = shift; i < y.size(); ++i) {
        auto* bit = a[i - shift];
        if (bit->isConstant0()) continue;
        if (b[shift]->isConstant1()) row[i] = bit;
        else if (bit->isConstant1()) row[i] = b[shift];
        else {
          row[i] = SNLScalarNet::create(design_);
          SNLRTLPrimitives::createWordBitwiseGate(design_, GateKind::And, {bit, b[shift]}, row[i]);
        }
      }
      if (std::all_of(row.begin(), row.end(), [zero](auto* bit) { return bit == zero; })) continue;
      if (product.empty()) {
        product = std::move(row);
      } else {
        Bits sum(y.size());
        for (auto*& bit : sum) bit = SNLScalarNet::create(design_);
        add(product, row, sum, false);
        product = std::move(sum);
      }
    }
    for (size_t i = 0; i < y.size(); ++i)
      if (y[i]) SNLRTLPrimitives::createAssign(design_, product.empty() ? zero : product[i], y[i]);
  }

  SNLDesign* design_;
  SNLBitNet* zero_ = nullptr;
  SNLBitNet* one_ = nullptr;
};

}  // namespace

size_t SNLRTLPrimitives::lowerArithmetic(SNLDesign* design) {
  if (!design) throw NLException("lowerArithmetic requires a design");
  // Validate the entire hierarchy before editing. Traverse in instance order,
  // using the set only for membership when models are shared.
  std::vector<SNLDesign*> designs{design};
  std::unordered_set<SNLDesign*> visited{design};
  std::vector<ArithmeticCell> cells;
  for (size_t i = 0; i < designs.size(); ++i) {
    for (auto* instance : designs[i]->getInstances()) {
      auto* model = instance->getModel();
      if (NLDB0::isAddSub(model) || NLDB0::isMultiply(model))
        cells.push_back(readArithmetic(instance));
      else if (!model->isLeaf() && visited.insert(model).second)
        designs.push_back(model);
    }
  }
  size_t index = 0;
  for (auto* current : designs) {
    ArithmeticLowering lowering(current);
    while (index < cells.size() && cells[index].instance->getDesign() == current)
      lowering.lower(cells[index++]);
  }
  return cells.size();
}

SNLInstance* SNLRTLPrimitives::createVectorSelect(
  SNLDesign* design, const Bits& data, const Bits& offset, bool isSigned, SNLNet* output) {
  const auto validBits = [design](const Bits& bits) {
    return !bits.empty() && std::all_of(bits.begin(), bits.end(),
        [design](auto* bit) { return validNet(design, bit, 1); });
  };
  if (!output || !validBits(data) || !validBits(offset) ||
      !validNet(design, output, output->getWidth()))
    throw NLException("SNLRTLPrimitives::createVectorSelect: invalid nets or widths");
  auto* model = NLDB0::getOrCreateVectorSelect(
      {data.size(), size_t(output->getWidth()), offset.size(), isSigned});
  auto* instance = SNLInstance::create(design, model);
  connectBits(instance, NLDB0::getVectorSelectData(model), data);
  connectBits(instance, NLDB0::getVectorSelectOffset(model), offset);
  instance->setTermNet(NLDB0::getVectorSelectOutput(model), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createVectorUpdate(
  SNLDesign* design, const Bits& base, const Bits& data, const Bits& offset,
  bool isSigned, SNLBitNet* enable, SNLNet* output) {
  const auto validBits = [design](const Bits& bits) {
    return !bits.empty() && std::all_of(bits.begin(), bits.end(),
        [design](auto* bit) { return validNet(design, bit, 1); });
  };
  if (!validBits(base) || !validBits(data) || !validBits(offset) ||
      !validNet(design, enable, 1) || !validNet(design, output, base.size()))
    throw NLException("SNLRTLPrimitives::createVectorUpdate: invalid nets or widths");
  auto* model = NLDB0::getOrCreateVectorUpdate({base.size(), data.size(), offset.size(), isSigned});
  auto* instance = SNLInstance::create(design, model);
  connectBits(instance, NLDB0::getVectorUpdateBase(model), base);
  connectBits(instance, NLDB0::getVectorUpdateData(model), data);
  connectBits(instance, NLDB0::getVectorUpdateOffset(model), offset);
  instance->setTermNet(NLDB0::getVectorUpdateEnable(model), enable);
  instance->setTermNet(NLDB0::getVectorUpdateOutput(model), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createROM(
  SNLDesign* design, const Bits& data, const Bits& address, SNLNet* output) {
  const auto width = output ? static_cast<size_t>(output->getWidth()) : 0;
  const auto validBits = [design](const Bits& bits) {
    return std::all_of(bits.begin(), bits.end(), [design](auto* bit) { return validNet(design, bit, 1); });
  };
  if (!width || !validNet(design, output, width) || data.empty() || address.empty() ||
      data.size() % width || !validBits(data) || !validBits(address) ||
      !std::all_of(data.begin(), data.end(), [](auto* bit) { return bit->isConstant(); }))
    throw NLException("SNLRTLPrimitives::createROM: invalid nets, contents or widths");
  std::string contents;
  contents.reserve(data.size());
  for (auto it = data.rbegin(); it != data.rend(); ++it)
    contents.push_back((*it)->isConstant0() ? '0' : (*it)->isConstant1() ? '1' : (*it)->isConstantX() ? 'x' : 'z');
  // Hex is compact for binary images; retain exact X/Z bits in binary images.
  const bool binary = contents.find_first_of("xz") == std::string::npos;
  if (binary) {
    contents.insert(0, (4 - contents.size() % 4) % 4, '0');
    std::string hex;
    for (size_t i = 0; i < contents.size(); i += 4) {
      unsigned digit = 0;
      for (size_t j = 0; j < 4; ++j) digit = 2 * digit + (contents[i+j] == '1');
      hex.push_back("0123456789abcdef"[digit]);
    }
    contents = std::move(hex);
  }
  auto* model = NLDB0::getOrCreateMemory({width, data.size()/width, address.size(), 1, 0});
  auto* instance = SNLInstance::create(design, model);
  for (const auto& name : {"WIDTH", "DEPTH", "ABITS", "RD_PORTS", "WR_PORTS", "RST_ENABLE", "RST_ASYNC", "RST_ACTIVE_LOW"}) {
    auto* parameter = model->getParameter(NLName(name));
    SNLInstParameter::create(instance, parameter, parameter->getValue());
  }
  SNLInstParameter::create(instance, model->getParameter(NLName("INIT_ENABLE")), "1");
  SNLInstParameter::create(instance, model->getParameter(NLName("INIT")),
      std::to_string(data.size()) + (binary ? "'h" : "'b") + contents);
  connectBits(instance, NLDB0::getMemoryReadAddress(model), address);
  instance->setTermNet(NLDB0::getMemoryReadData(model), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createMux(
  SNLDesign* design, SNLBitNet* select,
  const Bits& a, const Bits& b, SNLNet* output) {
  const auto validBits = [design](const Bits& bits) {
    return std::all_of(bits.begin(), bits.end(), [design](auto* bit) {
      return validNet(design, bit, 1);
    });
  };
  if (a.empty() || a.size() != b.size() ||
      !validNet(design, select, 1) || !validNet(design, output, a.size()) ||
      !validBits(a) || !validBits(b)) {
    throw NLException("SNLRTLPrimitives::createMux: invalid nets or widths");
  }
  auto* model = NLDB0::getOrCreateMux2(a.size());
  auto* instance = SNLInstance::create(design, model);
  connectBits(instance, NLDB0::getMux2InputA(model), a);
  connectBits(instance, NLDB0::getMux2InputB(model), b);
  instance->setTermNet(NLDB0::getMux2Select(model), select);
  instance->setTermNet(NLDB0::getMux2Output(model), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createDFF(
  SNLDesign* design, SNLNet* clock, SNLNet* data, SNLNet* output) {
  if (!validNet(design, clock, 1) || !validNet(design, data, 1) ||
      !validNet(design, output, 1)) {
    throw NLException("SNLRTLPrimitives::createDFF: invalid nets or widths");
  }
  auto* instance = SNLInstance::create(design, NLDB0::getDFF());
  instance->setTermNet(NLDB0::getDFFClock(), clock);
  instance->setTermNet(NLDB0::getDFFData(), data);
  instance->setTermNet(NLDB0::getDFFOutput(), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createDFFE(
  SNLDesign* design, SNLNet* clock, SNLNet* data,
  SNLNet* enable, SNLNet* output) {
  if (!validNet(design, clock, 1) || !validNet(design, data, 1) ||
      !validNet(design, enable, 1) || !validNet(design, output, 1)) {
    throw NLException("SNLRTLPrimitives::createDFFE: invalid nets or widths");
  }
  auto* instance = SNLInstance::create(design, NLDB0::getDFFE());
  instance->setTermNet(NLDB0::getDFFEClock(), clock);
  instance->setTermNet(NLDB0::getDFFEData(), data);
  instance->setTermNet(NLDB0::getDFFEEnable(), enable);
  instance->setTermNet(NLDB0::getDFFEOutput(), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createDFFSR(
  SNLDesign* design, SNLNet* clock, SNLNet* data,
  SNLNet* reset, SNLNet* output) {
  if (!validNet(design, clock, 1) || !validNet(design, data, 1) ||
      !validNet(design, reset, 1) || !validNet(design, output, 1)) {
    throw NLException("SNLRTLPrimitives::createDFFSR: invalid nets or widths");
  }
  auto* instance = SNLInstance::create(design, NLDB0::getDFFSR());
  instance->setTermNet(NLDB0::getDFFSRClock(), clock);
  instance->setTermNet(NLDB0::getDFFSRData(), data);
  instance->setTermNet(NLDB0::getDFFSRReset(), reset);
  instance->setTermNet(NLDB0::getDFFSROutput(), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createDFFSRE(
  SNLDesign* design, SNLNet* clock, SNLNet* data,
  SNLNet* enable, SNLNet* reset, SNLNet* output) {
  if (!validNet(design, clock, 1) || !validNet(design, data, 1) ||
      !validNet(design, enable, 1) || !validNet(design, reset, 1) ||
      !validNet(design, output, 1)) {
    throw NLException("SNLRTLPrimitives::createDFFSRE: invalid nets or widths");
  }
  auto* model = NLDB0::getDFFSRE();
  auto* instance = SNLInstance::create(design, model);
  instance->setTermNet(model->getScalarTerm(NLName("C")), clock);
  instance->setTermNet(model->getScalarTerm(NLName("D")), data);
  instance->setTermNet(model->getScalarTerm(NLName("E")), enable);
  instance->setTermNet(model->getScalarTerm(NLName("R")), reset);
  instance->setTermNet(model->getScalarTerm(NLName("Q")), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createWordBitwiseGate(
  SNLDesign* design, GateKind kind,
  const std::vector<SNLNet*>& operands, SNLNet* output) {
  const auto width = output ? size_t(output->getWidth()) : 0;
  if (!width || !validNet(design, output, width) ||
      std::any_of(operands.begin(), operands.end(), [design, width](auto* net) {
        return !validNet(design, net, width);
      }))
    throw NLException("SNLRTLPrimitives::createWordBitwiseGate: invalid nets or widths");
  std::vector<Bits> operandBits(operands.size());
  Bits outputBits;
  for (size_t position = 0; position < width; ++position) {
    for (size_t operand = 0; operand < operands.size(); ++operand)
      operandBits[operand].push_back(bitAtHardwarePosition(operands[operand], position));
    outputBits.push_back(bitAtHardwarePosition(output, position));
  }
  return createWordBitwiseGate(design, kind, operandBits, outputBits);
}

SNLInstance* SNLRTLPrimitives::createWordBitwiseGate(
  SNLDesign* design, GateKind kind,
  const std::vector<Bits>& operands, const Bits& output) {
  const auto validBits = [design, width = output.size()](const Bits& bits) {
    return bits.size() == width && std::all_of(bits.begin(), bits.end(),
        [design](auto* bit) { return validNet(design, bit, 1); });
  };
  if (output.empty() || !validBits(output) ||
      !std::all_of(operands.begin(), operands.end(), validBits))
    throw NLException("SNLRTLPrimitives::createWordBitwiseGate: invalid bits or widths");
  auto* model = NLDB0::getOrCreateWordBitwiseGate(gateType(kind), operands.size(), output.size());
  auto* instance = SNLInstance::create(design, model);
  for (size_t operand = 0; operand < operands.size(); ++operand)
    connectBits(instance, NLDB0::getWordBitwiseGateOperand(model, operand), operands[operand]);
  connectBits(instance, NLDB0::getWordBitwiseGateOutput(model), output);
  return instance;
}

SNLInstance* SNLRTLPrimitives::createTriStateBuffer(
    SNLDesign* design, SNLBitNet* input, SNLBitNet* enable, bool activeHigh, SNLBitNet* output,
    bool knownOne) {
  auto* model = NLDB0::getOrCreateTriStateBuffer(activeHigh, knownOne);
  auto* instance = SNLInstance::create(design, model);
  instance->setTermNet(NLDB0::getTriStateBufferInput(model), input);
  instance->setTermNet(NLDB0::getTriStateBufferEnable(model), enable);
  instance->setTermNet(NLDB0::getTriStateBufferOutput(model), output);
  return instance;
}

std::vector<SNLInstance*> SNLRTLPrimitives::createAssign(
  SNLDesign* design, SNLNet* input, SNLNet* output) {
  const auto width = output ? static_cast<size_t>(output->getWidth()) : 0;
  if (width == 0 || !validNet(design, input, width) ||
      !validNet(design, output, width)) {
    throw NLException("SNLRTLPrimitives::createAssign: invalid nets or widths");
  }
  std::vector<SNLInstance*> instances;
  instances.reserve(width);
  for (size_t position = 0; position < width; ++position) {
    auto* instance = SNLInstance::create(design, NLDB0::getAssign());
    instance->setTermNet(NLDB0::getAssignInput(), bitAtHardwarePosition(input, position));
    instance->setTermNet(NLDB0::getAssignOutput(), bitAtHardwarePosition(output, position));
    instances.push_back(instance);
  }
  return instances;
}

}  // namespace naja::NL
