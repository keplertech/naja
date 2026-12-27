// SPDX-FileCopyrightText: 2023 The Naja authors
// <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLDesignModeling.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <limits>
#include <sstream>

#include "NLBitDependencies.h"
#include "NLException.h"
#include "NLName.h"
#include "NajaDumpableProperty.h"
#include "NajaPrivateProperty.h"

#include "NLDB0.h"
#include "SNLDesign.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLInstance.h"
#include "SNLInstParameter.h"
#include "SNLInstTerm.h"
#include "SNLParameter.h"
#include "SNLScalarTerm.h"

// Common macros to unify repeated calculations without changing behavior
#define TT_NCHUNKS_FROM_BITS(nBits) \
  ((nBits) / 64 + (((nBits) % 64) > 0 ? 1 : 0))

#define TT_FILL_BITS(bitsVec, nBits, property, bitsIdx)          \
  do {                                                           \
    size_t _tt_nchunks = TT_NCHUNKS_FROM_BITS(nBits);            \
    for (size_t c = 0; c < _tt_nchunks; ++c) {                   \
      uint64_t mask = (property)->getUInt64Value((bitsIdx) + c); \
      for (size_t b = 0; b < 64; ++b) {                          \
        size_t pos = c * 64 + b;                                 \
        if (pos >= (nBits))                                      \
          break;                                                 \
        if ((mask >> b) & 1)                                     \
          (bitsVec)[pos] = true;                                 \
      }                                                          \
    }                                                            \
  } while (0)

namespace {

uint64_t widthMask(size_t width) {
  return width >= 64 ? std::numeric_limits<uint64_t>::max()
                     : ((uint64_t{1} << width) - 1);
}

uint64_t parseUnsignedDigits(
    const std::string& digits, unsigned base, const std::string& literal) {
  if (digits.empty()) {
    throw naja::NL::NLException(
        "Empty truth-table parameter value <" + literal + ">");
  }
  uint64_t value = 0;
  for (char character : digits) {
    const char lower = static_cast<char>(
        std::tolower(static_cast<unsigned char>(character)));
    if (lower == 'x' || lower == 'z' || lower == '?') {
      throw naja::NL::NLException(
          "Unknown bits are not supported in truth-table parameter value <" +
          literal + ">");
    }
    unsigned digit = 0;
    if (lower >= '0' && lower <= '9') {
      digit = static_cast<unsigned>(lower - '0');
    } else if (lower >= 'a' && lower <= 'f') {
      digit = static_cast<unsigned>(lower - 'a' + 10);
    } else {
      throw naja::NL::NLException(
          "Invalid truth-table parameter value <" + literal + ">");
    }
    if (digit >= base ||
        value > (std::numeric_limits<uint64_t>::max() - digit) / base) {
      throw naja::NL::NLException(
          "Truth-table parameter value does not fit in 64 bits <" + literal +
          ">");
    }
    value = value * base + digit;
  }
  return value;
}

uint64_t parseTruthTableParameterValue(
    const std::string& literal, size_t contextualWidth) {
  std::string normalized;
  normalized.reserve(literal.size());
  for (char character : literal) {
    if (character != '_' &&
        !std::isspace(static_cast<unsigned char>(character))) {
      normalized.push_back(character);
    }
  }
  if (normalized.empty()) {
    throw naja::NL::NLException("Empty truth-table parameter value");
  }

  size_t declaredWidth = 0;
  bool hasDeclaredWidth = false;
  unsigned base = 10;
  std::string digits;
  const auto quote = normalized.find('\'');
  if (quote != std::string::npos) {
    if (quote > 0) {
      declaredWidth = static_cast<size_t>(parseUnsignedDigits(
          normalized.substr(0, quote), 10, literal));
      hasDeclaredWidth = true;
    }
    size_t position = quote + 1;
    if (position < normalized.size() &&
        (normalized[position] == 's' || normalized[position] == 'S')) {
      ++position;
    }
    if (position + 1 == normalized.size() &&
        (normalized[position] == '0' || normalized[position] == '1' ||
         normalized[position] == 'x' || normalized[position] == 'X' ||
         normalized[position] == 'z' || normalized[position] == 'Z' ||
         normalized[position] == '?')) {
      if (normalized[position] != '0' && normalized[position] != '1') {
        throw naja::NL::NLException(
            "Unknown bits are not supported in truth-table parameter value <" +
            literal + ">");
      }
      return normalized[position] == '1' ? widthMask(contextualWidth) : 0;
    }
    if (position >= normalized.size()) {
      throw naja::NL::NLException(
          "Invalid truth-table parameter value <" + literal + ">");
    }
    switch (static_cast<char>(std::tolower(
        static_cast<unsigned char>(normalized[position])))) {
      case 'b': base = 2; break;
      case 'o': base = 8; break;
      case 'd': base = 10; break;
      case 'h': base = 16; break;
      default:
        throw naja::NL::NLException(
            "Invalid truth-table parameter radix in <" + literal + ">");
    }
    digits = normalized.substr(position + 1);
  } else {
    if (normalized.size() > 2 && normalized[0] == '0' &&
        (normalized[1] == 'x' || normalized[1] == 'X')) {
      base = 16;
      digits = normalized.substr(2);
    } else {
      digits = normalized;
    }
  }

  uint64_t value = parseUnsignedDigits(digits, base, literal);
  if (hasDeclaredWidth && declaredWidth < 64) {
    value &= widthMask(declaredWidth);
  }
  return value;
}

uint64_t getParameterTruthTableBits(
    const std::string& value, size_t inputCount, size_t parameterBitOffset) {
  // LCOV_EXCL_START
  // Public callers reject more than six inputs before reaching this helper.
  if (inputCount > 6) {
    throw naja::NL::NLException(
        "Parameter-derived truth tables support at most 6 inputs");
  }
  // LCOV_EXCL_STOP
  const size_t tableBitCount = size_t{1} << inputCount;
  if (parameterBitOffset > 64 - tableBitCount) {
    throw naja::NL::NLException(
        "Parameter-derived truth table exceeds the 64-bit parameter range");
  }
  const uint64_t parameterValue = parseTruthTableParameterValue(
      value, parameterBitOffset + tableBitCount);
  if (tableBitCount == 64) {
    return parameterValue;
  }
  return (parameterValue >> parameterBitOffset) & widthMask(tableBitCount);
}

bool isDB0SequentialPrimitive(const naja::NL::SNLDesign* design) {
  return design && naja::NL::NLDB0::isDB0Primitive(design) &&
         (naja::NL::NLDB0::isDLatch(design) ||
          naja::NL::NLDB0::isDFF(design) ||
          naja::NL::NLDB0::isDFFN(design) ||
          naja::NL::NLDB0::isDFFRN(design) ||
          naja::NL::NLDB0::isDFFR(design) ||
          naja::NL::NLDB0::isDFFS(design) ||
          naja::NL::NLDB0::isDFFE(design) ||
          naja::NL::NLDB0::isDFFRE(design) ||
          naja::NL::NLDB0::isDFFSE(design) ||
          naja::NL::NLDB0::isDFFSR(design) ||
          naja::NL::NLDB0::isDFFSRN(design) ||
          naja::NL::NLDB0::isDFFSS(design) ||
          naja::NL::NLDB0::isDFFSSN(design) ||
          naja::NL::NLDB0::isDFFSRE(design) ||
          naja::NL::NLDB0::isDFFSRNE(design) ||
          naja::NL::NLDB0::isDFFSSE(design) ||
          naja::NL::NLDB0::isDFFSSNE(design));
}

naja::NL::SNLScalarTerm* getDB0SequentialClockTerm(const naja::NL::SNLDesign* design) {
  if (naja::NL::NLDB0::isDLatch(design)) {
    return design->getScalarTerm(naja::NL::NLName("E"));
  }
  if (naja::NL::NLDB0::isDFF(design) ||
      naja::NL::NLDB0::isDFFN(design) ||
      naja::NL::NLDB0::isDFFRN(design) ||
      naja::NL::NLDB0::isDFFR(design) ||
      naja::NL::NLDB0::isDFFS(design) ||
      naja::NL::NLDB0::isDFFE(design) ||
      naja::NL::NLDB0::isDFFRE(design) ||
      naja::NL::NLDB0::isDFFSE(design) ||
      naja::NL::NLDB0::isDFFSR(design) ||
      naja::NL::NLDB0::isDFFSRN(design) ||
      naja::NL::NLDB0::isDFFSS(design) ||
      naja::NL::NLDB0::isDFFSSN(design) ||
      naja::NL::NLDB0::isDFFSRE(design) ||
      naja::NL::NLDB0::isDFFSRNE(design) ||
      naja::NL::NLDB0::isDFFSSE(design) ||
      naja::NL::NLDB0::isDFFSSNE(design)) {
    return design->getScalarTerm(naja::NL::NLName("C"));
  }
  return nullptr;  // LCOV_EXCL_LINE
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getDB0ClockRelatedInputs(
    naja::NL::SNLBitTerm* clock) {
  auto design = clock->getDesign();
  auto db0Clock = getDB0SequentialClockTerm(design);
  if (clock != db0Clock) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return design->getBitTerms().getSubCollection(
      [db0Clock](const naja::NL::SNLBitTerm* term) {
        return term != db0Clock &&
               term->getDirection() != naja::NL::SNLTerm::Direction::Output;
      });
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getDB0ClockRelatedOutputs(
    naja::NL::SNLBitTerm* clock) {
  auto design = clock->getDesign();
  auto db0Clock = getDB0SequentialClockTerm(design);
  if (clock != db0Clock) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return design->getBitTerms().getSubCollection(
      [](const naja::NL::SNLBitTerm* term) {
        return term->getDirection() == naja::NL::SNLTerm::Direction::Output;
      });
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getDB0InputRelatedClocks(
    naja::NL::SNLBitTerm* input) {
  auto design = input->getDesign();
  auto db0Clock = getDB0SequentialClockTerm(design);
  if (!db0Clock || input == db0Clock ||
      input->getDirection() == naja::NL::SNLTerm::Direction::Output) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return naja::NajaCollection(new naja::NajaSingletonCollection(db0Clock))
      .getParentTypeCollection<naja::NL::SNLBitTerm*>();
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getDB0OutputRelatedClocks(
    naja::NL::SNLBitTerm* output) {
  auto db0Clock = getDB0SequentialClockTerm(output->getDesign());
  if (!db0Clock ||
      output->getDirection() != naja::NL::SNLTerm::Direction::Output) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return naja::NajaCollection(new naja::NajaSingletonCollection(db0Clock))
      .getParentTypeCollection<naja::NL::SNLBitTerm*>();
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getDB0ClockRelatedInputs(
    naja::NL::SNLInstTerm* clock) {
  auto instance = clock->getInstance();
  auto db0Clock = getDB0SequentialClockTerm(instance->getModel());
  if (!db0Clock || clock->getBitTerm() != db0Clock) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return instance->getInstTerms().getSubCollection(
      [db0Clock](const naja::NL::SNLInstTerm* term) {
        return term->getBitTerm() != db0Clock &&
               term->getBitTerm()->getDirection() != naja::NL::SNLTerm::Direction::Output;
      });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getDB0ClockRelatedOutputs(
    naja::NL::SNLInstTerm* clock) {
  auto instance = clock->getInstance();
  auto db0Clock = getDB0SequentialClockTerm(instance->getModel());
  if (!db0Clock || clock->getBitTerm() != db0Clock) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return instance->getInstTerms().getSubCollection(
      [](const naja::NL::SNLInstTerm* term) {
        return term->getBitTerm()->getDirection() == naja::NL::SNLTerm::Direction::Output;
      });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getDB0InputRelatedClocks(
    naja::NL::SNLInstTerm* input) {
  auto instance = input->getInstance();
  auto db0Clock = getDB0SequentialClockTerm(instance->getModel());
  if (!db0Clock || input->getBitTerm() == db0Clock ||
      input->getBitTerm()->getDirection() == naja::NL::SNLTerm::Direction::Output) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return naja::NajaCollection<naja::NL::SNLInstTerm*>(
      new naja::NajaSingletonCollection(instance->getInstTerm(db0Clock)));
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getDB0OutputRelatedClocks(
    naja::NL::SNLInstTerm* output) {
  auto instance = output->getInstance();
  auto db0Clock = getDB0SequentialClockTerm(instance->getModel());
  if (!db0Clock ||
      output->getBitTerm()->getDirection() != naja::NL::SNLTerm::Direction::Output) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return naja::NajaCollection<naja::NL::SNLInstTerm*>(
      new naja::NajaSingletonCollection(instance->getInstTerm(db0Clock)));
}

naja::NL::SNLDesignModeling::MemoryResetMode convertMemoryResetMode(
    naja::NL::NLDB0::MemoryResetMode mode) {
  switch (mode) {
    case naja::NL::NLDB0::MemoryResetMode::None:
      return naja::NL::SNLDesignModeling::MemoryResetMode::None;
    case naja::NL::NLDB0::MemoryResetMode::AsyncLow:
      return naja::NL::SNLDesignModeling::MemoryResetMode::AsyncLow;
    case naja::NL::NLDB0::MemoryResetMode::AsyncHigh:
      return naja::NL::SNLDesignModeling::MemoryResetMode::AsyncHigh;
    case naja::NL::NLDB0::MemoryResetMode::SyncLow:
      return naja::NL::SNLDesignModeling::MemoryResetMode::SyncLow;
    case naja::NL::NLDB0::MemoryResetMode::SyncHigh:
      return naja::NL::SNLDesignModeling::MemoryResetMode::SyncHigh;
  }
  return naja::NL::SNLDesignModeling::MemoryResetMode::None;  // LCOV_EXCL_LINE
}

naja::NL::SNLDesignModeling::MemoryInterface buildDB0MemoryInterface(
    const naja::NL::SNLDesign* design) {
  // DB0 memories already carry a compact signature. Expand that signature into
  // the same generic MemoryInterface shape used for Liberty/SV-inferred
  // memories so downstream clients do not need separate DB0-specific code.
  auto signature = naja::NL::NLDB0::getMemorySignature(design);
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  memInterface.width = signature.width;
  memInterface.depth = signature.depth;
  memInterface.abits = signature.abits;
  memInterface.resetMode = convertMemoryResetMode(signature.resetMode);
  memInterface.clock = signature.independentWriteClocks
    ? nullptr : naja::NL::NLDB0::getMemoryClock(design);
  memInterface.reset = signature.independentWriteClocks
    ? nullptr : naja::NL::NLDB0::getMemoryReset(design);

  auto* raddr = naja::NL::NLDB0::getMemoryReadAddress(design);
  auto* rdata = naja::NL::NLDB0::getMemoryReadData(design);
  auto* waddr = naja::NL::NLDB0::getMemoryWriteAddress(design);
  auto* wdata = naja::NL::NLDB0::getMemoryWriteData(design);
  auto* we = naja::NL::NLDB0::getMemoryWriteEnable(design);

  memInterface.readPorts.reserve(signature.readPorts);
  for (size_t port = 0; port < signature.readPorts; ++port) {
    naja::NL::SNLDesignModeling::MemoryReadPort readPort;
    for (size_t bit = 0; bit < signature.abits; ++bit) {
      readPort.address.push_back(
          static_cast<naja::NL::SNLBitTerm*>(
              raddr->getBit(static_cast<naja::NL::NLID::Bit>(
                  port * signature.abits + bit))));
    }
    for (size_t bit = 0; bit < signature.width; ++bit) {
      readPort.data.push_back(
          static_cast<naja::NL::SNLBitTerm*>(
              rdata->getBit(static_cast<naja::NL::NLID::Bit>(
                  port * signature.width + bit))));
    }
    if (!signature.readConfigs.empty()) {
      const auto& config = signature.readConfigs[port];
      readPort.clocked = config.clocked;
      readPort.enableActiveLow = config.enableActiveLow;
      readPort.mode = naja::NL::SNLDesignModeling::MemoryReadPort::Mode(config.mode);
      readPort.resetMode = convertMemoryResetMode(config.resetMode);
      if (config.writeClockPort)
        readPort.clock = design->getBusTerm(naja::NL::NLName("WCLK"))->getBit(*config.writeClockPort);
      else if (config.clocked)
        readPort.clock = config.sharedWriteClock ?
          static_cast<naja::NL::SNLBitTerm*>(naja::NL::NLDB0::getMemoryClock(design)) :
          design->getBusTerm(naja::NL::NLName("RCLK"))->getBit(port);
      if (config.enabled) readPort.enables.push_back(design->getBusTerm(naja::NL::NLName("REN"))->getBit(port));
      if (config.resetMode != naja::NL::NLDB0::MemoryResetMode::None)
        readPort.reset = design->getBusTerm(naja::NL::NLName("RRST"))->getBit(port);
    }
    memInterface.readPorts.push_back(std::move(readPort));
  }

  memInterface.writePorts.reserve(signature.writePorts);
  for (size_t port = 0; port < signature.writePorts; ++port) {
    naja::NL::SNLDesignModeling::MemoryWritePort writePort;
    if (signature.independentWriteClocks) {
      writePort.clock = design->getBusTerm(naja::NL::NLName("WCLK"))->getBit(
        static_cast<naja::NL::NLID::Bit>(port));
      auto* masks = design->getBusTerm(naja::NL::NLName("WMASK"));
      for (size_t bit = 0; bit < signature.width; ++bit)
        writePort.mask.push_back(masks->getBit(
          static_cast<naja::NL::NLID::Bit>(port * signature.width + bit)));
    }
    for (size_t bit = 0; bit < signature.abits; ++bit) {
      writePort.address.push_back(
          static_cast<naja::NL::SNLBitTerm*>(
              waddr->getBit(static_cast<naja::NL::NLID::Bit>(
                  port * signature.abits + bit))));
    }
    for (size_t bit = 0; bit < signature.width; ++bit) {
      writePort.data.push_back(
          static_cast<naja::NL::SNLBitTerm*>(
              wdata->getBit(static_cast<naja::NL::NLID::Bit>(
                  port * signature.width + bit))));
    }
    // Port i's enable is WE[i], the same index layout as its WADDR/WDATA slices.
    writePort.enables.push_back(
        static_cast<naja::NL::SNLBitTerm*>(
            we->getBit(static_cast<naja::NL::NLID::Bit>(port))));
    memInterface.writePorts.push_back(std::move(writePort));
  }

  return memInterface;
}

bool containsBitTerm(
    const naja::NL::SNLDesignModeling::BitTerms& terms,
    const naja::NL::SNLBitTerm* candidate) {
  return std::find(terms.begin(), terms.end(), candidate) != terms.end();
}

bool isMemoryClockTerm(
    const naja::NL::SNLDesignModeling::MemoryInterface& memory,
    const naja::NL::SNLBitTerm* term) {
  if (!term) return false;
  if (term == memory.clock) return true;
  for (const auto& port : memory.writePorts)
    if (port.clock == term) return true;
  for (const auto& port : memory.readPorts)
    if (port.clocked && port.clock == term) return true;
  return false;
}

bool hasMemoryClock(const naja::NL::SNLDesignModeling::MemoryInterface& memory) {
  if (memory.clock) return true;
  for (const auto& port : memory.writePorts)
    if (port.clock) return true;
  for (const auto& port : memory.readPorts)
    if (port.clocked && port.clock) return true;
  return false;
}

bool isMemoryClockRelatedInputTerm(
    const naja::NL::SNLDesignModeling::MemoryInterface& memInterface,
    const naja::NL::SNLBitTerm* term,
    const naja::NL::SNLBitTerm* clock = nullptr) {
  if (term == nullptr || isMemoryClockTerm(memInterface, term)) {
    return false;
  }
  if (memInterface.reset != nullptr && term == memInterface.reset) {
    return !clock || clock == memInterface.clock;
  }
  for (const auto& port : memInterface.readPorts) {
    if (!port.clocked || (clock && clock != port.clock)) continue;
    if (containsBitTerm(port.address, term) || containsBitTerm(port.enables, term) || term == port.reset)
      return true;
  }
  for (const auto& writePort : memInterface.writePorts) {
    if (clock && clock != (writePort.clock ? writePort.clock : memInterface.clock)) continue;
    if (containsBitTerm(writePort.address, term) ||
        containsBitTerm(writePort.data, term) ||
        containsBitTerm(writePort.mask, term) ||
        containsBitTerm(writePort.enables, term)) {
      return true;
    }
    for (const auto& extraWriteInputs : writePort.extraWriteInputs) {
      if (containsBitTerm(extraWriteInputs, term)) {
        return true;
      }
    }
  }
  return false;
}

bool isMemoryClockRelatedOutputTerm(
    const naja::NL::SNLDesignModeling::MemoryInterface& memInterface,
    const naja::NL::SNLBitTerm* term,
    const naja::NL::SNLBitTerm* clock = nullptr) {
  if (term == nullptr) return false;
  for (const auto& readPort : memInterface.readPorts) {
    if (containsBitTerm(readPort.data, term)) {
      if (readPort.clocked) return !clock || clock == readPort.clock;
      return !clock || clock == memInterface.clock ||
        std::any_of(memInterface.writePorts.begin(), memInterface.writePorts.end(),
          [clock](const auto& port) { return port.clock == clock; });
    }
  }
  return false;
}

bool tryGetMemoryInterface(
    const naja::NL::SNLDesign* design,
    naja::NL::SNLDesignModeling::MemoryInterface& memInterface) {
  if (!naja::NL::SNLDesignModeling::hasMemoryInterface(design)) {
    return false; // LCOV_EXCL_LINE
  }
  memInterface = naja::NL::SNLDesignModeling::getMemoryInterface(design);
  return hasMemoryClock(memInterface);
}

bool tryGetMemoryInterface(
    const naja::NL::SNLInstance* instance,
    naja::NL::SNLDesignModeling::MemoryInterface& memInterface) {
  if (instance == nullptr ||
      !naja::NL::SNLDesignModeling::hasMemoryInterface(instance->getModel())) {
    return false; // LCOV_EXCL_LINE
  }
  memInterface = naja::NL::SNLDesignModeling::getMemoryInterface(instance);
  return hasMemoryClock(memInterface);
}

template <typename Predicate>
naja::NajaCollection<naja::NL::SNLBitTerm*> getMemoryBitTerms(
    naja::NL::SNLDesign* design,
    Predicate predicate) {
  return design->getBitTerms().getSubCollection(
      [predicate](const naja::NL::SNLBitTerm* term) {
        return predicate(term);
      }); // LCOV_EXCL_LINE
} // LCOV_EXCL_LINE

template <typename Predicate>
naja::NajaCollection<naja::NL::SNLInstTerm*> getMemoryInstTerms(
    naja::NL::SNLInstance* instance,
    Predicate predicate) {
  return instance->getInstTerms().getSubCollection(
      [predicate](const naja::NL::SNLInstTerm* term) {
        return term != nullptr && predicate(term->getBitTerm());
      }); // LCOV_EXCL_LINE
} // LCOV_EXCL_LINE

naja::NajaCollection<naja::NL::SNLBitTerm*> getMemoryClockRelatedInputs(
    naja::NL::SNLBitTerm* clock) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!clock || !tryGetMemoryInterface(clock->getDesign(), memInterface) ||
      !isMemoryClockTerm(memInterface, clock)) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return getMemoryBitTerms(
      clock->getDesign(), [memInterface, clock](const naja::NL::SNLBitTerm* term) {
        return isMemoryClockRelatedInputTerm(memInterface, term, clock);
      });
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getMemoryClockRelatedOutputs(
    naja::NL::SNLBitTerm* clock) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!clock || !tryGetMemoryInterface(clock->getDesign(), memInterface) ||
      !isMemoryClockTerm(memInterface, clock)) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return getMemoryBitTerms(
      clock->getDesign(), [memInterface, clock](const naja::NL::SNLBitTerm* term) {
        return isMemoryClockRelatedOutputTerm(memInterface, term, clock);
      });
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getMemoryInputRelatedClocks(
    naja::NL::SNLBitTerm* input) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!input || !tryGetMemoryInterface(input->getDesign(), memInterface) ||
      !isMemoryClockRelatedInputTerm(memInterface, input)) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return getMemoryBitTerms(input->getDesign(),
    [memInterface, input](const naja::NL::SNLBitTerm* clock) {
      return isMemoryClockTerm(memInterface, clock) &&
        isMemoryClockRelatedInputTerm(memInterface, input, clock);
    });
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getMemoryOutputRelatedClocks(
    naja::NL::SNLBitTerm* output) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!output || !tryGetMemoryInterface(output->getDesign(), memInterface) ||
      !isMemoryClockRelatedOutputTerm(memInterface, output)) {
    return naja::NajaCollection<naja::NL::SNLBitTerm*>();
  }
  return getMemoryBitTerms(output->getDesign(),
    [memInterface, output](const naja::NL::SNLBitTerm* clock) {
      return isMemoryClockTerm(memInterface, clock) && isMemoryClockRelatedOutputTerm(memInterface, output, clock);
    });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getMemoryClockRelatedInputs(
    naja::NL::SNLInstTerm* clock) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!clock || !tryGetMemoryInterface(clock->getInstance(), memInterface) ||
      !isMemoryClockTerm(memInterface, clock->getBitTerm())) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return getMemoryInstTerms(
      clock->getInstance(), [memInterface, clock](const naja::NL::SNLBitTerm* term) {
        return isMemoryClockRelatedInputTerm(memInterface, term, clock->getBitTerm());
      });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getMemoryClockRelatedOutputs(
    naja::NL::SNLInstTerm* clock) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!clock || !tryGetMemoryInterface(clock->getInstance(), memInterface) ||
      !isMemoryClockTerm(memInterface, clock->getBitTerm())) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return getMemoryInstTerms(
      clock->getInstance(), [memInterface, clock](const naja::NL::SNLBitTerm* term) {
        return isMemoryClockRelatedOutputTerm(memInterface, term, clock->getBitTerm());
      });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getMemoryInputRelatedClocks(
    naja::NL::SNLInstTerm* input) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!input || !tryGetMemoryInterface(input->getInstance(), memInterface) ||
      !isMemoryClockRelatedInputTerm(memInterface, input->getBitTerm())) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return getMemoryInstTerms(input->getInstance(),
    [memInterface, input](const naja::NL::SNLBitTerm* clock) {
      return isMemoryClockTerm(memInterface, clock) &&
        isMemoryClockRelatedInputTerm(memInterface, input->getBitTerm(), clock);
    });
}

naja::NajaCollection<naja::NL::SNLInstTerm*> getMemoryOutputRelatedClocks(
    naja::NL::SNLInstTerm* output) {
  naja::NL::SNLDesignModeling::MemoryInterface memInterface;
  if (!output || !tryGetMemoryInterface(output->getInstance(), memInterface) ||
      !isMemoryClockRelatedOutputTerm(memInterface, output->getBitTerm())) {
    return naja::NajaCollection<naja::NL::SNLInstTerm*>();
  }
  return getMemoryInstTerms(output->getInstance(),
    [memInterface, output](const naja::NL::SNLBitTerm* clock) {
      return isMemoryClockTerm(memInterface, clock) && isMemoryClockRelatedOutputTerm(memInterface, output->getBitTerm(), clock);
    });
}

void validateMemoryInterfaceForDesign(
    naja::NL::SNLDesign* design,
    const naja::NL::SNLDesignModeling::MemoryInterface& memInterface) {
  if (!memInterface.isValid()) {
    throw naja::NL::NLException(
        "SNLDesignModeling::setMemoryInterface: invalid memory memInterface");
  }
  auto validateBitTerms = [design](const naja::NL::SNLDesignModeling::BitTerms& terms,
                                   const std::string& name) {
    for (auto* term : terms) {
      if (!term || term->getDesign() != design) {
        throw naja::NL::NLException(
            "SNLDesignModeling::setMemoryInterface: invalid " + name +
            " term ownership");
      }
    }
  };

  if (memInterface.clock && memInterface.clock->getDesign() != design) {
    throw naja::NL::NLException(
        "SNLDesignModeling::setMemoryInterface: invalid clock term");
  }
  if (memInterface.reset && memInterface.reset->getDesign() != design) {
    throw naja::NL::NLException(
        "SNLDesignModeling::setMemoryInterface: invalid reset term");
  }

  for (const auto& port : memInterface.readPorts) {
    if ((port.clocked && !port.clock) || (port.clock && port.clock->getDesign() != design) ||
        (port.reset && port.reset->getDesign() != design))
      throw naja::NL::NLException("SNLDesignModeling::setMemoryInterface: invalid read controls");
    validateBitTerms(port.address, "read-address");
    validateBitTerms(port.data, "read-data");
    validateBitTerms(port.enables, "read-enable");
  }
  for (const auto& port : memInterface.writePorts) {
    if (port.clock && port.clock->getDesign() != design)
      throw naja::NL::NLException("SNLDesignModeling::setMemoryInterface: invalid write clock ownership");
    validateBitTerms(port.address, "write-address");
    validateBitTerms(port.data, "write-data");
    validateBitTerms(port.mask, "write-mask");
    validateBitTerms(port.enables, "write-enable");
    for (const auto& extra : port.extraWriteInputs) {
      validateBitTerms(extra, "extra-write");
    }
  }
}

bool isConnectedInstanceBitTerm(const naja::NL::SNLInstance* instance,
                                const naja::NL::SNLBitTerm* term) {
  if (!instance || !term) {
    return false; // LCOV_EXCL_LINE
  }
  auto* instTerm = instance->getInstTerm(term);
  return instTerm != nullptr && instTerm->getNet() != nullptr;
}

bool areConnectedInstanceBitTerms(
    const naja::NL::SNLInstance* instance,
    const naja::NL::SNLDesignModeling::BitTerms& terms) {
  for (auto* term : terms) {
    if (!isConnectedInstanceBitTerm(instance, term)) {
      return false;
    }
  }
  return true;
}

bool isConnectedReadPort(
    const naja::NL::SNLInstance* instance,
    const naja::NL::SNLDesignModeling::MemoryReadPort& port) {
  return (!port.clock || isConnectedInstanceBitTerm(instance, port.clock)) &&
         (!port.reset || isConnectedInstanceBitTerm(instance, port.reset)) &&
         areConnectedInstanceBitTerms(instance, port.address) &&
         areConnectedInstanceBitTerms(instance, port.data) &&
         areConnectedInstanceBitTerms(instance, port.enables);
}

bool isConnectedWritePort(
    const naja::NL::SNLInstance* instance,
    const naja::NL::SNLDesignModeling::MemoryWritePort& port) {
  if ((port.clock && !isConnectedInstanceBitTerm(instance, port.clock)) ||
      !areConnectedInstanceBitTerms(instance, port.address) ||
      !areConnectedInstanceBitTerms(instance, port.data) ||
      !areConnectedInstanceBitTerms(instance, port.mask) ||
      !areConnectedInstanceBitTerms(instance, port.enables)) {
    return false;
  }
  for (const auto& extraInputs : port.extraWriteInputs) {
    if (!areConnectedInstanceBitTerms(instance, extraInputs)) {
      return false;
    }
  }
  return true;
}

class SNLDesignModelingProperty : public naja::NajaPrivateProperty {
 public:
  using Inherit = naja::NajaPrivateProperty;
  static const inline std::string Name = "SNLDesignModelingProperty";
  static SNLDesignModelingProperty* create(
      naja::NL::SNLDesign* design,
      naja::NL::SNLDesignModeling::Type type) {
    preCreate(design, Name);
    SNLDesignModelingProperty* property = new SNLDesignModelingProperty();
    property->modeling_ = new naja::NL::SNLDesignModeling(type);
    property->postCreate(design);
    return property;
  }
  static void preCreate(naja::NL::SNLDesign* design, const std::string& name) {
    Inherit::preCreate(design, name);
    if (not(design->isLeaf())) {
      std::ostringstream reason;
      reason << "Impossible to add Timing Modeling on a non leaf design <"
             << design->getName().getString() << ">";
      throw naja::NL::NLException(reason.str());
    }
  }
  void preDestroy() override {
    if (modeling_) {
      delete modeling_;
    }
    Inherit::preDestroy();
  }
  naja::NL::SNLDesignModeling::Type getModelingType() const {
    return getModeling()->getType();
  }
  std::string getName() const override { return Name; }
  // LCOV_EXCL_START
  std::string getString() const override { return Name; }
  // LCOV_EXCL_STOP
  naja::NL::SNLDesignModeling* getModeling() const { return modeling_; }

 private:
  naja::NL::SNLDesignModeling* modeling_{nullptr};
};

// Written functions do not declare timing arcs. Store each expression directly
// on its output so it cannot shadow truth-table-derived dependency queries.
class SNLBitTermFunctionProperty : public naja::NajaPrivateProperty {
 public:
  static const inline std::string Name = "SNLBitTermFunctionProperty";
  static SNLBitTermFunctionProperty* create(naja::NL::SNLBitTerm* output) {
    preCreate(output, Name);
    auto* property = new SNLBitTermFunctionProperty();
    property->postCreate(output);
    return property;
  }
  std::string getName() const override { return Name; }
  std::string getString() const override { return Name; }
  naja::NL::SNLDesignModeling::BooleanExpression& getFunction() { return function_; }

 private:
  naja::NL::SNLDesignModeling::BooleanExpression function_ {};
};

SNLDesignModelingProperty* getProperty(const naja::NL::SNLDesign* design) {
  auto property = static_cast<SNLDesignModelingProperty*>(
      design->getProperty(SNLDesignModelingProperty::Name));
  if (property) {
    return property;
  }
  return nullptr;
}

// type will used only if the property is created
SNLDesignModelingProperty* getOrCreateProperty(
    naja::NL::SNLDesign* design,
    naja::NL::SNLDesignModeling::Type type) {
  auto property = getProperty(design);
  if (property) {
    return property;
  }
  return SNLDesignModelingProperty::create(design, type);
}

void insertInArcs(naja::NL::SNLDesignModeling::Arcs& arcs,
                  naja::NL::SNLBitTerm* term0,
                  naja::NL::SNLBitTerm* term1) {
  auto iit = arcs.find(term0);
  if (iit == arcs.end()) {
    auto result = arcs.insert({term0, naja::NL::SNLDesignModeling::TermArcs()});
    if (not result.second) {
      throw naja::NL::NLException("Error while inserting in timing arcs");
    }
    iit = result.first;
  }
  naja::NL::SNLDesignModeling::TermArcs& termArcs = iit->second;
  auto oit = termArcs.find(term1);
  if (oit != termArcs.end()) {
    throw naja::NL::NLException("Error while inserting in timing arcs");
  }
  termArcs.insert(term1);
}

using TermArcs = naja::NL::SNLDesignModeling::TermArcs;
using GroupedArcs = naja::NL::SNLDesignModeling::GroupedArcs;
using BitTerm = naja::NL::SNLBitTerm;

bool hasGroupedArc(const GroupedArcs& groups, BitTerm* from, BitTerm* to) {
  auto it = groups.find(from);
  if (it == groups.end()) {
    return false;
  }
  for (const auto& group : it->second) {
    if (group->contains(to)) {
      return true;
    }
  }
  return false;
}

// Arc declarations cannot overlap, so the sorted sets in a query are disjoint.
// Merge their iterators without materializing or caching their union.
class CombinatorialArcCollection: public naja::NajaBaseCollection<BitTerm*> {
 public:
  using Sets = std::vector<const TermArcs*>;
  class Iterator: public naja::NajaBaseIterator<BitTerm*> {
   public:
    Iterator(const Sets& sets, bool begin): sets_(sets) {
      for (auto* set : sets_) {
        positions_.push_back(begin ? set->begin() : set->end());
      }
      select();
    }
    Iterator(const Iterator&) = default;
    BitTerm* getElement() const override { return *positions_[selected_]; }
    void progress() override { ++positions_[selected_]; select(); }
    bool isValid() const override { return selected_ < sets_.size(); }
    bool isEqual(const naja::NajaBaseIterator<BitTerm*>* other) const override {
      auto* it = dynamic_cast<const Iterator*>(other);
      return it && sets_ == it->sets_ && positions_ == it->positions_;
    }
    naja::NajaBaseIterator<BitTerm*>* clone() override { return new Iterator(*this); }
   private:
    void select() {
      selected_ = sets_.size();
      for (size_t i = 0; i < sets_.size(); ++i) {
        if (positions_[i] != sets_[i]->end() &&
            (selected_ == sets_.size() ||
             BitTerm::InDesignLess()(*positions_[i], *positions_[selected_]))) {
          selected_ = i;
        }
      }
    }
    Sets sets_;
    std::vector<TermArcs::const_iterator> positions_;
    size_t selected_ {0};
  };
  explicit CombinatorialArcCollection(Sets sets): sets_(std::move(sets)) {}
  naja::NajaBaseCollection<BitTerm*>* clone() const override {
    return new CombinatorialArcCollection(sets_);
  }
  naja::NajaBaseIterator<BitTerm*>* begin() const override { return new Iterator(sets_, true); }
  naja::NajaBaseIterator<BitTerm*>* end() const override { return new Iterator(sets_, false); }
  size_t size() const override {
    size_t result = 0;
    for (auto* set : sets_) {
      result += set->size();
    }
    return result;
  }
  bool empty() const override { return size() == 0; }
 private:
  Sets sets_;
};

naja::NajaCollection<BitTerm*> getCombinatorialArcs(
    const naja::NL::SNLDesignModeling::Arcs& arcs, const GroupedArcs& groups,
    BitTerm* term) {
  CombinatorialArcCollection::Sets sets;
  if (auto it = arcs.find(term); it != arcs.end()) {
    sets.push_back(&it->second);
  }
  if (auto it = groups.find(term); it != groups.end()) {
    for (const auto& group : it->second) {
      sets.push_back(group.get());
    }
  }
  if (sets.empty()) {
    return {};
  }
  if (sets.size() == 1) {
    return naja::NajaCollection(new naja::NajaSTLCollection(sets.front()));
  }
  return naja::NajaCollection(new CombinatorialArcCollection(std::move(sets)));
}

naja::NL::SNLDesign* verifyInputs(
    const naja::NL::SNLDesignModeling::BitTerms& terms0,
    const std::string& terms0Naming,
    const naja::NL::SNLDesignModeling::BitTerms& terms1,
    const std::string& terms1Naming,
    const std::string& method) {
  if (terms0.empty()) {
    throw naja::NL::NLException("Error in " + method + ": empty " +
                                terms0Naming);
  }
  if (terms1.empty()) {
    throw naja::NL::NLException("Error in " + method + ": empty " +
                                terms1Naming);
  }
  naja::NL::SNLDesign* design = nullptr;
  for (auto term : terms0) {
    if (not design) {
      design = term->getDesign();
    } else if (design not_eq term->getDesign()) {
      throw naja::NL::NLException("Error in " + method +
                                  ": incompatible designs");
    }
  }
  for (auto term : terms1) {
    if (design not_eq term->getDesign()) {
      throw naja::NL::NLException("Error in " + method +
                                  ": incompatible designs");
    }
  }
  return design;
}

#define GET_RELATED_TERMS_IN_ARCS(ARCS)        \
  const auto* timingArcs = getTimingArcs();    \
  const auto it = timingArcs->ARCS.find(term); \
  if (it == timingArcs->ARCS.end()) {          \
    return NajaCollection<SNLBitTerm*>();      \
  }                                            \
  return NajaCollection(new NajaSTLCollection(&(it->second)));

#define GET_RELATED_INSTTERMS_IN_ARCS(ARCS)                   \
  auto instance = iterm->getInstance();                       \
  const TimingArcs* timingArcs = getTimingArcs(instance);     \
  auto it = timingArcs->ARCS.find(iterm->getBitTerm());       \
  if (it == timingArcs->ARCS.end()) {                         \
    return NajaCollection<SNLInstTerm*>();                    \
  }                                                           \
  auto transformer = [=](const SNLBitTerm* term) {            \
    return instance->getInstTerm(term);                       \
  };                                                          \
  return NajaCollection(new NajaSTLCollection(&(it->second))) \
      .getTransformerCollection<SNLInstTerm*>(transformer);

#define GET_RELATED_OBJECTS(TYPE, INPUT, DESIGN_GETTER, GETTER) \
  auto property = getProperty(INPUT->DESIGN_GETTER);            \
  if (property) {                                               \
    auto modeling = property->getModeling();                    \
    return modeling->GETTER(INPUT);                             \
  }                                                             \
  return NajaCollection<TYPE*>();

static const std::string SNLDesignTruthTablePropertyName =
    "SNLDesignTruthTableProperty";

naja::NajaDumpableProperty* getTruthTableProperty(
    const naja::NL::SNLDesign* design) {
  return dynamic_cast<naja::NajaDumpableProperty*>(
      design->getProperty(SNLDesignTruthTablePropertyName));
}

size_t getDependencyChunkCount(const naja::NL::SNLDesign* design) {
  size_t bits = 0;
  for (auto* term : design->getTerms()) bits += term->getWidth();
  return TT_NCHUNKS_FROM_BITS(bits);
}

std::vector<size_t> getInputFlatPositions(const naja::NL::SNLDesign* design) {
  std::vector<size_t> inputFlatPositions;
  size_t flatPos = 0;
  for (auto term : design->getBitTerms()) {
    if (term->getDirection() != naja::NL::SNLTerm::Direction::Output) {
      inputFlatPositions.push_back(flatPos);
    }
    ++flatPos;
  }
  return inputFlatPositions;
}

std::vector<uint64_t> validateAndPadDependenciesForDesign(
    const naja::NL::SNLDesign* design,
    const naja::NL::SNLTruthTable& truthTable,
    size_t depChunkCount,
    const std::vector<size_t>& inputFlatPositions) {
  if (truthTable.size() == 0) {
    return std::vector<uint64_t>(depChunkCount, 0);
  }
  const auto& deps = truthTable.getDependencies();
  if (deps.empty()) {
    throw naja::NL::NLException("Truth table dependencies are required");
  }

  const auto decodedDeps = naja::NL::NLBitDependencies::decodeBits(deps);
  if (decodedDeps.empty()) {
    throw naja::NL::NLException("Truth table dependencies are required");
  }
  // SNLTruthTable constructors already reject oversized dependency sets.
  // LCOV_EXCL_START
  if (decodedDeps.size() > truthTable.size()) {
    throw naja::NL::NLException(
        "Truth table dependencies count cannot exceed truth table size");
  }
  // LCOV_EXCL_STOP

  if (inputFlatPositions.empty()) {
    std::vector<uint64_t> paddedDeps(depChunkCount, 0);
    std::copy(deps.begin(), deps.end(), paddedDeps.begin());
    return paddedDeps;
  }
  for (size_t dep : decodedDeps) {
    if (!std::binary_search(inputFlatPositions.begin(), inputFlatPositions.end(), dep)) {
      std::ostringstream reason;
      reason << "Truth table dependency " << dep
             << " is not an input flat-term position in design <"
             << design->getName().getString() << ">";
      throw naja::NL::NLException(reason.str());
    }
  }

  if (deps.size() > depChunkCount) {
    std::ostringstream reason;
    reason << "Truth table dependency storage for design <"
           << design->getName().getString() << "> exceeds flat-term span";
    throw naja::NL::NLException(reason.str());
  }

  std::vector<uint64_t> paddedDeps(depChunkCount, 0);
  std::copy(deps.begin(), deps.end(), paddedDeps.begin());
  return paddedDeps;
}

std::vector<uint64_t> validateAndPadDependenciesForDesign(
    const naja::NL::SNLDesign* design,
    const naja::NL::SNLTruthTable& truthTable) {
  return validateAndPadDependenciesForDesign(design, truthTable,
      getDependencyChunkCount(design), getInputFlatPositions(design));
}

void advanceTruthTableValueIndex(const naja::NL::SNLDesign* design,
                                 size_t& valIdx,
                                 uint32_t nInputs) {
  size_t ttNBits = static_cast<size_t>(1u) << nInputs;
  valIdx += 1;
  valIdx += TT_NCHUNKS_FROM_BITS(ttNBits);
  valIdx += getDependencyChunkCount(design);
}

void createTruthTableProperty(naja::NL::SNLDesign* design,
                              const naja::NL::SNLTruthTable& truthTable) {
  // LCOV_EXCL_START
  if (getTruthTableProperty(design)) {
    throw naja::NL::NLException("Design already has a Truth Table");
  }
  // LCOV_EXCL_STOP
  const auto deps = validateAndPadDependenciesForDesign(design, truthTable);
  auto property = naja::NajaDumpableProperty::create(
      design, SNLDesignTruthTablePropertyName);
  property->addUInt64Value(truthTable.size());
  for (auto mask : truthTable.bits().getChunks()) {
    property->addUInt64Value(mask);
  }
  for (auto dep : deps) {
    property->addUInt64Value(dep);
  }
}

void createTruthTableProperty(
    naja::NL::SNLDesign* design,
    const std::vector<naja::NL::SNLTruthTable>& truthTables) {
  if (truthTables.empty()) {
    throw naja::NL::NLException("Cannot set empty truth table");
  }
  // LCOV_EXCL_START
  if (getTruthTableProperty(design)) {
    throw naja::NL::NLException("Design already has a Truth Table");
  }
  // LCOV_EXCL_STOP
  // The design layout is shared by every output table. Walking all bit
  // terminals for each lane makes construction of wide muxes quadratic.
  const auto dependencyChunks = getDependencyChunkCount(design);
  const auto inputs = getInputFlatPositions(design);
  std::vector<std::vector<uint64_t>> depsPerTable;
  depsPerTable.reserve(truthTables.size());
  for (const auto& truthTable : truthTables) {
    depsPerTable.push_back(
        validateAndPadDependenciesForDesign(design, truthTable, dependencyChunks, inputs));
  }
  auto property = naja::NajaDumpableProperty::create(
      design, SNLDesignTruthTablePropertyName);
  for (size_t index = 0; index < truthTables.size(); ++index) {
    const auto& truthTable = truthTables[index];
    property->addUInt64Value(truthTable.size());
    for (auto mask : truthTable.bits().getChunks()) {
      property->addUInt64Value(mask);
    }
    for (auto dep : depsPerTable[index]) {
      property->addUInt64Value(dep);
    }
  }
}

naja::NajaCollection<naja::NL::SNLBitTerm*>
getCombinatorialOutputsDepsFromTruthTable(naja::NL::SNLBitTerm* term) {
  size_t flatID = term->getOrderID();

  // Find the flatID of the term
  auto flatTerms = term->getDesign()->getBitTerms();

  // build map: output‐index → flat‐index
  std::map<size_t, size_t> outputFlatID2FlatID;
  size_t outputID = 0, flatIdx = 0;
  for (auto const& ft : flatTerms) {
    if (ft->getDirection() != naja::NL::SNLTerm::Direction::Input) {
      outputFlatID2FlatID[outputID++] = flatIdx;
    }
    ++flatIdx;
  }

  // turn to vector for std::find_if
  std::vector<naja::NL::SNLBitTerm*> flatTermsVec(flatTerms.begin(),
                                                  flatTerms.end());

  // LCOV_EXCL_START
  // ensure there's at least one truth table
  if (naja::NL::SNLDesignModeling::getTruthTableCount(term->getDesign()) == 0) {
    std::ostringstream reason;
    reason << "Design <" << term->getDesign()->getName().getString()
           << "> has no truth table";
    throw naja::NL::NLException(reason.str());
  }

  // LCOV_EXCL_STOP
  auto design = term->getDesign();
  auto property = getTruthTableProperty(design);
  size_t tableIdx = 0;
  std::vector<size_t> flatDepIDs;

  if (property) {
    size_t valIdx = 0;
    size_t total = property->getValues().size();

    while (valIdx < total) {
      uint32_t nInputs =
          static_cast<uint32_t>(property->getUInt64Value(valIdx));
      size_t nBits = static_cast<size_t>(1u) << nInputs;
      size_t nchunks = TT_NCHUNKS_FROM_BITS(nBits);
      size_t ndeps = getDependencyChunkCount(design);

      // collect dependency masks
      std::vector<uint64_t> deps;
      for (size_t i = valIdx + 1 + nchunks; i < valIdx + 1 + nchunks + ndeps;
           ++i) {
        deps.push_back(property->getUInt64Value(i));
      }

      auto decodedDeps = naja::NL::NLBitDependencies::decodeBits(deps);
      if (decodedDeps.empty() ||
          std::find(decodedDeps.begin(), decodedDeps.end(), flatID) !=
              decodedDeps.end()) {
        auto mapIt = outputFlatID2FlatID.find(tableIdx);
        // LCOV_EXCL_START
        if (mapIt == outputFlatID2FlatID.end()) {
          std::ostringstream reason;
          reason << "Output flat ID " << tableIdx << " not found in map";
          throw naja::NL::NLException(reason.str());
        }
        // LCOV_EXCL_STOP
        flatDepIDs.push_back(mapIt->second);
      }

      // advance valIdx past this table's values, masks, and count entry
      advanceTruthTableValueIndex(design, valIdx, nInputs);

      // LCOV_EXCL_START: malformed‐table guard
      if (valIdx >= total + 1) {
        std::ostringstream reason;
        std::string all;
        for (size_t i = 0; i < total; ++i) {
          all += std::to_string(property->getUInt64Value(i)) + " ";
        }
        reason << "Malformed truth table for design <"
               << design->getName().getString() << "> " << all
               << "\nWith valIdx " << valIdx << " and total " << total;
        throw naja::NL::NLException(reason.str());
      }
      // LCOV_EXCL_STOP

      ++tableIdx;
    }
  }

  // build result collection from unique (ID,bit) pairs
  std::set<
      std::pair<naja::NL::NLID::DesignObjectID, naja::NL::NLID::DesignObjectID>>
      depTermsIds;
  for (auto id : flatDepIDs) {
    auto bt = flatTermsVec[id];
    // LCOV_EXCL_START
    if (!bt) {
      std::ostringstream reason;
      reason << "Bit term with ID " << id << " not found in design "
             << term->getDesign()->getName().getString();
      throw naja::NL::NLException(reason.str());
    }
    // LCOV_EXCL_STOP
    depTermsIds.insert({bt->getID(), bt->getBit()});
  }

  auto filter = [=](auto const* bterm) {
    return depTermsIds.count({bterm->getID(), bterm->getBit()}) > 0;
  };
  return flatTerms.getSubCollection(filter);
}

naja::NajaCollection<naja::NL::SNLBitTerm*>
getCombinatorialInputDepsFromTruthTable(naja::NL::SNLBitTerm* term) {
  size_t flatID = term->getOrderID();
  // Find the flatID of the term
  auto flatTerms = term->getDesign()->getBitTerms();
  // create a map for output index and flatID
  std::map<size_t, size_t> outputFlatID2FlatID;

  // turn to vector to use the STL algorithm
  std::vector<naja::NL::SNLBitTerm*> flatTermsVec(flatTerms.begin(),
                                                  flatTerms.end());
  size_t tableCount =
      naja::NL::SNLDesignModeling::getTruthTableCount(term->getDesign());
  if (tableCount == 0) {
    return {};
  }
  naja::NL::SNLTruthTable truthTable;
  if (tableCount == 1) {
    truthTable = naja::NL::SNLDesignModeling::getTruthTable(term->getDesign());
  } else {
    truthTable =
        naja::NL::SNLDesignModeling::getTruthTable(term->getDesign(), flatID);
  }
  const auto& deps = truthTable.getDependencies();
  if (naja::NL::NLBitDependencies::countBitsForVector(deps) == 0) {
    // In the absence of any deps, we assume—by default—that everything depends
    // on everything
    return flatTerms.getSubCollection([](const naja::NL::SNLBitTerm* bterm) {
      return bterm->getDirection() != naja::NL::SNLBitTerm::Direction::Output;
    });
  }
  // auto flatTermsIDs = naja::NL::NLBitDependencies::decodeBits(deps);
  // auto flatTerms = term->getDesign()->getBitTerms();
  //  turn to vector to use the STL algorithm
  // std::vector<naja::NL::SNLBitTerm*> flatTermsVec(flatTerms.begin(),
  //                                                 flatTerms.end());

  std::set<
      std::pair<naja::NL::NLID::DesignObjectID, naja::NL::NLID::DesignObjectID>>
      depTermsIds;
  // extract bit values for depsß
  size_t depsIdx = 0;
  for (auto chunk : deps) {
    for (size_t b = 0; b < 64; ++b) {
      size_t pos = depsIdx * 64 + b;
      if (pos >= flatTerms.size())
        break;
      if ((chunk >> b) & 1) {
        auto bt = flatTermsVec[pos];
        // LCOV_EXCL_START
        if (!bt) {
          std::ostringstream reason;
          reason << "Bit term with ID " << pos << " not found in design "
                 << term->getDesign()->getName().getString();
          throw naja::NL::NLException(reason.str());
        }
        // LCOV_EXCL_STOP
        depTermsIds.insert({bt->getID(), bt->getBit()});
      }
    }
    depsIdx++;
  }
  auto filter = [=](const naja::NL::SNLBitTerm* bterm) {
    return depTermsIds.find({bterm->getID(), bterm->getBit()}) !=
           depTermsIds.end();
  };
  return flatTerms.getSubCollection(filter);
}

naja::NajaCollection<naja::NL::SNLBitTerm*> getCombinatorialDepsFromTruthTable(
    naja::NL::SNLBitTerm* term) {
  if (term->getDirection() != naja::NL::SNLTerm::Direction::Input) {
    return getCombinatorialInputDepsFromTruthTable(term);
  }
  return getCombinatorialOutputsDepsFromTruthTable(term);
}

}  // namespace

namespace naja::NL {

SNLDesignModeling::SNLDesignModeling(Type type) : type_(type) {
  if (type_ == NO_PARAMETER) {
    model_ = TimingArcs();
  } else {
    model_ = ParameterizedArcs();
  }
}

void SNLDesignModeling::setTruthTableFromParameter_(
    size_t flatTermID, const ParameterTruthTable& truthTable) {
  std::lock_guard<std::mutex> lock(instanceTruthTablesMutex_);
  if (!parameterTruthTables_.emplace(flatTermID, truthTable).second) {
    throw NLException("Design output already has a parameter-derived truth table");
  }
}

const SNLDesignModeling::ParameterTruthTable*
SNLDesignModeling::getTruthTableFromParameter_(size_t flatTermID) const {
  auto it = parameterTruthTables_.find(flatTermID);
  return it == parameterTruthTables_.end() ? nullptr : &it->second;
}

SNLTruthTable SNLDesignModeling::getTruthTable_(
    const SNLInstance* instance, size_t flatTermID) const {
  std::lock_guard<std::mutex> lock(instanceTruthTablesMutex_);
  auto& instanceTables = instanceTruthTables_[instance];
  if (auto cached = instanceTables.find(flatTermID);
      cached != instanceTables.end()) {
    return cached->second;
  }

  const auto* parameterTruthTable = getTruthTableFromParameter_(flatTermID);
  // LCOV_EXCL_START
  // Public callers only enter this helper after finding the same metadata.
  if (!parameterTruthTable) {
    return SNLTruthTable();
  }
  // LCOV_EXCL_STOP
  std::string value = parameterTruthTable->parameter->getValue();
  if (auto* instanceParameter =
          instance->getInstParameter(parameterTruthTable->parameter->getName())) {
    value = instanceParameter->getValue();
  }
  const auto& defaultTable = parameterTruthTable->defaultTruthTable;
  const uint64_t bits = getParameterTruthTableBits(
      value, defaultTable.size(), parameterTruthTable->parameterBitOffset);
  SNLTruthTable resolvedTable(
      defaultTable.size(), bits, defaultTable.getDependencies());
  return instanceTables.emplace(flatTermID, std::move(resolvedTable))
      .first->second;
}

void SNLDesignModeling::invalidateTruthTableCache_(
    const SNLInstance* instance) const {
  std::lock_guard<std::mutex> lock(instanceTruthTablesMutex_);
  instanceTruthTables_.erase(instance);
}

void SNLDesignModeling::addCombinatorialArc_(SNLBitTerm* input,
                                             SNLBitTerm* output) {
  TimingArcs* arcs = getOrCreateTimingArcs();
  if (hasGroupedArc(arcs->inputCombinatorialGroups_, input, output)) {
    throw NLException("Error while inserting in timing arcs");
  }
  insertInArcs(arcs->inputCombinatorialArcs_, input, output);
  insertInArcs(arcs->outputCombinatorialArcs_, output, input);
}

void SNLDesignModeling::addCombinatorialArc_(
    SNLBitTerm* input,
    SNLBitTerm* output,
    const std::string& parameterValue) {
  TimingArcs* arcs = getOrCreateTimingArcs(parameterValue);
  if (hasGroupedArc(arcs->inputCombinatorialGroups_, input, output)) {
    throw NLException("Error while inserting in timing arcs");
  }
  insertInArcs(arcs->inputCombinatorialArcs_, input, output);
  insertInArcs(arcs->outputCombinatorialArcs_, output, input);
}

void SNLDesignModeling::addCombinatorialArcs_(const BitTerms& inputs,
    const BitTerms& outputs, const std::string& parameterValue) {
  // Keep small declarations sparse. Divide to avoid overflow.
  if (inputs.size() <= 64 / outputs.size()) {
    for (auto* input : inputs) {
      for (auto* output : outputs) {
        addCombinatorialArc_(input, output, parameterValue);
      }
    }
    return;
  }
  auto* arcs = getOrCreateTimingArcs(parameterValue);
  auto inputGroup = std::make_shared<const TermArcs>(inputs.begin(), inputs.end());
  auto outputGroup = std::make_shared<const TermArcs>(outputs.begin(), outputs.end());
  if (inputGroup->size() != inputs.size() || outputGroup->size() != outputs.size()) {
    throw NLException("Error while inserting in timing arcs");
  }
  auto overlaps = [&](const TermArcs& existing) {
    const auto* smaller = &existing;
    const auto* larger = outputGroup.get();
    if (smaller->size() > larger->size()) {
      std::swap(smaller, larger);
    }
    for (auto* term : *smaller) {
      if (larger->contains(term)) {
        return true;
      }
    }
    return false;
  };
  // Shared groups need checking only once, even if many inputs reference them.
  std::set<const TermArcs*> checked;
  for (auto* input : *inputGroup) {
    if (auto it = arcs->inputCombinatorialArcs_.find(input);
        it != arcs->inputCombinatorialArcs_.end() && overlaps(it->second)) {
      throw NLException("Error while inserting in timing arcs");
    }
    if (auto it = arcs->inputCombinatorialGroups_.find(input);
        it != arcs->inputCombinatorialGroups_.end()) {
      for (const auto& group : it->second) {
        if (checked.insert(group.get()).second && overlaps(*group)) {
          throw NLException("Error while inserting in timing arcs");
        }
      }
    }
  }
  for (auto* input : *inputGroup) {
    arcs->inputCombinatorialGroups_[input].push_back(outputGroup);
  }
  for (auto* output : *outputGroup) {
    arcs->outputCombinatorialGroups_[output].push_back(inputGroup);
  }
}

void SNLDesignModeling::addInputToClockArc_(SNLBitTerm* input,
                                            SNLBitTerm* clock) {
  if (type_ not_eq Type::NO_PARAMETER) {
    throw NLException("Wrong SNLDesignModeling type for addInputToClockArc");
  }
  TimingArcs& arcs = std::get<Type::NO_PARAMETER>(model_);
  insertInArcs(arcs.inputToClockArcs_, input, clock);
  insertInArcs(arcs.clockToInputArcs_, clock, input);
}

void SNLDesignModeling::addClockToOutputArc_(SNLBitTerm* clock,
                                             SNLBitTerm* output) {
  if (type_ not_eq Type::NO_PARAMETER) {
    throw NLException("Wrong SNLDesignModeling type for addClockToOutputArc");
  }
  TimingArcs& arcs = std::get<Type::NO_PARAMETER>(model_);
  insertInArcs(arcs.outputToClockArcs_, output, clock);
  insertInArcs(arcs.clockToOutputArcs_, clock, output);
}

SNLDesignModeling::TimingArcs* SNLDesignModeling::getOrCreateTimingArcs(
    const std::string& parameterValue) {
  if (type_ == Type::NO_PARAMETER) {
    if (not parameterValue.empty()) {
      throw NLException("Contradictory type in SNLDesignModeling");
    }
    return &std::get<Type::NO_PARAMETER>(model_);
  } else {
    std::string paramValue = parameter_.second;
    if (not parameterValue.empty()) {
      paramValue = parameterValue;
    }
    ParameterizedArcs& parameterizedArcs =
        std::get<Type::PARAMETERIZED>(model_);
    auto ait = parameterizedArcs.find(paramValue);
    if (ait == parameterizedArcs.end()) {
      // create it
      auto result = parameterizedArcs.insert({paramValue, TimingArcs()});
      if (not result.second) {
        throw naja::NL::NLException("Error in Timing arcs insertion");
      }
      ait = result.first;
    }
    return &(ait->second);
  }
}

const SNLDesignModeling::TimingArcs* SNLDesignModeling::getTimingArcs(
    const SNLInstance* instance) const {
  if (type_ == Type::NO_PARAMETER) {
    return &std::get<Type::NO_PARAMETER>(model_);
  } else {
    const ParameterizedArcs& parameterizedArcs =
        std::get<Type::PARAMETERIZED>(model_);
    // find the parameter value
    if (instance != nullptr) {
      // //get Arcs from parameter
      auto parameter = parameter_.first;
      // find parameter in instance
      auto instParameter = instance->getInstParameter(NLName(parameter));
      if (instParameter) {
        auto value = instParameter->getValue();
        auto pit = parameterizedArcs.find(value);
        if (pit == parameterizedArcs.end()) {
          std::ostringstream reason;
          reason << "Parameter value <" << value << "> for Parameter <"
                 << parameter << "> cannot be found in design <"
                 << instance->getModel()->getName().getString()
                 << "> modeling. Existing values are: ";
          bool first = true;
          for (auto parcs : parameterizedArcs) {
            if (!first) {
              reason << ", ";
            }
            reason << parcs.first;
            first = false;
          }
          throw NLException(reason.str());
        }
        return &(pit->second);
      }
      // if not found then switch to default parameter
    }
    auto defaultParameterValue = parameter_.second;
    if (defaultParameterValue.empty()) {
      // LCOV_EXCL_START
      throw NLException("No Default parameter value while getting Timing Arcs");
      // LCOV_EXCL_STOP
    }
    auto ait = parameterizedArcs.find(defaultParameterValue);
    if (ait != parameterizedArcs.end()) {
      return &(ait->second);
    } else {
      // LCOV_EXCL_START
      std::ostringstream reason;
      reason << "cannot find " << defaultParameterValue
             << " in parameterized arcs.";
      throw NLException(reason.str());
      // LCOV_EXCL_STOP
    }
  }
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getCombinatorialOutputs_(
    SNLBitTerm* term) const {
  auto* arcs = getTimingArcs();
  return getCombinatorialArcs(arcs->inputCombinatorialArcs_, arcs->inputCombinatorialGroups_, term);
}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getCombinatorialOutputs_(
    SNLInstTerm* iterm) const {
    auto* arcs = getTimingArcs(iterm->getInstance());
    return getCombinatorialArcs(arcs->inputCombinatorialArcs_,
        arcs->inputCombinatorialGroups_, iterm->getBitTerm())
        .getTransformerCollection<SNLInstTerm*>([=](SNLBitTerm* term) {
          return iterm->getInstance()->getInstTerm(term);
        });
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getCombinatorialInputs_(
    SNLBitTerm* term) const {
    auto* arcs = getTimingArcs();
    return getCombinatorialArcs(arcs->outputCombinatorialArcs_, arcs->outputCombinatorialGroups_, term);
}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getCombinatorialInputs_(
    SNLInstTerm* iterm) const {
    auto* arcs = getTimingArcs(iterm->getInstance());
    return getCombinatorialArcs(arcs->outputCombinatorialArcs_,
        arcs->outputCombinatorialGroups_, iterm->getBitTerm())
        .getTransformerCollection<SNLInstTerm*>([=](SNLBitTerm* term) {
          return iterm->getInstance()->getInstTerm(term);
        });
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getClockRelatedInputs_(
    SNLBitTerm* term) const {GET_RELATED_TERMS_IN_ARCS(clockToInputArcs_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getClockRelatedOutputs_(
    SNLBitTerm* term) const {GET_RELATED_TERMS_IN_ARCS(clockToOutputArcs_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getInputRelatedClocks_(
    SNLBitTerm* term) const {GET_RELATED_TERMS_IN_ARCS(inputToClockArcs_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getOutputRelatedClocks_(
    SNLBitTerm* term) const {GET_RELATED_TERMS_IN_ARCS(outputToClockArcs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getClockRelatedInputs_(
    SNLInstTerm* iterm) const {GET_RELATED_INSTTERMS_IN_ARCS(clockToInputArcs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getClockRelatedOutputs_(
    SNLInstTerm* iterm) const {
    GET_RELATED_INSTTERMS_IN_ARCS(clockToOutputArcs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getInputRelatedClocks_(
    SNLInstTerm* iterm) const {GET_RELATED_INSTTERMS_IN_ARCS(inputToClockArcs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getOutputRelatedClocks_(
    SNLInstTerm* iterm) const {
  GET_RELATED_INSTTERMS_IN_ARCS(outputToClockArcs_)
}

void SNLDesignModeling::addCombinatorialArcs(const BitTerms& inputs,
                                             const BitTerms& outputs) {
  auto design = verifyInputs(inputs, "inputs", outputs, "outputs",
                             "addCombinatorialArcs");
  auto property = getOrCreateProperty(design, Type::NO_PARAMETER);
  auto modeling = property->getModeling();
  modeling->addCombinatorialArcs_(inputs, outputs);
}

void SNLDesignModeling::addCombinatorialArcs(const std::string& parameterValue,
                                             const BitTerms& inputs,
                                             const BitTerms& outputs) {
  auto design = verifyInputs(inputs, "inputs", outputs, "outputs",
                             "addCombinatorialArcs");
  auto property = getOrCreateProperty(design, Type::PARAMETERIZED);
  auto modeling = property->getModeling();
  modeling->addCombinatorialArcs_(inputs, outputs, parameterValue);
}

void SNLDesignModeling::addInputsToClockArcs(const BitTerms& inputs,
                                             SNLBitTerm* clock) {
  auto design =
      verifyInputs(inputs, "inputs", {clock}, "clock", "addInputsToClockArcs");
  auto property = getOrCreateProperty(design, Type::NO_PARAMETER);
  auto modeling = property->getModeling();
  for (auto input : inputs) {
    modeling->addInputToClockArc_(input, clock);
  }
}

void SNLDesignModeling::addClockToOutputsArcs(SNLBitTerm* clock,
                                              const BitTerms& outputs) {
  auto design = verifyInputs({clock}, "clock", outputs, "outputs",
                             "addClockToOutputsArcs");
  auto property = getOrCreateProperty(design, Type::NO_PARAMETER);
  auto modeling = property->getModeling();
  for (auto output : outputs) {
    modeling->addClockToOutputArc_(clock, output);
  }
}

void SNLDesignModeling::setParameter(SNLDesign* design,
                                     const std::string& name,
                                     const std::string& defaultValue) {
  auto parameter = design->getParameter(NLName(name));
  if (not parameter) {
    std::ostringstream reason;
    reason << "Parameter " << name << " is unknown in "
           << design->getName().getString();
    throw NLException(reason.str());
  }
  auto property = getOrCreateProperty(design, Type::PARAMETERIZED);
  auto modeling = property->getModeling();
  modeling->parameter_ = std::make_pair(name, defaultValue);
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getCombinatorialOutputs(
    SNLBitTerm* term) {
  auto property = getProperty(term->getDesign());
  if (property) {
    GET_RELATED_OBJECTS(SNLBitTerm, term, getDesign(), getCombinatorialOutputs_)
  } else {
    if (naja::NL::SNLDesignModeling::getTruthTableCount(term->getDesign()) > 0) {
      if (naja::NL::SNLDesignModeling::areDependenciesDefined(term)) {
        return getCombinatorialDepsFromTruthTable(term);
      }
    }
  }
  // return all outputs of the design
  return term->getDesign()->getBitTerms().getSubCollection(
      [](const SNLBitTerm* t) {
        return t->getDirection() != SNLTerm::Direction::Input;
      });
}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getCombinatorialOutputs(
    SNLInstTerm* iterm) {
  auto property = getProperty(iterm->getInstance()->getModel());
  if (property) {
    GET_RELATED_OBJECTS(SNLInstTerm, iterm, getInstance()->getModel(),
                        getCombinatorialOutputs_)
  } else {
    if (naja::NL::SNLDesignModeling::getTruthTableCount(
            iterm->getBitTerm()->getDesign()) > 0) {
      if (naja::NL::SNLDesignModeling::areDependenciesDefined(
              iterm->getBitTerm())) {
        return getCombinatorialDepsFromTruthTable(iterm->getBitTerm())
              .getTransformerCollection<SNLInstTerm*>(
                  [=](const SNLBitTerm* term) {
                    return iterm->getInstance()->getInstTerm(term);
                  });
      }
    }
  }
  // return all outputs of the instance
  return iterm->getInstance()
      ->getModel()
      ->getBitTerms()
      .getSubCollection([](const SNLBitTerm* t) {
        return t->getDirection() != SNLTerm::Direction::Input;
      })
      .getTransformerCollection<SNLInstTerm*>([=](const SNLBitTerm* term) {
        return iterm->getInstance()->getInstTerm(term);
      });
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getCombinatorialInputs(
    SNLBitTerm* term) {
  auto property = getProperty(term->getDesign());
  if (property) {
    GET_RELATED_OBJECTS(SNLBitTerm, term, getDesign(), getCombinatorialInputs_)
  } else {
    if (naja::NL::SNLDesignModeling::getTruthTableCount(term->getDesign()) >
        0) {
      auto snltt = naja::NL::SNLDesignModeling::getTruthTable(
          term->getDesign(), term->getOrderID());
      if (NLBitDependencies::countBitsForVector(snltt.getDependencies()) > 0) {
        return getCombinatorialDepsFromTruthTable(term);
      }
    }
  }
  // return all inputs of the design
  return term->getDesign()->getBitTerms().getSubCollection(
      [](const SNLBitTerm* t) {
        return t->getDirection() != SNLTerm::Direction::Output;
      });
}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getCombinatorialInputs(
    SNLInstTerm* iterm) {
  auto property = getProperty(iterm->getInstance()->getModel());
  if (property) {
    GET_RELATED_OBJECTS(SNLInstTerm, iterm, getInstance()->getModel(),
                        getCombinatorialInputs_)
  } else {
    if (naja::NL::SNLDesignModeling::getTruthTableCount(
            iterm->getInstance()->getModel()) > 0) {
      auto snltt = naja::NL::SNLDesignModeling::getTruthTable(
          iterm->getInstance()->getModel(), iterm->getBitTerm()->getOrderID());
      if (NLBitDependencies::countBitsForVector(snltt.getDependencies()) > 0) {
        return getCombinatorialDepsFromTruthTable(iterm->getBitTerm())
            .getTransformerCollection<SNLInstTerm*>(
                [=](const SNLBitTerm* term) {
                  return iterm->getInstance()->getInstTerm(term);
                });
      }
    }
    // return all inputs of the instance
  }
  return iterm->getInstance()
      ->getModel()
      ->getBitTerms()
      .getSubCollection([](const SNLBitTerm* t) {
        return t->getDirection() != SNLTerm::Direction::Output;
      })
      .getTransformerCollection<SNLInstTerm*>([=](const SNLBitTerm* term) {
        return iterm->getInstance()->getInstTerm(term);
      });
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getClockRelatedInputs(
    SNLBitTerm* clock){
    if (isDB0SequentialPrimitive(clock->getDesign())) {
      return getDB0ClockRelatedInputs(clock);
    }
    if (hasMemoryInterface(clock->getDesign())) {
      return getMemoryClockRelatedInputs(clock);
    }
    GET_RELATED_OBJECTS(SNLBitTerm, clock, getDesign(), getClockRelatedInputs_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getClockRelatedOutputs(
    SNLBitTerm* clock){
                                           if (isDB0SequentialPrimitive(clock->getDesign())) {
                                             return getDB0ClockRelatedOutputs(clock);
                                           }
                                           if (hasMemoryInterface(clock->getDesign())) {
                                             return getMemoryClockRelatedOutputs(clock);
                                           }
                                           GET_RELATED_OBJECTS(SNLBitTerm,
                                           clock,
                                           getDesign(),
                                           getClockRelatedOutputs_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getInputRelatedClocks(
    SNLBitTerm* input){
    if (isDB0SequentialPrimitive(input->getDesign())) {
      return getDB0InputRelatedClocks(input);
    }
    if (hasMemoryInterface(input->getDesign())) {
      return getMemoryInputRelatedClocks(input);
    }
    GET_RELATED_OBJECTS(SNLBitTerm, input, getDesign(), getInputRelatedClocks_)}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getOutputRelatedClocks(
    SNLBitTerm* output){
                                            if (isDB0SequentialPrimitive(output->getDesign())) {
                                              return getDB0OutputRelatedClocks(output);
                                            }
                                            if (hasMemoryInterface(output->getDesign())) {
                                              return getMemoryOutputRelatedClocks(output);
                                            }
                                            GET_RELATED_OBJECTS(SNLBitTerm,
                                            output,
                                            getDesign(),
                                            getOutputRelatedClocks_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getClockRelatedInputs(
    SNLInstTerm* clock){
                                            if (isDB0SequentialPrimitive(clock->getInstance()->getModel())) {
                                              return getDB0ClockRelatedInputs(clock);
                                            }
                                            if (hasMemoryInterface(clock->getInstance()->getModel())) {
                                              return getMemoryClockRelatedInputs(clock);
                                            }
                                            GET_RELATED_OBJECTS(SNLInstTerm,
                                            clock,
                                            getInstance() -> getModel(),
                                            getClockRelatedInputs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getClockRelatedOutputs(
    SNLInstTerm* clock){
                                            if (isDB0SequentialPrimitive(clock->getInstance()->getModel())) {
                                              return getDB0ClockRelatedOutputs(clock);
                                            }
                                            if (hasMemoryInterface(clock->getInstance()->getModel())) {
                                              return getMemoryClockRelatedOutputs(clock);
                                            }
                                            GET_RELATED_OBJECTS(SNLInstTerm,
                                            clock,
                                            getInstance()->getModel(),
                                            getClockRelatedOutputs_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getInputRelatedClocks(
    SNLInstTerm* input){
                                            if (isDB0SequentialPrimitive(input->getInstance()->getModel())) {
                                              return getDB0InputRelatedClocks(input);
                                            }
                                            if (hasMemoryInterface(input->getInstance()->getModel())) {
                                              return getMemoryInputRelatedClocks(input);
                                            }
                                            GET_RELATED_OBJECTS(SNLInstTerm,
                                            input,
                                            getInstance()->getModel(),
                                            getInputRelatedClocks_)}

NajaCollection<SNLInstTerm*> SNLDesignModeling::getOutputRelatedClocks(
    SNLInstTerm* output) {
  if (isDB0SequentialPrimitive(output->getInstance()->getModel())) {
    return getDB0OutputRelatedClocks(output);
  }
  if (hasMemoryInterface(output->getInstance()->getModel())) {
    return getMemoryOutputRelatedClocks(output);
  }
  GET_RELATED_OBJECTS(SNLInstTerm, output, getInstance()->getModel(),
                      getOutputRelatedClocks_)
}

void SNLDesignModeling::setMemoryInterface(
    SNLDesign* design,
    const MemoryInterface& memInterface) {
  if (!design->isPrimitive()) {
    throw NLException("Cannot add memory memInterface on non-primitive design");
  }
  validateMemoryInterfaceForDesign(design, memInterface);
  auto property = getOrCreateProperty(design, NO_PARAMETER);
  property->getModeling()->setMemoryInterface_(memInterface);
}

void SNLDesignModeling::setSequentialModel(
    SNLDesign* design,
    const SequentialModel& model) {
  if (!design || !design->isPrimitive()) {
    throw NLException("Cannot add sequential model on non-primitive design");
  }
  if (!model.isValid()) {
    throw NLException("Cannot add invalid sequential model");
  }
  for (const auto& state : model.states) {
    if (model.binaryEdges && !state.sampleClearPresetOnAssertion) {
      throw NLException("Binary edges require sampled clear/preset on every state");
    }
    if (bool(state.asyncLoad) != bool(state.asyncLoadData) ||
        (state.asyncLoad && (model.kind != SequentialModel::Kind::FlipFlop ||
          state.clear || state.preset || !state.asyncLoad->isValid() ||
          !state.asyncLoadData->isValid()))) {
      throw NLException("Invalid sampled asynchronous load: requires a flip-flop, paired async_load/async_load_data, and no clear/preset");
    }
    if (state.sampleClearPresetOnAssertion &&
        (model.kind != SequentialModel::Kind::FlipFlop ||
         !state.clear || !state.clear->isValid() || !state.preset || !state.preset->isValid())) {
      throw NLException("Sampled clear/preset requires a flip-flop with valid clear and preset expressions");
    }
  }
  auto property = getOrCreateProperty(design, NO_PARAMETER);
  std::lock_guard<std::mutex> lock(property->getModeling()->instanceSequentialModelsMutex_);
  property->getModeling()->setSequentialModel_(model);
}

bool SNLDesignModeling::hasSequentialModel(const SNLDesign* design) {
  auto property = design ? getProperty(design) : nullptr;
  return property && property->getModeling()->hasSequentialModel_();
}

const SNLDesignModeling::SequentialModel&
SNLDesignModeling::getSequentialModel(const SNLDesign* design) {
  auto property = design ? getProperty(design) : nullptr;
  if (!property || !property->getModeling()->hasSequentialModel_()) {
    throw NLException("Design has no sequential model");
  }
  if (!property->getModeling()->sequentialModels_.empty()) {
    throw NLException("Parameterized sequential model requires an instance: " +
        design->getDescription() + "; use getSequentialModel(instance) to resolve instance overrides and defaults");
  }
  return property->getModeling()->getSequentialModel_();
}

void SNLDesignModeling::setSequentialModelFromParameters(
    SNLDesign* design, const std::vector<std::string>& parameters,
    const SequentialModelTable& models) {
  const std::string context = "SNLDesignModeling::setSequentialModelFromParameters: " +
      (design ? design->getDescription() : std::string("<null design>"));
  auto fail = [&context](const std::string& detail) {
    throw NLException(context + ": " + detail);
  };
  if (!design) fail("cannot attach a model table to a null design");
  if (!design->isPrimitive()) fail("destination must be a primitive design");
  if (parameters.empty()) fail("parameter list is empty; declare at least one numeric selector");
  if (models.empty()) fail("model table is empty; declare at least one parameter-value entry");
  std::set<std::string> names;
  for (size_t i = 0; i < parameters.size(); ++i) {
    const auto& name = parameters[i];
    const auto field = "parameters[" + std::to_string(i) + "] <" + name + ">: ";
    auto* parameter = design->getParameter(NLName(name));
    if (!parameter) fail(field + "parameter is not declared on this primitive");
    if (parameter->getType() == SNLParameter::Type::String) {
      fail(field + "type String is unsupported; expected Binary, Boolean, or Decimal");
    }
    if (!names.insert(name).second) fail(field + "duplicate selector name; each parameter must appear once");
  }
  size_t entryIndex = 0;
  for (const auto& [values, model] : models) {
    std::ostringstream key;
    key << "models[" << entryIndex++ << "] values=[";
    for (size_t i = 0; i < values.size(); ++i) {
      if (i) key << ", ";
      key << (i < parameters.size() ? parameters[i] : "<extra>") << "=" << values[i];
    }
    key << "]: ";
    const auto entry = key.str();
    if (values.size() != parameters.size()) {
      fail(entry + "key has " + std::to_string(values.size()) + " values; expected " +
          std::to_string(parameters.size()) + " in declared parameter order");
    }
    if (model.kind != SequentialModel::Kind::FlipFlop && model.kind != SequentialModel::Kind::Latch) {
      fail(entry + "invalid kind enum value " + std::to_string(static_cast<int>(model.kind)) +
          "; expected FlipFlop or Latch");
    }
    if (model.states.empty()) fail(entry + "states is empty; at least one state is required");
    if (model.outputs.empty()) fail(entry + "outputs is empty; at least one output is required");
    auto validateExpression = [&](const BooleanExpression& expression, const std::string& field) {
      const auto prefix = entry + field + ": ";
      if (!expression.isValid()) {
        fail(prefix + "root node index " + std::to_string(expression.root) +
            " is outside node array of size " + std::to_string(expression.nodes.size()));
      }
      for (size_t i = 0; i < expression.nodes.size(); ++i) {
        const auto& node = expression.nodes[i];
        const auto nodeContext = prefix + "nodes[" + std::to_string(i) + "]: ";
        using Op = BooleanExpression::Operator;
        if (node.operation < Op::Constant || node.operation > Op::Xor) {
          fail(nodeContext + "invalid operator enum value " + std::to_string(static_cast<int>(node.operation)) +
              "; expected Constant, Term, State, Not, And, Or, or Xor");
        }
        const char* operatorNames[] = {"Constant", "Term", "State", "Not", "And", "Or", "Xor"};
        const bool leaf = node.operation == Op::Constant || node.operation == Op::Term || node.operation == Op::State;
        const size_t expectedOperands = leaf ? 0 : node.operation == Op::Not ? 1 : 2;
        if (node.operands.size() != expectedOperands) {
          fail(nodeContext + "operator " + operatorNames[static_cast<size_t>(node.operation)] +
              " has " + std::to_string(node.operands.size()) + " operands; expected " + std::to_string(expectedOperands));
        }
        if (node.operation == Op::Term && !node.term) fail(nodeContext + "Term node has a null term");
        if (node.operation == Op::Term && node.term->getDesign() != design) {
          fail(nodeContext + "term " + node.term->getDescription() + " belongs to " +
              node.term->getDesign()->getDescription() + "; expected the destination primitive");
        }
        if (node.operation == Op::State && node.state >= model.states.size()) {
          fail(nodeContext + "state index " + std::to_string(node.state) + " is outside states array of size " +
              std::to_string(model.states.size()));
        }
        for (size_t j = 0; j < node.operands.size(); ++j) {
          if (node.operands[j] >= i) {
            fail(nodeContext + "operands[" + std::to_string(j) + "]=" + std::to_string(node.operands[j]) +
                " must refer to an earlier node (index < " + std::to_string(i) + "); cyclic/forward references are unsupported");
          }
        }
      }
    };
    validateExpression(model.clockedOn, "clocked_on");
    for (size_t i = 0; i < model.states.size(); ++i) {
      const auto& state = model.states[i];
      const auto field = "states[" + std::to_string(i) + "]";
      if (state.clearPresetValue < SequentialState::ClearPresetValue::Zero ||
          state.clearPresetValue > SequentialState::ClearPresetValue::Unknown) {
        fail(entry + field + ".clear_preset_value: invalid enum value " +
            std::to_string(static_cast<int>(state.clearPresetValue)) + "; expected Zero, One, Hold, Toggle, or Unknown");
      } // LCOV_EXCL_LINE: unreachable fallthrough after the throwing diagnostic.
      validateExpression(state.nextState, field + ".next_state"); // LCOV_EXCL_LINE: Clang attributes the preceding diagnostic's unreachable fallthrough here; validation is tested.
      if (state.clear) validateExpression(*state.clear, field + ".clear");
      if (state.preset) validateExpression(*state.preset, field + ".preset");
      if (model.binaryEdges && !state.sampleClearPresetOnAssertion) {
        fail(field + ": binary edges require sampled clear/preset on every state");
      }
      if (state.sampleClearPresetOnAssertion &&
          (model.kind != SequentialModel::Kind::FlipFlop || !state.clear || !state.preset)) {
        fail(field + ": sampled clear/preset requires a flip-flop with clear and preset");
      }
      if (bool(state.asyncLoad) != bool(state.asyncLoadData)) fail(field + ": async_load and async_load_data must be paired");
      if (state.asyncLoad) {
        if (model.kind != SequentialModel::Kind::FlipFlop || state.clear || state.preset)
          fail(field + ": sampled asynchronous load requires a flip-flop without clear/preset");
        validateExpression(*state.asyncLoad, field + ".async_load");
        validateExpression(*state.asyncLoadData, field + ".async_load_data");
      }
    }
    std::set<SNLBitTerm*> outputs;
    for (size_t i = 0; i < model.outputs.size(); ++i) {
      const auto& output = model.outputs[i];
      const auto field = "outputs[" + std::to_string(i) + "]";
      if (!output.term) fail(entry + field + ": output term is null");
      if (output.term->getDesign() != design) {
        fail(entry + field + ": term " + output.term->getDescription() + " belongs to " +
            output.term->getDesign()->getDescription() + "; expected the destination primitive");
      }
      if (output.term->getDirection() != SNLTerm::Direction::Output) {
        fail(entry + field + ": term " + output.term->getDescription() + "; expected direction Output");
      }
      if (!outputs.insert(output.term).second) fail(entry + field + ": duplicate output term " + output.term->getDescription());
      validateExpression(output.function, field + ".function");
    }
  }
  auto* modeling = getOrCreateProperty(design, NO_PARAMETER)->getModeling();
  std::lock_guard<std::mutex> lock(modeling->instanceSequentialModelsMutex_);
  modeling->instanceSequentialModels_.clear();
  modeling->sequentialModel_.reset();
  modeling->sequentialParameters_ = parameters;
  modeling->sequentialModels_ = models;
}

bool SNLDesignModeling::hasSequentialModelFromParameters(const SNLDesign* design) {
  auto* property = design ? getProperty(design) : nullptr;
  return property && !property->getModeling()->sequentialModels_.empty();
}

const SNLDesignModeling::SequentialModel&
SNLDesignModeling::getSequentialModel(const SNLInstance* instance) {
  if (!instance) throw NLException("SNLDesignModeling::getSequentialModel(instance): null instance; expected a live SNLInstance");
  auto* design = instance->getModel();
  if (!hasSequentialModelFromParameters(design)) {
    if (!hasSequentialModel(design)) {
      throw NLException("SNLDesignModeling::getSequentialModel: " + instance->getDescription() +
          "; primitive " + design->getDescription() + " has no sequential model; attach a static model or parameter table first");
    }
    return getSequentialModel(design);
  }
  auto* modeling = getProperty(design)->getModeling();
  std::lock_guard<std::mutex> lock(modeling->instanceSequentialModelsMutex_);
  std::vector<std::string> literals;
  for (const auto& name : modeling->sequentialParameters_) {
    auto* parameter = design->getParameter(NLName(name));
    auto* override = instance->getInstParameter(NLName(name));
    if (!parameter || (!override && !parameter->hasDefaultValue())) {
      throw NLException("Missing required sequential model parameter <" + name +
          "> on instance <" + instance->getName().getString() + ">; " + instance->getDescription() +
          "; primitive " + design->getDescription() + "; " +
          (!parameter ? "selector declaration was removed from the primitive" :
           "no instance override and no parameter default; create an SNLInstParameter override or declare a default"));
    }
    literals.push_back(override ? override->getValue() : parameter->getValue());
  }
  auto cached = modeling->instanceSequentialModels_.find(instance);
  if (cached != modeling->instanceSequentialModels_.end() &&
      cached->second.values == literals) return *cached->second.model;
  std::vector<uint64_t> values;
  for (size_t i = 0; i < literals.size(); ++i) {
    try {
      values.push_back(parseTruthTableParameterValue(literals[i], 1));
    } catch (const NLException& error) {
      std::string cause = error.what();
      for (const std::string label : {"truth-table", "Truth-table"}) {
        size_t position = 0;
        while ((position = cause.find(label, position)) != std::string::npos) {
          cause.replace(position, label.size(), "numeric");
          position += 7;
        }
      }
      throw NLException("Sequential model parameter <" + modeling->sequentialParameters_[i] + "> on instance <" +
          instance->getName().getString() + ">; " + instance->getDescription() +
          "; primitive " + design->getDescription() + "; raw value <" + literals[i] +
          "> from " + (instance->getInstParameter(NLName(modeling->sequentialParameters_[i])) ?
          "instance override" : "parameter default") + "; expected an unsigned value representable in 64 bits: " + cause);
    }
  }
  auto selected = modeling->sequentialModels_.find(values);
  if (selected == modeling->sequentialModels_.end()) {
    std::ostringstream reason;
    reason << "No sequential model matches parameters on instance <" << instance->getName().getString()
        << ">; " << instance->getDescription() << "; primitive " << design->getDescription() << "; resolved values=[";
    for (size_t i = 0; i < values.size(); ++i) {
      if (i) reason << ", ";
      reason << modeling->sequentialParameters_[i] << "=" << values[i] << " (raw <" << literals[i] << ">, "
          << (instance->getInstParameter(NLName(modeling->sequentialParameters_[i])) ? "override" : "default") << ")";
    }
    reason << "]; available keys in declared parameter order=[";
    bool first = true;
    for (const auto& [key, model] : modeling->sequentialModels_) {
      if (!first) reason << ", ";
      first = false;
      reason << "[";
      for (size_t i = 0; i < key.size(); ++i) {
        if (i) reason << ", ";
        reason << modeling->sequentialParameters_[i] << "=" << key[i];
      }
      reason << "]";
    }
    reason << "]; declare a matching table entry or correct the instance parameter values";
    throw NLException(reason.str());
  }
  modeling->instanceSequentialModels_[instance] = {std::move(literals), &selected->second};
  return selected->second;
}

void SNLDesignModeling::invalidateSequentialModelCache(const SNLInstance* instance) {
  if (!instance) return;
  if (auto* property = getProperty(instance->getModel())) {
    auto* modeling = property->getModeling();
    std::lock_guard<std::mutex> lock(modeling->instanceSequentialModelsMutex_);
    modeling->instanceSequentialModels_.erase(instance);
  }
}

void SNLDesignModeling::setRolesFromParameters(
    SNLDesign* design, const std::vector<std::string>& parameters,
    const TermRoleTable& roles) {
  const std::string context = "SNLDesignModeling::setRolesFromParameters: " +
      (design ? design->getDescription() : "<null design>");
  auto fail = [&context](const std::string& detail) {
    throw NLException(context + ": " + detail);
  };
  if (!design || !design->isPrimitive()) fail("destination must be a primitive design");
  if (parameters.empty() || roles.empty()) fail("parameter list and role table must be nonempty");
  std::set<std::string> names;
  for (const auto& name : parameters) {
    auto* parameter = design->getParameter(NLName(name));
    if (!parameter) fail("unknown selector parameter <" + name + ">");
    if (parameter->getType() == SNLParameter::Type::String) {
      fail("selector <" + name + "> must be Binary, Boolean, or Decimal");
    }
    if (!names.insert(name).second) fail("duplicate selector parameter <" + name + ">");
  }
  for (const auto& [values, entry] : roles) {
    if (values.size() != parameters.size()) fail("values must match the declared parameter order and count");
    for (const auto& [term, role] : entry) {
      if (!term || term->getDesign() != design) fail("role term must belong to the destination primitive");
      if (role.role < SNLTermRole::Clock || role.role > SNLTermRole::AsyncLoadData) fail("invalid SNLTermRole");
      if (role.activeLevel < SNLActiveLevel::High || role.activeLevel > SNLActiveLevel::NA) fail("invalid SNLActiveLevel");
    }
  }
  auto* modeling = getOrCreateProperty(design, NO_PARAMETER)->getModeling();
  modeling->roleParameters_ = parameters;
  modeling->parameterRoles_ = roles;
}

bool SNLDesignModeling::hasRolesFromParameters(const SNLDesign* design) {
  auto* property = design ? getProperty(design) : nullptr;
  return property && !property->getModeling()->parameterRoles_.empty();
}

SNLDesignModeling::TermRole SNLDesignModeling::getTermRole_(const SNLInstTerm* term) const {
  auto* instance = term->getInstance();
  auto* design = instance->getModel();
  const std::string context = "Term roles on " + instance->getDescription() +
      "; primitive " + design->getDescription();
  std::vector<uint64_t> values;
  for (const auto& name : roleParameters_) {
    auto* parameter = design->getParameter(NLName(name));
    auto* override = instance->getInstParameter(NLName(name));
    if (!parameter || (!override && !parameter->hasDefaultValue())) {
      throw NLException(context + ": missing required role parameter <" + name + ">");
    }
    const auto& literal = override ? override->getValue() : parameter->getValue();
    try {
      values.push_back(parseTruthTableParameterValue(literal, 1));
    } catch (const NLException& error) {
      throw NLException(context + ": invalid role parameter <" + name + "> raw value <" + literal +
          "> from " + (override ? "instance override" : "parameter default") + ": " + error.what());
    }
  }
  auto selected = parameterRoles_.find(values);
  if (selected == parameterRoles_.end()) {
    std::ostringstream reason;
    reason << context << ": no term roles match resolved parameters [";
    for (size_t i = 0; i < values.size(); ++i) {
      if (i) reason << ", ";
      reason << roleParameters_[i] << "=" << values[i];
    }
    reason << "]; declare a matching role table entry";
    throw NLException(reason.str());
  }
  auto role = selected->second.find(term->getBitTerm());
  if (role != selected->second.end()) return role->second;
  return {getTermRole(term->getBitTerm()), getActiveLevel(term->getBitTerm())};
}

void SNLDesignModeling::setTermRole(
    SNLBitTerm* term, SNLTermRole role, SNLActiveLevel activeLevel) {
  if (!term || !term->getDesign()->isLeaf()) return;
  auto property = getOrCreateProperty(term->getDesign(), NO_PARAMETER);
  property->getModeling()->setTermRole_(term, role, activeLevel);
}

namespace {
SNLDesignModeling::SNLTermRole getMemoryTermRole(
    const SNLBitTerm* term,
    const SNLDesignModeling::MemoryInterface& memory) {
  using Role = SNLDesignModeling::SNLTermRole;
  using ResetMode = SNLDesignModeling::MemoryResetMode;
  if (isMemoryClockTerm(memory, term)) return Role::Clock;
  if (term == memory.reset &&
      (memory.resetMode == ResetMode::AsyncLow ||
       memory.resetMode == ResetMode::AsyncHigh)) {
    return Role::AsyncReset;
  }
  if (term == memory.reset &&
      (memory.resetMode == ResetMode::SyncLow ||
       memory.resetMode == ResetMode::SyncHigh)) {
    return Role::SyncReset;
  }
  auto contains = [term](const SNLDesignModeling::BitTerms& terms) {
    return std::find(terms.begin(), terms.end(), term) != terms.end();
  };
  for (const auto& port : memory.readPorts) {
    if (term == port.reset && (port.resetMode == ResetMode::SyncHigh || port.resetMode == ResetMode::SyncLow))
      return Role::SyncReset;
    if (term == port.reset) return Role::AsyncReset;
    if (contains(port.address)) return Role::MemoryReadAddress;
    if (contains(port.data)) return Role::MemoryReadData;
    if (contains(port.enables)) return Role::Enable;
  }
  for (const auto& port : memory.writePorts) {
    if (contains(port.address)) return Role::MemoryWriteAddress;
    if (contains(port.data)) return Role::MemoryWriteData;
    if (contains(port.mask) || contains(port.enables)) {
      return Role::MemoryWriteEnable;
    }
  }
  return Role::Other;
}
}

SNLDesignModeling::SNLTermRole SNLDesignModeling::getTermRole(
    const SNLBitTerm* term) {
  if (!term) return SNLTermRole::Other;
  auto* design = term->getDesign();
  if (hasMemoryInterface(design)) {
    return getMemoryTermRole(term, getMemoryInterface(design));
  }
  if (auto property = getProperty(design)) {
    return property->getModeling()->getTermRole_(term).role;
  }
  return SNLTermRole::Other;
}

SNLDesignModeling::SNLTermRole SNLDesignModeling::getTermRole(
    const SNLInstTerm* term) {
  if (!term) return SNLTermRole::Other;
  if (hasRolesFromParameters(term->getBitTerm()->getDesign())) {
    return getProperty(term->getBitTerm()->getDesign())->getModeling()->getTermRole_(term).role;
  }
  return getTermRole(term->getBitTerm());
}

SNLDesignModeling::SNLActiveLevel SNLDesignModeling::getActiveLevel(
    const SNLBitTerm* term) {
  if (!term) return SNLActiveLevel::NA;
  if (hasMemoryInterface(term->getDesign()) && isReset(term)) {
    return getResetActiveLevel(term);
  }
  if (auto property = getProperty(term->getDesign())) {
    return property->getModeling()->getTermRole_(term).activeLevel;
  }
  return SNLActiveLevel::NA;
}

SNLDesignModeling::SNLActiveLevel SNLDesignModeling::getActiveLevel(
    const SNLInstTerm* term) {
  if (!term) return SNLActiveLevel::NA;
  if (hasRolesFromParameters(term->getBitTerm()->getDesign())) {
    return getProperty(term->getBitTerm()->getDesign())->getModeling()->getTermRole_(term).activeLevel;
  }
  return getActiveLevel(term->getBitTerm());
}

SNLDesignModeling::SNLActiveLevel SNLDesignModeling::getResetActiveLevel(
    const SNLBitTerm* term) {
  auto role = getTermRole(term);
  if (role != SNLTermRole::AsyncReset && role != SNLTermRole::AsyncSet &&
      role != SNLTermRole::SyncReset && role != SNLTermRole::SyncSet) {
    return SNLActiveLevel::NA;
  }
  if (term && hasMemoryInterface(term->getDesign())) {
    auto memory = getMemoryInterface(term->getDesign());
    for (const auto& port : memory.readPorts) if (term == port.reset)
      return (port.resetMode == MemoryResetMode::AsyncLow || port.resetMode == MemoryResetMode::SyncLow)
        ? SNLActiveLevel::Low : SNLActiveLevel::High;
    if (term == memory.reset) {
      return (memory.resetMode == MemoryResetMode::AsyncLow ||
              memory.resetMode == MemoryResetMode::SyncLow)
          ? SNLActiveLevel::Low : SNLActiveLevel::High;
    }
  }
  if (term) {
    if (auto property = getProperty(term->getDesign())) {
      return property->getModeling()->getTermRole_(term).activeLevel;
    }
  }
  return SNLActiveLevel::NA; // LCOV_EXCL_LINE defensive inconsistent role fallback
}

SNLDesignModeling::SNLActiveLevel SNLDesignModeling::getResetActiveLevel(
    const SNLInstTerm* term) {
  if (!term) return SNLActiveLevel::NA;
  if (hasRolesFromParameters(term->getBitTerm()->getDesign())) {
    const auto role = getProperty(term->getBitTerm()->getDesign())->getModeling()->getTermRole_(term);
    return role.role == SNLTermRole::AsyncReset || role.role == SNLTermRole::AsyncSet ||
        role.role == SNLTermRole::SyncReset || role.role == SNLTermRole::SyncSet
        ? role.activeLevel : SNLActiveLevel::NA;
  }
  return getResetActiveLevel(term->getBitTerm());
}

#define DEFINE_TERM_ROLE_PREDICATE(NAME, ROLE)                    \
  bool SNLDesignModeling::NAME(const SNLBitTerm* term) {          \
    return getTermRole(term) == SNLTermRole::ROLE;                \
  }                                                               \
  bool SNLDesignModeling::NAME(const SNLInstTerm* term) {         \
    return getTermRole(term) == SNLTermRole::ROLE;                \
  }

DEFINE_TERM_ROLE_PREDICATE(isClock, Clock)
DEFINE_TERM_ROLE_PREDICATE(isAsyncReset, AsyncReset)
DEFINE_TERM_ROLE_PREDICATE(isAsyncSet, AsyncSet)
DEFINE_TERM_ROLE_PREDICATE(isSyncReset, SyncReset)
DEFINE_TERM_ROLE_PREDICATE(isSyncSet, SyncSet)
DEFINE_TERM_ROLE_PREDICATE(isEnable, Enable)
#undef DEFINE_TERM_ROLE_PREDICATE

bool SNLDesignModeling::isReset(const SNLBitTerm* term) {
  return isAsyncReset(term) || isSyncReset(term);
}
bool SNLDesignModeling::isReset(const SNLInstTerm* term) {
  return isAsyncReset(term) || isSyncReset(term);
}
bool SNLDesignModeling::isDataInput(const SNLBitTerm* term) {
  auto role = getTermRole(term);
  return role == SNLTermRole::DataInput || role == SNLTermRole::MemoryWriteData ||
      role == SNLTermRole::AsyncLoadData;
}
bool SNLDesignModeling::isDataInput(const SNLInstTerm* term) {
  auto role = getTermRole(term);
  return role == SNLTermRole::DataInput || role == SNLTermRole::MemoryWriteData ||
      role == SNLTermRole::AsyncLoadData;
}
bool SNLDesignModeling::isDataOutput(const SNLBitTerm* term) {
  auto role = getTermRole(term);
  return role == SNLTermRole::DataOutput || role == SNLTermRole::MemoryReadData;
}
bool SNLDesignModeling::isDataOutput(const SNLInstTerm* term) {
  auto role = getTermRole(term);
  return role == SNLTermRole::DataOutput || role == SNLTermRole::MemoryReadData;
}

namespace {
NajaCollection<SNLBitTerm*> getTermsWithRole(
    const SNLDesign* design, SNLDesignModeling::SNLTermRole role) {
  if (!design) return NajaCollection<SNLBitTerm*>();
  if (SNLDesignModeling::hasMemoryInterface(design)) {
    auto memory = SNLDesignModeling::getMemoryInterface(design);
    return design->getBitTerms().getSubCollection(
        [role, memory = std::move(memory)](const SNLBitTerm* term) {
          return getMemoryTermRole(term, memory) == role;
        });
  }
  return design->getBitTerms().getSubCollection([role](const SNLBitTerm* term) {
    return SNLDesignModeling::getTermRole(term) == role;
  });
}
}

NajaCollection<SNLBitTerm*> SNLDesignModeling::getClockTerms(const SNLDesign* design) {
  return getTermsWithRole(design, SNLTermRole::Clock);
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getAsyncResetTerms(const SNLDesign* design) {
  return getTermsWithRole(design, SNLTermRole::AsyncReset);
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getAsyncSetTerms(const SNLDesign* design) {
  return getTermsWithRole(design, SNLTermRole::AsyncSet);
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getSyncResetTerms(const SNLDesign* design) {
  return getTermsWithRole(design, SNLTermRole::SyncReset);
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getSyncSetTerms(const SNLDesign* design) {
  return getTermsWithRole(design, SNLTermRole::SyncSet);
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getDataInputTerms(const SNLDesign* design) {
  if (!design) return NajaCollection<SNLBitTerm*>();
  if (hasMemoryInterface(design)) {
    auto memory = getMemoryInterface(design);
    return design->getBitTerms().getSubCollection(
        [memory = std::move(memory)](const SNLBitTerm* term) {
          return getMemoryTermRole(term, memory) == SNLTermRole::MemoryWriteData;
        });
  }
  return design->getBitTerms().getSubCollection([](const SNLBitTerm* term) {
    return SNLDesignModeling::isDataInput(term);
  });
}
NajaCollection<SNLBitTerm*> SNLDesignModeling::getOutputTerms(const SNLDesign* design) {
  if (!design) return NajaCollection<SNLBitTerm*>();
  if (hasMemoryInterface(design)) {
    auto memory = getMemoryInterface(design);
    return design->getBitTerms().getSubCollection(
        [memory = std::move(memory)](const SNLBitTerm* term) {
          return getMemoryTermRole(term, memory) == SNLTermRole::MemoryReadData;
        });
  }
  return design->getBitTerms().getSubCollection([](const SNLBitTerm* term) {
    return SNLDesignModeling::isDataOutput(term);
  });
}

bool SNLDesignModeling::hasMemoryInterface(const SNLDesign* design) {
  if (!design) {
    return false;
  }
  if (auto property = getProperty(design)) {
    if (property->getModeling()->hasMemoryInterface_()) {
      return true;
    }
  }
  return NLDB0::isMemory(design);
}

SNLDesignModeling::MemoryInterface SNLDesignModeling::getMemoryInterface(
    const SNLDesign* design) {
  if (!design) {
    throw NLException("SNLDesignModeling::getMemoryInterface: null design");
  }
  if (auto property = getProperty(design)) {
    if (property->getModeling()->hasMemoryInterface_()) {
      return property->getModeling()->getMemoryInterface_();
    }
  }
  if (NLDB0::isMemory(design)) {
    return buildDB0MemoryInterface(design);
  }
  throw NLException(
      "SNLDesignModeling::getMemoryInterface: design has no memory memInterface");
}

SNLDesignModeling::MemoryInterface SNLDesignModeling::getMemoryInterface(
    const SNLInstance* instance) {
  if (!instance) {
    throw NLException("SNLDesignModeling::getMemoryInterface: null instance");
  }
  auto memInterface = getMemoryInterface(instance->getModel());
  if (NLDB0::isMemory(instance->getModel())) {
    const auto signature = NLDB0::getMemorySignature(instance);
    memInterface.width = signature.width;
    memInterface.depth = signature.depth;
    memInterface.abits = signature.abits;
    memInterface.resetMode = convertMemoryResetMode(signature.resetMode);
  }
  // Elaboration may instantiate a generic memory primitive with only a subset
  // of ports connected. Return the effective instance memInterface, not the full
  // primitive declaration, so clients only model observable/driveable ports.
  if (!isConnectedInstanceBitTerm(instance, memInterface.clock)) {
    memInterface.clock = nullptr;
  }
  if (memInterface.reset && !isConnectedInstanceBitTerm(instance, memInterface.reset)) {
    memInterface.reset = nullptr;
  }
  std::vector<MemoryReadPort> connectedReadPorts;
  connectedReadPorts.reserve(memInterface.readPorts.size());
  for (const auto& readPort : memInterface.readPorts) {
    if (isConnectedReadPort(instance, readPort)) {
      connectedReadPorts.push_back(readPort);
    }
  }
  memInterface.readPorts = std::move(connectedReadPorts);
  std::vector<MemoryWritePort> connectedWritePorts;
  connectedWritePorts.reserve(memInterface.writePorts.size());
  for (const auto& writePort : memInterface.writePorts) {
    if (isConnectedWritePort(instance, writePort)) {
      connectedWritePorts.push_back(writePort);
    }
  }
  memInterface.writePorts = std::move(connectedWritePorts);
  return memInterface;
}

void SNLDesignModeling::setTruthTableFromParameter(
    SNLDesign* design,
    SNLBitTerm* output,
    const BitTerms& inputs,
    SNLParameter* parameter,
    size_t parameterBitOffset) {
  if (!design || !output || !parameter) {
    throw NLException(
        "SNLDesignModeling::setTruthTableFromParameter: null argument");
  }
  if (!design->isPrimitive()) {
    throw NLException(
        "Cannot add parameter-derived truth table on non-primitive design");
  }
  if (output->getDesign() != design ||
      output->getDirection() == SNLTerm::Direction::Input) {
    throw NLException(
        "Parameter-derived truth table output is not an output of the design");
  }
  if (parameter->getDesign() != design) {
    throw NLException(
        "Parameter-derived truth table parameter belongs to another design");
  }
  if (inputs.empty() || inputs.size() > 6) {
    throw NLException(
        "Parameter-derived truth tables require between 1 and 6 inputs");
  }
  if (getTruthTableProperty(design)) {
    throw NLException("Design already has a Truth Table");
  }

  std::vector<size_t> dependencies;
  dependencies.reserve(inputs.size());
  for (auto* input : inputs) {
    if (!input || input->getDesign() != design ||
        input->getDirection() == SNLTerm::Direction::Output) {
      throw NLException(
          "Parameter-derived truth table input is not an input of the design");
    }
    if (!dependencies.empty() &&
        input->getOrderID() <= dependencies.back()) {
      throw NLException(
          "Parameter-derived truth table inputs must follow design order");
    }
    dependencies.push_back(input->getOrderID());
  }

  const uint64_t defaultBits = getParameterTruthTableBits(
      parameter->getValue(), inputs.size(), parameterBitOffset);
  ParameterTruthTable parameterTruthTable{
      parameter,
      parameterBitOffset,
      SNLTruthTable(
          inputs.size(), defaultBits,
          NLBitDependencies::encodeBits(dependencies))};
  auto property = getOrCreateProperty(design, Type::NO_PARAMETER);
  if (property->getModelingType() != Type::NO_PARAMETER) {
    throw NLException(
        "Parameter-derived truth tables require non-parameterized timing arcs");
  }
  auto* modeling = property->getModeling();
  modeling->setTruthTableFromParameter_(
      output->getOrderID(), parameterTruthTable);
  for (auto* input : inputs) {
    modeling->addCombinatorialArc_(input, output);
  }
}

SNLDesignModeling::BooleanExpression
SNLDesignModeling::mergeAssociativeOperators(BooleanExpression expression) {
  using Op = BooleanExpression::Operator;
  BooleanExpression result;
  bool needsMerge = false;
  // Require topological order, as in SequentialModel, before traversing.
  if (!expression.isValid()) throw NLException("Boolean expression has no root");
  for (size_t i = 0; i < expression.nodes.size(); ++i) {
    const auto& node = expression.nodes[i];
    const bool leaf = node.operation == Op::Constant || node.operation == Op::Term || node.operation == Op::State;
    if (node.operation < Op::Constant || node.operation > Op::Xor ||
        (leaf && !node.operands.empty()) ||
        (node.operation == Op::Not && node.operands.size() != 1) ||
        (!leaf && node.operation != Op::Not && node.operands.size() < 2)) {
      throw NLException("Malformed Boolean expression node");
    }
    for (auto operand : node.operands) {
      if (operand >= i) throw NLException("Boolean expression requires earlier operands");
      if ((node.operation == Op::And || node.operation == Op::Or || node.operation == Op::Xor) &&
          expression.nodes[operand].operation == node.operation) needsMerge = true;
    }
  }
  if (!needsMerge) return expression;
  auto append = [&](auto&& self, BooleanExpression::NodeID id) -> BooleanExpression::NodeID {
    const auto& original = expression.nodes[id];
    BooleanExpression::Node node{original.operation, original.constant, original.term, original.state, {}};
    const bool associative = node.operation == Op::And || node.operation == Op::Or || node.operation == Op::Xor;
    std::vector<BooleanExpression::NodeID> operands;
    operands.reserve(original.operands.size());
    auto collect = [&](auto&& collectSelf, BooleanExpression::NodeID child) -> void {
      if (associative && expression.nodes[child].operation == node.operation) {
        for (auto operand : expression.nodes[child].operands) collectSelf(collectSelf, operand);
      } else {
        operands.push_back(self(self, child));
      }
    };
    for (auto operand : original.operands) collect(collect, operand);
    node.operands = std::move(operands);
    result.nodes.push_back(std::move(node));
    return result.nodes.size() - 1;
  };
  result.nodes.reserve(expression.nodes.size());
  result.root = append(append, expression.root);
  return result;
}

void SNLDesignModeling::setFunction(SNLBitTerm* output, const BooleanExpression& function) {
  setFunction(output, BooleanExpression(function));
}

void SNLDesignModeling::setFunction(SNLBitTerm* output, BooleanExpression&& function) {
  auto fail = [](const char* reason) { throw NLException(std::string("SNLDesignModeling::setFunction: ") + reason); };
  if (!output || output->getDirection() != SNLTerm::Direction::Output || !output->getDesign()->isLeaf())
    fail("expected an output of a leaf design");
  auto* design = output->getDesign();
  if (isSequential(design)) fail("sequential designs use SequentialModel");
  if (hasTruthTableFromParameter(design, output->getOrderID())) fail("parameter-derived truth table");
  std::vector<SNLBitTerm*> inputs;
  size_t outputCount = 0;
  for (auto* term : design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Input) inputs.push_back(term);
    else ++outputCount;
  }
  const auto table = outputCount == 1 && !NLDB0::isDB0Primitive(design)
      ? getTruthTable(design) : getTruthTable(design, output->getOrderID());
  if (!table.isInitialized()) fail("output requires an existing truth table");
  using Op = BooleanExpression::Operator;
  for (const auto& node : function.nodes) {
    if (node.operation == Op::State) fail("State nodes are not combinational");
    if (node.operation == Op::Term && (!node.term || node.term->getDesign() != design ||
        node.term->getDirection() != SNLTerm::Direction::Input)) fail("Term nodes must be inputs of the same design");
  }
  auto merged = mergeAssociativeOperators(std::move(function));
  const auto dependencies = NLBitDependencies::decodeBits(table.getDependencies());
  if (dependencies.size() != table.size()) fail("truth table requires one dependency per input variable");
  inputs.erase(std::remove_if(inputs.begin(), inputs.end(), [&](auto* term) {
    const bool referenced = std::any_of(merged.nodes.begin(), merged.nodes.end(),
        [term](const auto& node) { return node.operation == Op::Term && node.term == term; });
    return !referenced && std::find(dependencies.begin(), dependencies.end(), term->getOrderID()) == dependencies.end();
  }), inputs.end());
  // Resolve node and dependency columns once, outside either evaluation loop.
  std::vector<size_t> nodeInputs(merged.nodes.size());
  for (size_t i = 0; i < merged.nodes.size(); ++i) {
    if (merged.nodes[i].operation == Op::Term)
      nodeInputs[i] = std::find(inputs.begin(), inputs.end(), merged.nodes[i].term) - inputs.begin();
  }
  std::vector<size_t> columns;
  bool direct = dependencies.size() == inputs.size();
  for (auto dependency : dependencies) {
    auto it = std::find_if(inputs.begin(), inputs.end(),
        [dependency](auto* term) { return term->getOrderID() == dependency; });
    if (it == inputs.end()) fail("truth table dependency is not an input");
    columns.push_back(it - inputs.begin());
    direct &= columns.back() == columns.size() - 1;
  }
  if (!table.isGeneric()) {
    // Each node word evaluates up to 64 rows. Higher input columns are
    // constant throughout a block; low columns repeat the same bit patterns.
    const size_t rows = size_t{1} << std::min<size_t>(inputs.size(), 6);
    const uint64_t mask = rows == 64 ? std::numeric_limits<uint64_t>::max() : (uint64_t{1} << rows) - 1;
    static constexpr uint64_t inputRows[] = {
        0xaaaaaaaaaaaaaaaaULL, 0xccccccccccccccccULL, 0xf0f0f0f0f0f0f0f0ULL,
        0xff00ff00ff00ff00ULL, 0xffff0000ffff0000ULL, 0xffffffff00000000ULL};
    std::vector<uint64_t> values(merged.nodes.size()), inputWords(inputs.size());
    for (size_t i = 0; i < std::min<size_t>(inputs.size(), 6); ++i)
      inputWords[i] = inputRows[i] & mask;
    const auto chunks = direct ? table.bits().getChunks() : std::vector<uint64_t>{};
    size_t lowRows[64] {};
    if (!direct) {
      for (size_t row = 0; row < rows; ++row)
        for (size_t i = 0; i < columns.size(); ++i)
          if (columns[i] < 6) lowRows[row] |= ((row >> columns[i]) & size_t{1}) << i;
    }
    // A binary block counter also handles expression-only columns without
    // requiring their combined row count to fit in a machine integer.
    std::vector<bool> highInputs(inputs.size() > 6 ? inputs.size() - 6 : 0, false);
    size_t block = 0;
    bool more = true;
    while (more) {
      for (size_t i = 0; i < highInputs.size(); ++i)
        inputWords[i + 6] = highInputs[i] ? mask : 0;
      for (size_t i = 0; i < merged.nodes.size(); ++i) {
        const auto& node = merged.nodes[i];
        uint64_t value = node.operation == Op::And ? mask : 0;
        switch (node.operation) {
          case Op::Constant: value = node.constant ? mask : 0; break;
          case Op::Term:
            value = inputWords[nodeInputs[i]];
            break;
          case Op::Not: value = values[node.operands.front()] ^ mask; break;
          default:
            for (auto operand : node.operands) {
              if (node.operation == Op::And) value &= values[operand];
              else if (node.operation == Op::Or) value |= values[operand];
              else value ^= values[operand];
            }
        }
        values[i] = value;
      }
      uint64_t expected = 0;
      if (direct) {
        expected = chunks[block] & mask;
      } else {
        size_t highRow = 0;
        for (size_t i = 0; i < columns.size(); ++i)
          if (columns[i] >= 6 && highInputs[columns[i] - 6]) highRow |= size_t{1} << i;
        // Expand reduced or reordered tables, including expression-only inputs.
        for (size_t row = 0; row < rows; ++row)
          if (table.bits().bit(highRow | lowRows[row])) expected |= uint64_t{1} << row;
      }
      if (values[merged.root] != expected) fail("expression contradicts truth table");
      more = false;
      for (size_t i = 0; i < highInputs.size(); ++i) {
        highInputs[i] = !highInputs[i];
        if (highInputs[i]) { more = true; break; }
      }
      ++block;
    }
  } else {
    // Pins absent from both expressions are irrelevant. Enumerating the union
    // still proves equality over every full input row, including reduced tables.
    std::vector<bool> row(inputs.size(), false), values(merged.nodes.size());
    SNLTruthTable::ConstantInputs constants;
    constants.reserve(columns.size());
    for (size_t i = 0; i < columns.size(); ++i) constants.emplace_back(i, false);
    bool more = true;
    while (more) {
      for (size_t i = 0; i < merged.nodes.size(); ++i) {
        const auto& node = merged.nodes[i];
        bool value = node.operation == Op::And;
        switch (node.operation) {
          case Op::Constant: value = node.constant; break;
          case Op::Term: value = row[nodeInputs[i]]; break;
          case Op::Not: value = !values[node.operands.front()]; break;
          default:
            for (auto operand : node.operands) {
              if (node.operation == Op::And) value &= values[operand];
              else if (node.operation == Op::Or) value |= values[operand];
              else value ^= values[operand];
            }
        }
        values[i] = value;
      }
      for (size_t i = 0; i < columns.size(); ++i)
        constants[i].second = row[columns[i]];
      const bool expected = table.getReducedWithConstants(constants).bits().bit(0);
      if (values[merged.root] != expected) fail("expression contradicts truth table");
      more = false;
      for (size_t i = 0; i < row.size(); ++i) {
        row[i] = !row[i];
        if (row[i]) { more = true; break; }
      }
    }
  }
  auto* property = static_cast<SNLBitTermFunctionProperty*>(output->getProperty(SNLBitTermFunctionProperty::Name));
  if (!property) property = SNLBitTermFunctionProperty::create(output);
  property->getFunction() = std::move(merged);
}

std::optional<SNLDesignModeling::BooleanExpression>
SNLDesignModeling::getFunction(const SNLBitTerm* output) {
  if (!output || output->getDirection() != SNLTerm::Direction::Output || isSequential(output->getDesign())) return std::nullopt;
  auto* property = static_cast<SNLBitTermFunctionProperty*>(output->getProperty(SNLBitTermFunctionProperty::Name));
  return property ? std::optional<BooleanExpression>(property->getFunction()) : std::nullopt;
}

void SNLDesignModeling::setTruthTable(SNLDesign* design,
                                      const SNLTruthTable& truthTable) {
  if (!design->isPrimitive()) {
    throw NLException("Cannot add truth table on non-primitive design");
  }
  // Check no truth table already exists
  if (getTruthTableProperty(design)) {
    throw NLException("Design already has a Truth Table");
  }
  if (auto property = getProperty(design);
      property &&
      !property->getModeling()->parameterTruthTables_.empty()) {
    throw NLException("Design already has a parameter-derived Truth Table");
  }
  const auto& outputs =
      design->getBitTerms().getSubCollection([](const SNLBitTerm* t) {
        return t->getDirection() == SNLTerm::Direction::Output;
      });
  if (outputs.size() != 1) {
    std::ostringstream reason;
    reason << "cannot add truth table on Design <"
           << design->getName().getString() << "> that has <" << outputs.size()
           << "> outputs";
    throw NLException(reason.str());
  }
  createTruthTableProperty(design, truthTable);
}

void SNLDesignModeling::setTruthTables(
    SNLDesign* design,
    const std::vector<SNLTruthTable>& truthTables) {
  if (!design->isPrimitive()) {
    throw NLException("Cannot add truth table on non-primitive design");
  }
  // Check no truth table already exists
  if (getTruthTableProperty(design)) {
    throw NLException("Design already has a Truth Table");
  }
  if (auto property = getProperty(design);
      property &&
      !property->getModeling()->parameterTruthTables_.empty()) {
    throw NLException("Design already has a parameter-derived Truth Table");
  }
  const auto& outputs =
      design->getBitTerms().getSubCollection([](const SNLBitTerm* t) {
        return t->getDirection() != SNLTerm::Direction::Input;
      });
  if (outputs.size() != truthTables.size()) {
    std::ostringstream reason;
    reason << "cannot add truth tables on Design <"
           << design->getName().getString() << "> that has <" << outputs.size()
           << "> outputs, but provided <" << truthTables.size()
           << "> truth tables";
    throw NLException(reason.str());
  }
  createTruthTableProperty(design, truthTables);
}

bool SNLDesignModeling::areDependenciesDefined(const SNLBitTerm* term) {
  auto design = term->getDesign();
  if (SNLDesignModeling::getTruthTableCount(design) == 0) {
    return false;
  }

  if (term->getDirection() != SNLTerm::Direction::Input) {
    SNLTruthTable tt =
        SNLDesignModeling::getTruthTable(design, term->getOrderID());
    return true;
  }

  size_t flatID = term->getOrderID();
  bool foundExplicitDependencies = false;
  for (const auto& candidate : design->getBitTerms()) {
    if (candidate->getDirection() == SNLTerm::Direction::Input) {
      continue;
    }
    SNLTruthTable tt =
        SNLDesignModeling::getTruthTable(design, candidate->getOrderID());
    const auto& deps = tt.getDependencies();
    if (naja::NL::NLBitDependencies::countBitsForVector(deps) == 0) {
      return false;
    }
    foundExplicitDependencies = true;
    auto decodedDeps = naja::NL::NLBitDependencies::decodeBits(deps);
    if (std::find(decodedDeps.begin(), decodedDeps.end(), flatID) !=
        decodedDeps.end()) {
      return true;
    }
  }
  return foundExplicitDependencies;
}

size_t SNLDesignModeling::getTruthTableCount(const SNLDesign* design) {
  if (NLDB0::isDB0Primitive(design)) {
    if (isDB0SequentialPrimitive(design)) {
      return 0;
    }
    // A read-only memory is combinational: one table per read-data bit.
    const bool readOnlyMemory = NLDB0::isMemory(design) &&
        NLDB0::getMemorySignature(design).writePorts == 0;
    if (NLDB0::isMemory(design)) {
      if (!readOnlyMemory) return 0;
      const auto signature = NLDB0::getMemorySignature(design);
      size_t ports = signature.readPorts;
      for (const auto& port : signature.readConfigs) if (port.clocked) --ports;
      return ports * signature.width;
    }
    if (readOnlyMemory || NLDB0::isWordBitwiseGate(design) ||
        NLDB0::isVectorSelect(design) || NLDB0::isVectorUpdate(design) || NLDB0::isMux2(design) || NLDB0::isTableSelect(design) ||
        NLDB0::isDivMod(design) || NLDB0::isShift(design) ||
        NLDB0::isCompare(design) || NLDB0::isMultiply(design) || NLDB0::isAddSub(design)) {
      size_t tableCount = 0;
      for (const auto* term : design->getBitTerms()) {
        if (term->getDirection() != SNLTerm::Direction::Input) {
          ++tableCount;
        }
      }
      return tableCount;
    }
    size_t tableCount = 0;
    for (const auto* term : design->getBitTerms()) {
      if (term->getDirection() == SNLTerm::Direction::Input) {
        continue;
      }
      auto tt = getTruthTable(design, term->getOrderID());
      if (!tt.isNull()) {
        ++tableCount;
      }
    }
    return tableCount;
  }
  if (auto modelingProperty = getProperty(design)) {
    const auto parameterTableCount =
        modelingProperty->getModeling()->parameterTruthTables_.size();
    if (parameterTableCount != 0) {
      return parameterTableCount;
    }
  }
  auto property = getTruthTableProperty(design);
  size_t tableIdx = 0;
  if (property != nullptr) {
    size_t valIdx = 0;
    size_t total = property->getValues().size();

    if (total == 0) {
      return 0;
    }

    while (valIdx < total) {
      uint32_t nInputs =
          static_cast<uint32_t>(property->getUInt64Value(valIdx));
      advanceTruthTableValueIndex(design, valIdx, nInputs);

      // LCOV_EXCL_START
      if (valIdx >= total + 1) {
        std::ostringstream reason;
        std::string result;
        for (size_t i = 0; i < total; ++i)
          result += std::to_string(property->getUInt64Value(i)) + " ";
        reason << "Maldformed truth table for design <"
               << design->getName().getString() << "> " << result
               << "\nWith valIdx " << valIdx << " and total " << total;
        throw NLException(reason.str());
      }
      // LCOV_EXCL_STOP

      ++tableIdx;
    }
  }
  return tableIdx;
}

SNLTruthTable SNLDesignModeling::getTruthTable(const SNLDesign* design) {
  if (NLDB0::isDB0Primitive(design)) {
    if (NLDB0::isCompare(design))
      return NLDB0::getWordTruthTable(design, NLDB0::getCompareOutput(design)->getOrderID());
    if ((NLDB0::isWordBitwiseGate(design) && NLDB0::getWordBitwiseGateSignature(design).width > 1) ||
        isDB0SequentialPrimitive(design) || NLDB0::isMemory(design) ||
        NLDB0::isShift(design) || NLDB0::isCompare(design) || NLDB0::isMultiply(design) || NLDB0::isAddSub(design) ||
        NLDB0::isDivMod(design) || NLDB0::isVectorSelect(design) || NLDB0::isVectorUpdate(design)) {
      return SNLTruthTable();
    }
    if (NLDB0::isTableSelect(design)) {
      const SNLBitTerm* outputTerm = nullptr;
      for (auto* term : design->getBitTerms()) {
        if (term->getDirection() != SNLTerm::Direction::Input) {
          if (outputTerm != nullptr) {
            throw NLException(
                "SNLDesignModeling::getTruthTable: table select has per-output truth tables");
          }
          outputTerm = term;
        }
      }
      return outputTerm ? NLDB0::getTableSelectTruthTable(
                              design, outputTerm->getOrderID())
                        : SNLTruthTable();
    }
    return NLDB0::getPrimitiveTruthTable(design);
  }
  if (auto modelingProperty = getProperty(design)) {
    const auto& parameterTruthTables =
        modelingProperty->getModeling()->parameterTruthTables_;
    if (parameterTruthTables.size() == 1) {
      return parameterTruthTables.begin()->second.defaultTruthTable;
    }
    if (parameterTruthTables.size() > 1) {
      throw NLException(
          "SNLDesignModeling::getTruthTable: design has per-output truth tables");
    }
  }
  auto property = getTruthTableProperty(design);
  if (property) {
    size_t tableSize = property->getValues().size() - 1;
    uint64_t declaredInputs = property->getUInt64Value(0);
    uint64_t num_bits = 1u << declaredInputs;
    size_t expectedChunks =
        TT_NCHUNKS_FROM_BITS(num_bits) + getDependencyChunkCount(design);
    if (expectedChunks != tableSize) {
      std::ostringstream reason;
      reason << "Truth table size " << tableSize
             << " does not match number of chunks " << expectedChunks
             << " which suggests per output functionality";
      throw NLException(reason.str());
    }

    // Dependency masks may span multiple chunks even for a small table.
    // Only the number of inputs determines the truth-table row storage.
    if (declaredInputs > 6) {
      uint32_t numInputs = static_cast<uint32_t>(declaredInputs);
      uint32_t nBits = 1u << numInputs;
      // LCOV_EXCL_START
      if (nBits <= 64) {
        std::ostringstream reason;
        reason << "Truth table size " << nBits << " is not larger than 64 bits";
        throw NLException(reason.str());
      }
      // LCOV_EXCL_STOP

      size_t nChunks = TT_NCHUNKS_FROM_BITS(nBits);
      size_t bitsIdx = 1;  // skip the size entry
      std::vector<bool> bits(nBits, false);
      TT_FILL_BITS(bits, nBits, property, bitsIdx);

      size_t depsIdx = bitsIdx + nChunks;
      std::vector<uint64_t> deps;
      size_t nDeps = getDependencyChunkCount(design);
      for (size_t i = depsIdx; i < depsIdx + nDeps; ++i) {
        if (i < property->getValues().size()) {
          deps.push_back(property->getUInt64Value(i));
        } else {
          // LCOV_EXCL_START
          std::ostringstream reason;
          reason << "Truth table size " << property->getValues().size()
                 << " is smaller then requested index " << i;
          throw NLException(reason.str());
          // LCOV_EXCL_STOP
        }
      }
      return SNLTruthTable(numInputs, bits,
                           numInputs == 0 ? std::vector<uint64_t>{} : deps);
    }

    // single‐chunk
    if (declaredInputs <= 6) {
      std::vector<uint64_t> deps;
      size_t nDeps = getDependencyChunkCount(design);
      for (size_t i = 2; i < 2 + nDeps; ++i) {
        if (i < property->getValues().size()) {
          deps.push_back(property->getUInt64Value(i));
        }
      }
      return SNLTruthTable(static_cast<uint32_t>(declaredInputs),
                           property->getUInt64Value(1),
                           declaredInputs == 0 ? std::vector<uint64_t>{} : deps);
    } else {
      // LCOV_EXCL_START
      std::ostringstream reason;
      reason << "Truth table size " << declaredInputs
             << " is larger than 64 bits";
      throw NLException(reason.str());
      // LCOV_EXCL_STOP
    }
  }
  return SNLTruthTable();
}

SNLTruthTable SNLDesignModeling::getTruthTable(const SNLDesign* design,
                                               size_t flatTermID) {
  auto resolveOutputIndex = [&](size_t orderID,
                                NLID::DesignObjectID& outputID,
                                NLID::DesignObjectID& outputCount) {
    outputID = 0;
    outputCount = 0;
    bool found = false;
    size_t bitTermIdx = 0;
    for (const auto& term : design->getBitTerms()) {
      if (term->getDirection() != SNLTerm::Direction::Input) {
        if (bitTermIdx == orderID) {
          outputID = outputCount;
          found = true;
        }
        ++outputCount;
      }
      ++bitTermIdx;
    }
    return found; };

  if (NLDB0::isDB0Primitive(design) &&
      (isDB0SequentialPrimitive(design) || NLDB0::isMemory(design))) {
    return SNLTruthTable();
  }
  auto property = getTruthTableProperty(design);
  NLID::DesignObjectID outputID = 0;
  NLID::DesignObjectID outputCount = 0;
  const bool isOutputTerm = resolveOutputIndex(flatTermID, outputID, outputCount);
  if (NLDB0::isDB0Primitive(design)) {
    // throw an error in case outputIndex is not 1
    // check if FA design
    if (NLDB0::isFA(design)) {
      if (NLDB0::getFAOutputS()->getID() == flatTermID) {
        return NLDB0::getFASumTruthTable();
      } else if (NLDB0::getFAOutputCO()->getID() == flatTermID) {
        return NLDB0::getFACoutTruthTable();
      } else {
        std::ostringstream reason;
        reason << "Term ID " << flatTermID << " is not an output in FA design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
    }
    if (NLDB0::isMux2(design)) {
      if (!isOutputTerm) {
        std::ostringstream reason;
        reason << "Term ID " << flatTermID
               << " is not an output in mux2 design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
      const auto bit = static_cast<NLID::Bit>(outputCount - 1 - outputID);
      const auto table = NLDB0::getPrimitiveTruthTable(design);
      return SNLTruthTable(table.size(), static_cast<uint64_t>(table.bits()),
          NLBitDependencies::encodeBits({
              NLDB0::getMux2InputA(design)->getBit(bit)->getOrderID(),
              NLDB0::getMux2InputB(design)->getBit(bit)->getOrderID(),
              NLDB0::getMux2Select(design)->getOrderID()}));
    } else if (NLDB0::isWordBitwiseGate(design)) {
      return NLDB0::getWordBitwiseGateTruthTable(design, flatTermID);
    } else if (NLDB0::isVectorSelect(design)) {
      return NLDB0::getVectorSelectTruthTable(design, flatTermID);
    } else if (NLDB0::isVectorUpdate(design)) {
      return NLDB0::getVectorUpdateTruthTable(design, flatTermID);
    } else if (NLDB0::isTableSelect(design)) {
      if (!isOutputTerm) {
        std::ostringstream reason;
        reason << "Term ID " << flatTermID
               << " is not an output in table select design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
      return NLDB0::getTableSelectTruthTable(design, flatTermID);
    } else if (NLDB0::isDivMod(design)) {
      if (!isOutputTerm) {
        std::ostringstream reason;
        reason << "Term ID " << flatTermID
               << " is not an output in divmod design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
      return NLDB0::getDivModTruthTable(design, flatTermID);
    } else if (NLDB0::isCompare(design) || NLDB0::isAddSub(design) || NLDB0::isMultiply(design) ||
               NLDB0::isShift(design)) {
      if (!isOutputTerm) {
        std::ostringstream reason;
        reason << "Term ID " << flatTermID
               << " is not an output in word arithmetic design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
      return NLDB0::getWordTruthTable(design, flatTermID);
    } else {
      if (outputCount != 1) {
        std::ostringstream reason;
        reason << "Design <" << design->getName().getString()
               << "> is a DB0 primitive but has " << outputCount
               << " outputs instead of 1";
        throw NLException(reason.str());
      }
      return NLDB0::getPrimitiveTruthTable(design);
    }
  }
  if (!isOutputTerm) {
    std::ostringstream reason;
    reason << "Term ID " << flatTermID << " is not an output in design <"
           << design->getName().getString() << ">";
    throw NLException(reason.str());
  }

  if (auto modelingProperty = getProperty(design)) {
    if (const auto* parameterTruthTable = modelingProperty->getModeling()
            ->getTruthTableFromParameter_(flatTermID)) {
      return parameterTruthTable->defaultTruthTable;
    }
  }

  if (property) {
    if (!NLDB0::isDB0Primitive(design) && getTruthTableCount(design) == 1) {
      return getTruthTable(design);
    }

    size_t tableIdx = 0;
    size_t valIdx = 0;
    size_t total = property->getValues().size();

    while (true) {
      // LCOV_EXCL_START
      if (valIdx >= total + 1) {
        std::ostringstream reason;
        reason << "Output ID " << outputID << " is out of range for design <"
               << design->getName().getString() << ">";
        throw NLException(reason.str());
      }
      // LCOV_EXCL_STOP

      if (tableIdx == outputID) {
        break;
      }
      uint32_t nInputs =
          static_cast<uint32_t>(property->getUInt64Value(valIdx));
      advanceTruthTableValueIndex(design, valIdx, nInputs);
      ++tableIdx;
    }

    uint64_t declaredInputs = property->getUInt64Value(valIdx);

    // single‐chunk fast‐path?
    if (declaredInputs <= 6) {
      std::vector<uint64_t> deps;
      size_t nDeps = getDependencyChunkCount(design);
      for (size_t i = 0; i < nDeps; ++i) {
        deps.push_back(property->getUInt64Value(valIdx + 2 + i));
      }
      return SNLTruthTable(static_cast<uint32_t>(declaredInputs),
                           property->getUInt64Value(valIdx + 1),
                           declaredInputs == 0 ? std::vector<uint64_t>{} : deps);
    }

    // multi‐chunk
    uint32_t numInputs = static_cast<uint32_t>(declaredInputs);
    uint32_t nBits = 1u << numInputs;
    size_t nChunks = TT_NCHUNKS_FROM_BITS(nBits);
    size_t bitsIdx = valIdx + 1;
    std::vector<bool> bits(nBits, false);
    TT_FILL_BITS(bits, nBits, property, bitsIdx);

    std::vector<uint64_t> deps;
    size_t nDeps = getDependencyChunkCount(design);
    for (size_t i = bitsIdx + nChunks; i < bitsIdx + nChunks + nDeps; ++i) {
      if (i < total) {
        deps.push_back(property->getUInt64Value(i));
      } else {
        // LCOV_EXCL_START
        std::ostringstream reason;
        reason << "Truth table size " << total
               << " is smaller then requested index " << i;
        throw NLException(reason.str());
        // LCOV_EXCL_STOP
      }
    }
    return SNLTruthTable(numInputs, bits,
                         numInputs == 0 ? std::vector<uint64_t>{} : deps);
  }

  return SNLTruthTable();
}

SNLTruthTable SNLDesignModeling::getTruthTable(
    const SNLInstance* instance) {
  if (!instance) {
    throw NLException("SNLDesignModeling::getTruthTable: null instance");
  }
  const auto* model = instance->getModel();
  if (getTruthTableCount(model) != 1) {
    return getTruthTable(model);
  }
  for (auto* term : model->getBitTerms()) {
    if (term->getDirection() != SNLTerm::Direction::Input) {
      return getTruthTable(instance, term->getOrderID());
    }
  }
  return SNLTruthTable();  // LCOV_EXCL_LINE: a valid single table has an output
}

SNLTruthTable SNLDesignModeling::getTruthTable(
    const SNLInstance* instance, size_t flatTermID) {
  if (!instance) {
    throw NLException("SNLDesignModeling::getTruthTable: null instance");
  }
  const auto* model = instance->getModel();
  if (NLDB0::isCompare(model)) NLDB0::getCompareWidth(instance);
  if (NLDB0::isMemory(model) &&
      NLDB0::getMemorySignature(instance).writePorts == 0) {
    return NLDB0::getRomTruthTable(instance, flatTermID);
  }
  if (auto property = getProperty(model)) {
    auto* modeling = property->getModeling();
    if (modeling->getTruthTableFromParameter_(flatTermID)) {
      return modeling->getTruthTable_(instance, flatTermID);
    }
  }
  return getTruthTable(model, flatTermID);
}

bool SNLDesignModeling::hasTruthTableFromParameter(
    const SNLDesign* design, size_t flatTermID) {
  // A read-only memory's contents come from its INIT instance parameter.
  if (NLDB0::isMemory(design) &&
      NLDB0::getMemorySignature(design).writePorts == 0) {
    const auto signature = NLDB0::getMemorySignature(design);
    for (const auto* term : design->getBitTerms()) {
      if (term->getOrderID() != flatTermID) continue;
      const auto* bit = dynamic_cast<const SNLBusTermBit*>(term);
      if (!bit || bit->getBus() != NLDB0::getMemoryReadData(design)) return false;
      return signature.readConfigs.empty() || !signature.readConfigs[bit->getBit() / signature.width].clocked;
    }
    return false;
  }
  if (auto property = getProperty(design)) {
    return property->getModeling()->getTruthTableFromParameter_(flatTermID) !=
           nullptr;
  }
  return false;
}

void SNLDesignModeling::invalidateTruthTableCache(
    const SNLInstance* instance) {
  if (!instance) {
    return;
  }
  if (auto property = getProperty(instance->getModel())) {
    property->getModeling()->invalidateTruthTableCache_(instance);
  }
}

bool SNLDesignModeling::hasModeling(const SNLDesign* design) {
  auto property = getProperty(design);
  if (property) {
    return true;
  } else {
    return getTruthTableProperty(design) || hasMemoryInterface(design);
  }
}

bool SNLDesignModeling::isSequential(const SNLDesign* design) {
  if (isDB0SequentialPrimitive(design)) {
    return true;
  }
  if (hasMemoryInterface(design)) {
    const auto memory = getMemoryInterface(design);
    if (!memory.writePorts.empty() || hasMemoryClock(memory) || memory.reset) return true;
  }
  auto property = getProperty(design);
  if (property) {
    auto modeling = property->getModeling();
    if (modeling->hasSequentialModel_()) {
      return true;
    }
    const auto arcs = modeling->getTimingArcs();
    return not arcs->inputToClockArcs_.empty() or
           not arcs->clockToInputArcs_.empty();
  }
  return false;
}

namespace {
template<typename Predicate>
bool isTruthTablePredicate(const SNLDesign* design, Predicate predicate) {
  try {
    auto truthTable = SNLDesignModeling::getTruthTable(design);
    return truthTable.isInitialized() && predicate(truthTable);
  } catch (const NLException&) {
    return false;
  }
}

bool isTruthTableFamily(
    const SNLDesign* design,
    bool (SNLTruthTable::*predicate)() const) {
  return isTruthTablePredicate(design, [predicate](const SNLTruthTable& truthTable) {
    return (truthTable.*predicate)();
  });
}
}  // namespace

bool SNLDesignModeling::isConst0(const SNLDesign* design) {
  auto property = getTruthTableProperty(design);
  // return false if number of values large than 2
  if (property && property->getValues().size() > 3) {
    return false;
  }
  return isTruthTablePredicate(design, [](const SNLTruthTable& truthTable) {
    return truthTable == SNLTruthTable::Logic0();
  }); // LCOV_EXCL_LINE: compiler-generated lambda closure coverage artifact
}

bool SNLDesignModeling::isConst1(const SNLDesign* design) {
  auto property = getTruthTableProperty(design);
  // return false if number of values large than 3
  if (property && property->getValues().size() > 3) {
    return false;
  }
  return isTruthTablePredicate(design, [](const SNLTruthTable& truthTable) {
    return truthTable == SNLTruthTable::Logic1();
  }); // LCOV_EXCL_LINE: compiler-generated lambda closure coverage artifact
}

bool SNLDesignModeling::isConst(const SNLDesign* design) {
  auto property = getTruthTableProperty(design);
  // return false if number of values large than 3
  if (property && property->getValues().size() > 3) {
    return false;
  }
  return isTruthTablePredicate(design, [](const SNLTruthTable& truthTable) {
    return truthTable == SNLTruthTable::Logic0() ||
           truthTable == SNLTruthTable::Logic1();
  }); // LCOV_EXCL_LINE: compiler-generated lambda closure coverage artifact
}

bool SNLDesignModeling::isInv(const SNLDesign* design) {
  auto property = getTruthTableProperty(design);
  // return false if number of values large than 3
  if (property && property->getValues().size() > 3) {
    return false;
  }
  return isTruthTablePredicate(design, [](const SNLTruthTable& truthTable) {
    return !truthTable.isGeneric() &&
           truthTable.size() == 1 && truthTable.bits().size() == 2 &&
           static_cast<uint64_t>(truthTable.bits()) == 0b01;
  });
}

bool SNLDesignModeling::isBuf(const SNLDesign* design) {
  auto property = getTruthTableProperty(design);
  // return false if number of values large than 3
  if (property && property->getValues().size() > 3) {
    return false;
  }
  return isTruthTablePredicate(design, [](const SNLTruthTable& truthTable) {
    return !truthTable.isGeneric() &&
           truthTable.size() == 1 && truthTable.bits().size() == 2 &&
           static_cast<uint64_t>(truthTable.bits()) == 0b10;
  });
}

namespace {
using Gate = SNLTruthTable::GenericType;
using GatePolarity = SNLDesignModeling::GatePolarity;
const std::string InvertedInputGatePropertyName = "SNLInvertedInputGate";

// Row bit indices enumerate the set dependency bits, in flat-term order,
// just as getCombinatorialInputDepsFromTruthTable does.
bool getGateInputs(const SNLDesign* design, SNLTruthTable& table,
                   std::vector<SNLBitTerm*>& inputs) {
  if (!design || SNLDesignModeling::isSequential(design)) return false;
  size_t outputs = 0;
  for (auto* term : design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Output) {
      ++outputs;
      if (SNLDesignModeling::hasTruthTableFromParameter(design, term->getOrderID()))
        return false;
    } else if (term->getDirection() != SNLTerm::Direction::Input) {
      return false;
    }
  }
  if (outputs != 1 || SNLDesignModeling::getTruthTableCount(design) != 1)
    return false;
  table = SNLDesignModeling::getTruthTable(design);
  if (!table.isInitialized() || table.isGeneric() || table.size() < 2 || table.size() > 6)
    return false;
  const auto positions = NLBitDependencies::decodeBits(table.getDependencies());
  std::vector<SNLBitTerm*> flatTerms;
  for (auto* term : design->getBitTerms()) flatTerms.push_back(term);
  if (positions.size() != table.size()) return false;
  for (auto position : positions) {
    if (position >= flatTerms.size() ||
        flatTerms[position]->getDirection() != SNLTerm::Direction::Input)
      return false;
    inputs.push_back(flatTerms[position]);
  }
  return true;
}

bool gateMatches(const GatePolarity& gate, const SNLTruthTable& table,
                 const std::vector<SNLBitTerm*>& inputs) {
  if (gate.type != Gate::AND && gate.type != Gate::NAND &&
      gate.type != Gate::OR && gate.type != Gate::NOR) return false;
  std::vector<bool> inverted(inputs.size(), false);
  for (auto* term : gate.invertedInputs) {
    auto it = std::find(inputs.begin(), inputs.end(), term);
    if (it == inputs.end() || inverted[it - inputs.begin()]) return false;
    inverted[it - inputs.begin()] = true;
  }
  const bool conjunction = gate.type == Gate::AND || gate.type == Gate::NAND;
  const bool negate = gate.type == Gate::NAND || gate.type == Gate::NOR;
  for (size_t row = 0; row < table.bits().size(); ++row) {
    bool value = conjunction;
    for (size_t i = 0; i < inputs.size(); ++i) {
      const bool literal = bool((row >> i) & 1) != inverted[i];
      if (conjunction) value &= literal;
      else value |= literal;
    }
    if ((value != negate) != table.bits().bit(row)) return false;
  }
  return true;
}

std::optional<GatePolarity> getRecordedGate(
    const SNLDesign* design, const SNLTruthTable& table,
    const std::vector<SNLBitTerm*>& inputs) {
  auto* property = dynamic_cast<naja::NajaDumpableProperty*>(
      design->getProperty(InvertedInputGatePropertyName));
  if (!property) return std::nullopt;
  const auto values = property->getValues();
  // Version, stable gate code (AND/NAND/OR/NOR), then inverted flat-term IDs.
  if (values.size() < 2) return std::nullopt;
  for (const auto& value : values)
    if (value.index() != naja::NajaDumpableProperty::UInt64) return std::nullopt;
  if (property->getUInt64Value(0) != 1 || property->getUInt64Value(1) > 3)
    return std::nullopt;
  const Gate types[] = {Gate::AND, Gate::NAND, Gate::OR, Gate::NOR};
  GatePolarity result{types[property->getUInt64Value(1)], {}};
  for (size_t i = 2; i < values.size(); ++i) {
    auto it = std::find_if(inputs.begin(), inputs.end(), [&](auto* term) {
      return term->getOrderID() == property->getUInt64Value(i);
    });
    if (it == inputs.end()) return std::nullopt;
    result.invertedInputs.push_back(*it);
  }
  if (!gateMatches(result, table, inputs)) return std::nullopt;
  std::sort(result.invertedInputs.begin(), result.invertedInputs.end(),
      [](auto* a, auto* b) { return a->getOrderID() < b->getOrderID(); });
  return result;
}
} // namespace

bool SNLDesignModeling::setInvertedInputGate(SNLDesign* design, const GatePolarity& gate) {
  SNLTruthTable table;
  std::vector<SNLBitTerm*> inputs;
  if (!getGateInputs(design, table, inputs) || !gateMatches(gate, table, inputs))
    return false;
  auto* property = dynamic_cast<naja::NajaDumpableProperty*>(
      design->getProperty(InvertedInputGatePropertyName));
  if (property) property->destroy();
  property = naja::NajaDumpableProperty::create(design, InvertedInputGatePropertyName);
  property->addUInt64Value(1);
  uint64_t type = gate.type == Gate::AND ? 0 : gate.type == Gate::NAND ? 1 :
      gate.type == Gate::OR ? 2 : 3;
  property->addUInt64Value(type);
  for (auto* input : inputs) {
    if (std::find(gate.invertedInputs.begin(), gate.invertedInputs.end(), input) !=
        gate.invertedInputs.end()) property->addUInt64Value(input->getOrderID());
  }
  return true;
}

std::optional<SNLDesignModeling::GatePolarity>
SNLDesignModeling::getInvertedInputGate(const SNLDesign* design) {
  SNLTruthTable table;
  std::vector<SNLBitTerm*> inputs;
  if (!getGateInputs(design, table, inputs)) return std::nullopt;
  if (auto recorded = getRecordedGate(design, table, inputs)) return recorded;
  size_t ones = 0, oneRow = 0, zeroRow = 0;
  for (size_t row = 0; row < table.bits().size(); ++row) {
    if (table.bits().bit(row)) { ++ones; oneRow = row; }
    else zeroRow = row;
  }
  const auto zeros = table.bits().size() - ones;
  if (ones != 1 && zeros != 1) return std::nullopt;
  const auto row = ones == 1 ? oneRow : zeroRow;
  const size_t setBits = std::popcount(row);
  const bool useClearBits = inputs.size() - setBits <= setBits;
  GatePolarity result{
      ones == 1 ? (useClearBits ? Gate::AND : Gate::NOR)
                : (useClearBits ? Gate::NAND : Gate::OR), {}};
  for (size_t i = 0; i < inputs.size(); ++i)
    if (bool((row >> i) & 1) != useClearBits) result.invertedInputs.push_back(inputs[i]);
  return result;
}

bool SNLDesignModeling::isInvertedInput(const SNLBitTerm* term) {
  if (!term || term->getDirection() != SNLTerm::Direction::Input) return false;
  auto gate = getInvertedInputGate(term->getDesign());
  return gate && std::find(gate->invertedInputs.begin(), gate->invertedInputs.end(), term) !=
      gate->invertedInputs.end();
}

bool SNLDesignModeling::isInvertedInput(const SNLInstTerm* term) {
  return term && isInvertedInput(term->getBitTerm());
}

namespace {
// Alternating term name and pg_type strings, in name order.
const std::string PowerGroundTermsPropertyName = "SNLPowerGroundTerms";
} // namespace

void SNLDesignModeling::setPowerGroundTerms(
    SNLDesign* design, const PowerGroundTerms& terms) {
  if (auto* property = dynamic_cast<naja::NajaDumpableProperty*>(
          design->getProperty(PowerGroundTermsPropertyName))) {
    property->destroy();
  }
  if (terms.empty()) return;
  auto* property = naja::NajaDumpableProperty::create(design, PowerGroundTermsPropertyName);
  for (const auto& [name, type] : terms) {
    property->addStringValue(name);
    property->addStringValue(type);
  }
}

SNLDesignModeling::PowerGroundTerms SNLDesignModeling::getPowerGroundTerms(const SNLDesign* design) {
  if (!design) return {};
  auto* property = dynamic_cast<naja::NajaDumpableProperty*>(
      design->getProperty(PowerGroundTermsPropertyName));
  if (!property) return {};
  const auto values = property->getValues();
  if (values.size() % 2 != 0) return {};
  PowerGroundTerms terms;
  for (size_t i = 0; i < values.size(); i += 2) {
    if (values[i].index() != naja::NajaDumpableProperty::String ||
        values[i + 1].index() != naja::NajaDumpableProperty::String) return {};
    terms.emplace(property->getStringValue(i), property->getStringValue(i + 1));
  }
  return terms;
}

bool SNLDesignModeling::isPowerGroundTerm(const SNLDesign* design, const std::string& name) {
  return getPowerGroundTerms(design).contains(name);
}

std::optional<SNLDesignModeling::AdderCell>
SNLDesignModeling::getAdderCell(const SNLDesign* design) {
  if (!design || isSequential(design)) return std::nullopt;
  std::vector<SNLBitTerm*> inputs, outputs;
  std::vector<size_t> inputIDs;
  for (auto* term : design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Input) {
      inputs.push_back(term);
      inputIDs.push_back(term->getOrderID());
    } else if (term->getDirection() == SNLTerm::Direction::Output &&
               dynamic_cast<SNLScalarTerm*>(term)) {
      outputs.push_back(term);
    } else {
      return std::nullopt;
    }
  }
  if ((inputs.size() != 2 && inputs.size() != 3) || outputs.size() != 2 ||
      getTruthTableCount(design) != 2) return std::nullopt;
  uint64_t masks[2] = {};
  try {
    for (size_t i = 0; i < outputs.size(); ++i) {
      const auto id = outputs[i]->getOrderID();
      if (hasTruthTableFromParameter(design, id)) return std::nullopt;
      auto table = getTruthTable(design, id);
      if (!table.isInitialized() || table.size() != inputs.size() ||
          NLBitDependencies::decodeBits(table.getDependencies()) != inputIDs) return std::nullopt;
      if (table.isGeneric()) {
        // Basic generic gates have the same local row order as explicit tables.
        // Other generic families cannot encode a two/three-input adder output.
        using Gate = SNLTruthTable::GenericType;
        if (table.getGenericType() < Gate::OR || table.getGenericType() > Gate::XNOR) return std::nullopt;
        table = SNLTruthTable(inputs.size(), table.getGenericType(), SNLTruthTable::fullDependencies(inputs.size()));
        for (size_t row = 0; row < (size_t{1} << inputs.size()); ++row) {
          SNLTruthTable::ConstantInputs constants;
          for (size_t bit = 0; bit < inputs.size(); ++bit) constants.emplace_back(bit, (row >> bit) & 1);
          if (table.getReducedWithConstants(constants).bits().bit(0)) masks[i] |= uint64_t{1} << row;
        }
      } else {
        masks[i] = static_cast<uint64_t>(table.bits());
      }
      // Metadata alone is insufficient: both functions must actually use each pin.
      for (size_t bit = 0; bit < inputs.size(); ++bit) {
        bool depends = false;
        for (size_t row = 0; row < (size_t{1} << inputs.size()); ++row)
          depends |= ((masks[i] >> row) & 1) != ((masks[i] >> (row ^ (size_t{1} << bit))) & 1);
        if (!depends) return std::nullopt;
      }
    }
  } catch (const NLException&) {
    return std::nullopt;
  }
  const uint64_t parity = inputs.size() == 2 ? 0x6 : 0x96;
  const uint64_t carry = inputs.size() == 2 ? 0x8 : 0xe8;
  const uint64_t allRows = inputs.size() == 2 ? 0xf : 0xff;
  for (size_t sum = 0; sum < 2; ++sum) {
    const size_t co = 1 - sum;
    const bool sumInverted = masks[sum] == (parity ^ allRows);
    const bool carryInverted = masks[co] == (carry ^ allRows);
    if ((masks[sum] == parity || sumInverted) && (masks[co] == carry || carryInverted)) {
      return AdderCell{inputs.size() == 2 ? AdderCell::Kind::HalfAdder : AdderCell::Kind::FullAdder,
          inputs, outputs[sum], sumInverted, outputs[co], carryInverted};
    }
  }
  // Extending recognition to input bubbles requires one shared input-inversion
  // mask for both outputs, and an explicit input-polarity field in AdderCell.
  return std::nullopt;
}

std::optional<SNLDesignModeling::GatePolarity>
SNLDesignModeling::getGatePolarity(const SNLDesign* design) {
  if (auto gate = getInvertedInputGate(design)) return gate;
  using Gate = SNLTruthTable::GenericType;
  if (isSequential(design)) {
    return std::nullopt;
  }
  std::vector<SNLBitTerm*> inputs;
  for (auto* term : design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Input) {
      inputs.push_back(term);
    } else if (hasTruthTableFromParameter(design, term->getOrderID())) {
      return std::nullopt;
    }
  }
  if (inputs.size() < 2) {
    return std::nullopt;
  }
  SNLTruthTable table;
  try {
    if (getTruthTableCount(design) != 1) {
      return std::nullopt;
    }
    table = getTruthTable(design);
  } catch (const NLException&) {
    return std::nullopt;
  }
  // A gate symbol uses every input pin, so reduced tables with unused pins
  // cannot describe that symbol faithfully.
  if (!table.isInitialized() || table.size() != inputs.size() ||
      NLBitDependencies::countBitsForVector(table.getDependencies()) != inputs.size()) {
    return std::nullopt;
  }
  if (table.isGeneric()) {
    switch (table.getGenericType()) {
      case Gate::AND: case Gate::NAND: case Gate::OR:
      case Gate::NOR: case Gate::XOR: case Gate::XNOR:
        return GatePolarity{table.getGenericType(), {}};
      default:
        return std::nullopt;
    }
  }
  size_t ones = 0, zeros = 0, oneRow = 0, zeroRow = 0;
  bool xorMatch = true, xnorMatch = true;
  for (size_t row = 0; row < table.bits().size(); ++row) {
    const bool value = table.bits().bit(row);
    if (value) {
      ++ones;
      oneRow = row;
    } else {
      ++zeros;
      zeroRow = row;
    }
    const bool parity = std::popcount(row) % 2;
    xorMatch &= value == parity;
    xnorMatch &= value != parity;
  }
  if (xorMatch || xnorMatch) {
    return GatePolarity{xorMatch ? Gate::XOR : Gate::XNOR, {}};
  }
  if (ones != 1 && zeros != 1) {
    return std::nullopt;
  }
  const size_t row = ones == 1 ? oneRow : zeroRow;
  const size_t setBits = std::popcount(row);
  const size_t clearBits = inputs.size() - setBits;
  // A single one gives AND(clear bits) or NOR(set bits); a single zero
  // gives NAND(clear bits) or OR(set bits). Prefer inverted outputs on ties.
  const bool useClearBits = ones == 1 ? clearBits < setBits : clearBits <= setBits;
  GatePolarity result{
      ones == 1 ? (useClearBits ? Gate::AND : Gate::NOR)
                : (useClearBits ? Gate::NAND : Gate::OR), {}};
  for (size_t index = 0; index < inputs.size(); ++index) {
    // Liberty reverses design inputs, then assigns them MSB first in
    // SNLBooleanTree::getTruthTable: row bit 0 is the first design input.
    if (((row >> index) & 1) != useClearBits) {
      result.invertedInputs.push_back(inputs[index]);
    }
  }
  return result;
}

bool SNLDesignModeling::isAnd(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isAnd);
}

bool SNLDesignModeling::isNand(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isNand);
}

bool SNLDesignModeling::isOr(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isOr);
}

bool SNLDesignModeling::isNor(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isNor);
}

bool SNLDesignModeling::isXor(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isXor);
}

bool SNLDesignModeling::isXnor(const SNLDesign* design) {
  return isTruthTableFamily(design, &SNLTruthTable::isXnor);
}

bool SNLDesignModeling::isMux(const SNLDesign* design) {
  return NLDB0::isMux2(design) || getMuxInputs(design).has_value();
}

std::optional<SNLDesignModeling::MuxInputs>
SNLDesignModeling::getMuxInputs(const SNLDesign* design) {
  if (!design) return std::nullopt;
  if (NLDB0::isMux2(design)) {
    const auto a = NLDB0::getMux2InputA(design)->getBits();
    const auto b = NLDB0::getMux2InputB(design)->getBits();
    return MuxInputs{NLDB0::getMux2Select(design),
                     {a.begin(), a.end()}, {b.begin(), b.end()}};
  }
  SNLTruthTable table;
  try {
    table = getTruthTable(design);
  } catch (const NLException&) {
    return std::nullopt;
  }
  const auto indices = table.getMuxInputIndices();
  if (!indices) return std::nullopt;

  // Row bits enumerate dependencies, which can skip outputs and unused pins.
  const auto dependencies = NLBitDependencies::decodeBits(table.getDependencies());
  if (dependencies.size() != 3) return std::nullopt;
  std::vector<SNLBitTerm*> inputs;
  size_t outputs = 0;
  for (auto* term : design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Output) ++outputs;
    if (inputs.size() < dependencies.size() &&
        term->getOrderID() == dependencies[inputs.size()]) {
      if (term->getDirection() != SNLTerm::Direction::Input) return std::nullopt;
      inputs.push_back(term);
    }
  }
  if (outputs != 1 || inputs.size() != dependencies.size()) return std::nullopt;
  return MuxInputs{inputs[indices->select],
                   {inputs[indices->data0]}, {inputs[indices->data1]}};
}

bool SNLDesignModeling::isMuxSelect(const SNLBitTerm* term) {
  if (!term || term->getDirection() != SNLTerm::Direction::Input) return false;
  const auto* design = term->getDesign();
  if (NLDB0::isMux2(design)) return term == NLDB0::getMux2Select(design);
  const auto inputs = getMuxInputs(design);
  return inputs && term == inputs->select;
}

bool SNLDesignModeling::isMuxSelect(const SNLInstTerm* term) {
  return term && isMuxSelect(term->getBitTerm());
}

}  // namespace naja::NL
