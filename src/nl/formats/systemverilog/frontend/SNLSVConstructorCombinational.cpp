// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

#include <slang/ast/SystemSubroutine.h>

namespace naja::NL::svconstructor {

bool SNLSVConstructorImpl::buildCombinationalAssignBits(
  SNLDesign* design,
  const AssignAction& action,
  size_t targetWidth,
  std::vector<SNLBitNet*>& assignedBits,
  const std::vector<SNLBitNet*>* currentBits,
  std::string& failureReason) {
  if (action.evaluatedBits) {
    assignedBits = *action.evaluatedBits;
    return assignedBits.size() == targetWidth;
  }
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

  if (action.stepDelta != 0) {
    if (!currentBits || currentBits->size() != targetWidth) {
      failureReason = // LCOV_EXCL_LINE: Step actions carry current bits; vector-update paths pre-evaluate their RHS.
        "unsupported increment/decrement assignment in always_comb without current LHS bits"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }

    auto sourceRange = action.rhs ? getSourceRange(*action.rhs) : std::optional<slang::SourceRange> {};
    return buildStepByOneBits(
      design,
      *currentBits,
      action.stepDelta,
      assignedBits,
      sourceRange);
  }
  if (!action.rhs) { // LCOV_EXCL_START
    failureReason = "missing RHS expression in always_comb assignment";
    return false;
  } // LCOV_EXCL_STOP

  const auto failCombinationalRhsResolution = [&]() {
    std::ostringstream reason;
    reason << "unable to resolve always_comb RHS bits for "
           << describeExpression(*action.rhs)
           << " (target_width=" << targetWidth << ")";
    failureReason = reason.str();
    return false;
  };

  const auto* savedActiveProceduralReplayLHS = activeProceduralReplayLHS_;
  const auto* savedActiveProceduralReplayBits = activeProceduralReplayBits_;
  if (action.lhs && currentBits && currentBits->size() == targetWidth) {
    activeProceduralReplayLHS_ = getTrackedProceduralReplayLHS(action.lhs);
    activeProceduralReplayBits_ = currentBits;
  }
  const auto activeProceduralReplayGuard = slang::ScopeGuard([&]() {
    activeProceduralReplayLHS_ = savedActiveProceduralReplayLHS;
    activeProceduralReplayBits_ = savedActiveProceduralReplayBits;
  });

  if (action.compoundOp) {
    if (!currentBits || currentBits->size() != targetWidth) {
      // Compound actions are replayed with current bits at the target width.
      // LCOV_EXCL_START
      failureReason =
        "unsupported compound assignment in always_comb without current LHS bits";
      return false;
      // LCOV_EXCL_STOP
    }

    const auto op = *action.compoundOp;
    const bool shiftLeft = op == slang::ast::BinaryOperator::LogicalShiftLeft ||
                           op == slang::ast::BinaryOperator::ArithmeticShiftLeft;
    if (shiftLeft || op == slang::ast::BinaryOperator::LogicalShiftRight ||
        op == slang::ast::BinaryOperator::ArithmeticShiftRight) {
      // Slang represents a compound assignment as LValueReference op RHS.
      // The count is self-determined: truncating it to the LHS width can
      // turn an oversized shift into a small (or zero) shift.
      const auto* rhs = stripConversions(*action.rhs);
      if (!rhs || rhs->kind != slang::ast::ExpressionKind::BinaryOp ||
          rhs->as<slang::ast::BinaryExpression>().op != op) {
        // Slang represents compound shifts as the matching binary operation.
        // LCOV_EXCL_START
        failureReason = "unsupported compound shift expression";
        return false;
        // LCOV_EXCL_STOP
      }
      const auto& count = rhs->as<slang::ast::BinaryExpression>().right();
      auto countWidth = getIntegralExpressionBitWidth(count);
      std::vector<SNLBitNet*> countBits;
      if (!countWidth || !resolveShiftAmountBits(
            design, count, *countWidth, countBits, &failureReason)) {
        return false;
      }
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
      const bool signExtend = op == slang::ast::BinaryOperator::ArithmeticShiftRight &&
                              action.lhs && action.lhs->type->isSigned();
      if (std::any_of(countBits.begin(), countBits.end(), [&](auto* bit) {
            return bit != const0 && bit != const1;
          })) {
        auto* output = targetWidth == 1
          ? static_cast<SNLNet*>(SNLScalarNet::create(design))
          : SNLBusNet::create(design, static_cast<NLID::Bit>(targetWidth - 1), 0);
        annotateSourceInfo(output, getSourceRange(*action.rhs));
        assignedBits = collectBits(output);
        return createShiftInstance(design, *currentBits, countBits, assignedBits,
          !shiftLeft, signExtend, getSourceRange(*action.rhs));
      }
      auto* fill = signExtend ? currentBits->back() : const0;
      assignedBits = *currentBits;
      for (size_t stage = 0; stage < countBits.size(); ++stage) {
        if (countBits[stage] == const0) {
          continue;
        }
        const auto distance = stage >= std::numeric_limits<size_t>::digits
          ? targetWidth : std::min(size_t {1} << stage, targetWidth);
        std::vector<SNLBitNet*> nextBits;
        nextBits.reserve(targetWidth);
        for (size_t bit = 0; bit < targetWidth; ++bit) {
          auto* shifted = fill;
          if (shiftLeft ? bit >= distance : distance < targetWidth - bit) {
            shifted = assignedBits[shiftLeft ? bit - distance : bit + distance];
          }
          auto* result = shifted;
          if (countBits[stage] != const1 && assignedBits[bit] != shifted) {
            result = SNLScalarNet::create(design); // LCOV_EXCL_LINE: Nonconstant counts return through the shift primitive above.
            createMux2Instance(design, countBits[stage], assignedBits[bit], shifted, // LCOV_EXCL_LINE
                               result, getSourceRange(*action.rhs)); // LCOV_EXCL_LINE
          }
          nextBits.push_back(result);
        }
        assignedBits = std::move(nextBits);
      }
      return true;
    }

    const Expression* compoundRhsExpr = action.rhs;
    std::vector<SNLBitNet*> rhsBits;
    bool usedCompoundUnknownLiteralFallback = false;
    UnknownLiteralKinds compoundUnknownKinds;
    const auto resolveCompoundRhs = [&](const Expression& rhsExpr) {
      rhsBits.clear();
      usedCompoundUnknownLiteralFallback = false;
      compoundUnknownKinds = {};
      if (resolveExpressionBits(design, rhsExpr, targetWidth, rhsBits) &&
          rhsBits.size() == targetWidth) {
        return true;
      }
      bool usedUnknownLiteralFallback = false;
      if (resolveUnknownLiteralBitsAsZero(
            design,
            rhsExpr,
            targetWidth,
            rhsBits,
            usedUnknownLiteralFallback,
            &compoundUnknownKinds) &&
          rhsBits.size() == targetWidth && // LCOV_EXCL_LINE: Four-state literals resolve in resolveExpressionBits before this legacy fallback.
          usedUnknownLiteralFallback) { // LCOV_EXCL_LINE
        usedCompoundUnknownLiteralFallback = true; // LCOV_EXCL_LINE
        return true; // LCOV_EXCL_LINE
      }
      return false;
    };
    const auto failureMark = functionFailures_.size();
    if (!resolveCompoundRhs(*compoundRhsExpr)) {
      const auto* strippedCompoundRhs = stripConversions(*action.rhs);
      if (action.lhs &&
          strippedCompoundRhs &&
          strippedCompoundRhs->kind == slang::ast::ExpressionKind::BinaryOp) {
        const auto& binaryExpr = strippedCompoundRhs->as<slang::ast::BinaryExpression>();
        if (binaryExpr.op == *action.compoundOp) {
          const Expression* recoveredCompoundRhs = nullptr;
          const auto tryRecoverCompoundOperand =
            [&](const Expression& lhsCandidate, const Expression& rhsCandidate) {
              std::vector<SNLBitNet*> replayBits;
              std::vector<SNLBitNet*> candidateBits;
              const bool lhsMatches =
                sameLhs(action.lhs, &lhsCandidate) ||
                (resolveActiveProceduralReplayBits(
                   lhsCandidate,
                   targetWidth,
                   replayBits) &&
                 replayBits.size() == targetWidth) ||
                (resolveExpressionBits(
                   design,
                   lhsCandidate,
                   targetWidth,
                   candidateBits) &&
                 candidateBits.size() == targetWidth &&
                 std::equal(
                   candidateBits.begin(),
                   candidateBits.end(),
                   currentBits->begin()));
              if (!lhsMatches || !resolveCompoundRhs(rhsCandidate)) {
                return false;
              }
              // LCOV_EXCL_START
              recoveredCompoundRhs = &rhsCandidate;
              return true;
              // LCOV_EXCL_STOP
            };
          if (!tryRecoverCompoundOperand(binaryExpr.left(), binaryExpr.right())) {
            tryRecoverCompoundOperand(binaryExpr.right(), binaryExpr.left());
          }
          if (!recoveredCompoundRhs) {
            const auto tryRecoverUnknownFallbackOperand =
              [&](const Expression& candidate) {
                std::vector<SNLBitNet*> probeBits;
                bool usedUnknownLiteralFallback = false;
                if (!resolveUnknownLiteralBitsAsZero(
                      design,
                      candidate,
                      targetWidth,
                      probeBits,
                      usedUnknownLiteralFallback) ||
                    probeBits.size() != targetWidth ||
                    !usedUnknownLiteralFallback) {
                  return false;
                }
                recoveredCompoundRhs = &candidate; // LCOV_EXCL_LINE: Four-state operands resolve before the legacy unknown-literal recovery.
                return true; // LCOV_EXCL_LINE
              };
            if (!tryRecoverUnknownFallbackOperand(binaryExpr.left())) {
              tryRecoverUnknownFallbackOperand(binaryExpr.right());
            }
          }
          if (!recoveredCompoundRhs) {
            std::vector<SNLBitNet*> probeBits;
            const auto canResolveSide = [&](const Expression& expr) {
              probeBits.clear();
              return resolveExpressionBits(design, expr, targetWidth, probeBits) &&
                     probeBits.size() == targetWidth;
            };
            const bool leftResolves = canResolveSide(binaryExpr.left());
            const bool rightResolves = canResolveSide(binaryExpr.right());
            if (!leftResolves && rightResolves) {
              recoveredCompoundRhs = &binaryExpr.right();
            } else if (leftResolves && !rightResolves) {
              recoveredCompoundRhs = &binaryExpr.left(); // LCOV_EXCL_LINE
            }
          }
          if (recoveredCompoundRhs && resolveCompoundRhs(*recoveredCompoundRhs)) {
            compoundRhsExpr = recoveredCompoundRhs;
          }
        }
      }
    }
    if (rhsBits.size() != targetWidth) {
      std::ostringstream reason;
      reason << "unable to resolve always_comb compound assignment RHS bits for "
             << describeExpression(*compoundRhsExpr)
             << " (target_width=" << targetWidth << ")";
      failureReason = reason.str();
      return false;
    }

    // Discard failed probes of Slang's synthetic LValueReference.
    functionFailures_.resize(failureMark);
    auto sourceRange = getSourceRange(*compoundRhsExpr);
    if (usedCompoundUnknownLiteralFallback) {
      reportWarning( // LCOV_EXCL_LINE: Legacy fallback warning; four-state RHS values resolve directly.
        "unknown_literal_always_comb_compound_assignment_rhs", // LCOV_EXCL_LINE
        formatUnknownLiteralWarning( // LCOV_EXCL_LINE
          "always_comb compound assignment RHS", // LCOV_EXCL_LINE
          compoundUnknownKinds), // LCOV_EXCL_LINE
        sourceRange); // LCOV_EXCL_LINE
    }
    if (*action.compoundOp == slang::ast::BinaryOperator::Add) {
      return addBitVectors(
        design,
        *currentBits,
        rhsBits,
        assignedBits,
        sourceRange);
    }
    if (*action.compoundOp == slang::ast::BinaryOperator::Subtract) {
      return subtractBitVectors(
        design,
        *currentBits,
        rhsBits,
        assignedBits,
        sourceRange);
    }
    if (*action.compoundOp == slang::ast::BinaryOperator::Multiply) {
      return multiplyBitVectors(
        design,
        *currentBits,
        rhsBits,
        assignedBits,
        sourceRange);
    }

    auto gateType = gateTypeFromBinary(*action.compoundOp);
    if (!gateType) {
      std::ostringstream reason;
      if (!activeCallSites_.empty()) {
        noteFunctionFailure(action.rhs->sourceRange, "compound assignment operator '" +
          std::string(slang::ast::OpInfo::getText(*action.compoundOp)) + "='");
      }
      reason << "unsupported compound assignment operator in always_comb: "
             << slang::ast::OpInfo::getText(*action.compoundOp);
      failureReason = reason.str();
      return false;
    }

    assignedBits.clear();
    assignedBits.reserve(targetWidth);
    for (size_t bitIndex = 0; bitIndex < targetWidth; ++bitIndex) {
      auto* outBit = getSingleBitNet(createBinaryGate(
        design,
        *gateType,
        (*currentBits)[bitIndex],
        rhsBits[bitIndex],
        nullptr,
        sourceRange));
      if (!outBit) {
        return false; // LCOV_EXCL_LINE
      }
      assignedBits.push_back(outBit);
    }
    return true;
  } // LCOV_EXCL_LINE

  if (hasActiveForLoopContext()) {
    const auto* strippedRhs = stripConversions(*action.rhs);
    if (strippedRhs && strippedRhs->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = strippedRhs->as<slang::ast::BinaryExpression>();
      if (binaryExpr.op == slang::ast::BinaryOperator::Multiply) {
        const auto checkLoopScaledOverflow =
          [&](const Expression& loopExpr, const Expression& factorExpr) {
          uint64_t factor = 0;
          if (!getConstantUnsigned(factorExpr, factor)) {
            return false;
          }
          std::optional<int64_t> loopValue = getActiveForLoopConstant(loopExpr);
          if (!loopValue) {
            loopValue = getActiveForLoopConstantFromSource(loopExpr);
          }
          if (!loopValue) {
            loopValue = getActiveForLoopConstantFromSource(*strippedRhs);
          }
          if (!loopValue || *loopValue <= 0) {
            return false;
          }
          const auto loopUnsigned = static_cast<uint64_t>(*loopValue);
          return factor > std::numeric_limits<uint64_t>::max() / loopUnsigned;
        };
        if (checkLoopScaledOverflow(binaryExpr.left(), binaryExpr.right()) ||
            checkLoopScaledOverflow(binaryExpr.right(), binaryExpr.left())) {
          return failCombinationalRhsResolution();
        }
      }
    }
  }

  bool usedUnknownLiteralFallback = false;
  UnknownLiteralKinds unknownKinds;
  if (action.rhs->kind != slang::ast::ExpressionKind::Conversion &&
      resolveActiveProceduralReplayBits(*action.rhs, targetWidth, assignedBits) &&
      assignedBits.size() == targetWidth) {
    return true;
  }
  if (action.rhs->kind != slang::ast::ExpressionKind::Conversion &&
      resolveStaticSelectableExpressionBits(design, *action.rhs, assignedBits) &&
      assignedBits.size() == targetWidth) {
    substituteFunctionArgumentBits(assignedBits);
    return true;
  }
  if ((!resolveExpressionBits(design, *action.rhs, targetWidth, assignedBits) ||
       assignedBits.size() != targetWidth) &&
      (!resolveUnknownLiteralBitsAsZero(
         design,
         *action.rhs,
         targetWidth,
         assignedBits,
         usedUnknownLiteralFallback,
         &unknownKinds) ||
       assignedBits.size() != targetWidth || !usedUnknownLiteralFallback)) { // LCOV_EXCL_LINE: Legacy unknown fallback cannot succeed after direct four-state resolution fails.
    return failCombinationalRhsResolution();
  } // LCOV_EXCL_LINE
  if (usedUnknownLiteralFallback) {
    reportWarning( // LCOV_EXCL_LINE: Legacy fallback warning; four-state RHS values resolve directly.
      "unknown_literal_always_comb_assignment_rhs", // LCOV_EXCL_LINE
      formatUnknownLiteralWarning("always_comb assignment RHS", unknownKinds), // LCOV_EXCL_LINE
      getSourceRange(*action.rhs)); // LCOV_EXCL_LINE
  }
  return true;
}

SNLNet* SNLSVConstructorImpl::createAnonymousNetForType(
  SNLDesign* design,
  const Type& type,
  const std::optional<slang::SourceRange>& sourceRange) const {
  SNLNet* net = nullptr;
  if (auto range = getRangeFromType(type); range && range->width() > 1) {
    net = SNLBusNet::create(
      design,
      static_cast<NLID::Bit>(range->left),
      static_cast<NLID::Bit>(range->right));
  } else {
    net = SNLScalarNet::create(design);
  }
  annotateSourceInfo(net, sourceRange);
  return net;
}

bool SNLSVConstructorImpl::assignBitsToNet(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& sourceBits,
  SNLNet* targetNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!targetNet) {
    return false; // LCOV_EXCL_LINE
  }
  auto targetBits = collectBits(targetNet);
  if (targetBits.size() != sourceBits.size()) {
    return false; // LCOV_EXCL_LINE: Argument nets and source bits use the same validated formal type width.
  }
  for (size_t i = 0; i < sourceBits.size(); ++i) {
    if (sourceBits[i] != targetBits[i]) {
      createAssignInstance(design, sourceBits[i], targetBits[i], sourceRange);
    }
  }
  return true;
}

bool SNLSVConstructorImpl::materializeSubroutineArgumentNet(
  SNLDesign* design,
  const slang::ast::FormalArgumentSymbol& formalArg,
  const Expression& callArg,
  SNLNet*& argumentNet) {
  argumentNet = nullptr;
  const auto argWidth = getValueSymbolBitWidth(formalArg);
  if (!argWidth || !*argWidth) {
    return false;
  }
  std::vector<SNLBitNet*> argumentBits;
  if (!resolveExpressionBits(design, callArg, *argWidth, argumentBits) ||
      argumentBits.size() != *argWidth) {
    return false;
  }
  argumentNet = createAnonymousNetForType(
    design,
    formalArg.getType(),
    getSourceRange(callArg));
  return assignBitsToNet(design, argumentBits, argumentNet, getSourceRange(callArg));
}

bool SNLSVConstructorImpl::tryApplyOutputActualBitsForLhs(
  SNLDesign* design,
  const Expression& actualLHS,
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& assignedBits,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled) {
  handled = false;
  if (assignedBits.empty() || dataBits.size() != lhsBits.size()) {
    failureReason = "width mismatch while applying output function actual"; // LCOV_EXCL_LINE: Caller supplies nonempty formal bits and a width-matched tracked value.
    return false; // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  const auto actualSourceRange = getSourceRange(actualLHS);

  auto updateSlice =
    [&](size_t offset, SNLBitNet* selectBit) -> bool {
    if (offset + assignedBits.size() > dataBits.size()) {
      failureReason = "output function actual slice out of range";
      return false;
    }
    std::vector<SNLBitNet*> currentBits(
      dataBits.begin() + static_cast<std::ptrdiff_t>(offset),
      dataBits.begin() + static_cast<std::ptrdiff_t>(offset + assignedBits.size()));
    if (assignedBits.size() > 1 && selectBit != const0 && selectBit != const1) {
      std::vector<SNLBitNet*> updatedBits;
      if (!createMux2Instance(
            design,
            selectBit,
            currentBits,
            assignedBits,
            updatedBits,
            actualSourceRange)) {
        return false; // LCOV_EXCL_LINE
      }
      std::copy(
        updatedBits.begin(),
        updatedBits.end(),
        dataBits.begin() + static_cast<std::ptrdiff_t>(offset));
      return true;
    }
    for (size_t bit = 0; bit < assignedBits.size(); ++bit) {
      auto* candidateBit = assignedBits[bit];
      if (selectBit == const1) {
        dataBits[offset + bit] = candidateBit;
        continue;
      }
      if (selectBit == const0 || dataBits[offset + bit] == candidateBit) {
        continue;
      }
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, actualSourceRange);
      createMux2Instance(
        design,
        selectBit,
        dataBits[offset + bit],
        candidateBit,
        outBit,
        actualSourceRange);
      dataBits[offset + bit] = outBit;
    }
    return true;
  };

  const auto* strippedActual = stripConnectionLValueArgConversions(actualLHS);
  if (!strippedActual) {
    return true; // LCOV_EXCL_LINE
  }
  if (sameLhs(strippedActual, &trackedLhs)) {
    handled = true;
    if (assignedBits.size() != dataBits.size()) {
      failureReason = "output function whole-LHS width mismatch";
      return false;
    }
    dataBits = assignedBits;
    return true;
  }

  size_t memberOffset = 0;
  const Expression* selectionExpr = strippedActual;
  if (strippedActual->kind == slang::ast::ExpressionKind::MemberAccess) {
    const auto& memberExpr = strippedActual->as<slang::ast::MemberAccessExpression>();
    if (memberExpr.member.kind != SymbolKind::Field) {
      return true; // LCOV_EXCL_LINE: Representable packed member accesses denote fields; class types fail preflight.
    }
    const auto& field = memberExpr.member.as<slang::ast::FieldSymbol>();
    memberOffset = static_cast<size_t>(field.bitOffset);
    selectionExpr = stripConversions(memberExpr.value());
    if (selectionExpr && sameLhs(selectionExpr, &trackedLhs)) {
      handled = true;
      return updateSlice(memberOffset, const1);
    }
  }

  const auto* strippedSelection = selectionExpr ? stripConversions(*selectionExpr) : nullptr;
  if (!strippedSelection ||
      strippedSelection->kind != slang::ast::ExpressionKind::ElementSelect) {
    return true;
  }
  const auto& elementExpr = strippedSelection->as<slang::ast::ElementSelectExpression>();
  const auto* baseExpr = stripConversions(elementExpr.value());
  if (!baseExpr || !sameLhs(baseExpr, &trackedLhs)) {
    return true;
  }
  handled = true;

  const auto& baseType = baseExpr->type->getCanonicalType();
  if (!baseType.hasFixedRange()) {
    failureReason = "output function actual element-select base has no fixed range"; // LCOV_EXCL_LINE: Only fixed-range representable arrays reach actual-bit application.
    return false; // LCOV_EXCL_LINE
  }
  const auto arrayWidth = static_cast<size_t>(baseType.getFixedRange().width());
  if (!arrayWidth || lhsBits.size() % arrayWidth != 0) {
    failureReason = "output function actual element-select width mismatch"; // LCOV_EXCL_LINE: Resolved parent width is a multiple of its fixed-range element count.
    return false; // LCOV_EXCL_LINE
  }
  const auto elementWidth = lhsBits.size() / arrayWidth;
  if (memberOffset + assignedBits.size() > elementWidth) {
    failureReason = "output function actual member slice out of element range";
    return false;
  }

  int32_t selectedIndex = 0;
  if (getConstantInt32(elementExpr.selector(), selectedIndex)) {
    const auto translated = baseType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(baseType.getFixedRange().width())) {
      failureReason = "output function actual constant element index out of range";
      return false;
    }
    const auto offset =
      static_cast<size_t>(translated) * elementWidth + memberOffset;
    return updateSlice(offset, const1);
  }

  auto selectorWidth = getIntegralExpressionBitWidth(elementExpr.selector());
  if (!selectorWidth || !*selectorWidth) {
    failureReason = "unable to resolve output function actual selector width"; // LCOV_EXCL_LINE: Slang requires a positive-width integral element selector.
    return false; // LCOV_EXCL_LINE
  }
  std::vector<SNLBitNet*> selectorBits;
  if (!resolveExpressionBits(
        design,
        elementExpr.selector(),
        static_cast<size_t>(*selectorWidth),
        selectorBits) ||
      selectorBits.size() != static_cast<size_t>(*selectorWidth)) {
    failureReason = "unable to resolve output function actual selector bits";
    return false;
  }

  // Compare the full declared index, rather than truncating it to a narrow
  // selector (which would alias distinct array elements). Preserve the
  // selector's signedness when extending it to the declared index width.
  const bool signedSelector = elementExpr.selector().type->isSigned();
  auto* selectorFill = signedSelector ? selectorBits.back() : const0;
  const auto comparisonWidth = std::max(size_t {32},
    selectorBits.size() + (signedSelector ? 0 : 1));
  selectorBits.resize(comparisonWidth, selectorFill);
  int32_t index = baseType.getFixedRange().right;
  const int32_t end = baseType.getFixedRange().left;
  const int32_t step = index <= end ? 1 : -1;
  while (index != end + step) {
    const auto translated = baseType.getFixedRange().translateIndex(index);
    if (translated >= 0 &&
        translated < static_cast<int32_t>(baseType.getFixedRange().width())) {
      auto* equalsIndexBit = buildSelectorEqualsIndexBit(
        design,
        selectorBits,
        index,
        actualSourceRange,
        true);
      if (!equalsIndexBit) {
        failureReason = "failed to build output function selector decode"; // LCOV_EXCL_LINE: Decode inputs are nonempty resolved bits; gate construction cannot fail.
        return false; // LCOV_EXCL_LINE
      }
      const auto offset =
        static_cast<size_t>(translated) * elementWidth + memberOffset;
      if (!updateSlice(offset, equalsIndexBit)) {
        return false; // LCOV_EXCL_LINE: Translated indices and member bounds validate every slice before updating.
      }
    }
    index += step;
  }
  return true;
}

bool SNLSVConstructorImpl::hasOnlyLocalSubroutineWrites(
  const slang::ast::SubroutineSymbol& subroutine,
  std::string& failureReason) const {
  if (isDPIImport(subroutine)) return true;
  std::vector<const Expression*> writes;
  if (!collectAssignedLHSExpressions(subroutine.getBody(), writes, &failureReason, true)) return false;
  for (const auto* write : writes) {
    const auto* root = getTrackedAlwaysCombLHS(write);
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!root || !tryGetRootValueSymbolReference(*root, symbol) ||
        !isSymbolInSubroutineScope(*symbol, subroutine)) {
      failureReason = "output subroutine writes outside its local scope";
      return false;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::tryApplyOutputFunctionCallForLhs(
  SNLDesign* design,
  const Statement& stmt,
  const Expression& lhsExpr,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::string& failureReason,
  bool& handled,
  const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols) {
  handled = false;
  const slang::ast::SubroutineSymbol* subroutine = nullptr;
  const auto* callExpr = getOutputFunctionCallExpression(stmt, subroutine);
  if (!callExpr || !subroutine) {
    return true;
  }

  for (auto* activeSubroutine : activeInlinedCallSubroutines_) {
    if (activeSubroutine == subroutine) {
      return true; // LCOV_EXCL_LINE: Defensive inlining re-entry guard; recursive output calls have no supported lowering.
    }
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr->arguments();
  if (formalArgs.size() != callArgs.size()) {
    failureReason = "output function formal/actual count mismatch"; // LCOV_EXCL_LINE: Slang normalizes and validates formal/actual argument counts.
    return false; // LCOV_EXCL_LINE
  }

  struct OutputActual {
    const slang::ast::FormalArgumentSymbol* formal {nullptr};
    const Expression* actual {nullptr};
    SNLNet* formalNet {nullptr};
  };
  std::vector<OutputActual> outputActuals;
  bool targetsTrackedLhs = false;
  bool targetsReplaySymbol = false;
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg ||
        !isOutputLikeArgumentDirection(formalArg->direction)) {
      continue;
    }
    const auto* actualLhs = stripConnectionLValueArgConversions(*callArg, true);
    if (!actualLhs) {
      continue; // LCOV_EXCL_LINE
    }
    outputActuals.push_back({formalArg, actualLhs, nullptr});
    const auto* trackedActual = getTrackedAlwaysCombLHS(actualLhs);
    const slang::ast::ValueSymbol* actualSymbol = nullptr;
    if (replaySymbols && activeProceduralReplayEnv_ && trackedActual &&
        tryGetRootValueSymbolReference(*trackedActual, actualSymbol) &&
        replaySymbols->contains(actualSymbol)) targetsReplaySymbol = true;
    if (sameLhs(trackedActual, &lhsExpr) ||
        sameLhs(actualLhs, &lhsExpr) ||
        isTrackedSelectionSubLhsOf(actualLhs, &lhsExpr)) {
      targetsTrackedLhs = true;
    }
  }
  if (!hasOnlyLocalSubroutineWrites(*subroutine, failureReason)) return false;
  handled = true;
  if (!targetsTrackedLhs && !targetsReplaySymbol) {
    return true; // LCOV_EXCL_LINE: Subtree summaries prune calls unrelated to the tracked value and its replay dependencies.
  }

  if (isDPIImport(*subroutine)) {
    for (const auto& outputActual : outputActuals) {
      if (!outputActual.actual) {
        continue; // LCOV_EXCL_LINE
      }
      const auto* trackedActual = getTrackedAlwaysCombLHS(outputActual.actual);
      if (!sameLhs(trackedActual, &lhsExpr) &&
          !sameLhs(outputActual.actual, &lhsExpr) &&
          !isTrackedSelectionSubLhsOf(outputActual.actual, &lhsExpr)) {
        continue;
      }
      const auto width = getRepresentableExpressionBitWidth(*outputActual.actual);
      if (!width || !*width) {
        failureReason = "unable to resolve DPI output actual width"; // LCOV_EXCL_LINE
        return false; // LCOV_EXCL_LINE
      }
      std::vector<SNLBitNet*> abstractBits;
      abstractBits.reserve(*width);
      for (size_t bit = 0; bit < *width; ++bit) {
        auto* abstractBit = SNLScalarNet::create(design);
        annotateSourceInfo(abstractBit, getSourceRange(*outputActual.actual));
        abstractBits.push_back(abstractBit);
      }
      bool applied = false;
      if (!tryApplyOutputActualBitsForLhs(
            design,
            *outputActual.actual,
            lhsExpr,
            abstractBits,
            lhsBits,
            dataBits,
            failureReason,
            applied)) {
        return false; // LCOV_EXCL_LINE
      }
      const slang::ast::ValueSymbol* trackedSymbol = nullptr;
      if (applied &&
          activeProceduralReplayEnv_ &&
          tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
        (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
      }
    }
    reportUnsupportedWarning(
      "abstracted_dpi_output",
      "abstracting output arguments of DPI import '" +
        std::string(subroutine->name) + "' as unconstrained values",
      getSourceRange(stmt));
    return true;
  }

  std::unordered_map<const Symbol*, SNLNet*> argumentNets;
  argumentNets.reserve(formalArgs.size());
  size_t outputIndex = 0;
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg) {
      failureReason = "null output function argument"; // LCOV_EXCL_LINE: Slang supplies non-null formal and actual argument entries.
      return false; // LCOV_EXCL_LINE
    }
    SNLNet* argumentNet = nullptr;
    if (formalArg->direction == ArgumentDirection::In) {
      if (!materializeSubroutineArgumentNet(design, *formalArg, *callArg, argumentNet)) {
        failureReason = "unable to materialize output function input argument";
        return false;
      }
    } else if (isOutputLikeArgumentDirection(formalArg->direction)) {
      argumentNet = createAnonymousNetForType(
        design,
        formalArg->getType(),
        getSourceRange(*callArg));
      if (formalArg->direction == ArgumentDirection::InOut ||
          formalArg->direction == ArgumentDirection::Ref) {
        const auto* actualLhs = stripConnectionLValueArgConversions(*callArg, true);
        auto width = actualLhs
          ? getRepresentableExpressionBitWidth(*actualLhs)
          : std::nullopt; // LCOV_EXCL_LINE
        if (!width || !*width) {
          failureReason = "unable to resolve output function inout argument width"; // LCOV_EXCL_LINE: Unrepresentable inout actual types are rejected before call replay.
          return false; // LCOV_EXCL_LINE
        }
        std::vector<SNLBitNet*> actualBits;
        if (!resolveExpressionBits(design, *actualLhs, *width, actualBits) ||
            actualBits.size() != *width ||
            !assignBitsToNet(design, actualBits, argumentNet, getSourceRange(*callArg))) {
          failureReason = "unable to initialize output function inout argument";
          return false;
        }
      }
      while (outputIndex < outputActuals.size() &&
             outputActuals[outputIndex].formal != formalArg) {
        ++outputIndex; // LCOV_EXCL_LINE
      }
      if (outputIndex < outputActuals.size()) {
        outputActuals[outputIndex].formalNet = argumentNet;
        ++outputIndex;
      }
    } else {
      return true; // LCOV_EXCL_LINE
    }
    argumentNets.emplace(formalArg, argumentNet);
  }

  for (const auto* symbol : symbolsInDeclarationOrder(argumentNets)) {
    auto* net = argumentNets.at(symbol);
    inlinedCallNets_[design].emplace(net, symbol);
  }
  activeFunctionArgumentNets_.push_back(std::move(argumentNets));
  activeInlinedCallSubroutines_.push_back(subroutine);
  activeFunctionLocalNets_.emplace_back();
  activeFunctionLocalSuffixes_.push_back(makeActiveFunctionLocalSuffix());
  const auto guard = slang::ScopeGuard([&]() {
    activeFunctionLocalSuffixes_.pop_back();
    activeFunctionLocalNets_.pop_back();
    activeInlinedCallSubroutines_.pop_back();
    activeFunctionArgumentNets_.pop_back();
  });

  // Copy-out selectors belong to the caller, outside the inlined body.
  {
    activeCallSites_.push_back(callExpr);
    const auto callGuard = slang::ScopeGuard([&]() { activeCallSites_.pop_back(); });
    if (!lowerCombinationalProceduralBlock(
          design, subroutine->getBody(), getSourceRange(stmt), failureReason)) {
      return false;
    }
  }

  for (const auto& outputActual : outputActuals) {
    if (!outputActual.formalNet || !outputActual.actual) {
      continue; // LCOV_EXCL_LINE
    }
    auto outputBits = collectBits(outputActual.formalNet);
    if (outputBits.empty()) {
      // Output formals have already materialized positive-width typed nets.
      // LCOV_EXCL_START
      failureReason = "output function formal net has no bits";
      return false;
      // LCOV_EXCL_STOP
    }
    const auto* actualRoot = getTrackedAlwaysCombLHS(outputActual.actual);
    const slang::ast::ValueSymbol* actualSymbol = nullptr;
    if (replaySymbols && activeProceduralReplayEnv_ && actualRoot &&
        !sameLhs(actualRoot, &lhsExpr) &&
        tryGetRootValueSymbolReference(*actualRoot, actualSymbol) &&
        replaySymbols->contains(actualSymbol)) {
      auto found = activeProceduralReplayEnv_->find(actualSymbol);
      std::vector<SNLBitNet*> current;
      if (found != activeProceduralReplayEnv_->end()) current = found->second;
      else {
        const auto width = getRepresentableExpressionBitWidth(*actualRoot);
        if (!width || !resolveExpressionBits(design, *actualRoot, *width, current)) return false;
      }
      const auto lhs = current;
      bool copied = false;
      if (!tryApplyOutputActualBitsForLhs(design, *outputActual.actual, *actualRoot,
            outputBits, lhs, current, failureReason, copied) || !copied) return false;
      (*activeProceduralReplayEnv_)[actualSymbol] = std::move(current);
    }
    bool applied = false;
    if (!tryApplyOutputActualBitsForLhs(
          design,
          *outputActual.actual,
          lhsExpr,
          outputBits,
          lhsBits,
          dataBits,
          failureReason,
          applied)) {
      return false;
    }
    const slang::ast::ValueSymbol* trackedSymbol = nullptr;
    if (applied &&
        activeProceduralReplayEnv_ &&
        tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
      (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::useLastCombinationalCaseItemAsFallback(
  const slang::ast::CaseStatement& caseStmt) {
  if (caseStmt.items.empty()) return false;
  if (const auto* defaultCase = caseStmt.defaultCase) {
    if (caseStmt.condition != slang::ast::CaseStatementCondition::Normal) return false;
    while (defaultCase->kind == slang::ast::StatementKind::Block) {
      const auto& block = defaultCase->as<slang::ast::BlockStatement>();
      if (block.blockKind != slang::ast::StatementBlockKind::Sequential) return false;
      defaultCase = &block.body;
    }
    if (defaultCase->kind != slang::ast::StatementKind::Empty &&
        !(defaultCase->kind == slang::ast::StatementKind::List &&
          defaultCase->as<slang::ast::StatementList>().list.empty())) {
      return false;
    }
    if (!isPureProceduralValue(caseStmt.expr)) return false;
    if (!shouldSkipRuntimeConstantEval(caseStmt.expr)) {
      slang::ast::EvalContext context(slang::ast::ASTContext(
        compilation_->getRoot(), slang::ast::LookupLocation::max));
      const auto selector = caseStmt.expr.eval(context);
      if (selector && selector.isInteger() && selector.integer().hasUnknown()) return false;
    }
  }
  // An empty default has no effect when the items cover every binary encoding
  // used by the structural case comparison.
  return isExhaustiveConstantCase(caseStmt);
}

bool SNLSVConstructorImpl::applyCombinationalStatementForLhs(
  SNLDesign* design,
  const Statement& stmt,
  const Expression& lhsExpr,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  size_t& tempIndex,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  CombinationalSubtreeSummaryCache* subtreeSummaryCache,
  const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols,
  bool preserveAssignmentScheduling,
  PendingMuxSelection* pendingResult) {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (subtreeSummaryCache) {
    const slang::ast::ValueSymbol* trackedSymbol = nullptr;
    if (tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
      const auto& subtreeSummary = getOrComputeCombinationalSubtreeSummary(
        *current,
        *subtreeSummaryCache,
        ignoredSymbols);
      const bool affectsTrackedSymbol = subtreeSummary.affectedSymbols.contains(trackedSymbol);
      const bool affectsReplaySymbol =
        replaySymbols &&
        std::any_of(
          subtreeSummary.affectedSymbols.begin(),
          subtreeSummary.affectedSymbols.end(),
          [&](const auto* symbol) { return replaySymbols->contains(symbol); });
      if (!subtreeSummary.hasUnknownEffects &&
          !subtreeSummary.mayBreak &&
          !affectsTrackedSymbol &&
          !affectsReplaySymbol) {
        return true;
      }
    }
  }
  if (isIgnorableSequentialTimingStatement(*current)) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Empty) {
    return true; // LCOV_EXCL_LINE: Empty statements are pruned by the subtree summary above.
  }

  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!applyCombinationalStatementForLhs(
            design,
            *item,
            lhsExpr,
            lhsBits,
            dataBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling,
            item == list.back() ? pendingResult : nullptr)) {
        return false; // LCOV_EXCL_LINE
      }
      if (isCurrentForLoopBreakRequested()) {
        break;
      }
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::ForLoop ||
      current->kind == slang::ast::StatementKind::ForeachLoop) {
    const auto& forStmt = *current;
    const auto mark = functionFailures_.size();
    const bool unrolled = unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return applyCombinationalStatementForLhs(
          design,
          getStaticLoopBody(forStmt),
          lhsExpr,
          lhsBits,
          dataBits,
          tempIndex,
          failureReason,
          ignoredSymbols,
          subtreeSummaryCache,
          replaySymbols,
          preserveAssignmentScheduling);
      },
      failureReason,
      [&](const Symbol& loopSymbol, int64_t loopValue) {
        updateProceduralReplayLoopSymbolFinalValue(
          design,
          loopSymbol,
          loopValue,
          replaySymbols);
      });
    if (!unrolled && functionFailures_.size() == mark && !activeCallSites_.empty()) {
      noteFunctionFailure(forStmt.sourceRange, "loop (" + failureReason + ")");
    }
    return unrolled;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    std::string conditionFailureReason;
    SNLBitNet* conditionBit = nullptr;
    {
      const auto* savedActiveProceduralReplayLHS = activeProceduralReplayLHS_;
      const auto* savedActiveProceduralReplayBits = activeProceduralReplayBits_;
      activeProceduralReplayLHS_ = &lhsExpr;
      // With preserved scheduling a condition reads the active value, not
      // the non-blocking writes scheduled so far in dataBits.
      activeProceduralReplayBits_ = preserveAssignmentScheduling
        ? &getActiveProceduralReplayValue(lhsExpr, lhsBits) : &dataBits;
      const auto activeProceduralReplayGuard = slang::ScopeGuard([&]() {
        activeProceduralReplayLHS_ = savedActiveProceduralReplayLHS;
        activeProceduralReplayBits_ = savedActiveProceduralReplayBits;
      });
      conditionBit = resolveCombinationalConditionNet(
        design,
        *condStmt.conditions[0].expr,
        &conditionFailureReason);
    }
    if (!conditionBit) {
      failureReason = conditionFailureReason;
      return false;
    }

    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
    if (conditionBit == const1 || conditionBit == const0) {
      const bool hasLoopContext = hasActiveForLoopContext();
      const bool incomingBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
      if (hasLoopContext) {
        setCurrentForLoopBreakRequested(false);
      }

      const Statement* selectedStmt =
        (conditionBit == const1) ? &condStmt.ifTrue : condStmt.ifFalse;
      if (!selectedStmt) {
        if (hasLoopContext) {
          setCurrentForLoopBreakRequested(incomingBreak);
        }
        return true;
      }

      std::vector<SNLBitNet*> selectedBits = dataBits;
      if (!applyCombinationalStatementForLhs(
            design,
            *selectedStmt,
            lhsExpr,
            lhsBits,
            selectedBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling)) {
        return false; // LCOV_EXCL_LINE: default-case failure mirrors covered case-item failures.
      }

      const bool selectedBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
      dataBits = std::move(selectedBits);
      if (hasLoopContext) {
        setCurrentForLoopBreakRequested(incomingBreak || selectedBreak);
      }
      return true;
    }

    const bool hasLoopContext = hasActiveForLoopContext();
    const bool incomingBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }

    const bool mergeReplayEnv = activeProceduralReplayEnv_ && replaySymbols;
    auto* replayEnvPtr = activeProceduralReplayEnv_;
    const slang::ast::ValueSymbol* replayLhsSymbol = nullptr;
    if (mergeReplayEnv) {
      tryGetRootValueSymbolReference(lhsExpr, replayLhsSymbol);
    }
    // A private final result may bypass bookkeeping for this output alone.
    // Dependent-symbol replay, scheduling replay and loop exits stay eager.
    bool privateReplay = !mergeReplayEnv;
    if (mergeReplayEnv && replayLhsSymbol && subtreeSummaryCache) {
      const auto& summary = getOrComputeCombinationalSubtreeSummary(
        *current, *subtreeSummaryCache, ignoredSymbols);
      privateReplay = !summary.hasUnknownEffects && !summary.mayBreak &&
        std::all_of(replaySymbols->begin(), replaySymbols->end(), [&](const auto* symbol) {
          return symbol == replayLhsSymbol || !summary.affectedSymbols.contains(symbol);
        });
    }
    const bool canDeferSelection = !hasLoopContext && !preserveAssignmentScheduling && privateReplay;
    ProceduralReplayEnv incomingReplayEnv;
    if (mergeReplayEnv) {
      incomingReplayEnv = *replayEnvPtr;
    }

    PendingMuxSelection trueSelection, falseSelection;
    std::vector<SNLBitNet*> trueBits = dataBits;
    ProceduralReplayEnv trueReplayEnv = incomingReplayEnv;
    if (mergeReplayEnv) {
      activeProceduralReplayEnv_ = &trueReplayEnv;
    }
    if (!applyCombinationalStatementForLhs(
          design,
          condStmt.ifTrue,
          lhsExpr,
          lhsBits,
          trueBits,
          tempIndex,
          failureReason,
          ignoredSymbols,
          subtreeSummaryCache,
          replaySymbols,
          preserveAssignmentScheduling,
          canDeferSelection ? &trueSelection : nullptr)) {
      // LCOV_EXCL_START
      // Failure cleanup mirrors directly tested statement lowering
      // failures; this branch only restores replay state before return.
      activeProceduralReplayEnv_ = replayEnvPtr;
      return false;
      // LCOV_EXCL_STOP
    }
    const bool trueBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }

    std::vector<SNLBitNet*> falseBits = dataBits;
    ProceduralReplayEnv falseReplayEnv = incomingReplayEnv;
    if (mergeReplayEnv) {
      activeProceduralReplayEnv_ = &falseReplayEnv;
    }
    if (condStmt.ifFalse) {
      if (!applyCombinationalStatementForLhs(
            design,
            *condStmt.ifFalse,
            lhsExpr,
            lhsBits,
            falseBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling,
            canDeferSelection ? &falseSelection : nullptr)) {
        // LCOV_EXCL_START
        // False-branch failure mirrors the true-branch cleanup path.
        activeProceduralReplayEnv_ = replayEnvPtr;
        return false;
        // LCOV_EXCL_STOP
      }
    }
    if (mergeReplayEnv) {
      activeProceduralReplayEnv_ = replayEnvPtr;
    }
    const bool falseBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;

    auto condSourceRange = getSourceRange(condStmt);
    if (!trueSelection.hasSelection() && !falseSelection.hasSelection() && trueBits == falseBits) {
      dataBits = std::move(trueBits);
      if (mergeReplayEnv) {
        ProceduralReplayEnv mergedReplayEnv;
        if (!mergeProceduralReplayEnvs(
              design,
              conditionBit,
              falseReplayEnv,
              trueReplayEnv,
              mergedReplayEnv,
              condSourceRange,
              failureReason,
              preserveAssignmentScheduling ? nullptr : replayLhsSymbol,
              preserveAssignmentScheduling ? nullptr : &dataBits)) {
          // Replay merge failure details are covered in the merge helper;
          // this call site only propagates the helper result.
          // LCOV_EXCL_START
          return false;
          // LCOV_EXCL_STOP
        }
        *replayEnvPtr = std::move(mergedReplayEnv);
      }
      ++tempIndex;
      if (hasLoopContext) {
        // Only propagate breaks that are unconditional across branches.
        setCurrentForLoopBreakRequested(incomingBreak || (trueBreak && falseBreak));
      }
      return true;
    }
    auto selected = mergeMuxSelection(design, conditionBit,
      falseSelection.hasSelection() ? std::move(falseSelection) : PendingMuxSelection(falseBits),
      trueSelection.hasSelection() ? std::move(trueSelection) : PendingMuxSelection(trueBits),
      condSourceRange);
    if (pendingResult && canDeferSelection)
      *pendingResult = std::move(selected);
    else dataBits = materializeMuxSelection(design, selected);
    if (mergeReplayEnv) {
      ProceduralReplayEnv mergedReplayEnv;
      if (!mergeProceduralReplayEnvs(
            design,
            conditionBit,
            falseReplayEnv,
            trueReplayEnv,
            mergedReplayEnv,
            condSourceRange,
            failureReason,
            preserveAssignmentScheduling ? nullptr : replayLhsSymbol,
            preserveAssignmentScheduling || (pendingResult && canDeferSelection) ? nullptr : &dataBits)) {
        // Replay merge failure details are covered in the merge helper;
        // this call site only propagates the helper result.
        // LCOV_EXCL_START
        return false;
        // LCOV_EXCL_STOP
      }
      *replayEnvPtr = std::move(mergedReplayEnv);
    }
    ++tempIndex;
    if (hasLoopContext) {
      // Only propagate breaks that are unconditional across branches.
      setCurrentForLoopBreakRequested(incomingBreak || (trueBreak && falseBreak));
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();

    const bool mergeReplayEnv = activeProceduralReplayEnv_ && replaySymbols;
    auto* replayEnvPtr = activeProceduralReplayEnv_;
    const slang::ast::ValueSymbol* replayLhsSymbol = nullptr;
    if (mergeReplayEnv) {
      tryGetRootValueSymbolReference(lhsExpr, replayLhsSymbol);
    }
    ProceduralReplayEnv incomingReplayEnv;
    if (mergeReplayEnv) {
      incomingReplayEnv = *replayEnvPtr;
    }

    std::vector<SNLBitNet*> mergedBits = dataBits;
    ProceduralReplayEnv mergedReplayEnv = incomingReplayEnv;
    PendingReplayValues pendingReplayValues;
    // Branch evaluation stays eager. Only complete packed results in this
    // case's merge chain are private; nested cases flush at their own exit.
    // Scheduling, loop exits and uncertain effects retain eager merging.
    bool canDeferReplayValues = mergeReplayEnv && !preserveAssignmentScheduling &&
      !hasActiveForLoopContext() && subtreeSummaryCache;
    const std::unordered_set<const slang::ast::ValueSymbol*>* nonWholeWrites = nullptr;
    if (canDeferReplayValues) {
      const auto& summary = getOrComputeCombinationalSubtreeSummary(
        *current, *subtreeSummaryCache, ignoredSymbols);
      canDeferReplayValues = !summary.hasUnknownEffects && !summary.mayBreak;
      nonWholeWrites = &summary.nonWholeWrites;
    }
    auto itemBegin = caseStmt.items.rbegin();
    const bool useLastItem = useLastCombinationalCaseItemAsFallback(caseStmt);
    if (caseStmt.defaultCase && !useLastItem) {
      std::vector<SNLBitNet*> defaultBits = dataBits;
      ProceduralReplayEnv defaultReplayEnv = incomingReplayEnv;
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = &defaultReplayEnv;
      }
      if (!applyCombinationalStatementForLhs(
            design,
            *caseStmt.defaultCase,
            lhsExpr,
            lhsBits,
            defaultBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling)) {
        // LCOV_EXCL_START
        activeProceduralReplayEnv_ = replayEnvPtr;
        return false;
        // LCOV_EXCL_STOP
      }
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = replayEnvPtr;
        mergedReplayEnv = std::move(defaultReplayEnv);
      }
      mergedBits = std::move(defaultBits);
    } else if (useLastItem) {
      const auto lastItem = caseStmt.items.rbegin();
      std::vector<SNLBitNet*> lastItemBits = dataBits;
      ProceduralReplayEnv lastItemReplayEnv = incomingReplayEnv;
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = &lastItemReplayEnv;
      }
      if (!applyCombinationalStatementForLhs(
            design,
            *lastItem->stmt,
            lhsExpr,
            lhsBits,
            lastItemBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling)) {
        // LCOV_EXCL_START
        activeProceduralReplayEnv_ = replayEnvPtr;
        return false;
        // LCOV_EXCL_STOP
      }
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = replayEnvPtr;
        mergedReplayEnv = std::move(lastItemReplayEnv);
      }
      mergedBits = std::move(lastItemBits);
      itemBegin = std::next(lastItem);
    }

    std::vector<SNLBitNet*> pendingBits;
    SNLBitNet* pendingMatch = nullptr;
    std::optional<slang::SourceRange> pendingSourceRange;
    auto flushPending = [&]() {
      if (!pendingMatch) return true;
      if (pendingBits != mergedBits) {
        std::vector<SNLBitNet*> selectedBits;
        if (!createMux2Instance(design, pendingMatch, mergedBits, pendingBits,
                                selectedBits, pendingSourceRange)) return false;
        mergedBits = std::move(selectedBits);
      }
      pendingMatch = nullptr;
      return true;
    };

    for (auto itemIt = itemBegin; itemIt != caseStmt.items.rend(); ++itemIt) {
      std::vector<SNLBitNet*> itemBits = dataBits;
      ProceduralReplayEnv itemReplayEnv = incomingReplayEnv;
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = &itemReplayEnv;
      }
      if (!applyCombinationalStatementForLhs(
            design,
            *itemIt->stmt,
            lhsExpr,
            lhsBits,
            itemBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            subtreeSummaryCache,
            replaySymbols,
            preserveAssignmentScheduling)) {
        // LCOV_EXCL_START
        // Item statement failures mirror default/last-item failures and
        // only restore replay state here.
        activeProceduralReplayEnv_ = replayEnvPtr;
        return false;
        // LCOV_EXCL_STOP
      }
      if (mergeReplayEnv) {
        activeProceduralReplayEnv_ = replayEnvPtr;
      }

      SNLBitNet* itemMatchBit = nullptr;
      {
        const auto* savedActiveProceduralReplayLHS = activeProceduralReplayLHS_;
        const auto* savedActiveProceduralReplayBits = activeProceduralReplayBits_;
        activeProceduralReplayLHS_ = &lhsExpr;
        activeProceduralReplayBits_ = preserveAssignmentScheduling
          ? &getActiveProceduralReplayValue(lhsExpr, lhsBits) : &dataBits;
        const auto activeProceduralReplayGuard = slang::ScopeGuard([&]() {
          activeProceduralReplayLHS_ = savedActiveProceduralReplayLHS;
          activeProceduralReplayBits_ = savedActiveProceduralReplayBits;
        });
        itemMatchBit = buildCaseItemMatchBit(
          design,
          caseStmt.expr,
          caseStmt,
          *itemIt,
          failureReason);
      }
      if (!itemMatchBit) {
        return false;
      }

      auto itemSourceRange = getSourceRange(*itemIt->stmt);
      // Combine adjacent equal results without changing case priority.
      // Locals still merge for every arm, independently of this output.
      if (pendingMatch && pendingBits == itemBits) {
        pendingMatch = static_cast<SNLBitNet*>(createBinaryGate(
          design, NLDB0::GateType(NLDB0::GateType::Or),
          pendingMatch, itemMatchBit, nullptr, itemSourceRange));
      } else {
        if (!flushPending()) return false;
        pendingBits = std::move(itemBits);
        pendingMatch = itemMatchBit;
        pendingSourceRange = itemSourceRange;
      }
      if (mergeReplayEnv) {
        ProceduralReplayEnv nextReplayEnv;
        if (!mergeProceduralReplayEnvs(
              design,
              itemMatchBit,
              mergedReplayEnv,
              itemReplayEnv,
              nextReplayEnv,
              itemSourceRange,
              failureReason,
              preserveAssignmentScheduling ? nullptr : replayLhsSymbol,
              nullptr,
              canDeferReplayValues ? &pendingReplayValues : nullptr,
              nonWholeWrites)) {
          // Replay merge failure details are covered in the merge helper.
          // LCOV_EXCL_START
          return false;
          // LCOV_EXCL_STOP
        }
        mergedReplayEnv = std::move(nextReplayEnv);
      }
      ++tempIndex;
    }

    if (!flushPending()) return false;
    for (const auto* symbol : symbolsInDeclarationOrder(pendingReplayValues)) {
      mergedReplayEnv[symbol] = materializeMuxSelection(design, pendingReplayValues.at(symbol));
    }
    if (mergeReplayEnv && !preserveAssignmentScheduling && replayLhsSymbol) {
      mergedReplayEnv[replayLhsSymbol] = mergedBits;
    }
    dataBits = std::move(mergedBits);
    if (mergeReplayEnv) {
      *replayEnvPtr = std::move(mergedReplayEnv);
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& declStmt = current->as<slang::ast::VariableDeclStatement>();
    const auto* initializer = declStmt.symbol.getInitializer();
    if (!initializer && activeProceduralReplayEnv_ && replaySymbols &&
        replaySymbols->contains(&declStmt.symbol) &&
        initializesAutomaticFunctionArray(declStmt.symbol)) {
      const auto& type = declStmt.symbol.getType();
      const auto width = getRepresentableTypeBitWidth(type);
      std::vector<SNLBitNet*> initial;
      if (!width || !resolveUnpackedConstantBits(
            design, type.getDefaultValue(), type, *width, initial)) {
        noteFunctionFailure(current->sourceRange, "default initialization of this automatic array");
        failureReason = "unable to initialize automatic function array storage";
        return false;
      }
      const slang::ast::ValueSymbol* tracked = nullptr;
      if (tryGetRootValueSymbolReference(lhsExpr, tracked) && tracked == &declStmt.symbol)
        dataBits = initial;
      (*activeProceduralReplayEnv_)[&declStmt.symbol] = std::move(initial);
      return true;
    }

    if (activeProceduralReplayEnv_ &&
        replaySymbols &&
        initializer &&
        replaySymbols->contains(&declStmt.symbol)) {
      std::vector<SNLBitNet*> initBits;
      std::optional<size_t> width;
      const auto& declType = declStmt.symbol.getType().getCanonicalType();
      if (declType.isIntegral() && declType.getBitWidth() > 0) {
        width = static_cast<size_t>(declType.getBitWidth());
      } else if (auto range = getRangeFromType(declStmt.symbol.getType())) {
        width = static_cast<size_t>(range->width());
      }
      if (!width) {
        width = getRepresentableExpressionBitWidth(*initializer); // LCOV_EXCL_LINE: Replay symbols have representable integral or fixed-range types.
      }
      if (!width || !*width ||
          !resolveExpressionBits(design, *initializer, static_cast<size_t>(*width), initBits) ||
          initBits.size() != static_cast<size_t>(*width)) {
        std::ostringstream reason;
        reason << "unable to resolve procedural initializer bits for local '"
               << std::string(declStmt.symbol.name) << "'";
        failureReason = reason.str();
        return false;
      }
      const slang::ast::ValueSymbol* trackedSymbol = nullptr;
      if (tryGetRootValueSymbolReference(lhsExpr, trackedSymbol) &&
          trackedSymbol == &declStmt.symbol) {
        dataBits = initBits;
      }
      (*activeProceduralReplayEnv_)[&declStmt.symbol] = std::move(initBits);
      return true;
    }
    // Declarations affecting replay use the environment above; bookkeeping
    // declarations are pruned by subtree summaries before this legacy path.
    // LCOV_EXCL_START
    const auto* strippedTrackedLHS = stripConversions(lhsExpr);
    if (!initializer || !strippedTrackedLHS ||
        !slang::ast::ValueExpressionBase::isKind(strippedTrackedLHS->kind) ||
        &strippedTrackedLHS->as<slang::ast::ValueExpressionBase>().symbol != &declStmt.symbol) {
      return true;
    }
    std::vector<SNLBitNet*> initBits;
    if (!resolveExpressionBits(design, *initializer, lhsBits.size(), initBits) ||
        initBits.size() != lhsBits.size()) {
      // This fallback tracks an already resolved local LHS at lhsBits width.
      std::ostringstream reason;
      reason << "unable to resolve procedural initializer bits for local '"
             << std::string(declStmt.symbol.name) << "'";
      failureReason = reason.str();
      return false;
    }
    dataBits = std::move(initBits);
    return true;
    // LCOV_EXCL_STOP
  }

  if (current->kind == slang::ast::StatementKind::Break) {
    requestCurrentForLoopBreak();
    return true;
  }

  {
    bool outputCallHandled = false;
    if (!tryApplyOutputFunctionCallForLhs(
          design,
          *current,
          lhsExpr,
          lhsBits,
          dataBits,
          failureReason,
          outputCallHandled,
          replaySymbols)) {
      return false;
    }
    if (outputCallHandled) {
      return true;
    }
  }

  const Expression* assignedLHS = nullptr;
  AssignAction action;
  if (extractAssignment(*current, assignedLHS, action)) {
    bool outOfRangeHandled = false;
    if (!tryApplyOutOfRangeConstantWrite(design, *assignedLHS, lhsExpr, action,
          lhsBits, dataBits, failureReason, outOfRangeHandled)) return false;
    if (outOfRangeHandled) {
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (assignmentUpdatesActiveProceduralValue(action) && activeProceduralReplayEnv_ &&
          tryGetRootValueSymbolReference(lhsExpr, symbol)) {
        (*activeProceduralReplayEnv_)[symbol] = dataBits;
      }
      return true;
    }
    if (isConcatenationExpression(assignedLHS)) {
      return applyCombinationalConcatenationAssignment(
        design, action, lhsExpr, lhsBits, dataBits, replaySymbols,
        preserveAssignmentScheduling, failureReason);
    }
    if (stripConversions(*assignedLHS)->kind == slang::ast::ExpressionKind::Streaming) {
      if (preserveAssignmentScheduling || !assignmentUpdatesActiveProceduralValue(action)) {
        failureReason = "unsupported sequential streaming assignment";
        return false;
      }
      return applyCombinationalStreamingAssignment(
        design, action, lhsExpr, lhsBits, dataBits, replaySymbols, failureReason);
    }
    const bool assignsCurrentLhs =
      assignedLHS &&
      (sameLhs(assignedLHS, &lhsExpr) ||
       isTrackedSelectionSubLhsOf(assignedLHS, &lhsExpr));
    if (replaySymbols && assignedLHS && !assignsCurrentLhs) {
      if (preserveAssignmentScheduling &&
          !assignmentUpdatesActiveProceduralValue(action)) {
        return true;
      }
      bool replayHandled = false;
      if (!applyCombinationalAssignmentToReplaySymbol(
            design,
            *assignedLHS,
            action,
            *replaySymbols,
            failureReason,
            replayHandled)) {
        return false; // LCOV_EXCL_LINE: replay helper failure paths are covered at helper level.
      }
      if (replayHandled) {
        return true;
      }
    }
    if (!sameLhs(assignedLHS, &lhsExpr)) {
      bool handled = false;
      if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
            design,
            *assignedLHS,
            lhsExpr,
            action,
            lhsBits,
            dataBits,
            failureReason,
            handled)) {
        return false;
      }
      if (handled) {
        const slang::ast::ValueSymbol* trackedSymbol = nullptr;
        if ((!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
            activeProceduralReplayEnv_ &&
            tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
          (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
        }
        return true;
      }

      if (!tryApplyCombinationalElementSelectAssignmentForLhs(
            design,
            *assignedLHS,
            lhsExpr,
            action,
            lhsBits,
            dataBits,
            failureReason,
            handled)) {
        return false;
      }
      if (handled) {
        const slang::ast::ValueSymbol* trackedSymbol = nullptr;
        if ((!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
            activeProceduralReplayEnv_ &&
            tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
          (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
        }
        return true;
      }

      if (!tryApplyCombinationalRangeSelectAssignmentForLhs(
            design,
            *assignedLHS,
            lhsExpr,
            action,
            lhsBits,
            dataBits,
            failureReason,
            handled)) {
        return false;
      }
      if (handled) {
        const slang::ast::ValueSymbol* trackedSymbol = nullptr;
        if ((!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
            activeProceduralReplayEnv_ &&
            tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
          (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
        }
        return true;
      }

      if (!tryApplyCombinationalFixedSubAssignmentForLhs(
            design,
            *assignedLHS,
            lhsExpr,
            action,
            lhsBits,
            dataBits,
            failureReason,
            handled)) {
        return false;
      }
      if (handled) {
        const slang::ast::ValueSymbol* trackedSymbol = nullptr;
        if ((!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
            activeProceduralReplayEnv_ &&
            tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
          (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
        }
        return true;
      }

      return true;
    }
    std::vector<SNLBitNet*> assignedBits;
    // A non-blocking right side reads the active value, not the writes
    // scheduled so far in dataBits.
    const auto* currentBits =
      preserveAssignmentScheduling && !assignmentUpdatesActiveProceduralValue(action)
        ? &getActiveProceduralReplayValue(lhsExpr, lhsBits) : &dataBits;
    if (!buildCombinationalAssignBits(
          design,
          action,
          lhsBits.size(),
          assignedBits,
          currentBits,
          failureReason)) {
      return false;
    }
    dataBits = std::move(assignedBits);
    const slang::ast::ValueSymbol* trackedSymbol = nullptr;
    if ((!preserveAssignmentScheduling || assignmentUpdatesActiveProceduralValue(action)) &&
        activeProceduralReplayEnv_ &&
        tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
      (*activeProceduralReplayEnv_)[trackedSymbol] = dataBits;
    }
    return true;
  }

  std::ostringstream reason;
  if (!activeCallSites_.empty()) {
    noteFunctionFailure(current->sourceRange,
      current->kind == slang::ast::StatementKind::WhileLoop ?
        "while loop" : std::string(toString(current->kind)));
  }
  reason << "unsupported statement kind while lowering always_comb block"
         << " (kind=" << current->kind << ")";
  failureReason = reason.str();
  return false;
}

bool SNLSVConstructorImpl::hasOutputInstTermDriver(SNLBitNet* bit) const {
  if (!bit) {
    return false; // LCOV_EXCL_LINE
  }
  for (auto* instTerm : bit->getInstTerms()) {
    if (instTerm &&
        instTerm->getDirection() == SNLTerm::Direction::Output) {
      return true;
    }
  }
  return false;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::makeCombinationalInitialBits(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& lhsBits) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  std::vector<SNLBitNet*> initialBits;
  initialBits.reserve(lhsBits.size());
  for (auto* bit : lhsBits) {
    initialBits.push_back(hasOutputInstTermDriver(bit) ? bit : const0);
  }
  return initialBits;
}

bool SNLSVConstructorImpl::hasDynamicSelectionInLHS(const Expression& expr) const {
  const auto* current = stripConversions(expr);
  while (current) {
    switch (current->kind) {
      case slang::ast::ExpressionKind::ElementSelect: {
        const auto& element =
          current->as<slang::ast::ElementSelectExpression>();
        int32_t selectedIndex = 0;
        if (!getConstantInt32(element.selector(), selectedIndex)) {
          return true;
        }
        current = stripConversions(element.value());
        break;
      }
      case slang::ast::ExpressionKind::RangeSelect: {
        const auto& range =
          current->as<slang::ast::RangeSelectExpression>();
        int32_t left = 0;
        int32_t right = 0;
        if (!getConstantInt32(range.left(), left) ||
            !getConstantInt32(range.right(), right)) {
          return true;
        }
        current = stripConversions(range.value());
        break;
      }
      case slang::ast::ExpressionKind::MemberAccess:
        current = stripConversions(
          current->as<slang::ast::MemberAccessExpression>().value());
        break;
      default:
        return false;
    }
  }
  return false; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::collectProceduralAssignmentOffsets(
  const Expression& assignedExpr,
  const Expression& lhsExpr,
  size_t lhsWidth,
  std::vector<size_t>& assignedOffsets) {
  std::vector<CombinationalSelectionStep> steps;
  if (!collectCombinationalSelectionStepsFromTrackedLhs(
        assignedExpr, lhsExpr, steps)) {
    return false; // LCOV_EXCL_LINE: The caller verifies the tracked root; a dynamic selected LHS supplies at least one selection step.
  }
  std::vector<std::vector<size_t>> candidates(1);
  for (size_t bit = 0; bit < lhsWidth; ++bit) {
    candidates.front().push_back(bit);
  }
  for (const auto& step : steps) {
    std::vector<std::vector<size_t>> nextCandidates;
    for (const auto& offsets : candidates) {
      int32_t index = 0;
      if (step.element && !getConstantInt32(step.element->selector(), index)) {
        const auto width = getElementSelectionWidth(*step.element, offsets.size());
        if (!width || !*width || offsets.size() % *width) {
          return false; // LCOV_EXCL_LINE: Slang fixed-range array elements have positive widths dividing their resolved parent width.
        }
        // A narrow selector cannot reach every declared element. Do not
        // interpret unreachable elements as incompletely assigned storage.
        const auto& selectorType = step.element->selector().type->getCanonicalType();
        const auto selectorWidth = getIntegralExpressionBitWidth(step.element->selector());
        int64_t minimum = selectorType.isSigned() ? std::numeric_limits<int32_t>::min() : 0;
        int64_t maximum = std::numeric_limits<int64_t>::max();
        if (selectorWidth && *selectorWidth > 0 && *selectorWidth < 32) {
          const auto magnitude = int64_t(1) << (*selectorWidth - (selectorType.isSigned() ? 1 : 0));
          minimum = selectorType.isSigned() ? -magnitude : 0;
          maximum = magnitude - 1;
        }
        const auto range = step.element->value().type->getCanonicalType().getFixedRange();
        for (size_t offset = 0; offset < offsets.size(); offset += *width) {
          const auto element = static_cast<int64_t>(offset / *width);
          const auto selectedIndex = static_cast<int64_t>(range.right) +
            (range.left >= range.right ? element : -element);
          if (selectedIndex < minimum || selectedIndex > maximum) continue;
          nextCandidates.emplace_back(
            offsets.begin() + offset, offsets.begin() + offset + *width);
        }
      } else if (step.range && !getConstantInt32(step.range->left(), index)) {
        int32_t width = 0;
        if (step.range->getSelectionKind() == slang::ast::RangeSelectionKind::Simple ||
            !getConstantInt32(step.range->right(), width) || width <= 0) {
          return false; // LCOV_EXCL_LINE: Slang requires constant simple-range bounds and positive constant indexed-range widths.
        }
        // Every bit in the selected base can be reached by an indexed
        // part-select, including selections partially outside its bounds.
        if (&step != &steps.back()) {
          return false; // LCOV_EXCL_LINE: Slang rejects chained selections after a range select.
        }
        assignedOffsets.insert(assignedOffsets.end(), offsets.begin(), offsets.end());
      } else {
        std::vector<size_t> selected;
        if (!applyStaticCombinationalSelectionStepOffsets(step, offsets, selected, true)) {
          return false;
        }
        nextCandidates.push_back(std::move(selected));
      }
    }
    candidates = std::move(nextCandidates);
  }
  for (const auto& offsets : candidates) {
    for (auto offset : offsets) {
      if (offset != std::numeric_limits<size_t>::max()) assignedOffsets.push_back(offset);
    }
  }
  return true;
}

std::vector<bool> SNLSVConstructorImpl::makeProceduralAssignedBitMask(
  SNLDesign* design,
  const Statement& stmt,
  const Expression& lhsExpr,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  bool requireDefiniteAssignment) {
  std::vector<bool> assignedMask(lhsBits.size(), false);
  const auto* current = unwrapStatement(stmt);
  auto mergeStatement = [&](const Statement& child) {
    const auto childMask = makeProceduralAssignedBitMask(
      design, child, lhsExpr, lhsBits, ignoredSymbols, requireDefiniteAssignment);
    for (size_t bit = 0; bit < assignedMask.size(); ++bit) {
      assignedMask[bit] = assignedMask[bit] || childMask[bit];
    }
  };
  // Resolve loop-dependent selections while the iteration context is live.
  if (current->kind == slang::ast::StatementKind::ForLoop ||
      current->kind == slang::ast::StatementKind::ForeachLoop) {
    const auto& loop = *current;
    std::string reason;
    if (!unrollStaticLoopStatement(loop, [&]() {
          mergeStatement(getStaticLoopBody(loop));
          return true;
        }, reason)) {
      std::fill(assignedMask.begin(), assignedMask.end(), true); // LCOV_EXCL_LINE: Loop collection / replay rejects non-unrollable loops before mask construction.
    }
    return assignedMask;
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* child : current->as<slang::ast::StatementList>().list) {
      if (child) mergeStatement(*child);
      if (isCurrentForLoopBreakRequested()) break;
    }
    return assignedMask;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    bool value = false;
    if (conditional.conditions.size() == 1 && conditional.conditions[0].expr &&
        !conditional.conditions[0].pattern &&
        tryEvaluateConstantConditionBit(*conditional.conditions[0].expr, value)) {
      if (value) mergeStatement(conditional.ifTrue);
      else if (conditional.ifFalse) mergeStatement(*conditional.ifFalse);
    } else {
      mergeStatement(conditional.ifTrue);
      if (requireDefiniteAssignment) {
        const auto falseMask = conditional.ifFalse
          ? makeProceduralAssignedBitMask(
              design, *conditional.ifFalse, lhsExpr, lhsBits, ignoredSymbols, true)
          : std::vector<bool>(lhsBits.size(), false);
        for (size_t bit = 0; bit < assignedMask.size(); ++bit) {
          assignedMask[bit] = assignedMask[bit] && falseMask[bit];
        }
      } else if (conditional.ifFalse) {
        mergeStatement(*conditional.ifFalse);
      }
    }
    return assignedMask;
  }
  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    if (!shouldSkipRuntimeConstantEval(caseStmt.expr) && isPureProceduralValue(caseStmt.expr)) {
      const auto* symbol = getConstantEvalSymbol(caseStmt.expr);
      const auto* scope = symbol ? symbol->getParentScope() : nullptr;
      if (!scope) scope = &compilation_->getRoot();
      slang::ast::EvalContext context(slang::ast::ASTContext(*scope, slang::ast::LookupLocation::max));
      context.pushEmptyFrame();
      for (const auto& [loopSymbol, loopValue] : activeForLoopConstants_) {
        const auto& variable = loopSymbol->as<slang::ast::ValueSymbol>();
        const auto& type = variable.getType().getCanonicalType();
        context.createLocal(&variable, slang::SVInt(
          type.getBitWidth(), static_cast<uint64_t>(loopValue), type.isSigned()));
      }
      const auto selector = caseStmt.expr.eval(context);
      if (selector && selector.isInteger() && !selector.integer().hasUnknown()) {
        const auto [branch, known] = caseStmt.getKnownBranch(context);
        bool stable = known;
        // A binary constant selector cannot match an X/Z item in a plain case.
        // Items after the selected arm cannot affect ordinary case priority.
        if (known) for (const auto& item : caseStmt.items) {
          for (const auto* expression : item.expressions) {
            if (!isPureProceduralValue(*expression)) stable = false;
            if (caseStmt.condition == slang::ast::CaseStatementCondition::Normal) {
              const auto value = expression->eval(context);
              if (!value || !value.isInteger()) stable = false;
            }
          }
          if (item.stmt == branch) break;
        }
        if (stable) {
          // Only the selected branch can write storage. This also handles
          // wide constants, wildcard cases, ranges and unrolled loop indices.
          if (branch) mergeStatement(*branch);
          return assignedMask;
        }
      }
    }
    if (requireDefiniteAssignment) {
      const Statement* fallback = caseStmt.defaultCase;
      if (useLastCombinationalCaseItemAsFallback(caseStmt)) {
        fallback = caseStmt.items.back().stmt;
      }
      if (!fallback) return assignedMask;
      mergeStatement(*fallback);
      for (const auto& item : caseStmt.items) {
        const auto itemMask = makeProceduralAssignedBitMask(
          design, *item.stmt, lhsExpr, lhsBits, ignoredSymbols, true);
        for (size_t bit = 0; bit < assignedMask.size(); ++bit) {
          assignedMask[bit] = assignedMask[bit] && itemMask[bit];
        }
      }
    } else {
      for (const auto& item : caseStmt.items) mergeStatement(*item.stmt);
      if (caseStmt.defaultCase) mergeStatement(*caseStmt.defaultCase);
    }
    return assignedMask;
  }
  std::unordered_map<SNLBitNet*, size_t> lhsBitOffsets;
  lhsBitOffsets.reserve(lhsBits.size());
  for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
    if (lhsBits[bit]) {
      lhsBitOffsets.emplace(lhsBits[bit], bit);
    }
  }

  std::vector<const Expression*> assignedExpressions;
  std::string failureReason;
  if (!collectAssignedLHSExpressions(
        stmt,
        assignedExpressions,
        &failureReason,
        false,
        false,
        ignoredSymbols)) {
    // LCOV_EXCL_START
    std::fill(assignedMask.begin(), assignedMask.end(), true);
    return assignedMask;
    // LCOV_EXCL_STOP
  }

  std::vector<const Expression*> assignedLeaves;
  for (const auto* assignedExpr : assignedExpressions) {
    if (assignedExpr) {
      appendFlattenedConcatenationLHSExpressions(*assignedExpr, assignedLeaves);
    }
  }
  for (const auto* assignedExpr : assignedLeaves) {
    if (!assignedExpr) {
      continue; // LCOV_EXCL_LINE
    }
    if (stripConversions(*assignedExpr)->kind == slang::ast::ExpressionKind::Streaming) {
      std::vector<SNLBitNet*> streamBits;
      if (!resolveStreamingLHSBits(design, *assignedExpr, streamBits)) {
        std::fill(assignedMask.begin(), assignedMask.end(), true);
        return assignedMask;
      }
      for (auto* bit : streamBits) {
        if (auto found = lhsBitOffsets.find(bit); found != lhsBitOffsets.end()) {
          assignedMask[found->second] = true;
        }
      }
      continue;
    }
    const auto* trackedAssignedExpr = getTrackedAlwaysCombLHS(assignedExpr);
    const bool targetsTrackedLhs =
      sameLhs(assignedExpr, &lhsExpr) ||
      sameLhs(trackedAssignedExpr, &lhsExpr) ||
      isTrackedSelectionSubLhsOf(assignedExpr, &lhsExpr);
    if (!targetsTrackedLhs &&
        stripConversions(*assignedExpr)->kind != slang::ast::ExpressionKind::Concatenation &&
        stripConversions(lhsExpr)->kind != slang::ast::ExpressionKind::Concatenation) {
      continue;
    }

    if (targetsTrackedLhs && !sameLhs(assignedExpr, &lhsExpr) &&
        !hasDynamicSelectionInLHS(*assignedExpr)) {
      std::vector<size_t> offsets;
      if (collectProceduralAssignmentOffsets(*assignedExpr, lhsExpr, lhsBits.size(), offsets)) {
        for (auto offset : offsets) assignedMask[offset] = true;
        continue;
      }
    }

    if (hasDynamicSelectionInLHS(*assignedExpr)) {
      if (targetsTrackedLhs) {
        if (!requireDefiniteAssignment) {
          std::vector<size_t> assignedOffsets;
          if (collectProceduralAssignmentOffsets(
                *assignedExpr, lhsExpr, lhsBits.size(), assignedOffsets)) {
            for (const auto offset : assignedOffsets) {
              assignedMask[offset] = true;
            }
          } else {
            std::fill(assignedMask.begin(), assignedMask.end(), true); // LCOV_EXCL_LINE: Typed selection shapes satisfy the offset helper invariants.
          }
        }
        continue;
      }
      continue; // LCOV_EXCL_LINE: Unrelated scalar targets are skipped above; dynamic concatenation targets are rejected before masking.
    }

    std::vector<SNLBitNet*> assignedBits;
    if (!resolveAssignmentLHSBits(
          design,
          *assignedExpr,
          assignedBits,
          nullptr,
          true)) {
      // LCOV_EXCL_START
      // Dynamic selected LHS forms that cannot be reduced to a fixed bit
      // set are handled above. This is a defensive fallback for future
      // fixed-LHS shapes that collect successfully but cannot resolve.
      std::fill(assignedMask.begin(), assignedMask.end(), true);
      return assignedMask;
      // LCOV_EXCL_STOP
    }

    for (auto* assignedBit : assignedBits) {
      const auto found = lhsBitOffsets.find(assignedBit);
      if (found != lhsBitOffsets.end()) {
        assignedMask[found->second] = true;
      }
    }
  }
  return assignedMask;
}

bool SNLSVConstructorImpl::checkCombinationalBlockCycles(
  SNLDesign* design,
  NLID::DesignObjectID firstInstanceID,
  std::string& failureReason) const {
  // Use bit-level timing arcs: treating every vector output as dependent
  // on every input would invent cycles between independent mux lanes.
  std::unordered_map<SNLBitNet*, std::vector<SNLBitNet*>> consumers;
  std::unordered_map<SNLBitNet*, size_t> indegree;
  for (auto* instance : design->getInstances()) {
    if (instance->getID() < firstInstanceID) {
      continue;
    }
    for (auto* output : instance->getInstTerms()) {
      auto* outputNet = output->getNet();
      if (!outputNet || outputNet->isConstant() ||
          output->getDirection() != SNLTerm::Direction::Output) {
        continue;
      }
      for (auto* input : SNLDesignModeling::getCombinatorialInputs(output)) {
        auto* inputNet = input->getNet();
        if (!inputNet || inputNet->isConstant()) {
          continue;
        }
        consumers[inputNet].push_back(outputNet);
        indegree.try_emplace(inputNet, 0);
        ++indegree[outputNet];
      }
    }
  }
  // Iterative topological removal also handles very deep arithmetic trees
  // without recursion or an arbitrary traversal-depth limit.
  std::vector<SNLBitNet*> ready;
  for (const auto& [net, degree] : indegree) {
    if (!degree) {
      ready.push_back(net);
    }
  }
  for (size_t index = 0; index < ready.size(); ++index) {
    auto found = consumers.find(ready[index]);
    if (found == consumers.end()) {
      continue;
    }
    for (auto* output : found->second) {
      if (!--indegree[output]) {
        ready.push_back(output);
      }
    }
  }
  if (ready.size() == indegree.size()) {
    return true;
  }
  failureReason = "combinational cycle inside procedural block";
  // Follow remaining predecessors in stable net order to identify a cycle.
  // Removed vertices cannot participate, including paths through storage.
  std::unordered_map<SNLBitNet*, SNLBitNet*> predecessor;
  SNLBitNet* start = nullptr;
  for (const auto& [input, outputs] : consumers) {
    if (!indegree.at(input)) continue;
    for (auto* output : outputs) {
      if (!indegree.at(output)) continue;
      auto& previous = predecessor[output];
      if (!previous || input->getNLID() < previous->getNLID()) previous = input;
      if (!start || output->getNLID() < start->getNLID()) start = output;
    }
  }
  std::vector<SNLBitNet*> path;
  while (start) {
    const auto found = std::find(path.begin(), path.end(), start);
    if (found != path.end()) {
      failureReason += ": ";
      size_t count = 0;
      for (auto item = found; item != path.end() && count < 16; ++item, ++count) {
        if (count) failureReason += " <- ";
        failureReason += (*item)->getString();
      }
      failureReason += " <- " + start->getString();
      break;
    }
    path.push_back(start);
    start = predecessor.at(start);
  }
  return false;
}

bool SNLSVConstructorImpl::isPureProceduralValue(const Expression& expression) {
  std::unordered_set<const slang::ast::SubroutineSymbol*> active;
  bool pure = true;
  bool constantFunctionContext = false;
  std::function<void(const Expression&)> inspect;
  inspect = [&](const Expression& value) {
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::AssignmentExpression&) { pure = false; },
      [&](auto& visitor, const slang::ast::UnaryExpression& unary) {
        if (unary.op == slang::ast::UnaryOperator::Preincrement ||
            unary.op == slang::ast::UnaryOperator::Postincrement ||
            unary.op == slang::ast::UnaryOperator::Predecrement ||
            unary.op == slang::ast::UnaryOperator::Postdecrement) pure = false;
        visitor.visitDefault(unary);
      },
      [&](auto& visitor, const slang::ast::CallExpression& call) {
        if (call.isSystemCall()) {
          const auto& system = std::get<slang::ast::CallExpression::SystemCallInfo>(call.subroutine).subroutine;
          const auto name = call.getSubroutineName();
          // Queries in a proven constant function can refer to formals or
          // locals whose values have not been replayed by this purity walk.
          const bool sizingQuery = name == "$bits" || name == "$size" ||
            name == "$dimensions" || name == "$unpacked_dimensions" ||
            name == "$left" || name == "$right" || name == "$low" ||
            name == "$high" || name == "$increment";
          const bool valueOnly = name == "$signed" || name == "signed" ||
            name == "$unsigned" || name == "unsigned" || name == "$countones" ||
            name == "$clog2" || (constantFunctionContext && sizingQuery);
          int64_t constant = 0;
          if (system->kind != slang::ast::SubroutineKind::Function || system->hasOutputArgs ||
              system->neverReturns || (!valueOnly &&
                (name.empty() || name.front() != '$' || !getConstantInt64(call, constant)))) {
            pure = false;
            return;
          }
          visitor.visitDefault(call);
          return;
        }
        if (!canEvaluateConstantFunctionCall(call)) {
          pure = false;
          return;
        }
        const auto* subroutine = std::get<0>(call.subroutine);
        if (subroutine->defaultLifetime != slang::ast::VariableLifetime::Automatic) {
          pure = false;
          return;
        }
        if (!active.insert(subroutine).second) { pure = false; return; }
        const bool savedConstantContext = constantFunctionContext;
        const auto* folded = call.getConstant();
        int64_t constantValue = 0;
        constantFunctionContext = constantFunctionContext || (folded && *folded) ||
          getConstantInt64(call, constantValue);
        const auto constantContextGuard = slang::ScopeGuard([&]() {
          constantFunctionContext = savedConstantContext;
        });
        // Prove loop termination using the same static-loop evaluator as
        // lowering, with constant actuals bound before visiting the body.
        std::vector<std::pair<const Symbol*, int64_t>> constants;
        const auto formals = subroutine->getArguments();
        const auto actuals = call.arguments();
        for (size_t argument = 0; argument < formals.size(); ++argument) {
          int64_t value = 0;
          if (getConstantInt64(*actuals[argument], value)) constants.emplace_back(formals[argument], value);
        }
        const auto savedConstants = activeForLoopConstants_.size();
        activeForLoopConstants_.insert(activeForLoopConstants_.end(), constants.begin(), constants.end());
        const auto constantsGuard = slang::ScopeGuard([&]() { activeForLoopConstants_.resize(savedConstants); });
        auto body = slang::ast::makeVisitor(
          [&](auto& visitor, const std::derived_from<Statement> auto& statement) {
            if (statement.kind == slang::ast::StatementKind::ForLoop ||
                statement.kind == slang::ast::StatementKind::ForeachLoop) {
              std::string reason;
              if (!unrollStaticLoopStatement(statement, [&]() {
                    getStaticLoopBody(statement).visit(visitor);
                    return pure;
                  }, reason)) pure = false;
              return;
            }
            switch (statement.kind) {
              case slang::ast::StatementKind::Empty:
              case slang::ast::StatementKind::Block:
              case slang::ast::StatementKind::List:
              case slang::ast::StatementKind::Conditional:
              case slang::ast::StatementKind::Case:
              case slang::ast::StatementKind::ExpressionStatement:
              case slang::ast::StatementKind::Return:
              case slang::ast::StatementKind::Break:
                visitor.visitDefault(statement);
                break;
              default: pure = false; break;
            }
          },
          [&](auto&, const slang::ast::VariableDeclStatement& declaration) {
            if (declaration.symbol.lifetime != slang::ast::VariableLifetime::Automatic) pure = false;
            if (const auto* initializer = declaration.symbol.getInitializer()) inspect(*initializer);
          },
          [&](auto& visitor, const slang::ast::UnaryExpression& unary) {
            if (unary.op == slang::ast::UnaryOperator::Preincrement ||
                unary.op == slang::ast::UnaryOperator::Postincrement ||
                unary.op == slang::ast::UnaryOperator::Predecrement ||
                unary.op == slang::ast::UnaryOperator::Postdecrement) {
              const slang::ast::ValueSymbol* root = nullptr;
              if (!tryGetRootValueSymbolReference(unary.operand(), root) ||
                  !root || !isSymbolInSubroutineScope(*root, *subroutine) ||
                  std::any_of(activeForLoopConstants_.begin(), activeForLoopConstants_.end(),
                    [&](const auto& entry) { return entry.first == root; })) pure = false;
            }
            visitor.visitDefault(unary);
          },
          [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
            const slang::ast::ValueSymbol* root = nullptr;
            if (!tryGetRootValueSymbolReference(assignment.left(), root) ||
                !root || !isSymbolInSubroutineScope(*root, *subroutine) ||
                std::any_of(activeForLoopConstants_.begin(), activeForLoopConstants_.end(),
                  [&](const auto& entry) { return entry.first == root; })) pure = false;
            assignment.left().visit(visitor);
            inspect(assignment.right());
          },
          [&](auto&, const slang::ast::CallExpression& nested) { inspect(nested); });
        subroutine->getBody().visit(body);
        active.erase(subroutine);
        visitor.visitDefault(call);
      });
    value.visit(visitor);
  };
  inspect(expression);
  return pure;
}

const std::unordered_set<const slang::ast::ValueSymbol*>& SNLSVConstructorImpl::getReadValueSymbols() {
  if (!readValueSymbols_) {
    readValueSymbols_.emplace();
    auto visitor = slang::ast::makeVisitor(
      [&](auto& visitor, const slang::ast::CallExpression& call) {
        // Output / inout actuals can be wrapped in an implicit assignment.
        // Conservatively keep their incoming storage values: a callee can
        // consume an inout or ref argument without a direct caller read.
        for (const auto* argument : call.arguments()) {
          const auto* actual = stripConnectionLValueArgConversions(*argument, true);
          const slang::ast::ValueSymbol* symbol = nullptr;
          if (actual && tryGetRootValueSymbolReference(*actual, symbol) && symbol) {
            readValueSymbols_->insert(symbol);
          }
        }
        visitor.visitDefault(call);
      },
      [&](auto&, const slang::ast::ValueExpressionBase& value) {
        readValueSymbols_->insert(&value.symbol);
      },
      [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
        assignment.right().visit(visitor);
        if (assignment.op) assignment.left().visit(visitor);
        else collectProceduralLHSIndexSymbols(assignment.left(), *readValueSymbols_);
      });
    compilation_->getRoot().visit(visitor);
  }
  return *readValueSymbols_;
}

bool SNLSVConstructorImpl::isProceduralTemporary(
  const Statement& stmt,
  const slang::ast::ValueSymbol& symbol) {
  if (symbol.kind != SymbolKind::Variable) return false;
  const auto* scope = symbol.getParentScope();
  const auto* instance = scope ? scope->getContainingInstance() : nullptr;
  if (!instance || instance->getDefinition().definitionKind != slang::ast::DefinitionKind::Module) {
    return false;
  }
  if (!proceduralReferenceOwners_) {
    // Ports can expose a variable without an expression reference. A
    // hierarchical reference or use outside one process also exposes storage.
    auto& owners = proceduralReferenceOwners_.emplace();
    const Statement* owner = nullptr;
    const auto record = [&](const slang::ast::ValueSymbol& value, const Statement* body) {
      auto [it, inserted] = owners.try_emplace(&value, body);
      if (!inserted && it->second != body) it->second = nullptr;
    };
    const auto recordPort = [&](auto& visitor, const PortSymbol& port) {
      if (port.internalSymbol && port.internalSymbol->kind == SymbolKind::Variable) {
        record(port.internalSymbol->as<slang::ast::VariableSymbol>(), nullptr);
      }
      if (const auto* expr = port.getInternalExpr()) expr->visit(visitor);
    };
    auto visitor = slang::ast::makeVisitor(
      [&](auto& visitor, const slang::ast::ProceduralBlockSymbol& block) {
        const auto* previous = owner;
        owner = &block.getBody();
        visitor.visitDefault(block);
        owner = previous;
      },
      [&](auto&, const slang::ast::ValueExpressionBase& value) {
        record(value.symbol,
          value.kind == slang::ast::ExpressionKind::HierarchicalValue ? nullptr : owner);
      },
      [&](auto& visitor, const PortSymbol& port) {
        recordPort(visitor, port);
        visitor.visitDefault(port);
      },
      [&](auto& visitor, const slang::ast::MultiPortSymbol& port) {
        for (const auto* part : port.ports) recordPort(visitor, *part);
      });
    compilation_->getRoot().visit(visitor);
  }
  const auto found = proceduralReferenceOwners_->find(&symbol);
  return found != proceduralReferenceOwners_->end() && found->second == &stmt;
}

bool SNLSVConstructorImpl::readsOnlyWrittenProceduralBits(
  const Statement& stmt,
  const Expression& target,
  const slang::ast::ValueSymbol& symbol,
  size_t width) {
  using Kind = slang::ast::StatementKind;
  using WrittenBits = std::vector<bool>;
  const auto intersect = [](WrittenBits& left, const WrittenBits& right) {
    for (size_t bit = 0; bit < left.size(); ++bit) left[bit] = left[bit] && right[bit];
  };
  const auto canRead = [&](const Expression& expr, const WrittenBits& written) {
    if (std::ranges::all_of(written, [](bool bit) { return bit; })) return true;
    bool readsIncoming = false;
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::ValueExpressionBase& value) {
        readsIncoming |= &value.symbol == &symbol;
      });
    expr.visit(visitor);
    return !readsIncoming;
  };
  // Every branch starts with its incoming writes. A bit is definitely written
  // at a join only if all paths wrote it, including an implicit empty arm.
  const auto analyze = [&](const auto& analyze, const Statement& statement,
                           WrittenBits& written) -> bool {
    const auto* current = unwrapStatement(statement);
    if (!current || current->kind == Kind::Empty) return true;
    switch (current->kind) {
      case Kind::List:
        for (const auto* child : current->as<slang::ast::StatementList>().list) {
          if (child && !analyze(analyze, *child, written)) return false;
        }
        return true;
      case Kind::Conditional: {
        const auto& branch = current->as<slang::ast::ConditionalStatement>();
        for (const auto& condition : branch.conditions) {
          if (condition.pattern || (condition.expr && !canRead(*condition.expr, written))) return false;
        }
        auto onTrue = written;
        if (!analyze(analyze, branch.ifTrue, onTrue) ||
            (branch.ifFalse && !analyze(analyze, *branch.ifFalse, written))) return false;
        intersect(written, onTrue);
        return true;
      }
      case Kind::Case: {
        const auto& branch = current->as<slang::ast::CaseStatement>();
        if (!canRead(branch.expr, written)) return false;
        auto outgoing = written;
        if (branch.defaultCase && !analyze(analyze, *branch.defaultCase, outgoing)) return false;
        for (const auto& item : branch.items) {
          for (const auto* expr : item.expressions) {
            if (!canRead(*expr, written)) return false;
          }
          auto arm = written;
          if (!analyze(analyze, *item.stmt, arm)) return false;
          intersect(outgoing, arm);
        }
        written = std::move(outgoing);
        return true;
      }
      case Kind::ForLoop:
      case Kind::ForeachLoop: {
        if (current->kind == Kind::ForLoop) {
          const auto& loop = current->as<slang::ast::ForLoopStatement>();
          for (const auto* init : loop.initializers) {
            if (!canRead(*init, written)) return false;
          }
          if (loop.stopExpr && !canRead(*loop.stopExpr, written)) return false;
          for (const auto* step : loop.steps) {
            if (!canRead(*step, written)) return false;
          }
        } else if (!canRead(current->as<slang::ast::ForeachLoopStatement>().arrayRef, written)) {
          return false;
        }
        std::string unusedReason;
        return unrollStaticLoopStatement(*current, [&]() {
          return analyze(analyze, getStaticLoopBody(*current), written);
        }, unusedReason);
      }
      case Kind::VariableDeclaration: {
        const auto* initializer = current->as<slang::ast::VariableDeclStatement>().symbol.getInitializer();
        return !initializer || canRead(*initializer, written);
      }
      case Kind::ExpressionStatement:
        break;
      default:
        return false;
    }

    const Expression* lhs = nullptr;
    AssignAction action;
    if (!extractAssignment(*current, lhs, action) || !lhs) {
      return canRead(current->as<slang::ast::ExpressionStatement>().expr, written);
    }
    if (action.rhs && !canRead(*action.rhs, written)) return false;
    if (assignmentActionRequiresCurrentBits(action) && !canRead(*lhs, written)) return false;
    std::vector<const Expression*> leaves;
    appendFlattenedConcatenationLHSExpressions(*lhs, leaves);
    auto after = written;
    for (const auto* leaf : leaves) {
      const slang::ast::ValueSymbol* root = nullptr;
      if (!tryGetRootValueSymbolReference(*leaf, root) || hasDynamicSelectionInLHS(*leaf)) {
        // A runtime destination selector can read the incoming value.
        if (!canRead(*leaf, written)) return false;
        continue;
      }
      if (root != &symbol || action.scheduling != ProceduralAssignmentScheduling::Blocking) continue;
      if (sameLhs(leaf, &target)) {
        std::fill(after.begin(), after.end(), true);
      } else {
        std::vector<size_t> offsets;
        if (collectProceduralAssignmentOffsets(*leaf, target, width, offsets)) {
          for (const auto bit : offsets) after[bit] = true;
        }
      }
    }
    written = std::move(after);
    return true;
  };
  WrittenBits written(width, false);
  return analyze(analyze, stmt, written);
}

void SNLSVConstructorImpl::collectGuardedForLoops(
  const Statement& stmt,
  GuardedForLoops& loops) {
  using namespace slang::ast;
  auto visitor = slang::ast::makeVisitor(
    [&](auto& visitor, const ForLoopStatement& loop) {
      visitor.visitDefault(loop);
      const auto limit = getRuntimeForLoopLimit(loop);
      if (!limit || (limit->bound.kind != SymbolKind::Net &&
                     limit->bound.kind != SymbolKind::Variable)) return;

      const Symbol* index = nullptr;
      int64_t initial = 0;
      bool execute = false;
      std::string reason;
      if (!extractForLoopControl(loop, index, initial, reason) || initial < 0 ||
          evaluateForLoopStopCondition(*loop.stopExpr, *index, initial, execute, reason)) return;

      // Independent guards preserve loop exit only when the original test
      // cannot become true again after failing. The index increases without
      // wrapping, and the bound must stay fixed throughout the loop.
      bool safe = true;
      const auto checkWrite = [&](const Expression& lhs) {
        const ValueSymbol* root = nullptr;
        if (tryGetRootValueSymbolReference(lhs, root)) {
          safe &= root != index && root != &limit->bound;
        } else {
          std::unordered_set<const ValueSymbol*> symbols;
          collectExpressionRootValueSymbols(lhs, symbols);
          safe &= !symbols.contains(&index->as<ValueSymbol>()) &&
                  !symbols.contains(&limit->bound);
        }
      };
      auto effects = slang::ast::makeVisitor(
        [&](auto& visitor, const AssignmentExpression& assignment) {
          checkWrite(assignment.left());
          visitor.visitDefault(assignment);
        },
        [&](auto& visitor, const UnaryExpression& unary) {
          using Op = UnaryOperator;
          if (unary.op == Op::Preincrement || unary.op == Op::Postincrement ||
              unary.op == Op::Predecrement || unary.op == Op::Postdecrement) {
            checkWrite(unary.operand());
          }
          visitor.visitDefault(unary);
        },
        [&](auto&, const CallExpression& call) { safe &= isPureProceduralValue(call); },
        [&](auto&, const BreakStatement&) { safe = false; },
        [&](auto&, const ContinueStatement&) { safe = false; },
        [&](auto&, const ReturnStatement&) { safe = false; });
      loop.body.visit(effects);
      if (safe) loops.try_emplace(&loop, loop, ForLoopRange{initial, limit->exclusiveUpperBound});
    });
  stmt.visit(visitor);
}

bool SNLSVConstructorImpl::lowerCombinationalProceduralBlock(
  SNLDesign* design,
  const Statement& stmt,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  bool allowNonBlockingAssignments) {
  GuardedForLoops guardedLoops;
  collectGuardedForLoops(stmt, guardedLoops);
  const auto* savedGuardedLoops = activeGuardedForLoops_;
  activeGuardedForLoops_ = &guardedLoops;
  const auto loopGuard = slang::ScopeGuard([&]() { activeGuardedForLoops_ = savedGuardedLoops; });

  NLID::DesignObjectID firstInstanceID = 0;
  for (auto* instance : design->getInstances()) {
    firstInstanceID = std::max(firstInstanceID, instance->getID() + 1);
  }
  ProceduralAssignmentSchedulingSummary schedulingSummary;
  ProceduralSchedulingPathState schedulingPathState;
  if (!analyzeProceduralAssignmentScheduling(
        stmt, schedulingSummary, schedulingPathState, failureReason, ignoredSymbols,
        !allowNonBlockingAssignments)) {
    return false; // LCOV_EXCL_LINE: scheduling-analysis failure propagation.
  }
  if (schedulingSummary.hasNonBlocking && !allowNonBlockingAssignments) {
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>> pendingNonBlocking;
    if (!analyzeCombinationalNonBlockingSafety(
          stmt, pendingNonBlocking, failureReason)) {
      return false;
    }
    reportWarning("nonblocking_assignment_in_combinational_block",
      "lowering non-blocking assignments in combinational logic in program order", sourceRange);
    allowNonBlockingAssignments = true;
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  const auto designName = design->getName().getString();
  const auto makeCombinationalLHSScopeName =
    [&](const Expression& lhsExpr, size_t bitWidth) {
      std::ostringstream name;
      name << "SNLSVConstructorImpl::lowerCombinationalProceduralBlock.lhs("
           << designName;
      auto baseName = getExpressionBaseName(lhsExpr);
      if (!baseName.empty()) {
        name << ":" << baseName;
      }
      if (auto lhsSourceInfo = getSourceInfo(getSourceRange(lhsExpr))) {
        name << "@" << lhsSourceInfo->line;
      }
      name << ":w" << bitWidth << ")";
      return name.str();
    };
  const auto makeCombinationalLHSStepScopeName =
    [&](const char* phase,
        const Expression& lhsExpr,
        std::optional<size_t> bitWidth = std::nullopt,
        std::optional<size_t> tempIndex = std::nullopt,
        std::optional<size_t> changedBits = std::nullopt) {
      std::ostringstream name;
      name << "SNLSVConstructorImpl::lowerCombinationalProceduralBlock." << phase << "("
           << designName;
      auto baseName = getExpressionBaseName(lhsExpr);
      if (!baseName.empty()) {
        name << ":" << baseName;
      }
      if (auto lhsSourceInfo = getSourceInfo(getSourceRange(lhsExpr))) {
        name << "@" << lhsSourceInfo->line;
      }
      if (bitWidth) {
        name << ":w" << *bitWidth;
      }
      if (tempIndex) {
        name << ":t" << *tempIndex;
      }
      if (changedBits) {
        name << ":c" << *changedBits;
      }
      name << ")";
      return name.str();
    };
#endif
  std::vector<const Expression*> lhsExpressions;
  CombinationalSubtreeSummaryCache subtreeSummaryCache;
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(
      std::string("SNLSVConstructorImpl::lowerCombinationalProceduralBlock.collectAssignedLHS(") +
      designName + ")");
#endif
    if (!collectAssignedLHSExpressions(
          stmt,
          lhsExpressions,
          &failureReason,
          true,
          false,
          ignoredSymbols)) {
      return false;
    }
  }

  std::unordered_set<const slang::ast::ValueSymbol*> unreadLocals;
  const auto& reads = getReadValueSymbols();
  for (const auto* lhs : lhsExpressions) {
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (lhs && tryGetRootValueSymbolReference(*lhs, symbol) && symbol &&
        symbol->getParentScope() &&
        symbol->getParentScope()->asSymbol().kind == SymbolKind::StatementBlock &&
        !reads.contains(symbol)) unreadLocals.insert(symbol);
  }
  auto effects = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::AssignmentExpression& assignment) {
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (tryGetRootValueSymbolReference(assignment.left(), symbol) && unreadLocals.contains(symbol) &&
          !isPureProceduralValue(assignment.right())) unreadLocals.erase(symbol);
    });
  stmt.visit(effects);
  auto effectiveIgnored = ignoredSymbols ? *ignoredSymbols :
    std::unordered_set<const slang::ast::ValueSymbol*>{};
  effectiveIgnored.insert(unreadLocals.begin(), unreadLocals.end());
  if (!effectiveIgnored.empty()) ignoredSymbols = &effectiveIgnored;

  // Detect storage before replay: every target and every later read must
  // start with the same retained value, independently of target visit order.
  std::unordered_set<SNLBitNet*> retainedBits;
  std::unordered_set<const slang::ast::ValueSymbol*> temporarySymbols;
  for (const auto* lhs : lhsExpressions) {
    if (!lhs || shouldIgnoreTrackedLHS(lhs, ignoredSymbols)) continue;
    std::vector<SNLBitNet*> bits;
    std::string resolutionFailure;
    if (!resolveAssignmentLHSBits(design, *lhs, bits, &resolutionFailure, true)) continue;
    const auto assigned = makeProceduralAssignedBitMask(
      design, stmt, *lhs, bits, ignoredSymbols);
    const auto definite = makeProceduralAssignedBitMask(
      design, stmt, *lhs, bits, ignoredSymbols, true);
    std::ostringstream missing;
    bool checkedTemporary = false;
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      if (assigned[bit] && !definite[bit]) {
        // A temporary can be unwritten on paths that never read its old value.
        // Keep its writes in procedural replay so branch-local reads still see them.
        if (!checkedTemporary) {
          checkedTemporary = true;
          const slang::ast::ValueSymbol* symbol = nullptr;
          if (tryGetRootValueSymbolReference(*lhs, symbol) && symbol &&
              getTrackedAlwaysCombLHS(lhs) == lhs &&
              schedulingSummary.schedulingBySymbol.contains(symbol) &&
              schedulingSummary.schedulingBySymbol.at(symbol) == 1u &&
              isProceduralTemporary(stmt, *symbol) &&
              readsOnlyWrittenProceduralBits(stmt, *lhs, *symbol, bits.size())) {
            temporarySymbols.insert(symbol);
            break;
          }
        }
        if (retainedBits.insert(bits[bit]).second) {
          missing << " " << bits[bit]->getString();
        }
      }
    }
    if (!missing.str().empty()) {
      reportWarning("inferred_latch_in_combinational_block",
        "Latch inferred for variable " + describeLHSForDiagnostics(*lhs) +
        ": not assigned on every path; retained bits:" + missing.str(),
        getSourceRange(*lhs));
    }
  }
  if (!retainedBits.empty()) {
    if (schedulingSummary.hasNonBlocking) {
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>> pending;
      if (!analyzeCombinationalNonBlockingSafety(stmt, pending, failureReason)) return false;
    }
    if (!lowerIndependentLatchWrites(
          design, stmt, sourceRange, failureReason, &retainedBits, ignoredSymbols, &temporarySymbols)) {
      failureReason = "incomplete combinational assignment requires latch inference: " + failureReason;
      return false;
    }
    return checkCombinationalBlockCycles(design, firstInstanceID, failureReason);
  }

  ProceduralReplayDependencyMap replayDependencyMap;
  {
    std::unordered_set<const slang::ast::ValueSymbol*> conditionSymbols;
    collectProceduralReplayDependencies(
      stmt,
      replayDependencyMap,
      conditionSymbols,
      ignoredSymbols);
  }

  for (const auto* rawLhsExpr : lhsExpressions) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif
    if (!rawLhsExpr || shouldIgnoreTrackedLHS(rawLhsExpr, ignoredSymbols)) {
      continue;
    }
    const auto* lhsExpr = getTrackedAlwaysCombLHS(rawLhsExpr);
    if (!lhsExpr) {
      continue; // LCOV_EXCL_LINE
    }
    std::vector<SNLBitNet*> lhsBits;
    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(
        makeCombinationalLHSStepScopeName("resolveLHSBits", *lhsExpr));
#endif
      if (!resolveAssignmentLHSBits(
            design,
            *lhsExpr,
            lhsBits,
            &failureReason,
            true)) {
        return false;
      }
    }
    if (lhsBits.empty()) {
      continue; // LCOV_EXCL_LINE
    }
    const slang::ast::ValueSymbol* trackedSymbol = nullptr;
    std::unordered_set<const slang::ast::ValueSymbol*> replaySymbols;
    const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbolsPtr = nullptr;
    if (tryGetRootValueSymbolReference(*lhsExpr, trackedSymbol)) {
      replaySymbols =
        getProceduralReplayRelevantSymbols(*trackedSymbol, replayDependencyMap);
      replaySymbolsPtr = &replaySymbols;
    }

    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(makeCombinationalLHSScopeName(*lhsExpr, lhsBits.size()));
#endif
      const auto assignedBitMask = makeProceduralAssignedBitMask(
        design,
        stmt,
        *lhsExpr,
        lhsBits,
        ignoredSymbols);
      std::vector<SNLBitNet*> dataBits =
        makeCombinationalInitialBits(design, lhsBits);
      ProceduralReplayEnv replayEnv;
      if (trackedSymbol) {
        replayEnv[trackedSymbol] = dataBits;
      }
      auto* savedActiveProceduralReplayEnv = activeProceduralReplayEnv_;
      if (trackedSymbol) {
        activeProceduralReplayEnv_ = &replayEnv;
      }
      const auto activeProceduralReplayEnvGuard = slang::ScopeGuard([&]() {
        activeProceduralReplayEnv_ = savedActiveProceduralReplayEnv;
      });
      bool clippedWrite = false;
      auto* savedClippedWrite = activeClippedCombinationalWrite_;
      activeClippedCombinationalWrite_ = &clippedWrite;
      const auto clippedWriteGuard = slang::ScopeGuard([&]() {
        activeClippedCombinationalWrite_ = savedClippedWrite;
      });
      size_t tempIndex = 0;
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(
          makeCombinationalLHSStepScopeName(
            "replayStatements",
            *lhsExpr,
            lhsBits.size()));
#endif
        if (!applyCombinationalStatementForLhs(
              design,
              stmt,
              *lhsExpr,
              lhsBits,
              dataBits,
              tempIndex,
              failureReason,
              ignoredSymbols,
              &subtreeSummaryCache,
              replaySymbolsPtr)) {
          return false;
        }
      }
      if (clippedWrite) {
        const auto definiteMask = makeProceduralAssignedBitMask(
          design, stmt, *lhsExpr, lhsBits, ignoredSymbols, true);
        for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
          if (assignedBitMask[bit] && !definiteMask[bit]) {
            failureReason = "ignored constant select write leaves combinational target incompletely assigned: " +
              describeLHSForDiagnostics(*lhsExpr);
            return false;
          }
        }
      }
      size_t changedBits = 0;
      for (size_t i = 0; i < lhsBits.size(); ++i) {
        if (dataBits[i] != lhsBits[i]) {
          ++changedBits;
        }
      }
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(
          makeCombinationalLHSStepScopeName(
            "emitAssigns",
            *lhsExpr,
            lhsBits.size(),
            tempIndex,
            changedBits));
#endif
        for (size_t i = 0; i < lhsBits.size(); ++i) {
          if (!assignedBitMask[i] || dataBits[i] == lhsBits[i]) {
            continue;
          }
          createAssignInstance(design, dataBits[i], lhsBits[i], sourceRange);
        }
      }
    }
  }
  return checkCombinationalBlockCycles(design, firstInstanceID, failureReason);
}
}  // namespace naja::NL::svconstructor
