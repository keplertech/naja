// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

bool SNLSVConstructorImpl::resolveExpressionBits(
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

  if (!activeForLoopConstants_.empty() || !activeForLoopNameConstants_.empty()) {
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
        if (!resolveExpressionBits(design, conversionExpr.operand(), operandWidth, operandBits)) {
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
        resizeBitsToWidth(operandBits, targetType.getBitWidth(), fillBit);
        fillBit = targetType.isSigned() && !operandBits.empty()
          ? operandBits.back() : static_cast<SNLBitNet*>(getConstNet(design, false));
        bits = std::move(operandBits);
        resizeBitsToWidth(bits, targetWidth, fillBit);
        return true;
      }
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
  const bool isUserDefinedCall =
    stripped->kind == slang::ast::ExpressionKind::Call &&
    [&]() -> bool {
      const auto& callExpr =
        stripped->as<slang::ast::CallExpression>();
      const auto nm = callExpr.getSubroutineName();
      return nm.empty() || nm[0] != '$';
    }();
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

    if (subroutineName == "$countones") {
      // $countones(x): population count = sum of x's bits. Lower to an
      // adder-fold over the resolved operand bits. Sum width is bit_width(N)
      // (2^w - 1 >= N, so no overflow); addBitVectors keeps operand width
      // and drops the carry, hence the pre-sized accumulator.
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
      size_t sumWidth = 1;
      for (size_t t = argBits.size(), w = 0; t; t >>= 1) {
        sumWidth = ++w;
      }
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

    if (resolvePriorityForLoopReturnFunctionCallBits(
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
      bits.clear();
      bits.reserve(targetWidth);
      for (auto* operandBit : operandBits) {
        if (operandBit == const0) {
          bits.push_back(const1);
          continue;
        }
        if (operandBit == const1) {
          bits.push_back(const0);
          continue;
        }
        auto* notBit = createNotBitGate(design, operandBit, unarySourceRange);
        if (!notBit) {
          return false; // LCOV_EXCL_LINE
        }
        bits.push_back(notBit);
      }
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
        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        if (factor == 0) {
          bits.assign(targetWidth, const0); // LCOV_EXCL_LINE
          return true; // LCOV_EXCL_LINE
        }
        std::vector<SNLBitNet*> scaledBits;
        if (!resolveExpressionBits(design, *scaledExpr, targetWidth, scaledBits) ||
            scaledBits.size() != targetWidth) {
          return false; // LCOV_EXCL_LINE
        }

        if (factor == 1) {
          bits = std::move(scaledBits);
          return true;
        }

        bits.assign(targetWidth, const0);
        bool hasAccumulated = false;
        const auto sourceRange = getSourceRange(*stripped);
        for (size_t shiftAmount = 0;
             factor && shiftAmount < targetWidth;
             ++shiftAmount, factor >>= 1) {
          if (!(factor & 1ULL)) {
            continue;
          }

          std::vector<SNLBitNet*> partialBits(targetWidth, const0);
          for (size_t bit = shiftAmount; bit < targetWidth; ++bit) {
            partialBits[bit] = scaledBits[bit - shiftAmount];
          }

          if (!hasAccumulated) {
            bits = std::move(partialBits);
            hasAccumulated = true;
            continue;
          }

          std::vector<SNLBitNet*> sumBits;
          if (!addBitVectors(design, bits, partialBits, sumBits, sourceRange)) {
            return false; // LCOV_EXCL_LINE
          }
          bits = std::move(sumBits);
        }
        return true;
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
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
          binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft) {
        ok = createLogicalLeftShiftAssign(
          design,
          shiftNet,
          binaryExpr.left(),
          binaryExpr.right(),
          getSourceRange(*stripped));
      } else if (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight) {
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
      bits.clear();
      bits.reserve(targetWidth);
      auto binarySourceRange = getSourceRange(*stripped);
      for (size_t bitIndex = 0; bitIndex < targetWidth; ++bitIndex) {
        auto* outBit = getSingleBitNet(createBinaryGate(
          design,
          *gateType,
          leftBits[bitIndex],
          rightBits[bitIndex],
          nullptr,
          binarySourceRange));
        if (!outBit) {
          return false; // LCOV_EXCL_LINE
        }
        bits.push_back(outBit);
      }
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
    for (auto it = operands.rbegin(); it != operands.rend(); ++it) {
      auto* operand = *it;
      if (!operand) {
        return false; // LCOV_EXCL_LINE
      }
      const auto* strippedOperand = stripConversions(*operand);
      size_t operandWidthBits = 0;
      if (auto operandWidth = getIntegralExpressionBitWidth(*operand)) {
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
      if (!resolveExpressionBits(design, *operand, operandWidthBits, operandBits)) {
        return false;
      }
      bits.insert(bits.end(), operandBits.begin(), operandBits.end());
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

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    const auto* valueExpr = stripConversions(elementExpr.value());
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
      const auto* valueExpr = stripConversions(rangeExpr.value());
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
    auto valueWidth = getRepresentableExpressionBitWidth(memberExpr.value());
    const slang::ast::FieldSymbol* field = nullptr;
    if (memberExpr.member.kind == SymbolKind::Field) {
      field = &memberExpr.member.as<slang::ast::FieldSymbol>();
    }
    if (memberWidth && valueWidth && field) {
      std::vector<SNLBitNet*> valueBits;
      if (resolveExpressionBits(design, memberExpr.value(), *valueWidth, valueBits)) {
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
  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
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

      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
      bits.clear();
      bits.reserve(targetWidth);
      for (auto* operandBit : operandBits) {
        if (operandBit == const0) {
          bits.push_back(const1);
          continue;
        }
        if (operandBit == const1) {
          bits.push_back(const0);
          continue;
        }
        auto* notBit = createNotBitGate(design, operandBit, sourceRange);
        if (!notBit) {
          // LCOV_EXCL_START
          std::ostringstream reason;
          reason << "failed to create NOT gate for bitwise-not operand at bit "
                 << bits.size();
          setFailureReason(reason.str());
          return false;
        } // LCOV_EXCL_LINE
        // LCOV_EXCL_STOP
        bits.push_back(notBit);
      }
      return true;
    }
  }

  if (!resolveExpressionBits(design, *stripped, targetWidth, bits)) {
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

  for (size_t bitIndex = 0; bitIndex < bitWidth; ++bitIndex) {
    std::vector<SNLNet*> inputs;
    inputs.reserve(operandBitsByOperand.size());
    for (const auto& operandBits : operandBitsByOperand) {
      inputs.push_back(operandBits[bitIndex]);
    }
    SNLNet* gateOut = lhsBits[bitIndex];
    if (!createGateInstance(
          design,
          gateType,
          inputs,
          gateOut,
          sourceRange) ||
        !gateOut) {
      // LCOV_EXCL_START
      std::ostringstream reason;
      reason << "failed to create gate '" << gateType.getString() << "' at bit "
             << bitIndex << " with " << inputs.size() << " inputs";
      setFailureReason(reason.str());
      return false;
    } // LCOV_EXCL_LINE
    // LCOV_EXCL_STOP
  }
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
  auto* model = NLDB0::getOrCreateAddSub(leftBits.size(), subtract);
  auto* instance = SNLInstance::create(design, model);
  annotateSourceInfo(instance, sourceRange);
  connectInstanceTermBits(instance, NLDB0::getAddSubInputA(model), leftBits);
  connectInstanceTermBits(instance, NLDB0::getAddSubInputB(model), rightBits);
  connectInstanceTermBits(instance, NLDB0::getAddSubOutput(model), outputBits);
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
  const auto width = leftBits.size();
  auto* output = width == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(width - 1), 0);
  annotateSourceInfo(output, sourceRange);
  resultBits = collectBits(output);
  return createAddSubInstance(design, leftBits, rightBits, resultBits, subtract, sourceRange);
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

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  const auto isZero = [&](const std::vector<SNLBitNet*>& operand) {
    return std::all_of(operand.begin(), operand.end(),
      [&](auto* bit) { return bit == const0; });
  };
  if (isZero(leftBits) || isZero(rightBits)) {
    productBits.assign(leftBits.size(), const0);
    return true;
  }
  const auto width = leftBits.size();
  auto* model = NLDB0::getOrCreateMultiply(width);
  auto* output = width == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(width - 1), 0);
  annotateSourceInfo(output, sourceRange);
  auto* instance = SNLInstance::create(design, model);
  annotateSourceInfo(instance, sourceRange);
  connectInstanceTermBits(instance, NLDB0::getMultiplyInputA(model), leftBits);
  connectInstanceTermBits(instance, NLDB0::getMultiplyInputB(model), rightBits);
  productBits = collectBits(output);
  connectInstanceTermBits(instance, NLDB0::getMultiplyOutput(model), productBits);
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
  return isInequalityBinaryOp(op)
    ? createInequalityAssign(design, lhsNet, leftExpr, rightExpr, sourceRange, wildcardRhs)
    : createEqualityAssign(design, lhsNet, leftExpr, rightExpr, sourceRange, wildcardRhs);
}

bool SNLSVConstructorImpl::createEqualityAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  bool wildcardRhs) {
  auto* lhsBit = getSingleBitNet(lhsNet);
  if (!lhsBit) {
    return false;
  }

  auto leftWidth = getIntegralExpressionBitWidth(leftExpr);
  auto rightWidth = getIntegralExpressionBitWidth(rightExpr);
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
    if (getActiveForLoopConstantFromSourceRange(sourceRange)) {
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
    auto exprWidth = getIntegralExpressionBitWidth(expr);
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
      createAssignInstance(design, const0, lhsBit, sourceRange);
      return true;
    }
    if (bitEqualsNet != const1) {
      bitEquals.push_back(bitEqualsNet);
    }
  }

  if (bitEquals.empty()) {
    createAssignInstance(design, const1, lhsBit, sourceRange);
    return true;
  }
  if (bitEquals.size() == 1) {
    createAssignInstance(design, bitEquals.front(), lhsBit, sourceRange);
    return true;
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
  createAssignInstance(design, equalityBit, lhsBit, sourceRange);
  return true;
}

bool SNLSVConstructorImpl::createInequalityAssign(
  SNLDesign* design,
  SNLNet* lhsNet,
  const Expression& leftExpr,
  const Expression& rightExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  bool wildcardRhs) {
  auto* lhsBit = getSingleBitNet(lhsNet);
  if (!lhsBit) {
    return false;
  }

  auto* eqBit = SNLScalarNet::create(design);
  annotateSourceInfo(eqBit, sourceRange);
  if (!createEqualityAssign(design, eqBit, leftExpr, rightExpr, sourceRange, wildcardRhs)) {
    return false;
  }
  if (!createUnaryGate(
        design,
        NLDB0::GateType(NLDB0::GateType::Not),
        eqBit,
        lhsBit,
        sourceRange)) {
    return false; // LCOV_EXCL_LINE
  }
  return true;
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

  auto leftWidth = getIntegralExpressionBitWidth(leftExpr);
  auto rightWidth = getIntegralExpressionBitWidth(rightExpr);
  if (!leftWidth || !rightWidth) {
    return false;
  }
  const auto compareWidth = std::max(*leftWidth, *rightWidth);
  if (!compareWidth) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> leftBits;
  std::vector<SNLBitNet*> rightBits;
  if (!resolveExpressionBits(design, leftExpr, compareWidth, leftBits) ||
      !resolveExpressionBits(design, rightExpr, compareWidth, rightBits) ||
      leftBits.size() != compareWidth ||
      rightBits.size() != compareWidth) {
    return false;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto makeNot = [&](SNLBitNet* inBit) -> SNLBitNet* {
    if (!inBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (inBit == const0) {
      return const1;
    }
    if (inBit == const1) {
      return const0;
    }
    return getSingleBitNet(createUnaryGate(
      design, NLDB0::GateType(NLDB0::GateType::Not), inBit, nullptr, sourceRange));
  };

  auto makeAnd = [&](SNLBitNet* leftBit, SNLBitNet* rightBit) -> SNLBitNet* {
    if (!leftBit || !rightBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (leftBit == const0 || rightBit == const0) {
      return const0;
    }
    if (leftBit == const1) {
      return rightBit;
    }
    if (rightBit == const1) {
      return leftBit;
    }
    if (leftBit == rightBit) {
      return leftBit; // LCOV_EXCL_LINE
    }
    return getSingleBitNet(createBinaryGate(
      design, NLDB0::GateType(NLDB0::GateType::And),
      leftBit, rightBit, nullptr, sourceRange));
  };

  auto makeOr = [&](SNLBitNet* leftBit, SNLBitNet* rightBit) -> SNLBitNet* {
    if (!leftBit || !rightBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (leftBit == const1 || rightBit == const1) {
      return const1;
    }
    if (leftBit == const0) {
      return rightBit;
    }
    if (rightBit == const0) {
      return leftBit;
    }
    if (leftBit == rightBit) {
      return leftBit; // LCOV_EXCL_LINE
    }
    return getSingleBitNet(createBinaryGate(
      design, NLDB0::GateType(NLDB0::GateType::Or),
      leftBit, rightBit, nullptr, sourceRange));
  };

  auto makeXnor = [&](SNLBitNet* leftBit, SNLBitNet* rightBit) -> SNLBitNet* {
    if (!leftBit || !rightBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (leftBit == rightBit) {
      return const1;
    }
    if (leftBit == const0) {
      return makeNot(rightBit);
    }
    if (rightBit == const0) {
      return makeNot(leftBit);
    }
    if (leftBit == const1) {
      return rightBit; // LCOV_EXCL_LINE
    }
    if (rightBit == const1) {
      return leftBit;
    }
    return getSingleBitNet(createBinaryGate(
      design, NLDB0::GateType(NLDB0::GateType::Xnor),
      leftBit, rightBit, nullptr, sourceRange));
  };

  const bool needsGreater = op == slang::ast::BinaryOperator::GreaterThan ||
                            op == slang::ast::BinaryOperator::GreaterThanEqual;
  SNLBitNet* eqBit = const1;
  SNLBitNet* gtBit = const0;
  SNLBitNet* ltBit = const0;
  for (size_t bitIndex = compareWidth; bitIndex-- > 0;) {
    auto* leftBit = leftBits[bitIndex];
    auto* rightBit = rightBits[bitIndex];
    auto* negatedBit = makeNot(needsGreater ? rightBit : leftBit);
    auto* orderedBit = makeAnd(needsGreater ? leftBit : rightBit, negatedBit);
    if (!negatedBit || !orderedBit) {
      return false; // LCOV_EXCL_LINE
    }
    auto* eqAndOrdered = makeAnd(eqBit, orderedBit);
    if (!eqAndOrdered) {
      return false; // LCOV_EXCL_LINE
    }
    auto*& orderedResult = needsGreater ? gtBit : ltBit;
    orderedResult = makeOr(orderedResult, eqAndOrdered);
    auto* bitEq = makeXnor(leftBit, rightBit);
    if (!gtBit || !ltBit || !bitEq) {
      return false; // LCOV_EXCL_LINE
    }
    eqBit = makeAnd(eqBit, bitEq);
    if (!eqBit) {
      return false; // LCOV_EXCL_LINE
    }
  }

  const auto& leftType = leftExpr.type->getCanonicalType();
  const auto& rightType = rightExpr.type->getCanonicalType();
  const bool signedCompare =
    leftType.isIntegral() && rightType.isIntegral() &&
    leftType.isSigned() && rightType.isSigned();
  if (signedCompare) {
    auto* signLeft = leftBits.back();
    auto* signRight = rightBits.back();
    auto* sameSign = makeXnor(signLeft, signRight);
    auto* differentSign = makeNot(sameSign);
    auto* nonNegativeSign = makeNot(needsGreater ? signLeft : signRight);
    if (!sameSign || !differentSign || !nonNegativeSign) {
      return false; // LCOV_EXCL_LINE
    }
    auto* signOrdered = makeAnd(nonNegativeSign, needsGreater ? signRight : signLeft);
    auto* ifSameSign = makeAnd(sameSign, needsGreater ? gtBit : ltBit);
    auto* ifDifferentSign = makeAnd(differentSign, signOrdered);
    if (!signOrdered || !ifSameSign || !ifDifferentSign) {
      return false; // LCOV_EXCL_LINE
    }
    (needsGreater ? gtBit : ltBit) = makeOr(ifSameSign, ifDifferentSign);
    if (!gtBit || !ltBit) {
      return false; // LCOV_EXCL_LINE
    }
  }

  SNLBitNet* relationBit = nullptr;
  switch (op) {
    case slang::ast::BinaryOperator::LessThan:
      relationBit = ltBit;
      break;
    case slang::ast::BinaryOperator::LessThanEqual:
      relationBit = makeOr(ltBit, eqBit);
      break;
    case slang::ast::BinaryOperator::GreaterThan:
      relationBit = gtBit;
      break;
    case slang::ast::BinaryOperator::GreaterThanEqual:
      relationBit = makeOr(gtBit, eqBit);
      break;
    // LCOV_EXCL_START
    default:
      return false;
    // LCOV_EXCL_STOP
  }
  if (!relationBit) {
    return false; // LCOV_EXCL_LINE
  }

  createAssignInstance(design, relationBit, lhsBit, sourceRange);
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
  if (lhsBits.empty()) {
    return false; // LCOV_EXCL_LINE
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
    return false; // LCOV_EXCL_LINE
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
      auto* srcBit = constZero;
      if (shiftAmount <= bitIndex) {
        const auto srcIndex = bitIndex - static_cast<size_t>(shiftAmount);
        srcBit = valueBits[srcIndex];
      }
      createAssignInstance(design, srcBit, lhsBits[bitIndex], sourceRange);
    }
    return true;
  }

  auto shiftWidth = getIntegralExpressionBitWidth(shiftAmountExpr);
  if (!shiftWidth || !*shiftWidth) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> shiftBits;
  if (!resolveShiftAmountBits(design, shiftAmountExpr, *shiftWidth, shiftBits)) {
    return false;
  }

  return createShiftInstance(design, valueBits, shiftBits, lhsBits,
    false, false, sourceRange);
}
}  // namespace naja::NL::svconstructor
