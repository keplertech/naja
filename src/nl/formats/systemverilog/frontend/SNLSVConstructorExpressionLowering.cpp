// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

#include <bit>

namespace naja::NL::svconstructor {

namespace {

size_t significantWidth(const std::vector<SNLBitNet*>& bits) {
  size_t width = bits.size();
  while (width && bits[width - 1]->isConstant0()) {
    --width;
  }
  return width;
}

// Compare a lower or upper bound derived solely from constant operand bits.
int compareBitBounds(
  const std::vector<SNLBitNet*>& left, bool leftUpper,
  const std::vector<SNLBitNet*>& right, bool rightUpper,
  bool signedCompare = false) {
  for (size_t i = left.size(); i > 0; --i) {
    const bool sign = signedCompare && i == left.size();
    const auto boundBit = [sign](const SNLBitNet* bit, bool upper) {
      if (bit->isConstant0()) return sign;
      if (bit->isConstant1()) return !sign;
      return upper;
    };
    const bool a = boundBit(left[i - 1], leftUpper);
    const bool b = boundBit(right[i - 1], rightUpper);
    if (a != b) {
      return a ? 1 : -1;
    }
  }
  return 0;
}

size_t addSubWidth(
  const std::vector<SNLBitNet*>& left, const std::vector<SNLBitNet*>& right, bool subtract) {
  const size_t width = std::min(left.size(),
    std::max(significantWidth(left), significantWidth(right)) + 1);
  // A borrow propagates through the entire retained context.
  if (subtract && width < left.size() && compareBitBounds(left, false, right, true) < 0) {
    return left.size();
  }
  return width;
}

std::optional<size_t> convertedIntegralWidth(const Expression& expr) {
  // Slang has already applied the comparison's context conversions. Stripping
  // them here would also strip explicit size casts such as 3'(PARAM).
  const auto& type = expr.type->getCanonicalType();
  if (!type.isIntegral()) {
    return std::nullopt;
  }
  return type.getBitWidth();
}

// A same-width conversion preserves the bit pattern, regardless of signedness.
const Expression& stripSameWidthConversions(const Expression& expr) {
  const auto* current = &expr;
  while (current->kind == slang::ast::ExpressionKind::Conversion) {
    const auto& operand = current->as<slang::ast::ConversionExpression>().operand();
    if (convertedIntegralWidth(*current) != convertedIntegralWidth(operand)) {
      break;
    }
    current = &operand;
  }
  return *current;
}

const slang::ast::BinaryExpression* getLeftShift(const Expression& expr) {
  const auto& inner = stripSameWidthConversions(expr);
  if (inner.kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binary = inner.as<slang::ast::BinaryExpression>();
    using Op = slang::ast::BinaryOperator;
    if (binary.op == Op::LogicalShiftLeft || binary.op == Op::ArithmeticShiftLeft) {
      return &binary;
    }
  }
  return nullptr;
}

bool isLowBitClosed(slang::ast::BinaryOperator op) {
  using Op = slang::ast::BinaryOperator;
  return op == Op::Add || op == Op::Subtract ||
         op == Op::LogicalShiftLeft || op == Op::ArithmeticShiftLeft;
}

}  // namespace

bool SNLSVConstructorImpl::resolveExpressionBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  // A failed probe is provisional. A later strategy (in particular the
  // specialized function recognizers) can still lower the enclosing expression.
  const auto mark = functionFailures_.size();
  if (tryResolveExpressionBits(design, expr, targetWidth, bits)) {
    functionFailures_.resize(mark);
    return true;
  }
  if (!activeCallSites_.empty() && functionFailures_.size() == mark) {
    const auto* inner = stripConversions(expr);
    if (inner->kind == slang::ast::ExpressionKind::Call) {
      const auto& call = inner->as<slang::ast::CallExpression>();
      std::string name(call.getSubroutineName());
      if (!call.isSystemCall()) {
        const auto* callee = std::get<0>(call.subroutine);
        const bool recursive = std::find(activeInlinedCallSubroutines_.begin(),
          activeInlinedCallSubroutines_.end(), callee) != activeInlinedCallSubroutines_.end();
        name = (recursive ? "recursive call to '" : "call to '") + name + "'";
      }
      noteFunctionFailure(inner->sourceRange, name);
    } else if (inner->kind == slang::ast::ExpressionKind::BinaryOp) {
      noteFunctionFailure(inner->sourceRange, "binary operator '" +
        std::string(slang::ast::OpInfo::getText(inner->as<slang::ast::BinaryExpression>().op)) + "'");
    } else {
      noteFunctionFailure(inner->sourceRange, std::string(toString(inner->kind)) + " expression");
    }
  }
  return false;
}

bool SNLSVConstructorImpl::tryResolveExpressionBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  if (!targetWidth) {
    return false; // LCOV_EXCL_LINE
  }

  if (isUnpackedStructBitstreamConversion(expr)) {
    return false;
  }

  // Low bits of right shifts and div/mod depend on high operand bits.
  // Slang has already applied the SV sizing rules; evaluate the expression
  // at that width before resizing for its consumer.
  if (expr.kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto op = expr.as<slang::ast::BinaryExpression>().op;
    const auto width = expr.type->getCanonicalType().getBitWidth();
    if (isLowBitClosed(op) && width && width < targetWidth) {
      if (!resolveExpressionBits(design, expr, width, bits)) {
        return false;
      }
      auto* fill = expr.type->isSigned() ? bits.back()
        : static_cast<SNLBitNet*>(getConstNet(design, false));
      resizeBitsToWidth(bits, targetWidth, fill);
      return true;
    }
    if ((op == slang::ast::BinaryOperator::LogicalShiftRight ||
         op == slang::ast::BinaryOperator::ArithmeticShiftRight ||
         op == slang::ast::BinaryOperator::Divide ||
         op == slang::ast::BinaryOperator::Mod) && width > targetWidth) {
      if (!resolveExpressionBits(design, expr, width, bits)) {
        return false;
      }
      bits.resize(targetWidth);
      return true;
    }
  }

  if (expr.kind == slang::ast::ExpressionKind::Assignment) {
    // LCOV_EXCL_START
    // Connection LValueArg assignments are normalized before the covered
    // expression-bit flows reach this point. Keep this as a recovery path
    // for alternate Slang spellings.
    const auto& assignExpr = expr.as<slang::ast::AssignmentExpression>();
    if (assignExpr.isLValueArg()) {
      return resolveExpressionBits(design, assignExpr.left(), targetWidth, bits);
    }
  }
  // LCOV_EXCL_STOP

  if (expr.kind != slang::ast::ExpressionKind::Conversion &&
      resolveActiveProceduralReplayBits(expr, targetWidth, bits)) {
    return true;
  }

  // Preserve signedness semantics of explicit casts (e.g. $signed(...))
  // when extending to a wider destination width.
  if (expr.kind == slang::ast::ExpressionKind::Conversion) {
    const auto& conversionExpr = expr.as<slang::ast::ConversionExpression>();
    const auto& targetType = expr.type->getCanonicalType();
    if (targetType.isIntegral()) {
      const auto& operandType = conversionExpr.operand().type->getCanonicalType();
      const auto operandWidth = operandType.isIntegral() ? operandType.getBitWidth() : 0;
      if (operandWidth) {
        std::vector<SNLBitNet*> operandBits;
        const auto& operand = conversionExpr.operand();
        size_t retainedWidth = operandWidth;
        if (operand.kind == slang::ast::ExpressionKind::Conversion ||
            (operand.kind == slang::ast::ExpressionKind::BinaryOp &&
             isLowBitClosed(operand.as<slang::ast::BinaryExpression>().op))) {
          retainedWidth = std::min<size_t>({operandWidth, targetType.getBitWidth(), targetWidth});
        }
        if (!resolveExpressionBits(design, conversionExpr.operand(), retainedWidth, operandBits)) {
          return false;
        }
        auto* fillBit = static_cast<SNLBitNet*>(getConstNet(design, false));
        // Propagated arithmetic conversions use the expression's signedness
        // before extension (SV 11.8.2), unlike assignment and explicit casts.
        const bool extendSigned =
          conversionExpr.conversionKind == slang::ast::ConversionKind::Propagated
            ? targetType.isSigned() : conversionExpr.operand().type->isSigned();
        if (extendSigned && !operandBits.empty()) {
          fillBit = operandBits.back();
        }
        // A subsequent context resize uses the converted type's signedness.
        resizeBitsToWidth(operandBits, std::min<size_t>(targetType.getBitWidth(), targetWidth), fillBit);
        fillBit = targetType.isSigned() && !operandBits.empty()
          ? operandBits.back() : static_cast<SNLBitNet*>(getConstNet(design, false));
        bits = std::move(operandBits);
        resizeBitsToWidth(bits, targetWidth, fillBit);
        return true;
      }
    }
  }

  if (!activeForLoopConstants_.empty() || !activeForLoopNameConstants_.empty() ||
      !eventControlReads_.empty()) {
    if (auto loopValue = getActiveForLoopConstant(expr)) {
      const auto unsignedValue = static_cast<uint64_t>(*loopValue);
      const bool fillBit = *loopValue < 0;
      bits.reserve(targetWidth);
      for (size_t i = 0; i < targetWidth; ++i) {
        const bool one = i < 64 ? ((unsignedValue >> i) & 1ULL) : fillBit;
        bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
      }
      return true;
    }
    uint64_t loopConstantValue = 0;
    if (getConstantUnsigned(expr, loopConstantValue)) {
      bits.reserve(targetWidth);
      for (size_t i = 0; i < targetWidth; ++i) {
        const bool one = i < 64 && ((loopConstantValue >> i) & 1ULL);
        bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
      }
      return true;
    }
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto value =
      stripped->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    bits.assign(targetWidth, static_cast<SNLBitNet*>(getConstNet(design, value)));
    return true;
  }

  if (auto resolved = resolveUnbasedOrStructuredPatternBits(
        design,
        *stripped,
        targetWidth,
        bits)) {
    return *resolved;
  }

  uint64_t constantValue = 0;
  if (getConstantUnsigned(*stripped, constantValue)) {
    bits.reserve(targetWidth);
    for (size_t i = 0; i < targetWidth; ++i) {
      const bool one = i < 64 && ((constantValue >> i) & 1ULL);
      bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
    }
    return true;
  }

  const bool skipMixedLoopRuntimeEval =
    shouldSkipRuntimeConstantEval(*stripped);
  const slang::ConstantValue* constant =
    skipMixedLoopRuntimeEval ? nullptr : stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  bool runtimeEvaluatedConstant = false;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if (!skipMixedLoopRuntimeEval &&
      (!constant || !constant->isInteger()) &&
      evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && (evaluatedConstant.isInteger() || evaluatedConstant.isUnpacked())) {
      constant = &evaluatedConstant;
      runtimeEvaluatedConstant = true;
    }
  }
  // Fallback: evaluate using the compilation root as context.
  // Handles SimpleAssignmentPattern/StructuredAssignmentPattern of
  // constant aggregates (e.g. packed arrays of structs from package
  // constants) and system functions ($bits, $clog2, etc.).
  //
  // User functions require a representable signature and body before Slang
  // can evaluate them. Its constant evaluator then checks argument values,
  // scope access, side effects and evaluation limits; failures use inlining.
  slang::ConstantValue compilationEvaluatedConstant;
  // A method of an enum, such as first(), is not user-defined.
  const bool isUserDefinedCall =
    stripped->kind == slang::ast::ExpressionKind::Call &&
    !stripped->as<slang::ast::CallExpression>().isSystemCall();
  if ((!constant || !constant->isInteger()) &&
      compilation_ && !skipMixedLoopRuntimeEval &&
      (!isUserDefinedCall || canEvaluateConstantFunctionCall(
        stripped->as<slang::ast::CallExpression>()))) {
    auto compUnitsForEval = compilation_->getCompilationUnits();
    if (!compUnitsForEval.empty()) {
      slang::ast::EvalContext rootEvalContext(*compUnitsForEval[0]);
      compilationEvaluatedConstant = stripped->eval(rootEvalContext);
      if (compilationEvaluatedConstant && (compilationEvaluatedConstant.isInteger() || compilationEvaluatedConstant.isUnpacked())) {
        constant = &compilationEvaluatedConstant;
        runtimeEvaluatedConstant = true;
      }
    }
  }
  if (constant && constant->isUnpacked() &&
      (stripped->type->getCanonicalType().isUnpackedArray() ||
       stripped->type->getCanonicalType().kind == SymbolKind::UnpackedStructType) &&
      getRepresentableExpressionBitWidth(*stripped) == targetWidth) {
    return resolveUnpackedConstantBits(design, *constant, *stripped->type, targetWidth, bits);
  }

  slang::ConstantValue convertedConstant;
  convertConstantToIntegerIfNeeded(constant, convertedConstant);
  if (constant && constant->isInteger()) {
    const auto& intValue = constant->integer();
    const bool directlyStorableFourStateExpression =
      stripped->kind == slang::ast::ExpressionKind::IntegerLiteral ||
      stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral ||
      stripped->kind == slang::ast::ExpressionKind::SimpleAssignmentPattern ||
      stripped->kind == slang::ast::ExpressionKind::StructuredAssignmentPattern ||
      !expressionReferencesRuntimeValueSymbol(*stripped);
    if (!(runtimeEvaluatedConstant && intValue.hasUnknown() &&
          !directlyStorableFourStateExpression)) {
      const auto integerWidth = static_cast<size_t>(intValue.getBitWidth());
      bits.reserve(targetWidth);
      for (size_t i = 0; i < targetWidth; ++i) {
        slang::logic_t bit(0);
        if (i < integerWidth) {
          bit = intValue[static_cast<int32_t>(i)];
        }
        bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, bit)));
      }
      return true;
    }
  }

  int64_t signedValue = 0;
  if (getConstantInt64(expr, signedValue)) {
    const auto unsignedValue = static_cast<uint64_t>(signedValue);
    const bool fillBit = signedValue < 0;
    bits.reserve(targetWidth);
    for (size_t i = 0; i < targetWidth; ++i) {
      const bool one = i < 64 ? ((unsignedValue >> i) & 1ULL) : fillBit;
      bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
    }
    return true;
  }

  if (tryResolveActiveInferredMemoryLocalBits(design, *stripped, targetWidth, bits)) {
    return true;
  }

  if (tryResolveInferredMemoryReadBits(design, *stripped, targetWidth, bits)) {
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::Call) {
    const auto& callExpr = stripped->as<slang::ast::CallExpression>();
    const auto subroutineName = callExpr.getSubroutineName();
    if (subroutineName == "$rose" || subroutineName == "$fell" ||
        subroutineName == "$stable" || subroutineName == "$changed" ||
        subroutineName == "$past" || subroutineName == "$sampled" ||
        subroutineName == "$rose_gclk" || subroutineName == "$fell_gclk" ||
        subroutineName == "$stable_gclk" || subroutineName == "$changed_gclk" ||
        subroutineName == "$past_gclk") {
      return resolveSampledValueFunctionBits(design, callExpr, targetWidth, bits);
    }
    if (subroutineName == "triggered" && callExpr.isSystemCall() &&
        callExpr.arguments().size() == 1 && callExpr.arguments()[0]->type->isSequenceType()) {
      return resolveEndPointBits(design, callExpr, targetWidth, bits);
    }
    if (subroutineName == "$inferred_disable") {
      // IEEE 1800-2017, 16.14.7 and 17.4: as the default value of an argument
      // of a checker, the condition of the default disable declaration in
      // force where the checker is instantiated, or 0 without one.
      const auto reader = inferredDisableReaders_.find(stripped);
      if (reader == inferredDisableReaders_.end() || !reader->second->parentInstance) {
        return false;
      }
      const auto* outside = reader->second->parentInstance->getParentScope();
      const auto* condition = outside ? compilation_->getDefaultDisable(*outside) : nullptr;
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* disabled = const0;
      if (condition) {
        disabled = resolveConditionNet(design, *condition, "inferred_disable",
          getSourceRange(*condition));
        if (!disabled) {
          return false;
        }
      }
      bits.assign(targetWidth, const0);
      bits.front() = disabled;
      return true;
    }
    const bool isSignedCast =
      (subroutineName == "$signed" || subroutineName == "signed");
    const bool isUnsignedCast =
      (subroutineName == "$unsigned" || subroutineName == "unsigned");
    if (isSignedCast || isUnsignedCast) {
      auto args = callExpr.arguments();
      if (args.size() != 1 || !args[0]) {
        return false; // LCOV_EXCL_LINE
      }
      auto argWidth = getIntegralExpressionBitWidth(*args[0]);
      if (!argWidth || !*argWidth) {
        return false; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> argBits;
      if (!resolveExpressionBits(design, *args[0], *argWidth, argBits)) {
        return false;
      }
      auto* fillBit = static_cast<SNLBitNet*>(getConstNet(design, false));
      if (isSignedCast && !argBits.empty()) {
        fillBit = argBits.back();
      }
      bits = std::move(argBits);
      resizeBitsToWidth(bits, targetWidth, fillBit);
      return true;
    }

    if (subroutineName == "$countones" || subroutineName == "$clog2") {
      auto args = callExpr.arguments();
      if (args.size() != 1 || !args[0]) {
        return false; // LCOV_EXCL_LINE
      }
      auto argWidth = getIntegralExpressionBitWidth(*args[0]);
      if (!argWidth || !*argWidth) {
        return false; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> argBits;
      if (!resolveExpressionBits(design, *args[0], *argWidth, argBits) ||
          argBits.size() != *argWidth) {
        return false;
      }
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      if (subroutineName == "$clog2") {
        // Ignore zero extension (notably for an int holding $countones).
        while (!argBits.empty() && argBits.back() == const0) {
          argBits.pop_back();
        }
        if (argBits.size() <= 1) {
          bits.assign(targetWidth, const0);
          return true;
        }

        // Unsigned x - 1 with one extra bit to detect underflow at zero.
        const auto source = getSourceRange(*stripped);
        const auto width = std::bit_width(argBits.size());
        argBits.push_back(const0);
        std::vector<SNLBitNet*> one(argBits.size(), const0);
        one.front() = getConstNet(design, true);
        std::vector<SNLBitNet*> difference;
        if (!subtractBitVectors(design, argBits, one, difference, source)) {
          return false;
        }

        // Higher set bits override lower ones. The final (borrow) bit
        // overrides the entire result with zero, and x == 1 selects nothing.
        std::vector<SNLBitNet*> encoded(width, const0);
        for (size_t i = 0; i < difference.size(); ++i) {
          const size_t value = i + 1 == difference.size() ? 0 : i + 1;
          std::vector<SNLBitNet*> candidate(width);
          for (size_t j = 0; j < width; ++j) {
            candidate[j] = getConstNet(design, (value >> j) & 1);
          }
          std::vector<SNLBitNet*> next;
          if (!createMux2Instance(design, difference[i], encoded, candidate, next, source)) {
            return false;
          }
          encoded = std::move(next);
        }
        bits = std::move(encoded);
        resizeBitsToWidth(bits, targetWidth, const0);
        return true;
      }

      // $countones needs just enough bits to represent the operand width.
      const auto sumWidth = std::bit_width(argBits.size());
      std::vector<SNLBitNet*> accBits(sumWidth, const0);
      for (auto* argBit : argBits) {
        std::vector<SNLBitNet*> addendBits(sumWidth, const0);
        addendBits[0] = argBit;
        std::vector<SNLBitNet*> sumBits;
        if (!addBitVectors(design, accBits, addendBits, sumBits, getSourceRange(*stripped))) {
          return false; // LCOV_EXCL_LINE
        }
        accBits = std::move(sumBits);
      }
      bits = std::move(accBits);
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    }

    if (subroutineName == "$onehot" || subroutineName == "$onehot0" ||
        subroutineName == "$isunknown" || subroutineName == "$countbits") {
      // IEEE 1800-2017, 20.9: $countbits counts the bits that are equal to
      // the low bit of one of its control arguments; $onehot has one bit at
      // 1, $onehot0 at most one, and $isunknown a bit at x or z. A bit of
      // the netlist is 0 or 1, so a control bit at x or z counts nothing.
      auto args = callExpr.arguments();
      if (args.empty() || !args[0]) {
        return false; // LCOV_EXCL_LINE
      }
      auto argWidth = getIntegralExpressionBitWidth(*args[0]);
      if (!argWidth || !*argWidth) {
        return false;
      }
      std::vector<SNLBitNet*> argBits;
      if (!resolveExpressionBits(design, *args[0], *argWidth, argBits) ||
          argBits.size() != *argWidth) {
        return false;
      }
      const auto source = getSourceRange(*stripped);
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      if (subroutineName == "$isunknown") {
        bits.assign(targetWidth, const0);
        return true;
      }
      if (subroutineName != "$countbits") {
        SNLBitNet* one = const0;
        SNLBitNet* several = const0;
        for (auto* argBit : argBits) {
          auto* both = combineConditionAnd(design, one, argBit, source);
          several = both ? combineConditionOr(design, several, both, source) : nullptr;
          one = combineConditionOr(design, one, argBit, source);
          if (!several || !one) {
            return false; // LCOV_EXCL_LINE
          }
        }
        auto* none = negateCondition(design, several, source);
        auto* result = none && subroutineName == "$onehot"
          ? combineConditionAnd(design, one, none, source)
          : none;
        if (!result) {
          return false; // LCOV_EXCL_LINE
        }
        bits.assign(targetWidth, const0);
        bits.front() = result;
        return true;
      }
      bool countOnes = false;
      bool countZeros = false;
      for (size_t i = 1; i < args.size(); ++i) {
        const auto* control = args[i] ? stripConversions(*args[i]) : nullptr;
        slang::logic_t low;
        if (control && control->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
          low = control->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
        } else if (control && control->kind == slang::ast::ExpressionKind::IntegerLiteral) {
          low = control->as<slang::ast::IntegerLiteral>().getValue()[0];
        } else {
          return false;
        }
        if (!low.isUnknown()) {
          (low.value == 1 ? countOnes : countZeros) = true;
        }
      }
      const auto sumWidth = std::bit_width(argBits.size());
      std::vector<SNLBitNet*> accBits(sumWidth, const0);
      for (auto* argBit : argBits) {
        std::vector<SNLBitNet*> addendBits(sumWidth, const0);
        addendBits[0] = countOnes && countZeros ? static_cast<SNLBitNet*>(getConstNet(design, true))
                        : countOnes ? argBit
                        : countZeros ? negateCondition(design, argBit, source)
                        : const0;
        std::vector<SNLBitNet*> sumBits;
        if (!addendBits[0] || !addBitVectors(design, accBits, addendBits, sumBits, source)) {
          return false; // LCOV_EXCL_LINE
        }
        accBits = std::move(sumBits);
      }
      bits = std::move(accBits);
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    }

    SNLBitNet* callBit = nullptr;
    if (resolveSimpleCaseInsideFunctionCallBit(
          design,
          callExpr,
          callBit,
          getSourceRange(*stripped))) {
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      bits.assign(targetWidth, const0);
      bits.front() = callBit;
      return true;
    }

    if (resolveRangeCheckFunctionCallBit(
          design,
          callExpr,
          callBit,
          getSourceRange(*stripped))) {
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      bits.assign(targetWidth, const0);
      bits.front() = callBit;
      return true;
    }

    if (resolveSimpleReturnFunctionCallBits(
          design,
          callExpr,
          targetWidth,
          bits)) {
      return true;
    }

    if (resolveSimpleProceduralReturnFunctionCallBits(
          design,
          callExpr,
          targetWidth,
          bits)) {
      return true;
    }

    if (resolveSimpleCaseReturnFunctionCallBits(
          design,
          callExpr,
          targetWidth,
          bits)) {
      return true;
    }
  } // LCOV_EXCL_LINE

  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
    auto unarySourceRange = getSourceRange(*stripped);
    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

    if (unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot) {
      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(design, unaryExpr.operand(), targetWidth, operandBits) ||
          operandBits.size() != targetWidth) {
        return false;
      }
      bits = createWordGateResult(design, NLDB0::GateType::Not, {operandBits}, unarySourceRange);
      return true;
    }

    if (unaryExpr.op == slang::ast::UnaryOperator::Plus ||
        unaryExpr.op == slang::ast::UnaryOperator::Minus) {
      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(design, unaryExpr.operand(), targetWidth, operandBits) ||
          operandBits.size() != targetWidth) {
        return false;
      }
      if (unaryExpr.op == slang::ast::UnaryOperator::Plus) {
        bits = std::move(operandBits);
        return true;
      }

      std::vector<SNLBitNet*> invertedBits;
      invertedBits.reserve(targetWidth);
      for (auto* operandBit : operandBits) {
        if (operandBit == const0) {
          invertedBits.push_back(const1);
          continue;
        }
        if (operandBit == const1) {
          invertedBits.push_back(const0);
          continue;
        }
        auto* notBit = createNotBitGate(design, operandBit, unarySourceRange);
        if (!notBit) {
          return false; // LCOV_EXCL_LINE
        }
        invertedBits.push_back(notBit);
      }

      std::vector<SNLBitNet*> oneBits(targetWidth, const0);
      oneBits.front() = const1;
      return addBitVectors(
        design,
        invertedBits,
        oneBits,
        bits,
        unarySourceRange);
    }

    if (unaryExpr.op == slang::ast::UnaryOperator::BitwiseOr ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseAnd ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseXor ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNor ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNand ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseXnor) {
      auto operandWidth = getIntegralExpressionBitWidth(unaryExpr.operand());
      if (!operandWidth || !*operandWidth) {
        return false; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(
            design,
            unaryExpr.operand(),
            static_cast<size_t>(*operandWidth),
            operandBits) ||
          operandBits.empty()) {
        return false;
      }

      SNLBitNet* reducedBit = nullptr;
      const bool isOrReduction =
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseOr ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNor;
      const bool isAndReduction =
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseAnd ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNand;

      if (isOrReduction || isAndReduction) {
        reducedBit = isOrReduction ? const0 : const1;
        for (auto* operandBit : operandBits) {
          if (operandBit == const0) {
            if (isOrReduction) {
              continue;
            }
            reducedBit = const0;
            break;
          }
          if (operandBit == const1) {
            if (isAndReduction) {
              continue;
            }
            reducedBit = const1;
            break;
          }
          if (reducedBit == const0 && isOrReduction) {
            reducedBit = operandBit;
            continue;
          }
          if (reducedBit == const1 && isAndReduction) {
            reducedBit = operandBit;
            continue;
          }
          auto* nextBit = SNLScalarNet::create(design);
          annotateSourceInfo(nextBit, unarySourceRange);
          if (!createBinaryGate(
                design,
                isOrReduction
                  ? NLDB0::GateType(NLDB0::GateType::Or)
                  : NLDB0::GateType(NLDB0::GateType::And), // LCOV_EXCL_LINE
                reducedBit,
                operandBit,
                nextBit,
                unarySourceRange)) {
            return false; // LCOV_EXCL_LINE
          }
          reducedBit = nextBit;
        }
      } else {
        reducedBit = const0;
        for (auto* operandBit : operandBits) {
          if (operandBit == const0) {
            continue;
          }
          if (operandBit == const1) {
            if (reducedBit == const0) {
              reducedBit = const1;
            } else if (reducedBit == const1) {
              reducedBit = const0;
            } else {
              auto* notBit = createNotBitGate(design, reducedBit, unarySourceRange);
              if (!notBit) {
                return false; // LCOV_EXCL_LINE
              }
              reducedBit = notBit;
            }
            continue;
          }
          if (reducedBit == const0) {
            reducedBit = operandBit;
            continue;
          }
          if (reducedBit == const1) {
            auto* notBit = createNotBitGate(design, operandBit, unarySourceRange);
            if (!notBit) {
              return false; // LCOV_EXCL_LINE
            }
            reducedBit = notBit;
            continue;
          }
          auto* nextBit = SNLScalarNet::create(design);
          annotateSourceInfo(nextBit, unarySourceRange);
          if (!createBinaryGate(
                design,
                NLDB0::GateType(NLDB0::GateType::Xor),
                reducedBit,
                operandBit,
                nextBit,
                unarySourceRange)) {
            return false; // LCOV_EXCL_LINE
          }
          reducedBit = nextBit;
        }
      }

      const bool invertReduction =
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNor ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNand ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseXnor;
      if (invertReduction) {
        if (reducedBit == const0) {
          reducedBit = const1;
        } else if (reducedBit == const1) {
          reducedBit = const0;
        } else {
          auto* notBit = createNotBitGate(design, reducedBit, unarySourceRange);
          if (!notBit) {
            return false; // LCOV_EXCL_LINE
          }
          reducedBit = notBit;
        }
      }

      bits.clear();
      bits.push_back(reducedBit);
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    } // LCOV_EXCL_LINE

    if (unaryExpr.op == slang::ast::UnaryOperator::LogicalNot) {
      auto operandWidth = getIntegralExpressionBitWidth(unaryExpr.operand());
      if (!operandWidth || !*operandWidth) {
        return false; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(
            design,
            unaryExpr.operand(),
            static_cast<size_t>(*operandWidth),
            operandBits) ||
          operandBits.empty()) {
        return false;
      }

      SNLBitNet* reductionOr = const0;
      for (auto* operandBit : operandBits) {
        if (operandBit == const1) {
          reductionOr = const1;
          break;
        }
        if (operandBit == const0) {
          continue;
        }
        if (reductionOr == const0) {
          reductionOr = operandBit;
          continue;
        }
        auto* nextOr = SNLScalarNet::create(design);
        annotateSourceInfo(nextOr, unarySourceRange);
        if (!createBinaryGate(
              design,
              NLDB0::GateType(NLDB0::GateType::Or),
              reductionOr,
              operandBit,
              nextOr,
              unarySourceRange)) {
          return false; // LCOV_EXCL_LINE
        }
        reductionOr = nextOr;
      }

      bits.clear();
      bits.reserve(1);
      if (reductionOr == const0) {
        bits.push_back(const1);
      } else if (reductionOr == const1) {
        bits.push_back(const0);
      } else {
        auto* notBit = createNotBitGate(design, reductionOr, unarySourceRange);
        if (!notBit) {
          return false; // LCOV_EXCL_LINE
        }
        bits.push_back(notBit);
      }
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    }
  } // LCOV_EXCL_LINE

  if (stripped->kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& conditionalExpr = stripped->as<slang::ast::ConditionalExpression>();
    if (const auto* knownSide = conditionalExpr.knownSide()) {
      return resolveExpressionBits(design, *knownSide, targetWidth, bits);
    }
    if (conditionalExpr.conditions.size() != 1 || conditionalExpr.conditions.front().pattern) {
      return false; // LCOV_EXCL_LINE
    }

    auto* selectBit = resolveCombinationalConditionNet(
      design,
      *conditionalExpr.conditions.front().expr);
    if (!selectBit) {
      return false;
    }

    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
    if (selectBit == const1) {
      return resolveExpressionBits(design, conditionalExpr.left(), targetWidth, bits);
    }
    if (selectBit == const0) {
      return resolveExpressionBits(design, conditionalExpr.right(), targetWidth, bits);
    }

    std::vector<SNLBitNet*> leftBits;
    std::vector<SNLBitNet*> rightBits;
    if (!resolveExpressionBits(design, conditionalExpr.left(), targetWidth, leftBits) ||
        !resolveExpressionBits(design, conditionalExpr.right(), targetWidth, rightBits) ||
        leftBits.size() != targetWidth ||
        rightBits.size() != targetWidth) {
      return false;
    }

    if (leftBits == rightBits) {
      bits = leftBits;
      return true;
    }

    if (targetWidth > 1) {
      return createMux2Instance(
        design,
        selectBit,
        rightBits,
        leftBits,
        bits,
        getSourceRange(*stripped));
    }

    bits.clear();
    bits.reserve(targetWidth);
    auto conditionalSourceRange = getSourceRange(*stripped);
    for (size_t bitIndex = 0; bitIndex < targetWidth; ++bitIndex) {
      if (leftBits[bitIndex] == rightBits[bitIndex]) {
        // LCOV_EXCL_START
        bits.push_back(leftBits[bitIndex]);
        continue;
        // LCOV_EXCL_STOP
      } // LCOV_EXCL_LINE
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, conditionalSourceRange);
      createMux2Instance(
        design,
        selectBit,
        rightBits[bitIndex],
        leftBits[bitIndex],
        outBit,
        conditionalSourceRange);
      bits.push_back(outBit);
    }
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::Inside) {
    const auto& insideExpr = stripped->as<slang::ast::InsideExpression>();
    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto insideSourceRange = getSourceRange(*stripped);
    SNLBitNet* insideBit = const0;
    for (const auto* rangeExpr : insideExpr.rangeList()) {
      if (!rangeExpr) {
        continue; // LCOV_EXCL_LINE
      }
      SNLBitNet* eqBit = nullptr;
      if (!buildCaseInsideMatchBit(
            design,
            insideExpr.left(),
            *rangeExpr,
            eqBit,
            insideSourceRange) ||
          !eqBit) {
        return false;
      }

      if (insideBit == const0) {
        insideBit = eqBit;
        continue;
      }

      auto* nextOr = SNLScalarNet::create(design);
      annotateSourceInfo(nextOr, insideSourceRange);
      if (!createBinaryGate(
            design,
            NLDB0::GateType(NLDB0::GateType::Or),
            insideBit,
            eqBit,
            nextOr,
            insideSourceRange)) {
        return false; // LCOV_EXCL_LINE
      }
      insideBit = nextOr;
    }

    bits.assign(targetWidth, const0);
    bits.front() = insideBit;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd ||
        binaryExpr.op == slang::ast::BinaryOperator::LogicalOr) {
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
      auto* lhsBit = resolveCombinationalConditionNet(design, binaryExpr.left());
      if (!lhsBit) {
        return false; // LCOV_EXCL_LINE
      }

      SNLBitNet* logicBit = nullptr;
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd && lhsBit == const0) { logicBit = const0; }
      else if (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr && lhsBit == const1) { logicBit = const1; }
      else {
        auto* rhsBit = resolveCombinationalConditionNet(design, binaryExpr.right());
        if (!rhsBit) {
          return false;
        }

        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd) {
          if (rhsBit == const0) { logicBit = const0; }
          else if (lhsBit == const1) { logicBit = rhsBit; }
          else if (rhsBit == const1 || lhsBit == rhsBit) { logicBit = lhsBit; }
        } else {
          if (rhsBit == const1) { logicBit = const1; }
          else if (lhsBit == const0) { logicBit = rhsBit; }
          else if (rhsBit == const0 || lhsBit == rhsBit) { logicBit = lhsBit; }
        }

        if (!logicBit) {
          auto binarySourceRange = getSourceRange(*stripped);
          auto* outBit = SNLScalarNet::create(design);
          annotateSourceInfo(outBit, binarySourceRange);
          auto gateType = binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd
            ? NLDB0::GateType(NLDB0::GateType::And)
            : NLDB0::GateType(NLDB0::GateType::Or);
          logicBit = getSingleBitNet(createBinaryGate(
            design,
            gateType,
            lhsBit,
            rhsBit,
            outBit,
            binarySourceRange));
          if (!logicBit) {
            return false; // LCOV_EXCL_LINE
          }
        }
      }

      bits.clear();
      bits.push_back(logicBit);
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    }
    if (binaryExpr.op == slang::ast::BinaryOperator::LogicalImplication ||
        binaryExpr.op == slang::ast::BinaryOperator::LogicalEquivalence) {
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* lhsBit = resolveCombinationalConditionNet(design, binaryExpr.left());
      auto* rhsBit = resolveCombinationalConditionNet(design, binaryExpr.right());
      if (!lhsBit || !rhsBit) {
        return false;
      }
      auto* logicBit = createLogicalBinaryBit(
        design,
        binaryExpr.op,
        lhsBit,
        rhsBit,
        getSourceRange(*stripped));
      if (!logicBit) {
        return false; // LCOV_EXCL_LINE
      }
      bits.clear();
      bits.push_back(logicBit);
      resizeBitsToWidth(bits, targetWidth, const0);
      return true;
    }
    if (isEqualityBinaryOp(binaryExpr.op) || isInequalityBinaryOp(binaryExpr.op)) {
      auto binarySourceRange = getSourceRange(*stripped);
      auto* compareBit = SNLScalarNet::create(design);
      annotateSourceInfo(compareBit, binarySourceRange);
      const bool ok = createComparisonAssign(
        design,
        compareBit,
        binaryExpr.left(),
        binaryExpr.right(),
        binaryExpr.op,
        binarySourceRange);
      if (!ok) {
        return false; // LCOV_EXCL_LINE
      }
      bits.clear();
      bits.push_back(compareBit);
      resizeBitsToWidth(
        bits,
        targetWidth,
        static_cast<SNLBitNet*>(getConstNet(design, false)));
      return true;
    }
    if (isRelationalBinaryOp(binaryExpr.op)) {
      auto binarySourceRange = getSourceRange(*stripped);
      auto* compareBit = SNLScalarNet::create(design);
      annotateSourceInfo(compareBit, binarySourceRange);
      if (!createRelationalAssign(
            design,
            compareBit,
            binaryExpr.left(),
            binaryExpr.right(),
            binaryExpr.op,
            binarySourceRange)) {
        return false; // LCOV_EXCL_LINE
      }
      bits.clear();
      bits.push_back(compareBit);
      resizeBitsToWidth(
        bits,
        targetWidth,
        static_cast<SNLBitNet*>(getConstNet(design, false)));
      return true;
    }
    if (binaryExpr.op == slang::ast::BinaryOperator::Multiply) {
      uint64_t leftConst = 0;
      uint64_t rightConst = 0;
      const bool leftIsConst = getConstantUnsigned(binaryExpr.left(), leftConst);
      const bool rightIsConst = getConstantUnsigned(binaryExpr.right(), rightConst);

      if (leftIsConst && rightIsConst) {
        if (leftConst != 0 &&
            rightConst > std::numeric_limits<uint64_t>::max() / leftConst) {
          return false;
        }
        // Slang folds fully constant multiply operands before current parser-backed flows
        // reach this bit-level fallback.
        // LCOV_EXCL_START
        std::vector<bool> productBits; // LCOV_EXCL_LINE
        encodeUnsignedProductBits(leftConst, rightConst, targetWidth, productBits);
        for (bool one : productBits) {
          bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
        }
        return true;
        // LCOV_EXCL_STOP
      } // LCOV_EXCL_LINE

      uint64_t factor = 0;
      const Expression* scaledExpr = nullptr;
      if (rightIsConst) {
        factor = rightConst;
        scaledExpr = &binaryExpr.left();
      } else if (leftIsConst) {
        factor = leftConst;
        scaledExpr = &binaryExpr.right();
      }

      if (scaledExpr) {
        uint64_t scaledConst = 0;
        bool scaledIsConst = getConstantUnsigned(*scaledExpr, scaledConst);
        if (!scaledIsConst) {
          if (auto loopValue = getActiveForLoopConstantFromSource(*scaledExpr)) {
            if (*loopValue >= 0) {
              scaledConst = static_cast<uint64_t>(*loopValue);
              scaledIsConst = true;
            }
          }
        }
        if (!scaledIsConst) {
          // Slang parser-backed operands keep their own source ranges, so
          // normal tests exercise the operand-source lookup above. Keep
          // this fallback for lowered forms that only retain source on the
          // enclosing multiply expression.
          // LCOV_EXCL_START
          if (auto loopValue = getActiveForLoopConstantFromSource(*stripped)) {
            if (*loopValue >= 0) {
              scaledConst = static_cast<uint64_t>(*loopValue);
              scaledIsConst = true;
            }
          }
          // LCOV_EXCL_STOP
        }
        if (scaledIsConst &&
            scaledConst != 0 &&
            factor > std::numeric_limits<uint64_t>::max() / scaledConst) {
          return false;
        }
      }

      SNLNet* productNet = nullptr;
      if (targetWidth == 1) {
        // LCOV_EXCL_START
        // Scalar multiply lowering is retained for completeness; current
        // regressions exercise the vector product path.
        productNet = SNLScalarNet::create(design);
      } else {
        // LCOV_EXCL_STOP
        productNet = SNLBusNet::create(
          design,
          static_cast<NLID::Bit>(targetWidth - 1),
          0);
      }
      annotateSourceInfo(productNet, getSourceRange(*stripped));
      if (!createMultiplyAssign(
            design,
            productNet,
            binaryExpr.left(),
            binaryExpr.right(),
            getSourceRange(*stripped))) {
        return false;
      }
      bits = collectBits(productNet);
      return bits.size() == targetWidth;
    }
    if (binaryExpr.op == slang::ast::BinaryOperator::Divide ||
        binaryExpr.op == slang::ast::BinaryOperator::Mod) {
      int64_t divisorValue = 0;
      const bool divisorIsConst = getConstantInt64(binaryExpr.right(), divisorValue);
      if (divisorIsConst && divisorValue == 0) {
        return false;
      }
      if (divisorIsConst && divisorValue == 1) {
        if (binaryExpr.op == slang::ast::BinaryOperator::Divide) {
          return resolveExpressionBits(design, binaryExpr.left(), targetWidth, bits);
        }

        bits.assign(
          targetWidth,
          static_cast<SNLBitNet*>(getConstNet(design, false)));
        return true;
      }
      // Signed division rounds toward zero, unlike an arithmetic shift
      // for negative odd values; leave it on the signed primitive path.
      const auto& leftType = binaryExpr.left().type->getCanonicalType();
      if (binaryExpr.op == slang::ast::BinaryOperator::Divide &&
          divisorIsConst && divisorValue > 0 &&
          (static_cast<uint64_t>(divisorValue) &
           (static_cast<uint64_t>(divisorValue) - 1ULL)) == 0 &&
          leftType.isIntegral() && !leftType.isSigned()) {
        std::vector<SNLBitNet*> leftBits;
        if (!resolveExpressionBits(design, binaryExpr.left(), targetWidth, leftBits) ||
            leftBits.size() != targetWidth) {
          return false;
        }
        size_t shiftAmount = 0;
        auto divisor = static_cast<uint64_t>(divisorValue);
        while (divisor > 1) {
          divisor >>= 1;
          ++shiftAmount;
        }
        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        bits.assign(targetWidth, const0);
        for (size_t i = 0; i < targetWidth; ++i) {
          const auto sourceIndex = i + shiftAmount;
          if (sourceIndex < leftBits.size()) {
            bits[i] = leftBits[sourceIndex];
          }
        }
        return true;
      }
      return createDivModResultBits(
        design,
        binaryExpr,
        targetWidth,
        binaryExpr.op == slang::ast::BinaryOperator::Mod,
        bits,
        getSourceRange(*stripped));
    }
    if (binaryExpr.op == slang::ast::BinaryOperator::Power) {
      uint64_t leftConst = 0;
      if (getConstantUnsigned(binaryExpr.left(), leftConst)) {
        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
        if (leftConst == 1) {
          bits.assign(targetWidth, const0);
          if (targetWidth) {
            bits.front() = const1;
          }
          return true;
        }
        if (leftConst == 2) {
          return createPowerOfTwoBits(
            design,
            binaryExpr.right(),
            targetWidth,
            bits,
            getSourceRange(*stripped));
        }
      } // LCOV_EXCL_LINE
      if (targetWidth == 1) {
        std::vector<SNLBitNet*> baseBits;
        if (!resolveExpressionBits(design, binaryExpr.left(), 1, baseBits) ||
            baseBits.size() != 1) {
          return false;
        }
        auto exponentWidth = getRepresentableExpressionBitWidth(binaryExpr.right());
        if (!exponentWidth || !*exponentWidth) {
          return false;
        }
        std::vector<SNLBitNet*> exponentBits;
        if (!resolveExpressionBits(
              design,
              binaryExpr.right(),
              *exponentWidth,
              exponentBits) ||
            exponentBits.size() != *exponentWidth) {
          return false;
        }

        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
        SNLBitNet* exponentIsZero = const1;
        const auto powerSourceRange = getSourceRange(*stripped);
        for (auto* exponentBit : exponentBits) {
          if (exponentBit == const0) {
            continue;
          }
          if (exponentBit == const1) {
            exponentIsZero = const0;
            break;
          }
          auto* notExponentBit = createNotBitGate(design, exponentBit, powerSourceRange);
          if (!notExponentBit) {
            return false; // LCOV_EXCL_LINE
          }
          if (exponentIsZero == const1) {
            exponentIsZero = notExponentBit;
            continue;
          }
          if (exponentIsZero == const0) {
            break; // LCOV_EXCL_LINE
          }
          exponentIsZero =
            createAndBitGate(design, exponentIsZero, notExponentBit, powerSourceRange);
          if (!exponentIsZero) {
            return false; // LCOV_EXCL_LINE
          }
        }

        auto* baseBit = baseBits.front();
        SNLBitNet* resultBit = nullptr;
        if (baseBit == const1 || exponentIsZero == const1) {
          resultBit = const1;
        } else if (exponentIsZero == const0) {
          resultBit = baseBit;
        } else if (baseBit == const0 || baseBit == exponentIsZero) {
          resultBit = exponentIsZero;
        } else {
          auto* outBit = SNLScalarNet::create(design);
          annotateSourceInfo(outBit, powerSourceRange);
          resultBit = getSingleBitNet(createBinaryGate(
            design,
            NLDB0::GateType(NLDB0::GateType::Or),
            baseBit,
            exponentIsZero,
            outBit,
            powerSourceRange));
          if (!resultBit) {
            return false; // LCOV_EXCL_LINE
          }
        }

        bits.clear();
        bits.push_back(resultBit);
        return true;
      }
    } // LCOV_EXCL_LINE
    if (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
        binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft ||
        binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight ||
        binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftRight) {
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
          binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft) {
        return resolveLeftShiftBits(design, binaryExpr.left(), binaryExpr.right(),
          targetWidth, bits, getSourceRange(*stripped));
      }

      SNLNet* shiftNet = nullptr;
      if (targetWidth == 1) {
        shiftNet = SNLScalarNet::create(design);
      } else {
        shiftNet = SNLBusNet::create(
          design,
          static_cast<NLID::Bit>(targetWidth - 1),
          0);
      }
      annotateSourceInfo(shiftNet, getSourceRange(*stripped));

      bool ok = false;
      std::string shiftFailureReason;
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight) {
        ok = createLogicalRightShiftAssign(
          design,
          shiftNet,
          binaryExpr.left(),
          binaryExpr.right(),
          getSourceRange(*stripped),
          &shiftFailureReason);
      } else {
        ok = createArithmeticRightShiftAssign(
          design,
          shiftNet,
          binaryExpr.left(),
          binaryExpr.right(),
          getSourceRange(*stripped),
          &shiftFailureReason);
      }
      if (!ok) {
        return false;
      }

      bits = collectBits(shiftNet);
      return bits.size() == targetWidth;
    }
    if (binaryExpr.op == slang::ast::BinaryOperator::Add ||
        binaryExpr.op == slang::ast::BinaryOperator::Subtract) {
      if (binaryExpr.op == slang::ast::BinaryOperator::Subtract &&
          tryResolveShiftMaskBits(design, binaryExpr.left(), binaryExpr.right(), targetWidth,
            bits, getSourceRange(*stripped))) {
        return true;
      }
      std::vector<SNLBitNet*> leftBits;
      std::vector<SNLBitNet*> rightBits;
      if (!resolveExpressionBits(design, binaryExpr.left(), targetWidth, leftBits) ||
          !resolveExpressionBits(design, binaryExpr.right(), targetWidth, rightBits)) {
        return false;
      }
      bits.clear();
      bits.reserve(targetWidth);
      auto binarySourceRange = getSourceRange(*stripped);
      if (binaryExpr.op == slang::ast::BinaryOperator::Add) {
        return addBitVectors(design, leftBits, rightBits, bits, binarySourceRange);
      }

      return subtractBitVectors(design, leftBits, rightBits, bits, binarySourceRange);
    }

    auto gateType = gateTypeFromBinary(binaryExpr.op);
    if (gateType) {
      std::vector<SNLBitNet*> leftBits;
      std::vector<SNLBitNet*> rightBits;
      if (!resolveExpressionBits(design, binaryExpr.left(), targetWidth, leftBits) ||
          !resolveExpressionBits(design, binaryExpr.right(), targetWidth, rightBits)) {
        return false;
      }
      bits = createWordGateResult(design, *gateType, {leftBits, rightBits}, getSourceRange(*stripped));
      return true;
    }
  } // LCOV_EXCL_LINE

  if (stripped->kind == slang::ast::ExpressionKind::Replication) {
    // LCOV_EXCL_START
    // Retained for alternate wildcard-constant spellings. Current Slang
    // constant folding routes the parser-backed cases through earlier
    // integer handling before this replication fallback is entered.
    const auto& replicationExpr = stripped->as<slang::ast::ReplicationExpression>();
    int32_t repeatCountSigned = 0;
    if (!getConstantInt32(replicationExpr.count(), repeatCountSigned) || repeatCountSigned < 0) {
      return false;
    }
    const auto repeatCount = static_cast<size_t>(repeatCountSigned);

    size_t concatWidth = 0;
    if (auto concatExprWidth = getIntegralExpressionBitWidth(replicationExpr.concat())) {
      concatWidth = *concatExprWidth;
    }

    if (repeatCount > (std::numeric_limits<size_t>::max() / concatWidth)) {
      return false; // LCOV_EXCL_LINE
    }

    std::vector<SNLBitNet*> concatBits;
    if (!resolveExpressionBits(design, replicationExpr.concat(), concatWidth, concatBits) ||
        concatBits.size() != concatWidth) {
      return false;
    }

    bits.clear();
    bits.reserve(concatWidth * repeatCount);
    for (size_t i = 0; i < repeatCount; ++i) {
      bits.insert(bits.end(), concatBits.begin(), concatBits.end());
    }
    resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE

  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& concatExpr = stripped->as<slang::ast::ConcatenationExpression>();
    auto operands = concatExpr.operands();
    if (operands.empty()) {
      return false; // LCOV_EXCL_LINE
    }
    bits.clear();
    for (auto it = operands.rbegin(); it != operands.rend() && bits.size() < targetWidth; ++it) {
      auto* operand = *it;
      if (!operand) {
        return false; // LCOV_EXCL_LINE
      }
      const auto* strippedOperand = stripConversions(*operand);
      size_t operandWidthBits = 0;
      if (auto operandWidth = convertedIntegralWidth(*operand)) {
        operandWidthBits = *operandWidth;
      } else {
        // LCOV_EXCL_START
        // Defensive skip for zero-repeat replication operands that Slang
        // currently folds away before this concat fallback walks operands.
        if (strippedOperand &&
            strippedOperand->kind == slang::ast::ExpressionKind::Replication) {
          const auto& replicationOperand =
            strippedOperand->as<slang::ast::ReplicationExpression>();
          int32_t repeatCountSigned = 0;
          if (getConstantInt32(replicationOperand.count(), repeatCountSigned) &&
              repeatCountSigned == 0) {
            continue;
          }
        }
        // LCOV_EXCL_STOP
        const auto& operandCanonical = operand->type->getCanonicalType();
        if (!operandCanonical.isIntegral()) {
          return false; // LCOV_EXCL_LINE
        }
        const auto bitWidth = operandCanonical.getBitWidth();
        if (bitWidth < 0) {
          return false; // LCOV_EXCL_LINE
        }
        if (bitWidth == 0) {
          continue; // LCOV_EXCL_LINE
        }
        operandWidthBits = static_cast<size_t>(bitWidth);
      }
      if (!operandWidthBits) {
        continue; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> operandBits;
      const auto retained = std::min(operandWidthBits, targetWidth - bits.size());
      const bool canTruncate = operand->kind == slang::ast::ExpressionKind::Conversion ||
        operand->kind == slang::ast::ExpressionKind::Concatenation ||
        (operand->kind == slang::ast::ExpressionKind::BinaryOp &&
         isLowBitClosed(operand->as<slang::ast::BinaryExpression>().op));
      if (!resolveExpressionBits(design, *operand, canTruncate ? retained : operandWidthBits,
            operandBits)) {
        return false;
      }
      bits.insert(bits.end(), operandBits.begin(), operandBits.begin() + retained);
    }
    resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::Streaming) {
    const auto& streamingExpr =
      stripped->as<slang::ast::StreamingConcatenationExpression>();
    if (!streamingExpr.isFixedSize()) {
      return false;
    }

    const auto bitstreamWidth = streamingExpr.getBitstreamWidth();
    if (bitstreamWidth > std::numeric_limits<size_t>::max()) {
      return false; // LCOV_EXCL_LINE
    }

    auto streams = streamingExpr.streams();
    std::vector<SNLBitNet*> streamBits;
    streamBits.reserve(static_cast<size_t>(bitstreamWidth));
    for (size_t streamIndex = streams.size(); streamIndex > 0; --streamIndex) {
      const auto& stream = streams[streamIndex - 1];

      const Expression* operandExpr = stream.operand.get();
      if (stream.withExpr) {
        operandExpr = stream.withExpr;
      }

      if (containsUnpackedStruct(*operandExpr->type)) {
        return false;
      }

      size_t operandWidthBits = 0;
      if (stream.constantWithWidth && stream.withExpr) {
        if (*stream.constantWithWidth <= 0) {
          continue; // LCOV_EXCL_LINE
        }
        operandWidthBits = static_cast<size_t>(*stream.constantWithWidth);
      } else if (auto operandWidth = getIntegralExpressionBitWidth(*operandExpr)) {
        operandWidthBits = *operandWidth;
      }
      if (!operandWidthBits) {
        return false;
      }

      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(design, *operandExpr, operandWidthBits, operandBits) ||
          operandBits.size() != operandWidthBits) {
        return false;
      }
      streamBits.insert(streamBits.end(), operandBits.begin(), operandBits.end());
    }
    resizeBitsToWidth(
      streamBits,
      static_cast<size_t>(bitstreamWidth),
      static_cast<SNLBitNet*>(getConstNet(design, false)));

    const auto sliceSize64 = streamingExpr.getSliceSize();
    if (!sliceSize64) {
      bits = std::move(streamBits);
    } else {
      if (sliceSize64 > std::numeric_limits<size_t>::max()) {
        return false; // LCOV_EXCL_LINE
      }
      const auto sliceSize = static_cast<size_t>(sliceSize64);
      std::vector<std::pair<size_t, size_t>> slices;
      slices.reserve((streamBits.size() + sliceSize - 1) / sliceSize);
      for (size_t offset = 0; offset < streamBits.size(); offset += sliceSize) {
        const auto sliceWidth = std::min(sliceSize, streamBits.size() - offset);
        slices.emplace_back(offset, sliceWidth);
      }

      bits.clear();
      bits.reserve(streamBits.size());
      for (auto it = slices.rbegin(); it != slices.rend(); ++it) {
        const auto begin = streamBits.begin() + static_cast<std::ptrdiff_t>(it->first);
        const auto end = begin + static_cast<std::ptrdiff_t>(it->second);
        bits.insert(bits.end(), begin, end);
      }
    }

    resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
  }

  // A concatenation is a computed descending packed vector. For a static
  // select, request only the prefix through its highest observed bit.
  using ExprKind = slang::ast::ExpressionKind;
  const Expression* concat = nullptr;
  int64_t lo = 0;
  int64_t hi = -1;
  if (stripped->kind == ExprKind::ElementSelect) {
    const auto& select = stripped->as<slang::ast::ElementSelectExpression>();
    int32_t index = 0;
    if (select.value().kind == ExprKind::Concatenation &&
        getConstantInt32(select.selector(), index)) {
      concat = &select.value();
      lo = hi = index;
    }
  } else if (stripped->kind == ExprKind::RangeSelect) {
    const auto& select = stripped->as<slang::ast::RangeSelectExpression>();
    int32_t first = 0;
    int32_t second = 0;
    if (select.value().kind == ExprKind::Concatenation &&
        getConstantInt32(select.left(), first) && getConstantInt32(select.right(), second)) {
      concat = &select.value();
      using RangeKind = slang::ast::RangeSelectionKind;
      switch (select.getSelectionKind()) {
        case RangeKind::Simple: lo = second; hi = first; break;
        case RangeKind::IndexedUp: lo = first; hi = lo + second - 1; break;
        case RangeKind::IndexedDown: hi = first; lo = hi - second + 1; break;
      }
    }
  }
  if (concat && lo >= 0 && hi >= lo && hi < concat->type->getBitWidth()) {
    const auto retained = std::min<size_t>(targetWidth, hi - lo + 1);
    if (!resolveExpressionBits(design, *concat, lo + retained, bits)) {
      return false;
    }
    bits.erase(bits.begin(), bits.begin() + lo);
    resizeBitsToWidth(bits, targetWidth, getConstNet(design, false));
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    const auto* valueExpr = getSelectedValue(elementExpr.value());
    if (valueExpr) {
      const auto& valueType = valueExpr->type->getCanonicalType();
      if (valueType.hasFixedRange()) {
        SNLNet* valueNet = nullptr;
        std::vector<SNLBitNet*> valueBits;
        resolveSelectionBaseBits(design, *valueExpr, valueNet, valueBits);
        if (!valueBits.empty()) {
          size_t elementWidth = 0;
          if (auto selectedWidth =
                getPackedElementSelectionWidth(*valueExpr->type, valueBits.size())) {
            elementWidth = *selectedWidth;
          }
          if (!elementWidth) { // LCOV_EXCL_START
            const auto* elementType = valueType.getArrayElementType();
            if (elementType) {
              const auto& canonicalElementType = elementType->getCanonicalType();
              if (canonicalElementType.isBitstreamType()) {
                const auto bitstreamWidth = canonicalElementType.getBitstreamWidth();
                if (bitstreamWidth > 0 &&
                    bitstreamWidth <= static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
                  elementWidth = static_cast<size_t>(bitstreamWidth);
                }
              }
              if (!elementWidth) {
                // Fallback for non-bitstream array element types. The packed
                // multidimensional cases fixed here use bitstream element
                // widths, so parser-backed regressions do not reach this.
                if (auto elementRange = getRangeFromType(*elementType)) {
                  elementWidth = static_cast<size_t>(elementRange->width());
                }
              }
            }
            // LCOV_EXCL_STOP
          }
          if (!elementWidth) {
            // LCOV_EXCL_START
            // Selected-width fallback for alternate Slang type shapes; the
            // covered packed array paths resolve element width above.
            if (auto selectedWidth = getIntegralExpressionBitWidth(*stripped)) {
              elementWidth = *selectedWidth;
            }
            // LCOV_EXCL_STOP
          } else if (auto selectedWidth = getIntegralExpressionBitWidth(*stripped);
                     selectedWidth && *selectedWidth > elementWidth) {
            // LCOV_EXCL_START
            // Defensive widening for alternate selected expression typing.
            elementWidth = *selectedWidth;
            // LCOV_EXCL_STOP
          }
          if (!elementWidth) {
            // LCOV_EXCL_START
            // Last-resort fixed-range width derivation retained for
            // unusual AST/value-bit combinations.
            const auto arrayWidth = static_cast<size_t>(valueType.getFixedRange().width());
            if (arrayWidth > 0 && (valueBits.size() % arrayWidth) == 0) {
              elementWidth = valueBits.size() / arrayWidth;
            }
            // LCOV_EXCL_STOP
          }

          int32_t selectedIndex = 0;
          const auto indexOk = elementWidth > 0 &&
            getConstantInt32(elementExpr.selector(), selectedIndex);
          if (indexOk) {
            const auto translated = valueType.getFixedRange().translateIndex(selectedIndex);
            if (translated >= 0 &&
                translated < static_cast<int32_t>(valueType.getFixedRange().width())) {
              const auto offset = static_cast<size_t>(translated) * elementWidth;
              if (offset + elementWidth <= valueBits.size()) {
                bits.assign(
                  valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
                  valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
                resizeBitsToWidth(
                  bits,
                  targetWidth,
                  static_cast<SNLBitNet*>(getConstNet(design, false)));
                return true;
              }
            } // LCOV_EXCL_LINE
          } // LCOV_EXCL_LINE
          if (elementWidth > 0 &&
              valueBits.size() >=
                elementWidth * static_cast<size_t>(valueType.getFixedRange().width())) {
            auto selectorWidth = getIntegralExpressionBitWidth(elementExpr.selector());
            if (selectorWidth && *selectorWidth > 0) {
              std::vector<SNLBitNet*> selectorBits;
              if (resolveExpressionBits(
                    design,
                    elementExpr.selector(),
                    static_cast<size_t>(*selectorWidth),
                    selectorBits) &&
                  selectorBits.size() == static_cast<size_t>(*selectorWidth)) {
                auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
                auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
                auto elementSourceRange = getSourceRange(*stripped);

                const auto elementCount =
                  static_cast<size_t>(valueType.getFixedRange().width());
                const auto rangeLeft = valueType.getFixedRange().left;
                const auto rangeRight = valueType.getFixedRange().right;
                const auto minIndex = std::min(rangeLeft, rangeRight);
                const auto maxIndex = std::max(rangeLeft, rangeRight);
                // Include signed-index normalization in the cache key so
                // signed and unsigned reads of the same nets stay distinct.
                if (minIndex == 0 && elementExpr.selector().type->isSigned()) {
                  while (selectorBits.size() < sizeof(size_t) * 8 &&
                         elementCount > (size_t {1} << (selectorBits.size() - 1))) {
                    selectorBits.push_back(selectorBits.back());
                  }
                }

                DynamicElementSelectCacheKey cacheKey;
                const bool canUseCache = valueNet != nullptr;
                if (canUseCache) {
                  cacheKey.design = design;
                  cacheKey.valueNet = valueNet;
                  cacheKey.targetWidth = targetWidth;
                  cacheKey.rangeLeft = valueType.getFixedRange().left;
                  cacheKey.rangeRight = valueType.getFixedRange().right;
                  cacheKey.selectorBits = selectorBits;
                  if (auto cacheIt = dynamicElementSelectCache_.find(cacheKey);
                      cacheIt != dynamicElementSelectCache_.end()) {
                    bits = cacheIt->second;
                    return true;
                  }
                }

                if (minIndex == 0 &&
                    maxIndex >= 0 &&
                    static_cast<size_t>(maxIndex) + 1 == elementCount &&
                    selectorBits.size() < sizeof(size_t) * 8 &&
                    elementCount <= (size_t {1} << selectorBits.size())) {
                  // Keep the full address: arithmetic indices can be much wider
                  // than the table, and truncation would alias invalid reads.
                  std::vector<SNLBitNet*> tableValueBits;
                  tableValueBits.reserve(elementCount * elementWidth);
                  bool tableValueBitsOk = true;
                  for (size_t logicalIndex = 0; logicalIndex < elementCount; ++logicalIndex) {
                    const auto translated = valueType.getFixedRange().translateIndex(
                      static_cast<int32_t>(logicalIndex));
                    if (translated < 0 ||
                        translated >= static_cast<int32_t>(elementCount)) {
                      tableValueBitsOk = false; // LCOV_EXCL_LINE
                      break; // LCOV_EXCL_LINE
                    }
                    const auto offset = static_cast<size_t>(translated) * elementWidth;
                    if (offset + elementWidth > valueBits.size()) {
                      tableValueBitsOk = false; // LCOV_EXCL_LINE
                      break; // LCOV_EXCL_LINE
                    }
                    tableValueBits.insert(
                      tableValueBits.end(),
                      valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
                      valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
                  }
                  if (tableValueBitsOk) {
                    std::vector<SNLBitNet*> tableSelectedBits;
                    if (createTableSelectInstance(
                          design,
                          tableValueBits,
                          selectorBits,
                          elementWidth,
                          elementCount,
                          tableSelectedBits,
                          elementSourceRange)) {
                      bits = std::move(tableSelectedBits);
                      resizeBitsToWidth(bits, targetWidth, const0);
                      if (canUseCache) {
                        dynamicElementSelectCache_.emplace(std::move(cacheKey), bits);
                      }
                      return true;
                    }
                  }

                  return false; // LCOV_EXCL_LINE
                }

                // Compare against the full declared indices. Truncating
                // them to a narrow selector would make i[k] select a later
                // bit whose index aliases k (e.g. 2 aliases one-bit zero).
                auto* selectorFill = elementExpr.selector().type->isSigned()
                  ? selectorBits.back() : const0;
                resizeBitsToWidth(
                  selectorBits, std::max<size_t>(selectorBits.size(), 32), selectorFill);
                std::vector<SNLBitNet*> selectedBits(elementWidth, const0);
                int32_t index = valueType.getFixedRange().right;
                const int32_t end = valueType.getFixedRange().left;
                const int32_t step = index <= end ? 1 : -1;
                while (index != end + step) {
                  const auto translated = valueType.getFixedRange().translateIndex(index);
                  if (translated >= 0 &&
                      translated < static_cast<int32_t>(valueType.getFixedRange().width())) {
                    const auto offset = static_cast<size_t>(translated) * elementWidth;
                    if (offset + elementWidth > valueBits.size()) {
                      return false; // LCOV_EXCL_LINE
                    }

                    auto* equalsIndexBit = buildSelectorEqualsIndexBit(
                      design,
                      selectorBits,
                      index,
                      elementSourceRange);
                    if (!equalsIndexBit) {
                      return false; // LCOV_EXCL_LINE
                    }

                    if (equalsIndexBit == const0) {
                      index += step;
                      continue;
                    }

                    std::vector<SNLBitNet*> candidateBits(
                      valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
                      valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
                    if (elementWidth > 1 && equalsIndexBit != const1) {
                      std::vector<SNLBitNet*> muxedBits;
                      if (!createMux2Instance(
                            design,
                            equalsIndexBit,
                            selectedBits,
                            candidateBits,
                            muxedBits,
                            elementSourceRange)) {
                        return false; // LCOV_EXCL_LINE
                      }
                      selectedBits = std::move(muxedBits);
                      index += step;
                      continue;
                    }

                    for (size_t elemBit = 0; elemBit < elementWidth; ++elemBit) {
                      auto* candidateBit = candidateBits[elemBit];
                      if (equalsIndexBit == const1) {
                        // Constant in-range selectors return above; retain
                        // this shortcut for alternate folded selector ASTs.
                        selectedBits[elemBit] = candidateBit; // LCOV_EXCL_LINE
                        continue; // LCOV_EXCL_LINE
                      }
                      if (selectedBits[elemBit] == candidateBit) {
                        continue;
                      }
                      auto* outBit = SNLScalarNet::create(design);
                      annotateSourceInfo(outBit, elementSourceRange);
                      createMux2Instance(
                        design,
                        equalsIndexBit,
                        selectedBits[elemBit],
                        candidateBit,
                        outBit,
                        elementSourceRange);
                      selectedBits[elemBit] = outBit;
                    }
                  }
                  index += step;
                }

                bits = std::move(selectedBits);
                resizeBitsToWidth(bits, targetWidth, const0);
                if (canUseCache) {
                  dynamicElementSelectCache_.emplace(std::move(cacheKey), bits);
                }
                return true;
              }
            }
          }
        }
      }
    }
  }

  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
    const auto selectionKind = rangeExpr.getSelectionKind();
    if (selectionKind == slang::ast::RangeSelectionKind::IndexedUp ||
        selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
      const auto* valueExpr = getSelectedValue(rangeExpr.value());
      if (valueExpr) {
        SNLNet* valueNet = nullptr;
        std::vector<SNLBitNet*> valueBits;
        resolveSelectionBaseBits(design, *valueExpr, valueNet, valueBits);

        int32_t constantStartIndex = 0;
        int32_t constantSliceWidth = 0;
        auto selectedWidthBits = getIntegralExpressionBitWidth(*stripped);
        if (!valueBits.empty() &&
            selectedWidthBits &&
            getConstantInt32(rangeExpr.left(), constantStartIndex) &&
            getConstantInt32(rangeExpr.right(), constantSliceWidth) &&
            constantSliceWidth > 0 &&
            *selectedWidthBits == static_cast<size_t>(constantSliceWidth)) {
          slang::ConstantRange baseRange(0, 0);
          bool hasBaseRange = false;
          if (auto* valueBus = dynamic_cast<SNLBusNet*>(valueNet)) {
            baseRange = slang::ConstantRange(
              static_cast<int32_t>(valueBus->getMSB()),
              static_cast<int32_t>(valueBus->getLSB()));
            hasBaseRange = true;
          } else {
            const auto& valueType = valueExpr->type->getCanonicalType();
            if (valueType.hasFixedRange()) {
              baseRange = valueType.getFixedRange();
              hasBaseRange = true;
            }
          }
          if (!hasBaseRange && !valueBits.empty()) {
            // LCOV_EXCL_START
            const auto upper = static_cast<int32_t>(valueBits.size() - 1);
            baseRange = slang::ConstantRange(upper, 0);
            hasBaseRange = true;
            // LCOV_EXCL_STOP
          } // LCOV_EXCL_LINE

          if (hasBaseRange) {
            int64_t lsbIndex = static_cast<int64_t>(constantStartIndex);
            if (selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
              lsbIndex -= static_cast<int64_t>(constantSliceWidth - 1);
            }

            std::vector<SNLBitNet*> selectedBits;
            selectedBits.reserve(static_cast<size_t>(constantSliceWidth));
            bool valid = true;
            for (int32_t elem = 0; elem < constantSliceWidth; ++elem) {
              const int64_t elemIndex = lsbIndex + static_cast<int64_t>(elem);
              if (elemIndex < std::numeric_limits<int32_t>::min() ||
                  elemIndex > std::numeric_limits<int32_t>::max()) {
                // LCOV_EXCL_START
                // Current parser-backed constant indexed-range forms keep the
                // translated index inside int32 bounds.
                valid = false;
                break;
                // LCOV_EXCL_STOP
              }
              const auto translated =
                baseRange.translateIndex(static_cast<int32_t>(elemIndex));
              if (translated < 0 ||
                  translated >= static_cast<int32_t>(valueBits.size())) {
                // LCOV_EXCL_START
                // Out-of-range constant indexed slices are rejected earlier by
                // the parser-backed selection analysis.
                valid = false;
                break;
                // LCOV_EXCL_STOP
              }
              selectedBits.push_back(valueBits[static_cast<size_t>(translated)]);
            }

            if (valid && selectedBits.size() == static_cast<size_t>(constantSliceWidth)) {
              bits = std::move(selectedBits);
              resizeBitsToWidth(
                bits,
                targetWidth,
                static_cast<SNLBitNet*>(getConstNet(design, false)));
              return true;
            }
          } // LCOV_EXCL_LINE
        } // LCOV_EXCL_LINE

        const auto& valueType = valueExpr->type->getCanonicalType();
        if (valueType.hasFixedRange()) {
          const auto arrayWidth = static_cast<size_t>(valueType.getFixedRange().width());
          if (!valueBits.empty() && arrayWidth > 0) {
            size_t elementWidth = 0;
            if (valueBits.size() % arrayWidth == 0) {
              elementWidth = valueBits.size() / arrayWidth;
            }

            size_t selectedWidth = 0;
            if (auto selectedWidthBits = getIntegralExpressionBitWidth(*stripped)) {
              selectedWidth = *selectedWidthBits;
            }
            if (elementWidth > 0 &&
                selectedWidth > 0 &&
                selectedWidth % elementWidth == 0) {
              size_t sliceElements = selectedWidth / elementWidth;
              int32_t constantSliceElements = 0;
              if (getConstantInt32(rangeExpr.right(), constantSliceElements) &&
                  constantSliceElements > 0) {
                const auto rhsSliceElements = static_cast<size_t>(constantSliceElements);
                if (rhsSliceElements * elementWidth == selectedWidth) {
                  sliceElements = rhsSliceElements;
                }
              }

              if (createIndexedVectorSelect(design, rangeExpr, valueType.getFixedRange(),
                    valueBits, elementWidth, sliceElements, bits)) {
                resizeBitsToWidth(bits, targetWidth,
                    static_cast<SNLBitNet*>(getConstNet(design, false)));
                return true;
              }

              const auto collectCandidateBits =
                [&](int64_t lsbIndex, std::vector<SNLBitNet*>& candidateBits) {
                  candidateBits.clear();
                  candidateBits.reserve(selectedWidth);
                  for (size_t elem = 0; elem < sliceElements; ++elem) {
                    const int64_t elemIndex = lsbIndex + static_cast<int64_t>(elem);
                    if (elemIndex < std::numeric_limits<int32_t>::min() ||
                        elemIndex > std::numeric_limits<int32_t>::max()) {
                      // LCOV_EXCL_START
                      // Same defensive guard as the constant indexed-range
                      // path above; current parser-backed flows stay within
                      // int32 index bounds here.
                      return false;
                      // LCOV_EXCL_STOP
                    }
                    const auto translated =
                      valueType.getFixedRange().translateIndex(static_cast<int32_t>(elemIndex));
                    if (translated < 0 || translated >= static_cast<int32_t>(arrayWidth)) {
                      return false;
                    }
                    const auto offset = static_cast<size_t>(translated) * elementWidth;
                    if (offset + elementWidth > valueBits.size()) {
                      return false; // LCOV_EXCL_LINE
                    }
                    for (size_t bit = 0; bit < elementWidth; ++bit) {
                      candidateBits.push_back(valueBits[offset + bit]);
                    }
                  }
                  return candidateBits.size() == selectedWidth;
                };

              auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
              int32_t constantStartIndex = 0;
              if (getConstantInt32(rangeExpr.left(), constantStartIndex)) {
                int64_t lsbIndex = static_cast<int64_t>(constantStartIndex);
                if (selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
                  lsbIndex -= static_cast<int64_t>(sliceElements - 1);
                }

                std::vector<SNLBitNet*> constantCandidateBits;
                if (collectCandidateBits(lsbIndex, constantCandidateBits)) {
                  bits = std::move(constantCandidateBits);
                  resizeBitsToWidth(bits, targetWidth, const0);
                  return true;
                }
              }

              auto selectorWidth = getIntegralExpressionBitWidth(rangeExpr.left());
              if (sliceElements > 0 && selectorWidth && *selectorWidth > 0) {
                std::vector<SNLBitNet*> selectorBits;
                const auto resolveSelectorBits = [&](const Expression& selectorExpr) {
                  if (resolveExpressionBits(
                        design,
                        selectorExpr,
                        static_cast<size_t>(*selectorWidth),
                        selectorBits) &&
                      selectorBits.size() == static_cast<size_t>(*selectorWidth)) {
                    return true;
                  }

                  const auto* strippedSelector = stripConversions(selectorExpr);
                  if (!strippedSelector ||
                      strippedSelector->kind != slang::ast::ExpressionKind::BinaryOp) {
                    return false;
                  }

                  // LCOV_EXCL_START
                  // Late recovery for multiply selectors whose direct bit
                  // resolution failed. Current parser-backed tests either
                  // resolve these selectors earlier or fail before this
                  // multiply-specific fallback.
                  const auto& selectorBinaryExpr =
                    strippedSelector->as<slang::ast::BinaryExpression>();
                  if (selectorBinaryExpr.op != slang::ast::BinaryOperator::Multiply) {
                    return false;
                  }

                  uint64_t factor = 0;
                  uint64_t leftConst = 0;
                  uint64_t rightConst = 0;
                  const Expression* baseExpr = nullptr;
                  const bool leftIsConst =
                    getConstantUnsigned(selectorBinaryExpr.left(), leftConst);
                  const bool rightIsConst =
                    getConstantUnsigned(selectorBinaryExpr.right(), rightConst);
                  if (rightIsConst) {
                    factor = rightConst;
                    baseExpr = &selectorBinaryExpr.left();
                  } else if (leftIsConst) {
                    factor = leftConst;
                    baseExpr = &selectorBinaryExpr.right();
                  }
                  if (!baseExpr || factor == 0 || (factor & (factor - 1ULL)) != 0ULL) {
                    return false;
                  }

                  size_t shiftAmount = 0;
                  while ((factor >> shiftAmount) > 1ULL) {
                    ++shiftAmount;
                  }

                  std::vector<SNLBitNet*> baseBits;
                  if (!resolveExpressionBits(
                        design,
                        *baseExpr,
                        static_cast<size_t>(*selectorWidth),
                        baseBits) ||
                      baseBits.size() != static_cast<size_t>(*selectorWidth)) {
                    return false;
                  }

                  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
                  selectorBits.assign(static_cast<size_t>(*selectorWidth), const0);
                  if (shiftAmount < static_cast<size_t>(*selectorWidth)) {
                    for (size_t bit = shiftAmount; bit < static_cast<size_t>(*selectorWidth);
                         ++bit) {
                      selectorBits[bit] = baseBits[bit - shiftAmount];
                    }
                  }
                  return true;
                  // LCOV_EXCL_STOP
                };

                if (resolveSelectorBits(rangeExpr.left())) {
                  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
                  auto rangeSourceRange = getSourceRange(*stripped);

                  std::vector<SNLBitNet*> selectedBits(selectedWidth, const0);
                  int32_t startIndex = valueType.getFixedRange().right;
                  const int32_t endIndex = valueType.getFixedRange().left;
                  const int32_t step = startIndex <= endIndex ? 1 : -1;
                  while (startIndex != endIndex + step) {
                    int64_t lsbIndex = static_cast<int64_t>(startIndex);
                    if (selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
                      lsbIndex -= static_cast<int64_t>(sliceElements - 1);
                    }

                    std::vector<SNLBitNet*> candidateBits;
                    if (collectCandidateBits(lsbIndex, candidateBits)) {
                      auto* equalsIndexBit = buildSelectorEqualsIndexBit(
                        design,
                        selectorBits,
                        startIndex,
                        rangeSourceRange);
                      if (!equalsIndexBit) {
                        return false; // LCOV_EXCL_LINE
                      }
                      if (equalsIndexBit != const0) {
                        if (selectedWidth > 1 && equalsIndexBit != const1) {
                          std::vector<SNLBitNet*> muxedBits;
                          if (!createMux2Instance(
                                design,
                                equalsIndexBit,
                                selectedBits,
                                candidateBits,
                                muxedBits,
                                rangeSourceRange)) {
                            // LCOV_EXCL_START
                            // Internal mux construction failures are kept as
                            // defensive fallbacks; current parser-backed
                            // indexed-range lowering does not reach them.
                            return false;
                            // LCOV_EXCL_STOP
                          }
                          selectedBits = std::move(muxedBits);
                          startIndex += step;
                          continue;
                        }
                        for (size_t bit = 0; bit < selectedWidth; ++bit) {
                          auto* candidateBit = candidateBits[bit];
                          if (equalsIndexBit == const1) {
                            selectedBits[bit] = candidateBit;
                            continue;
                          }
                          if (selectedBits[bit] == candidateBit) {
                            continue;
                          }
                          auto* outBit = SNLScalarNet::create(design);
                          annotateSourceInfo(outBit, rangeSourceRange);
                          createMux2Instance(
                            design,
                            equalsIndexBit,
                            selectedBits[bit],
                            candidateBit,
                            outBit,
                            rangeSourceRange);
                          selectedBits[bit] = outBit;
                        }
                      }
                    }
                    startIndex += step;
                  }

                  bits = std::move(selectedBits);
                  resizeBitsToWidth(bits, targetWidth, const0);
                  return true;
                }
              }
            }
          }
        }
      }
    }
  }

  if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    const auto& memberExpr = stripped->as<slang::ast::MemberAccessExpression>();
    auto memberWidth = getRepresentableExpressionBitWidth(*stripped);
    const auto* valueExpr = getSelectedValue(memberExpr.value());
    auto valueWidth = valueExpr->kind == slang::ast::ExpressionKind::Conversion
      ? std::optional<size_t>(valueExpr->type->getBitstreamWidth())
      : getRepresentableExpressionBitWidth(*valueExpr);
    const slang::ast::FieldSymbol* field = nullptr;
    if (memberExpr.member.kind == SymbolKind::Field) {
      field = &memberExpr.member.as<slang::ast::FieldSymbol>();
    }
    if (memberWidth && valueWidth && field) {
      std::vector<SNLBitNet*> valueBits;
      if (resolveExpressionBits(design, *valueExpr, *valueWidth, valueBits)) {
        const auto offset = static_cast<size_t>(field->bitOffset);
        if (offset + *memberWidth <= valueBits.size()) {
          bits.assign(
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset + *memberWidth));
          resizeBitsToWidth(
            bits,
            targetWidth,
            static_cast<SNLBitNet*>(getConstNet(design, false)));
          return true;
        }
      } // LCOV_EXCL_LINE
    }
  } // LCOV_EXCL_LINE

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect ||
      stripped->kind == slang::ast::ExpressionKind::RangeSelect ||
      stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    if (!resolveSelectableExpressionBits(design, *stripped, bits)) {
      return false;
    }
    substituteFunctionArgumentBits(bits);
    resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
  }

  auto net = resolveExpressionNet(design, *stripped);
  if (!net) {
    return false;
  }
  bits = collectBits(net);
  substituteFunctionArgumentBits(bits);
  if (bits.empty()) {
    return false; // LCOV_EXCL_LINE
  }
  resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
  return true;
}

bool SNLSVConstructorImpl::resolveGateOperandBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    // LCOV_EXCL_START
    setFailureReason("stripConversions returned null");
    return false;
    // LCOV_EXCL_STOP
  }
  if (stripped == &expr && stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unary = stripped->as<slang::ast::UnaryExpression>();
    if (unary.op == slang::ast::UnaryOperator::BitwiseNot) {
      std::vector<SNLBitNet*> operandBits;
      if (!resolveExpressionBits(design, unary.operand(), targetWidth, operandBits)) {
        std::ostringstream reason;
        reason << "failed to resolve bitwise-not operand bits ("
               << describeExpression(unary.operand())
               << ", target_width=" << targetWidth << ")";
        setFailureReason(reason.str());
        return false;
      }

      bits = createWordGateResult(design, NLDB0::GateType::Not, {operandBits}, sourceRange);
      return true;
    }
  }

  if (!resolveExpressionBits(design, expr, targetWidth, bits)) {
    std::ostringstream reason;
    reason << "failed to resolve operand bits (" << describeExpression(*stripped)
           << ", target_width=" << targetWidth << ")";
    setFailureReason(reason.str());
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::isConstantZeroExpression(const Expression& expr) const {
  uint64_t value = 0;
  return getConstantUnsigned(expr, value) && value == 0;
}

bool SNLSVConstructorImpl::matchEqualitySelectorExpression(
  const Expression& expr,
  EqualitySelectorInfo& selector) const {
  selector = {};
  const auto* stripped = stripConversions(expr);
  if (!stripped ||
      stripped->kind != slang::ast::ExpressionKind::BinaryOp) {
    return false;
  }
  const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
  if (!isEqualityBinaryOp(binaryExpr.op)) {
    return false;
  }

  const slang::ast::ValueSymbol* symbol = nullptr;
  uint64_t value = 0;
  if (tryGetValueSymbolReference(binaryExpr.left(), symbol) &&
      getConstantUnsigned(binaryExpr.right(), value)) {
    selector.selectorSymbol = symbol;
    selector.value = value;
    return selector.selectorSymbol != nullptr;
  }
  if (tryGetValueSymbolReference(binaryExpr.right(), symbol) &&
      getConstantUnsigned(binaryExpr.left(), value)) {
    selector.selectorSymbol = symbol;
    selector.value = value;
    return selector.selectorSymbol != nullptr;
  }
  return false;
}

void SNLSVConstructorImpl::recordEqualitySelectorNet(SNLNet* net, const Expression& expr) {
  auto* bit = getSingleBitNet(net);
  if (!bit) {
    return;
  }
  EqualitySelectorInfo selector;
  if (matchEqualitySelectorExpression(expr, selector)) {
    equalitySelectorsByNet_[bit] = selector;
  }
}

bool SNLSVConstructorImpl::matchConditionalZeroContribution(
  const Expression& expr,
  ConditionalZeroContribution& contribution) const {
  contribution = {};
  const auto* stripped = stripConversions(expr);
  if (!stripped ||
      stripped->kind != slang::ast::ExpressionKind::ConditionalOp) {
    return false;
  }
  const auto& conditionalExpr = stripped->as<slang::ast::ConditionalExpression>();
  if (conditionalExpr.conditions.size() != 1 ||
      conditionalExpr.conditions.front().pattern) {
    return false;
  }

  const bool leftIsZero = isConstantZeroExpression(conditionalExpr.left());
  const bool rightIsZero = isConstantZeroExpression(conditionalExpr.right());
  if (!leftIsZero && !rightIsZero) {
    return false;
  }

  if (leftIsZero && rightIsZero) {
    contribution.constantZero = true;
    return true;
  }

  contribution.condition = conditionalExpr.conditions.front().expr;
  contribution.value = leftIsZero ? &conditionalExpr.right() : &conditionalExpr.left();
  contribution.invertCondition = leftIsZero;
  return contribution.condition && contribution.value;
}

bool SNLSVConstructorImpl::createBitwiseOrConditionalZeroAssign(
  SNLDesign* design,
  const NLDB0::GateType& gateType,
  const std::vector<const Expression*>& operands,
  const std::vector<SNLBitNet*>& lhsBits,
  bool& handled,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string* failureReason) {
  handled = false;
  if (gateType.getString() != "or" || lhsBits.empty() || operands.empty()) {
    return true;
  }

  std::vector<std::optional<ConditionalZeroContribution>> contributions;
  contributions.reserve(operands.size());
  bool hasConditionalZeroContribution = false;
  for (const auto* operand : operands) {
    if (!operand) {
      contributions.emplace_back(std::nullopt);
      continue;
    }
    ConditionalZeroContribution contribution;
    if (matchConditionalZeroContribution(*operand, contribution)) {
      hasConditionalZeroContribution = true;
      contributions.emplace_back(contribution);
    } else {
      contributions.emplace_back(std::nullopt);
    }
  }
  if (!hasConditionalZeroContribution) {
    return true;
  }

  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  const auto bitWidth = lhsBits.size();
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  std::vector<SNLBitNet*> selectBits;
  selectBits.reserve(operands.size());
  std::vector<const Expression*> valueExprs;
  valueExprs.reserve(operands.size());
  const slang::ast::ValueSymbol* selectorSymbol = nullptr;
  std::unordered_set<uint64_t> selectorValues;
  for (size_t operandIndex = 0; operandIndex < operands.size(); ++operandIndex) {
    const auto& contribution = contributions[operandIndex];
    if (!contribution) {
      return true;
    }
    if (contribution->constantZero) {
      continue;
    }
    if (contribution->invertCondition || !contribution->condition || !contribution->value) {
      return true;
    }

    auto* selectBit =
      resolveCombinationalConditionNet(design, *contribution->condition);
    if (!selectBit) {
      setFailureReason("failed to resolve one-hot conditional-zero select");
      handled = true;
      return false;
    }
    if (selectBit == const0) {
      continue;
    }

    auto selectorIt = equalitySelectorsByNet_.find(selectBit);
    if (selectorIt == equalitySelectorsByNet_.end()) {
      return true;
    }
    const auto& selector = selectorIt->second;
    if (!selector.selectorSymbol) {
      return true; // LCOV_EXCL_LINE
    }
    if (!selectorSymbol) {
      selectorSymbol = selector.selectorSymbol;
    } else if (selectorSymbol != selector.selectorSymbol) {
      return true;
    }
    if (!selectorValues.insert(selector.value).second) {
      return true;
    }
    selectBits.push_back(selectBit);
    valueExprs.push_back(contribution->value);
  }

  if (selectBits.empty()) {
    handled = true;
    for (auto* lhsBit : lhsBits) {
      createAssignInstance(design, const0, lhsBit, sourceRange);
    }
    return true;
  }

  handled = true;
  std::vector<SNLBitNet*> selectedBits(bitWidth, const0);
  for (size_t index = 0; index < selectBits.size(); ++index) {
    if (selectBits[index] == const1) {
      if (!resolveExpressionBits(design, *valueExprs[index], bitWidth, selectedBits) ||
          selectedBits.size() != bitWidth) {
        setFailureReason("failed to resolve selected one-hot value bits");
        return false;
      }
      continue;
    }
    std::vector<SNLBitNet*> valueBits;
    if (!resolveExpressionBits(design, *valueExprs[index], bitWidth, valueBits) ||
        valueBits.size() != bitWidth) {
      setFailureReason("failed to resolve selected one-hot value bits");
      return false;
    }
    std::vector<SNLBitNet*> muxedBits;
    if (!createMux2Instance(
          design,
          selectBits[index],
          selectedBits,
          valueBits,
          muxedBits,
          sourceRange) ||
        muxedBits.size() != bitWidth) {
      setFailureReason("failed to create one-hot vector mux");
      return false;
    }
    selectedBits = std::move(muxedBits);
  }
  for (size_t bitIndex = 0; bitIndex < bitWidth; ++bitIndex) {
    createAssignInstance(design, selectedBits[bitIndex], lhsBits[bitIndex], sourceRange);
  }
  return true;
}

bool SNLSVConstructorImpl::createBitwiseGateAssign(
  SNLDesign* design,
  const NLDB0::GateType& gateType,
  const std::vector<const Expression*>& operands,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  if (lhsBits.empty() || operands.empty()) {
    // LCOV_EXCL_START
    setFailureReason("empty LHS bits or empty operand list");
    return false;
    // LCOV_EXCL_STOP
  }
  const auto bitWidth = lhsBits.size();
  std::vector<std::vector<SNLBitNet*>> operandBitsByOperand;
  operandBitsByOperand.reserve(operands.size());
  size_t operandIndex = 0;
  for (const auto* operand : operands) {
    if (!operand) {
      // LCOV_EXCL_START
      std::ostringstream reason;
      reason << "operand#" << operandIndex << " is null";
      setFailureReason(reason.str());
      return false;
    } // LCOV_EXCL_LINE
    // LCOV_EXCL_STOP
    std::vector<SNLBitNet*> operandBits;
    std::string operandFailureReason;
    if (!resolveGateOperandBits(
          design,
          *operand,
          bitWidth,
          operandBits,
          sourceRange,
          &operandFailureReason)) {
      std::ostringstream reason;
      reason << "operand#" << operandIndex << " (" << describeExpression(*operand) << ")";
      if (!operandFailureReason.empty()) {
        reason << ": " << operandFailureReason;
      }
      setFailureReason(reason.str());
      return false;
    }
    operandBitsByOperand.push_back(std::move(operandBits));
    ++operandIndex;
  }

  if (!createWordGateInstance(design, gateType, operandBitsByOperand, lhsBits, sourceRange)) {
    setFailureReason("failed to create word bitwise gate");
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::resolveEndPointBits(
  SNLDesign* design,
  const slang::ast::CallExpression& call,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  // IEEE 1800-2017, 16.13.6 and 17.7.3: `triggered` tells whether a match of
  // the sequence ends in the time step, and a procedure of a checker runs
  // after the sequences of the step were evaluated, so its register takes
  // the end point of the tick that it waits for. Following a sequence is the
  // work of the reader of the properties: here the value is a net without a
  // driver, and a formal property of kind Define tells that reader what the
  // net stands for. A procedure of a module runs before the end points of
  // the step are set (17.7.3), and neither a continuous assignment nor an
  // always_comb procedure wakes up when one is cleared (17.9): those reads
  // stay refused.
  if (!options_.preserveAssertions || !endPointBlock_ || !targetWidth) return false;
  // Two reads of one sequence without arguments in one procedure are one net.
  const slang::ast::Symbol* sequence = nullptr;
  if (const auto& argument = *call.arguments()[0];
      argument.kind == slang::ast::ExpressionKind::AssertionInstance &&
      argument.as<slang::ast::AssertionInstanceExpression>().arguments.empty())
    sequence = &argument.as<slang::ast::AssertionInstanceExpression>().symbol;
  auto read = std::find_if(endPointReads_.begin(), endPointReads_.end(),
    [&](const EndPointRead& known) {
      return known.design == design && known.block == endPointBlock_ &&
        (known.call == &call || (sequence && known.sequence == sequence));
    });
  if (read == endPointReads_.end()) {
    auto name = sanitizeName(endPointBlock_->getParentScope()->asSymbol().getHierarchicalPath() +
      "." + (call.syntax ? call.syntax->toString() : std::string("triggered")));
    while (design->getNet(NLName(name))) name += "_";
    auto* net = SNLScalarNet::create(design, NLName(name));
    annotateSourceInfo(net, getSourceRange(call), true);
    endPointReads_.push_back({design, endPointBlock_, &call, sequence, net});
    read = std::prev(endPointReads_.end());
  }
  bits.assign(targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
  bits.front() = read->net;
  return true;
}

bool SNLSVConstructorImpl::resolveSampledValueFunctionBits(
  SNLDesign* design,
  const slang::ast::CallExpression& call,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  auto name = call.getSubroutineName();
  const auto args = call.arguments();
  if (args.empty() || !args[0]) {
    return false;
  }
  // IEEE 1800-2017, 16.9.4: a past function of the global clock is the plain
  // one on the event of the global clocking, and can stand in procedural
  // code like it.
  const bool onGlobalClock = name.ends_with("_gclk");
  if (onGlobalClock) {
    name.remove_suffix(5);
  }
  const auto given = [&](size_t index) {
    return index < args.size() && args[index] &&
      args[index]->kind != slang::ast::ExpressionKind::EmptyArgument;
  };
  int64_t ticks = 1;
  if (name == "$past" && given(1) &&
      (!getConstantInt64(*args[1], ticks) || ticks < 1 || ticks > 1024)) {
    return false;
  }
  // IEEE 1800-2017, 16.9.3: the clock is the one of the last argument, else
  // the one edge that a clocked block waits for, else outside such a block
  // the default clocking. The third argument of `$past` is one more
  // condition of the clock.
  const size_t clockIndex = name == "$past" ? 3 : name == "$sampled" ? 1 : 1;
  for (size_t index = name == "$past" ? 2 : 1; index < args.size(); ++index) {
    if (given(index) && !(index == clockIndex && name != "$sampled") &&
        !(index == 2 && name == "$past")) {
      return false;
    }
  }
  SNLBitNet* sampledClock = sampledValueClock_;
  bool sampledClockFalls = sampledValueClockFalls_;
  const auto takeEdge = [&](const TimingControl& timing) {
    if (timing.kind != slang::ast::TimingControlKind::SignalEvent) return false;
    const auto& event = timing.as<slang::ast::SignalEventControl>();
    if (event.iffCondition || (event.edge != slang::ast::EdgeKind::PosEdge &&
                               event.edge != slang::ast::EdgeKind::NegEdge))
      return false;
    sampledClock = getSingleBitNet(resolveExpressionNet(design, event.expr));
    sampledClockFalls = event.edge == slang::ast::EdgeKind::NegEdge;
    return sampledClock != nullptr;
  };
  if (onGlobalClock) {
    // The global clocking declaration nearest to the call, within its
    // module (14.14).
    const TimingControl* event = nullptr;
    for (const auto* scope = std::get<1>(call.subroutine).scope.get(); scope && !event;
         scope = scope->asSymbol().getHierarchicalParent()) {
      for (const auto& block : scope->membersOfType<slang::ast::ClockingBlockSymbol>())
        if (block.isGlobal) event = &block.getEvent();
      if (scope->asSymbol().kind == SymbolKind::InstanceBody) break;
    }
    if (!event || !takeEdge(*event)) return false;
  } else if (name != "$sampled" && given(clockIndex)) {
    if (args[clockIndex]->kind != slang::ast::ExpressionKind::ClockingEvent ||
        !takeEdge(args[clockIndex]->as<slang::ast::ClockingEventExpression>().timingControl))
      return false;
  } else if (!sampledClock && !inClockedBlock_ && name != "$sampled") {
    const auto* scope = call.isSystemCall() ? std::get<1>(call.subroutine).scope.get() : nullptr;
    const auto* clocking = scope ? compilation_->getDefaultClocking(*scope) : nullptr;
    if (!clocking || clocking->kind != SymbolKind::ClockingBlock ||
        !takeEdge(clocking->as<slang::ast::ClockingBlockSymbol>().getEvent()))
      return false;
  }
  if (!sampledClock && name != "$sampled") {
    return false;
  }
  SNLBitNet* gate = nullptr;
  if (name == "$past" && given(2)) {
    std::vector<SNLBitNet*> condition;
    if (getIntegralExpressionBitWidth(*args[2]) != 1 ||
        !resolveExpressionBits(design, *args[2], 1, condition) || condition.size() != 1)
      return false;
    gate = condition.front();
  }
  // The argument: a variable or a net, or a part of one.
  const Expression* root = args[0];
  bool whole = true;
  for (;;) {
    if (root->kind == slang::ast::ExpressionKind::ElementSelect) {
      root = &root->as<slang::ast::ElementSelectExpression>().value();
    } else if (root->kind == slang::ast::ExpressionKind::RangeSelect) {
      root = &root->as<slang::ast::RangeSelectExpression>().value();
    } else if (root->kind == slang::ast::ExpressionKind::MemberAccess) {
      root = &root->as<slang::ast::MemberAccessExpression>().value();
    } else {
      break;
    }
    whole = false;
  }
  if (!slang::ast::ValueExpressionBase::isKind(root->kind)) {
    return false;
  }
  const auto& symbol = root->as<slang::ast::ValueExpressionBase>().symbol;
  if (symbol.kind != SymbolKind::Variable && symbol.kind != SymbolKind::Net) {
    return false;
  }
  const auto width = getIntegralExpressionBitWidth(*args[0]);
  if (!width || !*width) {
    return false;
  }
  // The default sampled value, bit 0 first: the value of the declaration of
  // a static variable, or else that of the type.
  std::string defaults(*width, args[0]->type->isFourState() ? 'x' : '0');
  // The value of the declaration, of which a part of the variable has its
  // own bits (16.5.1: the sampled value of an expression is made of those
  // of its operands).
  std::optional<int64_t> declared;
  const auto rootWidth = getIntegralExpressionBitWidth(*root);
  if (symbol.kind == SymbolKind::Variable) {
    const auto& variable = symbol.as<slang::ast::VariableSymbol>();
    if (variable.lifetime != slang::ast::VariableLifetime::Static) {
      return false;
    }
    if (const auto* initializer = variable.getInitializer()) {
      int64_t value = 0;
      if (!rootWidth || *rootWidth > 63 || !getConstantInt64(*initializer, value)) {
        return false;
      }
      declared = value;
    }
  }
  // The sampled value is the one before the time step: not what the block
  // has assigned so far.
  std::vector<SNLBitNet*> sampled;
  {
    const auto* savedLHS = std::exchange(activeProceduralReplayLHS_, nullptr);
    const auto* savedBits = std::exchange(activeProceduralReplayBits_, nullptr);
    auto* savedEnv = std::exchange(activeProceduralReplayEnv_, nullptr);
    bool resolved = resolveExpressionBits(design, *args[0], *width, sampled) &&
      sampled.size() == *width;
    if (resolved && declared) {
      // Each bit of the argument is a bit of the variable.
      std::vector<SNLBitNet*> all;
      resolved = whole ? (all = sampled, true)
                       : resolveExpressionBits(design, *root, *rootWidth, all) &&
                           all.size() == *rootWidth;
      for (size_t bit = 0; resolved && bit < sampled.size(); ++bit) {
        const auto found = std::find(all.begin(), all.end(), sampled[bit]);
        resolved = found != all.end();
        if (resolved) {
          defaults[bit] = (*declared >> (found - all.begin())) & 1 ? '1' : '0';
        }
      }
    }
    activeProceduralReplayLHS_ = savedLHS;
    activeProceduralReplayBits_ = savedBits;
    activeProceduralReplayEnv_ = savedEnv;
    if (!resolved) {
      return false;
    }
  }
  const auto source = getSourceRange(call);
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  // A register on the clock that loads `data` and starts with `start`: any
  // value for x.
  SNLBitNet* clock = nullptr;
  const auto held = [&](SNLBitNet* data, char start) {
    if (!clock) {
      clock = sampledClockFalls
        ? createNotBitGate(design, sampledClock, source) : sampledClock;
    }
    auto* output = SNLScalarNet::create(design);
    if (start != 'x') {
      dffInitDigitByOutputBit_[output] = DFFInitBit {start};
    }
    if (gate) createDFFEInstance(design, clock, data, gate, output, source);
    else createDFFInstance(design, clock, data, output, source);
    return static_cast<SNLBitNet*>(output);
  };
  if (name == "$sampled") {
    bits = std::move(sampled);
  } else if (name == "$past") {
    bits = std::move(sampled);
    for (int64_t tick = 0; tick < ticks; ++tick) {
      for (size_t bit = 0; bit < bits.size(); ++bit) {
        bits[bit] = held(bits[bit], defaults[bit]);
      }
    }
  } else if (name == "$rose" || name == "$fell") {
    // A change to 1 from 0, x or z, and to 0 from 1, x or z.
    const bool rose = name == "$rose";
    auto* before = held(sampled.front(), rose ? (defaults.front() == '1' ? '1' : '0')
                                              : (defaults.front() == '0' ? '0' : '1'));
    auto* result = rose
      ? combineConditionAnd(design, sampled.front(), negateCondition(design, before, source), source)
      : combineConditionAnd(design, negateCondition(design, sampled.front(), source), before, source);
    if (!result) {
      return false; // LCOV_EXCL_LINE
    }
    bits.assign(1, result);
  } else {
    // A value of 0 and 1 bits differs from a default with an x or a z.
    std::vector<SNLBitNet*> before;
    bool unknown = false;
    for (size_t bit = 0; bit < sampled.size(); ++bit) {
      unknown = unknown || defaults[bit] == 'x';
      before.push_back(held(sampled[bit], defaults[bit] == 'x' ? '0' : defaults[bit]));
    }
    auto* stable = buildBitVectorEqualityBit(design, sampled, before, source);
    if (stable && unknown) {
      stable = combineConditionAnd(design, stable, held(const1, '0'), source);
    }
    auto* result = stable && name == "$changed" ? negateCondition(design, stable, source) : stable;
    if (!result) {
      return false; // LCOV_EXCL_LINE
    }
    bits.assign(1, result);
  }
  resizeBitsToWidth(bits, targetWidth, const0);
  return true;
}

bool SNLSVConstructorImpl::resolveExpressionBitsOrUnknownLiteralBitsAsZero(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  bool& usedUnknownFallback,
  UnknownLiteralKinds* unknownKinds) {
  bits.clear();
  usedUnknownFallback = false;
  if (resolveExpressionBits(design, expr, targetWidth, bits) &&
      bits.size() == targetWidth) {
    return true;
  }
  bits.clear();
  return resolveUnknownLiteralBitsAsZero(
           design,
           expr,
           targetWidth,
           bits,
           usedUnknownFallback,
           unknownKinds) &&
         bits.size() == targetWidth;
}

bool SNLSVConstructorImpl::createAddSubInstance(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  const std::vector<SNLBitNet*>& outputBits,
  bool subtract,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (leftBits.empty() || leftBits.size() != rightBits.size() ||
      leftBits.size() != outputBits.size()) {
    return false; // LCOV_EXCL_LINE
  }
  const auto width = addSubWidth(leftBits, rightBits, subtract);
  if (width < outputBits.size()) {
    const auto low = [width](const std::vector<SNLBitNet*>& bits) {
      return std::vector<SNLBitNet*>(bits.begin(), bits.begin() + width);
    };
    if (!createAddSubInstance(design, low(leftBits), low(rightBits), low(outputBits),
          subtract, sourceRange)) {
      return false;
    }
    auto* zero = getConstNet(design, false);
    for (size_t i = width; i < outputBits.size(); ++i) {
      createAssignInstance(design, zero, outputBits[i], sourceRange);
    }
    return true;
  }
  using Kind = SNLRTLPrimitives::ArithmeticKind;
  auto* instance = SNLRTLPrimitives::createArithmetic(
    design, subtract ? Kind::Subtract : Kind::Add, leftBits, rightBits, outputBits);
  annotateSourceInfo(instance, sourceRange);
  return true;
}

bool SNLSVConstructorImpl::createAddAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  bool leftUsedUnknownFallback = false;
  bool rightUsedUnknownFallback = false;
  UnknownLiteralKinds unknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        leftExpr,
        lhsBits.size(),
        leftBits,
        leftUsedUnknownFallback,
        &unknownKinds) ||
      !resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        rightExpr,
        lhsBits.size(),
        rightBits,
        rightUsedUnknownFallback,
        &unknownKinds)) {
    return false;
  }
  if (leftUsedUnknownFallback || rightUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_continuous_assignment_rhs",
      formatUnknownLiteralWarning("continuous assignment RHS", unknownKinds),
      sourceRange);
  }

  return createAddSubInstance(design, leftBits, rightBits, lhsBits, false, sourceRange);
}

bool SNLSVConstructorImpl::buildAddSubBits(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  std::vector<SNLBitNet*>& resultBits,
  bool subtract,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (leftBits.empty() || leftBits.size() != rightBits.size()) {
    return false; // LCOV_EXCL_LINE
  }
  // The sum of two constants is one, so that what a loop counts with has a
  // known value in each turn.
  const auto isConstant = [](const auto* bit) {
    return bit && (bit->isConstant0() || bit->isConstant1());
  };
  if (std::ranges::all_of(leftBits, isConstant) && std::ranges::all_of(rightBits, isConstant)) {
    std::vector<SNLBitNet*> sum;
    bool carry = subtract;
    for (size_t bit = 0; bit < leftBits.size(); ++bit) {
      const bool left = leftBits[bit]->isConstant1();
      const bool right = rightBits[bit]->isConstant1() != subtract;
      sum.push_back(static_cast<SNLBitNet*>(getConstNet(design, (left != right) != carry)));
      carry = (left && right) || (carry && (left || right));
    }
    resultBits = std::move(sum);
    return true;
  }
  const auto width = addSubWidth(leftBits, rightBits, subtract);
  auto* output = width == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(width - 1), 0);
  annotateSourceInfo(output, sourceRange);
  resultBits = collectBits(output);
  if (width == leftBits.size()) {
    return createAddSubInstance(design, leftBits, rightBits, resultBits, subtract, sourceRange);
  }
  std::vector<SNLBitNet*> left(leftBits.begin(), leftBits.begin() + width);
  std::vector<SNLBitNet*> right(rightBits.begin(), rightBits.begin() + width);
  if (!createAddSubInstance(design, left, right, resultBits, subtract, sourceRange)) {
    return false;
  }
  resizeBitsToWidth(resultBits, leftBits.size(), getConstNet(design, false));
  return true;
}

bool SNLSVConstructorImpl::addBitVectors(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  std::vector<SNLBitNet*>& sumBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  return buildAddSubBits(design, leftBits, rightBits, sumBits, false, sourceRange);
}

bool SNLSVConstructorImpl::subtractBitVectors(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  std::vector<SNLBitNet*>& differenceBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  return buildAddSubBits(design, leftBits, rightBits, differenceBits, true, sourceRange);
}

bool SNLSVConstructorImpl::createPowerOfTwoBits(
  SNLDesign* design,
  const Expression& exponentExpr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  bits.clear();
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  if (!targetWidth) {
    return true; // LCOV_EXCL_LINE
  }

  uint64_t shiftAmount = 0;
  if (getConstantUnsigned(exponentExpr, shiftAmount)) {
    bits.assign(targetWidth, const0);
    if (shiftAmount < targetWidth) {
      bits[static_cast<size_t>(shiftAmount)] = const1;
    }
    return true;
  }

  auto shiftWidth = getIntegralExpressionBitWidth(exponentExpr);
  if (!shiftWidth || !*shiftWidth) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> shiftBits;
  if (!resolveExpressionBits(design, exponentExpr, *shiftWidth, shiftBits) ||
      shiftBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  BitVectorExpressionCacheKey cacheKey {
    BitVectorExpressionCacheKey::Kind::PowerOfTwo, design, targetWidth, 0,
    exponentExpr.type->isSigned(), {}, shiftBits};
  if (const auto cached = bitVectorExpressionCache_.find(cacheKey);
      cached != bitVectorExpressionCache_.end()) {
    bits = cached->second;
    return true;
  }

  // Only log2(result width) stages can produce nonzero results. All upper
  // exponent bits share one overflow guard instead of zeroing every result
  // bit once per upper bit. Signed negative exponents also produce zero.
  const auto lowCount = std::min<size_t>(std::bit_width(targetWidth - 1), shiftBits.size());
  std::vector<SNLBitNet*> overflowBits(
    shiftBits.begin() + static_cast<std::ptrdiff_t>(lowCount), shiftBits.end());
  if (exponentExpr.type->isSigned() && lowCount == shiftBits.size()) {
    overflowBits.push_back(shiftBits.back());
  }
  auto* overflow = overflowBits.empty() ? const0
    : reduceBitsToTruthBit(design, overflowBits, sourceRange);
  if (!overflow) {
    return false; // LCOV_EXCL_LINE: validated exponent bits and canonical OR primitive.
  }
  std::vector<SNLBitNet*> stageBits(targetWidth, const0);
  if (overflow != const1) {
    stageBits.front() = const1;
    for (size_t stageIndex = 0; stageIndex < lowCount; ++stageIndex) {
      if (shiftBits[stageIndex] == const0) {
        continue;
      }
      const auto stageShift = size_t{1} << stageIndex;
      std::vector<SNLBitNet*> shiftedBits(targetWidth, const0);
      std::copy(stageBits.begin(), stageBits.end() - static_cast<std::ptrdiff_t>(stageShift),
                shiftedBits.begin() + static_cast<std::ptrdiff_t>(stageShift));
      if (shiftBits[stageIndex] == const1) {
        stageBits = std::move(shiftedBits);
      } else {
        std::vector<SNLBitNet*> nextBits;
        if (!createMux2Instance(design, shiftBits[stageIndex], stageBits, shiftedBits,
                                nextBits, sourceRange, nullptr, true)) {
          return false; // LCOV_EXCL_LINE: nonnull selector and equal, positive vector widths.
        }
        stageBits = std::move(nextBits);
      }
    }
    if (overflow != const0) {
      std::vector<SNLBitNet*> zeroBits(targetWidth, const0);
      std::vector<SNLBitNet*> guardedBits;
      if (!createMux2Instance(design, overflow, stageBits, zeroBits,
                              guardedBits, sourceRange, nullptr, true)) {
        return false; // LCOV_EXCL_LINE: nonnull overflow bit and equal, positive vector widths.
      }
      stageBits = std::move(guardedBits);
    }
  }
  bits = std::move(stageBits);
  bitVectorExpressionCache_.emplace(std::move(cacheKey), bits);
  return true;
}

bool SNLSVConstructorImpl::multiplyBitVectors(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  std::vector<SNLBitNet*>& productBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (leftBits.empty() || leftBits.size() != rightBits.size()) {
    return false; // LCOV_EXCL_LINE
  }

  const auto width = leftBits.size();
  auto* output = width == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(width - 1), 0);
  annotateSourceInfo(output, sourceRange);
  productBits = collectBits(output);
  auto* instance = SNLRTLPrimitives::createArithmetic(
    design, SNLRTLPrimitives::ArithmeticKind::Multiply, leftBits, rightBits, productBits);
  annotateSourceInfo(instance, sourceRange);
  return true;
}

bool SNLSVConstructorImpl::createMultiplyAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  bool leftUsedUnknownFallback = false;
  bool rightUsedUnknownFallback = false;
  UnknownLiteralKinds unknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        leftExpr,
        lhsBits.size(),
        leftBits,
        leftUsedUnknownFallback,
        &unknownKinds) ||
      !resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        rightExpr,
        lhsBits.size(),
        rightBits,
        rightUsedUnknownFallback,
        &unknownKinds)) {
    return false;
  }
  if (leftUsedUnknownFallback || rightUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_continuous_assignment_rhs",
      formatUnknownLiteralWarning("continuous assignment RHS", unknownKinds),
      sourceRange);
  }

  std::vector<SNLBitNet*> productBits;
  if (!multiplyBitVectors(design, leftBits, rightBits, productBits, sourceRange) ||
      productBits.size() != lhsBits.size()) {
    return false; // LCOV_EXCL_LINE
  }

  for (size_t bitIndex = 0; bitIndex < lhsBits.size(); ++bitIndex) {
    createAssignInstance(design, productBits[bitIndex], lhsBits[bitIndex], sourceRange);
  }
  return true;
}

bool SNLSVConstructorImpl::createDivModResultBits(
  SNLDesign* design,
  const slang::ast::BinaryExpression& binaryExpr,
  size_t targetWidth,
  bool useRemainder,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  NLDB0::DivModSignature signature;
  signature.width = targetWidth;
  signature.isSigned = binaryExpr.type &&
    binaryExpr.type->getCanonicalType().isIntegral() &&
    binaryExpr.type->getCanonicalType().isSigned();

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  if (!resolveExpressionBits(design, binaryExpr.left(), targetWidth, leftBits) ||
      !resolveExpressionBits(design, binaryExpr.right(), targetWidth, rightBits) ||
      leftBits.size() != targetWidth ||
      rightBits.size() != targetWidth) {
    return false;
  }

  auto* divmod = NLDB0::getOrCreateDivMod(signature);
  if (!divmod) {
    return false; // LCOV_EXCL_LINE
  }

  SNLNet* resultNet = nullptr;
  if (targetWidth == 1) {
    resultNet = SNLScalarNet::create(design);
  } else {
    resultNet = SNLBusNet::create(
      design,
      static_cast<NLID::Bit>(targetWidth - 1),
      0);
  }
  annotateSourceInfo(resultNet, sourceRange);

  auto* inst = SNLInstance::create(design, divmod);
  annotateSourceInfo(inst, sourceRange);

  bits = collectBits(resultNet);
  connectInstanceTermBits(inst, NLDB0::getDivModDividend(divmod), leftBits);
  connectInstanceTermBits(inst, NLDB0::getDivModDivisor(divmod), rightBits);
  connectInstanceTermBits(
    inst,
    useRemainder ? NLDB0::getDivModRemainder(divmod) : NLDB0::getDivModQuotient(divmod),
    bits);

  return true;
}

bool SNLSVConstructorImpl::createSubAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> mask;
  if (tryResolveShiftMaskBits(design, leftExpr, rightExpr, lhsBits.size(), mask, sourceRange)) {
    for (size_t i = 0; i < mask.size(); ++i) {
      createAssignInstance(design, mask[i], lhsBits[i], sourceRange);
    }
    return true;
  }

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  bool leftUsedUnknownFallback = false;
  bool rightUsedUnknownFallback = false;
  UnknownLiteralKinds unknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        leftExpr,
        lhsBits.size(),
        leftBits,
        leftUsedUnknownFallback,
        &unknownKinds) ||
      !resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        rightExpr,
        lhsBits.size(),
        rightBits,
        rightUsedUnknownFallback,
        &unknownKinds)) {
    return false;
  }
  if (leftUsedUnknownFallback || rightUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_continuous_assignment_rhs",
      formatUnknownLiteralWarning("continuous assignment RHS", unknownKinds),
      sourceRange);
  }

  return createAddSubInstance(design, leftBits, rightBits, lhsBits, true, sourceRange);
}

bool SNLSVConstructorImpl::createComparisonAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  slang::ast::BinaryOperator op,
  const std::optional<slang::SourceRange>& sourceRange) {
  const bool wildcardRhs =
    op == slang::ast::BinaryOperator::WildcardEquality ||
    op == slang::ast::BinaryOperator::WildcardInequality;
  std::vector<slang::logic_t> patternBits;
  auto rightWidth = getIntegralExpressionBitWidth(rightExpr);
  // Constant wildcard patterns are represented exactly. Runtime four-state
  // comparison retains the existing two-state limitation diagnostic.
  if (!wildcardRhs || !rightWidth ||
      !resolveWildcardCaseItemPattern(rightExpr, *rightWidth, false, patternBits)) {
    reportCaseComparison2StateWarning(op, sourceRange);
  }
  return createEqualityAssign(design, lhsNet, leftExpr, rightExpr, sourceRange,
    wildcardRhs, isInequalityBinaryOp(op));
}

bool SNLSVConstructorImpl::createEqualityAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  bool wildcardRhs,
  bool invert) {
  auto* lhsBit = getSingleBitNet(lhsNet);
  if (!lhsBit) {
    return false;
  }

  auto leftWidth = convertedIntegralWidth(leftExpr);
  auto rightWidth = convertedIntegralWidth(rightExpr);
  if (!leftWidth || !rightWidth) {
    return false;
  }
  const auto compareWidth = std::max(*leftWidth, *rightWidth);
  if (!compareWidth) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  const auto resolveEqualityOperand = [&](const Expression& expr, std::vector<SNLBitNet*>& bits) {
    const auto resolveOperandBits = [&](size_t width) {
      if (expr.kind == slang::ast::ExpressionKind::Conversion) {
        return resolveExpressionBits(design, expr, width, bits) && bits.size() == width;
      }
      if (resolveActiveProceduralReplayBits(expr, width, bits) &&
          bits.size() == width) {
        return true;
      }
      if (resolveStaticSelectableExpressionBits(design, expr, bits) &&
          bits.size() == width) {
        substituteFunctionArgumentBits(bits);
        return true;
      }
      return resolveExpressionBits(design, expr, width, bits) &&
             bits.size() == width;
    };
    if (expr.kind != slang::ast::ExpressionKind::Conversion &&
        getActiveForLoopConstantFromSourceRange(sourceRange)) {
      if (auto loopValue = getActiveForLoopConstant(expr)) {
        if (*loopValue < 0) {
          return false;
        }
        const auto loopConstant = static_cast<uint64_t>(*loopValue);
        bits.clear();
        bits.reserve(compareWidth);
        for (size_t bitIndex = 0; bitIndex < compareWidth; ++bitIndex) {
          const bool one = bitIndex < 64 && ((loopConstant >> bitIndex) & 1ULL);
          bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
        }
        return true;
      }
    }
    auto exprWidth = convertedIntegralWidth(expr);
    if (exprWidth && *exprWidth > 0 && *exprWidth != compareWidth) {
      if (resolveOperandBits(*exprWidth)) {
        auto* fillBit = static_cast<SNLBitNet*>(getConstNet(design, false));
        if (expr.type && expr.type->getCanonicalType().isSigned() && !bits.empty()) {
          fillBit = bits.back();
        }
        resizeBitsToWidth(bits, compareWidth, fillBit);
        return bits.size() == compareWidth;
      }
    } // LCOV_EXCL_LINE
    return resolveOperandBits(compareWidth);
  };
  if (!resolveEqualityOperand(leftExpr, leftBits) ||
      !resolveEqualityOperand(rightExpr, rightBits)) {
    return false;
  }

  const auto assignResult = [&](SNLNet* result) {
    if (invert) {
      result = createWordGateResult(design, NLDB0::GateType::Not,
        {{getSingleBitNet(result)}}, sourceRange).front();
    }
    createAssignInstance(design, result, lhsBit, sourceRange);
    return true;
  };

  if (!wildcardRhs) {
    bool equal = true, known = true;
    for (size_t bit = 0; bit < compareWidth; ++bit) {
      auto* a = leftBits[bit];
      auto* b = rightBits[bit];
      if ((a->isConstant0() && b->isConstant1()) || (a->isConstant1() && b->isConstant0())) {
        equal = false;
        break;
      }
      known &= a == b;
    }
    if (!equal || known) {
      return assignResult(getConstNet(design, equal));
    }
    // Elaboration can widen loop-index casts. Matching constant high bits
    // do not contribute to equality; retain the significant operand width.
    size_t retainedWidth = compareWidth;
    while (retainedWidth > 1) {
      auto* a = leftBits[retainedWidth - 1];
      auto* b = rightBits[retainedWidth - 1];
      if (!((a->isConstant0() && b->isConstant0()) ||
            (a->isConstant1() && b->isConstant1()))) break;
      --retainedWidth;
    }
    GateOutputCacheKey cacheKey{design, "naja_eq", {}};
    for (size_t bit = 0; bit < retainedWidth; ++bit) cacheKey.inputs.push_back(leftBits[bit]);
    for (size_t bit = 0; bit < retainedWidth; ++bit) cacheKey.inputs.push_back(rightBits[bit]);
    if (const auto found = gateOutputCache_.find(cacheKey); found != gateOutputCache_.end()) {
      return assignResult(found->second);
    }
    auto* model = NLDB0::getOrCreateCompare(retainedWidth, true);
    auto* instance = SNLInstance::create(design, model);
    annotateSourceInfo(instance, sourceRange);
    for (size_t bit = 0; bit < retainedWidth; ++bit) {
      instance->setTermNet(NLDB0::getCompareInputA(model)->getBit(bit), leftBits[bit]);
      instance->setTermNet(NLDB0::getCompareInputB(model)->getBit(bit), rightBits[bit]);
    }
    auto* result = SNLScalarNet::create(design);
    annotateSourceInfo(result, sourceRange);
    instance->setTermNet(NLDB0::getCompareOutput(model), result);
    gateOutputCache_.emplace(std::move(cacheKey), result);
    return assignResult(result);
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto makeBitEquals = [&](SNLBitNet* leftBit, SNLBitNet* rightBit) -> SNLBitNet* {
    if (!leftBit || !rightBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (leftBit == rightBit) {
      return const1;
    }
    if ((leftBit == const0 && rightBit == const1) ||
        (leftBit == const1 && rightBit == const0)) {
      return const0;
    }
    if (leftBit == const0) {
      return createNotBitGate(design, rightBit, sourceRange);
    }
    if (rightBit == const0) {
      return createNotBitGate(design, leftBit, sourceRange);
    }
    if (leftBit == const1) {
      return rightBit;
    }
    if (rightBit == const1) {
      return leftBit;
    }
    return getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::Xnor),
      leftBit,
      rightBit,
      nullptr,
      sourceRange));
  };

  std::vector<SNLNet*> bitEquals;
  bitEquals.reserve(compareWidth);
  for (size_t bitIndex = 0; bitIndex < compareWidth; ++bitIndex) {
    // Only RHS X/Z bits are wildcards, after operand sizing and extension.
    if (wildcardRhs &&
        (rightBits[bitIndex]->isConstantX() || rightBits[bitIndex]->isConstantZ())) {
      continue;
    }
    auto* bitEqualsNet = makeBitEquals(leftBits[bitIndex], rightBits[bitIndex]);
    if (!bitEqualsNet) {
      return false; // LCOV_EXCL_LINE
    }
    if (bitEqualsNet == const0) {
      return assignResult(const0);
    }
    if (bitEqualsNet != const1) {
      bitEquals.push_back(bitEqualsNet);
    }
  }

  if (bitEquals.empty()) {
    return assignResult(const1);
  }
  if (bitEquals.size() == 1) {
    return assignResult(bitEquals.front());
  }

  auto* equalityBit = createGateOutput(
        design,
        NLDB0::GateType(NLDB0::GateType::And),
        bitEquals,
        nullptr,
        sourceRange);
  if (!equalityBit) {
    return false; // LCOV_EXCL_LINE
  }
  return assignResult(equalityBit);
}

bool SNLSVConstructorImpl::createRelationalAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  slang::ast::BinaryOperator op,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto* lhsBit = getSingleBitNet(lhsNet);
  if (!lhsBit || !isRelationalBinaryOp(op)) {
    return false;
  }

  auto leftWidth = convertedIntegralWidth(leftExpr);
  auto rightWidth = convertedIntegralWidth(rightExpr);
  if (!leftWidth || !rightWidth) {
    return false;
  }
  const auto compareWidth = std::max(*leftWidth, *rightWidth);
  if (!compareWidth) {
    return false; // LCOV_EXCL_LINE
  }

  using Op = slang::ast::BinaryOperator;
  const bool reverse = op == Op::GreaterThan || op == Op::LessThanEqual;
  const bool invert = op == Op::LessThanEqual || op == Op::GreaterThanEqual;
  const bool signedCompare = leftExpr.type->isSigned() && rightExpr.type->isSigned();
  const auto& a = reverse ? rightExpr : leftExpr;
  const auto& b = reverse ? leftExpr : rightExpr;
  std::vector<SNLBitNet*> left;
  std::vector<SNLBitNet*> right;
  // Try the threshold-limited sum before materializing its full datapath.
  if (!tryResolveSumComparisonBits(design, a, b, compareWidth, left, right, sourceRange) &&
      !tryResolveSumComparisonBits(design, b, a, compareWidth, right, left, sourceRange) &&
      (!resolveExpressionBits(design, a, compareWidth, left) ||
       !resolveExpressionBits(design, b, compareWidth, right) ||
       left.size() != compareWidth || right.size() != compareWidth)) {
    return false;
  }
  auto* result = createLessThanBit(design, left, right,
    signedCompare && left.size() == compareWidth, sourceRange);
  if (invert) {
    result = createWordGateResult(design, NLDB0::GateType::Not,
      {{result}}, sourceRange).front();
  }
  createAssignInstance(design, result, lhsBit, sourceRange);
  return true;
}

SNLBitNet* SNLSVConstructorImpl::createLessThanBit(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& a,
  const std::vector<SNLBitNet*>& b,
  bool signedCompare,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto hasUnknown = [](const std::vector<SNLBitNet*>& bits) {
    return std::any_of(bits.begin(), bits.end(), [](const SNLBitNet* bit) {
      return bit->isConstantX() || bit->isConstantZ();
    });
  };
  if (!hasUnknown(a) && !hasUnknown(b)) {
    if (compareBitBounds(a, true, b, false, signedCompare) < 0) {
      return getConstNet(design, true);
    }
    if (compareBitBounds(a, false, b, true, signedCompare) >= 0) {
      return getConstNet(design, false);
    }
  }

  auto width = a.size();
  if (!signedCompare || (a.back()->isConstant0() && b.back()->isConstant0())) {
    signedCompare = false;
    width = std::max<size_t>(1, std::max(significantWidth(a), significantWidth(b)));
  }
  auto* model = NLDB0::getOrCreateCompare(width, false, signedCompare);
  auto* instance = SNLInstance::create(design, model);
  annotateSourceInfo(instance, sourceRange);
  for (size_t bit = 0; bit < width; ++bit) {
    instance->setTermNet(NLDB0::getCompareInputA(model)->getBit(bit), a[bit]);
    instance->setTermNet(NLDB0::getCompareInputB(model)->getBit(bit), b[bit]);
  }
  auto* result = SNLScalarNet::create(design);
  annotateSourceInfo(result, sourceRange);
  instance->setTermNet(NLDB0::getCompareOutput(model), result);
  return result;
}

bool SNLSVConstructorImpl::tryResolveSumComparisonBits(
  SNLDesign* design,
  const Expression& sum,
  const Expression& threshold,
  size_t width,
  std::vector<SNLBitNet*>& sumBits,
  std::vector<SNLBitNet*>& thresholdBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto& inner = stripSameWidthConversions(sum);
  using Op = slang::ast::BinaryOperator;
  if (inner.kind != slang::ast::ExpressionKind::BinaryOp ||
      inner.as<slang::ast::BinaryExpression>().op != Op::Add ||
      convertedIntegralWidth(inner) != width) {
    return false;
  }
  const auto& add = inner.as<slang::ast::BinaryExpression>();
  const auto* power = &add.right();
  const auto* other = &add.left();
  if (!getLeftShift(*power)) {
    std::swap(power, other);
  }
  if (!getLeftShift(*power) || convertedIntegralWidth(*power) != width) {
    return false;
  }

  // Resolve the converted threshold before testing its bits, including the
  // signed interpretation at the comparison's original width.
  uint64_t limit = 0;
  if (!getConstantUnsigned(threshold, limit) ||
      !resolveExpressionBits(design, threshold, width, thresholdBits) ||
      thresholdBits.size() != width || !thresholdBits.back()->isConstant0() ||
      !std::all_of(thresholdBits.begin(), thresholdBits.end(), [](const SNLBitNet* bit) {
        return bit->isConstant0() || bit->isConstant1();
      })) {
    return false;
  }
  const auto lowWidth = significantWidth(thresholdBits);
  if (!lowWidth || lowWidth + 1 >= width) {
    return false;
  }

  std::vector<SNLBitNet*> addend;
  if (!resolveExpressionBits(design, *other, width, addend) ||
      significantWidth(addend) > lowWidth) {
    return false;
  }

  std::vector<SNLBitNet*> shifted;
  // Reserve room for a carry and a zero sign bit in the original sum.
  if (!tryResolveLimitedPowerOfTwo(design, *power, lowWidth, width - 2, shifted,
        sourceRange)) {
    return false;
  }

  // Any set bit of 1 << amount above the threshold's width makes the sum
  // strictly greater than the threshold. Compute the low sum independently
  // and represent either that high bit or a carry with one extra result bit.
  auto* above = shifted.back();
  shifted.back() = getConstNet(design, false);
  addend.resize(lowWidth + 1);
  if (!addBitVectors(design, addend, shifted, sumBits, sourceRange)) {
    return false;
  }
  sumBits.back() = getSingleBitNet(createBinaryGate(design, NLDB0::GateType::Or,
    above, sumBits.back(), nullptr, sourceRange));
  thresholdBits.resize(lowWidth + 1);
  return true;
}

bool SNLSVConstructorImpl::resolveShiftAmountBits(
  SNLDesign* design,
  const Expression& shiftAmountExpr,
  size_t shiftWidth,
  std::vector<SNLBitNet*>& shiftBits,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  shiftBits.clear();
  if (resolveExpressionBits(design, shiftAmountExpr, shiftWidth, shiftBits) &&
      !shiftBits.empty()) {
    return true;
  }

  bool usedUnknownFallback = false;
  UnknownLiteralKinds unknownKinds;
  shiftBits.clear();
  if (resolveUnknownLiteralBitsAsZero(
        design,
        shiftAmountExpr,
        shiftWidth,
        shiftBits,
        usedUnknownFallback,
        &unknownKinds) &&
      !shiftBits.empty() &&
      usedUnknownFallback) {
    reportWarning(
      "unknown_literal_shift_amount",
      formatUnknownLiteralWarning("shift amount", unknownKinds),
      getSourceRange(shiftAmountExpr));
    return true;
  }

  std::ostringstream reason;
  reason << "failed to resolve shift amount bits ("
         << describeExpression(shiftAmountExpr)
         << ", target_width=" << shiftWidth << ")";
  setFailureReason(reason.str());
  return false;
}

bool SNLSVConstructorImpl::createShiftInstance(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& valueBits,
  const std::vector<SNLBitNet*>& countBits,
  const std::vector<SNLBitNet*>& outputBits,
  bool right,
  bool arithmetic,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (valueBits.empty() || valueBits.size() != outputBits.size() || countBits.empty()) {
    return false;
  }
  const NLDB0::ShiftSignature signature {
    valueBits.size(), countBits.size(), right, arithmetic};
  auto* model = NLDB0::getOrCreateShift(signature);
  auto* instance = SNLInstance::create(design, model);
  annotateSourceInfo(instance, sourceRange);
  for (auto* parameter : model->getParameters()) {
    SNLInstParameter::create(instance, parameter, parameter->getValue());
  }
  connectInstanceTermBits(instance, NLDB0::getShiftData(model), valueBits);
  connectInstanceTermBits(instance, NLDB0::getShiftCount(model), countBits);
  connectInstanceTermBits(instance, NLDB0::getShiftOutput(model), outputBits);
  return true;
}

bool SNLSVConstructorImpl::createLogicalRightShiftAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& valueExpr,
  const Expression& shiftAmountExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    // LCOV_EXCL_START
    setFailureReason("failed to resolve LHS bits");
    return false;
    // LCOV_EXCL_STOP
  }

  std::vector<SNLBitNet*> valueBits;
  bool valueUsedUnknownFallback = false;
  UnknownLiteralKinds valueUnknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        valueExpr,
        lhsBits.size(),
        valueBits,
        valueUsedUnknownFallback,
        &valueUnknownKinds)) {
    std::ostringstream reason;
    reason << "failed to resolve value bits (" << describeExpression(valueExpr)
           << ", target_width=" << lhsBits.size() << ")";
    setFailureReason(reason.str());
    return false;
  }
  if (valueUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_shift_value",
      formatUnknownLiteralWarning("shift value", valueUnknownKinds),
      sourceRange);
  }

  auto* constZero = static_cast<SNLBitNet*>(getConstNet(design, false));
  uint64_t shiftAmount = 0;
  if (getConstantUnsigned(shiftAmountExpr, shiftAmount)) {
    for (size_t bitIndex = 0; bitIndex < lhsBits.size(); ++bitIndex) {
      const auto srcIndex = static_cast<uint64_t>(bitIndex) + shiftAmount;
      auto* srcBit = srcIndex < lhsBits.size()
        ? valueBits[static_cast<size_t>(srcIndex)]
        : constZero;
      createAssignInstance(design, srcBit, lhsBits[bitIndex], sourceRange);
    }
    return true;
  }

  auto shiftWidth = getIntegralExpressionBitWidth(shiftAmountExpr);
  if (!shiftWidth || !*shiftWidth) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "failed to resolve shift amount width ("
           << describeExpression(shiftAmountExpr) << ")";
    setFailureReason(reason.str());
    return false;
  } // LCOV_EXCL_LINE
  // LCOV_EXCL_STOP

  std::vector<SNLBitNet*> shiftBits;
  if (!resolveShiftAmountBits(
        design,
        shiftAmountExpr,
        *shiftWidth,
        shiftBits,
        failureReason)) {
    return false;
  }

  return createShiftInstance(design, valueBits, shiftBits, lhsBits,
    true, false, sourceRange);
}

bool SNLSVConstructorImpl::createArithmeticRightShiftAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& valueExpr,
  const Expression& shiftAmountExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    // LCOV_EXCL_START
    setFailureReason("failed to resolve LHS bits");
    return false;
    // LCOV_EXCL_STOP
  }

  std::vector<SNLBitNet*> valueBits;
  bool valueUsedUnknownFallback = false;
  UnknownLiteralKinds valueUnknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design,
        valueExpr,
        lhsBits.size(),
        valueBits,
        valueUsedUnknownFallback,
        &valueUnknownKinds)) {
    std::ostringstream reason;
    reason << "failed to resolve value bits (" << describeExpression(valueExpr)
           << ", target_width=" << lhsBits.size() << ")";
    setFailureReason(reason.str());
    return false;
  }
  if (valueUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_shift_value",
      formatUnknownLiteralWarning("shift value", valueUnknownKinds),
      sourceRange);
  }
  if (valueBits.empty()) {
    // LCOV_EXCL_START
    setFailureReason("failed to resolve non-empty value bits");
    return false;
    // LCOV_EXCL_STOP
  }

  auto* signFillBit = valueExpr.type->isSigned()
    ? valueBits.back() : static_cast<SNLBitNet*>(getConstNet(design, false));

  uint64_t shiftAmount = 0;
  if (getConstantUnsigned(shiftAmountExpr, shiftAmount)) {
    for (size_t bitIndex = 0; bitIndex < lhsBits.size(); ++bitIndex) {
      const auto srcIndex = static_cast<uint64_t>(bitIndex) + shiftAmount;
      auto* srcBit = srcIndex < lhsBits.size()
        ? valueBits[static_cast<size_t>(srcIndex)]
        : signFillBit;
      createAssignInstance(design, srcBit, lhsBits[bitIndex], sourceRange);
    }
    return true;
  }

  auto shiftWidth = getIntegralExpressionBitWidth(shiftAmountExpr);
  if (!shiftWidth || !*shiftWidth) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "failed to resolve shift amount width ("
           << describeExpression(shiftAmountExpr) << ")";
    setFailureReason(reason.str());
    return false;
  } // LCOV_EXCL_LINE
  // LCOV_EXCL_STOP

  std::vector<SNLBitNet*> shiftBits;
  if (!resolveShiftAmountBits(
        design,
        shiftAmountExpr,
        *shiftWidth,
        shiftBits,
        failureReason)) {
    return false;
  }

  return createShiftInstance(design, valueBits, shiftBits, lhsBits,
    true, valueExpr.type->isSigned(), sourceRange);
}

bool SNLSVConstructorImpl::createLogicalLeftShiftAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& valueExpr,
  const Expression& shiftAmountExpr,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto lhsBits = collectBits(lhsNet);
  std::vector<SNLBitNet*> bits;
  if (lhsBits.empty() || !resolveLeftShiftBits(
        design, valueExpr, shiftAmountExpr, lhsBits.size(), bits, sourceRange)) {
    return false;
  }
  for (size_t i = 0; i < bits.size(); ++i) {
    createAssignInstance(design, bits[i], lhsBits[i], sourceRange);
  }
  return true;
}

bool SNLSVConstructorImpl::resolveLeftShiftBits(
  SNLDesign* design,
  const Expression& valueExpr,
  const Expression& shiftAmountExpr,
  size_t width,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  std::vector<SNLBitNet*> valueBits;
  bool valueUsedUnknownFallback = false;
  UnknownLiteralKinds valueUnknownKinds;
  if (!resolveExpressionBitsOrUnknownLiteralBitsAsZero(
        design, valueExpr, width, valueBits, valueUsedUnknownFallback, &valueUnknownKinds)) {
    return false;
  }
  if (valueUsedUnknownFallback) {
    reportWarning(
      "unknown_literal_shift_value",
      formatUnknownLiteralWarning("shift value", valueUnknownKinds),
      sourceRange);
  }

  auto countWidth = convertedIntegralWidth(shiftAmountExpr);
  std::vector<SNLBitNet*> countBits;
  if (!countWidth || !resolveShiftAmountBits(design, shiftAmountExpr, *countWidth, countBits)) {
    return false;
  }

  bits = buildLeftShiftBits(design, std::move(valueBits), std::move(countBits), sourceRange);
  return true;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::buildLeftShiftBits(
  SNLDesign* design,
  std::vector<SNLBitNet*> value,
  std::vector<SNLBitNet*> count,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto width = value.size();
  auto* zero = getConstNet(design, false);
  count.resize(std::max<size_t>(1, significantWidth(count)));

  // Decode constants with saturation at the result width, including amounts
  // wider than a host integer.
  size_t amount = 0;
  bool constantCount = true;
  for (auto it = count.rbegin(); it != count.rend(); ++it) {
    if (!(*it)->isConstant0() && !(*it)->isConstant1()) {
      constantCount = false;
      break;
    }
    amount = amount >= width ? width : std::min(width, 2 * amount + (*it)->isConstant1());
  }
  if (constantCount) {
    std::vector<SNLBitNet*> bits(width, zero);
    std::copy_n(value.begin(), width - amount, bits.begin() + amount);
    return bits;
  }

  const size_t valueWidth = significantWidth(value);
  // Shifts by large amounts must still see all nonzero count bits. Only the
  // data width can be capped when the count has a large possible value.
  size_t cellWidth = width;
  if (count.size() < std::numeric_limits<size_t>::digits) {
    const size_t maxShift = (size_t{1} << count.size()) - 1;
    if (maxShift < width - valueWidth) {
      cellWidth = valueWidth + maxShift;
    }
  }

  value.resize(cellWidth);
  auto* output = cellWidth == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(cellWidth - 1), 0);
  annotateSourceInfo(output, sourceRange);
  auto bits = collectBits(output);
  createShiftInstance(design, value, count, bits, false, false, sourceRange);
  bits.resize(width, zero);
  return bits;
}

bool SNLSVConstructorImpl::tryResolveLimitedPowerOfTwo(
  SNLDesign* design,
  const Expression& expr,
  size_t lowWidth,
  size_t shiftLimit,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto* shift = getLeftShift(expr);
  if (!shift || !lowWidth || !isKnownOne(shift->left())) {
    return false;
  }
  const auto& amount = shift->right();
  const auto countWidth = convertedIntegralWidth(amount);
  std::vector<SNLBitNet*> count;
  if (!countWidth || !resolveExpressionBits(design, amount, *countWidth, count)) {
    return false;
  }
  const auto activeWidth = significantWidth(count);
  if (activeWidth >= std::numeric_limits<size_t>::digits) {
    return false;
  }
  const size_t maxShift = (size_t{1} << activeWidth) - 1;
  // An amount outside the shift's original width would yield zero, so it
  // cannot be represented by the flag. Keep the ordinary lowering in that case.
  if (maxShift < lowWidth || maxShift >= shiftLimit) {
    return false;
  }

  auto* zero = getConstNet(design, false);
  auto* one = getConstNet(design, true);
  const auto cutWidth = std::max<size_t>(activeWidth, std::bit_width(lowWidth));
  count.resize(cutWidth, zero);
  std::vector<SNLBitNet*> cutoff(cutWidth, zero);
  for (size_t i = 0; i < cutWidth; ++i) {
    if ((lowWidth >> i) & 1) {
      cutoff[i] = one;
    }
  }
  auto* below = createLessThanBit(design, count, cutoff, false, sourceRange);
  auto* above = createWordGateResult(design, NLDB0::GateType::Not,
    {{below}}, sourceRange).front();
  std::vector<SNLBitNet*> value(lowWidth, zero);
  value.front() = one;
  bits = buildLeftShiftBits(design, std::move(value), std::move(count), sourceRange);
  bits.push_back(above);
  return true;
}

bool SNLSVConstructorImpl::isKnownOne(const Expression& expr) const {
  const auto& inner = stripSameWidthConversions(expr);
  uint64_t value = 0;
  return inner.kind != slang::ast::ExpressionKind::Conversion &&
    getConstantUnsigned(inner, value) && value == 1;
}

bool SNLSVConstructorImpl::tryResolveShiftMaskBits(
  SNLDesign* design,
  const Expression& left,
  const Expression& right,
  size_t width,
  std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto* shift = getLeftShift(left);
  if (!shift || width > shift->type->getBitWidth()) {
    return false;
  }
  if (!isKnownOne(shift->left()) || !isKnownOne(right)) {
    return false;
  }

  const auto& expr = shift->right();
  auto countWidth = convertedIntegralWidth(expr);
  std::vector<SNLBitNet*> count;
  if (!countWidth ||
      (!tryResolveLimitedPowerOfTwo(design, expr, std::bit_width(width - 1), *countWidth,
         count, sourceRange) &&
       !resolveShiftAmountBits(design, expr, *countWidth, count))) {
    return false;
  }

  // (1 << n) - 1 == ~('1 << n), including n >= width where the original
  // subtraction borrows through every bit. The identity also holds modulo
  // a narrower consumer width.
  auto* one = getConstNet(design, true);
  auto shifted = buildLeftShiftBits(design, std::vector<SNLBitNet*>(width, one),
    std::move(count), sourceRange);
  bits = createWordGateResult(design, NLDB0::GateType::Not, {std::move(shifted)}, sourceRange);
  return true;
}

}  // namespace naja::NL::svconstructor
