// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

bool SNLSVConstructorImpl::applySequentialStatementForLhs(
  SNLDesign* design,
  const Statement& stmt,
  const Expression& lhsExpr,
  SNLNet* lhsNet,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::string& baseName,
  std::vector<SNLBitNet*>& dataBits,
  std::vector<SNLBitNet*>& incrementerBits,
  size_t& tempIndex,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  SequentialStatementAssignmentCache* assignmentCache,
  PendingMuxSelection* pendingResult) {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current)) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    // Local variable declarations inside always_ff blocks are bookkeeping
    // statements and do not directly drive tracked sequential LHS targets.
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!applySequentialStatementForLhs(
            design,
            *item,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            assignmentCache,
            item == list.back() ? pendingResult : nullptr)) {
        return false;
      }
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::ForLoop ||
      current->kind == slang::ast::StatementKind::ForeachLoop) {
    const auto& forStmt = *current;
    return unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return applySequentialStatementForLhs(
          design,
          getStaticLoopBody(forStmt),
          lhsExpr,
          lhsNet,
          lhsBits,
          baseName,
          dataBits,
          incrementerBits,
          tempIndex,
          failureReason,
          ignoredSymbols,
          assignmentCache);
      },
      failureReason);
  }

  if ((current->kind == slang::ast::StatementKind::Conditional ||
       current->kind == slang::ast::StatementKind::Case) &&
      !statementMayAssignTrackedSequentialLHS(
        *current,
        lhsExpr,
        ignoredSymbols,
        assignmentCache)) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    const auto& conditionExpr = *condStmt.conditions[0].expr;
    int64_t constantConditionValue = 0;
    if (getConstantInt64(conditionExpr, constantConditionValue)) {
      const Statement* selectedStmt = constantConditionValue ? &condStmt.ifTrue : condStmt.ifFalse;
      if (!selectedStmt) {
        return true;
      }
      return applySequentialStatementForLhs(
        design,
        *selectedStmt,
        lhsExpr,
        lhsNet,
        lhsBits,
        baseName,
        dataBits,
        incrementerBits,
        tempIndex,
        failureReason,
        ignoredSymbols,
        assignmentCache);
    }

    PendingMuxSelection trueSelection, falseSelection;
    std::vector<SNLBitNet*> trueBits = dataBits;
    if (!applySequentialStatementForLhs(
          design,
          condStmt.ifTrue,
          lhsExpr,
          lhsNet,
          lhsBits,
          baseName,
          trueBits,
          incrementerBits,
          tempIndex,
          failureReason,
          ignoredSymbols,
          assignmentCache, &trueSelection)) {
      return false; // LCOV_EXCL_LINE
    }

    std::vector<SNLBitNet*> falseBits = dataBits;
    if (condStmt.ifFalse) {
      if (!applySequentialStatementForLhs(
            design,
            *condStmt.ifFalse,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            falseBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            assignmentCache, &falseSelection)) {
        return false;
      }
    }

    auto condSourceRange = getSourceRange(condStmt);
    auto condBaseName = joinName("cond" + std::to_string(tempIndex++), baseName);
    auto* condNet = resolveConditionNet(
      design,
      conditionExpr,
      condBaseName,
      condSourceRange);
    if (!condNet) {
      std::ostringstream reason;
      reason << "unable to resolve single-bit condition net while lowering conditional"
             << " (" << describeExpression(conditionExpr) << ")";
      failureReason = reason.str();
      return false;
    }

    auto selected = mergeMuxSelection(design, condNet,
      falseSelection.hasSelection() ? std::move(falseSelection) : PendingMuxSelection(falseBits),
      trueSelection.hasSelection() ? std::move(trueSelection) : PendingMuxSelection(trueBits),
      condSourceRange);
    if (pendingResult) *pendingResult = std::move(selected);
    else dataBits = materializeMuxSelection(design, selected);
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();

    std::vector<SNLBitNet*> mergedBits = dataBits;
    auto itemBegin = caseStmt.items.rbegin();
    if (caseStmt.defaultCase) {
      std::vector<SNLBitNet*> defaultBits = dataBits;
      if (!applySequentialStatementForLhs(
            design,
            *caseStmt.defaultCase,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            defaultBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            assignmentCache)) {
        return false; // LCOV_EXCL_LINE
      }
      mergedBits = std::move(defaultBits);
    } else if (isExhaustiveConstantCase(caseStmt) &&
               !caseStmt.items.empty()) {
      const auto lastItem = caseStmt.items.rbegin();
      std::vector<SNLBitNet*> lastItemBits = dataBits;
      if (!applySequentialStatementForLhs(
            design,
            *lastItem->stmt,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            lastItemBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            assignmentCache)) {
        return false; // LCOV_EXCL_LINE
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
      if (!applySequentialStatementForLhs(
            design,
            *itemIt->stmt,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            itemBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            assignmentCache)) {
        return false; // LCOV_EXCL_LINE
      }

      auto* itemMatchBit = buildCaseItemMatchBit(
        design,
        caseStmt.expr,
        caseStmt,
        *itemIt,
        failureReason);
      if (!itemMatchBit) {
        return false; // LCOV_EXCL_LINE
      }

      auto sourceRange = getSourceRange(*itemIt->stmt);
      if (pendingMatch && pendingBits == itemBits) {
        pendingMatch = static_cast<SNLBitNet*>(createBinaryGate(
          design, NLDB0::GateType(NLDB0::GateType::Or),
          pendingMatch, itemMatchBit, nullptr, sourceRange));
      } else {
        if (!flushPending()) return false;
        pendingBits = std::move(itemBits);
        pendingMatch = itemMatchBit;
        pendingSourceRange = sourceRange;
      }
      ++tempIndex;
    }

    if (!flushPending()) return false;
    dataBits = std::move(mergedBits);
    return true;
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
    if (shouldIgnoreTrackedLHS(assignedLHS, ignoredSymbols)) {
      return true;
    }
    const auto* selectedLHS = stripConversions(*assignedLHS);
    if (!assignmentActionRequiresCurrentBits(action) &&
        selectedLHS->kind == slang::ast::ExpressionKind::ElementSelect &&
        selectedLHS->as<slang::ast::ElementSelectExpression>().value().type->isUnpackedArray()) {
      bool handled = false;
      if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
            design, *assignedLHS, lhsExpr, action, lhsBits,
            dataBits, failureReason, handled)) return false;
      if (handled) return true;
    }
    if (!sameLhs(assignedLHS, &lhsExpr)) {
      const auto* strippedAssignedLHS = stripConversions(*assignedLHS);
      if (hasDynamicLHSSelection(*assignedLHS) &&
          (strippedAssignedLHS->kind != slang::ast::ExpressionKind::ElementSelect ||
           !sameLhs(&strippedAssignedLHS->as<slang::ast::ElementSelectExpression>().value(),
                    &lhsExpr)) &&
          isTrackedSelectionSubLhsOf(assignedLHS, &lhsExpr)) {
        bool handled = false;
        if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
              design, *assignedLHS, lhsExpr, action, lhsBits, dataBits,
              failureReason, handled) ||
            (!handled && !tryApplyCombinationalRangeSelectAssignmentForLhs(
              design, *assignedLHS, lhsExpr, action, lhsBits, dataBits,
              failureReason, handled))) {
          return false;
        }
        if (!handled) {
          failureReason = "unsupported dynamic sequential assignment LHS: " +
            describeExpression(*assignedLHS);
          return false;
        }
        return true;
      }
      if (isConcatenationExpression(assignedLHS)) {
        return applyCombinationalConcatenationAssignment(
          design, action, lhsExpr, lhsBits, dataBits, nullptr, true, failureReason);
      }
      if (!action.compoundOp && action.stepDelta == 0 && action.rhs) {
        std::vector<SNLBitNet*> assignedLHSBits;
        std::string assignedLHSFailureReason;
        if (!hasDynamicLHSSelection(*assignedLHS) &&
            resolveAssignmentLHSBits(
              design,
              *assignedLHS,
              assignedLHSBits,
              &assignedLHSFailureReason) &&
            !assignedLHSBits.empty() &&
            assignedLHSBits.size() <= lhsBits.size()) {
          std::vector<size_t> assignedPositions;
          assignedPositions.reserve(assignedLHSBits.size());
          std::vector<bool> usedPositions(lhsBits.size(), false);
          bool isConcreteSubset = true;
          for (auto* assignedBit : assignedLHSBits) {
            auto it = std::find(lhsBits.begin(), lhsBits.end(), assignedBit);
            if (it == lhsBits.end()) {
              isConcreteSubset = false;
              break;
            }
            const auto bitIndex =
              static_cast<size_t>(std::distance(lhsBits.begin(), it));
            if (usedPositions[bitIndex]) {
              isConcreteSubset = false; // LCOV_EXCL_LINE
              break; // LCOV_EXCL_LINE
            }
            usedPositions[bitIndex] = true;
            assignedPositions.push_back(bitIndex);
          }

          if (isConcreteSubset &&
              assignedPositions.size() == assignedLHSBits.size()) {
            auto statementSourceRange = getSourceRange(*current);
            auto actionSourceRange =
              action.rhs ? getSourceRange(*action.rhs) : statementSourceRange;
            // A selected LHS shares its base net with the whole register,
            // but its bits need not match the RHS feedback operand. Lower
            // the RHS normally instead of using the whole-net self-update
            // shortcut, which requires a precomputed incrementer.
            auto assignedBits = buildAssignBits(
              design,
              action,
              nullptr,
              assignedLHSBits,
              nullptr,
              actionSourceRange);
            if (assignedBits.size() != assignedLHSBits.size()) {
              // Current parser-backed concrete partial assignments that
              // reach this subset replay path preserve the selected width.
              // LCOV_EXCL_START
              failureReason = formatQuotedDescriptionFailure(
                "failed to lower concrete sequential partial assignment for LHS ",
                describeLHSForDiagnostics(*assignedLHS));
              return false;
              // LCOV_EXCL_STOP
            }
            for (size_t i = 0; i < assignedPositions.size(); ++i) {
              dataBits[assignedPositions[i]] = assignedBits[i];
            }
            return true;
          }
        }
      }
      if (strippedAssignedLHS &&
          strippedAssignedLHS->kind == slang::ast::ExpressionKind::ElementSelect) {
        const auto& elementExpr =
          strippedAssignedLHS->as<slang::ast::ElementSelectExpression>();
        const auto* baseExpr = stripConversions(elementExpr.value());
        if (baseExpr && sameLhs(baseExpr, &lhsExpr)) {
          const auto& baseType = baseExpr->type->getCanonicalType();
          if (!baseType.hasFixedRange()) { // LCOV_EXCL_START
            std::ostringstream reason;
            reason
              << "unsupported sequential element-select assignment base without fixed range: "
              << describeExpression(*assignedLHS);
            failureReason = reason.str();
            return false;
          } // LCOV_EXCL_STOP

          auto elementWidth =
            getElementSelectAssignmentPackedWidth(*baseExpr->type, lhsBits.size());
          if ((!elementWidth || !*elementWidth) && // LCOV_EXCL_LINE
              !selectsNonBitstreamUnpackedElement(*baseExpr->type)) { // LCOV_EXCL_LINE
            elementWidth = getIntegralExpressionBitWidth(*assignedLHS); // LCOV_EXCL_LINE
          } // LCOV_EXCL_LINE
          if (!elementWidth || !*elementWidth) { // LCOV_EXCL_START
            std::ostringstream reason;
            reason << "unable to resolve sequential element-select assignment width for "
                   << describeExpression(*assignedLHS);
            failureReason = reason.str();
            return false;
          } // LCOV_EXCL_STOP

          const auto arrayWidth = static_cast<size_t>(baseType.getFixedRange().width());
          const auto totalSelectedWidth = static_cast<size_t>(*elementWidth) * arrayWidth;
          static_cast<void>(totalSelectedWidth);

          if (action.compoundOp || action.stepDelta != 0 || !action.rhs) {
            std::ostringstream reason;
            reason << "unsupported sequential assignment action for element-select LHS "
                   << describeExpression(*assignedLHS);
            failureReason = reason.str();
            return false;
          }

          std::vector<SNLBitNet*> assignedBits;
          // Parser-backed sequential element-select writes that reach this
          // fallback already have resolvable RHS bits at the selected
          // element width.
          // LCOV_EXCL_START
          if (!resolveExpressionBits(
                design,
                *action.rhs,
                static_cast<size_t>(*elementWidth),
                assignedBits) ||
              assignedBits.size() != static_cast<size_t>(*elementWidth)) {
            std::ostringstream reason;
            reason << "unable to resolve sequential element-select RHS bits for "
                   << describeExpression(*action.rhs)
                   << " (target_width=" << *elementWidth << ")";
            failureReason = reason.str();
            return false;
          }
          // LCOV_EXCL_STOP

          auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
          auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
          auto elementSourceRange = getSourceRange(*assignedLHS);
          auto updateSlice = [&](size_t offset, SNLBitNet* selectBit) {
            std::vector<SNLBitNet*> currentBits(
              dataBits.begin() + static_cast<std::ptrdiff_t>(offset),
              dataBits.begin() + static_cast<std::ptrdiff_t>(offset + static_cast<size_t>(*elementWidth)));
            if (static_cast<size_t>(*elementWidth) > 1 && selectBit != const0 && selectBit != const1) {
              std::vector<SNLBitNet*> updatedBits;
              // This wide-mux replay is kept only as an internal fallback
              // after the current parser-backed paths have already validated
              // the bit widths involved.
              // LCOV_EXCL_START
              if (!createMux2Instance(
                    design,
                    selectBit,
                    currentBits,
                    assignedBits,
                    updatedBits,
                    elementSourceRange)) {
                throw SNLSVInternalError(
                  "Internal error: failed to build wide mux for sequential element-select assignment");
              }
              // LCOV_EXCL_STOP
              std::copy(
                updatedBits.begin(),
                updatedBits.end(),
                dataBits.begin() + static_cast<std::ptrdiff_t>(offset));
              return;
            }
            for (size_t elemBit = 0; elemBit < static_cast<size_t>(*elementWidth); ++elemBit) {
              auto* candidateBit = assignedBits[elemBit];
              if (selectBit == const1) {
                dataBits[offset + elemBit] = candidateBit;
                continue;
              }
              if (selectBit == const0 || dataBits[offset + elemBit] == candidateBit) {
                continue;
              }
              // LCOV_EXCL_START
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
              // LCOV_EXCL_STOP
            } // LCOV_EXCL_LINE
          };

          int32_t selectedIndex = 0;
          if (getConstantInt32(elementExpr.selector(), selectedIndex)) {
            const auto translated = baseType.getFixedRange().translateIndex(selectedIndex);
            if (translated < 0 ||
                translated >= static_cast<int32_t>(baseType.getFixedRange().width())) {
              std::ostringstream reason;
              reason << "constant element-select index out of range in sequential assignment: "
                     << describeExpression(*assignedLHS);
              failureReason = reason.str();
              return false;
            }
            // Supported constant packed element-select writes are lowered earlier by the
            // direct multi-assignment fast path in current parser-backed flows; this
            // fallback success arm is retained as a defensive alternate path.
            // LCOV_EXCL_START
            updateSlice(
              static_cast<size_t>(translated) * static_cast<size_t>(*elementWidth),
              const1);
            // LCOV_EXCL_STOP
            return true;
          }

          auto selectorWidth = getIntegralExpressionBitWidth(elementExpr.selector());
          if (!selectorWidth || !*selectorWidth) {
            // LCOV_EXCL_START
            std::ostringstream reason;
            reason << "unable to resolve dynamic index width in sequential assignment LHS: "
                   << describeExpression(*assignedLHS);
            failureReason = reason.str();
            return false;
            // LCOV_EXCL_STOP
          } // LCOV_EXCL_LINE

          std::vector<SNLBitNet*> selectorBits;
          if (!resolveExpressionBits(
                design,
                elementExpr.selector(),
                static_cast<size_t>(*selectorWidth),
                selectorBits) ||
              selectorBits.size() != static_cast<size_t>(*selectorWidth)) {
            // Dynamic sequential element-select selectors that reach this
            // late fallback are bit-resolvable in current parser-backed
            // flows after earlier width screening succeeds.
            // LCOV_EXCL_START
            std::ostringstream reason;
            reason << "unable to resolve dynamic index bits in sequential assignment LHS: "
                   << describeExpression(*assignedLHS);
            failureReason = reason.str();
            return false;
            // LCOV_EXCL_STOP
          }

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
                elementSourceRange);
              if (!equalsIndexBit) { // LCOV_EXCL_START
                failureReason =
                  "failed to build selector decode while lowering sequential "
                  "element-select assignment";
                return false;
              } // LCOV_EXCL_STOP
              updateSlice(
                static_cast<size_t>(translated) * static_cast<size_t>(*elementWidth),
                equalsIndexBit);
            }
            index += step;
          }
          return true;
        }
      }
      return true;
    }
    auto statementSourceRange = getSourceRange(*current);
    if (needsIncrementerForAction(design, lhsNet, action) && incrementerBits.empty()) {
      auto incNet = getOrCreateNamedNet(
        design,
        joinName("inc", baseName),
        lhsNet,
        statementSourceRange);
      auto incBits = collectBits(incNet);
      incrementerBits = buildIncrementer(
        design,
        lhsBits,
        incBits,
        statementSourceRange);
    }

    auto actionSourceRange = action.rhs
      ? getSourceRange(*action.rhs)
      : statementSourceRange; // LCOV_EXCL_LINE
    auto assignedBits = buildAssignBits(
      design,
      action,
      lhsNet,
      lhsBits,
      incrementerBits.empty() ? nullptr : &incrementerBits,
      actionSourceRange);
    if (assignedBits.empty()) {
      std::ostringstream reason;
      reason << "failed to lower assignment action for LHS '"
             << describeLHSForDiagnostics(lhsExpr) << "'";
      failureReason = reason.str();
      return false;
    }
    dataBits = std::move(assignedBits);
    return true;
  }

  std::vector<const Expression*> statementLHSExpressions;
  if (collectAssignedLHSExpressions(
        *current,
        statementLHSExpressions,
        nullptr,
        false,
        true,
        ignoredSymbols)) {
    bool assignsTrackedLHS = false;
    for (const auto* statementLHSExpr : statementLHSExpressions) {
      if (sameLhs(statementLHSExpr, &lhsExpr)) {
        assignsTrackedLHS = true;
        break;
      }
    }
    if (!assignsTrackedLHS) {
      return true;
    }
  }

  std::ostringstream reason;
  reason << "unsupported statement kind while lowering sequential block"
         << " (kind=" << current->kind << ")";
  failureReason = reason.str();
  return false;
}

bool SNLSVConstructorImpl::collectAssignedLHSExpressions(
  const Statement& stmt,
  std::vector<const Expression*>& lhsExpressions,
  std::string* failureReason,
  bool trackAlwaysCombDynamicLHS,
  bool trackSequentialFallbackLHS,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  bool checkRuntimeLoopBounds) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  auto appendFailureContext = [&](const Statement& context, const char* label) {
    if (!failureReason || failureReason->empty()) {
      return;
    }
    *failureReason += " while collecting ";
    *failureReason += label;
    if (auto sourceInfo = getSourceInfo(getSourceRange(context))) {
      *failureReason += " at ";
      *failureReason += sourceInfo->file;
      *failureReason += ":";
      *failureReason += std::to_string(sourceInfo->line);
      *failureReason += ":";
      *failureReason += std::to_string(sourceInfo->column);
    }
  };

  const Statement* current = unwrapStatement(stmt);
  if (isIgnorableSequentialTimingStatement(*current)) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!collectAssignedLHSExpressions(
            *item,
            lhsExpressions,
            failureReason,
            trackAlwaysCombDynamicLHS,
            trackSequentialFallbackLHS,
            ignoredSymbols,
            checkRuntimeLoopBounds)) {
        appendFailureContext(*item, "statement-list item");
        return false;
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
    std::string forLoopFailureReason;
    const auto collectBody = [&]() {
      return collectAssignedLHSExpressions(
        getStaticLoopBody(forStmt),
        lhsExpressions,
        failureReason,
        trackAlwaysCombDynamicLHS,
        trackSequentialFallbackLHS,
        ignoredSymbols,
        checkRuntimeLoopBounds);
    };
    std::function<bool(const Expression&)> collectGuardedBody;
    if (checkRuntimeLoopBounds) {
      collectGuardedBody = [&](const Expression&) { return collectBody(); };
    }
    if (!unrollStaticLoopStatement(
          forStmt, collectBody, forLoopFailureReason, {}, collectGuardedBody)) {
      if (!forLoopFailureReason.empty()) setFailureReason(forLoopFailureReason);
      appendFailureContext(getStaticLoopBody(forStmt), "for-loop body");
      return false;
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    if (conditional.conditions.size() == 1 &&
        conditional.conditions[0].expr &&
        !conditional.conditions[0].pattern) {
      bool constantCondition = false;
      if (tryEvaluateConstantConditionBit(*conditional.conditions[0].expr, constantCondition)) {
        const bool hasLoopContext = hasActiveForLoopContext();
        const bool incomingBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
        if (hasLoopContext) {
          setCurrentForLoopBreakRequested(false);
        }
        const Statement* selectedStmt =
          constantCondition ? &conditional.ifTrue : conditional.ifFalse;
        if (selectedStmt &&
            !collectAssignedLHSExpressions(
              *selectedStmt,
              lhsExpressions,
              failureReason,
              trackAlwaysCombDynamicLHS,
              trackSequentialFallbackLHS,
              ignoredSymbols,
              checkRuntimeLoopBounds)) {
          appendFailureContext(*selectedStmt, "constant-selected branch");
          return false;
        }
        const bool selectedBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
        if (hasLoopContext) {
          setCurrentForLoopBreakRequested(incomingBreak || selectedBreak);
        }
        return true;
      }
    }

    const bool hasLoopContext = hasActiveForLoopContext();
    const bool incomingBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }
    if (!collectAssignedLHSExpressions(
          conditional.ifTrue,
          lhsExpressions,
          failureReason,
          trackAlwaysCombDynamicLHS,
          trackSequentialFallbackLHS,
          ignoredSymbols,
          checkRuntimeLoopBounds)) {
      appendFailureContext(conditional.ifTrue, "true branch");
      return false;
    }
    const bool trueBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }
    bool falseBreak = false;
    if (conditional.ifFalse &&
        !collectAssignedLHSExpressions(
          *conditional.ifFalse,
          lhsExpressions,
          failureReason,
          trackAlwaysCombDynamicLHS,
          trackSequentialFallbackLHS,
          ignoredSymbols,
          checkRuntimeLoopBounds)) {
      appendFailureContext(*conditional.ifFalse, "false branch");
      return false;
    }
    if (hasLoopContext) {
      falseBreak = isCurrentForLoopBreakRequested();
      // A break that appears only in one branch remains conditional and does
      // not unconditionally terminate the enclosing loop.
      setCurrentForLoopBreakRequested(incomingBreak || (trueBreak && falseBreak));
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    for (const auto& item : caseStmt.items) {
      if (!collectAssignedLHSExpressions(
            *item.stmt,
            lhsExpressions,
            failureReason,
            trackAlwaysCombDynamicLHS,
            trackSequentialFallbackLHS,
            ignoredSymbols,
            checkRuntimeLoopBounds)) {
        appendFailureContext(*item.stmt, "case item");
        return false;
      }
    }
    if (caseStmt.defaultCase &&
        !collectAssignedLHSExpressions(
          *caseStmt.defaultCase,
          lhsExpressions,
          failureReason,
          trackAlwaysCombDynamicLHS,
          trackSequentialFallbackLHS,
          ignoredSymbols,
          checkRuntimeLoopBounds)) {
      appendFailureContext(*caseStmt.defaultCase, "case default");
      return false;
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    // Local variable declarations in procedural blocks (including
    // initializer forms like "int i = 0" used by for-loop indices) do not
    // directly write tracked design LHS targets and can be ignored by
    // assignment collection. Dependency-aware replay handles their values.
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Break) {
    requestCurrentForLoopBreak();
    return true;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (extractAssignment(*current, lhsExpr, action)) {
    if ((trackAlwaysCombDynamicLHS || trackSequentialFallbackLHS) &&
        isConcatenationExpression(lhsExpr)) {
      std::vector<const Expression*> leaves;
      if (!appendFlattenedConcatenationLHSExpressions(*lhsExpr, leaves)) {
        return false; // LCOV_EXCL_LINE: Slang concatenation operands are non-null.
      }
      for (const auto* leaf : leaves) {
        const auto* root = trackAlwaysCombDynamicLHS
          ? getTrackedAlwaysCombLHS(leaf) : getTrackedSequentialFallbackLHS(leaf);
        if (!shouldIgnoreTrackedLHS(root, ignoredSymbols)) {
          appendTrackedSelectionLHS(root, lhsExpressions);
        }
      }
      return true;
    }
    if (trackAlwaysCombDynamicLHS && lhsExpr &&
        stripConversions(*lhsExpr)->kind == slang::ast::ExpressionKind::Streaming) {
      std::vector<const Expression*> leaves;
      if (!collectStreamingLHSLeaves(*lhsExpr, leaves)) {
        setFailureReason("unsupported dynamic or with-clause streaming assignment LHS");
        return false;
      }
      for (const auto* leaf : leaves) {
        const auto* root = getTrackedAlwaysCombLHS(leaf);
        if (!shouldIgnoreTrackedLHS(root, ignoredSymbols)) {
          appendTrackedSelectionLHS(root, lhsExpressions);
        }
      }
      return true;
    }
    if (trackAlwaysCombDynamicLHS) {
      lhsExpr = getTrackedAlwaysCombLHS(lhsExpr);
    } else if (trackSequentialFallbackLHS) {
      lhsExpr = getTrackedSequentialFallbackLHS(lhsExpr);
    }
    if (shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
      return true; // LCOV_EXCL_LINE
    }
    // Automatic local variables (e.g. idx_base, shift declared inside
    // for-loop bodies) are purely loop-iteration intermediates: they are
    // not design outputs and must not become tracked LHS targets.
    // Their values are captured in the replay env of the enclosing
    // tracked symbol's pass.
    if (trackAlwaysCombDynamicLHS && lhsExpr) {
      const slang::ast::ValueSymbol* autoSym = nullptr;
      if (tryGetRootValueSymbolReference(*lhsExpr, autoSym) &&
          autoSym &&
          autoSym->kind == slang::ast::SymbolKind::Variable &&
          autoSym->as<slang::ast::VariableSymbol>().lifetime ==
            slang::ast::VariableLifetime::Automatic &&
          (activeInlinedCallSubroutines_.empty() ||
           autoSym != activeInlinedCallSubroutines_.back()->returnValVar)) {
        return true;
      }
    }
    if (trackAlwaysCombDynamicLHS) {
      appendTrackedSelectionLHS(lhsExpr, lhsExpressions);
    } else {
      bool alreadyPresent = false;
      for (const auto* existing : lhsExpressions) {
        if (sameLhs(existing, lhsExpr)) {
          alreadyPresent = true;
          break;
        }
      }
      if (!alreadyPresent) {
        lhsExpressions.push_back(lhsExpr);
      }
    }
    return true;
  }

  if (appendOutputFunctionCallAssignedLHSExpressions(
        *current,
        lhsExpressions,
        trackAlwaysCombDynamicLHS,
        trackSequentialFallbackLHS,
        ignoredSymbols)) {
    return true;
  }

  std::ostringstream reason;
  if (!activeCallSites_.empty()) {
    noteFunctionFailure(current->sourceRange,
      current->kind == slang::ast::StatementKind::WhileLoop ?
        "while loop" : std::string(toString(current->kind)));
  }
  reason << "unsupported statement kind while collecting assignments"
         << " (kind=" << current->kind << ")";
  if (auto sourceInfo = getSourceInfo(getSourceRange(*current))) {
    reason << " at " << sourceInfo->file << ":" << sourceInfo->line
           << ":" << sourceInfo->column;
  }
  setFailureReason(reason.str());
  return false;
}

bool SNLSVConstructorImpl::buildSequentialIncrementerBitsIfNeeded(
  SNLDesign* design,
  SNLNet* lhsNet,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::string& baseName,
  const AssignAction& action,
  const std::optional<slang::SourceRange>& sourceRange,
  std::vector<SNLBitNet*>& incrementerBits) {
  if (!needsIncrementerForAction(design, lhsNet, action)) {
    return true;
  }
  auto incNet = getOrCreateNamedNet(
    design,
    joinName("inc", baseName),
    lhsNet,
    sourceRange);
  auto incBits = collectBits(incNet);
  incrementerBits = buildIncrementer(
    design,
    lhsBits,
    incBits,
    sourceRange);
  return !incrementerBits.empty(); // LCOV_EXCL_LINE: Direct assignment table collection rejects self-increments before this helper is called.
}

void SNLSVConstructorImpl::restrictSequentialAssignmentBits(
  SNLDesign* design,
  const Statement& stmt,
  const Expression& lhsExpr,
  std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  std::vector<SNLBitNet*>* resetBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  // Whole-symbol replay needs feedback for untouched bits, but must not
  // create storage driving bits that this process never assigns.
  auto* savedReplayEnv = activeProceduralReplayEnv_;
  activeProceduralReplayEnv_ = nullptr;
  const auto replayGuard = slang::ScopeGuard([&]() {
    activeProceduralReplayEnv_ = savedReplayEnv;
  });
  const auto assignedMask = makeProceduralAssignedBitMask(
    design, stmt, lhsExpr, lhsBits, ignoredSymbols);
  size_t assigned = 0;
  for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
    if (assignedMask[bit]) {
      lhsBits[assigned] = lhsBits[bit];
      dataBits[assigned] = dataBits[bit];
      if (resetBits) (*resetBits)[assigned] = (*resetBits)[bit];
      ++assigned;
    }
  }
  lhsBits.resize(assigned);
  dataBits.resize(assigned);
  if (resetBits) resetBits->resize(assigned);
}

bool SNLSVConstructorImpl::emitSequentialDataAssignment(
  SNLDesign* design,
  const Expression& lhsExpr,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::vector<SNLBitNet*>& dataBits,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason) {
  if (lhsBits.empty() || dataBits.size() != lhsBits.size()) {
    failureReason = formatQuotedDescriptionFailure(
      "sequential data assignment width mismatch for ",
      describeLHSForDiagnostics(lhsExpr));
    return false;
  }

  const auto* savedActiveSequentialASTSymbol = activeSequentialASTSymbol_;
  const slang::ast::ValueSymbol* trackedSymbol = nullptr;
  if (tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
    activeSequentialASTSymbol_ = trackedSymbol;
  }
  const auto activeSequentialASTSymbolGuard = slang::ScopeGuard([&]() {
    activeSequentialASTSymbol_ = savedActiveSequentialASTSymbol;
  });

  bool emittedVectorSequential = false;
  if (lhsBits.size() > 1) {
    const auto width = lhsBits.size();
    if (clockEdge == slang::ast::EdgeKind::NegEdge) {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFFN(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange);
    } else {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFF(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange);
    }
  }
  if (!emittedVectorSequential) {
    for (size_t i = 0; i < lhsBits.size(); ++i) {
      if (clockEdge == slang::ast::EdgeKind::NegEdge) {
        createDFFNInstance(
          design,
          clkNet,
          dataBits[i],
          lhsBits[i],
          blockSourceRange);
      } else {
        createDFFInstance(
          design,
          clkNet,
          dataBits[i],
          lhsBits[i],
          blockSourceRange);
      }
    }
  }
  return true;
}

bool SNLSVConstructorImpl::isSequentialBlockingTemporary(
  const Statement& statement, const slang::ast::ValueSymbol& symbol) {
  if (symbol.getFirstPortBackref()) return false;
  bool outsideReference = false;
  auto outside = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      outsideReference |= &value.symbol == &symbol;
    },
    [&](auto& visitor, const std::derived_from<Statement> auto& node) {
      if (&node != &statement) visitor.visitDefault(node);
    });
  compilation_->getRoot().visit(outside);
  if (outsideReference) return false;

  // A temporary never consumes an incoming value. Intersect definitions
  // across branches, and check reads before recording each blocking write.
  // Partial writes and unknown side effects conservatively retain storage.
  bool safe = true;
  auto read = [&](const Expression& expression, bool defined) {
    std::unordered_set<const slang::ast::ValueSymbol*> reads;
    collectExpressionRootValueSymbols(expression, reads);
    if (!defined && reads.contains(&symbol)) safe = false;
  };
  std::function<bool(const Statement&, bool)> walk;
  walk = [&](const Statement& source, bool defined) -> bool {
    const auto* current = unwrapStatement(source);
    using Kind = slang::ast::StatementKind;
    if (current->kind == Kind::List) {
      for (const auto* child : current->as<slang::ast::StatementList>().list) {
        defined = walk(*child, defined);
      }
      return defined;
    }
    if (current->kind == Kind::Conditional) {
      const auto& conditional = current->as<slang::ast::ConditionalStatement>();
      for (const auto& condition : conditional.conditions) read(*condition.expr, defined);
      const bool yes = walk(conditional.ifTrue, defined);
      const bool no = conditional.ifFalse ? walk(*conditional.ifFalse, defined) : defined;
      return yes && no;
    }
    if (current->kind == Kind::Case) {
      const auto& cases = current->as<slang::ast::CaseStatement>();
      read(cases.expr, defined);
      const Statement* fallback = cases.defaultCase;
      if (!fallback && isExhaustiveConstantCase(cases) && !cases.items.empty()) {
        fallback = cases.items.back().stmt;
      }
      bool result = fallback ? walk(*fallback, defined) : defined;
      for (const auto& item : cases.items) {
        for (const auto* expression : item.expressions) read(*expression, defined);
        result = walk(*item.stmt, defined) && result;
      }
      return result;
    }
    if (current->kind == Kind::ForLoop || current->kind == Kind::ForeachLoop) {
      std::string reason;
      if (!unrollStaticLoopStatement(*current, [&]() {
            defined = walk(getStaticLoopBody(*current), defined);
            return true;
          }, reason)) safe = false;
      return defined;
    }
    if (current->kind == Kind::VariableDeclaration) {
      const auto& declaration = current->as<slang::ast::VariableDeclStatement>();
      if (const auto* init = declaration.symbol.getInitializer()) {
        read(*init, defined);
        if (&declaration.symbol == &symbol) return true;
      }
      return defined;
    }
    const Expression* lhs = nullptr;
    AssignAction action;
    if (extractAssignment(*current, lhs, action)) {
      if (action.rhs) read(*action.rhs, defined);
      const slang::ast::ValueSymbol* target = nullptr;
      if (tryGetRootValueSymbolReference(*lhs, target) && target == &symbol) {
        if (assignmentActionRequiresCurrentBits(action) && !defined) safe = false;
        if (isValueSymbolReference(*lhs, symbol) &&
            action.scheduling == ProceduralAssignmentScheduling::Blocking) return true;
        safe = false;
      } else {
        // Index expressions can read the candidate even on a foreign LHS.
        read(*lhs, defined);
      }
      return defined;
    }
    if (current->kind != Kind::Empty && !isIgnorableSequentialTimingStatement(*current)) {
      safe = false;
    }
    return defined;
  };
  walk(statement, false);
  return safe;
}

bool SNLSVConstructorImpl::readsEarlierSequentialBlockingWrite(
  const Statement& statement, const slang::ast::ValueSymbol& symbol) {
  // A read that follows a blocking write of the same activation must see
  // the written value. Track whether some path has written the variable,
  // and check reads against it. Unknown statements keep the stored value.
  bool found = false;
  auto read = [&](const Expression& expression, bool written) {
    if (!written || found) return;
    std::unordered_set<const slang::ast::ValueSymbol*> reads;
    collectExpressionRootValueSymbols(expression, reads);
    found = reads.contains(&symbol);
  };
  std::function<bool(const Statement&, bool)> walk;
  walk = [&](const Statement& source, bool written) -> bool {
    const auto* current = unwrapStatement(source);
    using Kind = slang::ast::StatementKind;
    if (current->kind == Kind::List) {
      for (const auto* child : current->as<slang::ast::StatementList>().list) {
        written = walk(*child, written);
      }
      return written;
    }
    if (current->kind == Kind::Conditional) {
      const auto& conditional = current->as<slang::ast::ConditionalStatement>();
      for (const auto& condition : conditional.conditions) read(*condition.expr, written);
      const bool yes = walk(conditional.ifTrue, written);
      const bool no = conditional.ifFalse ? walk(*conditional.ifFalse, written) : written;
      return yes || no;
    }
    if (current->kind == Kind::Case) {
      const auto& cases = current->as<slang::ast::CaseStatement>();
      read(cases.expr, written);
      bool result = cases.defaultCase ? walk(*cases.defaultCase, written) : written;
      for (const auto& item : cases.items) {
        for (const auto* expression : item.expressions) read(*expression, written);
        result = walk(*item.stmt, written) || result;
      }
      return result;
    }
    if (current->kind == Kind::ForLoop || current->kind == Kind::ForeachLoop) {
      std::string reason;
      unrollStaticLoopStatement(*current, [&]() {
        written = walk(getStaticLoopBody(*current), written);
        return true;
      }, reason);
      return written;
    }
    if (current->kind == Kind::VariableDeclaration) {
      const auto& declaration = current->as<slang::ast::VariableDeclStatement>();
      if (const auto* init = declaration.symbol.getInitializer()) read(*init, written);
      return written;
    }
    const Expression* lhs = nullptr;
    AssignAction action;
    if (extractAssignment(*current, lhs, action)) {
      if (action.rhs) read(*action.rhs, written);
      const slang::ast::ValueSymbol* target = nullptr;
      if (tryGetRootValueSymbolReference(*lhs, target) && target == &symbol) {
        if (assignmentActionRequiresCurrentBits(action) && written) found = true;
        return written || action.scheduling == ProceduralAssignmentScheduling::Blocking;
      }
      // Index expressions can read the variable even on a foreign LHS.
      read(*lhs, written);
    }
    return written;
  };
  walk(statement, false);
  return found;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialProceduralScheduling(
  SNLDesign* design,
  const Statement& stmt,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  ProceduralAssignmentSchedulingSummary schedulingSummary;
  ProceduralSchedulingPathState schedulingPathState;
  if (!analyzeProceduralAssignmentScheduling(
        stmt, schedulingSummary, schedulingPathState, failureReason, ignoredSymbols)) {
    return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: collector failure propagation.
  }
  if (!schedulingSummary.hasBlocking) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  ProceduralReplayDependencyMap replayDependencyMap;
  std::unordered_set<const slang::ast::ValueSymbol*> conditionSymbols;
  collectProceduralReplayDependencies(
    stmt, replayDependencyMap, conditionSymbols, ignoredSymbols);
  bool requiresSchedulingReplay = false;
  for (const auto& [blockingSymbol, schedulingMask] :
       schedulingSummary.schedulingBySymbol) {
    if ((schedulingMask & 1u) == 0u) {
      continue;
    }
    for (const auto& [targetSymbol, dependencies] : replayDependencyMap) {
      if (targetSymbol != blockingSymbol && dependencies.contains(blockingSymbol)) {
        requiresSchedulingReplay = true;
        break;
      }
    }
    if (!requiresSchedulingReplay &&
        readsEarlierSequentialBlockingWrite(stmt, *blockingSymbol)) {
      requiresSchedulingReplay = true;
    }
    if (requiresSchedulingReplay) {
      break;
    }
  }
  if (!requiresSchedulingReplay) {
    bool hasTemporary = false;
    if (asyncResetEventExpr) {
      for (const auto* symbol : symbolsInDeclarationOrder(schedulingSummary.schedulingBySymbol)) {
        if (schedulingSummary.schedulingBySymbol.at(symbol) == 1u &&
            isSequentialBlockingTemporary(stmt, *symbol)) {
          hasTemporary = true;
          break;
        }
      }
    }
    if (!hasTemporary) return DirectSequentialConditionalLowering::NotApplicable;
  }
  const slang::ast::ConditionalStatement* reset = nullptr;
  if (asyncResetEventExpr) {
    const auto* top = unwrapStatement(stmt);
    if (top->kind != slang::ast::StatementKind::Conditional ||
        top->as<slang::ast::ConditionalStatement>().conditions.size() != 1 ||
        top->as<slang::ast::ConditionalStatement>().conditions[0].pattern) {
      failureReason = "async blocking replay requires a leading reset condition";
      return DirectSequentialConditionalLowering::Failed;
    }
    reset = &top->as<slang::ast::ConditionalStatement>();
    if (!asyncResetEventEdge ||
        !((*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
           isActiveLowResetConditionForSignal(*reset->conditions[0].expr, *asyncResetEventExpr)) ||
          (*asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
           isActiveHighResetConditionForSignal(*reset->conditions[0].expr, *asyncResetEventExpr)))) {
      failureReason = "async blocking replay reset condition does not match the event";
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  std::vector<const Expression*> lhsExpressions;
  if (!collectAssignedLHSExpressions(
        stmt, lhsExpressions, &failureReason, true, false, ignoredSymbols)) {
    return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: collector failure propagation.
  }
  std::vector<const Expression*> flattenedLHSExpressions;
  for (const auto* lhsExpr : lhsExpressions) {
    if (lhsExpr && !appendFlattenedConcatenationLHSExpressions(
          *lhsExpr, flattenedLHSExpressions)) {
      failureReason = "failed to flatten sequential procedural assignment LHS"; // LCOV_EXCL_LINE
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: validated LHS cannot fail flattening here.
    }
  }
  std::vector<const Expression*> trackedLHSExpressions;
  for (const auto* lhsExpr : flattenedLHSExpressions) {
    appendTrackedSelectionLHS(
      getTrackedProceduralReplayLHS(lhsExpr), trackedLHSExpressions);
  }

  // Every variable the block assigns enters it holding its stored value.
  // The replay of one variable starts with that value for the others too:
  // a write under one branch of a condition then merges with the held value
  // of the other branch, instead of standing for both. Automatic variables
  // and the temporaries of an asynchronous block have no stored value, and
  // a variable tracked through several selections has no single one.
  std::unordered_set<const slang::ast::ValueSymbol*> temporaries;
  std::unordered_map<const slang::ast::ValueSymbol*, std::vector<SNLBitNet*>> storedBits;
  std::unordered_set<const slang::ast::ValueSymbol*> withoutStoredBits;
  for (const auto* lhsExpr : trackedLHSExpressions) {
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, symbol)) {
      continue;
    }
    const auto scheduling = schedulingSummary.schedulingBySymbol.find(symbol);
    if (reset && scheduling != schedulingSummary.schedulingBySymbol.end() &&
        scheduling->second == 1u && !temporaries.contains(symbol) &&
        isSequentialBlockingTemporary(stmt, *symbol)) {
      temporaries.insert(symbol);
    }
    std::vector<SNLBitNet*> bits;
    std::string unusedReason;
    const bool automatic = symbol->kind == slang::ast::SymbolKind::Variable &&
      symbol->as<slang::ast::VariableSymbol>().lifetime ==
        slang::ast::VariableLifetime::Automatic;
    if (automatic || temporaries.contains(symbol) ||
        withoutStoredBits.contains(symbol) || storedBits.contains(symbol) ||
        !resolveAssignmentLHSBits(design, *lhsExpr, bits, &unusedReason, true) ||
        bits.empty()) {
      storedBits.erase(symbol);
      withoutStoredBits.insert(symbol);
      continue;
    }
    storedBits.emplace(symbol, std::move(bits));
  }

  CombinationalSubtreeSummaryCache subtreeSummaryCache;
  for (const auto* lhsExpr : trackedLHSExpressions) {
    if (!lhsExpr) {
      continue; // LCOV_EXCL_LINE
    }
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBits(
          design, *lhsExpr, lhsBits, &failureReason, true) || lhsBits.empty()) {
      failureReason = formatDescribedFailure( // LCOV_EXCL_LINE
        "unable to resolve sequential procedural assignment LHS: ", // LCOV_EXCL_LINE
        describeExpression(*lhsExpr)); // LCOV_EXCL_LINE
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: validated tracked LHS resolution failure.
    }

    const slang::ast::ValueSymbol* trackedSymbol = nullptr;
    std::unordered_set<const slang::ast::ValueSymbol*> replaySymbols;
    const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbolsPtr = nullptr;
    if (tryGetRootValueSymbolReference(*lhsExpr, trackedSymbol)) {
      replaySymbols =
        getProceduralReplayRelevantSymbols(*trackedSymbol, replayDependencyMap);
      replaySymbolsPtr = &replaySymbols;
    }

    if (trackedSymbol && temporaries.contains(trackedSymbol)) {
      continue;
    }
    std::vector<SNLBitNet*> dataBits = lhsBits;
    std::vector<SNLBitNet*> resetBits = lhsBits;
    ProceduralReplayEnv replayEnv;
    const auto seedReplayEnv = [&]() {
      if (!trackedSymbol) {
        return;
      }
      for (const auto* symbol : replaySymbols) {
        if (auto stored = storedBits.find(symbol); stored != storedBits.end()) {
          replayEnv[symbol] = stored->second;
        }
      }
      replayEnv[trackedSymbol] = lhsBits;
    };
    seedReplayEnv();
    auto* savedActiveProceduralReplayEnv = activeProceduralReplayEnv_;
    activeProceduralReplayEnv_ = trackedSymbol ? &replayEnv : nullptr;
    const auto replayEnvGuard = slang::ScopeGuard([&]() {
      activeProceduralReplayEnv_ = savedActiveProceduralReplayEnv;
    });
    size_t tempIndex = 0;
    if (reset) {
      if (!applyCombinationalStatementForLhs(
            design, reset->ifTrue, *lhsExpr, lhsBits, resetBits, tempIndex,
            failureReason, ignoredSymbols, &subtreeSummaryCache, replaySymbolsPtr, true)) {
        return DirectSequentialConditionalLowering::Failed;
      }
      replayEnv.clear();
      seedReplayEnv();
    }
    if ((!reset || reset->ifFalse) && !applyCombinationalStatementForLhs(
          design,
          reset ? *reset->ifFalse : stmt,
          *lhsExpr,
          lhsBits,
          dataBits,
          tempIndex,
          failureReason,
          ignoredSymbols,
          &subtreeSummaryCache,
          replaySymbolsPtr,
          true)) {
      failureReason = "sequential procedural scheduling replay failed: " + failureReason; // LCOV_EXCL_LINE
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: replay helper failure propagation.
    }
    restrictSequentialAssignmentBits(
      design, stmt, *lhsExpr, lhsBits, dataBits, reset ? &resetBits : nullptr, ignoredSymbols);
    if (lhsBits.empty()) {
      continue; // LCOV_EXCL_LINE: Collected replay targets have at least one assignment after constant-control pruning.
    }
    if (reset) {
      if (!emitSequentialConditionalAssignment(
            design, *lhsExpr, getLoweredValueSymbolNet(design, *trackedSymbol),
            lhsBits, dataBits, resetBits, *reset->conditions[0].expr, clkNet, clockEdge,
            asyncResetEventExpr, asyncResetEventEdge, blockSourceRange, failureReason)) {
        return DirectSequentialConditionalLowering::Failed;
      }
      continue;
    }
    if (!emitSequentialDataAssignment(
          design,
          *lhsExpr,
          lhsBits,
          dataBits,
          clkNet,
          clockEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE: emitter failure propagation.
    }
  }
  return DirectSequentialConditionalLowering::Lowered;
}

void SNLSVConstructorImpl::canonicalizeSequentialResetBits(
  SNLDesign* design, std::vector<SNLBitNet*>& bits) {
  // Continuous assignments and instance connections are present before
  // sequential lowering. Follow only unambiguous assignment aliases;
  // other drivers, module inputs and cycles cannot prove a reset constant.
  for (auto*& bit : bits) {
    auto* source = bit;
    std::unordered_set<SNLBitNet*> visited;
    while (source && visited.insert(source).second) {
      if (source->isConstant0() || source->isConstant1()) {
        bit = static_cast<SNLBitNet*>(getConstNet(design, source->isConstant1()));
        break;
      }
      if (source->isConstantX() || source->isConstantZ()) {
        bit = source;
        break;
      }
      bool externalDriver = false;
      for (auto* term : source->getBitTerms()) {
        externalDriver |= term->getDirection() != SNLTerm::Direction::Output;
      }
      SNLInstTerm* driver = nullptr;
      bool multipleDrivers = false;
      for (auto* term : source->getInstTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Input) continue;
        if (driver) multipleDrivers = true;
        driver = term;
      }
      if (externalDriver || multipleDrivers || !driver ||
          !NLDB0::isAssign(driver->getInstance()->getModel()) ||
          driver->getBitTerm() != NLDB0::getAssignOutput()) {
        break;
      }
      source = driver->getInstance()->getInstTerm(NLDB0::getAssignInput())->getNet();
    }
  }
}

bool SNLSVConstructorImpl::emitSequentialConditionalAssignment(
  SNLDesign* design,
  const Expression& lhsExpr,
  SNLNet* lhsNet,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*> dataBits,
  std::vector<SNLBitNet*> resetBits,
  const Expression& resetConditionExpr,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason) {
  if (lhsBits.empty() ||
      dataBits.size() != lhsBits.size() ||
      resetBits.size() != lhsBits.size()) {
    failureReason = formatQuotedDescriptionFailure( // LCOV_EXCL_LINE: Caller validates nonempty, equally sized assignment/reset vectors.
      "sequential conditional assignment width mismatch for ", // LCOV_EXCL_LINE: Caller validates nonempty, equally sized assignment/reset vectors.
      describeLHSForDiagnostics(lhsExpr)); // LCOV_EXCL_LINE: Caller validates nonempty, equally sized assignment/reset vectors.
    return false; // LCOV_EXCL_LINE: Caller validates nonempty, equally sized assignment/reset vectors.
  }

  if (asyncResetEventExpr) {
    canonicalizeSequentialResetBits(design, resetBits);
    for (auto* bit : resetBits) if (bit->isConstantX() || bit->isConstantZ()) {
      failureReason = formatQuotedDescriptionFailure(
        "unable to preserve asynchronous reset for ", describeLHSForDiagnostics(lhsExpr));
      return false;
    }
  }

  // Partition reset, set, hold and sampled-load bits in stable bit order.
  // Only a hold on the reset event can safely use a data-input mux.
  if (asyncResetEventExpr && asyncResetEventEdge && lhsBits.size() > 1) {
    auto* constZero = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* constOne = static_cast<SNLBitNet*>(getConstNet(design, true));
    bool hasZero = false;
    bool hasOne = false;
    bool hasHold = false;
    bool hasLoad = false;
    for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
      if (resetBits[bit] == constZero) hasZero = true;
      else if (resetBits[bit] == constOne) hasOne = true;
      else if (resetBits[bit] == lhsBits[bit]) hasHold = true;
      else hasLoad = true;
    }
    if (unsigned(hasZero) + unsigned(hasOne) + unsigned(hasHold) + unsigned(hasLoad) > 1) {
      for (unsigned kind = 0; kind < 4; ++kind) {
        std::vector<SNLBitNet*> selectedLhs;
        std::vector<SNLBitNet*> selectedData;
        std::vector<SNLBitNet*> selectedReset;
        for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
          const bool selected = kind == 0 ? resetBits[bit] == constZero :
            kind == 1 ? resetBits[bit] == constOne :
            kind == 2 ? resetBits[bit] == lhsBits[bit] :
            resetBits[bit] != constZero && resetBits[bit] != constOne &&
              resetBits[bit] != lhsBits[bit];
          if (selected) {
            selectedLhs.push_back(lhsBits[bit]);
            selectedData.push_back(dataBits[bit]);
            selectedReset.push_back(resetBits[bit]);
          }
        }
        if (selectedLhs.empty()) continue;
        if (!emitSequentialConditionalAssignment(
              design, lhsExpr, lhsNet, selectedLhs, std::move(selectedData),
              selectedReset, resetConditionExpr, clkNet, clockEdge,
              asyncResetEventExpr, asyncResetEventEdge, blockSourceRange,
              failureReason)) {
          return false; // LCOV_EXCL_LINE: Validated group widths; emitter failure propagation.
        }
      }
      return true;
    }
  }

  const auto* savedActiveSequentialASTSymbol = activeSequentialASTSymbol_;
  const slang::ast::ValueSymbol* trackedSymbol = nullptr;
  if (tryGetRootValueSymbolReference(lhsExpr, trackedSymbol)) {
    activeSequentialASTSymbol_ = trackedSymbol;
  }
  const auto activeSequentialASTSymbolGuard = slang::ScopeGuard([&]() {
    activeSequentialASTSymbol_ = savedActiveSequentialASTSymbol;
  });

  auto baseName = getExpressionBaseName(lhsExpr);
  // LCOV_EXCL_START
  if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
    baseName = lhsNet->getName().getString();
  }
  // LCOV_EXCL_STOP

  auto resetSourceRange = getSourceRange(resetConditionExpr);
  bool useAsyncResetDFFR = false;
  bool useAsyncResetDFFS = false;
  bool useAsyncResetDFFRN = false;
  SNLBitNet* asyncResetControlNet = nullptr;
  SNLBitNet* candidateResetNet = nullptr;
  if (asyncResetEventExpr && asyncResetEventEdge && !resetBits.empty()) {
    auto* constZero = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* constOne = static_cast<SNLBitNet*>(getConstNet(design, true));
    bool resetToZero = true;
    bool resetToOne = true;
    for (auto* bit : resetBits) {
      if (bit != constZero) {
        resetToZero = false;
      }
      if (bit != constOne) {
        resetToOne = false;
      }
      if (!resetToZero && !resetToOne) {
        break;
      }
    }
    candidateResetNet = resolveEdgeEventNet(design, *asyncResetEventExpr);
    if (candidateResetNet) {
      if (*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
          resetToZero &&
          NLDB0::getDFFRN() &&
          isActiveLowResetConditionForSignal(
            resetConditionExpr,
            *asyncResetEventExpr)) {
        asyncResetControlNet = candidateResetNet;
        useAsyncResetDFFRN = true;
      } else if (*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
                 resetToOne && NLDB0::getDFFS() &&
                 isActiveLowResetConditionForSignal(
                   resetConditionExpr, *asyncResetEventExpr)) {
        asyncResetControlNet = createNotBitGate(design, candidateResetNet, resetSourceRange);
        useAsyncResetDFFS = true;
      } else if (
        *asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
        isActiveHighResetConditionForSignal(
          resetConditionExpr,
          *asyncResetEventExpr)) {
        if (resetToZero && NLDB0::getDFFR()) {
          asyncResetControlNet = candidateResetNet;
          useAsyncResetDFFR = true;
        } else if (resetToOne && NLDB0::getDFFS()) {
          asyncResetControlNet = candidateResetNet;
          useAsyncResetDFFS = true;
        }
      }
    }
  }

  if (!useAsyncResetDFFRN && !useAsyncResetDFFR && !useAsyncResetDFFS) {
    const bool resetIsHold = std::equal(resetBits.begin(), resetBits.end(), lhsBits.begin());
    const bool holdsOnAsyncEvent = resetIsHold && asyncResetEventExpr && asyncResetEventEdge &&
      ((*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
        isActiveLowResetConditionForSignal(resetConditionExpr, *asyncResetEventExpr)) ||
       (*asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
        isActiveHighResetConditionForSignal(resetConditionExpr, *asyncResetEventExpr)));
    if (asyncResetEventExpr && !holdsOnAsyncEvent) {
      const bool activeLowLoad = asyncResetEventEdge &&
        *asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
        isActiveLowResetConditionForSignal(resetConditionExpr, *asyncResetEventExpr);
      const bool activeHighLoad = asyncResetEventEdge &&
        *asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
        isActiveHighResetConditionForSignal(resetConditionExpr, *asyncResetEventExpr);
      auto* load = candidateResetNet;
      if (load && (activeLowLoad || activeHighLoad)) {
        if (activeLowLoad) load = createNotBitGate(design, load, resetSourceRange);
        if (clockEdge == slang::ast::EdgeKind::NegEdge)
          clkNet = createNotBitGate(design, clkNet, blockSourceRange);
        auto* model = NLDB0::getOrCreateALDFF(lhsBits.size());
        auto* instance = SNLInstance::create(design, model);
        annotateSourceInfo(instance, blockSourceRange);
        if (activeSequentialASTSymbol_) bindLiveASTLink(instance, *activeSequentialASTSymbol_);
        instance->setTermNet(model->getScalarTerm(NLName("C")), clkNet);
        instance->setTermNet(model->getScalarTerm(NLName("L")), load);
        connectInstanceTermBits(instance, model->getBusTerm(NLName("D")), dataBits);
        connectInstanceTermBits(instance, model->getBusTerm(NLName("AD")), resetBits);
        connectInstanceTermBits(instance, model->getBusTerm(NLName("Q")), lhsBits);
        attachDFFInitParameter(instance, lhsBits);
        return true;
      }
      failureReason = formatQuotedDescriptionFailure(
        "unable to preserve asynchronous reset for ", describeLHSForDiagnostics(lhsExpr));
      return false;
    }
    auto* resetNet = resolveConditionNet(
      design,
      resetConditionExpr,
      joinName("rst", baseName),
      resetSourceRange);
    if (!resetNet) {
      std::ostringstream reason;
      reason << "unable to resolve reset condition net for '"
             << describeLHSForDiagnostics(lhsExpr) << "'";
      failureReason = reason.str();
      return false;
    }
    std::vector<SNLBitNet*> rstBits;
    if (!createMux2Instance(
          design,
          resetNet,
          dataBits,
          resetBits,
          rstBits,
          resetSourceRange)) {
      // createMux2Instance should be total here after width validation;
      // keep this as defensive reporting for internal construction
      // failures rather than a parser-reachable lowering branch.
      // LCOV_EXCL_START
      failureReason = formatQuotedDescriptionFailure(
        "unable to build reset mux for ",
        describeLHSForDiagnostics(lhsExpr));
      return false;
      // LCOV_EXCL_STOP
    }
    dataBits = std::move(rstBits);
  }

  if (clockEdge == slang::ast::EdgeKind::NegEdge &&
      (useAsyncResetDFFRN || useAsyncResetDFFR || useAsyncResetDFFS)) {
    clkNet = createNotBitGate(design, clkNet, blockSourceRange);
  }

  bool emittedVectorSequential = false;
  if (lhsBits.size() > 1) {
    const auto width = lhsBits.size();
    if (useAsyncResetDFFRN) {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFFRN(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange,
        asyncResetControlNet,
        "RN");
    } else if (useAsyncResetDFFR) {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFFR(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange,
        asyncResetControlNet,
        "R");
    } else if (useAsyncResetDFFS) {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFFS(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange,
        asyncResetControlNet,
        "S");
    } else if (clockEdge == slang::ast::EdgeKind::NegEdge) {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFFN(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange);
    } else {
      emittedVectorSequential = createVectorSequentialInstance(
        design,
        NLDB0::getOrCreateDFF(width),
        clkNet,
        "C",
        dataBits,
        lhsBits,
        blockSourceRange);
    }
  }
  if (!emittedVectorSequential) {
    for (size_t i = 0; i < lhsBits.size(); ++i) {
      if (useAsyncResetDFFRN) {
        createDFFRNInstance(
          design,
          clkNet,
          dataBits[i],
          asyncResetControlNet,
          lhsBits[i],
          blockSourceRange);
      } else if (useAsyncResetDFFR) {
        createDFFRInstance(
          design,
          clkNet,
          dataBits[i],
          asyncResetControlNet,
          lhsBits[i],
          blockSourceRange);
      } else if (useAsyncResetDFFS) {
        createDFFSInstance(
          design,
          clkNet,
          dataBits[i],
          asyncResetControlNet,
          lhsBits[i],
          blockSourceRange);
      } else {
        if (clockEdge == slang::ast::EdgeKind::NegEdge) {
          createDFFNInstance(
            design,
            clkNet,
            dataBits[i],
            lhsBits[i],
            blockSourceRange);
        } else {
          createDFFInstance(
            design,
            clkNet,
            dataBits[i],
            lhsBits[i],
            blockSourceRange);
        }
      }
    }
  }
  return true;
}

SNLBitNet* SNLSVConstructorImpl::resolveGuardedSequentialConditionNet(
  SNLDesign* design,
  const GuardedSequentialCondition& guard,
  const std::string& condBaseName,
  const std::optional<slang::SourceRange>& fallbackSourceRange,
  GuardedSequentialConditionNetCache& conditionNetCache,
  std::string& failureReason) {
  if (!guard.expr) {
    return nullptr; // LCOV_EXCL_LINE
  }
  const GuardedSequentialConditionNetCacheKey cacheKey{
    guard.expr,
    guard.expectedValue
  };
  if (auto found = conditionNetCache.find(cacheKey);
      found != conditionNetCache.end()) {
    return found->second;
  }
  auto sourceRange = getSourceRange(*guard.expr);
  if (!sourceRange) {
    sourceRange = fallbackSourceRange;
  }
  auto* conditionNet = resolveConditionNet(
    design,
    *guard.expr,
    condBaseName,
    sourceRange);
  if (!conditionNet) {
    failureReason = formatDescribedFailure(
      "unable to resolve guarded sequential assignment condition: ",
      describeExpression(*guard.expr));
    return nullptr;
  }
  if (guard.expectedValue) {
    conditionNetCache.emplace(cacheKey, conditionNet);
    return conditionNet;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (conditionNet == const0) {
    conditionNetCache.emplace(cacheKey, const1);
    return const1;
  }
  if (conditionNet == const1) {
    conditionNetCache.emplace(cacheKey, const0);
    return const0;
  }
  auto* invertedConditionNet = createNotBitGate(design, conditionNet, sourceRange);
  if (!invertedConditionNet) {
    failureReason = "unable to build inverted guarded sequential assignment condition"; // LCOV_EXCL_LINE
    return nullptr; // LCOV_EXCL_LINE
  }
  conditionNetCache.emplace(cacheKey, invertedConditionNet);
  return invertedConditionNet;
}

bool SNLSVConstructorImpl::isSimpleScheduledStatement(const Statement& stmt) const {
  const auto* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Empty) return true;
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item && !isSimpleScheduledStatement(*item)) return false;
    }
    return true;
  }
  const auto pure = [](const Expression& expr) {
    bool result = true;
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::CallExpression&) { result = false; },
      [&](auto&, const slang::ast::AssignmentExpression&) { result = false; },
      [&](auto& visitor, const slang::ast::UnaryExpression& unary) {
        using Op = slang::ast::UnaryOperator;
        if (unary.op == Op::Preincrement || unary.op == Op::Postincrement ||
            unary.op == Op::Predecrement || unary.op == Op::Postdecrement) result = false;
        else visitor.visitDefault(unary);
      });
    expr.visit(visitor);
    return result;
  };
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    if (conditional.conditions.size() != 1 || conditional.conditions[0].pattern ||
        !pure(*conditional.conditions[0].expr)) return false;
    return isSimpleScheduledStatement(conditional.ifTrue) &&
      (!conditional.ifFalse || isSimpleScheduledStatement(*conditional.ifFalse));
  }
  const Expression* lhs = nullptr;
  AssignAction action;
  return extractAssignment(*current, lhs, action) && isIntegralNamedLHS(lhs) &&
    action.scheduling == ProceduralAssignmentScheduling::NonBlocking &&
    !assignmentActionRequiresCurrentBits(action) && action.rhs && pure(*action.rhs);
}

bool SNLSVConstructorImpl::applyGuardedDirectSequentialAssignment(
  SNLDesign* design,
  const GuardedDirectSequentialAssignment& assignment,
  size_t assignmentIndex,
  const Expression& lhsExpr,
  SNLNet* lhsNet,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::string& baseName,
  std::vector<SNLBitNet*>& dataBits,
  const std::optional<slang::SourceRange>& blockSourceRange,
  GuardedSequentialConditionNetCache& conditionNetCache,
  std::string& failureReason,
  bool discardScheduledValue) {
  if (!assignment.lhs || !sameLhs(assignment.lhs, &lhsExpr)) {
    return true; // LCOV_EXCL_LINE
  }

  auto actionSourceRange = assignment.action.rhs
    ? getSourceRange(*assignment.action.rhs)
    : blockSourceRange; // LCOV_EXCL_LINE
  auto assignedBits = buildAssignBits(
    design,
    assignment.action,
    lhsNet,
    lhsBits,
    nullptr,
    actionSourceRange);
  if (assignedBits.size() != lhsBits.size()) {
    failureReason = formatQuotedDescriptionFailure(
      "failed to lower guarded direct sequential assignment for ",
      describeLHSForDiagnostics(lhsExpr));
    return false;
  }

  if (assignment.guards.empty()) {
    dataBits = std::move(assignedBits);
    return true;
  }

  const auto priorBits = dataBits;
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  SNLBitNet* enableNet = const1;
  for (size_t guardIndex = 0; guardIndex < assignment.guards.size(); ++guardIndex) {
    const auto& guard = assignment.guards[guardIndex];
    auto* guardNet = resolveGuardedSequentialConditionNet(
      design,
      guard,
      joinName(
        "guard" + std::to_string(assignmentIndex) + "_" +
          std::to_string(guardIndex),
        baseName),
      blockSourceRange,
      conditionNetCache,
      failureReason);
    if (!guardNet) {
      return false;
    }
    if (guardNet == const1) {
      continue;
    }
    if (guardNet == const0) {
      return true;
    }
    if (enableNet == const1) {
      enableNet = guardNet;
      continue;
    }
    auto guardSourceRange = guard.expr ? getSourceRange(*guard.expr) : blockSourceRange;
    enableNet = createAndBitGate(
      design,
      enableNet,
      guardNet,
      guardSourceRange);
    if (!enableNet) {
      failureReason =
        "unable to build combined guarded sequential assignment condition"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
  }

  if (enableNet == const1) {
    dataBits = std::move(assignedBits);
    return true;
  }
  if (assignedBits == priorBits) {
    return true;
  }

  // Preserve RHS/guard validation, but do not allocate a dead selection.
  if (discardScheduledValue) return true;

  std::vector<SNLBitNet*> mergedBits;
  if (!createMux2Instance(
        design,
        enableNet,
        priorBits,
        assignedBits,
        mergedBits,
        actionSourceRange,
        nullptr,
        true)) {
    failureReason = formatQuotedDescriptionFailure(
      "unable to build guarded sequential assignment mux for ",
      describeLHSForDiagnostics(lhsExpr));
    return false; // LCOV_EXCL_LINE
  }

  dataBits = std::move(mergedBits);
  return true;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialGuardedDirectAssignmentConditionalFastPath(
  SNLDesign* design,
  const slang::ast::ConditionalStatement& topCond,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  if (topCond.conditions.size() != 1 ||
      !topCond.conditions[0].expr ||
      topCond.conditions[0].pattern ||
      !topCond.ifFalse) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  DirectSequentialAssignmentTable resetAssignments;
  GuardedDirectSequentialAssignmentTable updateAssignments;
  std::string collectionFailureReason;
  if (!collectDirectSequentialAssignmentTable(
        topCond.ifTrue,
        resetAssignments,
        &collectionFailureReason,
        ignoredSymbols) ||
      !collectGuardedDirectSequentialAssignmentTable(
        *topCond.ifFalse,
        updateAssignments,
        &collectionFailureReason,
        ignoredSymbols)) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  if (updateAssignments.assignments.empty()) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  const auto& resetConditionExpr = *topCond.conditions[0].expr;
  std::unordered_set<const slang::ast::ValueSymbol*> loweredSymbols;
  GuardedSequentialConditionNetCache conditionNetCache;
  for (const auto& resetAssignment : resetAssignments.assignments) {
    const auto* lhsExpr = resetAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    loweredSymbols.insert(symbol);

    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    auto resetActionSourceRange = resetAssignment.action.rhs
      ? getSourceRange(*resetAssignment.action.rhs)
      : blockSourceRange; // LCOV_EXCL_LINE
    auto resetBits = buildAssignBits(
      design,
      resetAssignment.action,
      lhsNet,
      lhsBits,
      nullptr,
      resetActionSourceRange);
    if (resetBits.size() != lhsBits.size()) {
      failureReason = formatQuotedDescriptionFailure(
        "failed to lower guarded direct sequential reset assignment for ",
        describeLHSForDiagnostics(*lhsExpr));
      return DirectSequentialConditionalLowering::Failed;
    }

    std::vector<SNLBitNet*> dataBits = lhsBits;
    if (auto updateIt = updateAssignments.bySymbol.find(symbol);
        updateIt != updateAssignments.bySymbol.end()) {
      for (const auto assignmentIndex : updateIt->second) {
        if (assignmentIndex >= updateAssignments.assignments.size()) {
          return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
        }
        if (!applyGuardedDirectSequentialAssignment(
              design,
              updateAssignments.assignments[assignmentIndex],
              assignmentIndex,
              *lhsExpr,
              lhsNet,
              lhsBits,
              baseName,
              dataBits,
              blockSourceRange,
              conditionNetCache,
              failureReason)) {
          return DirectSequentialConditionalLowering::Failed;
        }
      }
    }

    if (!emitSequentialConditionalAssignment(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          std::move(dataBits),
          resetBits,
          resetConditionExpr,
          clkNet,
          clockEdge,
          asyncResetEventExpr,
          asyncResetEventEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  for (const auto* updateSymbol : symbolsInDeclarationOrder(updateAssignments.bySymbol)) {
    const auto& updateEntry = *updateAssignments.bySymbol.find(updateSymbol);
    if (loweredSymbols.contains(updateEntry.first)) {
      continue;
    }
    if (updateEntry.second.empty()) {
      continue; // LCOV_EXCL_LINE
    }

    const auto firstAssignmentIndex = updateEntry.second.front();
    if (firstAssignmentIndex >= updateAssignments.assignments.size()) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    const auto& firstAssignment =
      updateAssignments.assignments[firstAssignmentIndex];
    const auto* lhsExpr = firstAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }

    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> dataBits = lhsBits;
    for (const auto assignmentIndex : updateEntry.second) {
      if (assignmentIndex >= updateAssignments.assignments.size()) {
        return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
      }
      if (!applyGuardedDirectSequentialAssignment(
            design,
            updateAssignments.assignments[assignmentIndex],
            assignmentIndex,
            *lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            blockSourceRange,
            conditionNetCache,
            failureReason)) {
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialConditionalAssignment(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          std::move(dataBits),
          lhsBits,
          resetConditionExpr,
          clkNet,
          clockEdge,
          asyncResetEventExpr,
          asyncResetEventEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  return DirectSequentialConditionalLowering::Lowered;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialDirectAssignmentConditionalFastPath(
  SNLDesign* design,
  const slang::ast::ConditionalStatement& topCond,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  if (topCond.conditions.size() != 1 ||
      !topCond.conditions[0].expr ||
      topCond.conditions[0].pattern ||
      !topCond.ifFalse) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  DirectSequentialAssignmentTable resetAssignments;
  DirectSequentialAssignmentTable updateAssignments;
  std::string directCollectionFailureReason;
  if (!collectDirectSequentialAssignmentTable(
        topCond.ifTrue,
        resetAssignments,
        &directCollectionFailureReason,
        ignoredSymbols) ||
      !collectDirectSequentialAssignmentTable(
        *topCond.ifFalse,
        updateAssignments,
        &directCollectionFailureReason,
        ignoredSymbols)) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  if (resetAssignments.assignments.empty()) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  for (const auto* updateSymbol : symbolsInDeclarationOrder(updateAssignments.bySymbol)) {
    const auto& updateEntry = *updateAssignments.bySymbol.find(updateSymbol);
    const auto* symbol = updateEntry.first;
    if (!resetAssignments.bySymbol.contains(symbol)) {
      return DirectSequentialConditionalLowering::NotApplicable;
    }
  }

  const auto& resetConditionExpr = *topCond.conditions[0].expr;
  auto getActionSourceRange = [&](const AssignAction& action) {
    if (action.rhs) {
      return getSourceRange(*action.rhs);
    }
    return blockSourceRange; // LCOV_EXCL_LINE
  };

  for (const auto& resetAssignment : resetAssignments.assignments) {
    const auto* lhsExpr = resetAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> resetIncrementerBits;
    if (!buildSequentialIncrementerBitsIfNeeded(
          design,
          lhsNet,
          lhsBits,
          baseName,
          resetAssignment.action,
          blockSourceRange,
          resetIncrementerBits)) {
      failureReason = formatQuotedDescriptionFailure(
        "failed to build reset incrementer for ",
        describeLHSForDiagnostics(*lhsExpr));
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    auto resetBits = buildAssignBits(
      design,
      resetAssignment.action,
      lhsNet,
      lhsBits,
      resetIncrementerBits.empty() ? nullptr : &resetIncrementerBits,
      getActionSourceRange(resetAssignment.action));
    if (resetBits.size() != lhsBits.size()) {
      failureReason = formatQuotedDescriptionFailure(
        "failed to lower direct sequential reset assignment for ",
        describeLHSForDiagnostics(*lhsExpr));
      return DirectSequentialConditionalLowering::Failed;
    }

    std::vector<SNLBitNet*> dataBits = lhsBits;
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    if (auto updateIt = updateAssignments.bySymbol.find(symbol);
        updateIt != updateAssignments.bySymbol.end()) {
      const auto& updateAssignment =
        updateAssignments.assignments[updateIt->second];
      std::vector<SNLBitNet*> dataIncrementerBits;
      if (!buildSequentialIncrementerBitsIfNeeded(
            design,
            lhsNet,
            lhsBits,
            baseName,
            updateAssignment.action,
            blockSourceRange,
            dataIncrementerBits)) {
        failureReason = formatQuotedDescriptionFailure(
          "failed to build update incrementer for ",
          describeLHSForDiagnostics(*lhsExpr));
        return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
      }
      dataBits = buildAssignBits(
        design,
        updateAssignment.action,
        lhsNet,
        lhsBits,
        dataIncrementerBits.empty() ? nullptr : &dataIncrementerBits,
        getActionSourceRange(updateAssignment.action));
      if (dataBits.size() != lhsBits.size()) {
        failureReason = formatQuotedDescriptionFailure(
          "failed to lower direct sequential update assignment for ",
          describeLHSForDiagnostics(*lhsExpr));
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialConditionalAssignment(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          std::move(dataBits),
          resetBits,
          resetConditionExpr,
          clkNet,
          clockEdge,
          asyncResetEventExpr,
          asyncResetEventEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  return DirectSequentialConditionalLowering::Lowered;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialResetThenGuardedDirectAssignmentListFastPath(
  SNLDesign* design,
  const Statement& stmt,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind != slang::ast::StatementKind::List) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  DirectSequentialAssignmentTable resetAssignments;
  GuardedDirectSequentialAssignmentTable updateAssignments;
  const Expression* resetConditionExpr = nullptr;
  std::string collectionFailureReason;
  bool sawResetStatement = false;
  std::vector<GuardedSequentialCondition> noGuards;
  for (const auto* item : current->as<slang::ast::StatementList>().list) {
    const Statement* itemStmt = item ? unwrapStatement(*item) : nullptr;
    if (!itemStmt ||
        isIgnorableSequentialTimingStatement(*itemStmt) ||
        itemStmt->kind == slang::ast::StatementKind::Empty) {
      continue;
    }
    if (itemStmt->kind == slang::ast::StatementKind::VariableDeclaration) {
      const auto& declStmt = itemStmt->as<slang::ast::VariableDeclStatement>();
      if (declStmt.symbol.getInitializer() == nullptr) {
        continue;
      }
    }

    if (!sawResetStatement) {
      if (itemStmt->kind != slang::ast::StatementKind::Conditional) {
        return DirectSequentialConditionalLowering::NotApplicable;
      }
      const auto& resetCond =
        itemStmt->as<slang::ast::ConditionalStatement>();
      if (resetCond.conditions.size() != 1 ||
          !resetCond.conditions[0].expr ||
          resetCond.conditions[0].pattern ||
          resetCond.ifFalse) {
        return DirectSequentialConditionalLowering::NotApplicable;
      }
      if (!collectDirectSequentialAssignmentTable(
            resetCond.ifTrue,
            resetAssignments,
            &collectionFailureReason,
            ignoredSymbols)) {
        return DirectSequentialConditionalLowering::NotApplicable;
      }
      resetConditionExpr = resetCond.conditions[0].expr;
      sawResetStatement = true;
      continue;
    }

    if (!collectGuardedDirectSequentialAssignments(
          *itemStmt,
          updateAssignments,
          noGuards,
          &collectionFailureReason,
          ignoredSymbols)) {
      return DirectSequentialConditionalLowering::NotApplicable;
    }
  }

  if (!sawResetStatement ||
      !resetConditionExpr ||
      resetAssignments.assignments.empty()) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  // Plan only dead scheduled results, before emitting any hardware. The
  // existing collectors and lowering still validate every action and guard.
  std::vector<bool> discardedUpdates(updateAssignments.assignments.size(), false);
  std::unordered_set<const slang::ast::ValueSymbol*> discardedResets;
  if (isSimpleScheduledStatement(*current)) {
    for (const auto& [symbol, indices] : updateAssignments.bySymbol) {
      bool overwritten = false;
      for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
        discardedUpdates[*it] = overwritten;
        if (updateAssignments.assignments[*it].guards.empty()) overwritten = true;
      }
      if (overwritten) discardedResets.insert(symbol);
    }
  }

  std::unordered_set<const slang::ast::ValueSymbol*> loweredSymbols;
  GuardedSequentialConditionNetCache conditionNetCache;
  size_t resetAssignmentIndex = 0;
  for (const auto& resetAssignment : resetAssignments.assignments) {
    const auto* lhsExpr = resetAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    loweredSymbols.insert(symbol);

    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    auto updateIt = updateAssignments.bySymbol.find(symbol);
    if (updateIt == updateAssignments.bySymbol.end()) {
      auto resetActionSourceRange = resetAssignment.action.rhs
        ? getSourceRange(*resetAssignment.action.rhs)
        : blockSourceRange; // LCOV_EXCL_LINE
      auto resetBits = buildAssignBits(
        design,
        resetAssignment.action,
        lhsNet,
        lhsBits,
        nullptr,
        resetActionSourceRange);
      if (resetBits.size() != lhsBits.size()) {
        failureReason = formatQuotedDescriptionFailure(
          "failed to lower flat guarded reset assignment for ",
          describeLHSForDiagnostics(*lhsExpr));
        return DirectSequentialConditionalLowering::Failed;
      }
      std::vector<SNLBitNet*> dataBits = lhsBits;
      if (!emitSequentialConditionalAssignment(
            design,
            *lhsExpr,
            lhsNet,
            lhsBits,
            std::move(dataBits),
            resetBits,
            *resetConditionExpr,
            clkNet,
            clockEdge,
            asyncResetEventExpr,
            asyncResetEventEdge,
            blockSourceRange,
            failureReason)) {
        return DirectSequentialConditionalLowering::Failed;
      }
      ++resetAssignmentIndex;
      continue;
    }

    std::vector<SNLBitNet*> dataBits = lhsBits;
    GuardedDirectSequentialAssignment guardedReset{
      lhsExpr,
      resetAssignment.action,
      {GuardedSequentialCondition{resetConditionExpr, true}}
    };
    if (!applyGuardedDirectSequentialAssignment(
          design,
          guardedReset,
          resetAssignmentIndex,
          *lhsExpr,
          lhsNet,
          lhsBits,
          baseName,
          dataBits,
          blockSourceRange,
          conditionNetCache,
          failureReason, discardedResets.contains(symbol))) {
      return DirectSequentialConditionalLowering::Failed;
    }
    for (const auto assignmentIndex : updateIt->second) {
      if (assignmentIndex >= updateAssignments.assignments.size()) {
        return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
      }
      if (!applyGuardedDirectSequentialAssignment(
            design,
            updateAssignments.assignments[assignmentIndex],
            assignmentIndex,
            *lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            blockSourceRange,
            conditionNetCache,
            failureReason, discardedUpdates[assignmentIndex])) {
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialDataAssignment(
          design,
          *lhsExpr,
          lhsBits,
          dataBits,
          clkNet,
          clockEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
    ++resetAssignmentIndex;
  }

  for (const auto* updateSymbol : symbolsInDeclarationOrder(updateAssignments.bySymbol)) {
    const auto& updateEntry = *updateAssignments.bySymbol.find(updateSymbol);
    if (loweredSymbols.contains(updateEntry.first)) {
      continue;
    }
    if (updateEntry.second.empty()) {
      continue; // LCOV_EXCL_LINE
    }

    const auto firstAssignmentIndex = updateEntry.second.front();
    if (firstAssignmentIndex >= updateAssignments.assignments.size()) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    const auto& firstAssignment =
      updateAssignments.assignments[firstAssignmentIndex];
    const auto* lhsExpr = firstAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }

    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> dataBits = lhsBits;
    for (const auto assignmentIndex : updateEntry.second) {
      if (assignmentIndex >= updateAssignments.assignments.size()) {
        return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
      }
      if (!applyGuardedDirectSequentialAssignment(
            design,
            updateAssignments.assignments[assignmentIndex],
            assignmentIndex,
            *lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            blockSourceRange,
            conditionNetCache,
            failureReason, discardedUpdates[assignmentIndex])) {
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialDataAssignment(
          design,
          *lhsExpr,
          lhsBits,
          dataBits,
          clkNet,
          clockEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  return DirectSequentialConditionalLowering::Lowered;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialGuardedAssignmentConditionalFastPath(
  SNLDesign* design,
  const slang::ast::ConditionalStatement& topCond,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  if (topCond.conditions.size() != 1 ||
      !topCond.conditions[0].expr ||
      topCond.conditions[0].pattern ||
      !topCond.ifFalse) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  SequentialBranchStatementIndex resetIndex;
  SequentialBranchStatementIndex updateIndex;
  if (!collectGuardedSequentialAssignmentIndex(
        topCond.ifTrue, resetIndex, ignoredSymbols) ||
      !collectGuardedSequentialAssignmentIndex(
        *topCond.ifFalse, updateIndex, ignoredSymbols)) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  if (resetIndex.order.empty()) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  // Only handle blocks where the reset branch resets every updated register,
  // so iterating the reset targets covers all sequential outputs of the block.
  for (const auto* symbol : updateIndex.order) {
    if (!resetIndex.bySymbol.contains(symbol)) {
      return DirectSequentialConditionalLowering::NotApplicable;
    }
  }

  const auto& resetConditionExpr = *topCond.conditions[0].expr;
  SequentialStatementAssignmentCache assignmentCache;
  auto replayStatements = [&](
    const std::vector<const Statement*>& statements,
    const Expression& lhsExpr,
    SNLNet* lhsNet,
    const std::vector<SNLBitNet*>& lhsBits,
    const std::string& baseName,
    std::vector<SNLBitNet*>& outBits) -> bool {
    std::vector<SNLBitNet*> incrementerBits;
    size_t tempIndex = 0;
    for (const auto* statement : statements) {
      if (!statement) {
        continue; // LCOV_EXCL_LINE
      }
      if (!applySequentialStatementForLhs(
            design,
            *statement,
            lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            outBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            &assignmentCache)) {
        return false;
      }
    }
    return true;
  };

  for (const auto* symbol : resetIndex.order) {
    const Expression* lhsExpr = resetIndex.representativeLhs[symbol];
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design, *lhsExpr, lhsNet, lhsBits, failureReason)) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> resetBits = lhsBits;
    if (!replayStatements(
          resetIndex.bySymbol[symbol], *lhsExpr, lhsNet, lhsBits, baseName, resetBits)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    std::vector<SNLBitNet*> dataBits = lhsBits;
    if (auto updateIt = updateIndex.bySymbol.find(symbol);
        updateIt != updateIndex.bySymbol.end()) {
      if (!replayStatements(
            updateIt->second, *lhsExpr, lhsNet, lhsBits, baseName, dataBits)) {
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialConditionalAssignment(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          std::move(dataBits),
          resetBits,
          resetConditionExpr,
          clkNet,
          clockEdge,
          asyncResetEventExpr,
          asyncResetEventEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  return DirectSequentialConditionalLowering::Lowered;
}

bool SNLSVConstructorImpl::tryLowerZeroIterationSequentialLoops(const Statement& statement) {
  // An empty LHS collection alone is not proof: procedural replay also skips
  // unevaluable bounds. Check the first test with SV sizing and signedness,
  // and require every branch to be free of other effects.
  using Kind = slang::ast::StatementKind;
  std::unordered_set<const Symbol*> counters;
  std::function<bool(const Statement&)> check = [&](const Statement& source) {
    const auto* current = unwrapStatement(source);
    if (current->kind == Kind::Empty) return true;
    if (current->kind == Kind::List) {
      const auto& list = current->as<slang::ast::StatementList>().list;
      for (const auto* item : list) {
        if (item->kind != Kind::VariableDeclaration && !check(*item)) return false;
      }
      // Slang emits a declaration alongside a for-loop with a local index.
      // A separately declared counter can also have its own initializer.
      for (const auto* item : list) {
        if (item->kind != Kind::VariableDeclaration) continue;
        const auto& variable = item->as<slang::ast::VariableDeclStatement>().symbol;
        if (!counters.contains(&variable)) return false;
        if (const auto* init = variable.getInitializer(); init && !isPureProceduralValue(*init)) {
          return false;
        }
      }
      return true;
    }
    if (current->kind == Kind::Conditional) {
      const auto& cond = current->as<slang::ast::ConditionalStatement>();
      return cond.conditions.size() == 1 && !cond.conditions[0].pattern &&
             cond.conditions[0].expr && isPureProceduralValue(*cond.conditions[0].expr) &&
             check(cond.ifTrue) && (!cond.ifFalse || check(*cond.ifFalse));
    }
    if (current->kind != Kind::ForLoop) return false;
    const auto& loop = current->as<slang::ast::ForLoopStatement>();
    const Symbol* symbol = nullptr;
    const Expression* init = nullptr;
    if (!getForLoopInitializerExpression(loop, symbol, init) ||
        symbol->kind != slang::ast::SymbolKind::Variable || !loop.stopExpr ||
        !isPureProceduralValue(*init) || !isPureProceduralValue(*loop.stopExpr)) return false;
    const auto& counter = symbol->as<slang::ast::VariableSymbol>();
    if (loop.loopVars.empty()) {
      const auto& assignment = stripConversions(*loop.initializers.front())
        ->as<slang::ast::AssignmentExpression>();
      // Even a zero-trip loop writes its externally declared counter.
      if (assignment.isCompound() || assignment.isNonBlocking() || assignment.timingControl ||
          (!counters.contains(symbol) && !isSequentialBlockingTemporary(statement, counter))) {
        return false;
      }
    }
    slang::ast::EvalContext context(counter);
    context.pushEmptyFrame();
    auto value = init->eval(context);
    if (!value.isInteger() || value.integer().hasUnknown() ||
        !context.createLocal(&counter, std::move(value)) ||
        !loop.stopExpr->eval(context).isFalse()) return false;
    counters.insert(symbol);
    return true;
  };
  if (!check(statement) || counters.empty()) return false;
  reportWarning("zero_iteration_sequential_loops",
    "All for-loops in this sequential block execute zero iterations. "
    "Targets without another driver remain undriven.",
    getSourceRange(statement));
  return true;
}

bool SNLSVConstructorImpl::lowerSequentialMultiAssignmentConditional(
  SNLDesign* design,
  const Statement& stmt,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  const Statement* current = unwrapStatement(stmt);
  // LCOV_EXCL_START
  // Non-conditional tops are routed to other sequential lowering paths
  // before this conditional-only fallback is entered.
  if (!current || current->kind != slang::ast::StatementKind::Conditional) {
    failureReason = "top-level statement is not a conditional";
    return false;
  }
  // LCOV_EXCL_STOP

  const auto& topCond = current->as<slang::ast::ConditionalStatement>();
  switch (lowerSequentialDirectAssignmentConditionalFastPath(
    design,
    topCond,
    clkNet,
    clockEdge,
    asyncResetEventExpr,
    asyncResetEventEdge,
    blockSourceRange,
    failureReason,
    ignoredSymbols)) {
    case DirectSequentialConditionalLowering::Lowered:
      return true;
    case DirectSequentialConditionalLowering::Failed:
      return false;
    case DirectSequentialConditionalLowering::NotApplicable:
      break;
  }

  switch (lowerSequentialGuardedDirectAssignmentConditionalFastPath(
    design,
    topCond,
    clkNet,
    clockEdge,
    asyncResetEventExpr,
    asyncResetEventEdge,
    blockSourceRange,
    failureReason,
    ignoredSymbols)) {
    case DirectSequentialConditionalLowering::Lowered:
      return true;
    case DirectSequentialConditionalLowering::Failed:
      return false;
    case DirectSequentialConditionalLowering::NotApplicable:
      break;
  }

  switch (lowerSequentialGuardedAssignmentConditionalFastPath(
    design,
    topCond,
    clkNet,
    clockEdge,
    asyncResetEventExpr,
    asyncResetEventEdge,
    blockSourceRange,
    failureReason,
    ignoredSymbols)) {
    case DirectSequentialConditionalLowering::Lowered:
      return true;
    case DirectSequentialConditionalLowering::Failed:
      return false;
    case DirectSequentialConditionalLowering::NotApplicable:
      break;
  }

  std::unordered_set<const slang::ast::ValueSymbol*> suppressedBaseTrackingSymbols;
  if (topCond.ifFalse) {
    collectSequentialFallbackBaseTrackingSuppressedSymbols(
      *topCond.ifFalse,
      suppressedBaseTrackingSymbols);
  }
  const auto* savedSuppressedBaseTrackingSymbols =
    suppressedSequentialFallbackBaseTrackingSymbols_;
  suppressedSequentialFallbackBaseTrackingSymbols_ =
    suppressedBaseTrackingSymbols.empty() ? nullptr : &suppressedBaseTrackingSymbols;
  const auto suppressedBaseTrackingGuard = slang::ScopeGuard([&]() {
    suppressedSequentialFallbackBaseTrackingSymbols_ =
      savedSuppressedBaseTrackingSymbols;
  });
  std::vector<const Expression*> rawResetLHSExpressions;
  if (!collectAssignedLHSExpressions(
        topCond.ifTrue,
        rawResetLHSExpressions,
        &failureReason,
        false,
        true,
        ignoredSymbols)) {
    return false;
  }
  std::vector<const Expression*> resetLHSExpressions;
  for (const auto* lhsExpr : rawResetLHSExpressions) {
    if (!lhsExpr) {
      continue; // LCOV_EXCL_LINE
    }
    if (!appendFlattenedConcatenationLHSExpressions(
          *lhsExpr,
          resetLHSExpressions)) {
      failureReason = "failed to flatten reset-branch LHS expressions"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
  }
  if (resetLHSExpressions.empty()) {
    if (tryLowerZeroIterationSequentialLoops(*current)) return true;
    if (ignoredSymbols && !ignoredSymbols->empty()) {
      return true;
    }
    failureReason = "reset branch does not contain assignments";
    return false;
  }

  std::vector<const Expression*> conditionalLHSExpressions = resetLHSExpressions;
  if (resetLHSExpressions.size() == 1 && topCond.ifFalse) {
    std::vector<const Expression*> rawElseLHSExpressions;
    std::string elseCollectFailureReason;
    if (collectAssignedLHSExpressions(
          *topCond.ifFalse,
          rawElseLHSExpressions,
          &elseCollectFailureReason,
          false,
          true,
          ignoredSymbols)) {
      std::vector<const Expression*> elseLHSExpressions;
      for (const auto* lhsExpr : rawElseLHSExpressions) {
        if (!lhsExpr) {
          continue; // LCOV_EXCL_LINE
        }
        if (!appendFlattenedConcatenationLHSExpressions(
              *lhsExpr,
              elseLHSExpressions)) {
          failureReason = "failed to flatten else-branch LHS expressions"; // LCOV_EXCL_LINE
          return false; // LCOV_EXCL_LINE
        }
      } // LCOV_EXCL_LINE
      const Expression* resetLhsExpr = resetLHSExpressions.front();
      bool hasOtherElseLhs = false;
      bool allOtherElseLhsSupported = true;
      for (const auto* lhsExpr : elseLHSExpressions) {
        if (!lhsExpr) {
          continue; // LCOV_EXCL_LINE
        }
        if (sameLhs(lhsExpr, resetLhsExpr)) {
          continue;
        }
        hasOtherElseLhs = true;
        const auto* strippedLhs = stripConversions(*lhsExpr);
        bool supportedElseLhs = false; // LCOV_EXCL_LINE
        bool aliasesResetBase = false; // LCOV_EXCL_LINE
        if (strippedLhs &&
            strippedLhs->kind == slang::ast::ExpressionKind::NamedValue &&
            getIntegralExpressionBitWidth(*strippedLhs) &&
            !isSequentialFallbackBaseTrackingSuppressed(*strippedLhs)) {
          supportedElseLhs = true;
          aliasesResetBase = isTrackedSelectionSubLhsOf(resetLhsExpr, strippedLhs);
        } else {
          if (!supportedElseLhs &&
              isTrackedSelectionSubLhsOf(resetLhsExpr, lhsExpr) &&
              !isSequentialFallbackBaseTrackingSuppressed(*resetLhsExpr)) {
            supportedElseLhs = true; // LCOV_EXCL_LINE
            aliasesResetBase = true; // LCOV_EXCL_LINE
          }
          if (!supportedElseLhs &&
              isTrackedSelectionSubLhsOf(lhsExpr, resetLhsExpr) &&
              !isSequentialFallbackBaseTrackingSuppressed(*resetLhsExpr)) {
            supportedElseLhs = true;
            aliasesResetBase = true;
          }
          // LCOV_EXCL_START
          // Parser-backed sequential lowering handles reset-whole /
          // else-select aliases before this fallback decides whether
          // other else LHS expressions alias the reset base.
          const auto* elseBaseExpr = getSelectionBaseExpression(*lhsExpr);
          if (elseBaseExpr &&
              sameLhs(elseBaseExpr, resetLhsExpr) &&
              !isSequentialFallbackBaseTrackingSuppressed(*elseBaseExpr)) {
            supportedElseLhs = true;
            aliasesResetBase = true;
          }
          // LCOV_EXCL_STOP
        }
        if (!aliasesResetBase &&
            isTrackedSelectionSubLhsOf(lhsExpr, resetLhsExpr)) {
          // A reset of an unpacked element followed by packed sub-writes
          // is a common counter/register pattern:
          //   if (!rst) q[i] <= '0;
          //   else      q[i][31:0] <= data;
          // Treat those sub-writes as updates to the reset target so the
          // normal single-LHS replay below can merge them into one next
          // state function.
          supportedElseLhs = true; // LCOV_EXCL_LINE
          aliasesResetBase = true; // LCOV_EXCL_LINE
        }
        if (!supportedElseLhs) {
          allOtherElseLhsSupported = false;
        }
      }

      if (hasOtherElseLhs && !allOtherElseLhsSupported) {
        failureReason = "fallback currently supports only multi-LHS reset branches";
        return false;
      }

      for (const auto* lhsExpr : elseLHSExpressions) {
        if (!lhsExpr || sameLhs(lhsExpr, resetLhsExpr)) {
          continue;
        }
        const auto* strippedLhs = stripConversions(*lhsExpr);
        if (!strippedLhs ||
            strippedLhs->kind != slang::ast::ExpressionKind::NamedValue ||
            !getIntegralExpressionBitWidth(*strippedLhs) ||
            isSequentialFallbackBaseTrackingSuppressed(*strippedLhs)) {
          continue;
        }
        bool alreadyPresent = false;
        for (const auto* existing : conditionalLHSExpressions) {
          if (sameLhs(existing, lhsExpr) ||
              isTrackedSelectionSubLhsOf(existing, lhsExpr)) {
            alreadyPresent = true;
            break;
          }
        }
        if (!alreadyPresent) {
          conditionalLHSExpressions.push_back(lhsExpr);
        }
      }
    }
  }

  // Multi-target resets can also leave other registers unreset. Collect
  // those update targets before replay so they hold during reset rather
  // than disappearing from the netlist. Preserve source order and merge
  // overlapping selections in the common replay preparation below.
  if (resetLHSExpressions.size() > 1 && topCond.ifFalse) {
    std::vector<const Expression*> rawElseLHSExpressions;
    if (!collectAssignedLHSExpressions(
          *topCond.ifFalse,
          rawElseLHSExpressions,
          &failureReason,
          false,
          true,
          ignoredSymbols)) {
      failureReason = "unsupported statement kind while lowering sequential block: " +
        failureReason;
      return false;
    }
    for (const auto* lhsExpr : rawElseLHSExpressions) {
      if (lhsExpr && !appendFlattenedConcatenationLHSExpressions(
            *lhsExpr, conditionalLHSExpressions)) {
        failureReason = "failed to flatten else-branch LHS expressions"; // LCOV_EXCL_LINE
        return false; // LCOV_EXCL_LINE
      }
    }
  }

  if (resetLHSExpressions.size() < 2 && conditionalLHSExpressions.size() == 1) {
    if (!sameLhs(conditionalLHSExpressions.front(), resetLHSExpressions.front())) {
      failureReason = "fallback currently supports only multi-LHS reset branches"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
    std::vector<SNLBitNet*> resetTrackedBits;
    std::string resetTrackedBitsFailureReason;
    if (!resolveAssignmentLHSBits(
          design,
          *resetLHSExpressions.front(),
          resetTrackedBits,
          &resetTrackedBitsFailureReason) ||
        resetTrackedBits.empty()) {
      failureReason = "fallback currently supports only multi-LHS reset branches"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
    size_t maxAssignments = 0;
    if (!getSingleLHSFallbackPathAssignmentMax(
          *current,
          *resetLHSExpressions.front(),
          maxAssignments,
          &failureReason)) {
      return false;
    }
    if (maxAssignments > 1) {
      failureReason = "single-LHS fallback path contains multiple direct assignments"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
  }

  // Replay overlapping targets once, preserving source-order priority.
  std::vector<const Expression*> trackedLHSExpressions;
  for (const auto* lhsExpr : conditionalLHSExpressions) {
    appendTrackedSelectionLHS(lhsExpr, trackedLHSExpressions);
  }
  conditionalLHSExpressions = std::move(trackedLHSExpressions);

  SequentialStatementAssignmentCache assignmentCache;
  for (const auto* lhsExpr : conditionalLHSExpressions) {
    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return false; // LCOV_EXCL_LINE
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> dataBits = lhsBits;
    std::vector<SNLBitNet*> incrementerBits;
    size_t tempIndex = 0;
    if (topCond.ifFalse) {
      if (!applySequentialStatementForLhs(
            design,
            *topCond.ifFalse,
            *lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            incrementerBits,
            tempIndex,
            failureReason,
            ignoredSymbols,
            &assignmentCache)) {
        return false;
      }
    }

    std::vector<SNLBitNet*> resetBits = lhsBits;
    std::vector<SNLBitNet*> resetIncrementerBits;
    size_t resetTempIndex = 0;
    if (!applySequentialStatementForLhs(
          design,
          topCond.ifTrue,
          *lhsExpr,
          lhsNet,
          lhsBits,
          baseName,
          resetBits,
          resetIncrementerBits,
          resetTempIndex,
          failureReason,
          ignoredSymbols,
          &assignmentCache)) {
      return false; // LCOV_EXCL_LINE
    }

    restrictSequentialAssignmentBits(
      design, *current, *lhsExpr, lhsBits, dataBits, &resetBits, ignoredSymbols);
    if (lhsBits.empty()) {
      continue; // LCOV_EXCL_LINE: Fallback target collection prunes inactive branches and zero-iteration loops.
    }
    if (!emitSequentialConditionalAssignment(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          std::move(dataBits),
          resetBits,
          *topCond.conditions[0].expr,
          clkNet,
          clockEdge,
          asyncResetEventExpr,
          asyncResetEventEdge,
          blockSourceRange,
          failureReason)) {
      return false;
    }
  }

  return true;
}

SNLSVConstructorImpl::DirectSequentialConditionalLowering SNLSVConstructorImpl::lowerSequentialGuardedDirectAssignmentListFastPath(
  SNLDesign* design,
  const Statement& stmt,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Conditional) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  GuardedDirectSequentialAssignmentTable assignments;
  std::string collectionFailureReason;
  if (!collectGuardedDirectSequentialAssignmentTable(
        *current,
        assignments,
        &collectionFailureReason,
        ignoredSymbols)) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }
  if (assignments.assignments.empty()) {
    return DirectSequentialConditionalLowering::NotApplicable;
  }

  std::unordered_set<const slang::ast::ValueSymbol*> loweredSymbols;
  GuardedSequentialConditionNetCache conditionNetCache;
  for (const auto& firstAssignment : assignments.assignments) {
    const auto* lhsExpr = firstAssignment.lhs;
    if (!lhsExpr) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }

    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }
    if (!loweredSymbols.insert(symbol).second) {
      continue;
    }

    const auto updateIt = assignments.bySymbol.find(symbol);
    if (updateIt == assignments.bySymbol.end() || updateIt->second.empty()) {
      return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
    }

    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    // LCOV_EXCL_START
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString();
    }
    // LCOV_EXCL_STOP

    std::vector<SNLBitNet*> dataBits = lhsBits;
    for (const auto assignmentIndex : updateIt->second) {
      if (assignmentIndex >= assignments.assignments.size()) {
        return DirectSequentialConditionalLowering::Failed; // LCOV_EXCL_LINE
      }
      if (!applyGuardedDirectSequentialAssignment(
            design,
            assignments.assignments[assignmentIndex],
            assignmentIndex,
            *lhsExpr,
            lhsNet,
            lhsBits,
            baseName,
            dataBits,
            blockSourceRange,
            conditionNetCache,
            failureReason)) {
        return DirectSequentialConditionalLowering::Failed;
      }
    }

    if (!emitSequentialDataAssignment(
          design,
          *lhsExpr,
          lhsBits,
          dataBits,
          clkNet,
          clockEdge,
          blockSourceRange,
          failureReason)) {
      return DirectSequentialConditionalLowering::Failed;
    }
  }

  return DirectSequentialConditionalLowering::Lowered;
}

bool SNLSVConstructorImpl::lowerSequentialDirectMultiAssignment(
  SNLDesign* design,
  const Statement& stmt,
  SNLBitNet* clkNet,
  slang::ast::EdgeKind clockEdge,
  const std::optional<slang::SourceRange>& blockSourceRange,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Conditional) {
    // LCOV_EXCL_START
    // The caller only reaches this direct multi-assignment path after it has already
    // unwrapped the statement and filtered out top-level conditionals. Keep the guard as a
    // defensive backstop in case future call sites bypass that prefiltering.
    failureReason = "top-level statement is not a direct assignment block";
    return false;
    // LCOV_EXCL_STOP
  }

  switch (lowerSequentialGuardedDirectAssignmentListFastPath(
    design,
    *current,
    clkNet,
    clockEdge,
    blockSourceRange,
    failureReason,
    ignoredSymbols)) {
    case DirectSequentialConditionalLowering::Lowered:
      return true;
    case DirectSequentialConditionalLowering::Failed:
      return false;
    case DirectSequentialConditionalLowering::NotApplicable:
      break;
  }

  std::vector<const Expression*> lhsExpressions;
  if (!collectAssignedLHSExpressions(
        *current,
        lhsExpressions,
        &failureReason,
        false,
        false,
        ignoredSymbols)) {
    return false;
  }
  if (lhsExpressions.empty()) {
    if (tryLowerZeroIterationSequentialLoops(*current)) return true;
    if (ignoredSymbols && !ignoredSymbols->empty()) {
      return true;
    }
    failureReason = "statement does not contain assignments";
    return false;
  }

  std::vector<const Expression*> flattenedLHSExpressions;
  for (const auto* lhsExpr : lhsExpressions) {
    if (!lhsExpr) {
      continue; // LCOV_EXCL_LINE
    }
    if (!appendFlattenedConcatenationLHSExpressions(
          *lhsExpr,
          flattenedLHSExpressions)) {
      // LCOV_EXCL_START
      failureReason = "failed to flatten direct sequential assignment LHS";
      return false;
      // LCOV_EXCL_STOP
    }
  }
  lhsExpressions = std::move(flattenedLHSExpressions);

  for (const auto* lhsExpr : lhsExpressions) {
    const auto* strippedLhs = stripConversions(*lhsExpr);
    if (!strippedLhs) {
      continue; // LCOV_EXCL_LINE
    }
    switch (strippedLhs->kind) {
      case slang::ast::ExpressionKind::NamedValue: {
        // Use the same flattened storage order as combinational assignments
        // and sequential selections, including nested fixed unpacked arrays.
        auto width = getRepresentableExpressionBitWidth(*strippedLhs);
        std::vector<SNLBitNet*> targetBits;
        if (!getIntegralExpressionBitWidth(*strippedLhs) &&
            (!width || !*width ||
             !resolveAssignmentLHSBits(design, *lhsExpr, targetBits) ||
             targetBits.size() != *width)) {
          failureReason = formatDescribedFailure(
            "direct multi-assignment LHS is not a supported fixed-width signal: ",
            describeExpression(*lhsExpr));
          return false;
        }
        break;
      }
      case slang::ast::ExpressionKind::ElementSelect:
      case slang::ast::ExpressionKind::RangeSelect:
      case slang::ast::ExpressionKind::MemberAccess:
        if (!getIntegralExpressionBitWidth(*strippedLhs)) {
          std::vector<SNLBitNet*> selectionBits;
          if (!resolveFixedUnpackedArraySelectionBits(design, *lhsExpr, selectionBits) ||
              selectionBits.empty()) {
            failureReason = formatDescribedFailure(
              "direct multi-assignment LHS is not a supported integral selection: ",
              describeExpression(*lhsExpr));
            return false;
          }
        }
        break;
      default: {
        failureReason = formatDescribedFailure(
          "direct multi-assignment LHS is not a supported integral target: ",
          describeExpression(*lhsExpr));
        return false;
      }
    }
  }

  std::vector<const Expression*> trackedLHSExpressions;
  trackedLHSExpressions.reserve(lhsExpressions.size());
  for (const auto* lhsExpr : lhsExpressions) {
    appendTrackedSelectionLHS(
      getTrackedProceduralReplayLHS(lhsExpr),
      trackedLHSExpressions);
  }
  lhsExpressions = std::move(trackedLHSExpressions);

  for (const auto* lhsExpr : lhsExpressions) {
    auto* lhsNet = resolveAssignmentBaseNet(design, *lhsExpr);
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBitsOrFormatFailure(
          design,
          *lhsExpr,
          lhsNet,
          lhsBits,
          failureReason)) {
      return false; // LCOV_EXCL_LINE
    }

    auto baseName = getExpressionBaseName(*lhsExpr);
    if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString(); // LCOV_EXCL_LINE
    }

    std::vector<SNLBitNet*> dataBits = lhsBits;
    std::vector<SNLBitNet*> incrementerBits;
    size_t tempIndex = 0;
    if (!applySequentialStatementForLhs(
          design,
          *current,
          *lhsExpr,
          lhsNet,
          lhsBits,
          baseName,
          dataBits,
          incrementerBits,
          tempIndex,
          failureReason,
          ignoredSymbols)) {
      return false; // LCOV_EXCL_LINE: Assignment replay failure propagation; diagnostics are tested at the replay helper.
    }

    restrictSequentialAssignmentBits(
      design, *current, *lhsExpr, lhsBits, dataBits, nullptr, ignoredSymbols);
    for (size_t i = 0; i < lhsBits.size(); ++i) {
      if (clockEdge == slang::ast::EdgeKind::NegEdge) {
        createDFFNInstance(
          design,
          clkNet,
          dataBits[i],
          lhsBits[i],
          blockSourceRange);
      } else {
        createDFFInstance(
          design,
          clkNet,
          dataBits[i],
          lhsBits[i],
          blockSourceRange);
      }
    }
  }

  return true;
}

std::optional<bool> SNLSVConstructorImpl::getControlConditionActiveLevel(
  const Expression& conditionExpr,
  const Expression& controlExpr) const {
  const auto* condition = stripConversions(conditionExpr);
  if (!condition) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  if (sameLhs(condition, &controlExpr)) {
    return true;
  }
  if (condition->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = condition->as<slang::ast::UnaryExpression>();
    if ((unaryExpr.op == slang::ast::UnaryOperator::LogicalNot ||
         unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot) &&
        sameLhs(&unaryExpr.operand(), &controlExpr)) {
      return false;
    }
  }
  if (condition->kind != slang::ast::ExpressionKind::BinaryOp) {
    return std::nullopt;
  }
  const auto& binaryExpr = condition->as<slang::ast::BinaryExpression>();
  const bool equality = isEqualityBinaryOp(binaryExpr.op);
  const bool inequality = isInequalityBinaryOp(binaryExpr.op);
  if (!equality && !inequality) {
    return std::nullopt;
  }
  bool constantBit = false;
  if (sameLhs(&binaryExpr.left(), &controlExpr) &&
      getConstantBit(binaryExpr.right(), constantBit)) {
    return equality ? constantBit : !constantBit;
  }
  if (sameLhs(&binaryExpr.right(), &controlExpr) &&
      getConstantBit(binaryExpr.left(), constantBit)) {
    return equality ? constantBit : !constantBit;
  }
  return std::nullopt;
}

SNLBitNet* SNLSVConstructorImpl::resolveClockEventNet(SNLDesign* design, const Expression& expr) {
  if (auto* bit = resolveEdgeEventNet(design, expr)) return bit;
  // An edge on an integral expression is detected on its least significant bit.
  const auto width = getIntegralExpressionBitWidth(expr);
  std::vector<SNLBitNet*> bits;
  if (!width || !*width || !resolveExpressionBits(design, expr, *width, bits) ||
      bits.size() != *width || bits.front()->isConstant()) {
    return nullptr;
  }
  return bits.front();
}

SNLBitNet* SNLSVConstructorImpl::resolveEdgeEventNet(
  SNLDesign* design,
  const Expression& expr) {
  if (auto* bit = getSingleBitNet(resolveExpressionNet(design, expr))) {
    return bit;
  }

  // An edge on a fixed one-bit selection uses the selected signal bit.
  const auto* base = getSelectionBaseExpression(expr);
  if (!base || base == stripConversions(expr) ||
      !slang::ast::ValueExpressionBase::isKind(base->kind) ||
      getIntegralExpressionBitWidth(expr) != 1 || hasDynamicSelectionInLHS(expr)) {
    return nullptr;
  }
  std::vector<SNLBitNet*> bits;
  if (resolveExpressionBits(design, expr, 1, bits) &&
      bits.size() == 1 && !bits.front()->isConstant()) {
    return bits.front();
  }
  return nullptr;
}

const Expression* SNLSVConstructorImpl::getTopLevelSequentialCondition(const Statement* stmt) const {
  if (!stmt) {
    return nullptr; // LCOV_EXCL_LINE -- event-list callers always provide the process statement
  }
  const auto* current = unwrapStatement(*stmt);
  if (!current) {
    return nullptr; // LCOV_EXCL_LINE -- parser-backed statements always unwrap
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      const auto* unwrappedItem = item ? unwrapStatement(*item) : nullptr;
      if (unwrappedItem &&
          unwrappedItem->kind == slang::ast::StatementKind::Conditional) {
        current = unwrappedItem;
        break;
      }
    }
  }
  if (current->kind != slang::ast::StatementKind::Conditional) {
    return nullptr;
  }
  const auto& conditional =
    current->as<slang::ast::ConditionalStatement>();
  if (conditional.conditions.size() != 1 ||
      !conditional.conditions.front().expr) {
    return nullptr;
  }
  return conditional.conditions.front().expr;
}

const Expression* SNLSVConstructorImpl::getClockExpression(
  const TimingControl& timing,
  const Statement* stmt) {
  if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
    // getSequentialClockEventInfo() handles direct signal events before
    // delegating here, so this arm is preserved only as a legacy fallback.
    // LCOV_EXCL_START
    const auto& event = timing.as<slang::ast::SignalEventControl>();
    if (event.edge == slang::ast::EdgeKind::PosEdge ||
        event.edge == slang::ast::EdgeKind::NegEdge) {
      return &event.expr;
    }
    // Non-edge signal events are diverted earlier through the explicit
    // combinational-timing path, so this sequential-only report is kept as
    // a defensive fallback.
    reportUnsupportedError(
      "Unsupported sequential timing edge; only posedge/negedge are supported",
      getSourceRange(timing));
    return nullptr;
    // LCOV_EXCL_STOP
  } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
    const auto& eventList = timing.as<slang::ast::EventListControl>();
    std::vector<const slang::ast::SignalEventControl*> signalEvents;
    signalEvents.reserve(eventList.events.size());
    for (const auto* eventCtrl : eventList.events) {
      if (!eventCtrl ||
          eventCtrl->kind != slang::ast::TimingControlKind::SignalEvent) {
        // LCOV_EXCL_START
        reportUnsupportedError(
          "Unsupported sequential event list; only signal events are supported",
          getSourceRange(timing));
        return nullptr;
        // LCOV_EXCL_STOP
      }

      const auto& event = eventCtrl->as<slang::ast::SignalEventControl>();
      if (event.edge != slang::ast::EdgeKind::PosEdge &&
          event.edge != slang::ast::EdgeKind::NegEdge) {
        reportUnsupportedError(
          "Unsupported sequential timing edge in event list; only posedge/negedge are supported",
          getSourceRange(*eventCtrl));
        return nullptr;
      }
      signalEvents.push_back(&event);
    }
    if (signalEvents.size() == 1) {
      return &signalEvents.front()->expr; // LCOV_EXCL_LINE -- slang normalizes one event to SignalEvent
    }

    // SNL represents an edge-triggered process as one clock plus, at most,
    // one asynchronous control. Infer that control from the leading
    // reset/set condition instead of assuming that every negedge is reset:
    // valid RTL commonly uses a negedge clock and a negedge reset, and the
    // source order of those two events is not semantically significant.
    if (signalEvents.size() == 2) {
      if (const auto* condition = getTopLevelSequentialCondition(stmt)) {
        std::optional<size_t> asyncIndex;
        for (size_t i = 0; i < signalEvents.size(); ++i) {
          const auto* event = signalEvents[i];
          const auto activeLevel =
            getControlConditionActiveLevel(*condition, event->expr);
          const bool matchesAsyncEdge =
            activeLevel &&
            ((*activeLevel &&
              event->edge == slang::ast::EdgeKind::PosEdge) ||
             (!*activeLevel &&
              event->edge == slang::ast::EdgeKind::NegEdge));
          if (matchesAsyncEdge) {
            if (asyncIndex) {
              asyncIndex.reset();
              break;
            }
            asyncIndex = i;
          }
        }
        if (asyncIndex) {
          return &signalEvents[1 - *asyncIndex]->expr;
        }
      }

    }

    // Preserve the established convention of treating the first posedge as
    // the clock when the process condition does not identify an async
    // control. Later lowering reports multiple controls or condition/edge
    // mismatches with the more specific diagnostic.
    const auto posedgeEvent = std::find_if(
      signalEvents.begin(),
      signalEvents.end(),
      [](const auto* event) {
        return event->edge == slang::ast::EdgeKind::PosEdge;
      });
    if (posedgeEvent != signalEvents.end()) {
      return &(*posedgeEvent)->expr;
    }
    reportUnsupportedError(
      "Unsupported sequential event list; unable to distinguish clock from async controls",
      getSourceRange(timing));
    return nullptr;
  }
  reportUnsupportedError(
    "Unsupported sequential timing control",
    getSourceRange(timing));
  return nullptr;
}

std::optional<SNLSVConstructorImpl::ClockEventInfo> SNLSVConstructorImpl::getSequentialClockEventInfo(
  const TimingControl& timing,
  const Statement* stmt) {
  if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
    const auto& event = timing.as<slang::ast::SignalEventControl>();
    if (event.edge == slang::ast::EdgeKind::PosEdge ||
        event.edge == slang::ast::EdgeKind::NegEdge) {
      return ClockEventInfo{&event.expr, event.edge};
    }
    // Non-edge signal events are filtered as combinational before reaching
    // the sequential clock extractor, so preserve this only as defensive
    // reporting for unexpected AST shapes.
    // LCOV_EXCL_START
    reportUnsupportedError(
      "Unsupported sequential timing edge; only posedge/negedge are supported",
      getSourceRange(timing));
    return std::nullopt;
    // LCOV_EXCL_STOP
  }

  const auto* clockExpr = getClockExpression(timing, stmt);
  if (!clockExpr) {
    return std::nullopt;
  }
  const auto& eventList = timing.as<slang::ast::EventListControl>();
  for (const auto* eventCtrl : eventList.events) {
    if (!eventCtrl ||
        eventCtrl->kind != slang::ast::TimingControlKind::SignalEvent) {
      continue; // LCOV_EXCL_LINE
    }
    const auto& event = eventCtrl->as<slang::ast::SignalEventControl>();
    if (sameLhs(&event.expr, clockExpr)) {
      return ClockEventInfo{clockExpr, event.edge};
    }
  }
  return std::nullopt; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::isCombinationalAlwaysTimingControl(const TimingControl& timing) const {
  if (timing.kind == slang::ast::TimingControlKind::ImplicitEvent) {
    return true;
  }

  if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
    const auto& event = timing.as<slang::ast::SignalEventControl>();
    return (event.edge == slang::ast::EdgeKind::None ||
            event.edge == slang::ast::EdgeKind::BothEdges) &&
           !event.iffCondition;
  }

  if (timing.kind != slang::ast::TimingControlKind::EventList) {
    return false;
  }

  const auto& eventList = timing.as<slang::ast::EventListControl>();
  if (eventList.events.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  for (const auto* eventCtrl : eventList.events) {
    if (!eventCtrl ||
        eventCtrl->kind != slang::ast::TimingControlKind::SignalEvent) {
      return false; // LCOV_EXCL_LINE
    }
    const auto& event = eventCtrl->as<slang::ast::SignalEventControl>();
    if ((event.edge != slang::ast::EdgeKind::None &&
         event.edge != slang::ast::EdgeKind::BothEdges) ||
        event.iffCondition) {
      return false;
    }
  }

  return true;
}

SNLSVConstructorImpl::AsyncEventInfo SNLSVConstructorImpl::getSingleAsyncEventExpression(
  const TimingControl& timing,
  const Expression& clockExpr,
  slang::ast::EdgeKind clockEdge) const {
  AsyncEventInfo info;
  if (timing.kind != slang::ast::TimingControlKind::EventList) {
    return info;
  }
  const auto& eventList = timing.as<slang::ast::EventListControl>();
  for (const auto* eventCtrl : eventList.events) {
    if (!eventCtrl ||
        eventCtrl->kind != slang::ast::TimingControlKind::SignalEvent) {
      continue; // LCOV_EXCL_LINE
    }
    const auto& event = eventCtrl->as<slang::ast::SignalEventControl>();
    // Repeated occurrences of the clock edge do not add an async control.
    if (event.edge == clockEdge && sameLhs(&event.expr, &clockExpr)) {
      continue;
    }
    if (!info.expr) {
      info.expr = &event.expr;
      info.edge = event.edge;
      continue;
    }
    info.multiple = true;
    info.expr = nullptr;
    info.edge.reset();
    return info;
  }
  return info;
}

bool SNLSVConstructorImpl::lowerAsyncSetResetDFF(
  SNLDesign* design, const TimingControl& timing, const Statement& stmt,
  const std::optional<slang::SourceRange>& sourceRange, const Symbol& block) {
  using Edge = slang::ast::EdgeKind;
  using Event = slang::ast::SignalEventControl;
  using BinaryOp = slang::ast::BinaryOperator;
  AlwaysFFChain chain;
  if (!extractAlwaysFFChain(stmt, chain) || !chain.resetCond || !chain.enableCond) {
    return false;
  }
  const auto isDirectNBA = [](const AssignAction& action) {
    return action.rhs && !action.compoundOp && !action.stepDelta &&
        action.scheduling == ProceduralAssignmentScheduling::NonBlocking;
  };
  if (!isDirectNBA(chain.resetAction) || !isDirectNBA(chain.enableAction) ||
      (chain.hasDefault && !isDirectNBA(chain.defaultAction))) {
    return false;
  }

  const auto matchesAssertion = [&](const Expression& condition, const Event& event) {
    const auto* expr = stripConversions(condition);
    if (expr && expr->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binary = expr->as<slang::ast::BinaryExpression>();
      // Case inequality can select a branch for X or Z. Widened comparisons
      // can also depend on signedness. Neither is a one-bit polarity test.
      if ((binary.op != BinaryOp::Equality && binary.op != BinaryOp::Inequality &&
           binary.op != BinaryOp::CaseEquality) ||
          getIntegralExpressionBitWidth(binary.left()) != 1 ||
          getIntegralExpressionBitWidth(binary.right()) != 1) {
        return false;
      }
    }
    const auto activeHigh = getControlConditionActiveLevel(condition, event.expr);
    return activeHigh && event.edge == (*activeHigh ? Edge::PosEdge : Edge::NegEdge);
  };
  const Event* first = nullptr;
  const Event* second = nullptr;
  const Event* clock = nullptr;
  for (const auto* control : timing.as<slang::ast::EventListControl>().events) {
    if (!control || control->kind != slang::ast::TimingControlKind::SignalEvent) return false;
    const auto& event = control->as<Event>();
    if (event.iffCondition || (event.edge != Edge::PosEdge && event.edge != Edge::NegEdge) ||
        getIntegralExpressionBitWidth(event.expr) != 1) return false;
    const bool isFirst = matchesAssertion(*chain.resetCond, event);
    const bool isSecond = matchesAssertion(*chain.enableCond, event);
    if (isFirst && isSecond) return false;
    auto*& slot = isFirst ? first : isSecond ? second : clock;
    if (slot) return false;
    slot = &event;
  }
  if (!first || !second || !clock) return false;

  auto* clkNet = resolveClockEventNet(design, clock->expr);
  auto* firstNet = getSingleBitNet(resolveExpressionNet(design, first->expr));
  auto* secondNet = getSingleBitNet(resolveExpressionNet(design, second->expr));
  if (!clkNet || !firstNet || !secondNet ||
      clkNet == firstNet || clkNet == secondNet || firstNet == secondNet) {
    return false;
  }

  std::vector<SNLBitNet*> outputBits;
  PackedNetRef outputRef;
  if (!resolveAssignmentLHSBits(design, *chain.lhs, outputBits) ||
      !tryGetPackedNetRef(outputBits, outputRef)) return false;
  const auto constantControlValue = [&](const AssignAction& action) -> std::optional<bool> {
    std::vector<SNLBitNet*> bits;
    if (!resolveConstantExpressionBits(design, *action.rhs, outputBits.size(), bits) ||
        bits.size() != outputBits.size() || bits.empty()) return std::nullopt;
    for (const bool value : {false, true}) {
      auto* constant = getConstNet(design, value);
      if (std::all_of(bits.begin(), bits.end(), [&](auto* bit) { return bit == constant; })) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto firstValue = constantControlValue(chain.resetAction);
  const auto secondValue = constantControlValue(chain.enableAction);
  if (!firstValue || !secondValue || *firstValue == *secondValue) return false;

  auto dataBits = chain.hasDefault ? buildAssignBits(
      design, chain.defaultAction, outputRef.net, outputBits, nullptr, sourceRange) : outputBits;
  if (dataBits.size() != outputBits.size()) return false;

  const bool setFirst = *firstValue;
  auto* model = NLDB0::getOrCreateAsyncSetResetDFF(outputBits.size(), {
      clock->edge == Edge::NegEdge,
      (setFirst ? first : second)->edge == Edge::NegEdge,
      (setFirst ? second : first)->edge == Edge::NegEdge,
      setFirst});
  const slang::ast::ValueSymbol* outputSymbol = nullptr;
  tryGetRootValueSymbolReference(*chain.lhs, outputSymbol);
  return createVectorSequentialInstance(design, model, clkNet, "C", dataBits, outputBits,
      sourceRange, setFirst ? firstNet : secondNet, "S", setFirst ? secondNet : firstNet, "R",
      outputSymbol ? static_cast<const Symbol*>(outputSymbol) : &block);
}

bool SNLSVConstructorImpl::isActiveLowResetConditionForSignal(
  const Expression& resetConditionExpr,
  const Expression& resetSignalExpr) const {
  const auto activeLevel =
    getControlConditionActiveLevel(resetConditionExpr, resetSignalExpr);
  return activeLevel && !*activeLevel;
}

bool SNLSVConstructorImpl::isActiveHighResetConditionForSignal(
  const Expression& resetConditionExpr,
  const Expression& resetSignalExpr) const {
  const auto activeLevel =
    getControlConditionActiveLevel(resetConditionExpr, resetSignalExpr);
  return activeLevel && *activeLevel;
}

const Expression* SNLSVConstructorImpl::getActiveLowControlSignal(const Expression& conditionExpr) const {
  const auto* condition = stripConversions(conditionExpr);
  if (!condition || condition->kind != slang::ast::ExpressionKind::UnaryOp) {
    return nullptr;
  }
  const auto& unaryExpr = condition->as<slang::ast::UnaryExpression>();
  if (unaryExpr.op != slang::ast::UnaryOperator::LogicalNot &&
      unaryExpr.op != slang::ast::UnaryOperator::BitwiseNot) {
    return nullptr;
  }
  return &unaryExpr.operand();
}

void SNLSVConstructorImpl::createDFFInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto* inst = SNLRTLPrimitives::createDFF(design, clkNet, dNet, qNet);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDLatchInstance(
  SNLDesign* design,
  SNLNet* enableNet,
  SNLNet* dNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dlatch = NLDB0::getDLatch();
  auto inst = SNLInstance::create(design, dlatch);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto eTerm = NLDB0::getDLatchEnable();
  auto dTerm = NLDB0::getDLatchData();
  auto qTerm = NLDB0::getDLatchOutput();
  if (eTerm) {
    if (auto instTerm = inst->getInstTerm(eTerm)) {
      instTerm->setNet(enableNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
}

void SNLSVConstructorImpl::createDFFNInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffn = NLDB0::getDFFN();
  auto inst = SNLInstance::create(design, dffn);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFNClock();
  auto dTerm = NLDB0::getDFFNData();
  auto qTerm = NLDB0::getDFFNOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFRNInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* resetNNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffrn = NLDB0::getDFFRN();
  auto inst = SNLInstance::create(design, dffrn);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFRNClock();
  auto dTerm = NLDB0::getDFFRNData();
  auto rnTerm = NLDB0::getDFFRNResetN();
  auto qTerm = NLDB0::getDFFRNOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (rnTerm) {
    if (auto instTerm = inst->getInstTerm(rnTerm)) {
      instTerm->setNet(resetNNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFRInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* resetNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffr = NLDB0::getDFFR();
  auto inst = SNLInstance::create(design, dffr);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFRClock();
  auto dTerm = NLDB0::getDFFRData();
  auto rTerm = NLDB0::getDFFRReset();
  auto qTerm = NLDB0::getDFFROutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (rTerm) {
    if (auto instTerm = inst->getInstTerm(rTerm)) {
      instTerm->setNet(resetNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFSInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* setNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffs = NLDB0::getDFFS();
  auto inst = SNLInstance::create(design, dffs);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFSClock();
  auto dTerm = NLDB0::getDFFSData();
  auto sTerm = NLDB0::getDFFSSet();
  auto qTerm = NLDB0::getDFFSOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (sTerm) {
    if (auto instTerm = inst->getInstTerm(sTerm)) {
      instTerm->setNet(setNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFEInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* enableNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffe = NLDB0::getDFFE();
  auto inst = SNLInstance::create(design, dffe);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFEClock();
  auto dTerm = NLDB0::getDFFEData();
  auto eTerm = NLDB0::getDFFEEnable();
  auto qTerm = NLDB0::getDFFEOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (eTerm) {
    if (auto instTerm = inst->getInstTerm(eTerm)) {
      instTerm->setNet(enableNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFREInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* enableNet,
  SNLNet* resetNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffre = NLDB0::getDFFRE();
  auto inst = SNLInstance::create(design, dffre);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFREClock();
  auto dTerm = NLDB0::getDFFREData();
  auto eTerm = NLDB0::getDFFREEnable();
  auto rTerm = NLDB0::getDFFREReset();
  auto qTerm = NLDB0::getDFFREOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (eTerm) {
    if (auto instTerm = inst->getInstTerm(eTerm)) {
      instTerm->setNet(enableNet);
    }
  }
  if (rTerm) {
    if (auto instTerm = inst->getInstTerm(rTerm)) {
      instTerm->setNet(resetNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

void SNLSVConstructorImpl::createDFFSEInstance(
  SNLDesign* design,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* enableNet,
  SNLNet* setNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  const Symbol* astSymbol) {
  auto dffse = NLDB0::getDFFSE();
  auto inst = SNLInstance::create(design, dffse);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  auto cTerm = NLDB0::getDFFSEClock();
  auto dTerm = NLDB0::getDFFSEData();
  auto eTerm = NLDB0::getDFFSEEnable();
  auto sTerm = NLDB0::getDFFSESet();
  auto qTerm = NLDB0::getDFFSEOutput();
  if (cTerm) {
    if (auto instTerm = inst->getInstTerm(cTerm)) {
      instTerm->setNet(clkNet);
    }
  }
  if (dTerm) {
    if (auto instTerm = inst->getInstTerm(dTerm)) {
      instTerm->setNet(dNet);
    }
  }
  if (eTerm) {
    if (auto instTerm = inst->getInstTerm(eTerm)) {
      instTerm->setNet(enableNet);
    }
  }
  if (sTerm) {
    if (auto instTerm = inst->getInstTerm(sTerm)) {
      instTerm->setNet(setNet);
    }
  }
  if (qTerm) {
    if (auto instTerm = inst->getInstTerm(qTerm)) {
      instTerm->setNet(qNet);
    }
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}

bool SNLSVConstructorImpl::createVectorSequentialInstance(
  SNLDesign* design,
  SNLDesign* model,
  SNLNet* clockOrEnableNet,
  const char* clockOrEnableTermName,
  const std::vector<SNLBitNet*>& dataBits,
  const std::vector<SNLBitNet*>& outputBits,
  const std::optional<slang::SourceRange>& sourceRange,
  SNLNet* extraControl0,
  const char* extraControl0TermName,
  SNLNet* extraControl1,
  const char* extraControl1TermName,
  const Symbol* astSymbol) {
  if (!design || !model || !clockOrEnableNet || dataBits.empty() ||
      dataBits.size() != outputBits.size()) {
    return false; // LCOV_EXCL_LINE
  }
  PackedNetRef outputRef;
  if (!tryGetPackedNetRef(outputBits, outputRef)) {
    return false;
  }
  auto* inst = SNLInstance::create(design, model);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  if (auto* term = model->getScalarTerm(NLName(clockOrEnableTermName))) {
    inst->setTermNet(term, clockOrEnableNet);
  }
  if (extraControl0 && extraControl0TermName) {
    if (auto* term = model->getScalarTerm(NLName(extraControl0TermName))) {
      inst->setTermNet(term, extraControl0);
    }
  }
  if (extraControl1 && extraControl1TermName) {
    if (auto* term = model->getScalarTerm(NLName(extraControl1TermName))) {
      inst->setTermNet(term, extraControl1);
    }
  }
  auto* dTerm = model->getBusTerm(NLName("D"));
  auto* qTerm = model->getBusTerm(NLName("Q"));
  if (!dTerm || !qTerm) {
    return false; // LCOV_EXCL_LINE
  }
  connectInstanceTermBits(inst, dTerm, dataBits);
  inst->setTermNet(qTerm, outputRef.net, outputRef.msb, outputRef.lsb);
  attachDFFInitParameter(inst, outputBits);
  return true;
}

void SNLSVConstructorImpl::createScalarSequentialInstance(
  SNLDesign* design,
  SNLDesign* model,
  SNLNet* clkNet,
  SNLNet* dNet,
  SNLNet* qNet,
  const std::optional<slang::SourceRange>& sourceRange,
  SNLNet* extraControl0,
  const char* extraControl0TermName,
  SNLNet* extraControl1,
  const char* extraControl1TermName,
  const Symbol* astSymbol) {
  auto inst = SNLInstance::create(design, model);
  annotateSourceInfo(inst, sourceRange);
  if (auto* effectiveASTSymbol = astSymbol ? astSymbol : activeSequentialASTSymbol_) {
    bindLiveASTLink(inst, *effectiveASTSymbol);
  }
  if (auto* term = model->getScalarTerm(NLName("C"))) {
    inst->setTermNet(term, clkNet);
  }
  if (auto* term = model->getScalarTerm(NLName("D"))) {
    inst->setTermNet(term, dNet);
  }
  if (extraControl0 && extraControl0TermName) {
    if (auto* term = model->getScalarTerm(NLName(extraControl0TermName))) {
      inst->setTermNet(term, extraControl0);
    }
  }
  if (extraControl1 && extraControl1TermName) {
    if (auto* term = model->getScalarTerm(NLName(extraControl1TermName))) {
      inst->setTermNet(term, extraControl1);
    }
  }
  if (auto* term = model->getScalarTerm(NLName("Q"))) {
    inst->setTermNet(term, qNet);
  }
  attachDFFInitParameter(inst, collectBits(qNet));
}
}  // namespace naja::NL::svconstructor
