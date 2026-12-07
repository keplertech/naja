// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

#ifdef NAJA_SVCONSTRUCTOR_TEST_DETAIL
namespace naja::NL::svconstructor {

// LCOV_EXCL_START

std::string SNLSVConstructorImpl::testFormatReasonWithSourceExcerpt(
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange) const {
  return formatReasonWithSourceExcerpt(reason, maybeRange);
}

std::optional<std::string> SNLSVConstructorImpl::testGetSourceExcerpt(
  std::unique_ptr<slang::ast::Compilation> compilation,
  const std::optional<slang::SourceRange>& maybeRange,
  size_t maxLength) {
  compilation_ = std::move(compilation);
  return getSourceExcerpt(maybeRange, maxLength);
}

bool SNLSVConstructorImpl::testTryPowerInt64(int64_t base, int64_t exponent, int64_t& value) const {
  return tryPowerInt64(base, exponent, value);
}

std::optional<std::vector<int32_t>> SNLSVConstructorImpl::testCollectIndexedRangeElementIndices(
  int32_t startIndex,
  int32_t sliceWidth,
  bool indexedDown) const {
  std::vector<int32_t> indices;
  if (!collectIndexedRangeElementIndices(startIndex, sliceWidth, indexedDown, indices)) {
    return std::nullopt;
  }
  return indices;
}

std::optional<size_t> SNLSVConstructorImpl::testResolveFixedUnpackedArraySelectionBitCountFromAssignRhs(
  const std::string& sourceText) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }
  compilation_ = std::move(compilation);

  const auto& root = compilation_->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);
  createNets(detailDesign, root.topInstances.front()->body);

  std::vector<SNLBitNet*> bits;
  if (!resolveFixedUnpackedArraySelectionBits(detailDesign, *rhsExpr, bits)) {
    return std::nullopt;
  }
  return bits.size();
}

std::vector<bool> SNLSVConstructorImpl::testEncodeUnsignedProductBits(
  uint64_t leftValue,
  uint64_t rightValue,
  size_t targetWidth) const {
  std::vector<bool> encodedBits;
  encodeUnsignedProductBits(leftValue, rightValue, targetWidth, encodedBits);
  return encodedBits;
}

std::optional<std::string> SNLSVConstructorImpl::testCreatePowerOfTwoBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }
  compilation_ = std::move(compilation);

  const auto& root = compilation_->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);

  std::vector<SNLBitNet*> bits;
  if (!createPowerOfTwoBits(detailDesign, *rhsExpr, targetWidth, bits)) {
    return std::nullopt;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(detailDesign, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(detailDesign, true));
  std::string result;
  result.reserve(bits.size());
  for (auto* bit : bits) {
    if (bit == const0) {
      result.push_back('0');
    } else if (bit == const1) {
      result.push_back('1');
    } else {
      result.push_back('?');
    }
  }
  return result;
}

std::optional<size_t> SNLSVConstructorImpl::testResolveWildcardPatternWidthFallback(
  const std::optional<size_t>& directWidth,
  bool canonicalIntegral,
  int32_t bitWidth) const {
  size_t resolvedWidth = 0;
  if (!resolveWildcardPatternWidthFallback(
        directWidth,
        canonicalIntegral,
        bitWidth,
        resolvedWidth)) {
    return std::nullopt;
  }
  return resolvedWidth;
}

std::optional<std::string> SNLSVConstructorImpl::testResolveWildcardCaseItemPatternFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth,
  bool signExtend) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  std::vector<slang::logic_t> bits;
  if (!resolveWildcardCaseItemPattern(*rhsExpr, targetWidth, signExtend, bits)) {
    return std::nullopt;
  }

  std::string result;
  result.reserve(bits.size());
  for (auto bit : bits) {
    result.push_back(bit.toChar());
  }
  return result;
}

std::optional<std::string> SNLSVConstructorImpl::testResolveUnknownLiteralBitsAsZeroFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);

  std::vector<SNLBitNet*> bits;
  bool usedUnknownFallback = false;
  if (!resolveUnknownLiteralBitsAsZero(
        detailDesign,
        *rhsExpr,
        targetWidth,
        bits,
        usedUnknownFallback)) {
    return std::nullopt;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(detailDesign, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(detailDesign, true));
  auto* constX = static_cast<SNLBitNet*>(getConstNet(detailDesign, SNLNet::Type::AssignX));
  auto* constZ = static_cast<SNLBitNet*>(getConstNet(detailDesign, SNLNet::Type::AssignZ));
  std::string result;
  result.reserve(bits.size());
  for (auto* bit : bits) {
    if (bit == const0) {
      result.push_back('0');
    } else if (bit == const1) {
      result.push_back('1');
    } else if (bit == constX) {
      result.push_back('x');
    } else if (bit == constZ) {
      result.push_back('z');
    } else {
      result.push_back('?');
    }
  }
  return result;
}

std::optional<std::string> SNLSVConstructorImpl::testResolveExpressionBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);
  createNets(detailDesign, root.topInstances.front()->body);

  std::vector<SNLBitNet*> bits;
  if (!resolveExpressionBits(detailDesign, *rhsExpr, targetWidth, bits)) {
    return std::nullopt;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(detailDesign, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(detailDesign, true));
  std::string result;
  result.reserve(bits.size());
  for (auto* bit : bits) {
    if (bit == const0) {
      result.push_back('0');
    } else if (bit == const1) {
      result.push_back('1');
    } else {
      result.push_back('?');
    }
  }
  return result;
}

std::optional<size_t> SNLSVConstructorImpl::testResolveAssignmentLHSBitsFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  auto result =
    testResolveAssignmentLHSBitsResultFromAssignLhs(sourceText, allowConcatenation);
  if (!result || !result->success) {
    return std::nullopt;
  }
  return result->bitCount;
}

std::optional<detail::ResolveAssignmentLHSBitsTestResult>
SNLSVConstructorImpl::testResolveAssignmentLHSBitsResultFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* lhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind != slang::ast::ExpressionKind::Assignment) {
      return std::nullopt;
    }
    lhsExpr = &assignment.as<slang::ast::AssignmentExpression>().left();
    break;
  }
  if (!lhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }

  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);
  createNets(detailDesign, root.topInstances.front()->body);

  detail::ResolveAssignmentLHSBitsTestResult result;
  std::vector<SNLBitNet*> lhsBits;
  if (!resolveAssignmentLHSBits(
        detailDesign,
        *lhsExpr,
        lhsBits,
        &result.failureReason,
        allowConcatenation)) {
    return result;
  }
  result.success = true;
  result.bitCount = lhsBits.size();
  return result;
}

std::optional<detail::ResolveAssignmentLHSBitsTestResult>
SNLSVConstructorImpl::testResolveAssignmentLHSBitsReportedFailureFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* lhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind != slang::ast::ExpressionKind::Assignment) {
      return std::nullopt;
    }
    lhsExpr = &assignment.as<slang::ast::AssignmentExpression>().left();
    break;
  }
  if (!lhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }

  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);
  createNets(detailDesign, root.topInstances.front()->body);

  detail::ResolveAssignmentLHSBitsTestResult result;
  std::vector<SNLBitNet*> lhsBits;
  auto* lhsNet = resolveAssignmentBaseNet(detailDesign, *lhsExpr);
  if (!resolveAssignmentLHSBitsOrFormatFailure(
        detailDesign,
        *lhsExpr,
        lhsNet,
        lhsBits,
        result.failureReason,
        allowConcatenation)) {
    return result;
  }
  result.success = true;
  result.bitCount = lhsBits.size();
  return result;
}

std::optional<std::string> SNLSVConstructorImpl::testResolveConstantExpressionBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);

  std::vector<SNLBitNet*> bits;
  if (!resolveConstantExpressionBits(detailDesign, *rhsExpr, targetWidth, bits)) {
    return std::nullopt;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(detailDesign, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(detailDesign, true));
  std::string result;
  result.reserve(bits.size());
  for (auto* bit : bits) {
    if (bit == const0) {
      result.push_back('0');
    } else if (bit == const1) {
      result.push_back('1');
    } else {
      result.push_back('?');
    }
  }
  return result;
}

std::optional<detail::FindTimedStatementTestResult>
SNLSVConstructorImpl::testFindTimedStatementFromProceduralBlock(const std::string& sourceText) {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const slang::ast::ProceduralBlockSymbol* proceduralBlock = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlock = &sym.as<slang::ast::ProceduralBlockSymbol>();
      break;
    }
  }
  if (!proceduralBlock) {
    return std::nullopt;
  }

  unsupportedElements_.clear();
  unsupportedElementDetails_.clear();
  unsupportedWarnings_.clear();
  emittedUnsupportedWarnings_.clear();
  detail::FindTimedStatementTestResult result;
  result.foundTimed = findTimedStatement(proceduralBlock->getBody()) != nullptr;
  result.reportedUnsupported = !unsupportedElements_.empty();
  if (result.reportedUnsupported) {
    result.unsupportedReason = unsupportedElements_.back();
  }
  return result;
}

std::optional<detail::CollectDirectAssignmentsTestResult>
SNLSVConstructorImpl::testCollectDirectAssignmentsFromProceduralBlock(const std::string& sourceText) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const slang::ast::ProceduralBlockSymbol* proceduralBlock = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlock = &sym.as<slang::ast::ProceduralBlockSymbol>();
      break;
    }
  }
  if (!proceduralBlock) {
    return std::nullopt;
  }

  std::vector<std::pair<const Expression*, AssignAction>> assignments;
  detail::CollectDirectAssignmentsTestResult result;
  result.success = collectDirectAssignments(
    proceduralBlock->getBody(),
    assignments,
    &result.failureReason);
  result.assignmentCount = assignments.size();
  return result;
}

std::optional<detail::SingleLHSFallbackPathMaxTestResult>
SNLSVConstructorImpl::testGetSingleLHSFallbackPathAssignmentMaxFromProceduralBlock(
  const std::string& sourceText) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const slang::ast::ProceduralBlockSymbol* proceduralBlock = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlock = &sym.as<slang::ast::ProceduralBlockSymbol>();
      break;
    }
  }
  if (!proceduralBlock) {
    return std::nullopt;
  }

  const Expression* trackedLhs = nullptr;
  std::function<bool(const Statement&)> findTrackedLhs = [&](const Statement& stmt) {
    const Statement* current = unwrapStatement(stmt);
    if (!current) {
      return false;
    }

    const Expression* lhs = nullptr;
    AssignAction action;
    if (extractAssignment(*current, lhs, action)) {
      trackedLhs = lhs;
      return true;
    }

    switch (current->kind) {
      case slang::ast::StatementKind::Block:
        return findTrackedLhs(current->as<slang::ast::BlockStatement>().body);
      case slang::ast::StatementKind::List:
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          if (item && findTrackedLhs(*item)) {
            return true;
          }
        }
        return false;
      case slang::ast::StatementKind::Conditional: {
        const auto& conditional = current->as<slang::ast::ConditionalStatement>();
        if (findTrackedLhs(conditional.ifTrue)) {
          return true;
        }
        return conditional.ifFalse && findTrackedLhs(*conditional.ifFalse);
      }
      case slang::ast::StatementKind::ForLoop:
        return findTrackedLhs(current->as<slang::ast::ForLoopStatement>().body);
      default:
        return false;
    }
  };

  if (!findTrackedLhs(proceduralBlock->getBody()) || !trackedLhs) {
    return std::nullopt;
  }

  detail::SingleLHSFallbackPathMaxTestResult result;
  result.success = getSingleLHSFallbackPathAssignmentMax(
    proceduralBlock->getBody(),
    *trackedLhs,
    result.maxAssignments,
    &result.failureReason);
  return result;
}

bool SNLSVConstructorImpl::testAutomaticLocalReplayLHSReuseEligibility(
  bool wholeLHS,
  bool automaticLocal,
  bool hasReplayBits) const {
  return canUseReplayBitsAsAutomaticLocalLHS(
    wholeLHS,
    automaticLocal,
    hasReplayBits);
}

std::optional<detail::ProceduralReplayEnvMergeTestResult>
SNLSVConstructorImpl::testMergeProceduralReplayEnvs() {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(
    R"(module detail_test;
  logic external_value;
  logic missing_value;
endmodule
)");
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const slang::ast::ValueSymbol* externalSymbol = nullptr;
  const slang::ast::ValueSymbol* missingSymbol = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::Variable && sym.kind != SymbolKind::Net) {
      continue;
    }
    if (sym.name == "external_value") {
      externalSymbol = &sym.as<slang::ast::ValueSymbol>();
    } else if (sym.name == "missing_value") {
      missingSymbol = &sym.as<slang::ast::ValueSymbol>();
    }
  }
  if (!externalSymbol || !missingSymbol) {
    return std::nullopt;
  }

  ProceduralReplayEnv falseEnv;
  falseEnv[externalSymbol] = {nullptr};

  ProceduralReplayEnv trueEnv;
  trueEnv[externalSymbol] = {nullptr};
  trueEnv[missingSymbol] = {nullptr};

  std::vector<SNLBitNet*> externalBits;
  ProceduralReplayEnv mergedEnv;
  detail::ProceduralReplayEnvMergeTestResult result;
  result.success = mergeProceduralReplayEnvs(
    nullptr,
    nullptr,
    falseEnv,
    trueEnv,
    mergedEnv,
    std::nullopt,
    result.failureReason,
    externalSymbol,
    &externalBits);
  result.mergedSymbolCount = mergedEnv.size();
  auto missingIt = mergedEnv.find(missingSymbol);
  result.missingTrueSymbolCopied =
    missingIt != mergedEnv.end() && missingIt->second == trueEnv[missingSymbol];
  auto externalIt = mergedEnv.find(externalSymbol);
  result.externalSymbolOverrodeBranches =
    externalIt != mergedEnv.end() && externalIt->second == externalBits;
  ProceduralReplayEnv mismatchFalseEnv;
  mismatchFalseEnv[missingSymbol] = {nullptr};
  ProceduralReplayEnv mismatchTrueEnv;
  mismatchTrueEnv[missingSymbol] = {nullptr, nullptr};
  ProceduralReplayEnv mismatchMergedEnv;
  result.widthMismatchRejected = !mergeProceduralReplayEnvs(
    nullptr,
    nullptr,
    mismatchFalseEnv,
    mismatchTrueEnv,
    mismatchMergedEnv,
    std::nullopt,
    result.widthMismatchFailureReason);
  return result;
}

std::optional<detail::ActiveForLoopConstantHelpersTestResult>
SNLSVConstructorImpl::testActiveForLoopConstantHelpers() {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(
    R"(module detail_test(
  input logic [4:0] i,
  output logic [4:0] y0,
  output logic [63:0] y1,
  output logic [4:0] y2,
  output logic [63:0] y3,
  output logic y4,
  output logic [3:0] y5,
  output logic [4:0] y6,
  output logic [4:0] y7,
  output logic [4:0] y8,
  output logic [1:0] y9,
  output logic [31:0] y10,
  output logic [4:0] y11
);
  localparam int unsigned P = 9;
  localparam logic [3:0] PX = 4'bx;
  function automatic logic [4:0] pass(input logic [4:0] value);
    return value;
  endfunction
  assign y0 = i;
  assign y1 = P;
  assign y2 = 5'(i);
  assign y3 = (i + 0) * 64'd9223372036854775808;
  assign y4 = (i == 5'd0);
  assign y5 = PX;
  assign y6 = i ? 5'd1 : y0;
  assign y7 = {y0[3:0], i[0]};
  assign y8 = pass(i);
  assign y9 = {P[0], 1'b0};
  assign y10 = $bits(i);
  assign y11 = pass(y0);
endmodule
module other_detail_test;
  function void i();
  endfunction
endmodule
)");
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }
  compilation_ = std::move(compilation);

  const auto& root = compilation_->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  std::vector<const Expression*> rhsExprs;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind != slang::ast::ExpressionKind::Assignment) {
      return std::nullopt;
    }
    rhsExprs.push_back(&assignment.as<slang::ast::AssignmentExpression>().right());
  }
  if (rhsExprs.size() != 12) {
    return std::nullopt;
  }

  const auto* symbolExpr = stripConversions(*rhsExprs[0]);
  if (!symbolExpr || !slang::ast::ValueExpressionBase::isKind(symbolExpr->kind)) {
    return std::nullopt;
  }
  const auto& loopSymbol = symbolExpr->as<slang::ast::ValueExpressionBase>().symbol;

  detail::ActiveForLoopConstantHelpersTestResult result;
  result.emptyBindingsRejected = std::all_of(
    rhsExprs.begin(), rhsExprs.end(), [this](const Expression* expr) {
      return !getActiveForLoopConstant(*expr).has_value() &&
             !isActiveForLoopVariableExpr(*expr);
    });
  activeForLoopConstants_.push_back({&loopSymbol, 11});
  result.symbolDescriptionHit = getActiveForLoopConstant(*rhsExprs[0]) == 11;
  result.symbolOnlyVariableHit = isActiveForLoopVariableExpr(*rhsExprs[0]);
  activeForLoopConstants_.clear();

  activeForLoopNameConstants_.push_back({"i", 12});
  result.nameDescriptionHit = getActiveForLoopConstant(*rhsExprs[0]) == 12;
  result.emptyIdentifierRejected = !containsIdentifierToken("i", "");
  result.missingSourceRejected =
    !getActiveForLoopConstantFromSourceRange(std::nullopt).has_value();
  result.nameSourceHit =
    getActiveForLoopConstantFromSourceRange(getSourceRange(*rhsExprs[3])) == 12;
  activeForLoopNameConstants_.clear();

  const Symbol* otherLoopSymbol = nullptr;
  for (const auto* instance : root.topInstances) {
    if (!instance || instance->body.name != "other_detail_test") {
      continue;
    }
    for (const auto& sym : instance->body.members()) {
      if (sym.name == "i" && sym.kind == SymbolKind::Subroutine) {
        otherLoopSymbol = &sym;
        break;
      }
    }
  }
  if (!otherLoopSymbol) {
    return std::nullopt;
  }
  activeForLoopConstants_.push_back({otherLoopSymbol, 13});
  result.crossScopeSymbolNameHit = getActiveForLoopConstant(*rhsExprs[0]) == 13;
  activeForLoopConstants_.clear();

  activeForLoopNameConstants_.push_back({"i", -1});
  uint64_t unsignedValue = 0;
  result.negativeUnsignedRejected = !getConstantUnsigned(*rhsExprs[2], unsignedValue);
  activeForLoopNameConstants_.clear();

  result.parameterUnsignedResolved =
    getConstantUnsigned(*rhsExprs[1], unsignedValue) && unsignedValue == 9;
  int64_t intValue = 0;
  result.parameterInt64Resolved =
    getConstantInt64(*rhsExprs[1], intValue) && intValue == 9;

  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);
  createNets(detailDesign, root.topInstances.front()->body);

  activeForLoopNameConstants_.push_back({"i", 3});
  std::vector<SNLBitNet*> bits;
  result.multiplySourceOverflowRejected =
    !resolveExpressionBits(detailDesign, *rhsExprs[3], 64, bits);
  activeForLoopNameConstants_.clear();

  const auto* equalityExpr = stripConversions(*rhsExprs[4]);
  if (!equalityExpr || equalityExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    return std::nullopt;
  }
  const auto& equalityBinary = equalityExpr->as<slang::ast::BinaryExpression>();
  auto* equalityOut = SNLScalarNet::create(detailDesign);
  activeForLoopNameConstants_.push_back({"i", -1});
  result.negativeEqualityOperandRejected =
    !createEqualityAssign(
      detailDesign,
      equalityOut,
      equalityBinary.left(),
      equalityBinary.right(),
      getSourceRange(*rhsExprs[4]));
  activeForLoopNameConstants_.clear();

  result.unknownParameterInt64Rejected = !getConstantInt64(*rhsExprs[5], intValue);

  activeForLoopNameConstants_.push_back({"i", 12});
  result.conditionalLoopConditionHit = isActiveForLoopVariableExpr(*rhsExprs[6]);
  result.concatLoopOperandHit = isActiveForLoopVariableExpr(*rhsExprs[7]);
  result.callLoopArgHit = isActiveForLoopVariableExpr(*rhsExprs[8]);
  activeForLoopNameConstants_.clear();

  result.constantConcatNoRuntimeSymbol =
    !expressionReferencesRuntimeValueSymbol(*rhsExprs[9]);
  result.systemQueryCallNoRuntimeSymbol =
    !expressionReferencesRuntimeValueSymbol(*rhsExprs[10]);
  result.callRuntimeArgHit =
    expressionReferencesRuntimeValueSymbol(*rhsExprs[11]);

  return result;
}

std::optional<detail::ForLoopStepExpressionTestResult>
SNLSVConstructorImpl::testApplyForLoopStepExpressionFromForLoop(
  const std::string& sourceText,
  int64_t initialLoopValue) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const slang::ast::ProceduralBlockSymbol* proceduralBlock = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlock = &sym.as<slang::ast::ProceduralBlockSymbol>();
      break;
    }
  }
  if (!proceduralBlock) {
    return std::nullopt;
  }

  std::function<const slang::ast::ForLoopStatement*(const Statement*)> findForLoop =
    [&](const Statement* stmt) -> const slang::ast::ForLoopStatement* {
      if (!stmt) {
        return nullptr;
      }
      const Statement* unwrapped = unwrapStatement(*stmt);
      if (!unwrapped) {
        return nullptr;
      }
      if (unwrapped->kind == slang::ast::StatementKind::ForLoop) {
        return &unwrapped->as<slang::ast::ForLoopStatement>();
      }
      if (unwrapped->kind == slang::ast::StatementKind::List) {
        for (const auto* nested : unwrapped->as<slang::ast::StatementList>().list) {
          if (const auto* forLoop = findForLoop(nested)) {
            return forLoop;
          }
        }
      }
      return nullptr;
    };

  const auto* forLoop = findForLoop(&proceduralBlock->getBody());
  if (!forLoop || forLoop->steps.size() != 1 || !forLoop->steps.front()) {
    return std::nullopt;
  }

  const Symbol* loopSymbol = nullptr;
  int64_t ignoredLoopValue = 0;
  std::string failureReason;
  if (!extractForLoopControl(*forLoop, loopSymbol, ignoredLoopValue, failureReason) ||
      !loopSymbol) {
    return std::nullopt;
  }

  detail::ForLoopStepExpressionTestResult result;
  result.loopValue = initialLoopValue;
  result.success = applyForLoopStepExpression(
    *forLoop->steps.front(),
    *loopSymbol,
    result.loopValue,
    result.failureReason);
  return result;
}

std::optional<detail::ForLoopStepExpressionTestResult>
SNLSVConstructorImpl::testApplyForLoopStepExpressionFromProceduralStatement(
  const std::string& sourceText,
  int64_t initialLoopValue) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Symbol* loopSymbol = nullptr;
  const slang::ast::ProceduralBlockSymbol* proceduralBlock = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (!loopSymbol &&
        (sym.kind == SymbolKind::Variable || sym.kind == SymbolKind::Net) &&
        sym.name == "i") {
      loopSymbol = &sym;
    }
    if (!proceduralBlock && sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlock = &sym.as<slang::ast::ProceduralBlockSymbol>();
    }
  }
  if (!loopSymbol || !proceduralBlock) {
    return std::nullopt;
  }

  std::function<const Expression*(const Statement*)> findStatementExpression =
    [&](const Statement* stmt) -> const Expression* {
      if (!stmt) {
        return nullptr;
      }
      const Statement* unwrapped = unwrapStatement(*stmt);
      if (!unwrapped) {
        return nullptr;
      }
      if (unwrapped->kind == slang::ast::StatementKind::ExpressionStatement) {
        return &unwrapped->as<slang::ast::ExpressionStatement>().expr;
      }
      if (unwrapped->kind == slang::ast::StatementKind::List) {
        for (const auto* nested : unwrapped->as<slang::ast::StatementList>().list) {
          if (const auto* expr = findStatementExpression(nested)) {
            return expr;
          }
        }
      }
      return nullptr;
    };

  const auto* stepExpr = findStatementExpression(&proceduralBlock->getBody());
  if (!stepExpr) {
    return std::nullopt;
  }

  detail::ForLoopStepExpressionTestResult result;
  result.loopValue = initialLoopValue;
  result.success = applyForLoopStepExpression(
    *stepExpr,
    *loopSymbol,
    result.loopValue,
    result.failureReason);
  return result;
}

std::optional<detail::ForLoopStepExpressionTestResult>
SNLSVConstructorImpl::testApplyConstantCompoundForLoopOperator(
  const std::string& opText,
  int64_t initialLoopValue,
  int64_t rhsValue) const {
  std::optional<slang::ast::BinaryOperator> op;
  if (opText == "+") {
    op = slang::ast::BinaryOperator::Add;
  } else if (opText == "-") {
    op = slang::ast::BinaryOperator::Subtract;
  } else if (opText == "*") {
    op = slang::ast::BinaryOperator::Multiply;
  } else if (opText == "/") {
    op = slang::ast::BinaryOperator::Divide;
  }
  if (!op) {
    return std::nullopt;
  }

  detail::ForLoopStepExpressionTestResult result;
  result.loopValue = initialLoopValue;
  result.success = applyConstantCompoundForLoopOperator(
    *op,
    rhsValue,
    result.loopValue,
    result.failureReason);
  return result;
}

std::optional<bool> SNLSVConstructorImpl::testConvertConstantToIntegerFromAssignRhs(
  const std::string& sourceText) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  const Expression* rhsExpr = nullptr;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpr = &assignment.as<slang::ast::AssignmentExpression>().right();
    } else {
      rhsExpr = &assignment;
    }
    break;
  }
  if (!rhsExpr) {
    return std::nullopt;
  }

  const auto* stripped = stripConversions(*rhsExpr);
  if (!stripped) {
    return std::nullopt;
  }

  const slang::ConstantValue* constant = stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  if ((!constant || !constant->isInteger()) && stripped->getSymbolReference()) {
    slang::ast::EvalContext evalContext(*stripped->getSymbolReference());
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant) {
      constant = &evaluatedConstant;
    }
  }
  if (!constant) {
    return std::nullopt;
  }

  const auto* original = constant;
  slang::ConstantValue convertedConstant;
  const auto converted = convertConstantToIntegerIfNeeded(constant, convertedConstant);
  return converted && constant != original;
}

std::optional<std::string> SNLSVConstructorImpl::testAppendSignedConstantBits(
  int64_t value,
  size_t targetWidth) {
  auto* db = NLUniverse::getTopDB();
  if (!db) {
    auto* universe = NLUniverse::get();
    if (universe) {
      for (auto* candidate : universe->getUserDBs()) {
        db = candidate;
        break;
      }
    }
  }
  if (!db) {
    return std::nullopt;
  }
  auto* detailLibrary = NLLibrary::create(db);
  auto* detailDesign = SNLDesign::create(detailLibrary);

  std::vector<SNLBitNet*> bits;
  appendSignedConstantBits(detailDesign, value, targetWidth, bits);
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(detailDesign, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(detailDesign, true));
  std::string result;
  result.reserve(bits.size());
  for (auto* bit : bits) {
    if (bit == const0) {
      result.push_back('0');
    } else if (bit == const1) {
      result.push_back('1');
    } else {
      result.push_back('?');
    }
  }
  return result;
}

std::optional<bool> SNLSVConstructorImpl::testSameExpressionStructureFromContinuousAssignRhsPair(
  const std::string& sourceText) const {
  auto syntaxTree = slang::syntax::SyntaxTree::fromText(sourceText);
  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(syntaxTree);
  if (getCompilationFailureDetails(*compilation)) {
    return std::nullopt;
  }

  const auto& root = compilation->getRoot();
  if (root.topInstances.empty()) {
    return std::nullopt;
  }

  std::vector<const Expression*> rhsExpressions;
  for (const auto& sym : root.topInstances.front()->body.members()) {
    if (sym.kind != SymbolKind::ContinuousAssign) {
      continue;
    }
    const auto& assignment = sym.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
    if (assignment.kind == slang::ast::ExpressionKind::Assignment) {
      rhsExpressions.push_back(
        &assignment.as<slang::ast::AssignmentExpression>().right());
    } else {
      rhsExpressions.push_back(&assignment);
    }
  }
  if (rhsExpressions.size() < 2) {
    return std::nullopt;
  }
  return sameExpressionStructure(rhsExpressions[0], rhsExpressions[1]);
}

std::vector<bool> SNLSVConstructorImpl::testEncodeSignedInt64ConstantBits(
  int64_t signedValue,
  size_t targetWidth) const {
  std::vector<bool> encodedBits;
  encodeSignedInt64ConstantBits(signedValue, targetWidth, encodedBits);
  return encodedBits;
}

std::string SNLSVConstructorImpl::testFormatAssignmentLHSResolutionFailureReason(
  bool hasLhsNet,
  const std::string& lhsDescription,
  const std::string& failureReason) const {
  return formatAssignmentLHSResolutionFailureReason(
    hasLhsNet,
    lhsDescription,
    failureReason);
}

std::string SNLSVConstructorImpl::testFormatSequentialConcatLeafFailureReason(
  const std::string& lhsDescription,
  const std::string& leafFailureReason) const {
  return formatSequentialConcatLeafFailureReason(lhsDescription, leafFailureReason);
}

std::string SNLSVConstructorImpl::testFormatDescribedFailure(
  const std::string& prefix,
  const std::string& description) const {
  return formatDescribedFailure(prefix, description);
}

std::string SNLSVConstructorImpl::testFormatQuotedDescriptionFailure(
  const std::string& prefix,
  const std::string& description) const {
  return formatQuotedDescriptionFailure(prefix, description);
}

bool SNLSVConstructorImpl::testCheckCombinationalBlockCycles(
  SNLDesign* design, NLID::DesignObjectID firstInstanceID, std::string& reason) const {
  return checkCombinationalBlockCycles(design, firstInstanceID, reason);
}

bool SNLSVConstructorImpl::testTryCollapseAnonymousAssignAlias(SNLInstance* assignInstance) {
  return tryCollapseAnonymousAssignAlias(assignInstance);
}

void SNLSVConstructorImpl::testBindLiveASTLink(NLObject* object, const Symbol& symbol) {
  bindLiveASTLink(object, symbol);
}

detail::InferredMemoryGuardDefaults SNLSVConstructorImpl::testDefaultInferredMemoryGuardDefaults() const {
  InferredMemoryGuard defaults;
  detail::InferredMemoryGuardDefaults result;
  result.kind = static_cast<int>(defaults.kind);
  result.polarity = defaults.polarity;
  result.exprNull = defaults.expr == nullptr;
  result.caseExprNull = defaults.caseExpr == nullptr;
  result.caseStmtNull = defaults.caseStmt == nullptr;
  result.caseItemNull = defaults.caseItem == nullptr;
  result.hasSourceRange = defaults.sourceRange.has_value();
  return result;
}
// LCOV_EXCL_STOP

}  // namespace naja::NL::svconstructor

namespace naja::NL::detail {

using namespace svconstructor;

// LCOV_EXCL_START
std::optional<std::string> testSVConstructorGetSourceExcerpt(
  const SourceExcerptTestOptions& options) {
  slang::SourceManager sourceManager;
  const auto primaryBuffer = [&]() {
    if (!options.preserveRawBufferSize) {
      return sourceManager.assignText("excerpt_source.sv", options.sourceText);
    }
    slang::SmallVector<char> rawBuffer;
    rawBuffer.insert(rawBuffer.end(), options.sourceText.begin(), options.sourceText.end());
    return sourceManager.assignBuffer("excerpt_source.sv", std::move(rawBuffer));
  }();
  const auto anchorBuffer =
    sourceManager.assignText("excerpt_anchor.sv", "module anchor; endmodule\n");
  auto anchorTree = slang::syntax::SyntaxTree::fromBuffer(anchorBuffer, sourceManager);

  auto compilation = std::make_unique<slang::ast::Compilation>();
  compilation->addSyntaxTree(anchorTree);

  auto makeLocation = [](slang::BufferID buffer,
                         const std::optional<size_t>& offset) -> slang::SourceLocation {
    if (!offset) {
      return {};
    }
    return {buffer, *offset};
  };

  auto start = makeLocation(primaryBuffer.id, options.startOffset);
  auto end = makeLocation(primaryBuffer.id, options.endOffset);
  if (options.useAlternateEndBuffer && options.endOffset) {
    const auto alternateBuffer =
      sourceManager.assignText("excerpt_alternate.sv", options.sourceText.empty() ? "x" : "alt");
    end = slang::SourceLocation(alternateBuffer.id, *options.endOffset);
  }

  SNLSVConstructor::ConstructOptions constructOptions;
  SNLSVConstructorImpl impl(nullptr, constructOptions);
  return impl.testGetSourceExcerpt(
    std::move(compilation),
    slang::SourceRange(start, end),
    options.maxLength);
}

std::string testSVConstructorFormatReasonWithSourceExcerptNoRange(
  const std::string& reason) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFormatReasonWithSourceExcerpt(reason, std::nullopt);
}

bool testSVConstructorTryPowerInt64(
  int64_t base,
  int64_t exponent,
  int64_t& value) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testTryPowerInt64(base, exponent, value);
}

InferredMemoryGuardDefaults testSVConstructorDefaultInferredMemoryGuard() {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testDefaultInferredMemoryGuardDefaults();
}

std::optional<std::vector<int32_t>> testSVConstructorCollectIndexedRangeElementIndices(
  int32_t startIndex,
  int32_t sliceWidth,
  bool indexedDown) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testCollectIndexedRangeElementIndices(startIndex, sliceWidth, indexedDown);
}

std::optional<size_t> testSVConstructorResolveFixedUnpackedArraySelectionBitCountFromAssignRhs(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveFixedUnpackedArraySelectionBitCountFromAssignRhs(sourceText);
}

std::vector<bool> testSVConstructorEncodeUnsignedProductBits(
  uint64_t leftValue,
  uint64_t rightValue,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testEncodeUnsignedProductBits(leftValue, rightValue, targetWidth);
}

std::optional<std::string> testSVConstructorCreatePowerOfTwoBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testCreatePowerOfTwoBitsFromAssignRhs(sourceText, targetWidth);
}

std::optional<size_t> testSVConstructorResolveWildcardPatternWidthFallback(
  const std::optional<size_t>& directWidth,
  bool canonicalIntegral,
  int32_t bitWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveWildcardPatternWidthFallback(
    directWidth,
    canonicalIntegral,
    bitWidth);
}

std::optional<std::string> testSVConstructorResolveWildcardCaseItemPatternFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth,
  bool signExtend) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveWildcardCaseItemPatternFromAssignRhs(
    sourceText,
    targetWidth,
    signExtend);
}

std::optional<std::string> testSVConstructorResolveUnknownLiteralBitsAsZeroFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveUnknownLiteralBitsAsZeroFromAssignRhs(sourceText, targetWidth);
}

std::optional<std::string> testSVConstructorResolveExpressionBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveExpressionBitsFromAssignRhs(sourceText, targetWidth);
}

std::optional<size_t> testSVConstructorResolveAssignmentLHSBitsFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveAssignmentLHSBitsFromAssignLhs(sourceText, allowConcatenation);
}

std::optional<ResolveAssignmentLHSBitsTestResult>
testSVConstructorResolveAssignmentLHSBitsResultFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveAssignmentLHSBitsResultFromAssignLhs(
    sourceText,
    allowConcatenation);
}

std::optional<ResolveAssignmentLHSBitsTestResult>
testSVConstructorResolveAssignmentLHSBitsReportedFailureFromAssignLhs(
  const std::string& sourceText,
  bool allowConcatenation) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveAssignmentLHSBitsReportedFailureFromAssignLhs(
    sourceText,
    allowConcatenation);
}

std::optional<std::string> testSVConstructorResolveConstantExpressionBitsFromAssignRhs(
  const std::string& sourceText,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testResolveConstantExpressionBitsFromAssignRhs(sourceText, targetWidth);
}

std::optional<FindTimedStatementTestResult> testSVConstructorFindTimedStatementFromProceduralBlock(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFindTimedStatementFromProceduralBlock(sourceText);
}

std::optional<CollectDirectAssignmentsTestResult>
testSVConstructorCollectDirectAssignmentsFromProceduralBlock(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testCollectDirectAssignmentsFromProceduralBlock(sourceText);
}

std::optional<SingleLHSFallbackPathMaxTestResult>
testSVConstructorGetSingleLHSFallbackPathAssignmentMaxFromProceduralBlock(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testGetSingleLHSFallbackPathAssignmentMaxFromProceduralBlock(sourceText);
}

std::optional<ProceduralReplayEnvMergeTestResult>
testSVConstructorMergeProceduralReplayEnvs() {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testMergeProceduralReplayEnvs();
}

bool testSVConstructorAutomaticLocalReplayLHSReuseEligibility(
  bool wholeLHS,
  bool automaticLocal,
  bool hasReplayBits) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testAutomaticLocalReplayLHSReuseEligibility(
    wholeLHS,
    automaticLocal,
    hasReplayBits);
}

std::optional<ActiveForLoopConstantHelpersTestResult>
testSVConstructorActiveForLoopConstantHelpers() {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testActiveForLoopConstantHelpers();
}

std::optional<ForLoopStepExpressionTestResult>
testSVConstructorApplyForLoopStepExpressionFromForLoop(
  const std::string& sourceText,
  int64_t initialLoopValue) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testApplyForLoopStepExpressionFromForLoop(sourceText, initialLoopValue);
}

std::optional<ForLoopStepExpressionTestResult>
testSVConstructorApplyForLoopStepExpressionFromProceduralStatement(
  const std::string& sourceText,
  int64_t initialLoopValue) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testApplyForLoopStepExpressionFromProceduralStatement(
    sourceText,
    initialLoopValue);
}

std::optional<ForLoopStepExpressionTestResult>
testSVConstructorApplyConstantCompoundForLoopOperator(
  const std::string& opText,
  int64_t initialLoopValue,
  int64_t rhsValue) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testApplyConstantCompoundForLoopOperator(opText, initialLoopValue, rhsValue);
}

std::optional<bool> testSVConstructorConvertConstantToIntegerFromAssignRhs(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testConvertConstantToIntegerFromAssignRhs(sourceText);
}

std::optional<std::string> testSVConstructorAppendSignedConstantBits(
  int64_t value,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testAppendSignedConstantBits(value, targetWidth);
}

std::optional<bool> testSVConstructorSameExpressionStructureFromContinuousAssignRhsPair(
  const std::string& sourceText) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testSameExpressionStructureFromContinuousAssignRhsPair(sourceText);
}

std::vector<bool> testSVConstructorEncodeSignedInt64ConstantBits(
  int64_t value,
  size_t targetWidth) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testEncodeSignedInt64ConstantBits(value, targetWidth);
}

std::string testSVConstructorFormatAssignmentLHSResolutionFailureReason(
  bool hasLhsNet,
  const std::string& lhsDescription,
  const std::string& failureReason) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFormatAssignmentLHSResolutionFailureReason(
    hasLhsNet,
    lhsDescription,
    failureReason);
}

std::string testSVConstructorFormatSequentialConcatLeafFailureReason(
  const std::string& lhsDescription,
  const std::string& leafFailureReason) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFormatSequentialConcatLeafFailureReason(
    lhsDescription,
    leafFailureReason);
}

std::string testSVConstructorFormatDescribedFailure(
  const std::string& prefix,
  const std::string& description) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFormatDescribedFailure(prefix, description);
}

std::string testSVConstructorFormatQuotedDescriptionFailure(
  const std::string& prefix,
  const std::string& description) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(nullptr, options);
  return impl.testFormatQuotedDescriptionFailure(prefix, description);
}

bool testSVConstructorCheckCombinationalBlockCycles(
  SNLDesign* design, NLID::DesignObjectID firstInstanceID, std::string& reason) {
  SNLSVConstructor::ConstructOptions options;
  SNLSVConstructorImpl impl(design->getLibrary(), options);
  return impl.testCheckCombinationalBlockCycles(design, firstInstanceID, reason);
}

bool testSVConstructorTryCollapseAnonymousAssignAlias(
  SNLInstance* assignInstance,
  const Symbol* associatedSymbol) {
  SNLSVConstructor::ConstructOptions options;
  options.keepASTLink = associatedSymbol != nullptr;
  SNLSVConstructorImpl impl(
    assignInstance ? assignInstance->getLibrary() : nullptr,
    options);
  if (assignInstance && associatedSymbol) {
    auto* assignInput = assignInstance->getInstTerm(NLDB0::getAssignInput());
    if (assignInput && assignInput->getNet()) {
      impl.testBindLiveASTLink(assignInput->getNet(), *associatedSymbol);
    }
  }
  return impl.testTryCollapseAnonymousAssignAlias(assignInstance);
}
// LCOV_EXCL_STOP

}  // namespace naja::NL::detail
#endif
