// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>
#include "NLDB0.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLInstTerm.h"
#include "SNLInstance.h"

namespace naja::NL::vhdl_detail {
// Startup-value proof for a single output lane. The callback reads a model
// input bit; unknown values retain controlling-zero / controlling-one rules.
template<typename Read>
std::optional<bool> evaluateBitwiseGate(SNLInstTerm* output, const Read& read) {
  auto* instance = output->getInstance();
  auto* model = instance->getModel();
  const auto signature = NLDB0::getWordBitwiseGateSignature(instance);
  const auto bit = static_cast<SNLBusTermBit*>(output->getBitTerm())->getBit();
  using G = NLDB0::GateType;
  const auto type = signature.type;
  const bool conjunction = type == G::And || type == G::Nand;
  const bool disjunction = type == G::Or || type == G::Nor;
  bool accumulator = conjunction, unknown = false, decisive = false;
  for (size_t operand = 0; operand < signature.nbOperands; ++operand) {
    const auto value = read(NLDB0::getWordBitwiseGateOperand(model, operand)->getBit(bit));
    if (!value) { unknown = true; continue; }
    if (conjunction) { accumulator &= *value; decisive |= !*value; }
    else if (disjunction) { accumulator |= *value; decisive |= *value; }
    else if (type == G::Xor || type == G::Xnor) accumulator ^= *value;
    else accumulator = *value;
  }
  if (unknown && !decisive) return std::nullopt;
  if (type == G::Nand || type == G::Nor || type == G::Xnor || type == G::Not) accumulator = !accumulator;
  return accumulator;
}
}  // namespace naja::NL::vhdl_detail
