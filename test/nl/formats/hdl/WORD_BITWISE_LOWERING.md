<!-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# RTL word-bitwise lowering audit

SystemVerilog and VHDL RTL construction use the NLDB0 word-bitwise family for
Boolean gates, including width-one conditions. Scalar primitives remain part of
NLDB0 and structural Verilog loading.

## Construction paths

- `SNLSVConstructorNets.cpp`: `createGateInstance()` converts normalized nets to
  bit vectors and calls `createWordGateInstance()`. This covers Boolean conditions,
  reductions, wildcard matches, generated enables and local memory conditions.
  A single-operand reduction is explicitly normalized to buffer or inversion.
- `SNLSVConstructorExpressionLowering.cpp`: continuous vector assignments build
  one gate from all normalized operands. Expression results and unary inversion
  use `createWordGateResult()`. Existing constant-mask folding, lane-result reuse
  and repeated sign-bit sharing happen before batching the remaining lanes into
  one word gate. These optimizations may reduce the width of new hardware; an
  unsimplified W-bit operation creates one W-bit gate.
- `VHDLConstructor.cpp`: the simple typed-expression path uses one word gate per
  unary or binary vector operation. The net overload maps rightmost declaration
  positions to hardware lane zero, independent of bounds and direction.
- `VHDLRTLConstructor.cpp`: `cachedGate()` uses width-one word gates for normalized
  Boolean operations, including reductions and generated conditions.
  `wordGate()` handles vector expressions, explicitly reversing declaration-order
  values to the helper's LSB-first convention. Existing static folding and
  used-width pruning remain before construction.
- `SNLUtils::mergeRepeatedMuxSelections()`: shared frontend postprocessing creates
  width-one word AND/OR gates. This core-netlist layer calls the NLDB0 factory and
  connects its bus bits directly; it cannot depend on the formats-layer helper.
- `SNLRTLPrimitives`: the scalar gate and scalar bitwise helper functions have
  been removed. The word helper validates all nets/bits before instance creation;
  its bit-vector overload handles slices and concatenations without alias nets.

Operand sizing, signed extension, truncation and expression contexts stay in the
SV resolver. Operand collection keeps conversion boundaries, and inversion of a
logical expression resolves the Boolean result before extending and inverting it.
Flattened binary XNOR chains normalize inversion parity explicitly to the word
primitive contract. VHDL type checking, bounds, direction and positional correspondence
stay in its expression analysis. Logical operators and reductions still normalize
to Boolean values before creating gates. Scheduling, initialization and diagnostic
analysis are not replaced with lane-wise interpretations.

## Remaining scalar references

Searching the SV frontend, both VHDL constructors, shared HDL helpers and shared
mux postprocessing for `ScalarGate`, `getScalarGate`, `createScalarGate`,
`createScalarBitwiseGates` and scalar gate factory names leaves only these
read-only references in `VHDLRTLConstructor.cpp`:

- `checkInitialValues()` recognizes pre-existing scalar primitive models during
  initial-value evaluation. It does not construct an instance.
- The nested `behindRegister` traversal recognizes scalar models when proving
  initializer safety. It does not construct an instance.
- `checkCombinationalSelfReads()` recognizes scalar primitive dependencies in
  existing child models. Word models use their lane-specific modeling metadata.
  Neither traversal creates hardware.

`createScalarSequentialInstance()` and its callers in the SV frontend refer to
single-bit registers, not Boolean gates. They use the existing sequential family.
There is no scalar Boolean creation or fallback in these RTL paths.

`SNLVRLConstructor` and direct NLDB0 scalar construction are deliberately retained.
The shared test evaluator continues to recognize scalar models so structural
netlist and direct-API regressions remain valid.

## Consumer and verification contract

RTL shape checks use primitive-family predicates and signatures. Word output
queries follow the actual lane, rather than assuming output lane zero. The test
RTL evaluator supports combinational hierarchy so optimization checks can cover
shared child models with both uniquification modes. Constant propagation,
Reduction and LoadlessLogicRemover preserve frontend word-mask semantics.
`NLDB0::registerMemoryReads()` recognizes word AND/NOT control gates using the
driven output lane. Reset-priority proofs and no-change read inference retain
their checks, including recognition of structural scalar gates. A different
word lane cannot establish a control relationship.

The Verilog dumper emits standard structural gate syntax for word lanes, keeping
metadata on the emitted gate instances. Structural reload uses the retained
scalar family and preserves semantics. This is exercised by existing
export/reload and dump/simulation regressions.

`HDLWordBitwiseTest.cpp` covers the operation/width matrix, operand order, opposite
range directions, nonzero bounds, signed and unsigned context, truncation,
three-operand expressions, generated conditions, reductions, four-state masks,
and Verilog reload. The vector reference simulation also compares equivalent SV
and VHDL word logic against a native HDL trace: exhaustive four-bit operands and
fixed-seed 33-bit operands, with widths 1, 4 and 33. Startup initializer acceptance/rejection exercises every
VHDL word-gate constant-evaluation dispatch, including decisive AND/OR masks.
Identity expressions remain wiring and are checked as such.

The determinism suite includes frontend word gates at widths 1, 4 and 33. Its
existing contract compares live state, Verilog, DOT and snapshots across five
fresh processes, warm reloads and fresh-process NajaIF reconstruction without
normalizing new differences away. Existing structural scalar-gate tests remain.
