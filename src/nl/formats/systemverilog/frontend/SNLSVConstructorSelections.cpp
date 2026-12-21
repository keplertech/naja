// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

namespace {

int64_t packedSelectionIndexAdjustment(
  const slang::ConstantRange& range, size_t sliceElements, bool indexedDown) {
  const bool ascending = range.left < range.right;
  const auto span = static_cast<int64_t>(sliceElements - 1);
  return int64_t(range.right) + (indexedDown && !ascending ? span : 0) -
    (!indexedDown && ascending ? span : 0);
}

std::optional<int64_t> getResolvedConstantSelectionIndex(
  const std::vector<SNLBitNet*>& bits, bool isSigned) {
  // An index this far from zero cannot overlap a range with 32-bit bounds,
  // even after accounting for the width of an indexed part-select.
  constexpr int64_t limit = int64_t{1} << 33;
  const auto* signBit = bits.back();
  int64_t index = isSigned && signBit && signBit->isConstant1() ? -1 : 0;
  for (auto bit = bits.rbegin(); bit != bits.rend(); ++bit) {
    if (!*bit || (!(*bit)->isConstant0() && !(*bit)->isConstant1())) {
      return std::nullopt;
    }
    index = std::clamp(2 * index + (*bit)->isConstant1(), -limit, limit);
  }
  return index;
}

} // namespace

bool SNLSVConstructorImpl::resolveFixedUnpackedArraySelectionBits(
  SNLDesign* design,
  const Expression& expr,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();

  const auto* stripped = stripConversions(expr);
  if (!stripped ||
      (stripped->kind != slang::ast::ExpressionKind::ElementSelect &&
       stripped->kind != slang::ast::ExpressionKind::RangeSelect)) {
    return false;
  }

  const Expression* baseExpr = getSelectionBaseExpression(*stripped);
  if (!baseExpr) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& baseType = baseExpr->type->getCanonicalType();
  if (!baseType.isUnpackedArray() || !baseType.hasFixedRange()) {
    return false; // LCOV_EXCL_LINE
  }

  auto* baseNet = resolveExpressionNet(design, *baseExpr);
  if (!baseNet) {
    return false; // LCOV_EXCL_LINE
  }
  auto baseBits = collectBits(baseNet);
  if (baseBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  const auto arrayWidth = static_cast<size_t>(baseType.getFixedRange().width());
  if (!arrayWidth || baseBits.size() % arrayWidth != 0) {
    return false; // LCOV_EXCL_LINE
  }
  const auto elementWidth = baseBits.size() / arrayWidth;
  if (!elementWidth) {
    return false; // LCOV_EXCL_LINE
  }

  const auto appendElementBits = [&](int32_t selectedIndex) {
    const auto translated = baseType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(arrayWidth)) {
      return false;
    }
    const auto offset = static_cast<size_t>(translated) * elementWidth;
    if (offset + elementWidth > baseBits.size()) {
      return false; // LCOV_EXCL_LINE
    }
    bits.insert(
      bits.end(),
      baseBits.begin() + static_cast<std::ptrdiff_t>(offset),
      baseBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
    return true;
  };

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    int32_t selectedIndex = 0;
    if (!getConstantInt32(elementExpr.selector(), selectedIndex)) {
      return false; // LCOV_EXCL_LINE
    }
    return appendElementBits(selectedIndex);
  }

  const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
  switch (rangeExpr.getSelectionKind()) {
    case slang::ast::RangeSelectionKind::Simple: {
      int32_t left = 0;
      int32_t right = 0;
      if (!getConstantInt32(rangeExpr.left(), left) ||
          !getConstantInt32(rangeExpr.right(), right)) {
        return false; // LCOV_EXCL_LINE
      }
      int32_t index = right;
      const int32_t end = left;
      const int32_t step = index <= end ? 1 : -1;
      while (index != end + step) {
        if (!appendElementBits(index)) {
          bits.clear();
          return false; // LCOV_EXCL_LINE
        }
        index += step;
      }
      return !bits.empty(); // LCOV_EXCL_LINE
    }
    case slang::ast::RangeSelectionKind::IndexedUp:
    case slang::ast::RangeSelectionKind::IndexedDown: {
      // LCOV_EXCL_START
      // Defensive indexed-range fallback for fixed unpacked selections.
      // Current parser-backed LHS lowering resolves the exercised forms via
      // representable-width/bit-resolution paths before this branch.
      int32_t startIndex = 0;
      int32_t sliceWidth = 0;
      if (!getConstantInt32(rangeExpr.left(), startIndex) ||
          !getConstantInt32(rangeExpr.right(), sliceWidth) ||
          sliceWidth <= 0) {
        return false;
      }
      std::vector<int32_t> elementIndices;
      if (!collectIndexedRangeElementIndices(
            startIndex,
            sliceWidth,
            rangeExpr.getSelectionKind() ==
              slang::ast::RangeSelectionKind::IndexedDown,
            elementIndices)) {
        bits.clear();
        return false;
      }
      for (int32_t elemIndex : elementIndices) {
        if (!appendElementBits(elemIndex)) {
          bits.clear();
          return false;
        }
      }
      return !bits.empty();
      // LCOV_EXCL_STOP
    } // LCOV_EXCL_LINE
  }

  return false; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::resolveAssignmentLHSBits(
  SNLDesign* design,
  const Expression& lhsExpr,
  std::vector<SNLBitNet*>& lhsBits,
  std::string* failureReason,
  bool allowConcatenation) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  lhsBits.clear();
  if (auto* lhsNet = resolveExpressionNet(design, lhsExpr)) {
    lhsBits = collectBits(lhsNet);
    if (!lhsBits.empty()) {
      return true;
    }
  }

  const auto* strippedLHS = stripConversions(lhsExpr);
  const bool lhsIsSupportedSlice =
    strippedLHS &&
    (strippedLHS->kind == slang::ast::ExpressionKind::ElementSelect ||
     strippedLHS->kind == slang::ast::ExpressionKind::RangeSelect ||
     strippedLHS->kind == slang::ast::ExpressionKind::MemberAccess ||
     (allowConcatenation &&
      strippedLHS->kind == slang::ast::ExpressionKind::Concatenation));
  if (!lhsIsSupportedSlice) {
    std::ostringstream reason;
    reason << "unsupported always_comb assignment LHS: "
           << describeExpression(lhsExpr);
    setFailureReason(reason.str());
    return false;
  }

  auto lhsWidth = getRepresentableExpressionBitWidth(lhsExpr);
    if ((!lhsWidth || !*lhsWidth) &&
      // Current parser-backed direct multi-assignment flows reject non-integral unpacked
      // selections before they reach this late success fallback.
      // LCOV_EXCL_START
      resolveFixedUnpackedArraySelectionBits(design, lhsExpr, lhsBits) &&
      !lhsBits.empty()) {
      // LCOV_EXCL_STOP
    return true; // LCOV_EXCL_LINE
  }
  if (!lhsWidth || !*lhsWidth) {
    // LCOV_EXCL_START
    // Defensive diagnostic for fixed-unpacked fallback shapes that are
    // filtered out earlier in current parser-backed flows.
    std::ostringstream reason;
    reason << "unable to resolve always_comb assignment LHS width for "
           << describeExpression(lhsExpr);
    setFailureReason(reason.str());
    return false; // LCOV_EXCL_LINE
    // LCOV_EXCL_STOP
  }

  const auto lhsWidthBits = static_cast<size_t>(*lhsWidth);
  if (resolveStaticSelectableExpressionBits(design, lhsExpr, lhsBits) &&
      lhsBits.size() == lhsWidthBits &&
      !lhsBits.empty()) {
    return true;
  }
  if (!resolveExpressionBits(design, lhsExpr, lhsWidthBits, lhsBits) ||
      lhsBits.size() != lhsWidthBits ||
      lhsBits.empty()) {
    std::ostringstream reason;
    reason << "failed to resolve always_comb assignment LHS bits for "
           << describeExpression(lhsExpr)
           << " (target_width=" << lhsWidthBits << ")";
    setFailureReason(reason.str());
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::resolveAssignmentLHSBitsOrFormatFailure(
  SNLDesign* design,
  const Expression& lhsExpr,
  SNLNet* lhsNet,
  std::vector<SNLBitNet*>& lhsBits,
  std::string& failureReason,
  bool allowConcatenation) {
  // Final storage destinations must be physical bits, never read muxes.
  if (hasDynamicLHSSelection(lhsExpr)) {
    // LCOV_EXCL_START
    // Parser-backed sequential paths route dynamic selections through
    // storage-base replay before resolving destinations. Keep this guard
    // defensively against a future caller passing a selected read here.
    failureReason = "dynamic assignment LHS requires storage-base replay";
    return false;
    // LCOV_EXCL_STOP
  }
  if (!resolveAssignmentLHSBits(
        design,
        lhsExpr,
        lhsBits,
        &failureReason,
        allowConcatenation) ||
      lhsBits.empty()) {
    failureReason = formatAssignmentLHSResolutionFailureReason(
      lhsNet != nullptr,
      describeLHSForDiagnostics(lhsExpr),
      failureReason);
    return false;
  }
  return true;
}

SNLNet* SNLSVConstructorImpl::resolveAssignmentBaseNet(
  SNLDesign* design,
  const Expression& lhsExpr) {
  if (auto* lhsNet = resolveExpressionNet(design, lhsExpr)) {
    return lhsNet;
  }
  const auto* baseExpr = getSelectionBaseExpression(lhsExpr);
  if (!baseExpr || sameLhs(baseExpr, &lhsExpr)) {
    return nullptr;
  }
  return resolveExpressionNet(design, *baseExpr);
}

SNLBitNet* SNLSVConstructorImpl::resolveCombinationalConditionNet(
  SNLDesign* design,
  const Expression& conditionExpr,
  std::string* failureReason) {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  bool constantBit = false;
  if (getConstantBit(conditionExpr, constantBit)) {
    return static_cast<SNLBitNet*>(getConstNet(design, constantBit));
  }

  const auto* stripped = stripConversions(conditionExpr);
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (stripped) {
    if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
      const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
      if (unaryExpr.op == slang::ast::UnaryOperator::LogicalNot ||
          (unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot &&
           getIntegralExpressionBitWidth(conditionExpr) == 1)) {
        auto* operandBit =
          resolveCombinationalConditionNet(design, unaryExpr.operand(), failureReason);
        if (!operandBit) {
          return nullptr;
        }
        if (operandBit == const0) {
          return const1;
        }
        if (operandBit == const1) {
          return const0;
        }
        auto unarySourceRange = getSourceRange(*stripped);
        auto* outBit = createNotBitGate(design, operandBit, unarySourceRange);
        if (!outBit) {
          return nullptr; // LCOV_EXCL_LINE
        }
        return outBit;
      }
    } else if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd ||
          binaryExpr.op == slang::ast::BinaryOperator::LogicalOr) {
        auto* lhsBit =
          resolveCombinationalConditionNet(design, binaryExpr.left(), failureReason);
        if (!lhsBit) {
          return nullptr;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd && lhsBit == const0) {
          return const0;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr && lhsBit == const1) {
          return const1;
        }

        auto* rhsBit =
          resolveCombinationalConditionNet(design, binaryExpr.right(), failureReason);
        if (!rhsBit) {
          return nullptr;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd) {
          if (rhsBit == const0) {
            return const0;
          }
          if (lhsBit == const1) {
            return rhsBit;
          }
          if (rhsBit == const1 || lhsBit == rhsBit) {
            return lhsBit;
          }
        } else {
          if (rhsBit == const1) {
            return const1;
          }
          if (lhsBit == const0) {
            return rhsBit;
          }
          if (rhsBit == const0 || lhsBit == rhsBit) {
            return lhsBit;
          }
        }

        auto binarySourceRange = getSourceRange(*stripped);
        auto* outBit = SNLScalarNet::create(design);
        annotateSourceInfo(outBit, binarySourceRange);
        auto gateType = binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd
          ? NLDB0::GateType(NLDB0::GateType::And)
          : NLDB0::GateType(NLDB0::GateType::Or);
        return getSingleBitNet(createBinaryGate(
          design,
          gateType,
          lhsBit,
          rhsBit,
          outBit,
          binarySourceRange));
      }
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalImplication ||
          binaryExpr.op == slang::ast::BinaryOperator::LogicalEquivalence) {
        auto* lhsBit =
          resolveCombinationalConditionNet(design, binaryExpr.left(), failureReason);
        auto* rhsBit =
          resolveCombinationalConditionNet(design, binaryExpr.right(), failureReason);
        if (!lhsBit || !rhsBit) {
          return nullptr;
        }
        return createLogicalBinaryBit(
          design,
          binaryExpr.op,
          lhsBit,
          rhsBit,
          getSourceRange(*stripped));
      }
      if (isEqualityBinaryOp(binaryExpr.op) ||
          isInequalityBinaryOp(binaryExpr.op) ||
          isRelationalBinaryOp(binaryExpr.op)) {
        auto binarySourceRange = getSourceRange(*stripped);
        auto* outBit = SNLScalarNet::create(design);
        annotateSourceInfo(outBit, binarySourceRange);
        if (isRelationalBinaryOp(binaryExpr.op)) {
          if (!createRelationalAssign(
                design,
                outBit,
                binaryExpr.left(),
                binaryExpr.right(),
                binaryExpr.op,
                binarySourceRange)) {
            return nullptr; // LCOV_EXCL_LINE
          }
          return outBit;
        }
        const bool ok = createComparisonAssign(
          design,
          outBit,
          binaryExpr.left(),
          binaryExpr.right(),
          binaryExpr.op,
          binarySourceRange);
        return ok ? outBit : nullptr;
      }
    }
  }

  const auto width = getIntegralExpressionBitWidth(conditionExpr);
  std::vector<SNLBitNet*> conditionBits;
  if (!width || !*width ||
      !resolveExpressionBits(design, conditionExpr, *width, conditionBits) ||
      conditionBits.size() != *width) {
    std::ostringstream reason;
    reason << "unable to resolve always_comb condition bit for "
           << describeExpression(conditionExpr);
    setFailureReason(reason.str());
    return nullptr;
  }
  return reduceBitsToTruthBit(design, conditionBits, getSourceRange(conditionExpr));
}

SNLBitNet* SNLSVConstructorImpl::buildCaseItemMatchBit(
  SNLDesign* design,
  const Expression& caseExpr,
  const slang::ast::CaseStatement& caseStmt,
  const slang::ast::CaseStatement::ItemGroup& item,
  std::string& failureReason) {
  auto caseSourceRange = getSourceRange(caseStmt);
  const bool insideCase =
    caseStmt.condition == slang::ast::CaseStatementCondition::Inside;
  const bool wildcardCase =
    caseStmt.condition == slang::ast::CaseStatementCondition::WildcardJustZ ||
    caseStmt.condition == slang::ast::CaseStatementCondition::WildcardXOrZ;
  if (!insideCase &&
      !wildcardCase &&
      !shouldSuppressCaseComparison2StateWarning(caseStmt)) {
    reportCaseComparison2StateWarning(
      slang::ast::BinaryOperator::CaseEquality,
      caseSourceRange);
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  SNLBitNet* itemMatchBit = const0;
  for (const auto* itemExpr : item.expressions) {
    if (!itemExpr) {
      // LCOV_EXCL_START
      failureReason = "unsupported null always_comb case item expression";
      return nullptr;
      // LCOV_EXCL_STOP
    }

    SNLBitNet* exprMatchBit = nullptr;
    if (insideCase) {
      if (!buildCaseInsideMatchBit(
            design,
            caseExpr,
            *itemExpr,
            exprMatchBit,
            caseSourceRange) ||
          !exprMatchBit) {
        failureReason = formatDescribedFailure(
          "unable to resolve always_comb case inside item match for ",
          describeExpression(*itemExpr));
        return nullptr;
      }
    } else if (!wildcardCase) {
      exprMatchBit = SNLScalarNet::create(design);
      annotateSourceInfo(exprMatchBit, caseSourceRange);
      if (!createEqualityAssign(
            design,
            exprMatchBit,
            caseExpr,
            *itemExpr,
            caseSourceRange)) {
        failureReason = formatDescribedFailure(
          "unable to resolve always_comb case item match for ",
          describeExpression(*itemExpr));
        return nullptr;
      }
      // Equality emits an explicit connection even for a constant result.
      // Preserve that result as a constant selector so replay can skip
      // unreachable case bodies instead of lowering every branch.
      SNLInstTerm* driver = nullptr;
      for (auto* term : exprMatchBit->getInstTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Output) {
          if (driver) { driver = nullptr; break; }
          driver = term;
        }
      }
      if (driver && NLDB0::isAssign(driver->getInstance()->getModel())) {
        auto* input = driver->getInstance()->getInstTerm(NLDB0::getAssignInput())->getNet();
        if (input == const0 || input == const1) exprMatchBit = input;
      }
    } else {
      auto leftWidth = getIntegralExpressionBitWidth(caseExpr);
      auto rightWidth = getIntegralExpressionBitWidth(*itemExpr);
      if (!leftWidth || !rightWidth) {
        // LCOV_EXCL_START
        // Wildcard case lowering is only reached for semantically integral
        // casez/casex expressions and item spellings. Non-integral forms
        // are rejected by Slang before constructor lowering starts.
        failureReason = formatDescribedFailure(
          "unable to determine always_comb wildcard case item width for ",
          describeExpression(*itemExpr));
        return nullptr;
        // LCOV_EXCL_STOP
      }

      const auto compareWidth = std::max(*leftWidth, *rightWidth);
      std::vector<SNLBitNet*> caseBits;
      if (!resolveExpressionBits(design, caseExpr, compareWidth, caseBits) ||
          caseBits.size() != compareWidth) {
        failureReason = formatDescribedFailure(
          "unable to resolve always_comb case expression bits for ",
          describeExpression(caseExpr));
        return nullptr;
      }

      const auto* strippedItemExpr = stripConversions(*itemExpr);
      if (!strippedItemExpr) {
        failureReason = "unable to inspect always_comb wildcard case item"; // LCOV_EXCL_LINE
        return nullptr;                                                     // LCOV_EXCL_LINE
      }

      const bool bothSigned =
        caseExpr.type->getCanonicalType().isSigned() &&
        itemExpr->type->getCanonicalType().isSigned();
      std::vector<slang::logic_t> itemPatternBits;
      if (!resolveWildcardCaseItemPattern(
            *itemExpr,
            compareWidth,
            bothSigned,
            itemPatternBits) ||
          itemPatternBits.size() != compareWidth) {
        failureReason = formatDescribedFailure(
          "unable to resolve always_comb wildcard case item constant for ",
          describeExpression(*itemExpr));
        return nullptr;
      }

      std::vector<SNLNet*> bitMatches;
      bitMatches.reserve(compareWidth);
      for (size_t bitIndex = 0; bitIndex < compareWidth; ++bitIndex) {
        const auto itemBit = itemPatternBits[bitIndex];
        const bool wildcard =
          caseStmt.condition == slang::ast::CaseStatementCondition::WildcardXOrZ
          ? itemBit.isUnknown() // LCOV_EXCL_LINE
          : exactlyEqual(itemBit, slang::logic_t::z);
        if (wildcard) {
          continue;
        }
        if (itemBit.isUnknown()) {
          failureReason = formatDescribedFailure(
            "unable to resolve always_comb wildcard case item match for ",
            describeExpression(*itemExpr));
          return nullptr;
        }

        auto* matchBit = caseBits[bitIndex];
        if (!static_cast<bool>(itemBit)) {
          if (matchBit == const0) {
            matchBit = const1;
          } else if (matchBit == const1) {
            matchBit = const0;
          } else {
            auto* invertedBit = createNotBitGate(design, matchBit, caseSourceRange);
            if (!invertedBit) {
              return nullptr; // LCOV_EXCL_LINE
            }
            matchBit = invertedBit;
          }
        }
        bitMatches.push_back(matchBit);
      }

      if (bitMatches.empty()) {
        exprMatchBit = const1;
      } else if (bitMatches.size() == 1) {
        exprMatchBit = getSingleBitNet(bitMatches.front());
      } else {
        SNLNet* andBit = SNLScalarNet::create(design);
        annotateSourceInfo(andBit, caseSourceRange);
        if (!createGateInstance(
              design,
              NLDB0::GateType(NLDB0::GateType::And),
              bitMatches,
              andBit,
              caseSourceRange)) {
          return nullptr; // LCOV_EXCL_LINE
        }
        exprMatchBit = getSingleBitNet(andBit);
      }
    }

    if (itemMatchBit == const0) {
      itemMatchBit = exprMatchBit;
      continue;
    }

    auto* orBit = SNLScalarNet::create(design);
    annotateSourceInfo(orBit, caseSourceRange);
    itemMatchBit = getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::Or),
      itemMatchBit,
      exprMatchBit,
      orBit,
      caseSourceRange));
    if (!itemMatchBit) {
      // LCOV_EXCL_START
      failureReason = "failed to build always_comb case item match";
      return nullptr;
      // LCOV_EXCL_STOP
    }
  }
  return itemMatchBit;
}

bool SNLSVConstructorImpl::resolveWildcardCaseItemPattern(
  const Expression& expr,
  size_t targetWidth,
  bool signExtend,
  std::vector<slang::logic_t>& bits) const {
  bits.clear();
  if (!targetWidth) {
    return false; // LCOV_EXCL_LINE
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  auto appendIntegerBits = [&](const slang::SVInt& value) {
    const auto integerWidth = static_cast<size_t>(value.getBitWidth());
    bits.reserve(std::min(targetWidth, integerWidth));
    for (size_t i = 0; i < std::min(targetWidth, integerWidth); ++i) {
      bits.push_back(value[static_cast<int32_t>(i)]);
    }
    const auto fillBit =
      signExtend && integerWidth
        ? value[static_cast<int32_t>(integerWidth - 1)]
        : slang::logic_t(0);
    resizeLogicBitsToWidth(bits, targetWidth, fillBit);
    return true;
  };

  if (stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto value =
      stripped->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    bits.assign(targetWidth, value);
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::IntegerLiteral) {
    return appendIntegerBits(
      stripped->as<slang::ast::IntegerLiteral>().getValue());
  }

  const slang::ConstantValue* constant = stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if ((!constant || !constant->isInteger()) && evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && evaluatedConstant.isInteger()) {
      constant = &evaluatedConstant;
    }
  }
  slang::ConstantValue convertedConstant;
  convertConstantToIntegerIfNeeded(constant, convertedConstant);
  if (constant && constant->isInteger()) {
    return appendIntegerBits(constant->integer());
  }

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
    if (!resolveWildcardPatternWidthFallback(
          getIntegralExpressionBitWidth(replicationExpr.concat()),
          replicationExpr.concat().type->getCanonicalType().isIntegral(),
          replicationExpr.concat().type->getCanonicalType().getBitWidth(),
          concatWidth)) {
      return false;
    }

    if (concatWidth && repeatCount > (std::numeric_limits<size_t>::max() / concatWidth)) {
      return false; // LCOV_EXCL_LINE
    }

    std::vector<slang::logic_t> concatBits;
    if (!resolveWildcardCaseItemPattern(
          replicationExpr.concat(),
          concatWidth,
          false,
          concatBits) ||
        concatBits.size() != concatWidth) {
      return false;
    }

    bits.reserve(concatWidth * repeatCount);
    for (size_t i = 0; i < repeatCount; ++i) {
      bits.insert(bits.end(), concatBits.begin(), concatBits.end());
    }
    const auto fillBit =
      signExtend && !bits.empty() ? bits.back() : slang::logic_t(0);
    resizeLogicBitsToWidth(bits, targetWidth, fillBit);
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

      size_t operandWidthBits = 0;
      if (auto operandWidth = getIntegralExpressionBitWidth(*operand)) {
        operandWidthBits = *operandWidth;
      } else {
        // LCOV_EXCL_START
        // Retained for alternate wildcard-concat spellings. Current Slang
        // folding removes these zero-repeat / non-direct-width forms
        // before parser-backed tests reach this fallback.
        const auto* strippedOperand = stripConversions(*operand);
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
        // LCOV_EXCL_STOP
      }
      if (!operandWidthBits) {
        continue; // LCOV_EXCL_LINE
      }

      std::vector<slang::logic_t> operandBits;
      // LCOV_EXCL_START
      if (!resolveWildcardCaseItemPattern(
            *operand,
            operandWidthBits,
            false,
            operandBits) ||
          operandBits.size() != operandWidthBits) {
        return false;
      }
      // LCOV_EXCL_STOP
      bits.insert(bits.end(), operandBits.begin(), operandBits.end());
    }

    const auto fillBit =
      signExtend && !bits.empty() ? bits.back() : slang::logic_t(0);
    resizeLogicBitsToWidth(bits, targetWidth, fillBit);
    return true;
  }

  return false;
}

bool SNLSVConstructorImpl::resolveUnknownLiteralBitsAsZero(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  bool& usedUnknownFallback,
  UnknownLiteralKinds* unknownKinds) {
  bits.clear();
  usedUnknownFallback = false;
  if (!targetWidth) {
    return false; // LCOV_EXCL_LINE
  }

  if (resolveExpressionBits(design, expr, targetWidth, bits) && bits.size() == targetWidth) {
    return true;
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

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
      bool argUsedUnknownFallback = false;
      if (!resolveUnknownLiteralBitsAsZero(
            design,
            *args[0],
            *argWidth,
            argBits,
            argUsedUnknownFallback,
            unknownKinds) ||
          argBits.size() != *argWidth ||
          !argUsedUnknownFallback) {
        return false;
      }
      auto* fillBit = const0;
      if (isSignedCast && !argBits.empty()) {
        fillBit = argBits.back();
      }
      bits = std::move(argBits);
      resizeBitsToWidth(bits, targetWidth, fillBit);
      usedUnknownFallback = true;
      return true;
    }
  }

  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    if (binaryExpr.op != slang::ast::BinaryOperator::Add &&
        binaryExpr.op != slang::ast::BinaryOperator::Subtract) {
      return false;
    }

    std::vector<SNLBitNet*> leftBits;
    std::vector<SNLBitNet*> rightBits;
    bool leftUsedUnknownFallback = false;
    bool rightUsedUnknownFallback = false;
    if (!resolveUnknownLiteralBitsAsZero(
          design,
          binaryExpr.left(),
          targetWidth,
          leftBits,
          leftUsedUnknownFallback,
          unknownKinds) ||
        !resolveUnknownLiteralBitsAsZero(
          design,
          binaryExpr.right(),
          targetWidth,
          rightBits,
          rightUsedUnknownFallback,
          unknownKinds) ||
        leftBits.size() != targetWidth ||
        rightBits.size() != targetWidth ||
        (!leftUsedUnknownFallback && !rightUsedUnknownFallback)) {
      return false;
    }

    const auto binarySourceRange = getSourceRange(*stripped);
    const bool resolvedArithmetic =
      binaryExpr.op == slang::ast::BinaryOperator::Add
        ? addBitVectors(design, leftBits, rightBits, bits, binarySourceRange)
        : subtractBitVectors(design, leftBits, rightBits, bits, binarySourceRange);
    if (!resolvedArithmetic || bits.size() != targetWidth) {
      return false; // LCOV_EXCL_LINE
    }
    usedUnknownFallback =
      leftUsedUnknownFallback || rightUsedUnknownFallback;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& conditionalExpr = stripped->as<slang::ast::ConditionalExpression>();
    if (const auto* knownSide = conditionalExpr.knownSide()) {
      return resolveUnknownLiteralBitsAsZero(
        design,
        *knownSide,
        targetWidth,
        bits,
        usedUnknownFallback,
        unknownKinds);
    }
    // Parser-backed unknown-literal fallback reaches ternaries only after
    // pattern conditions have been rejected and known-side folding has been
    // considered earlier.
    // LCOV_EXCL_START
    if (conditionalExpr.conditions.size() != 1 || conditionalExpr.conditions.front().pattern) {
      return false;
    }
    // LCOV_EXCL_STOP
    auto* selectBit = resolveCombinationalConditionNet(
      design,
      *conditionalExpr.conditions.front().expr);
    if (!selectBit) {
      return false;
    }
    if (selectBit == const1) {
      return resolveUnknownLiteralBitsAsZero(
        design,
        conditionalExpr.left(),
        targetWidth,
        bits,
        usedUnknownFallback,
        unknownKinds);
    }
    if (selectBit == const0) {
      return resolveUnknownLiteralBitsAsZero(
        design,
        conditionalExpr.right(),
        targetWidth,
        bits,
        usedUnknownFallback,
        unknownKinds);
    }

    std::vector<SNLBitNet*> leftBits;
    std::vector<SNLBitNet*> rightBits;
    bool leftUsedUnknownFallback = false;
    bool rightUsedUnknownFallback = false;
    if (!resolveUnknownLiteralBitsAsZero(
          design,
          conditionalExpr.left(),
          targetWidth,
          leftBits,
          leftUsedUnknownFallback,
          unknownKinds) ||
        !resolveUnknownLiteralBitsAsZero(
          design,
          conditionalExpr.right(),
          targetWidth,
          rightBits,
          rightUsedUnknownFallback,
          unknownKinds) ||
        leftBits.size() != targetWidth ||
        rightBits.size() != targetWidth ||
        (!leftUsedUnknownFallback && !rightUsedUnknownFallback)) {
      return false;
    }

    usedUnknownFallback = leftUsedUnknownFallback || rightUsedUnknownFallback;
    // LCOV_EXCL_START
    // Current parser-backed ternaries that survive to this fallback either
    // need the mux construction below or fold earlier through knownSide().
    if (leftBits == rightBits) {
      bits = std::move(leftBits);
      return true;
    }
    // LCOV_EXCL_STOP

    auto conditionalSourceRange = getSourceRange(*stripped);
    if (targetWidth > 1) {
      return createMux2Instance(
        design,
        selectBit,
        rightBits,
        leftBits,
        bits,
        conditionalSourceRange);
    }

    bits.clear();
    bits.reserve(targetWidth);
    for (size_t bitIndex = 0; bitIndex < targetWidth; ++bitIndex) {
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

  if (stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto value =
      stripped->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    if (!value.isUnknown()) {
      return false; // LCOV_EXCL_LINE
    }
    if (unknownKinds) {
      unknownKinds->add(value);
    }
    bits.assign(
      targetWidth,
      static_cast<SNLBitNet*>(getConstNet(design, value)));
    usedUnknownFallback = true;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::IntegerLiteral) {
    const auto& literal = stripped->as<slang::ast::IntegerLiteral>();
    const auto& literalValue = literal.getValue();
    if (!literalValue.hasUnknown()) {
      return false; // LCOV_EXCL_LINE
    }
    if (unknownKinds) {
      unknownKinds->add(literalValue);
    }
    const auto integerWidth = static_cast<size_t>(literalValue.getBitWidth());
    bits.reserve(targetWidth);
    for (size_t i = 0; i < targetWidth; ++i) {
      slang::logic_t bit(0);
      if (i < integerWidth) {
        bit = literalValue[static_cast<int32_t>(i)];
      }
      bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, bit)));
    }
    usedUnknownFallback = true;
    return true;
  }

  const slang::ConstantValue* constant = stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if ((!constant || !constant->isInteger()) && evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && evaluatedConstant.isInteger()) {
      constant = &evaluatedConstant;
    }
  }
  slang::ConstantValue convertedConstant;
  convertConstantToIntegerIfNeeded(constant, convertedConstant);
  if (constant && constant->isInteger()) {
    const auto& intValue = constant->integer();
    if (!intValue.hasUnknown()) {
      return false; // LCOV_EXCL_LINE
    }
    if (unknownKinds) {
      unknownKinds->add(intValue);
    }
    const auto integerWidth = static_cast<size_t>(intValue.getBitWidth());
    bits.reserve(targetWidth);
    // Parser-backed unknown integer constants are resolved by the literal,
    // structured-pattern, or constant-expression paths before this generic
    // fallback. Retain the loop for alternate / future AST spellings.
    // LCOV_EXCL_START
    for (size_t i = 0; i < targetWidth; ++i) {
      slang::logic_t bit(0);
      if (i < integerWidth) {
        bit = intValue[static_cast<int32_t>(i)];
      }
      bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, bit)));
    }
    // LCOV_EXCL_STOP
    usedUnknownFallback = true;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::Replication) {
    const auto& replicationExpr = stripped->as<slang::ast::ReplicationExpression>();
    int32_t repeatCountSigned = 0;
    if (!getConstantInt32(replicationExpr.count(), repeatCountSigned) || repeatCountSigned < 0) {
      // LCOV_EXCL_START
      // Slang rejects non-constant / negative replication counts during
      // semantic analysis before this unknown-literal fallback is used.
      return false;
      // LCOV_EXCL_STOP
    }
    const auto repeatCount = static_cast<size_t>(repeatCountSigned);

    size_t concatWidth = 0;
    if (auto concatExprWidth = getIntegralExpressionBitWidth(replicationExpr.concat())) {
      concatWidth = *concatExprWidth;
    } else {
      // LCOV_EXCL_START
      // Current parser-backed wildcard/unknown replication cases that
      // reach this fallback already carry an integral concat width.
      // Non-integral or negative-width concat forms are rejected earlier.
      const auto& concatCanonical = replicationExpr.concat().type->getCanonicalType();
      if (!concatCanonical.isIntegral()) {
        return false;
      }
      const auto bitWidth = concatCanonical.getBitWidth();
      if (bitWidth < 0) {
        return false;
      }
      concatWidth = static_cast<size_t>(bitWidth);
      // LCOV_EXCL_STOP
    }

    if (concatWidth && repeatCount > (std::numeric_limits<size_t>::max() / concatWidth)) {
      return false; // LCOV_EXCL_LINE
    }

    std::vector<SNLBitNet*> concatBits;
    bool concatUsedUnknownFallback = false;
    if (!resolveUnknownLiteralBitsAsZero(
          design,
          replicationExpr.concat(),
          concatWidth,
          concatBits,
          concatUsedUnknownFallback,
          unknownKinds) ||
        concatBits.size() != concatWidth || !concatUsedUnknownFallback) {
      return false;
    }

    bits.clear();
    bits.reserve(concatWidth * repeatCount);
    for (size_t i = 0; i < repeatCount; ++i) {
      bits.insert(bits.end(), concatBits.begin(), concatBits.end());
    }
    resizeBitsToWidth(bits, targetWidth, const0);
    usedUnknownFallback = true;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& concatExpr = stripped->as<slang::ast::ConcatenationExpression>();
    auto operands = concatExpr.operands();
    if (operands.empty()) {
      return false; // LCOV_EXCL_LINE
    }

    bool sawUnknownFallback = false;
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
        if (strippedOperand &&
            strippedOperand->kind == slang::ast::ExpressionKind::Replication) {
          // Current parser-backed wildcard / unknown-literal flows already
          // normalize zero-repeat replications earlier, so this remains a
          // defensive fallback for malformed / legacy AST shapes.
          // LCOV_EXCL_START
          const auto& replicationOperand =
            strippedOperand->as<slang::ast::ReplicationExpression>();
          int32_t repeatCountSigned = 0;
          if (getConstantInt32(replicationOperand.count(), repeatCountSigned) &&
              repeatCountSigned == 0) {
            continue;
          }
          // LCOV_EXCL_STOP
        }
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
      bool operandUsedUnknownFallback = false;
      if (!resolveUnknownLiteralBitsAsZero(
            design,
            *operand,
            operandWidthBits,
            operandBits,
            operandUsedUnknownFallback,
            unknownKinds) ||
          operandBits.size() != operandWidthBits) {
        return false;
      }
      sawUnknownFallback = sawUnknownFallback || operandUsedUnknownFallback;
      bits.insert(bits.end(), operandBits.begin(), operandBits.end());
    }
    if (!sawUnknownFallback) {
      return false; // LCOV_EXCL_LINE
    }
    resizeBitsToWidth(bits, targetWidth, const0);
    usedUnknownFallback = true;
    return true;
  }

  if (stripped->kind == slang::ast::ExpressionKind::StructuredAssignmentPattern) {
    const auto& pattern =
      stripped->as<slang::ast::StructuredAssignmentPatternExpression>();
    if (!pattern.defaultSetter ||
        !pattern.typeSetters.empty() ||
        !pattern.indexSetters.empty() ||
        !pattern.memberSetters.empty()) {
      return false;
    }

    bool defaultUsedUnknownFallback = false;
    if (!resolveUnknownLiteralBitsAsZero(
          design,
          *pattern.defaultSetter,
          targetWidth,
          bits,
          defaultUsedUnknownFallback,
          unknownKinds) ||
        bits.size() != targetWidth ||
        !defaultUsedUnknownFallback) {
      return false;
    }
    usedUnknownFallback = true;
    return true;
  }

  return false;
}

bool SNLSVConstructorImpl::collectCombinationalSelectionStepsFromTrackedLhs(
  const Expression& assignedLHS,
  const Expression& trackedLhs,
  std::vector<CombinationalSelectionStep>& steps) const {
  steps.clear();
  const Expression* current = stripConversions(assignedLHS);
  std::vector<CombinationalSelectionStep> reverseSteps;
  while (current && !sameLhs(current, &trackedLhs)) {
    switch (current->kind) {
      case slang::ast::ExpressionKind::ElementSelect: {
        const auto& element =
          current->as<slang::ast::ElementSelectExpression>();
        reverseSteps.push_back({
          CombinationalSelectionStep::Kind::Element,
          &element,
          nullptr,
          nullptr,
          current});
        current = stripConversions(element.value());
        break;
      }
      case slang::ast::ExpressionKind::RangeSelect: {
        const auto& range =
          current->as<slang::ast::RangeSelectExpression>();
        reverseSteps.push_back({
          CombinationalSelectionStep::Kind::Range,
          nullptr,
          &range,
          nullptr,
          current});
        current = stripConversions(range.value());
        break;
      }
      case slang::ast::ExpressionKind::MemberAccess: {
        const auto& member =
          current->as<slang::ast::MemberAccessExpression>();
        reverseSteps.push_back({
          CombinationalSelectionStep::Kind::Member,
          nullptr,
          nullptr,
          &member,
          current});
        current = stripConversions(member.value());
        break;
      }
      default:
        return false;
    }
  }
  if (!current || !sameLhs(current, &trackedLhs)) {
    return false; // LCOV_EXCL_LINE
  }
  steps.assign(reverseSteps.rbegin(), reverseSteps.rend());
  return !steps.empty();
}

std::optional<size_t> SNLSVConstructorImpl::getElementSelectionWidth(
  const slang::ast::ElementSelectExpression& elementExpr,
  size_t valueBitWidth) const {
  const auto* valueExpr = stripConversions(elementExpr.value());
  if (!valueExpr) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  const auto& valueType = valueExpr->type->getCanonicalType();
  if (!valueType.hasFixedRange()) {
    // Dynamic element sub-assignment only reaches this helper after
    // fixed-range bases have been validated.
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }

  size_t elementWidth = 0;
  if (const auto* elementType = valueType.getArrayElementType()) {
    const auto& canonicalElementType = elementType->getCanonicalType();
    if (canonicalElementType.isBitstreamType()) {
      const auto bitstreamWidth = canonicalElementType.getBitstreamWidth();
      if (bitstreamWidth > 0 &&
          bitstreamWidth <=
            static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        elementWidth = static_cast<size_t>(bitstreamWidth);
      }
    }
    if (!elementWidth) {
      // LCOV_EXCL_START
      if (auto elementRange = getRangeFromType(*elementType)) {
        elementWidth = static_cast<size_t>(elementRange->width());
      }
      // LCOV_EXCL_STOP
    } // LCOV_EXCL_LINE
  }
  if (!elementWidth) {
    // LCOV_EXCL_START
    if (auto selectedWidth =
          getPackedElementSelectionWidth(*valueExpr->type, valueBitWidth)) {
      elementWidth = *selectedWidth;
    }
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE
  if (!elementWidth) {
    // LCOV_EXCL_START
    if (auto selectedWidth = getIntegralExpressionBitWidth(*stripConversions(elementExpr))) {
      elementWidth = *selectedWidth;
    }
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE
  if (!elementWidth) {
    // LCOV_EXCL_START
    const auto arrayWidth =
      static_cast<size_t>(valueType.getFixedRange().width());
    if (arrayWidth > 0 && valueBitWidth % arrayWidth == 0) {
      elementWidth = valueBitWidth / arrayWidth;
    }
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE
  if (!elementWidth) {
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }
  return elementWidth;
}

bool SNLSVConstructorImpl::isElementSelectionBitOffsetAddressable(
  const slang::ast::ElementSelectExpression& elementExpr) const {
  const auto* valueExpr = stripConversions(elementExpr.value());
  if (!valueExpr) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& valueType = valueExpr->type->getCanonicalType();
  if (!valueType.hasFixedRange()) {
    return false; // LCOV_EXCL_LINE
  }
  const auto* elementType = valueType.getArrayElementType();
  if (!elementType) {
    return false; // LCOV_EXCL_LINE
  }
  return elementType->getCanonicalType().isBitstreamType();
}

bool SNLSVConstructorImpl::applyStaticCombinationalSelectionStepOffsets(
  const CombinationalSelectionStep& step,
  const std::vector<size_t>& inputOffsets,
  std::vector<size_t>& outputOffsets,
  bool ignoreInvalidWrites) {
  outputOffsets.clear();
  if (inputOffsets.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  if (step.kind == CombinationalSelectionStep::Kind::Member) {
    if (!step.member || !step.expression ||
        step.member->member.kind != SymbolKind::Field) {
      return false; // LCOV_EXCL_LINE
    }
    auto memberWidth = getRepresentableExpressionBitWidth(*step.expression);
    if (!memberWidth || !*memberWidth) {
      return false; // LCOV_EXCL_LINE
    }
    const auto& field =
      step.member->member.as<slang::ast::FieldSymbol>();
    const auto offset = static_cast<size_t>(field.bitOffset);
    if (offset + *memberWidth > inputOffsets.size()) {
      return false; // LCOV_EXCL_LINE
    }
    outputOffsets.reserve(*memberWidth);
    for (size_t bit = 0; bit < *memberWidth; ++bit) {
      outputOffsets.push_back(inputOffsets[offset + bit]);
    }
    return true;
  }

  if (step.kind == CombinationalSelectionStep::Kind::Range) {
    if (!step.range) {
      return false; // LCOV_EXCL_LINE
    }
    const auto* valueExpr = stripConversions(step.range->value());
    if (!valueExpr) {
      return false; // LCOV_EXCL_LINE
    }

    slang::ConstantRange valueRange(
      static_cast<int32_t>(inputOffsets.size() - 1),
      0);
    const auto& valueType = valueExpr->type->getCanonicalType();
    if (valueType.hasFixedRange()) {
      valueRange = valueType.getFixedRange();
    }

    int64_t lsbIndex = 0;
    size_t selectedWidth = 0;
    switch (step.range->getSelectionKind()) {
      case slang::ast::RangeSelectionKind::Simple: {
        int32_t left = 0;
        int32_t right = 0;
        if (!getConstantInt32(step.range->left(), left) ||
            !getConstantInt32(step.range->right(), right)) {
          return false; // LCOV_EXCL_LINE
        }
        lsbIndex = std::min(left, right);
        selectedWidth =
          static_cast<size_t>(std::abs(left - right) + 1);
        break;
      }
      case slang::ast::RangeSelectionKind::IndexedUp:
      case slang::ast::RangeSelectionKind::IndexedDown: {
        int32_t start = 0;
        int32_t width = 0;
        if (!getConstantInt32(step.range->left(), start) ||
            !getConstantInt32(step.range->right(), width) ||
            width <= 0) {
          return false;
        }
        lsbIndex = static_cast<int64_t>(start);
        selectedWidth = static_cast<size_t>(width);
        if (step.range->getSelectionKind() ==
            slang::ast::RangeSelectionKind::IndexedDown) {
          lsbIndex -= static_cast<int64_t>(selectedWidth - 1);
        }
        break;
      }
    }

    const size_t elementWidth = ignoreInvalidWrites
      ? inputOffsets.size() / valueRange.width() : 1;
    outputOffsets.reserve(selectedWidth * elementWidth);
    const bool ascending = valueRange.left < valueRange.right;
    for (size_t elem = 0; elem < selectedWidth; ++elem) {
      const auto selectedIndex = lsbIndex + static_cast<int64_t>(
        ascending && ignoreInvalidWrites ? selectedWidth - 1 - elem : elem);
      const bool representable = selectedIndex >= std::numeric_limits<int32_t>::min() &&
        selectedIndex <= std::numeric_limits<int32_t>::max();
      const auto translated = representable
        ? valueRange.translateIndex(static_cast<int32_t>(selectedIndex)) : -1;
      const bool valid = translated >= 0 && translated < static_cast<int32_t>(valueRange.width());
      if (!valid && !ignoreInvalidWrites) {
        outputOffsets.clear();
        return false;
      }
      for (size_t bit = 0; bit < elementWidth; ++bit) {
        outputOffsets.push_back(valid
          ? inputOffsets[static_cast<size_t>(translated) * elementWidth + bit]
          : std::numeric_limits<size_t>::max());
      }
    }
    return !outputOffsets.empty();
  }

  if (step.kind == CombinationalSelectionStep::Kind::Element) {
    if (!step.element) {
      return false; // LCOV_EXCL_LINE
    }
    const auto* valueExpr = stripConversions(step.element->value());
    if (!valueExpr) {
      return false; // LCOV_EXCL_LINE
    }
    const auto& valueType = valueExpr->type->getCanonicalType();
    if (!valueType.hasFixedRange()) {
      return false; // LCOV_EXCL_LINE
    }
    int32_t selectedIndex = 0;
    if (!getConstantInt32(step.element->selector(), selectedIndex)) {
      return false; // LCOV_EXCL_LINE
    }
    auto elementWidth = getElementSelectionWidth(*step.element, inputOffsets.size());
    if (!elementWidth || !*elementWidth) {
      return false; // LCOV_EXCL_LINE
    }
    const auto translated =
      valueType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(valueType.getFixedRange().width())) {
      if (!ignoreInvalidWrites) return false;
      outputOffsets.assign(*elementWidth, std::numeric_limits<size_t>::max());
      return true;
    }
    const auto offset = static_cast<size_t>(translated) * *elementWidth;
    if (offset + *elementWidth > inputOffsets.size()) {
      return false; // LCOV_EXCL_LINE
    }
    outputOffsets.reserve(*elementWidth);
    for (size_t bit = 0; bit < *elementWidth; ++bit) {
      outputOffsets.push_back(inputOffsets[offset + bit]);
    }
    return true;
  }

  return false; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::tryApplyOutOfRangeConstantWrite(
  SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLHS,
  const AssignAction& action, const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits, std::string& failureReason, bool& handled) {
  handled = false;
  std::vector<CombinationalSelectionStep> steps;
  if (!collectCombinationalSelectionStepsFromTrackedLhs(assignedLHS, trackedLHS, steps) ||
      steps.empty()) return true;
  std::vector<const CombinationalSelectionStep*> invalidSteps;
  bool whollyInvalid = false;
  for (const auto& step : steps) {
    if (!step.element && !step.range) continue;
    const auto& base = step.element ? step.element->value() : step.range->value();
    const auto& type = base.type->getCanonicalType();
    if (!type.hasFixedRange()) continue;
    int32_t left = 0;
    int32_t right = 0;
    if (!getConstantInt32(step.element ? step.element->selector() : step.range->left(), left)) continue;
    int64_t lower = left;
    int64_t upper = left;
    if (step.range) {
      if (!getConstantInt32(step.range->right(), right)) continue;
      switch (step.range->getSelectionKind()) {
        case slang::ast::RangeSelectionKind::Simple:
          lower = std::min(left, right); upper = std::max(left, right); break;
        case slang::ast::RangeSelectionKind::IndexedUp:
          upper += static_cast<int64_t>(right) - 1; break;
        case slang::ast::RangeSelectionKind::IndexedDown:
          lower -= static_cast<int64_t>(right) - 1; break;
      }
    }
    const auto range = type.getFixedRange();
    const auto declaredLower = std::min(range.left, range.right);
    const auto declaredUpper = std::max(range.left, range.right);
    if (lower < declaredLower || upper > declaredUpper) invalidSteps.push_back(&step);
    whollyInvalid |= upper < declaredLower || lower > declaredUpper;
  }
  if (invalidSteps.empty()) return true;
  // A wholly invalid constant dimension discards the write even when a
  // preceding dimension is dynamically selected. No RHS value is needed.
  std::vector<size_t> offsets;
  if (!whollyInvalid) {
    for (size_t bit = 0; bit < lhsBits.size(); ++bit) offsets.push_back(bit);
    for (const auto& step : steps) {
      std::vector<size_t> selected;
      if (!applyStaticCombinationalSelectionStepOffsets(step, offsets, selected, true)) return true;
      offsets = std::move(selected);
    }
  }
  handled = true;
  if (activeClippedCombinationalWrite_) *activeClippedCombinationalWrite_ = true;
  for (const auto* step : invalidSteps) {
    const auto& base = step->element ? step->element->value() : step->range->value();
    const auto range = base.type->getCanonicalType().getFixedRange();
    std::ostringstream reason;
    reason << "Ignored out-of-range constant select write to " << describeLHSForDiagnostics(trackedLHS)
           << ", declared range=[" << range.left << ":" << range.right << "]";
    int32_t index = 0;
    if (getConstantInt32(step->element ? step->element->selector() : step->range->left(), index))
      reason << ", index=" << index;
    reportWarning("ignored_out_of_range_constant_select_write", reason.str(),
                  getSourceRange(assignedLHS));
  }
  if (whollyInvalid) return true;
  const auto invalid = std::numeric_limits<size_t>::max();
  std::vector<SNLBitNet*> currentBits;
  if (assignmentActionRequiresCurrentBits(action)) {
    for (const auto offset : offsets) currentBits.push_back(offset == invalid
      ? getSingleBitNet(getConstNet(design, SNLNet::Type::AssignX)) : dataBits[offset]);
  }
  std::vector<SNLBitNet*> assignedBits;
  if (!buildCombinationalAssignBits(design, action, offsets.size(), assignedBits,
        assignmentActionRequiresCurrentBits(action) ? &currentBits : nullptr, failureReason)) return false;
  for (size_t bit = 0; bit < offsets.size(); ++bit) {
    if (offsets[bit] != invalid) dataBits[offsets[bit]] = assignedBits[bit];
  }
  return true;
}

bool SNLSVConstructorImpl::createIndexedVectorSelect(
  SNLDesign* design, const slang::ast::RangeSelectExpression& expression,
  const slang::ConstantRange& range, const std::vector<SNLBitNet*>& valueBits,
  size_t elementWidth, size_t sliceElements, std::vector<SNLBitNet*>& bits) {
  const auto width = getIntegralExpressionBitWidth(expression.left());
  if (!width || !*width || !elementWidth || !sliceElements) return false;
  std::vector<SNLBitNet*> offset;
  if (!resolveExpressionBits(design, expression.left(), *width, offset)) return false;
  const auto source = getSourceRange(expression);
  const bool ascending = range.left < range.right;
  const bool indexedDown = expression.getSelectionKind() == slang::ast::RangeSelectionKind::IndexedDown;
  const auto adjustment = packedSelectionIndexAdjustment(range, sliceElements, indexedDown);
  bool isSigned = expression.left().type->isSigned();
  if (ascending || adjustment || elementWidth != 1) {
    size_t extra = 0;
    for (size_t value = elementWidth; value > 1; value >>= 1) ++extra;
    const size_t normalizedWidth = std::max<size_t>(offset.size() + 1, 33) + extra + 1;
    auto* fill = isSigned ? offset.back() : static_cast<SNLBitNet*>(getConstNet(design, false));
    resizeBitsToWidth(offset, normalizedWidth, fill);
    std::vector<SNLBitNet*> constantBits;
    for (size_t bit = 0; bit < normalizedWidth; ++bit) {
      const bool value = bit < 64 ? ((uint64_t(adjustment) >> bit) & 1) : adjustment < 0;
      constantBits.push_back(getConstNet(design, value));
    }
    if (ascending || adjustment) {
      auto* output = SNLBusNet::create(design, normalizedWidth - 1, 0);
      annotateSourceInfo(output, source);
      auto normalized = collectBits(output);
      if (!createAddSubInstance(design, ascending ? constantBits : offset,
            ascending ? offset : constantBits, normalized, true, source)) return false;
      offset = std::move(normalized);
    }
    if (elementWidth != 1) {
      std::vector<SNLBitNet*> factor(normalizedWidth, getConstNet(design, false));
      for (size_t bit = 0; bit < sizeof(size_t) * 8 && bit < normalizedWidth; ++bit)
        factor[bit] = getConstNet(design, ((elementWidth >> bit) & 1) != 0);
      auto* output = SNLBusNet::create(design, normalizedWidth - 1, 0);
      auto* model = NLDB0::getOrCreateMultiply(normalizedWidth);
      auto* instance = SNLInstance::create(design, model);
      annotateSourceInfo(instance, source);
      connectInstanceTermBits(instance, NLDB0::getMultiplyInputA(model), offset);
      connectInstanceTermBits(instance, NLDB0::getMultiplyInputB(model), factor);
      instance->setTermNet(NLDB0::getMultiplyOutput(model), output);
      offset = collectBits(output);
    }
    isSigned = true;
  }
  auto* output = SNLBusNet::create(design, sliceElements * elementWidth - 1, 0);
  annotateSourceInfo(output, source);
  auto* instance = SNLRTLPrimitives::createVectorSelect(design, valueBits, offset, isSigned, output);
  annotateSourceInfo(instance, source);
  bits = collectBits(output);
  return true;
}

bool SNLSVConstructorImpl::buildPackedSelectionOffset(
  SNLDesign* design, const Expression& index, const slang::ConstantRange& range,
  size_t elementWidth, size_t sliceElements, bool indexedDown,
  std::vector<SNLBitNet*>& offset, bool& isSigned,
  const std::optional<slang::SourceRange>& source) {
  const auto width = getIntegralExpressionBitWidth(index);
  if (!width || !*width ||
      (offset.empty() && !resolveExpressionBits(design, index, *width, offset))) return false;
  const bool ascending = range.left < range.right;
  const auto adjustment = packedSelectionIndexAdjustment(range, sliceElements, indexedDown);
  isSigned = index.type->isSigned();
  if (ascending || adjustment || elementWidth != 1) {
    size_t extra = 0;
    for (size_t value = elementWidth; value > 1; value >>= 1) ++extra;
    const size_t normalizedWidth = std::max<size_t>(offset.size() + 1, 33) + extra + 1;
    auto* fill = isSigned ? offset.back() : static_cast<SNLBitNet*>(getConstNet(design, false));
    resizeBitsToWidth(offset, normalizedWidth, fill);
    std::vector<SNLBitNet*> constantBits;
    constantBits.reserve(normalizedWidth);
    for (size_t bit = 0; bit < normalizedWidth; ++bit) {
      const bool value = bit < 64 ? ((uint64_t(adjustment) >> bit) & 1) : adjustment < 0;
      constantBits.push_back(getConstNet(design, value));
    }
    if (ascending || adjustment) {
      auto* output = SNLBusNet::create(design, normalizedWidth - 1, 0);
      annotateSourceInfo(output, source);
      auto normalized = collectBits(output);
      if (!createAddSubInstance(design, ascending ? constantBits : offset,
            ascending ? offset : constantBits, normalized, true, source)) return false;
      offset = std::move(normalized);
    }
    if (elementWidth != 1) {
      std::vector<SNLBitNet*> factor(normalizedWidth, getConstNet(design, false));
      for (size_t bit = 0; bit < sizeof(size_t) * 8 && bit < normalizedWidth; ++bit)
        factor[bit] = getConstNet(design, ((elementWidth >> bit) & 1) != 0);
      auto* output = SNLBusNet::create(design, normalizedWidth - 1, 0);
      auto* model = NLDB0::getOrCreateMultiply(normalizedWidth);
      auto* instance = SNLInstance::create(design, model);
      annotateSourceInfo(instance, source);
      connectInstanceTermBits(instance, NLDB0::getMultiplyInputA(model), offset);
      connectInstanceTermBits(instance, NLDB0::getMultiplyInputB(model), factor);
      instance->setTermNet(NLDB0::getMultiplyOutput(model), output);
      offset = collectBits(output);
    }
    isSigned = true;
  }
  return true;
}

bool SNLSVConstructorImpl::tryApplyNestedPackedVectorUpdate(
  SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLhs,
  const AssignAction& action, std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason, bool& handled) {
  handled = false;
  std::vector<CombinationalSelectionStep> steps;
  if (assignmentActionRequiresCurrentBits(action) || dataBits.empty() ||
      !hasDynamicSelectionInLHS(assignedLHS) ||
      std::any_of(dataBits.begin(), dataBits.end(), [](auto* bit) { return !bit; }) ||
      !collectCombinationalSelectionStepsFromTrackedLhs(assignedLHS, trackedLhs, steps) ||
      std::count_if(steps.begin(), steps.end(),
        [](const auto& step) { return step.element != nullptr; }) < 2) return true;
  // Packed selections are rebuilt one dimension at a time so an invalid
  // inner index cannot spill into a neighboring outer element.
  for (const auto& step : steps) {
    if (step.element) {
      const auto& type = step.element->value().type->getCanonicalType();
      if (type.isUnpackedArray() || !type.hasFixedRange()) return true;
    } else if (step.range && hasDynamicSelectionInLHS(*step.range)) {
      int32_t width = 0;
      const auto& type = step.range->value().type->getCanonicalType();
      if (&step != &steps.back() || type.isUnpackedArray() || !type.hasFixedRange() ||
          step.range->getSelectionKind() == slang::ast::RangeSelectionKind::Simple ||
          !getConstantInt32(step.range->right(), width) || width <= 0) return true;
    }
  }
  handled = true;
  const auto source = getSourceRange(assignedLHS);
  struct Frame {
    std::vector<SNLBitNet*> base;
    std::vector<SNLBitNet*> offset;
    std::vector<size_t> positions;
    bool isSigned = false;
  };
  std::vector<Frame> frames;
  auto selected = dataBits;
  for (const auto& step : steps) {
    Frame frame;
    frame.base = selected;
    int32_t constantIndex = 0;
    // A fixed element can be gathered and written back directly. Only the
    // dynamic dimension needs a vector primitive and its full input cone.
    const bool fixedElement = step.element &&
      getConstantInt32(step.element->selector(), constantIndex) &&
      step.element->value().type->getCanonicalType().getFixedRange().containsPoint(constantIndex);
    if ((step.element && !fixedElement) ||
        (step.range && hasDynamicSelectionInLHS(*step.range))) {
      const auto& value = step.element ? step.element->value() : step.range->value();
      const auto& selector = step.element ? step.element->selector() : step.range->left();
      const auto range = value.type->getCanonicalType().getFixedRange();
      const size_t elementWidth = selected.size() / range.width();
      const auto selectedWidth = getRepresentableExpressionBitWidth(
        step.element ? static_cast<const Expression&>(*step.element) : *step.range);
      const size_t count = selectedWidth && elementWidth ? *selectedWidth / elementWidth : 0;
      const bool indexedDown = step.range &&
        step.range->getSelectionKind() == slang::ast::RangeSelectionKind::IndexedDown;
      if (!elementWidth || !count ||
          !buildPackedSelectionOffset(design, selector, range,
            elementWidth, count, indexedDown, frame.offset, frame.isSigned, source)) {
        failureReason = "unable to resolve nested packed assignment index";
        return false;
      }
      auto* output = SNLBusNet::create(design, *selectedWidth - 1, 0);
      annotateSourceInfo(output, source);
      auto* instance = SNLRTLPrimitives::createVectorSelect(
        design, selected, frame.offset, frame.isSigned, output);
      annotateSourceInfo(instance, source);
      selected = collectBits(output);
    } else {
      std::vector<size_t> positions;
      for (size_t bit = 0; bit < selected.size(); ++bit) positions.push_back(bit);
      if (!applyStaticCombinationalSelectionStepOffsets(step, positions, frame.positions)) {
        // Slang validates static selection widths and offsets within the
        // selected packed base.
        // LCOV_EXCL_START
        failureReason = "unsupported static selection in nested packed assignment";
        return false;
        // LCOV_EXCL_STOP
      }
      selected.clear();
      for (auto bit : frame.positions) selected.push_back(frame.base[bit]);
    }
    frames.push_back(std::move(frame));
  }
  std::vector<SNLBitNet*> replacement;
  if (!buildCombinationalAssignBits(design, action, selected.size(), replacement,
        assignmentActionRequiresCurrentBits(action) ? &selected : nullptr, failureReason)) return false;
  // Rebuild each selected parent from the inside out. Each update clips to
  // that dimension alone; flattening the indices would alias invalid inner
  // indices into adjacent outer elements. Use the replayed next-state base
  // here, while index/RHS expressions still read the pre-NBA storage nets.
  for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
    if (it->offset.empty()) {
      for (size_t bit = 0; bit < it->positions.size(); ++bit)
        it->base[it->positions[bit]] = replacement[bit];
      replacement = std::move(it->base);
    } else {
      auto* output = SNLBusNet::create(design, it->base.size() - 1, 0);
      annotateSourceInfo(output, source);
      auto* instance = SNLRTLPrimitives::createVectorUpdate(design, it->base, replacement,
        it->offset, it->isSigned, getConstNet(design, true), output);
      annotateSourceInfo(instance, source);
      replacement = collectBits(output);
    }
  }
  dataBits = std::move(replacement);
  return true;
}

bool SNLSVConstructorImpl::tryApplyVectorUpdate(
  SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLhs,
  const AssignAction& action, std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason, bool& handled) {
  handled = false;
  if (assignmentActionRequiresCurrentBits(action) || dataBits.empty() ||
      std::any_of(dataBits.begin(), dataBits.end(), [](auto* bit) { return !bit; })) return true;
  const auto* lhs = stripConversions(assignedLHS);
  const Expression* base = nullptr;
  const Expression* index = nullptr;
  bool indexedDown = false;
  size_t sliceElements = 1;
  if (lhs->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& select = lhs->as<slang::ast::ElementSelectExpression>();
    base = stripConversions(select.value());
    index = &select.selector();
  } else if (lhs->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& select = lhs->as<slang::ast::RangeSelectExpression>();
    if (select.getSelectionKind() == slang::ast::RangeSelectionKind::Simple) return true;
    int32_t width = 0;
    if (!getConstantInt32(select.right(), width) || width <= 0) return true;
    base = stripConversions(select.value());
    index = &select.left();
    indexedDown = select.getSelectionKind() == slang::ast::RangeSelectionKind::IndexedDown;
    sliceElements = size_t(width);
  } else return true;
  if (!base || !sameLhs(base, &trackedLhs)) return true;
  const auto& type = base->type->getCanonicalType();
  if (!type.hasFixedRange() ||
      (type.isUnpackedArray() && lhs->kind != slang::ast::ExpressionKind::ElementSelect)) return true;
  // Whole unpacked elements occupy aligned slices of the flattened base.
  // Their invalid indices cannot clip into a neighboring element.
  const auto range = type.getFixedRange();
  const size_t count = range.width();
  if (!count || dataBits.size() % count) return true;
  const size_t elementWidth = dataBits.size() / count;
  const size_t updateWidth = sliceElements * elementWidth;
  int32_t constantIndex = 0;
  if (getConstantInt32(*index, constantIndex)) return true;
  const auto width = getIntegralExpressionBitWidth(*index);
  if (!width || !*width) return true;
  std::vector<SNLBitNet*> offset;
  if (!resolveExpressionBits(design, *index, *width, offset) || offset.empty()) return true;
  std::vector<SNLBitNet*> replacement;
  if (!buildCombinationalAssignBits(design, action, updateWidth, replacement, nullptr, failureReason))
    return false;
  handled = true;
  // An inlined argument or an earlier assignment can supply a constant
  // selector even when the expression itself could not be folded.
  if (const auto resolvedIndex = getResolvedConstantSelectionIndex(offset, index->type->isSigned())) {
    const auto adjustment = packedSelectionIndexAdjustment(range, sliceElements, indexedDown);
    const auto start = range.left < range.right
      ? adjustment - *resolvedIndex : *resolvedIndex - adjustment;
    // Clip in element units so the RHS slice stays aligned with the write.
    const auto first = std::max<int64_t>(0, -start);
    const auto end = std::min<int64_t>(sliceElements, int64_t(count) - start);
    if (first < end) {
      std::copy_n(replacement.begin() + first * elementWidth, (end - first) * elementWidth,
                  dataBits.begin() + (start + first) * elementWidth);
    }
    return true;
  }

  const auto source = getSourceRange(assignedLHS);
  bool isSigned = false;
  if (!buildPackedSelectionOffset(design, *index, range, elementWidth,
        sliceElements, indexedDown, offset, isSigned, source)) return false;
  auto* output = SNLBusNet::create(design, dataBits.size() - 1, 0);
  annotateSourceInfo(output, source);
  auto* instance = SNLRTLPrimitives::createVectorUpdate(design, dataBits, replacement,
      offset, isSigned, getConstNet(design, true), output);
  annotateSourceInfo(instance, source);
  dataBits = collectBits(output);
  return true;
}

bool SNLSVConstructorImpl::tryApplyCombinationalDynamicElementSubAssignmentForLhs(
  SNLDesign* design,
  const Expression& assignedLHS,
  const Expression& trackedLhs,
  const AssignAction& action,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled) {
  handled = false;
  const auto activeLoopConstantsSize = activeForLoopConstants_.size();
  const auto activeLoopNameConstantsSize = activeForLoopNameConstants_.size();
  activeForLoopConstants_.insert(
    activeForLoopConstants_.end(),
    action.loopConstants.begin(),
    action.loopConstants.end());
  activeForLoopNameConstants_.insert(
    activeForLoopNameConstants_.end(),
    action.loopNameConstants.begin(),
    action.loopNameConstants.end());
  const auto loopConstantGuard = slang::ScopeGuard([&]() {
    activeForLoopConstants_.resize(activeLoopConstantsSize);
    activeForLoopNameConstants_.resize(activeLoopNameConstantsSize);
  });

  if (!tryApplyNestedPackedVectorUpdate(design, assignedLHS, trackedLhs, action,
        dataBits, failureReason, handled)) return false;
  if (handled) return true;

  if (!tryApplyVectorUpdate(design, assignedLHS, trackedLhs, action,
        dataBits, failureReason, handled)) return false;
  if (handled) return true;

  std::vector<CombinationalSelectionStep> steps;
  if (!collectCombinationalSelectionStepsFromTrackedLhs(
        assignedLHS,
        trackedLhs,
        steps)) {
    return true;
  }

  std::vector<size_t> currentOffsets;
  currentOffsets.reserve(lhsBits.size());
  for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
    currentOffsets.push_back(bit);
  }

  for (size_t stepIndex = 0; stepIndex < steps.size(); ++stepIndex) {
    const auto& step = steps[stepIndex];
    if (step.kind != CombinationalSelectionStep::Kind::Element) {
      std::vector<size_t> nextOffsets;
      if (!applyStaticCombinationalSelectionStepOffsets(
            step,
            currentOffsets,
            nextOffsets)) {
        if (!step.range || stepIndex + 1 != steps.size()) return true;
        std::vector<SNLBitNet*> word;
        for (auto offset : currentOffsets) word.push_back(dataBits[offset]);
        auto updated = word;
        if (!tryApplyVectorUpdate(design, assignedLHS, step.range->value(), action,
              updated, failureReason, handled) ||
            (!handled && !tryApplyCombinationalRangeSelectAssignmentForLhs(
              design, assignedLHS, step.range->value(), action, word, updated,
              failureReason, handled))) return false;
        if (!handled) return true;
        for (size_t bit = 0; bit < currentOffsets.size(); ++bit)
          dataBits[currentOffsets[bit]] = updated[bit];
        return true;
      }
      currentOffsets = std::move(nextOffsets);
      continue;
    }

    int32_t constantIndex = 0;
    if (getConstantInt32(step.element->selector(), constantIndex)) {
      std::vector<size_t> nextOffsets;
      if (!applyStaticCombinationalSelectionStepOffsets(
            step,
            currentOffsets,
            nextOffsets)) {
        return true;
      }
      currentOffsets = std::move(nextOffsets);
      continue;
    }

    const auto* valueExpr = stripConversions(step.element->value());
    if (!valueExpr) {
      return true; // LCOV_EXCL_LINE
    }
    if (!isElementSelectionBitOffsetAddressable(*step.element)) {
      return true; // LCOV_EXCL_LINE
    }

    handled = true;
    const auto originalDataBits = dataBits;
    const auto giveUpDynamicSubAssignment = [&]() {
      dataBits = originalDataBits;
      handled = false;
      return true;
    };
    const auto& valueType = valueExpr->type->getCanonicalType();
    if (!valueType.hasFixedRange()) {
      // collectCombinationalSelectionStepsFromTrackedLhs and addressability
      // checks keep concrete parser-backed cases fixed-range.
      // LCOV_EXCL_START
      failureReason = formatDescribedFailure(
        "unsupported dynamic element-select assignment base without fixed range: ",
        describeExpression(assignedLHS));
      return false;
      // LCOV_EXCL_STOP
    }
    auto elementWidth = getElementSelectionWidth(*step.element, currentOffsets.size());
    if (!elementWidth || !*elementWidth) {
      // LCOV_EXCL_START
      failureReason = formatDescribedFailure(
        "unable to resolve dynamic element-select assignment element width for ",
        describeExpression(assignedLHS));
      return false;
      // LCOV_EXCL_STOP
    }

    auto selectorWidth = getIntegralExpressionBitWidth(step.element->selector());
    if (!selectorWidth || !*selectorWidth) {
      // LCOV_EXCL_START
      failureReason = formatDescribedFailure(
        "unable to resolve dynamic index width in always_comb assignment LHS: ",
        describeExpression(assignedLHS));
      return false;
      // LCOV_EXCL_STOP
    }
    std::vector<SNLBitNet*> selectorBits;
    if (!resolveExpressionBits(
          design,
          step.element->selector(),
          static_cast<size_t>(*selectorWidth),
          selectorBits) ||
        selectorBits.size() != static_cast<size_t>(*selectorWidth)) {
      failureReason = formatDescribedFailure(
        "unable to resolve dynamic index bits in always_comb assignment LHS: ",
        describeExpression(assignedLHS));
      return false;
    }

    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
    auto elementSourceRange = getSourceRange(assignedLHS);
    std::optional<size_t> selectedWidth;
    std::optional<std::vector<SNLBitNet*>> sharedAssignedBits;
    const bool needsCurrentBits = assignmentActionRequiresCurrentBits(action);

    int32_t index = valueType.getFixedRange().right;
    const int32_t end = valueType.getFixedRange().left;
    const int32_t stepDirection = index <= end ? 1 : -1;
    while (index != end + stepDirection) {
      const auto translated = valueType.getFixedRange().translateIndex(index);
      if (translated >= 0 &&
          translated < static_cast<int32_t>(valueType.getFixedRange().width())) {
        const auto elementOffset =
          static_cast<size_t>(translated) * *elementWidth;
        if (elementOffset + *elementWidth > currentOffsets.size()) {
          // LCOV_EXCL_START
          return giveUpDynamicSubAssignment();
          // LCOV_EXCL_STOP
        }

        std::vector<size_t> candidateOffsets;
        candidateOffsets.reserve(*elementWidth);
        for (size_t bit = 0; bit < *elementWidth; ++bit) {
          candidateOffsets.push_back(currentOffsets[elementOffset + bit]);
        }
        const bool dynamicRange = stepIndex + 2 == steps.size() &&
          steps.back().range && hasDynamicSelectionInLHS(*steps.back().range);
        if (dynamicRange) {
          std::vector<SNLBitNet*> word;
          for (auto offset : candidateOffsets) word.push_back(dataBits[offset]);
          auto updated = word;
          bool rangeHandled = false;
          if (!tryApplyVectorUpdate(design, assignedLHS, *step.element, action,
                updated, failureReason, rangeHandled) ||
              (!rangeHandled && !tryApplyCombinationalRangeSelectAssignmentForLhs(
                design, assignedLHS, *step.element, action, word, updated,
                failureReason, rangeHandled))) return false;
          if (!rangeHandled) return giveUpDynamicSubAssignment();
          auto* match = buildSelectorEqualsIndexBit(design, selectorBits, index, elementSourceRange);
          std::vector<SNLBitNet*> selected;
          if (!createMux2Instance(design, match, word, updated, selected, elementSourceRange)) return false;
          for (size_t bit = 0; bit < candidateOffsets.size(); ++bit)
            dataBits[candidateOffsets[bit]] = selected[bit];
          index += stepDirection;
          continue;
        }
        for (size_t remaining = stepIndex + 1; remaining < steps.size(); ++remaining) {
          std::vector<size_t> nextOffsets;
          if (!applyStaticCombinationalSelectionStepOffsets(
                steps[remaining],
                candidateOffsets,
                nextOffsets)) {
            return giveUpDynamicSubAssignment();
          }
          candidateOffsets = std::move(nextOffsets);
        }
        if (candidateOffsets.empty()) {
          // LCOV_EXCL_START
          return giveUpDynamicSubAssignment();
          // LCOV_EXCL_STOP
        }
        if (!selectedWidth) {
          selectedWidth = candidateOffsets.size();
        } else if (*selectedWidth != candidateOffsets.size()) {
          // LCOV_EXCL_START
          return giveUpDynamicSubAssignment();
          // LCOV_EXCL_STOP
        }

        auto* equalsIndexBit = buildSelectorEqualsIndexBit(
          design,
          selectorBits,
          index,
          elementSourceRange);
        if (!equalsIndexBit) {
          failureReason = // LCOV_EXCL_LINE
            "failed to build selector decode while lowering always_comb element-select assignment";
          return false; // LCOV_EXCL_LINE
        }
        if (equalsIndexBit == const0) {
          index += stepDirection;
          continue;
        }

        std::vector<SNLBitNet*> currentBits;
        if (needsCurrentBits) {
          currentBits.reserve(candidateOffsets.size());
          for (const auto offset : candidateOffsets) {
            if (offset >= dataBits.size()) {
              // LCOV_EXCL_START
              failureReason = formatDescribedFailure(
                "dynamic element-select self-update offset out of range for ",
                describeExpression(assignedLHS));
              return false; // LCOV_EXCL_LINE
              // LCOV_EXCL_STOP
            }
            currentBits.push_back(dataBits[offset]);
          }
        }

        std::vector<SNLBitNet*> assignedBits;
        if (sharedAssignedBits) {
          assignedBits = *sharedAssignedBits;
        } else if (!buildCombinationalAssignBits(
              design,
              action,
              candidateOffsets.size(),
              assignedBits,
              needsCurrentBits ? &currentBits : nullptr,
              failureReason)) {
          return false;
        }
        if (!needsCurrentBits && !sharedAssignedBits) {
          sharedAssignedBits = assignedBits;
        }
        if (assignedBits.size() != candidateOffsets.size()) {
          // LCOV_EXCL_START
          failureReason = formatDescribedFailure(
            "width mismatch while lowering always_comb element-select assignment for ",
            describeExpression(assignedLHS));
          return false; // LCOV_EXCL_LINE
          // LCOV_EXCL_STOP
        }

        if (candidateOffsets.size() > 1 && equalsIndexBit != const1) {
          bool contiguousOffsets = true;
          const auto firstOffset = candidateOffsets.front();
          for (size_t bit = 0; bit < candidateOffsets.size(); ++bit) {
            if (candidateOffsets[bit] != firstOffset + bit ||
                candidateOffsets[bit] >= dataBits.size()) {
              contiguousOffsets = false; // LCOV_EXCL_LINE
              break; // LCOV_EXCL_LINE
            }
          }
          if (contiguousOffsets) {
            std::vector<SNLBitNet*> currentSlice(
              dataBits.begin() + static_cast<std::ptrdiff_t>(firstOffset),
              dataBits.begin() +
                static_cast<std::ptrdiff_t>(firstOffset + candidateOffsets.size()));
            if (currentSlice == assignedBits) {
              index += stepDirection; // LCOV_EXCL_LINE
              continue; // LCOV_EXCL_LINE
            }
            std::vector<SNLBitNet*> updatedSlice;
            if (!createMux2Instance(
                  design,
                  equalsIndexBit,
                  currentSlice,
                  assignedBits,
                  updatedSlice,
                  elementSourceRange)) {
              return false; // LCOV_EXCL_LINE
            }
            if (updatedSlice.size() != candidateOffsets.size()) {
              return false; // LCOV_EXCL_LINE
            }
            std::copy(
              updatedSlice.begin(),
              updatedSlice.end(),
              dataBits.begin() + static_cast<std::ptrdiff_t>(firstOffset));
            index += stepDirection;
            continue;
          }
        } // LCOV_EXCL_LINE

        for (size_t bit = 0; bit < candidateOffsets.size(); ++bit) {
          const auto offset = candidateOffsets[bit];
          if (offset >= dataBits.size()) {
            // LCOV_EXCL_START
            failureReason = formatDescribedFailure(
              "dynamic element-select assignment offset out of range for ",
              describeExpression(assignedLHS));
            return false; // LCOV_EXCL_LINE
            // LCOV_EXCL_STOP
          }
          auto* candidateBit = assignedBits[bit];
          if (equalsIndexBit == const1) {
            dataBits[offset] = candidateBit; // LCOV_EXCL_LINE
            continue; // LCOV_EXCL_LINE
          }
          if (dataBits[offset] == candidateBit) {
            continue; // LCOV_EXCL_LINE
          }
          auto* outBit = SNLScalarNet::create(design);
          annotateSourceInfo(outBit, elementSourceRange);
          createMux2Instance(
            design,
            equalsIndexBit,
            dataBits[offset],
            candidateBit,
            outBit,
            elementSourceRange);
          dataBits[offset] = outBit;
        }
      }
      index += stepDirection;
    }
    return true;
  }

  return true;
}

bool SNLSVConstructorImpl::tryApplyCombinationalElementSelectAssignmentForLhs(
  SNLDesign* design,
  const Expression& assignedLHS,
  const Expression& trackedLhs,
  const AssignAction& action,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled) {
  handled = false;
  const auto activeLoopConstantsSize = activeForLoopConstants_.size();
  const auto activeLoopNameConstantsSize = activeForLoopNameConstants_.size();
  activeForLoopConstants_.insert(
    activeForLoopConstants_.end(),
    action.loopConstants.begin(),
    action.loopConstants.end());
  activeForLoopNameConstants_.insert(
    activeForLoopNameConstants_.end(),
    action.loopNameConstants.begin(),
    action.loopNameConstants.end());
  const auto loopConstantGuard = slang::ScopeGuard([&]() {
    activeForLoopConstants_.resize(activeLoopConstantsSize);
    activeForLoopNameConstants_.resize(activeLoopNameConstantsSize);
  });

  const auto* strippedAssignedLHS = stripConversions(assignedLHS);
  if (!strippedAssignedLHS ||
      strippedAssignedLHS->kind != slang::ast::ExpressionKind::ElementSelect) {
    return true;
  }

  const auto& elementExpr =
    strippedAssignedLHS->as<slang::ast::ElementSelectExpression>();
  const auto* baseExpr = stripConversions(elementExpr.value());
  if (!baseExpr || !sameLhs(baseExpr, &trackedLhs)) {
    return true;
  }

  handled = true;

  const auto& baseType = baseExpr->type->getCanonicalType();
  if (!baseType.hasFixedRange()) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "unsupported always_comb element-select assignment base without fixed range: "
           << describeExpression(assignedLHS);
    failureReason = reason.str();
    return false;
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE

  int32_t selectedIndex = 0;
  const bool hasConstantIndex = getConstantInt32(elementExpr.selector(), selectedIndex);
  const auto& selectedType = elementExpr.type->getCanonicalType();
  auto elementWidth =
    getElementSelectAssignmentPackedWidth(*baseExpr->type, lhsBits.size());
  if (!elementWidth && hasConstantIndex && selectedType.isUnpackedArray() &&
      selectedType.hasFixedRange()) {
    // A fixed unpacked row occupies one contiguous slice of the flattened
    // storage. Its width includes all elements of the selected row.
    elementWidth = getRepresentableTypeBitWidth(selectedType);
  }
  if ((!elementWidth || !*elementWidth) &&
      !selectsNonBitstreamUnpackedElement(*baseExpr->type)) {
    elementWidth = getIntegralExpressionBitWidth(assignedLHS); // LCOV_EXCL_LINE
  } // LCOV_EXCL_LINE
  if (!elementWidth || !*elementWidth) {
    std::ostringstream reason;
    reason << "unable to resolve always_comb element-select assignment width for "
           << describeExpression(assignedLHS);
    failureReason = reason.str();
    return false;
  }

  const auto arrayWidth = static_cast<size_t>(baseType.getFixedRange().width());
  const auto totalSelectedWidth = static_cast<size_t>(*elementWidth) * arrayWidth;
  if (lhsBits.size() < totalSelectedWidth || dataBits.size() != lhsBits.size()) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "width mismatch while lowering always_comb element-select assignment for "
           << describeExpression(assignedLHS);
    failureReason = reason.str();
    return false;
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE

  const auto selectedElementWidth = static_cast<size_t>(*elementWidth);
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto elementSourceRange = getSourceRange(assignedLHS);

  auto getCurrentBits = [&](size_t offset) {
    std::vector<SNLBitNet*> currentBits(
      dataBits.begin() + static_cast<std::ptrdiff_t>(offset), // LCOV_EXCL_LINE - lcov artifact
      dataBits.begin() + static_cast<std::ptrdiff_t>(offset + selectedElementWidth));
    return currentBits;
  };

  auto updateSlice =
    [&](size_t offset, SNLBitNet* selectBit, const std::vector<SNLBitNet*>& candidateBits) {
    auto currentBits = getCurrentBits(offset);
    if (selectedElementWidth > 1 && selectBit != const0 && selectBit != const1) {
      std::vector<SNLBitNet*> updatedBits; // LCOV_EXCL_LINE - shadowed compatibility fallback
      // LCOV_EXCL_START
      if (!createMux2Instance(
            design,
            selectBit,
            currentBits,
            candidateBits,
            updatedBits,
            elementSourceRange)) {
        throw SNLSVInternalError(
          "Internal error: failed to build wide mux for always_comb element-select assignment");
      }
      // LCOV_EXCL_STOP
      std::copy( // LCOV_EXCL_LINE
        updatedBits.begin(), // LCOV_EXCL_LINE
        updatedBits.end(), // LCOV_EXCL_LINE
        dataBits.begin() + static_cast<std::ptrdiff_t>(offset));
      return true;
    }
    for (size_t elemBit = 0; elemBit < selectedElementWidth; ++elemBit) {
      auto* candidateBit = candidateBits[elemBit];
      if (selectBit == const1) {
        dataBits[offset + elemBit] = candidateBit;
        continue;
      }
      if (selectBit == const0 || dataBits[offset + elemBit] == candidateBit) {
        continue;
      }
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, elementSourceRange);
      createMux2Instance(
        design,
        selectBit,
        dataBits[offset + elemBit],
        candidateBit,
        outBit,
        elementSourceRange);
      dataBits[offset + elemBit] = outBit;
    }
    return true;
  };

  if (hasConstantIndex) {
    const auto translated = baseType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 || translated >= static_cast<int32_t>(baseType.getFixedRange().width())) {
      std::ostringstream reason;
      reason << "constant element-select index out of range in always_comb assignment: "
             << describeExpression(assignedLHS);
      failureReason = reason.str();
      return false;
    }
    const auto offset = static_cast<size_t>(translated) * selectedElementWidth;
    auto currentBits = getCurrentBits(offset);
    std::vector<SNLBitNet*> assignedBits;
    if (!buildCombinationalAssignBits(
          design,
          action,
          selectedElementWidth,
          assignedBits,
          assignmentActionRequiresCurrentBits(action) ? &currentBits : nullptr,
          failureReason)) {
      return false;
    }
    if (!updateSlice(offset, const1, assignedBits)) {
      return false;
    }
    return true;
  }

  auto selectorWidth = getIntegralExpressionBitWidth(elementExpr.selector());
  if (!selectorWidth || !*selectorWidth) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "unable to resolve dynamic index width in always_comb assignment LHS: "
           << describeExpression(assignedLHS);
    failureReason = reason.str();
    return false;
    // LCOV_EXCL_STOP
  }

  std::vector<SNLBitNet*> selectorBits;
  if (!resolveExpressionBits(
        design,
        elementExpr.selector(),
        static_cast<size_t>(*selectorWidth),
        selectorBits) ||
      selectorBits.size() != static_cast<size_t>(*selectorWidth)) {
    // Dynamic element-select selectors that reach this fallback are
    // bit-resolvable in current parser-backed flows after earlier width
    // screening succeeds.
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "unable to resolve dynamic index bits in always_comb assignment LHS: "
           << describeExpression(assignedLHS);
    failureReason = reason.str();
    return false;
    // LCOV_EXCL_STOP
  }

  std::optional<std::vector<SNLBitNet*>> sharedAssignedBits;
  const bool needsCurrentBits = assignmentActionRequiresCurrentBits(action);
  int32_t index = baseType.getFixedRange().right;
  const int32_t end = baseType.getFixedRange().left;
  const int32_t step = index <= end ? 1 : -1;
  while (index != end + step) {
    const auto translated = baseType.getFixedRange().translateIndex(index);
    if (translated >= 0 && translated < static_cast<int32_t>(baseType.getFixedRange().width())) {
      auto* equalsIndexBit = buildSelectorEqualsIndexBit(
        design,
        selectorBits,
        index,
        elementSourceRange);
      // LCOV_EXCL_START
      if (!equalsIndexBit) {
        failureReason =
          "failed to build selector decode while lowering always_comb element-select assignment";
        return false;
      }
      // LCOV_EXCL_STOP
      const auto offset = static_cast<size_t>(translated) * selectedElementWidth;
      auto currentBits = getCurrentBits(offset);
      std::vector<SNLBitNet*> assignedBits;
      if (sharedAssignedBits) {
        assignedBits = *sharedAssignedBits;
      } else if (!buildCombinationalAssignBits(
            design,
            action,
            selectedElementWidth,
            assignedBits,
            needsCurrentBits ? &currentBits : nullptr,
            failureReason)) {
        return false;
      }
      if (!needsCurrentBits && !sharedAssignedBits) {
        sharedAssignedBits = assignedBits;
      }
      if (!updateSlice(offset, equalsIndexBit, assignedBits)) {
        return false; // LCOV_EXCL_LINE
      }
    }
    index += step;
  }

  return true;
}

bool SNLSVConstructorImpl::tryApplyCombinationalRangeSelectAssignmentForLhs(
  SNLDesign* design,
  const Expression& assignedLHS,
  const Expression& trackedLhs,
  const AssignAction& action,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled) {
  handled = false;

  const auto* strippedAssignedLHS = stripConversions(assignedLHS);
  if (!strippedAssignedLHS ||
      strippedAssignedLHS->kind != slang::ast::ExpressionKind::RangeSelect) {
    return true;
  }

  const auto& rangeExpr =
    strippedAssignedLHS->as<slang::ast::RangeSelectExpression>();
  const auto* baseExpr = stripConversions(rangeExpr.value());
  if (!baseExpr || !sameLhs(baseExpr, &trackedLhs)) {
    return true;
  }
  handled = true;

  const auto& baseType = baseExpr->type->getCanonicalType();
  if (!baseType.hasFixedRange()) {
    // LCOV_EXCL_START
    // Range-select lowering reaches this helper only after Slang has
    // produced a representable fixed-range selection. Dynamic/non-fixed
    // range bases are rejected earlier during semantic analysis.
    failureReason = formatDescribedFailure(
      "unsupported always_comb range-select assignment base without fixed range: ",
      describeExpression(assignedLHS));
    return false;
    // LCOV_EXCL_STOP
  }

  auto selectedWidth = getRepresentableExpressionBitWidth(assignedLHS);
  if (!selectedWidth || !*selectedWidth) {
    // LCOV_EXCL_START
    // Valid parser-backed range-select LHS expressions always carry a
    // representable positive bit width before this fallback is entered.
    failureReason = formatDescribedFailure(
      "unable to resolve always_comb range-select assignment width for ",
      describeExpression(assignedLHS));
    return false;
    // LCOV_EXCL_STOP
  }

  const auto arrayWidth = static_cast<size_t>(baseType.getFixedRange().width());
  if (arrayWidth == 0 || lhsBits.size() != dataBits.size() || lhsBits.size() % arrayWidth != 0) {
    // LCOV_EXCL_START
    // Internal consistency guard after earlier width-normalization: the
    // tracked LHS/data vectors are built from the same selection and the
    // fixed-range base width is required to divide the tracked bit count.
    failureReason = formatDescribedFailure(
      "width mismatch while lowering always_comb range-select assignment for ",
      describeExpression(assignedLHS));
    return false;
    // LCOV_EXCL_STOP
  }
  const auto elementWidth = lhsBits.size() / arrayWidth;
  if (elementWidth == 0 || *selectedWidth % elementWidth != 0) {
    // LCOV_EXCL_START
    // Another post-validation guard: a legal fixed-range selection width
    // is expected to be an integer multiple of the computed element width.
    failureReason = formatDescribedFailure(
      "unable to resolve always_comb range-select element width for ",
      describeExpression(assignedLHS));
    return false;
    // LCOV_EXCL_STOP
  }

  std::vector<SNLBitNet*> assignedBits;
  const bool needsCurrentBits = assignmentActionRequiresCurrentBits(action);
  if (!needsCurrentBits) {
    if (!buildCombinationalAssignBits(
          design,
          action,
          *selectedWidth,
          assignedBits,
          nullptr,
          failureReason)) {
      return false;
    }
  }
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto assignedSourceRange = getSourceRange(assignedLHS);

  const auto sliceElements = *selectedWidth / elementWidth;
  const bool ascending = !baseType.getFixedRange().isDescending();
  const auto collectSliceOffsets =
    [&](int64_t lowestIndex, std::vector<size_t>& offsets) {
      offsets.clear();
      offsets.reserve(*selectedWidth);
      for (size_t elem = 0; elem < sliceElements; ++elem) {
        const auto position = ascending ? sliceElements - 1 - elem : elem;
        const int64_t elemIndex = lowestIndex + static_cast<int64_t>(position);
        if (elemIndex < std::numeric_limits<int32_t>::min() ||
            elemIndex > std::numeric_limits<int32_t>::max()) {
          return false; // LCOV_EXCL_LINE
        }
        const auto translated =
          baseType.getFixedRange().translateIndex(static_cast<int32_t>(elemIndex));
        if (translated < 0 || translated >= static_cast<int32_t>(arrayWidth)) {
          return false;
        }
        const auto offset = static_cast<size_t>(translated) * elementWidth;
        if (offset + elementWidth > dataBits.size()) {
          return false; // LCOV_EXCL_LINE
        }
        for (size_t bit = 0; bit < elementWidth; ++bit) {
          offsets.push_back(offset + bit);
        }
      }
      return offsets.size() == *selectedWidth;
    };
  const auto applySliceOffsets =
    [&](const std::vector<size_t>& sliceOffsets, SNLBitNet* selectBit) {
      std::vector<SNLBitNet*> currentBits;
      std::vector<SNLBitNet*> sliceAssignedBits;
      const auto* candidateBits = &assignedBits;
      if (needsCurrentBits) {
        currentBits.reserve(sliceOffsets.size());
        for (const auto offset : sliceOffsets) {
          currentBits.push_back(dataBits[offset]);
        }
        if (!buildCombinationalAssignBits(
              design,
              action,
              sliceOffsets.size(),
              sliceAssignedBits,
              &currentBits,
              failureReason)) {
          return false;
        }
        candidateBits = &sliceAssignedBits;
      }
      for (size_t bit = 0; bit < sliceOffsets.size(); ++bit) {
        const auto offset = sliceOffsets[bit];
        auto* candidateBit = (*candidateBits)[bit];
        if (selectBit == const0 || dataBits[offset] == candidateBit) {
          continue;
        }
        if (selectBit == const1) {
          dataBits[offset] = candidateBit;
          continue;
        }
        auto* outBit = SNLScalarNet::create(design);
        annotateSourceInfo(outBit, assignedSourceRange);
        createMux2Instance(
          design,
          selectBit,
          dataBits[offset],
          candidateBit,
          outBit,
          assignedSourceRange);
        dataBits[offset] = outBit;
      }
      return true;
    };

  int32_t left = 0;
  int32_t right = 0;
  int64_t lsbIndex = 0;
  switch (rangeExpr.getSelectionKind()) {
    case slang::ast::RangeSelectionKind::Simple: {
      if (!getConstantInt32(rangeExpr.left(), left) ||
          !getConstantInt32(rangeExpr.right(), right)) {
        // LCOV_EXCL_START
        // Slang rejects non-constant simple part-select bounds before
        // lowering, so this branch is retained only as a defensive fallback.
        failureReason = formatDescribedFailure(
          "unable to resolve constant range-select bounds in always_comb assignment: ",
          describeExpression(assignedLHS));
        return false;
        // LCOV_EXCL_STOP
      }
      lsbIndex = std::min(left, right);
      break;
    }
    case slang::ast::RangeSelectionKind::IndexedUp:
    case slang::ast::RangeSelectionKind::IndexedDown: {
      if (!getConstantInt32(rangeExpr.right(), right) || right <= 0) {
        // LCOV_EXCL_START
        // Likewise, Slang enforces constant positive indexed-part-select
        // widths during semantic analysis before constructor lowering.
        failureReason = formatDescribedFailure(
          "unable to resolve constant indexed range-select bounds in always_comb assignment: ",
          describeExpression(assignedLHS));
        return false;
        // LCOV_EXCL_STOP
      }

      if (getConstantInt32(rangeExpr.left(), left)) {
        lsbIndex = static_cast<int64_t>(left);
        if (rangeExpr.getSelectionKind() ==
            slang::ast::RangeSelectionKind::IndexedDown) {
          lsbIndex -= static_cast<int64_t>(sliceElements - 1);
        }
        break;
      }

      auto selectorWidth = getIntegralExpressionBitWidth(rangeExpr.left());
      if (!selectorWidth || !*selectorWidth) {
        // LCOV_EXCL_START
        // Dynamic indexed range-select bases that survive semantic
        // analysis are integral and carry a positive width before this
        // fallback is entered.
        failureReason = formatDescribedFailure(
          "unable to resolve dynamic indexed range-select base width in always_comb assignment: ",
          describeExpression(assignedLHS));
        return false;
        // LCOV_EXCL_STOP
      }

      std::vector<SNLBitNet*> selectorBits;
      if (!resolveExpressionBits(
            design,
            rangeExpr.left(),
            static_cast<size_t>(*selectorWidth),
            selectorBits) ||
          selectorBits.size() != static_cast<size_t>(*selectorWidth)) {
        // Dynamic indexed range-select bases that survive semantic
        // analysis are bit-resolvable before this fallback is entered.
        // LCOV_EXCL_START
        failureReason = formatDescribedFailure(
          "unable to resolve dynamic indexed range-select base bits in always_comb assignment: ",
          describeExpression(assignedLHS));
        return false;
        // LCOV_EXCL_STOP
      }

      bool sawValidCandidate = false;
      int32_t index = baseType.getFixedRange().right;
      const int32_t end = baseType.getFixedRange().left;
      const int32_t step = index <= end ? 1 : -1;
      while (index != end + step) {
        int64_t candidateLsbIndex = static_cast<int64_t>(index);
        if (rangeExpr.getSelectionKind() ==
            slang::ast::RangeSelectionKind::IndexedDown) {
          candidateLsbIndex -= static_cast<int64_t>(sliceElements - 1);
        }

        std::vector<size_t> candidateOffsets;
        if (!collectSliceOffsets(candidateLsbIndex, candidateOffsets)) {
          index += step;
          continue;
        }
        sawValidCandidate = true;

        auto* equalsIndexBit = buildSelectorEqualsIndexBit(
          design,
          selectorBits,
          index,
          assignedSourceRange);
        if (!equalsIndexBit) {
          failureReason =
            "failed to build dynamic indexed range-select decode while lowering always_comb assignment"; // LCOV_EXCL_LINE
          return false; // LCOV_EXCL_LINE
        }
        if (!applySliceOffsets(candidateOffsets, equalsIndexBit)) {
          return false;
        }
        index += step;
      }

      if (!sawValidCandidate) {
        // Current parser-backed indexed range-select forms are range-checked
        // before this late fallback is entered, so a complete lack of valid
        // candidate offsets is kept only as defensive reporting.
        // LCOV_EXCL_START
        failureReason = formatDescribedFailure(
          "dynamic indexed range-select out of range in always_comb assignment: ",
          describeExpression(assignedLHS));
        return false;
        // LCOV_EXCL_STOP
      }
      return true;
    }
  }

  std::vector<size_t> sliceOffsets;
  if (!collectSliceOffsets(lsbIndex, sliceOffsets)) {
    failureReason = formatDescribedFailure(
      "constant range-select out of range in always_comb assignment: ",
      describeExpression(assignedLHS));
    return false;
  }

  if (!applySliceOffsets(sliceOffsets, const1)) {
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::tryApplyCombinationalFixedSubAssignmentForLhs(
  SNLDesign* design,
  const Expression& assignedLHS,
  const Expression& trackedLhs,
  const AssignAction& action,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled) {
  handled = false;
  if (!isTrackedSelectionSubLhsOf(&assignedLHS, &trackedLhs)) {
    // LCOV_EXCL_START
    // With subtree summaries enabled, unrelated assignments are skipped
    // before this fixed-selection helper is reached. Keep the fallback for
    // alternate parser flows.
    return true;
    // LCOV_EXCL_STOP
  }
  handled = true;

  // Selection positions describe storage, independently of its current
  // value. Resolving LHS bits as an expression can substitute input-formal
  // copies or replay values, losing their correspondence with lhsBits.
  std::vector<size_t> selectedOffsets;
  if (hasDynamicSelectionInLHS(assignedLHS) ||
      !collectProceduralAssignmentOffsets(
        assignedLHS, trackedLhs, lhsBits.size(), selectedOffsets) ||
      selectedOffsets.empty()) {
    // Non-integral unpacked members retain their storage-net mapping.
    selectedOffsets.clear();
    std::vector<SNLBitNet*> selectedLhsBits;
    {
      const auto* savedActiveProceduralReplayLHS = activeProceduralReplayLHS_;
      const auto* savedActiveProceduralReplayBits = activeProceduralReplayBits_;
      auto* savedActiveProceduralReplayEnv = activeProceduralReplayEnv_;
      activeProceduralReplayLHS_ = nullptr;
      activeProceduralReplayBits_ = nullptr;
      activeProceduralReplayEnv_ = nullptr;
      const auto physicalLhsResolutionGuard = slang::ScopeGuard([&]() {
        activeProceduralReplayLHS_ = savedActiveProceduralReplayLHS;
        activeProceduralReplayBits_ = savedActiveProceduralReplayBits;
        activeProceduralReplayEnv_ = savedActiveProceduralReplayEnv;
      });
      if (!resolveAssignmentLHSBits(
            design,
            assignedLHS,
            selectedLhsBits,
            &failureReason)) {
        // LCOV_EXCL_START
        // collectAssignedLHSExpressions tracks selection bases before replay,
        // so parser-backed fixed sub-assignments resolve here or are rejected
        // earlier when collecting the tracked LHS.
        return false;
        // LCOV_EXCL_STOP
      }
    }
    if (selectedLhsBits.empty()) {
      // LCOV_EXCL_START
      // resolveAssignmentLHSBits only reports success with a non-empty bit
      // vector. Keep this guard for API invariants.
      failureReason = formatDescribedFailure(
        "empty always_comb sub-assignment LHS: ",
        describeExpression(assignedLHS));
      return false;
      // LCOV_EXCL_STOP
    }

    std::unordered_map<SNLBitNet*, size_t> lhsBitOffsets;
    lhsBitOffsets.reserve(lhsBits.size());
    for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
      if (lhsBits[bit]) {
        lhsBitOffsets.emplace(lhsBits[bit], bit);
      }
    }

    selectedOffsets.reserve(selectedLhsBits.size());
    for (auto* selectedBit : selectedLhsBits) {
      const auto found = lhsBitOffsets.find(selectedBit);
      if (found == lhsBitOffsets.end()) {
        handled = false;
        return true;
      }
      selectedOffsets.push_back(found->second);
    }
  }

  std::vector<SNLBitNet*> currentSelectedBits;
  // LCOV_EXCL_START
  // Legal selected compound assignments are normally handled by the
  // element/range assignment helpers before reaching this fixed-subset
  // fallback; keep the path for more complex static sub-LHS shapes.
  if (assignmentActionRequiresCurrentBits(action)) {
    currentSelectedBits.reserve(selectedOffsets.size());
    for (const auto offset : selectedOffsets) {
      currentSelectedBits.push_back(dataBits[offset]);
    }
  }
  // LCOV_EXCL_STOP

  std::vector<SNLBitNet*> assignedBits;
  if (!buildCombinationalAssignBits(
        design,
        action,
        selectedOffsets.size(),
        assignedBits,
        assignmentActionRequiresCurrentBits(action) ? &currentSelectedBits : nullptr,
        failureReason)) {
    return false;
  }
  if (assignedBits.size() != selectedOffsets.size()) {
    // LCOV_EXCL_START
    // buildCombinationalAssignBits is called with selectedOffsets.size()
    // as the target width, so a successful result has the requested width.
    failureReason = formatDescribedFailure(
      "width mismatch while lowering always_comb sub-assignment for ",
      describeExpression(assignedLHS));
    return false;
    // LCOV_EXCL_STOP
  }

  for (size_t bit = 0; bit < selectedOffsets.size(); ++bit) {
    dataBits[selectedOffsets[bit]] = assignedBits[bit];
  }
  return true;
}

const std::vector<SNLBitNet*>& SNLSVConstructorImpl::getActiveProceduralReplayValue(
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& lhsBits) const {
  // The value a read of the tracked variable observes when assignment
  // scheduling is preserved: its stored value, updated by blocking writes
  // only. Writes scheduled so far by non-blocking assignments are not in it.
  const slang::ast::ValueSymbol* symbol = nullptr;
  if (activeProceduralReplayEnv_ && tryGetRootValueSymbolReference(trackedLhs, symbol)) {
    auto found = activeProceduralReplayEnv_->find(symbol);
    if (found != activeProceduralReplayEnv_->end()) {
      return found->second;
    }
  }
  return lhsBits;
}

bool SNLSVConstructorImpl::applyCombinationalConcatenationAssignment(
  SNLDesign* design,
  const AssignAction& action,
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols,
  bool preserveAssignmentScheduling,
  std::string& failureReason) {
  std::vector<const Expression*> leaves;
  if (!appendFlattenedConcatenationLHSExpressions(*action.lhs, leaves)) {
    return false; // LCOV_EXCL_LINE: Slang concatenation operands are non-null.
  }
  const auto* savedLhs = activeProceduralReplayLHS_;
  const auto* savedBits = activeProceduralReplayBits_;
  activeProceduralReplayLHS_ = &trackedLhs;
  activeProceduralReplayBits_ = &dataBits;
  // Non-blocking RHS reads observe the active value, not earlier scheduled
  // writes accumulated in dataBits. The replay environment retains that
  // active value when the block also contains blocking assignments.
  if (preserveAssignmentScheduling && !assignmentUpdatesActiveProceduralValue(action)) {
    activeProceduralReplayBits_ = &getActiveProceduralReplayValue(trackedLhs, lhsBits);
  }
  const auto guard = slang::ScopeGuard([&]() {
    activeProceduralReplayLHS_ = savedLhs;
    activeProceduralReplayBits_ = savedBits;
  });
  const auto width = getRepresentableExpressionBitWidth(*action.lhs);
  size_t leafBitCount = 0;
  for (const auto* leaf : leaves) {
    const auto leafWidth = getRepresentableExpressionBitWidth(*leaf);
    if (!leafWidth) {
      // LCOV_EXCL_START
      // Slang requires integral, fixed-width procedural concatenation leaves.
      failureReason = "unable to determine procedural concatenation leaf width";
      return false;
      // LCOV_EXCL_STOP
    }
    leafBitCount += *leafWidth;
  }
  if (!width || leafBitCount != *width) {
    failureReason = "unsupported duplicate procedural concatenation assignment leaf";
    return false;
  }
  std::vector<SNLBitNet*> currentBits;
  std::vector<SNLBitNet*> assignedBits;
  if (!width ||
      (assignmentActionRequiresCurrentBits(action) &&
       !resolveExpressionBits(design, *action.lhs, *width, currentBits)) ||
      !buildCombinationalAssignBits(design, action, *width, assignedBits,
        assignmentActionRequiresCurrentBits(action) ? &currentBits : nullptr,
        failureReason)) {
    return false;
  }
  // Evaluate the complete RHS before updating any leaf. Compound operators
  // likewise operate on the complete concatenated current value.
  size_t offset = 0;
  for (const auto* leaf : leaves) {
    const auto leafWidth = getRepresentableExpressionBitWidth(*leaf);
    if (!leafWidth || offset + *leafWidth > assignedBits.size()) {
      // LCOV_EXCL_START
      // Leaf widths were validated above; successful RHS lowering supplies
      // their total width, so each slice fits within assignedBits.
      failureReason = "unable to determine procedural concatenation leaf width";
      return false;
      // LCOV_EXCL_STOP
    }
    AssignAction leafAction = action;
    leafAction.lhs = leaf;
    leafAction.compoundOp.reset();
    leafAction.evaluatedBits = std::vector<SNLBitNet*>(
      assignedBits.begin() + offset, assignedBits.begin() + offset + *leafWidth);
    offset += *leafWidth;
    const bool targetsTracked = sameLhs(leaf, &trackedLhs) ||
      isTrackedSelectionSubLhsOf(leaf, &trackedLhs);
    if (!targetsTracked) {
      if (replaySymbols &&
          (!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action))) {
        bool handled = false;
        if (!applyCombinationalAssignmentToReplaySymbol(
              design, *leaf, leafAction, *replaySymbols, failureReason, handled)) {
          return false;
        }
      }
      continue;
    }
    if (sameLhs(leaf, &trackedLhs)) {
      dataBits = *leafAction.evaluatedBits;
    } else {
      bool handled = false;
      if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
            design, *leaf, trackedLhs, leafAction, lhsBits, dataBits, failureReason, handled) ||
          (!handled && !tryApplyCombinationalElementSelectAssignmentForLhs(
            design, *leaf, trackedLhs, leafAction, lhsBits, dataBits, failureReason, handled)) ||
          (!handled && !tryApplyCombinationalRangeSelectAssignmentForLhs(
            design, *leaf, trackedLhs, leafAction, lhsBits, dataBits, failureReason, handled)) ||
          (!handled && !tryApplyCombinationalFixedSubAssignmentForLhs(
            design, *leaf, trackedLhs, leafAction, lhsBits, dataBits, failureReason, handled))) {
        return false;
      }
      if (!handled) {
        // LCOV_EXCL_START
        // targetsTracked requires a selection rooted at trackedLhs; the
        // element, range and fixed-subassignment handlers cover those forms.
        failureReason = "unsupported procedural concatenation leaf: " + describeExpression(*leaf);
        return false;
        // LCOV_EXCL_STOP
      }
    }
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (activeProceduralReplayEnv_ &&
        (!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
        tryGetRootValueSymbolReference(trackedLhs, symbol)) {
      (*activeProceduralReplayEnv_)[symbol] = dataBits;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::canUseReplayBitsAsAutomaticLocalLHS(
  bool wholeLHS,
  bool automaticLocal,
  bool hasReplayBits) const {
  return wholeLHS && automaticLocal && hasReplayBits;
}

bool SNLSVConstructorImpl::applyCombinationalAssignmentToReplaySymbol(
  SNLDesign* design,
  const Expression& assignedLHS,
  const AssignAction& action,
  const std::unordered_set<const slang::ast::ValueSymbol*>& replaySymbols,
  std::string& failureReason,
  bool& handled) {
  handled = false;
  if (!activeProceduralReplayEnv_) {
    return true; // LCOV_EXCL_LINE: callers only use replay handling with an active environment.
  }

  const auto* replayLhs = getTrackedAlwaysCombLHS(&assignedLHS);
  const slang::ast::ValueSymbol* replaySymbol = nullptr;
  if (!replayLhs ||
      !tryGetRootValueSymbolReference(*replayLhs, replaySymbol) ||
      !replaySymbols.contains(replaySymbol)) {
    return true; // LCOV_EXCL_LINE: callers prefilter replay candidate symbols.
  }

  std::vector<SNLBitNet*> replayLhsBits;
  auto found = activeProceduralReplayEnv_->find(replaySymbol);
  const bool useAutomaticLocalReplayLhs =
    canUseReplayBitsAsAutomaticLocalLHS(
      sameLhs(&assignedLHS, replayLhs),
      replaySymbol->kind == slang::ast::SymbolKind::Variable &&
        replaySymbol->as<slang::ast::VariableSymbol>().lifetime ==
          slang::ast::VariableLifetime::Automatic,
      found != activeProceduralReplayEnv_->end() &&
        !found->second.empty());
  // A replay entry is the current value of a whole automatic-local LHS.
  // Resolving that source expression first would materialize an unused
  // stable net for a value whose successive versions exist only in replay.
  if (useAutomaticLocalReplayLhs) {
    replayLhsBits = found->second;
  } else if (!resolveAssignmentLHSBits(
               design,
               *replayLhs,
               replayLhsBits,
               &failureReason,
               true)) {
    return false; // LCOV_EXCL_LINE: replay LHS came from a resolved assignment.
  }
  if (replayLhsBits.empty()) {
    return true; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> replayBits = replayLhsBits;
  if (found != activeProceduralReplayEnv_->end() &&
      found->second.size() == replayLhsBits.size()) {
    replayBits = found->second;
  }

  bool clippedWriteHandled = false;
  if (!tryApplyOutOfRangeConstantWrite(design, assignedLHS, *replayLhs, action,
        replayLhsBits, replayBits, failureReason, clippedWriteHandled)) return false;
  if (clippedWriteHandled) {
    (*activeProceduralReplayEnv_)[replaySymbol] = std::move(replayBits);
    handled = true;
    return true;
  }

  if (sameLhs(&assignedLHS, replayLhs)) {
    std::vector<SNLBitNet*> assignedBits;
    if (!buildCombinationalAssignBits(
          design,
          action,
          replayLhsBits.size(),
          assignedBits,
          &replayBits,
          failureReason)) {
      return false; // LCOV_EXCL_LINE: replay assignment action was already accepted.
    }
    if (assignedBits.size() != replayLhsBits.size()) {
      // LCOV_EXCL_START
      // buildCombinationalAssignBits is requested at replayLhsBits width.
      failureReason = formatDescribedFailure(
        "width mismatch while replaying always_comb assignment for ",
        describeExpression(assignedLHS));
      return false;
      // LCOV_EXCL_STOP
    }
    (*activeProceduralReplayEnv_)[replaySymbol] = std::move(assignedBits);
    handled = true;
    return true;
  }

  bool subHandled = false;
  if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
        design,
        assignedLHS,
        *replayLhs,
        action,
        replayLhsBits,
        replayBits,
        failureReason,
        subHandled)) {
    return false; // LCOV_EXCL_LINE: sub-LHS was already resolved for replay.
  }
  if (!subHandled &&
      !tryApplyCombinationalElementSelectAssignmentForLhs(
        design,
        assignedLHS,
        *replayLhs,
        action,
        replayLhsBits,
        replayBits,
        failureReason,
        subHandled)) {
    return false; // LCOV_EXCL_LINE: sub-LHS was already resolved for replay.
  }
  if (!subHandled &&
      !tryApplyCombinationalRangeSelectAssignmentForLhs(
        design,
        assignedLHS,
        *replayLhs,
        action,
        replayLhsBits,
        replayBits,
        failureReason,
        subHandled)) {
    return false; // LCOV_EXCL_LINE: sub-LHS was already resolved for replay.
  }
  if (!subHandled &&
      !tryApplyCombinationalFixedSubAssignmentForLhs(
        design,
        assignedLHS,
        *replayLhs,
        action,
        replayLhsBits,
        replayBits,
        failureReason,
        subHandled)) {
    return false; // LCOV_EXCL_LINE: fixed-subassignment replay uses an already resolved LHS.
  }
  if (subHandled) {
    (*activeProceduralReplayEnv_)[replaySymbol] = std::move(replayBits);
    handled = true;
  }
  return true;
}

bool SNLSVConstructorImpl::mergeProceduralReplayEnvs(
  SNLDesign* design,
  SNLBitNet* selectBit,
  const ProceduralReplayEnv& falseEnv,
  const ProceduralReplayEnv& trueEnv,
  ProceduralReplayEnv& mergedEnv,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string& failureReason,
  const slang::ast::ValueSymbol* externallyMergedSymbol,
  const std::vector<SNLBitNet*>* externallyMergedBits,
  PendingReplayValues* pendingValues,
  const std::unordered_set<const slang::ast::ValueSymbol*>* nonWholeWrites) {
  mergedEnv = falseEnv;
  for (const auto* symbol : symbolsInDeclarationOrder(trueEnv)) {
    const auto& trueBits = trueEnv.at(symbol);
    if (symbol == externallyMergedSymbol) {
      continue;
    }
    auto falseFound = falseEnv.find(symbol);
    const bool hasPending = pendingValues && pendingValues->contains(symbol);
    if (falseFound == falseEnv.end() && !hasPending) {
      mergedEnv[symbol] = trueBits;
      continue;
    }

    const auto falseWidth = hasPending ? pendingValues->at(symbol).width() : falseFound->second.size();
    if (falseWidth != trueBits.size()) {
      std::ostringstream reason;
      reason << "width mismatch while merging always_comb replay symbol '"
             << std::string(symbol->name) << "'"
             << " (false_width=" << falseWidth
             << ", true_width=" << trueBits.size() << ")";
      failureReason = reason.str();
      return false;
    }
    if (!hasPending && falseFound->second == trueBits) {
      continue;
    }
    // Only a case's private merge accumulator may own these selections.
    // It is never an active replay environment: arms and match expressions
    // read incoming values, and the case materializes before publishing it.
    // No placeholders or pending values enter the expression caches.
    const auto& type = symbol->getType().getCanonicalType();
    // Integral values are already fully typed and in replay bit order.
    // Never infer completeness from a changed slice or the observed width.
    const bool completeValue = pendingValues && type.isIntegral() && !trueBits.empty() &&
      type.getBitWidth() == trueBits.size() &&
      (type.isScalar() || (nonWholeWrites && !nonWholeWrites->contains(symbol))) &&
      std::all_of(trueBits.begin(), trueBits.end(), [](auto* bit) { return bit; }) &&
      (hasPending || std::all_of(falseFound->second.begin(), falseFound->second.end(),
        [](auto* bit) { return bit; }));
    if (pendingValues && completeValue) {
      auto no = hasPending ? std::move(pendingValues->at(symbol)) :
        PendingMuxSelection(falseFound->second);
      (*pendingValues)[symbol] = mergeMuxSelection(design, selectBit,
        std::move(no), PendingMuxSelection(trueBits), sourceRange);
      mergedEnv.erase(symbol);
      continue;
    }
    // Type and whole-write eligibility stay fixed within a case, and
    // accepted eager arms contain complete values. Once pending, a symbol
    // therefore remains eligible above (width mismatches already return).
    // Keep this flush as a defensive backstop for future replay callers.
    if (hasPending) {
      mergedEnv[symbol] = materializeMuxSelection(design, pendingValues->at(symbol)); // LCOV_EXCL_LINE
      pendingValues->erase(symbol); // LCOV_EXCL_LINE
    }
    const auto& falseBits = mergedEnv.at(symbol);
    if (falseBits == trueBits) {
      mergedEnv[symbol] = falseBits;
      continue;
    }

    std::vector<SNLBitNet*> mergedBits;
    if (!createMux2Instance(
          design,
          selectBit,
          falseBits,
          trueBits,
          mergedBits,
          sourceRange,
          nullptr,
          true)) {
      // Width compatibility is checked above and createMux2Instance() is
      // total for the remaining replay merge inputs. This remains a
      // defensive backstop for future callers.
      // LCOV_EXCL_START
      std::ostringstream reason;
      reason << "unable to merge always_comb replay symbol '"
             << std::string(symbol->name) << "'";
      failureReason = reason.str();
      return false;
      // LCOV_EXCL_STOP
    }
    mergedEnv[symbol] = std::move(mergedBits);
  }
  if (externallyMergedSymbol && externallyMergedBits) {
    mergedEnv[externallyMergedSymbol] = *externallyMergedBits;
  }
  return true;
}
}  // namespace naja::NL::svconstructor
