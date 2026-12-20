// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <vector>

namespace naja::NL {

class SNLBitNet;
class SNLDesign;
class SNLInstance;
class SNLNet;

/// Hardware construction after language-specific sizing and process analysis.
/// Inputs must belong to design. Invalid inputs throw NLException before an
/// instance is created. Source links and initialization remain caller-owned.
class SNLRTLPrimitives {
  public:
    using Bits = std::vector<SNLBitNet*>;
    enum class GateKind { And, Nand, Or, Nor, Xor, Xnor, Buf, Not };

    enum class ArithmeticKind { Add, Subtract, Multiply };

    /// Equal-width LSB-first vectors, with extension performed by the caller.
    /// The result is modulo 2^width for both unsigned and two's complement.
    static SNLInstance* createArithmetic(
      SNLDesign* design, ArithmeticKind kind, const Bits& a, const Bits& b, const Bits& output);

    /// Replace arithmetic throughout the reachable hierarchy in place, once
    /// per design. Returns the number of word instances replaced.
    static std::size_t lowerArithmetic(SNLDesign* design);

    /// Clipped combinational update. Bits are LSB first; unknown offset or
    /// enable other than 1 leaves BASE unchanged. Caller normalizes language
    /// bounds and scheduling. Signed offsets may partially overlap bit zero.
    static SNLInstance* createVectorUpdate(
      SNLDesign* design, const Bits& base, const Bits& data, const Bits& offset,
      bool isSigned, SNLBitNet* enable, SNLNet* output);

    /// Read a bit window at a full signed/unsigned offset. Each out-of-range
    /// output bit is X; unknown offset makes the entire result X. Bits are LSB first.
    static SNLInstance* createVectorSelect(
      SNLDesign* design, const Bits& data, const Bits& offset,
      bool isSigned, SNLNet* output);

    /// Read-only memory with instance-owned INIT contents. Data is word-major,
    /// address zero first, with each word and address least-significant-bit first.
    /// Data bits must be constant 0/1/X/Z; output width determines word width.
    static SNLInstance* createROM(
      SNLDesign* design, const Bits& data, const Bits& address, SNLNet* output);

    /// Input vectors are least-significant-bit first. Select 0 chooses a;
    /// select 1 chooses b. Output is connected by its declared bit order.
    static SNLInstance* createMux(
      SNLDesign* design, SNLBitNet* select,
      const Bits& a, const Bits& b, SNLNet* output);

    /// One positive-edge register without reset or enable. All nets have width 1.
    static SNLInstance* createDFF(
      SNLDesign* design, SNLNet* clock, SNLNet* data, SNLNet* output);

    /// One positive-edge register with an active-high clock enable. All nets
    /// have width 1.
    static SNLInstance* createDFFE(
      SNLDesign* design, SNLNet* clock, SNLNet* data,
      SNLNet* enable, SNLNet* output);

    /// One positive-edge register with an active-high synchronous reset to zero.
    /// All nets have width 1.
    static SNLInstance* createDFFSR(
      SNLDesign* design, SNLNet* clock, SNLNet* data,
      SNLNet* reset, SNLNet* output);

    /// One positive-edge register with active-high clock enable and active-high
    /// synchronous reset to zero. Reset has priority over enable. All nets have
    /// width 1.
    static SNLInstance* createDFFSRE(
      SNLDesign* design, SNLNet* clock, SNLNet* data,
      SNLNet* enable, SNLNet* reset, SNLNet* output);

    /// Create one word-level gate. All operand and output nets must have the
    /// same nonzero width and belong to design. Hardware position zero is LSB.
    static SNLInstance* createWordBitwiseGate(
      SNLDesign* design, GateKind kind,
      const std::vector<SNLNet*>& operands, SNLNet* output);

    /// Already normalized hardware positions, LSB first. Supports slices and
    /// concatenations without introducing alias nets. Every vector has the same
    /// nonzero width; all bits belong to design. Operand order is preserved.
    static SNLInstance* createWordBitwiseGate(
      SNLDesign* design, GateKind kind,
      const std::vector<Bits>& operands, const Bits& output);

    static SNLInstance* createTriStateBuffer(SNLDesign* design, SNLBitNet* input,
        SNLBitNet* enable, bool activeHigh, SNLBitNet* output, bool knownOne = false);

    /// Connect matching hardware bit positions through canonical DB0 Assigns.
    /// Input and output must belong to design and have the same nonzero width.
    static std::vector<SNLInstance*> createAssign(
      SNLDesign* design, SNLNet* input, SNLNet* output);

};

}  // namespace naja::NL
