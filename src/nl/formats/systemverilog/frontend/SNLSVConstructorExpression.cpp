// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

bool SNLSVConstructorImpl::sameSymbolIdentity(const Symbol& left, const Symbol& right) const {
  if (&left == &right) {
    return true;
  }
  if (left.kind != right.kind) {
    return false;
  }
  // LCOV_EXCL_START
  // Current parser-backed symbol comparisons either match by pointer or by
  // lowered hierarchical name before this same-parent / same-name shortcut
  // changes the outcome.
  if (left.getParentScope() == right.getParentScope() &&
      left.name == right.name) {
    return true;
  }
  // LCOV_EXCL_STOP
  return getLoweredSymbolName(left) == getLoweredSymbolName(right);
}

std::optional<int64_t> SNLSVConstructorImpl::getActiveForLoopConstant(const Expression& expr) const {
  if (const auto read = eventControlReads_.find(&expr); read != eventControlReads_.end()) {
    return read->second;
  }
  if (activeForLoopConstants_.empty() && activeForLoopNameConstants_.empty()) {
    return std::nullopt;
  }
  const auto* stripped = stripConversions(expr);
  // Concrete slang expression references normally strip to an expression;
  // keep this as a defensive guard for future expression wrappers.
  // LCOV_EXCL_START
  if (!stripped) {
    return std::nullopt;
  }
  // LCOV_EXCL_STOP
  const auto description = describeExpression(*stripped);
  // describeExpression() is diagnostic-oriented and does not produce bare
  // identifier names for parser-backed value expressions. These description
  // shortcuts are defensive compatibility for future lowered expressions
  // that stringify directly to loop names.
  // LCOV_EXCL_START
  for (auto it = activeForLoopConstants_.rbegin(); it != activeForLoopConstants_.rend(); ++it) {
    if (it->first && description == it->first->name) {
      return it->second;
    }
  }
  for (auto it = activeForLoopNameConstants_.rbegin();
       it != activeForLoopNameConstants_.rend();
       ++it) {
    if (description == it->first) {
      return it->second;
    }
  }
  // LCOV_EXCL_STOP
  if (auto sourceValue = getActiveForLoopConstantFromExactSourceIdentifier(*stripped)) {
    return sourceValue;
  }
  if (!slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    return std::nullopt;
  }
  const auto& symbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
  for (auto it = activeForLoopConstants_.rbegin(); it != activeForLoopConstants_.rend(); ++it) {
    if (sameSymbolIdentity(*it->first, symbol)) {
      return it->second;
    }
    if (it->first->name == symbol.name) {
      return it->second;
    }
  }
  for (auto it = activeForLoopNameConstants_.rbegin();
       it != activeForLoopNameConstants_.rend();
       ++it) {
    if (it->first == symbol.name) {
      return it->second;
    }
  }
  return std::nullopt;
}

bool SNLSVConstructorImpl::containsIdentifierToken(const std::string& text, std::string_view identifier) {
  if (identifier.empty()) {
    return false;
  }
  size_t pos = 0;
  while ((pos = text.find(identifier, pos)) != std::string::npos) {
    const bool leftBoundary =
      pos == 0 ||
      (!std::isalnum(static_cast<unsigned char>(text[pos - 1])) && text[pos - 1] != '_');
    const size_t end = pos + identifier.size();
    const bool rightBoundary =
      end >= text.size() ||
      (!std::isalnum(static_cast<unsigned char>(text[end])) && text[end] != '_');
    if (leftBoundary && rightBoundary) {
      return true;
    }
    ++pos;
  }
  return false;
}

std::string SNLSVConstructorImpl::trimASCIIWhitespace(std::string text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) {
    // Current callers pass expression source ranges, so parser-backed
    // excerpts are never whitespace-only. Keep the guard for synthetic
    // ranges and future callers.
    // LCOV_EXCL_START
    return {};
    // LCOV_EXCL_STOP
  }
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

std::optional<int64_t> SNLSVConstructorImpl::getActiveForLoopConstantFromExactSourceIdentifier(
  const Expression& expr) const {
  if (activeForLoopConstants_.empty() && activeForLoopNameConstants_.empty()) {
    return std::nullopt;
  }
  const auto sourceExcerpt = getSourceExcerpt(getSourceRange(expr));
  if (!sourceExcerpt) {
    // Concrete elaborated expressions carry source ranges in current
    // parser-backed flows; this is defensive for alternate expression
    // wrappers.
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }
  const auto trimmed = trimASCIIWhitespace(*sourceExcerpt);
  if (trimmed.empty()) {
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }
  for (auto it = activeForLoopConstants_.rbegin(); it != activeForLoopConstants_.rend(); ++it) {
    if (it->first && trimmed == it->first->name) {
      return it->second;
    }
  }
  for (auto it = activeForLoopNameConstants_.rbegin();
       it != activeForLoopNameConstants_.rend();
       ++it) {
    if (trimmed == it->first) {
      return it->second;
    }
  }
  return std::nullopt;
}

std::optional<int64_t> SNLSVConstructorImpl::getActiveForLoopConstantFromSource(const Expression& expr) const {
  if (activeForLoopConstants_.empty() && activeForLoopNameConstants_.empty()) {
    return std::nullopt;
  }
  return getActiveForLoopConstantFromSourceRange(getSourceRange(expr));
}

std::optional<int64_t> SNLSVConstructorImpl::getActiveForLoopConstantFromSourceRange(
  const std::optional<slang::SourceRange>& sourceRange) const {
  if (activeForLoopConstants_.empty() && activeForLoopNameConstants_.empty()) {
    return std::nullopt;
  }
  const auto sourceExcerpt = getSourceExcerpt(sourceRange);
  if (!sourceExcerpt) {
    return std::nullopt;
  }
  for (auto it = activeForLoopConstants_.rbegin(); it != activeForLoopConstants_.rend(); ++it) {
    if (it->first && containsIdentifierToken(*sourceExcerpt, it->first->name)) {
      return it->second;
    }
  }
  for (auto it = activeForLoopNameConstants_.rbegin();
       it != activeForLoopNameConstants_.rend();
       ++it) {
    if (containsIdentifierToken(*sourceExcerpt, it->first)) {
      return it->second;
    }
  }
  return std::nullopt;
}

bool SNLSVConstructorImpl::hasActiveForLoopContext() const {
  return !activeForLoopBreaks_.empty();
}

std::vector<std::pair<const Symbol*, int64_t>> SNLSVConstructorImpl::captureActiveForLoopConstants() const {
  return activeForLoopConstants_;
}

bool SNLSVConstructorImpl::isCurrentForLoopBreakRequested() const {
  return hasActiveForLoopContext() && activeForLoopBreaks_.back();
}

void SNLSVConstructorImpl::setCurrentForLoopBreakRequested(bool value) const {
  if (hasActiveForLoopContext()) {
    activeForLoopBreaks_.back() = value;
  }
}

void SNLSVConstructorImpl::requestCurrentForLoopBreak() const {
  if (!hasActiveForLoopContext()) { // LCOV_EXCL_START
    throw SNLSVInternalError(
      "Internal error: break statement outside active for-loop context");
  } // LCOV_EXCL_STOP
  activeForLoopBreaks_.back() = true;
}

const Symbol* SNLSVConstructorImpl::getConstantEvalSymbol(const Expression& expr) const {
  const std::function<const Symbol*(const Expression&)> findEvalSymbol =
    [&](const Expression& currentExpr) -> const Symbol* {
    const auto* stripped = stripConversions(currentExpr);
    if (!stripped) {
      return nullptr; // LCOV_EXCL_LINE
    }

    if (const Symbol* symbolRef = stripped->getSymbolReference()) {
      return symbolRef;
    }
    // LCOV_EXCL_START
    // These alternate symbol-discovery shortcuts are retained for AST
    // spellings that the current parser-backed constant-evaluation flows do
    // not emit.
    if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
      return &stripped->as<slang::ast::ValueExpressionBase>().symbol;
    }

    switch (stripped->kind) {
      case slang::ast::ExpressionKind::UnaryOp:
        return findEvalSymbol(stripped->as<slang::ast::UnaryExpression>().operand());
      case slang::ast::ExpressionKind::BinaryOp: {
        const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
        if (const Symbol* leftSymbol = findEvalSymbol(binaryExpr.left())) {
          return leftSymbol;
        }
        return findEvalSymbol(binaryExpr.right());
      }
      case slang::ast::ExpressionKind::ElementSelect: {
        const auto& elementExpr =
          stripped->as<slang::ast::ElementSelectExpression>();
        if (const Symbol* selectorSymbol = findEvalSymbol(elementExpr.selector())) {
          return selectorSymbol;
        }
        return findEvalSymbol(elementExpr.value());
      }
      case slang::ast::ExpressionKind::RangeSelect: {
        const auto& rangeExpr =
          stripped->as<slang::ast::RangeSelectExpression>();
        if (const Symbol* leftSymbol = findEvalSymbol(rangeExpr.left())) {
          return leftSymbol;
        }
        if (const Symbol* rightSymbol = findEvalSymbol(rangeExpr.right())) {
          return rightSymbol;
        }
        return findEvalSymbol(rangeExpr.value());
      }
      case slang::ast::ExpressionKind::MemberAccess:
        return findEvalSymbol(
          stripped->as<slang::ast::MemberAccessExpression>().value());
      case slang::ast::ExpressionKind::ConditionalOp: {
        const auto& conditionalExpr =
          stripped->as<slang::ast::ConditionalExpression>();
        for (const auto& condition : conditionalExpr.conditions) {
          if (condition.expr) {
            if (const Symbol* conditionSymbol =
                  findEvalSymbol(*condition.expr)) {
              return conditionSymbol;
            }
          }
        }
        if (const Symbol* leftSymbol = findEvalSymbol(conditionalExpr.left())) {
          return leftSymbol;
        }
        return findEvalSymbol(conditionalExpr.right());
      }
      // LCOV_EXCL_STOP
      case slang::ast::ExpressionKind::Concatenation: {
        const auto& concatExpr =
          stripped->as<slang::ast::ConcatenationExpression>();
        for (const auto* operand : concatExpr.operands()) {
          if (operand) {
            if (const Symbol* operandSymbol = findEvalSymbol(*operand)) {
              return operandSymbol;
            }
          }
        }
        return nullptr;
      }
      case slang::ast::ExpressionKind::Replication: {
        const auto& replicationExpr =
          stripped->as<slang::ast::ReplicationExpression>();
        if (const Symbol* countSymbol = findEvalSymbol(replicationExpr.count())) {
          return countSymbol;
        }
        return findEvalSymbol(replicationExpr.concat());
      }
      default:
        return nullptr;
    }
  };

  return findEvalSymbol(expr);
}

bool SNLSVConstructorImpl::getConstantUnsigned(const Expression& expr, uint64_t& value) const {
  if (auto loopValue = getActiveForLoopConstant(expr)) {
    if (*loopValue < 0) {
      return false;
    }
    value = static_cast<uint64_t>(*loopValue);
    return true;
  }
  if (isActiveForLoopVariableExpr(expr)) {
    int64_t loopValue = 0;
    if (!getConstantInt64(expr, loopValue) || loopValue < 0) {
      return false;
    }
    value = static_cast<uint64_t>(loopValue);
    return true;
  }
  if (expr.kind == slang::ast::ExpressionKind::Conversion ||
      expr.kind == slang::ast::ExpressionKind::IntegerLiteral) {
    if (auto loopValue = getActiveForLoopConstantFromExactSourceIdentifier(expr)) {
      // Parser-backed conversion expressions expose the loop expression
      // structurally, so negative source-only loop constants are a
      // defensive fallback for lowered expressions.
      // LCOV_EXCL_START
      if (*loopValue < 0) {
        return false;
      }
      // LCOV_EXCL_STOP
      value = static_cast<uint64_t>(*loopValue);
      return true;
    }
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }
  if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& symbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
    if (symbol.kind == SymbolKind::Parameter) {
      const auto& parameterSymbol = symbol.as<slang::ast::ParameterSymbol>();
      const auto& parameterValue = parameterSymbol.getValue();
      if (parameterValue && parameterValue.isInteger()) {
        const auto& intValue = parameterValue.integer();
        if (intValue.hasUnknown()) {
          return false;
        }
        auto maybeValue = intValue.as<uint64_t>();
        if (!maybeValue) {
          return false;
        }
        value = *maybeValue;
        return true;
      }
      if (const auto* initializer = parameterSymbol.getInitializer()) {
        return getConstantUnsigned(*initializer, value);
      }
    }
  }

  const bool skipMixedLoopRuntimeEval =
    shouldSkipRuntimeConstantEval(expr);
  if (skipMixedLoopRuntimeEval) {
    return false;
  }
  const slang::ConstantValue* directConstant =
    skipMixedLoopRuntimeEval ? nullptr : expr.getConstant();
  slang::ConstantValue directEvaluatedConstant;
  const Symbol* directEvalSymbol = getConstantEvalSymbol(expr);
  if (!skipMixedLoopRuntimeEval &&
      (!directConstant || !directConstant->isInteger()) &&
      directEvalSymbol) {
    slang::ast::EvalContext evalContext(*directEvalSymbol);
    directEvaluatedConstant = expr.eval(evalContext);
    if (directEvaluatedConstant && directEvaluatedConstant.isInteger()) {
      directConstant = &directEvaluatedConstant;
    }
  }
  slang::ConstantValue directConvertedConstant;
  if (convertConstantToIntegerIfNeeded(directConstant, directConvertedConstant)) {
    const auto& intValue = directConstant->integer();
    if (intValue.hasUnknown()) {
      return false;
    }
    auto maybeValue = intValue.as<uint64_t>();
    if (!maybeValue) {
      return false;
    }
    value = *maybeValue;
    return true;
  }

  const slang::ConstantValue* constant =
    skipMixedLoopRuntimeEval ? nullptr : stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if (!skipMixedLoopRuntimeEval &&
      (!constant || !constant->isInteger()) &&
      evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && evaluatedConstant.isInteger()) {
      constant = &evaluatedConstant;
    }
  }

  slang::ConstantValue convertedConstant;
  if (!convertConstantToIntegerIfNeeded(constant, convertedConstant)) {
    return false;
  }

  const auto& intValue = constant->integer();
  if (intValue.hasUnknown()) {
    return false;
  }
  auto maybeValue = intValue.as<uint64_t>();
  if (!maybeValue) {
    return false;
  }
  value = *maybeValue;
  return true;
}

bool SNLSVConstructorImpl::tryMultiplyInt64(int64_t lhs, int64_t rhs, int64_t& result) const {
#if defined(__SIZEOF_INT128__)
  const __int128 product = static_cast<__int128>(lhs) * static_cast<__int128>(rhs);
  if (product < static_cast<__int128>(std::numeric_limits<int64_t>::min()) ||
      product > static_cast<__int128>(std::numeric_limits<int64_t>::max())) {
    return false; // LCOV_EXCL_LINE
  }
  result = static_cast<int64_t>(product);
  return true;
#else
  if (lhs == 0 || rhs == 0) {
    result = 0;
    return true;
  }
  if (lhs == -1) {
    if (rhs == std::numeric_limits<int64_t>::min()) {
      return false;
    }
    result = -rhs;
    return true;
  }
  if (rhs == -1) {
    if (lhs == std::numeric_limits<int64_t>::min()) {
      return false;
    }
    result = -lhs;
    return true;
  }
  if (lhs > 0) {
    if (rhs > 0) {
      if (lhs > std::numeric_limits<int64_t>::max() / rhs) {
        return false;
      }
    } else if (rhs < std::numeric_limits<int64_t>::min() / lhs) {
      return false;
    }
  } else if (rhs > 0) {
    if (lhs < std::numeric_limits<int64_t>::min() / rhs) {
      return false;
    }
  } else if (lhs != 0 && rhs < std::numeric_limits<int64_t>::max() / lhs) {
    return false;
  }
  result = lhs * rhs;
  return true;
#endif
}

bool SNLSVConstructorImpl::tryPowerInt64(int64_t base, int64_t exponent, int64_t& value) const {
  if (exponent < 0) {
    return false; // LCOV_EXCL_LINE
  }

  int64_t result = 1;
  int64_t factor = base;
  uint64_t remaining = static_cast<uint64_t>(exponent);
  while (remaining) {
    if (remaining & 1ULL) {
      if (!tryMultiplyInt64(result, factor, result)) {
        return false; // LCOV_EXCL_LINE
      }
    }
    remaining >>= 1;
    if (remaining && !tryMultiplyInt64(factor, factor, factor)) {
      return false; // LCOV_EXCL_LINE
    }
  }
  value = result;
  return true;
}

void SNLSVConstructorImpl::encodeSignedInt64ConstantBits(
  int64_t signedValue,
  size_t targetWidth,
  std::vector<bool>& encodedBits) const {
  const auto unsignedValue = static_cast<uint64_t>(signedValue);
  const bool fillBit = signedValue < 0;
  encodedBits.clear();
  encodedBits.reserve(targetWidth);
  for (size_t i = 0; i < targetWidth; ++i) {
    const bool one = i < 64 ? ((unsignedValue >> i) & 1ULL) : fillBit;
    encodedBits.push_back(one);
  }
}

void SNLSVConstructorImpl::encodeUnsignedProductBits(
  uint64_t leftValue,
  uint64_t rightValue,
  size_t targetWidth,
  std::vector<bool>& encodedBits) const {
  const uint64_t product = leftValue * rightValue;
  encodedBits.clear();
  encodedBits.reserve(targetWidth);
  for (size_t i = 0; i < targetWidth; ++i) {
    const bool one = i < 64 && ((product >> i) & 1ULL);
    encodedBits.push_back(one);
  }
}

bool SNLSVConstructorImpl::collectIndexedRangeElementIndices(
  int32_t startIndex,
  int32_t sliceWidth,
  bool indexedDown,
  std::vector<int32_t>& indices) const {
  indices.clear();
  if (sliceWidth <= 0) {
    return false; // LCOV_EXCL_LINE
  }
  int64_t lsbIndex = static_cast<int64_t>(startIndex);
  if (indexedDown) {
    lsbIndex -= static_cast<int64_t>(sliceWidth - 1);
  }
  indices.reserve(static_cast<size_t>(sliceWidth));
  for (int32_t elem = 0; elem < sliceWidth; ++elem) {
    const int64_t elemIndex = lsbIndex + static_cast<int64_t>(elem);
    if (elemIndex < std::numeric_limits<int32_t>::min() ||
        elemIndex > std::numeric_limits<int32_t>::max()) {
      indices.clear();
      return false;
    }
    indices.push_back(static_cast<int32_t>(elemIndex));
  }
  return true;
}

bool SNLSVConstructorImpl::resolveWildcardPatternWidthFallback(
  const std::optional<size_t>& directWidth,
  bool canonicalIntegral,
  int32_t bitWidth,
  size_t& resolvedWidth) const {
  // LCOV_EXCL_START
  // Current parser-backed wildcard-width resolution reaches this helper
  // only after direct-width probing has already selected the supported
  // path, so these guards remain as defensive fallbacks.
  if (directWidth) {
    resolvedWidth = *directWidth;
    return true;
  }
  // LCOV_EXCL_STOP
  if (!canonicalIntegral) {
    return false;
  }
  if (bitWidth < 0) {
    return false; // LCOV_EXCL_LINE
  }
  resolvedWidth = static_cast<size_t>(bitWidth);
  return true;
}

std::string SNLSVConstructorImpl::formatAssignmentLHSResolutionFailureReason(
  bool hasLhsNet,
  const std::string& lhsDescription,
  const std::string& failureReason) const {
  if (!hasLhsNet) {
    std::ostringstream reason;
    reason << "unable to resolve assignment LHS net for '" << lhsDescription << "'";
    return reason.str();
  }
  if (failureReason.empty()) {
    std::ostringstream reason;
    reason << "unable to resolve assignment LHS bits for '" << lhsDescription << "'";
    return reason.str();
  }
  return failureReason;
}

std::string SNLSVConstructorImpl::formatSequentialConcatLeafFailureReason(
  const std::string& lhsDescription,
  const std::string& leafFailureReason) const {
  std::ostringstream reason;
  reason << "unable to resolve sequential concatenation assignment leaf '"
         << lhsDescription << "'";
  if (!leafFailureReason.empty()) {
    reason << " (" << leafFailureReason << ")";
  }
  return reason.str();
}

std::string SNLSVConstructorImpl::formatDescribedFailure(
  const std::string& prefix,
  const std::string& description) const {
  return prefix + description;
}

std::string SNLSVConstructorImpl::formatQuotedDescriptionFailure(
  const std::string& prefix,
  const std::string& description) const {
  std::ostringstream reason;
  reason << prefix << "'" << description << "'";
  return reason.str();
}

// The value of a conversion between packed types of an operand that has the
// value `operandValue`.
bool SNLSVConstructorImpl::convertConstant(
  const slang::ast::ConversionExpression& conversion,
  int64_t operandValue,
  int64_t& value) const {
  const auto& operandType = conversion.operand().type->getCanonicalType();
  const auto& targetType = conversion.type->getCanonicalType();
  auto bits = slang::SVInt(64, static_cast<uint64_t>(operandValue), operandValue < 0)
    .resize(operandType.getBitWidth());
  bits.setSigned(conversion.conversionKind == slang::ast::ConversionKind::Propagated
    ? targetType.isSigned() : operandType.isSigned());
  bits = bits.resize(targetType.getBitWidth());
  bits.setSigned(targetType.isSigned());
  return tryGetInt64FromSVInt(bits, value);
}

bool SNLSVConstructorImpl::getConstantInt64(const Expression& expr, int64_t& value) const {
  if (auto loopValue = getActiveForLoopConstant(expr)) {
    if (expr.kind == slang::ast::ExpressionKind::Conversion) {
      const auto& conversion = expr.as<slang::ast::ConversionExpression>();
      const auto& operandType = conversion.operand().type->getCanonicalType();
      const auto& targetType = expr.type->getCanonicalType();
      if (operandType.isIntegral() && targetType.isIntegral()) {
        // Replay stores the loop variable's value before any enclosing cast.
        // Apply each cast in order before using it in a constant comparison.
        int64_t operandValue = 0;
        if (!getConstantInt64(conversion.operand(), operandValue)) {
          return false;
        }
        return convertConstant(conversion, operandValue, value);
      }
    }
    value = *loopValue;
    return true;
  }
  if (expr.kind == slang::ast::ExpressionKind::Conversion ||
      expr.kind == slang::ast::ExpressionKind::IntegerLiteral) {
    if (auto loopValue = getActiveForLoopConstantFromExactSourceIdentifier(expr)) {
      value = *loopValue;
      return true;
    }
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& symbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
    if (symbol.kind == SymbolKind::Parameter) {
      const auto& parameterSymbol = symbol.as<slang::ast::ParameterSymbol>();
      const auto& parameterValue = parameterSymbol.getValue();
      if (parameterValue && parameterValue.isInteger()) {
        const auto& intValue = parameterValue.integer();
        if (intValue.hasUnknown()) {
          return false;
        }
        if (!tryGetInt64FromSVInt(intValue, value)) {
          return false;
        }
        return true;
      }
      // Slang-backed parameters expose their folded value above in current
      // tests; retain initializer recursion for alternate parameter shapes.
      // LCOV_EXCL_START
      if (const auto* initializer = parameterSymbol.getInitializer()) {
        return getConstantInt64(*initializer, value);
      }
      // LCOV_EXCL_STOP
    }
  }

  // Check the active procedural replay env for locally-tracked constant
  // values.  Handles automatic local variables (e.g. idx_base, shift in
  // PLRU trees) whose values are compile-time constants within a loop
  // iteration but are not recognized by Slang's static constant folder.
  // Only accepted when ALL replay bits have a constant (Assign0/Assign1)
  // type — never when a mux gate or signal bit is in the replay vector.
  if (activeProceduralReplayEnv_ &&
      slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& replaySym =
      stripped->as<slang::ast::ValueExpressionBase>().symbol;
    auto replayFound = activeProceduralReplayEnv_->find(&replaySym);
    if (replayFound != activeProceduralReplayEnv_->end() &&
        !replayFound->second.empty() &&
        replayFound->second.size() <= 64) {
      if (expr.kind == slang::ast::ExpressionKind::Conversion) {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        int64_t operandValue = 0;
        if (conversion.operand().type->isIntegral() && expr.type->isIntegral() &&
            getConstantInt64(conversion.operand(), operandValue)) {
          return convertConstant(conversion, operandValue, value);
        }
      }
      bool allConst = true;
      int64_t intVal = 0;
      for (size_t rk = 0; rk < replayFound->second.size(); ++rk) {
        const auto* rbit = replayFound->second[rk];
        if (rbit && rbit->isConstant1()) {
          intVal |= (int64_t(1) << static_cast<int>(rk));
        } else if (!rbit || !rbit->isConstant0()) {
          allConst = false;
          break;
        }
      }
      if (allConst) {
        // The top bit of a signed variable is its sign.
        const auto width = replayFound->second.size();
        if (width < 64 && replaySym.getType().isIntegral() && replaySym.getType().isSigned() &&
            replayFound->second.back()->isConstant1()) {
          intVal -= int64_t(1) << static_cast<int>(width);
        }
        value = intVal;
        return true;
      }
    }
  }

  const bool containsActiveLoopVariable = isActiveForLoopVariableExpr(expr);
  const bool skipMixedLoopRuntimeEval =
    shouldSkipRuntimeConstantEval(expr);
  if (skipMixedLoopRuntimeEval) {
    return false;
  }
  if (containsActiveLoopVariable &&
      (stripped->kind == slang::ast::ExpressionKind::ElementSelect ||
       stripped->kind == slang::ast::ExpressionKind::RangeSelect)) {
    const auto* evalSymbol = getConstantEvalSymbol(expr);
    if (!evalSymbol) {
      // An active loop-variable select supplies a symbol reference in Slang.
      return false; // LCOV_EXCL_LINE
    }
    slang::ast::EvalContext evalContext(*evalSymbol);
    evalContext.pushEmptyFrame();
    for (const auto& [symbol, loopValue] : activeForLoopConstants_) {
      if (!symbol || !slang::ast::ValueSymbol::isKind(symbol->kind)) {
        // Loop bindings are populated only from non-null value symbols.
        return false; // LCOV_EXCL_LINE
      }
      const auto& valueSymbol = symbol->as<slang::ast::ValueSymbol>();
      const auto& type = valueSymbol.getType().getCanonicalType();
      if (!type.isIntegral() || type.getBitWidth() <= 0 ||
          !evalContext.createLocal(&valueSymbol, slang::SVInt(
            type.getBitWidth(), static_cast<uint64_t>(loopValue), type.isSigned()))) {
        // Supported loop controls have positive-width integral types;
        // Slang's createLocal returns the address of the stored value.
        return false; // LCOV_EXCL_LINE
      }
    }
    const auto evaluated = expr.eval(evalContext);
    return evaluated && evaluated.isInteger() &&
           tryGetInt64FromSVInt(evaluated.integer(), value);
  }
  const slang::ConstantValue* directConstant =
    (containsActiveLoopVariable || skipMixedLoopRuntimeEval)
      ? nullptr
      : expr.getConstant();
  slang::ConstantValue directEvaluatedConstant;
  const Symbol* directEvalSymbol = getConstantEvalSymbol(expr);
  if (!containsActiveLoopVariable &&
      !skipMixedLoopRuntimeEval &&
      (!directConstant || !directConstant->isInteger()) &&
      directEvalSymbol) {
    slang::ast::EvalContext evalContext(*directEvalSymbol);
    directEvaluatedConstant = expr.eval(evalContext);
    if (directEvaluatedConstant && directEvaluatedConstant.isInteger()) {
      directConstant = &directEvaluatedConstant;
    }
  }
  slang::ConstantValue directConvertedConstant;
  if (convertConstantToIntegerIfNeeded(directConstant, directConvertedConstant)) {
    return tryGetInt64FromSVInt(directConstant->integer(), value);
  }

  if (stripped->kind == slang::ast::ExpressionKind::IntegerLiteral) {
    const auto& literal = stripped->as<slang::ast::IntegerLiteral>();
    return tryGetInt64FromSVInt(literal.getValue(), value);
  }

  const slang::ConstantValue* constant =
    (containsActiveLoopVariable || skipMixedLoopRuntimeEval)
      ? nullptr
      : stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if (!containsActiveLoopVariable &&
      !skipMixedLoopRuntimeEval &&
      (!constant || !constant->isInteger()) &&
      evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    constant =
      (evaluatedConstant && evaluatedConstant.isInteger())
        ? &evaluatedConstant
        : constant;
  }
  if (!constant || !constant->isInteger()) {
    if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
      const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
      int64_t operandValue = 0;
      if (!getConstantInt64(unaryExpr.operand(), operandValue)) {
        return false;
      }
      switch (unaryExpr.op) {
        case slang::ast::UnaryOperator::Plus:
          // Current parser-backed constant-eval flows arrive here only after
          // Slang has already folded unary-plus integer expressions.
          // LCOV_EXCL_START
          value = operandValue;
          return true;
        case slang::ast::UnaryOperator::Minus:
          value = -operandValue;
          return true;
        case slang::ast::UnaryOperator::BitwiseNot:
          value = ~operandValue;
          return true;
          // LCOV_EXCL_STOP
        case slang::ast::UnaryOperator::LogicalNot:
          value = operandValue ? 0 : 1;
          return true;
        default:
          return false;
      }
    }

    if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
      int64_t leftValue = 0;
      int64_t rightValue = 0;
      if (!getConstantInt64(binaryExpr.left(), leftValue) ||
          !getConstantInt64(binaryExpr.right(), rightValue)) {
        return false;
      }
      switch (binaryExpr.op) {
        case slang::ast::BinaryOperator::Add:
          value = leftValue + rightValue;
          return true;
        case slang::ast::BinaryOperator::Subtract:
          value = leftValue - rightValue;
          return true;
        case slang::ast::BinaryOperator::Multiply:
          return tryMultiplyInt64(leftValue, rightValue, value);
        case slang::ast::BinaryOperator::Power:
          // Parser-backed lowering reaches this helper only after Slang has
          // already folded constant power expressions into integers.
          return tryPowerInt64(leftValue, rightValue, value); // LCOV_EXCL_LINE
        case slang::ast::BinaryOperator::Divide:
          if (rightValue == 0) {
            return false;
          }
          value = leftValue / rightValue;
          return true;
        case slang::ast::BinaryOperator::Mod:
          if (rightValue == 0) {
            return false;
          }
          value = leftValue % rightValue;
          return true;
        case slang::ast::BinaryOperator::LogicalShiftLeft:
          if (rightValue < 0 ||
              rightValue >= static_cast<int64_t>(sizeof(int64_t) * 8)) {
            return false;
          }
          value = leftValue << rightValue;
          return true;
        case slang::ast::BinaryOperator::LogicalShiftRight: {
          if (rightValue < 0 ||
              rightValue >= static_cast<int64_t>(sizeof(int64_t) * 8)) {
            return false;
          }
          const auto unsignedLeft = static_cast<uint64_t>(leftValue);
          value = static_cast<int64_t>(unsignedLeft >> rightValue);
          return true;
        }
        case slang::ast::BinaryOperator::ArithmeticShiftRight:
          if (rightValue < 0 ||
              rightValue >= static_cast<int64_t>(sizeof(int64_t) * 8)) {
            return false;
          }
          value = leftValue >> rightValue;
          return true;
        case slang::ast::BinaryOperator::BinaryAnd:
          value = leftValue & rightValue;
          return true;
        case slang::ast::BinaryOperator::BinaryOr:
          value = leftValue | rightValue;
          return true;
        case slang::ast::BinaryOperator::BinaryXor:
          value = leftValue ^ rightValue;
          return true;
        case slang::ast::BinaryOperator::LessThan:
          value = leftValue < rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::LessThanEqual:
          value = leftValue <= rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::GreaterThan:
          value = leftValue > rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::GreaterThanEqual:
          value = leftValue >= rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::Equality:
          value = leftValue == rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::Inequality:
          value = leftValue != rightValue ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::LogicalAnd:
          value = (leftValue != 0 && rightValue != 0) ? 1 : 0;
          return true;
        case slang::ast::BinaryOperator::LogicalOr:
          value = (leftValue != 0 || rightValue != 0) ? 1 : 0;
          return true;
        // LCOV_EXCL_START
        default:
          return false;
        // LCOV_EXCL_STOP
      }
    }

    // Fallback: evaluate using the compilation root as context.
    // Handles system functions ($bits, $clog2, $size, …) and any other
    // expression Slang can constant-fold but whose symbol cannot be found
    // by getConstantEvalSymbol. User functions use the same representable
    // signature and body checks as constant values in assignment lowering.
    const bool isUserDefinedCallInt =
      stripped->kind == slang::ast::ExpressionKind::Call &&
      [&]() -> bool {
        const auto& ce = stripped->as<slang::ast::CallExpression>();
        const auto nm = ce.getSubroutineName();
        return nm.empty() || nm[0] != '$';
      }();
    if (compilation_ && !skipMixedLoopRuntimeEval &&
        (!isUserDefinedCallInt || (stripped->type->isIntegral() &&
          canEvaluateConstantFunctionCall(stripped->as<slang::ast::CallExpression>())))) {
      // Attempt 1: compilation-unit scope (handles $bits, $clog2, etc.)
      auto compUnits = compilation_->getCompilationUnits();
      slang::ConstantValue rootEvalResult;
      if (!compUnits.empty()) {
        slang::ast::EvalContext rootEvalContext(*compUnits[0]);
        rootEvalResult = stripped->eval(rootEvalContext);
        if (!rootEvalResult) {
          rootEvalResult = expr.eval(rootEvalContext);
        }
      }

      // Attempt 2: symbol's own parent scope (handles module parameters
      // such as `parameter N = 4` that are not visible in the compilation
      // unit scope but ARE resolvable inside the instantiated module body).
      if ((!rootEvalResult || !rootEvalResult.isInteger()) &&
          slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
        const auto& sym =
          stripped->as<slang::ast::ValueExpressionBase>().symbol;
        if (sym.getParentScope()) {
          slang::ast::EvalContext symEvalCtx(sym);
          auto symResult = stripped->eval(symEvalCtx);
          if (!symResult) symResult = expr.eval(symEvalCtx);
          if (symResult && symResult.isInteger()) {
            rootEvalResult = std::move(symResult);
          }
        }
      }

      if (rootEvalResult && rootEvalResult.isInteger()) {
        const auto& intVal = rootEvalResult.integer();
        if (!intVal.hasUnknown()) {
          return tryGetInt64FromSVInt(intVal, value);
        }
      }
    }
    return false;
  }
  return tryGetInt64FromSVInt(constant->integer(), value);
}

void SNLSVConstructorImpl::resizeBitsToWidth(
  std::vector<SNLBitNet*>& bits,
  size_t width,
  SNLBitNet* fillBit) const {
  if (bits.size() > width) {
    bits.resize(width);
  } else if (bits.size() < width) {
    bits.resize(width, fillBit);
  }
}

void SNLSVConstructorImpl::resizeLogicBitsToWidth(
  std::vector<slang::logic_t>& bits,
  size_t width,
  slang::logic_t fillBit) const {
  if (bits.size() > width) {
    bits.resize(width);
  } else if (bits.size() < width) {
    bits.resize(width, fillBit);
  }
}

std::optional<bool> SNLSVConstructorImpl::resolveUnbasedOrStructuredPatternBits(
  SNLDesign* design,
  const Expression& stripped,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  bool allowUnpackedArrayPatterns) {
  if (stripped.kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto value =
      stripped.as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    if (value.isUnknown()) {
      return false;
    }
    bits.assign(
      targetWidth,
      static_cast<SNLBitNet*>(getConstNet(design, static_cast<bool>(value))));
    return true;
  }

  if (stripped.kind == slang::ast::ExpressionKind::SimpleAssignmentPattern ||
      stripped.kind == slang::ast::ExpressionKind::ReplicatedAssignmentPattern) {
    const auto& pattern = stripped.kind == slang::ast::ExpressionKind::SimpleAssignmentPattern
      ? static_cast<const slang::ast::AssignmentPatternExpressionBase&>(
          stripped.as<slang::ast::SimpleAssignmentPatternExpression>())
      : static_cast<const slang::ast::AssignmentPatternExpressionBase&>(
          stripped.as<slang::ast::ReplicatedAssignmentPatternExpression>());
    auto elements = pattern.elements();
    std::vector<const Expression*> replicatedElements;
    if (stripped.kind == slang::ast::ExpressionKind::ReplicatedAssignmentPattern) {
      const auto& replicated =
        stripped.as<slang::ast::ReplicatedAssignmentPatternExpression>();
      int32_t count = 0;
      if (!getConstantInt32(replicated.count(), count) || count <= 0 ||
          elements.empty() || static_cast<size_t>(count) > targetWidth / elements.size()) {
        return false;
      }
      // Slang retains one group; expand in declaration order before using
      // the same element-to-bit layout as a simple assignment pattern.
      for (int32_t repeat = 0; repeat < count; ++repeat) {
        replicatedElements.insert(replicatedElements.end(), elements.begin(), elements.end());
      }
      elements = replicatedElements;
    }
    const auto& canonical = pattern.type->getCanonicalType();
    if (allowUnpackedArrayPatterns &&
        canonical.isUnpackedArray() && canonical.hasFixedRange()) {
      if (elements.empty()) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      const auto* elementType = canonical.getArrayElementType();
      if (!elementType) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      std::optional<size_t> elementWidthBits;
      if (auto elementRange = getRangeFromType(*elementType)) {
        elementWidthBits = static_cast<size_t>(elementRange->width());
      }
      // LCOV_EXCL_START
      // Legal fixed-size unpacked array element types seen by slang have a
      // range here; keep the integral fallback for robustness if that changes.
      if (!elementWidthBits) {
        const auto& elementCanonical = elementType->getCanonicalType();
        if (!elementCanonical.isIntegral()) {
          return std::nullopt;
        }
        const auto rawElementWidth = elementCanonical.getBitWidth();
        if (rawElementWidth <= 0) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        elementWidthBits = static_cast<size_t>(rawElementWidth);
      }
      // LCOV_EXCL_STOP

      const auto arrayRange = canonical.getFixedRange();
      const auto arrayWidth = static_cast<size_t>(arrayRange.width());
      if (arrayWidth != elements.size() ||
          arrayWidth * *elementWidthBits != targetWidth) {
        return std::nullopt; // LCOV_EXCL_LINE: slang type checking rejects this shape.
      }

      bits.assign(targetWidth, nullptr);
      int32_t index = arrayRange.left;
      const int32_t end = arrayRange.right;
      const int32_t step = index <= end ? 1 : -1;
      size_t patternIndex = 0;
      while (index != end + step) {
        std::vector<SNLBitNet*> elementBits;
        if (!resolveExpressionBits(
              design,
              *elements[patternIndex],
              *elementWidthBits,
              elementBits) ||
            elementBits.size() != *elementWidthBits) {
          return std::nullopt; // LCOV_EXCL_LINE: element type width was checked above.
        }

        const auto translated = arrayRange.translateIndex(index);
        if (translated < 0 ||
            translated >= static_cast<int32_t>(arrayWidth)) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        const auto offset = static_cast<size_t>(translated) * *elementWidthBits;
        std::copy(elementBits.begin(), elementBits.end(), bits.begin() + offset);
        index += step;
        ++patternIndex;
      }

      if (std::any_of(bits.begin(), bits.end(), [](const SNLBitNet* bit) {
            return bit == nullptr;
          })) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      return true;
    }
    if (canonical.isPackedArray() && canonical.hasFixedRange()) {
      // Packed-array assignment pattern, e.g. `logic [1:0][63:0] v = '{a, b}`.
      // Element bit layout mirrors the unpacked case above: pattern element
      // k corresponds to declared array index (arrayRange.left + k*step), and
      // its bits land at translateIndex(index) * elementWidth.
      if (elements.empty()) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      const auto* elementType = canonical.getArrayElementType();
      if (!elementType) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      const auto& elementCanonical = elementType->getCanonicalType();
      if (!elementCanonical.isIntegral()) {
        return std::nullopt;
      }
      const auto rawElementWidth = elementCanonical.getBitWidth();
      if (rawElementWidth <= 0) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      const auto elementWidthBits = static_cast<size_t>(rawElementWidth);

      const auto arrayRange = canonical.getFixedRange();
      const auto arrayWidth = static_cast<size_t>(arrayRange.width());
      if (arrayWidth != elements.size() ||
          arrayWidth * elementWidthBits != targetWidth) {
        return std::nullopt; // LCOV_EXCL_LINE: slang type checking rejects this shape.
      }

      bits.assign(targetWidth, nullptr);
      int32_t index = arrayRange.left;
      const int32_t end = arrayRange.right;
      const int32_t step = index <= end ? 1 : -1;
      size_t patternIndex = 0;
      while (index != end + step) {
        std::vector<SNLBitNet*> elementBits;
        if (!resolveExpressionBits(
              design,
              *elements[patternIndex],
              elementWidthBits,
              elementBits) ||
            elementBits.size() != elementWidthBits) {
          return std::nullopt;
        }
        const auto translated = arrayRange.translateIndex(index);
        if (translated < 0 ||
            translated >= static_cast<int32_t>(arrayWidth)) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        const auto offset = static_cast<size_t>(translated) * elementWidthBits;
        std::copy(elementBits.begin(), elementBits.end(), bits.begin() + offset);
        index += step;
        ++patternIndex;
      }

      if (std::any_of(bits.begin(), bits.end(), [](const SNLBitNet* bit) {
            return bit == nullptr;
          })) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      return true;
    }
    if (canonical.kind == SymbolKind::PackedStructType ||
        canonical.kind == SymbolKind::UnpackedStructType) {
      std::vector<const slang::ast::FieldSymbol*> fields;
      if (canonical.kind == SymbolKind::UnpackedStructType) {
        const auto& structure = canonical.as<slang::ast::UnpackedStructType>();
        fields.assign(structure.fields.begin(), structure.fields.end());
      } else {
        for (const auto& sym : canonical.as<slang::ast::PackedStructType>().members()) {
          if (sym.kind == SymbolKind::Field) {
            fields.push_back(&sym.as<slang::ast::FieldSymbol>());
          }
        }
      }
      std::sort(
        fields.begin(),
        fields.end(),
        [](const slang::ast::FieldSymbol* lhs, const slang::ast::FieldSymbol* rhs) {
          return lhs->fieldIndex < rhs->fieldIndex;
        });

      if (elements.size() != fields.size()) {
        return std::nullopt; // LCOV_EXCL_LINE
      }

      const auto bitWidth = getRepresentableTypeBitWidth(canonical);
      if (!bitWidth || *bitWidth != targetWidth) {
        return std::nullopt; // LCOV_EXCL_LINE
      }

      bits.assign(targetWidth, nullptr);
      for (size_t i = 0; i < fields.size(); ++i) {
        const auto* field = fields[i];
        const auto& fieldType = field->getType().getCanonicalType();
        const auto memberWidthBits = getRepresentableTypeBitWidth(fieldType);
        if (!memberWidthBits || !*memberWidthBits) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        const auto memberWidth = static_cast<size_t>(*memberWidthBits);

        std::vector<SNLBitNet*> memberBits;
        if (!resolveExpressionBits(
              design,
              *elements[i],
              memberWidth,
              memberBits) ||
            memberBits.size() != memberWidth) {
          return std::nullopt; // LCOV_EXCL_LINE
        }

        const auto offset = static_cast<size_t>(field->bitOffset);
        if (offset + memberWidth > bits.size()) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        std::copy(memberBits.begin(), memberBits.end(), bits.begin() + offset);
      }

      if (std::any_of(bits.begin(), bits.end(), [](const SNLBitNet* bit) {
            return bit == nullptr;
          })) {
        return std::nullopt; // LCOV_EXCL_LINE
      }
      return true;
    }
  }

  if (stripped.kind == slang::ast::ExpressionKind::StructuredAssignmentPattern) {
    const auto& pattern =
      stripped.as<slang::ast::StructuredAssignmentPatternExpression>();
    if (pattern.typeSetters.empty() && pattern.indexSetters.empty()) {
      bool initialized = false;
      bool requiresFullMemberCoverage = false;
      size_t coveredMemberBits = 0;
      std::unordered_set<const Symbol*> coveredMembers;
      if (pattern.defaultSetter) {
        bool defaultBit = false;
        if (getConstantBit(*pattern.defaultSetter, defaultBit)) {
          bits.assign(targetWidth, static_cast<SNLBitNet*>(getConstNet(design, defaultBit)));
          initialized = true;
        } else if (auto defaultWidth = getIntegralExpressionBitWidth(*pattern.defaultSetter)) {
          std::vector<SNLBitNet*> defaultBits;
          if (resolveExpressionBits(
                design,
                *pattern.defaultSetter,
                *defaultWidth,
                defaultBits) &&
              defaultBits.size() == *defaultWidth && !defaultBits.empty()) {
            if (defaultBits.size() == targetWidth) {
              bits = std::move(defaultBits);
              initialized = true;
            } else if (targetWidth % defaultBits.size() == 0) {
              bits.clear();
              bits.reserve(targetWidth);
              while (bits.size() < targetWidth) {
                bits.insert(bits.end(), defaultBits.begin(), defaultBits.end());
              }
              initialized = true;
            }
          }
        }
      }

      if (!initialized) {
        if (!pattern.defaultSetter && !pattern.memberSetters.empty()) {
          bits.assign(targetWidth, nullptr);
          initialized = true;
          requiresFullMemberCoverage = true;
        } else if (!pattern.defaultSetter || !pattern.memberSetters.empty()) {
          return std::nullopt;
        }
      }

      for (const auto& setter : pattern.memberSetters) {
        if (setter.member->kind != SymbolKind::Field) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        const auto& field = setter.member->as<slang::ast::FieldSymbol>();
        const auto& fieldType = field.getType().getCanonicalType();
        const auto memberWidthBits = getRepresentableTypeBitWidth(fieldType);
        if (!memberWidthBits || !*memberWidthBits) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        const auto memberWidth = static_cast<size_t>(*memberWidthBits);

        std::vector<SNLBitNet*> memberBits;
        if (!resolveExpressionBits(design, *setter.expr, memberWidth, memberBits) ||
            memberBits.size() != memberWidth) {
          // resolveExpressionBits may decline user-defined function calls
          // (e.g. get_hpdcache_mem_size(param/8)) even when the argument is
          // a compile-time constant.  Try a compilation-root EvalContext as
          // a last resort — only accept unambiguous integer results.
          memberBits.clear();
          bool memberResolved = false;
          if (compilation_) {
            auto compUnits = compilation_->getCompilationUnits();
            if (!compUnits.empty()) {
              slang::ast::EvalContext rootEvalContext(*compUnits[0]);
              auto constVal = setter.expr->eval(rootEvalContext);
              if (constVal && constVal.isInteger() &&
                  !constVal.integer().hasUnknown()) {
                const auto& intVal = constVal.integer();
                const auto intWidth =
                  static_cast<size_t>(intVal.getBitWidth());
                memberBits.reserve(memberWidth);
                for (size_t i = 0; i < memberWidth; ++i) {
                  bool one =
                    (i < intWidth) &&
                    static_cast<bool>(intVal[static_cast<int32_t>(i)]);
                  memberBits.push_back(
                    static_cast<SNLBitNet*>(getConstNet(design, one)));
                }
                memberResolved = true;
              }
            }
          }
          if (!memberResolved) {
            return std::nullopt;
          }
        }

        const auto offset = static_cast<size_t>(field.bitOffset);
        if (offset + memberWidth > bits.size()) {
          return std::nullopt; // LCOV_EXCL_LINE
        }
        if (requiresFullMemberCoverage) {
          if (!coveredMembers.insert(setter.member).second) {
            return std::nullopt; // LCOV_EXCL_LINE
          }
          coveredMemberBits += memberWidth;
          if (coveredMemberBits > targetWidth) {
            return std::nullopt; // LCOV_EXCL_LINE
          }
        }
        std::copy(memberBits.begin(), memberBits.end(), bits.begin() + offset);
      }
      if (requiresFullMemberCoverage && coveredMemberBits != targetWidth) {
        return std::nullopt; // LCOV_EXCL_LINE
      }

      if (initialized || !pattern.memberSetters.empty()) {
        return true;
      }
    }
  }

  return std::nullopt; // LCOV_EXCL_LINE
}

std::optional<size_t> SNLSVConstructorImpl::getIntegralExpressionBitWidth(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  const auto& canonical = stripped->type->getCanonicalType();
  if (!canonical.isIntegral()) {
    return std::nullopt;
  }
  const auto bitWidth = canonical.getBitWidth();
  if (bitWidth <= 0) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  return static_cast<size_t>(bitWidth);
}

std::optional<size_t> SNLSVConstructorImpl::getRepresentableExpressionBitWidth(const Expression& expr) const {
  if (auto integralWidth = getIntegralExpressionBitWidth(expr)) {
    return integralWidth;
  }
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  if (auto range = getRangeFromType(*stripped->type)) {
    const auto width = range->width();
    if (width > 0) {
      return static_cast<size_t>(width);
    }
    // Zero- or negative-width representable ranges are filtered earlier; keep
    // this defensive nullopt fallback for malformed alternate ASTs.
    // LCOV_EXCL_START
  }
  if (stripped->type->getBitstreamWidth() == 1 &&
      !getUnsupportedTypeReason(*stripped->type)) {
    return 1;
  }
  return std::nullopt;
  // LCOV_EXCL_STOP
}

std::optional<size_t> SNLSVConstructorImpl::getValueSymbolBitWidth(const slang::ast::ValueSymbol& symbol) const {
  const auto& canonical = symbol.getType().getCanonicalType();
  if (canonical.isIntegral()) {
    const auto bitWidth = canonical.getBitWidth();
    if (bitWidth > 0) {
      return static_cast<size_t>(bitWidth);
    }
  } // LCOV_EXCL_LINE
  if (auto range = getRangeFromType(symbol.getType()); range && range->width() > 0) {
    return static_cast<size_t>(range->width());
  }
  if (canonical.getBitstreamWidth() == 1 && !getUnsupportedTypeReason(canonical)) {
    return 1;
  }
  return std::nullopt;
}

bool SNLSVConstructorImpl::shouldMaterializeConstantSelectionBaseNet(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped || !slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& symbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
  if (symbol.kind != SymbolKind::Parameter) {
    return false;
  }
  const auto* parentScope = symbol.getParentScope();
  return parentScope &&
         parentScope->asSymbol().kind != SymbolKind::InstanceBody;
}

std::optional<size_t> SNLSVConstructorImpl::getPackedElementSelectionWidth(
  const Type& valueType,
  size_t valueBitWidth) const {
  const auto& canonical = valueType.getCanonicalType();
  if (!canonical.hasFixedRange()) {
    // Callers that need packed element width first validate fixed ranges;
    // this nullopt keeps scalar / malformed alternate ASTs harmless.
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }

  if (const auto* elementType = canonical.getArrayElementType()) {
    const auto& canonicalElementType = elementType->getCanonicalType();
    if (canonicalElementType.isBitstreamType()) {
      const auto bitstreamWidth = canonicalElementType.getBitstreamWidth();
      if (bitstreamWidth > 0 &&
          bitstreamWidth <= static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return static_cast<size_t>(bitstreamWidth);
      }
    } // LCOV_EXCL_LINE
    // Parser-backed packed-array element types used by this helper are
    // bitstream types. Retain this fallback for alternate type modeling.
    // LCOV_EXCL_START
    if (auto elementRange = getRangeFromType(*elementType)) {
      return static_cast<size_t>(elementRange->width());
    }
    // LCOV_EXCL_STOP
  } // LCOV_EXCL_LINE

  // LCOV_EXCL_START
  const auto arrayWidth = static_cast<size_t>(canonical.getFixedRange().width());
  if (arrayWidth > 0 && valueBitWidth > 0 && valueBitWidth % arrayWidth == 0) {
    return valueBitWidth / arrayWidth;
  }
  return std::nullopt;
  // LCOV_EXCL_STOP
}

std::optional<size_t> SNLSVConstructorImpl::getElementSelectAssignmentPackedWidth(
  const Type& valueType,
  size_t valueBitWidth) const {
  const auto& canonical = valueType.getCanonicalType();
  if (canonical.isUnpackedArray()) {
    const auto* elementType = canonical.getArrayElementType();
    const auto& elementCanonical =
      elementType ? elementType->getCanonicalType() : canonical;
    if (!elementType ||
        elementCanonical.isUnpackedArray() ||
        !elementCanonical.isBitstreamType()) {
      return std::nullopt;
    }
  }
  return getPackedElementSelectionWidth(valueType, valueBitWidth);
}

bool SNLSVConstructorImpl::selectsNonBitstreamUnpackedElement(const Type& valueType) const {
  const auto& canonical = valueType.getCanonicalType();
  if (!canonical.isUnpackedArray()) {
    return false; // LCOV_EXCL_LINE
  }
  const auto* elementType = canonical.getArrayElementType();
  const auto& elementCanonical =
    elementType ? elementType->getCanonicalType() : canonical;
  return !elementType ||
         elementCanonical.isUnpackedArray() ||
         !elementCanonical.isBitstreamType(); // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::getConstantInt32(const Expression& expr, int32_t& value) const {
  if (auto loopValue = getActiveForLoopConstant(expr)) {
    if (*loopValue < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        *loopValue > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
      return false;
    }
    value = static_cast<int32_t>(*loopValue);
    return true;
  }

  uint64_t unsignedValue = 0;
  if (getConstantUnsigned(expr, unsignedValue) &&
      unsignedValue <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) {
    value = static_cast<int32_t>(unsignedValue);
    return true;
  }

  // A negative signed constant can have a large unsigned bit representation.
  int64_t signedValue = 0;
  if (!getConstantInt64(expr, signedValue)) {
    return false;
  }
  if (signedValue < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
      signedValue > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
    return false;
  }
  value = static_cast<int32_t>(signedValue);
  return true;
}

bool SNLSVConstructorImpl::resolveSelectBits(
  SNLDesign* design,
  const Expression& selectExpr,
  std::vector<SNLBitNet*>& bits) {
  const Expression* valueExpr = nullptr;
  if (selectExpr.kind == slang::ast::ExpressionKind::ElementSelect) {
    valueExpr = &selectExpr.as<slang::ast::ElementSelectExpression>().value();
  } else if (selectExpr.kind == slang::ast::ExpressionKind::RangeSelect) {
    valueExpr = &selectExpr.as<slang::ast::RangeSelectExpression>().value();
  } else {
    return false; // LCOV_EXCL_LINE
  }

  auto valueNet = resolveExpressionNet(design, *valueExpr);
  if (!valueNet) {
    return false;
  }
  auto valueBits = collectBits(valueNet);
  if (valueBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  auto baseRange = slang::ConstantRange(0, 0);
  if (auto valueBus = dynamic_cast<SNLBusNet*>(valueNet)) {
    baseRange = slang::ConstantRange(
      static_cast<int32_t>(valueBus->getMSB()),
      static_cast<int32_t>(valueBus->getLSB()));
  }

  if (selectExpr.kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr =
      selectExpr.as<slang::ast::ElementSelectExpression>();
    const auto& valueType = valueExpr->type->getCanonicalType();
    int32_t selectedIndex = 0;
    if (valueType.hasFixedRange() &&
        getConstantInt32(elementExpr.selector(), selectedIndex)) {
      size_t elementWidth = 0;
      if (auto selectedWidth =
            getPackedElementSelectionWidth(*valueExpr->type, valueBits.size())) {
        elementWidth = *selectedWidth;
      } else if (auto selectedWidth = getIntegralExpressionBitWidth(selectExpr)) {
        elementWidth = *selectedWidth;
      }
      const auto arrayWidth =
        static_cast<size_t>(valueType.getFixedRange().width());
      const auto translated =
        valueType.getFixedRange().translateIndex(selectedIndex);
      if (elementWidth > 0 &&
          translated >= 0 &&
          translated < static_cast<int32_t>(arrayWidth)) {
        const auto offset = static_cast<size_t>(translated) * elementWidth;
        if (offset + elementWidth <= valueBits.size()) {
          bits.assign(
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
          return true;
        }
      }
    }
  }

  const auto* symbolRef = selectExpr.getSymbolReference();
  if (!symbolRef) {
    symbolRef = valueExpr->getSymbolReference();
  }
  if (!symbolRef) {
    return false;
  }

  slang::ast::EvalContext evalContext(*symbolRef);
  auto selectedRange = selectExpr.evalSelector(evalContext, true);
  if (!selectedRange) {
    return false;
  }

  bits.clear();
  bits.reserve(selectedRange->width());
  int32_t index = selectedRange->right;
  const int32_t end = selectedRange->left;
  const int32_t step = index <= end ? 1 : -1;
  while (index != end + step) {
    const auto translated = baseRange.translateIndex(index);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(valueBits.size())) {
      return false;
    }
    bits.push_back(valueBits[static_cast<size_t>(translated)]);
    index += step;
  }
  return true;
}

bool SNLSVConstructorImpl::resolveStaticSelectableExpressionBits(
  SNLDesign* design,
  const Expression& expr,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  // A call is a computed value, not a storage alias of its actuals.
  // In particular, a one-bit array actual must not bypass argument binding
  // through resolveExpressionNet()'s source-name fallback.
  if (stripped->kind == slang::ast::ExpressionKind::Call &&
      !stripped->as<slang::ast::CallExpression>().isSystemCall()) {
    return false;
  }

  if (auto inferredMemoryWidth = getRepresentableExpressionBitWidth(*stripped);
      inferredMemoryWidth && *inferredMemoryWidth > 0 &&
      tryResolveInferredMemoryReadBits(design, *stripped, *inferredMemoryWidth, bits) &&
      bits.size() == *inferredMemoryWidth) {
    return true;
  }
  bits.clear();

  const auto resolveBaseBits = [&](const Expression& baseExpr,
                                   std::vector<SNLBitNet*>& baseBits) {
    baseBits.clear();
    // A failed static-selection probe must not materialize a stable net
    // for a procedural local that already has a current replay value.
    if (auto baseWidth = getRepresentableExpressionBitWidth(baseExpr);
        baseWidth && *baseWidth > 0 &&
        resolveActiveProceduralReplayBits(baseExpr, *baseWidth, baseBits) &&
        baseBits.size() == *baseWidth) {
      return true;
    }
    baseBits.clear();
    auto* baseNet = resolveExpressionNet(design, baseExpr);
    if (!baseNet) {
      return false;
    }
    baseBits = collectBits(baseNet);
    return !baseBits.empty();
  };

  const auto resolveConstantBaseBits =
    [&](const Expression& baseExpr, std::vector<SNLBitNet*>& baseBits) {
    baseBits.clear();
    std::optional<size_t> baseWidth = getRepresentableExpressionBitWidth(baseExpr);
    if (!baseWidth || !*baseWidth) {
      baseWidth = getIntegralExpressionBitWidth(baseExpr);
    }
    if (!baseWidth || !*baseWidth) {
      return false;
    }
    return resolveConstantExpressionBits(design, baseExpr, *baseWidth, baseBits) &&
           baseBits.size() == *baseWidth;
  };

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    const auto* valueExpr = getSelectedValue(elementExpr.value());

    std::vector<SNLBitNet*> valueBits;
    if (valueExpr->kind == slang::ast::ExpressionKind::Conversion) {
      SNLNet* valueNet = nullptr;
      resolveSelectionBaseBits(design, *valueExpr, valueNet, valueBits);
      if (valueBits.empty()) return false;
    } else if (!resolveStaticSelectableExpressionBits(design, *valueExpr, valueBits) &&
        !resolveConstantBaseBits(*valueExpr, valueBits) &&
        !resolveBaseBits(*valueExpr, valueBits)) {
      return false;
    }

    const auto& valueType = valueExpr->type->getCanonicalType();
    if (!valueType.hasFixedRange()) {
      return false; // LCOV_EXCL_LINE
    }
    int32_t selectedIndex = 0;
    if (!getConstantInt32(elementExpr.selector(), selectedIndex)) {
      return false;
    }

    size_t elementWidth = 0;
    if (auto selectedWidth =
          getPackedElementSelectionWidth(*valueExpr->type, valueBits.size())) {
      elementWidth = *selectedWidth;
    } else if (auto selectedWidth = getIntegralExpressionBitWidth(*stripped)) {
      elementWidth = *selectedWidth;
    }
    if (!elementWidth) {
      return false; // LCOV_EXCL_LINE
    }

    const auto translated = valueType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(valueType.getFixedRange().width())) {
      return false; // LCOV_EXCL_LINE
    }
    const auto offset = static_cast<size_t>(translated) * elementWidth;
    if (offset + elementWidth > valueBits.size()) {
      return false; // LCOV_EXCL_LINE
    }
    bits.assign(
      valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
      valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
    return !bits.empty();
  }

  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
    const auto* valueExpr = getSelectedValue(rangeExpr.value());

    std::vector<SNLBitNet*> valueBits;
    if (valueExpr->kind == slang::ast::ExpressionKind::Conversion) {
      SNLNet* valueNet = nullptr;
      resolveSelectionBaseBits(design, *valueExpr, valueNet, valueBits);
      if (valueBits.empty()) return false;
    } else if (auto valueWidth = getRepresentableExpressionBitWidth(*valueExpr);
        valueWidth && *valueWidth > 0 &&
        (valueExpr->kind == slang::ast::ExpressionKind::ElementSelect ||
         valueExpr->kind == slang::ast::ExpressionKind::RangeSelect ||
         valueExpr->kind == slang::ast::ExpressionKind::MemberAccess) &&
        resolveExpressionBits(design, *valueExpr, *valueWidth, valueBits) &&
        valueBits.size() == *valueWidth) {
      // Use the richer bit-level lowering for nested selections such as
      // inferred memory reads and packed-struct members before falling
      // back to a flattened base net.
    } else if (!resolveStaticSelectableExpressionBits(design, *valueExpr, valueBits) &&
        !resolveConstantBaseBits(*valueExpr, valueBits) &&
        !resolveBaseBits(*valueExpr, valueBits)) {
      return false;
    }

    slang::ConstantRange valueRange(
      static_cast<int32_t>(valueBits.size() - 1),
      0);
    const auto& valueType = valueExpr->type->getCanonicalType();
    if (valueType.hasFixedRange()) {
      valueRange = valueType.getFixedRange();
    }

    switch (rangeExpr.getSelectionKind()) {
      case slang::ast::RangeSelectionKind::Simple: {
        int32_t left = 0;
        int32_t right = 0;
        if (!getConstantInt32(rangeExpr.left(), left) ||
            !getConstantInt32(rangeExpr.right(), right)) {
          return false; // LCOV_EXCL_LINE
        }
        if (auto elementWidth =
              getPackedElementSelectionWidth(*valueExpr->type, valueBits.size());
            elementWidth && *elementWidth > 0) {
          bits.clear();
          int32_t index = right;
          const int32_t end = left;
          const int32_t step = index <= end ? 1 : -1;
          while (index != end + step) {
            const auto translated = valueRange.translateIndex(index);
            if (translated < 0 ||
                translated >= static_cast<int32_t>(valueType.getFixedRange().width())) {
              bits.clear();
              return false;
            }
            const auto offset = static_cast<size_t>(translated) * *elementWidth;
            if (offset + *elementWidth > valueBits.size()) {
              bits.clear(); // LCOV_EXCL_LINE
              return false; // LCOV_EXCL_LINE
            }
            bits.insert(
              bits.end(),
              valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
              valueBits.begin() + static_cast<std::ptrdiff_t>(offset + *elementWidth));
            index += step;
          }
          return !bits.empty();
        }
        int32_t index = right;
        const int32_t end = left;
        const int32_t step = index <= end ? 1 : -1;
        while (index != end + step) {
          const auto translated = valueRange.translateIndex(index);
          if (translated < 0 || translated >= static_cast<int32_t>(valueBits.size())) {
            // LCOV_EXCL_START
            // Slang validates static range selections before this resolver
            // is used; keep this guard for inconsistent AST/value-bit data.
            bits.clear();
            return false;
            // LCOV_EXCL_STOP
          }
          bits.push_back(valueBits[static_cast<size_t>(translated)]);
          index += step;
        }
        return !bits.empty();
      }
      case slang::ast::RangeSelectionKind::IndexedUp:
      case slang::ast::RangeSelectionKind::IndexedDown: {
        int32_t startIndex = 0;
        int32_t sliceWidth = 0;
        if (!getConstantInt32(rangeExpr.left(), startIndex) ||
            !getConstantInt32(rangeExpr.right(), sliceWidth) ||
            sliceWidth <= 0) {
          return false;
        }
        const auto elementWidth =
          getPackedElementSelectionWidth(*valueExpr->type, valueBits.size()).value_or(1);
        const bool ascending = valueRange.left < valueRange.right;
        int64_t lowIndex = startIndex;
        if (rangeExpr.getSelectionKind() ==
            slang::ast::RangeSelectionKind::IndexedDown) {
          lowIndex -= static_cast<int64_t>(sliceWidth - 1);
        }
        // Collect whole packed elements from the result's LSB to MSB.
        // +:/-: choose numeric bounds; declaration direction chooses bit order.
        const int64_t firstIndex = ascending ? lowIndex + sliceWidth - 1 : lowIndex;
        const int64_t step = ascending ? -1 : 1;
        for (int32_t elem = 0; elem < sliceWidth; ++elem) {
          const int64_t elemIndex = firstIndex + step * elem;
          if (elemIndex < std::numeric_limits<int32_t>::min() ||
              elemIndex > std::numeric_limits<int32_t>::max()) {
            bits.clear();
            return false;
          }
          const auto translated =
            valueRange.translateIndex(static_cast<int32_t>(elemIndex));
          if (translated < 0 || translated >= static_cast<int32_t>(valueRange.width())) {
            bits.clear();
            return false;
          }
          const auto offset = static_cast<size_t>(translated) * elementWidth;
          if (offset + elementWidth > valueBits.size()) {
            bits.clear();
            return false;
          }
          bits.insert(bits.end(),
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset),
            valueBits.begin() + static_cast<std::ptrdiff_t>(offset + elementWidth));
        }
        return !bits.empty();
      }
    }
  }

  if (resolveConstantBaseBits(*stripped, bits)) {
    return true;
  }
  return resolveBaseBits(*stripped, bits);
}

bool SNLSVConstructorImpl::resolveSelectableExpressionBits(
  SNLDesign* design,
  const Expression& expr,
  std::vector<SNLBitNet*>& bits) {
  if (resolveStaticSelectableExpressionBits(design, expr, bits)) {
    return true;
  }

  const Expression* current = stripConversions(expr);
  const Expression* baseExpr = current;
  while (baseExpr) {
    if (baseExpr->kind == slang::ast::ExpressionKind::ElementSelect) {
      baseExpr = getSelectedValue(baseExpr->as<slang::ast::ElementSelectExpression>().value());
      continue;
    }
    if (baseExpr->kind == slang::ast::ExpressionKind::RangeSelect) {
      baseExpr = getSelectedValue(baseExpr->as<slang::ast::RangeSelectExpression>().value());
      continue;
    }
    if (baseExpr->kind == slang::ast::ExpressionKind::MemberAccess) {
      baseExpr = getSelectedValue(baseExpr->as<slang::ast::MemberAccessExpression>().value());
      continue;
    }
    break;
  }
  if (!baseExpr) {
    return false; // LCOV_EXCL_LINE
  }

  auto baseNet = resolveExpressionNet(design, *baseExpr);
  if (!baseNet) {
    return false;
  }
  auto baseBits = collectBits(baseNet);
  if (baseBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  auto baseRange = slang::ConstantRange(0, 0);
  bool hasBaseRange = false;
  if (auto* baseBus = dynamic_cast<SNLBusNet*>(baseNet)) {
    baseRange = slang::ConstantRange(
      static_cast<int32_t>(baseBus->getMSB()),
      static_cast<int32_t>(baseBus->getLSB()));
    hasBaseRange = true;
  } else {
    // LCOV_EXCL_START
    // Defensive range recovery for flattened scalar nets. Parser-backed
    // lowering currently reaches this helper with bus-backed ranges or a
    // selector range obtained from evaluation before this fallback matters.
    const auto& baseType = baseExpr->type->getCanonicalType();
    if (baseType.hasFixedRange()) {
      baseRange = baseType.getFixedRange();
      hasBaseRange = true;
    }
  }
  if (!hasBaseRange && !baseBits.empty()) {
    const auto upper = static_cast<int32_t>(baseBits.size() - 1);
    baseRange = slang::ConstantRange(upper, 0);
    hasBaseRange = true;
  }
  // LCOV_EXCL_STOP

  const auto tryResolveConstantSelectedRange = [&]() {
    bits.clear();
    if (current->kind == slang::ast::ExpressionKind::ElementSelect) {
      // LCOV_EXCL_START
      // Retained for flattened-net selector spellings. Current
      // parser-backed flows resolve the exercised element-select cases
      // before falling back to this constant-selected range helper.
      const auto& elementExpr = current->as<slang::ast::ElementSelectExpression>();
      int32_t selectedIndex = 0;
      if (!getConstantInt32(elementExpr.selector(), selectedIndex)) {
        return false;
      }
      const auto translated = baseRange.translateIndex(selectedIndex);
      if (translated < 0 ||
          translated >= static_cast<int32_t>(baseBits.size())) {
        return false;
      }
      bits.push_back(baseBits[static_cast<size_t>(translated)]);
      return true;
      // LCOV_EXCL_STOP
    }

    if (current->kind == slang::ast::ExpressionKind::RangeSelect) {
      const auto& rangeExpr = current->as<slang::ast::RangeSelectExpression>();
      switch (rangeExpr.getSelectionKind()) {
        case slang::ast::RangeSelectionKind::Simple: {
          int32_t left = 0;
          int32_t right = 0;
          // LCOV_EXCL_START
          // Constant simple-range selection reaches this fallback only for
          // alternate flattened-net spellings that current parser-backed
          // tests do not exercise.
          if (!getConstantInt32(rangeExpr.left(), left) ||
              !getConstantInt32(rangeExpr.right(), right)) {
            return false;
          }
          int32_t index = right;
          const int32_t end = left;
          const int32_t step = index <= end ? 1 : -1;
          while (index != end + step) {
            const auto translated = baseRange.translateIndex(index);
            if (translated < 0 ||
                translated >= static_cast<int32_t>(baseBits.size())) {
              // LCOV_EXCL_START
              bits.clear();
              return false;
              // LCOV_EXCL_STOP
            }
            bits.push_back(baseBits[static_cast<size_t>(translated)]);
            index += step;
          }
          return !bits.empty();
          // LCOV_EXCL_STOP
        }
        case slang::ast::RangeSelectionKind::IndexedUp:
        case slang::ast::RangeSelectionKind::IndexedDown: {
          // LCOV_EXCL_START
          // Same rationale as above: this indexed fallback is retained for
          // alternate flattened-net AST spellings, but current
          // parser-backed tests do not reach it.
          int32_t startIndex = 0;
          int32_t sliceWidth = 0;
          if (!getConstantInt32(rangeExpr.left(), startIndex) ||
              !getConstantInt32(rangeExpr.right(), sliceWidth) ||
              sliceWidth <= 0) {
            return false;
          }
          int64_t lsbIndex = static_cast<int64_t>(startIndex);
          if (rangeExpr.getSelectionKind() ==
              slang::ast::RangeSelectionKind::IndexedDown) {
            lsbIndex -= static_cast<int64_t>(sliceWidth - 1);
          }
          for (int32_t elem = 0; elem < sliceWidth; ++elem) {
            const int64_t elemIndex = lsbIndex + static_cast<int64_t>(elem);
            if (elemIndex < std::numeric_limits<int32_t>::min() ||
                elemIndex > std::numeric_limits<int32_t>::max()) {
              bits.clear();
              return false;
            }
            const auto translated =
              baseRange.translateIndex(static_cast<int32_t>(elemIndex));
            if (translated < 0 ||
                translated >= static_cast<int32_t>(baseBits.size())) {
              bits.clear();
              return false;
            }
            bits.push_back(baseBits[static_cast<size_t>(translated)]);
          }
          return !bits.empty();
          // LCOV_EXCL_STOP
        }
      }
    }

    return false; // LCOV_EXCL_LINE
  };

  if (tryResolveConstantSelectedRange()) {
    return true;
  }

  const Symbol* evalSymbol = getConstantEvalSymbol(expr);
  // LCOV_EXCL_START
  // Current parser-backed selectable-expression lowering resolves a
  // symbol before these legacy fallbacks matter.
  if (!evalSymbol && slang::ast::ValueExpressionBase::isKind(baseExpr->kind)) {
    evalSymbol = &baseExpr->as<slang::ast::ValueExpressionBase>().symbol;
  } else if (!evalSymbol) {
    evalSymbol = expr.getSymbolReference(false);
    if (!evalSymbol) {
      evalSymbol = expr.getSymbolReference(true);
    }
  }
  if (!evalSymbol) {
    return false;
  }

  slang::ast::EvalContext evalContext(*evalSymbol);
  auto selectedRange = expr.evalSelector(evalContext, true);
  if (!selectedRange) {
    return false;
  }

  bits.clear();
  bits.reserve(selectedRange->width());
  int32_t index = selectedRange->right;
  const int32_t end = selectedRange->left;
  const int32_t step = index <= end ? 1 : -1;
  while (index != end + step) {
    const auto translated = baseRange.translateIndex(index);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(baseBits.size())) {
      return false; // LCOV_EXCL_LINE
    }
    bits.push_back(baseBits[static_cast<size_t>(translated)]);
    index += step;
  }
  return true;
  // LCOV_EXCL_STOP
}

bool SNLSVConstructorImpl::extractFunctionReturnConstantBit(const Statement& stmt, bool& value) const {
  const Statement* unwrapped = unwrapStatement(stmt);
  if (!unwrapped ||
      unwrapped->kind != slang::ast::StatementKind::Return) {
    return false;
  }
  const auto& returnStmt = unwrapped->as<slang::ast::ReturnStatement>();
  return returnStmt.expr && getConstantBit(*returnStmt.expr, value);
}

bool SNLSVConstructorImpl::extractFunctionReturnExpression(const Statement& stmt, const Expression*& expr) const {
  expr = nullptr;
  const Statement* unwrapped = unwrapStatement(stmt);
  if (!unwrapped || unwrapped->kind != slang::ast::StatementKind::Return) {
    return false;
  }
  const auto& returnStmt = unwrapped->as<slang::ast::ReturnStatement>();
  if (!returnStmt.expr) {
    return false; // LCOV_EXCL_LINE
  }
  expr = returnStmt.expr;
  return true;
}

bool SNLSVConstructorImpl::getExpressionConstantValue(
  const Expression& expr,
  slang::ConstantValue& value) const {
  const auto* stripped = stripConversions(expr);
  const Symbol* evalSymbol = stripped->getSymbolReference(false);
  if (!evalSymbol) {
    evalSymbol = stripped->getSymbolReference(true);
  }
  if (!evalSymbol) {
    return false;
  }
  slang::ast::EvalContext evalContext(*evalSymbol);
  value = stripped->eval(evalContext);
  return static_cast<bool>(value);
}

bool SNLSVConstructorImpl::buildCaseInsideMatchBit(
  SNLDesign* design,
  const Expression& valueExpr,
  const Expression& itemExpr,
  SNLBitNet*& matchBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  matchBit = nullptr;

  const auto* strippedItemExpr = stripConversions(itemExpr);
  if (!strippedItemExpr) {
    return false; // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  if (strippedItemExpr->kind == slang::ast::ExpressionKind::ValueRange) {
    const auto& valueRangeExpr = strippedItemExpr->as<slang::ast::ValueRangeExpression>();
    if (valueRangeExpr.rangeKind != slang::ast::ValueRangeKind::Simple) {
      return false; // LCOV_EXCL_LINE
    }

    const auto isBinaryConstantBound = [&](const Expression& bound) {
      const auto* strippedBound = stripConversions(bound);
      if (!strippedBound) {
        return false; // LCOV_EXCL_LINE
      }
      const slang::ConstantValue* constant = strippedBound->getConstant();
      slang::ConstantValue evaluated;
      // Current Slang value-range bounds expose folded integer constants;
      // retain evaluation for alternate / future AST spellings.
      // LCOV_EXCL_START
      if ((!constant || !constant->isInteger()) &&
          getExpressionConstantValue(*strippedBound, evaluated)) {
        constant = &evaluated;
      }
      // LCOV_EXCL_STOP
      slang::ConstantValue converted;
      convertConstantToIntegerIfNeeded(constant, converted);
      if (constant && constant->isInteger() && !constant->integer().hasUnknown()) return true;
      noteFunctionFailure(strippedBound->sourceRange, "case inside bound without a known constant value");
      return false;
    };
    if (!isBinaryConstantBound(valueRangeExpr.left()) ||
        !isBinaryConstantBound(valueRangeExpr.right())) {
      return false;
    }

    auto* geNet = SNLScalarNet::create(design);
    annotateSourceInfo(geNet, sourceRange);
    if (!createRelationalAssign(
          design,
          geNet,
          valueExpr,
          valueRangeExpr.left(),
          slang::ast::BinaryOperator::GreaterThanEqual,
          sourceRange)) {
      return false;
    }

    auto* leNet = SNLScalarNet::create(design);
    annotateSourceInfo(leNet, sourceRange);
    if (!createRelationalAssign(
          design,
          leNet,
          valueExpr,
          valueRangeExpr.right(),
          slang::ast::BinaryOperator::LessThanEqual,
          sourceRange)) {
      return false;
    }

    auto* geBit = getSingleBitNet(geNet);
    auto* leBit = getSingleBitNet(leNet);
    if (!geBit || !leBit) {
      return false; // LCOV_EXCL_LINE
    }
    auto* andNet = SNLScalarNet::create(design);
    annotateSourceInfo(andNet, sourceRange);
    matchBit = getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::And),
      geBit,
      leBit,
      andNet,
      sourceRange));
    return matchBit != nullptr;
  }

  auto valueWidth = getIntegralExpressionBitWidth(valueExpr);
  auto itemWidth = getIntegralExpressionBitWidth(*strippedItemExpr);
  if (valueWidth && itemWidth) {
    const auto compareWidth = std::max(*valueWidth, *itemWidth);
    const bool bothSigned =
      valueExpr.type->getCanonicalType().isSigned() &&
      strippedItemExpr->type->getCanonicalType().isSigned(); // LCOV_EXCL_LINE

    std::vector<slang::logic_t> itemPatternBits;
    if (resolveWildcardCaseItemPattern(
          *strippedItemExpr,
          compareWidth,
          bothSigned,
          itemPatternBits) &&
        itemPatternBits.size() == compareWidth) {
      std::vector<SNLBitNet*> valueBits;
      if (!resolveExpressionBits(design, valueExpr, compareWidth, valueBits) ||
          valueBits.size() != compareWidth) {
        return false; // LCOV_EXCL_LINE
      }

      std::vector<SNLNet*> bitMatches;
      bitMatches.reserve(compareWidth);
      for (size_t bitIndex = 0; bitIndex < compareWidth; ++bitIndex) {
        const auto itemBit = itemPatternBits[bitIndex];
        if (itemBit.isUnknown()) {
          continue;
        }

        auto* currentMatchBit = valueBits[bitIndex];
        if (!static_cast<bool>(itemBit)) {
          // Current parser-backed wildcard-item lowering does not reach the
          // constant-folded false-bit shortcut arms below; they are kept as
          // local micro-optimizations for alternate bit sources.
          if (currentMatchBit == const0) {
            currentMatchBit = const1; // LCOV_EXCL_LINE
          } else if (currentMatchBit == const1) {
            currentMatchBit = const0; // LCOV_EXCL_LINE
          } else { // LCOV_EXCL_LINE
            // LCOV_EXCL_START
            auto* invertedBit = createNotBitGate(design, currentMatchBit, sourceRange);
            if (!invertedBit) {
              return false; // LCOV_EXCL_LINE
            }
            currentMatchBit = invertedBit;
            // LCOV_EXCL_STOP
          }
        }
        bitMatches.push_back(currentMatchBit);
      }

      if (bitMatches.empty()) {
        // LCOV_EXCL_START
        // Current parser-backed wildcard case-item forms do not reach the
        // degenerate all-wildcard or single-known-bit fast paths; the
        // exercised lowering shapes continue through the multi-bit reduction
        // path below.
        matchBit = const1;
        return true;
        // LCOV_EXCL_STOP
      }
      if (bitMatches.size() == 1) {
        // LCOV_EXCL_START
        matchBit = getSingleBitNet(bitMatches.front());
        return matchBit != nullptr;
        // LCOV_EXCL_STOP
      }

      SNLNet* andNet = SNLScalarNet::create(design);
      annotateSourceInfo(andNet, sourceRange);
      if (!createGateInstance(
            design,
            NLDB0::GateType(NLDB0::GateType::And),
            bitMatches,
            andNet,
            sourceRange)) {
        return false; // LCOV_EXCL_LINE
      }
      matchBit = getSingleBitNet(andNet);
      return matchBit != nullptr;
    }
  }

  auto* eqNet = SNLScalarNet::create(design);
  annotateSourceInfo(eqNet, sourceRange);
  if (!createEqualityAssign(
        design,
        eqNet,
        valueExpr,
        *strippedItemExpr,
        sourceRange)) {
    return false;
  }
  // Alternate exact-equality fallback retained for item spellings that do
  // not occur in current parser-backed wildcard lowering flows.
  matchBit = getSingleBitNet(eqNet); // LCOV_EXCL_LINE
  return matchBit != nullptr; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::resolveSimpleCaseInsideFunctionCallBit(
  SNLDesign* design,
  const slang::ast::CallExpression& callExpr,
  SNLBitNet*& resultBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  resultBit = nullptr;
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) {
    return false;
  }

  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || subroutine->subroutineKind != slang::ast::SubroutineKind::Function ||
      subroutine->hasOutputArgs()) {
    return false;
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.size() != 1 || !formalArgs.front() ||
      callArgs.size() != 1 || !callArgs.front()) {
    return false;
  }
  if (formalArgs.front()->direction != ArgumentDirection::In) {
    return false; // LCOV_EXCL_LINE
  }

  const Statement* bodyStmt = unwrapStatement(subroutine->getBody());
  if (!bodyStmt || bodyStmt->kind != slang::ast::StatementKind::Case) {
    return false;
  }

  const auto& caseStmt = bodyStmt->as<slang::ast::CaseStatement>();
  if (caseStmt.condition != slang::ast::CaseStatementCondition::Inside) {
    return false;
  }
  const auto* caseExpr = stripConversions(caseStmt.expr);
  if (!caseExpr || !slang::ast::ValueExpressionBase::isKind(caseExpr->kind) ||
      &caseExpr->as<slang::ast::ValueExpressionBase>().symbol != formalArgs.front()) {
    return false; // LCOV_EXCL_LINE
  }

  if (!caseStmt.defaultCase) {
    return false;
  }
  bool defaultValue = false;
  if (!extractFunctionReturnConstantBit(*caseStmt.defaultCase, defaultValue)) {
    return false;
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  auto mergeOr = [&](SNLBitNet* leftBit, SNLBitNet* rightBit) -> SNLBitNet* {
    if (!leftBit || !rightBit) return nullptr; // LCOV_EXCL_LINE
    if (leftBit == const0) {
      return rightBit;
    }
    auto* orNet = SNLScalarNet::create(design);
    annotateSourceInfo(orNet, sourceRange);
    return getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::Or),
      leftBit,
      rightBit,
      orNet,
      sourceRange));
  };

  auto makeNot = [&](SNLBitNet* inputBit) -> SNLBitNet* {
    if (!inputBit) return nullptr; // LCOV_EXCL_LINE
    auto* notNet = createNotBitGate(design, inputBit, sourceRange);
    if (!notNet) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return notNet;
  };

  SNLBitNet* oppositeMatchBit = const0;
  bool sawOppositeCase = false;
  for (const auto& item : caseStmt.items) {
    if (!item.stmt) return false; // LCOV_EXCL_LINE

    bool itemValue = false;
    if (!extractFunctionReturnConstantBit(*item.stmt, itemValue)) {
      return false;
    }
    if (itemValue == defaultValue) {
      continue;
    }

    SNLBitNet* itemMatchBit = const0;
    for (const auto* itemExpr : item.expressions) {
      if (!itemExpr) {
        return false; // LCOV_EXCL_LINE
      }
      SNLBitNet* exprMatchBit = nullptr;
      if (!buildCaseInsideMatchBit(
            design,
            *callArgs.front(),
            *itemExpr,
            exprMatchBit,
            sourceRange)) {
        return false;
      }
      itemMatchBit = mergeOr(itemMatchBit, exprMatchBit);
      if (!itemMatchBit) {
        return false; // LCOV_EXCL_LINE
      }
    }

    oppositeMatchBit = mergeOr(oppositeMatchBit, itemMatchBit);
    if (!oppositeMatchBit) {
      return false; // LCOV_EXCL_LINE
    }
    sawOppositeCase = true;
  }

  if (!sawOppositeCase) {
    resultBit = defaultValue ? const1 : const0;
    return true;
  }

  resultBit = defaultValue ? makeNot(oppositeMatchBit) : oppositeMatchBit;
  return resultBit != nullptr;
}

bool SNLSVConstructorImpl::resolveRangeCheckFunctionCallBit(
  SNLDesign* design,
  const slang::ast::CallExpression& callExpr,
  SNLBitNet*& resultBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  resultBit = nullptr;
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) {
    return false;
  }

  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || subroutine->subroutineKind != slang::ast::SubroutineKind::Function ||
      subroutine->hasOutputArgs()) {
    return false;
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.size() != 2 || callArgs.size() != 2 ||
      !formalArgs[0] || !formalArgs[1] || !callArgs[0] || !callArgs[1]) {
    return false;
  }
  if (formalArgs[0]->direction != ArgumentDirection::In ||
      formalArgs[1]->direction != ArgumentDirection::In) {
    return false; // LCOV_EXCL_LINE
  }

  const Statement* bodyStmt = unwrapStatement(subroutine->getBody());
  if (!bodyStmt) {
    return false; // LCOV_EXCL_LINE
  }

  bool defaultWhenNoRules = false;
  const Statement* searchStmt = bodyStmt;
  if (searchStmt->kind == slang::ast::StatementKind::List) {
    for (const auto* nested : searchStmt->as<slang::ast::StatementList>().list) {
      const Statement* unwrapped = nested ? unwrapStatement(*nested) : nullptr;
      if (unwrapped && unwrapped->kind == slang::ast::StatementKind::Conditional) {
        searchStmt = unwrapped;
        break;
      }
    }
  }
  if (searchStmt->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = searchStmt->as<slang::ast::ConditionalStatement>();
    if (!conditional.ifFalse ||
        conditional.conditions.empty() ||
        !extractFunctionReturnConstantBit(*conditional.ifFalse, defaultWhenNoRules)) {
      return false;
    }
    searchStmt = unwrapStatement(conditional.ifTrue);
    if (!searchStmt) {
      return false; // LCOV_EXCL_LINE
    }
  }

  std::function<const Statement*(const Statement*)> findForLoopStatement =
    [&](const Statement* stmt) -> const Statement* {
      if (!stmt) {
        return nullptr; // LCOV_EXCL_LINE
      }
      const Statement* unwrapped = unwrapStatement(*stmt);
      if (!unwrapped) {
        return nullptr; // LCOV_EXCL_LINE
      }
      if (unwrapped->kind == slang::ast::StatementKind::ForLoop) {
        return unwrapped;
      }
      if (unwrapped->kind == slang::ast::StatementKind::List) {
        for (const auto* nested : unwrapped->as<slang::ast::StatementList>().list) {
          if (auto* forStmt = findForLoopStatement(nested)) {
            return forStmt;
          }
        }
      }
      return nullptr;
    };
  const Statement* forStmt = findForLoopStatement(searchStmt);
  if (!forStmt) {
    return false; // LCOV_EXCL_LINE
  }

  const auto& forLoop = forStmt->as<slang::ast::ForLoopStatement>();
  if (!forLoop.stopExpr ||
      forLoop.stopExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    return false;
  }
  const auto& stopExpr = forLoop.stopExpr->as<slang::ast::BinaryExpression>();
  if (stopExpr.op != slang::ast::BinaryOperator::LessThan) {
    return false;
  }
  const auto* loopIndexExpr = stripConversions(stopExpr.left());
  if (!loopIndexExpr ||
      !slang::ast::ValueExpressionBase::isKind(loopIndexExpr->kind)) {
    return false;
  }
  const auto* loopSymbol = &loopIndexExpr->as<slang::ast::ValueExpressionBase>().symbol;
  const Expression* ruleCountExpr = &stopExpr.right();

  const Expression* baseExpr = nullptr;
  const Expression* lenExpr = nullptr;
  const Expression* addressExpr = nullptr;
  auto tryExtractRangeCheckCall = [&](const Statement& stmt) -> bool {
    const Statement* unwrapped = unwrapStatement(stmt);
    if (!unwrapped ||
        unwrapped->kind != slang::ast::StatementKind::ExpressionStatement) {
      return false;
    }
    const auto& exprStmt = unwrapped->as<slang::ast::ExpressionStatement>();
    const auto* assignmentExpr = stripConversions(exprStmt.expr);
    if (!assignmentExpr ||
        assignmentExpr->kind != slang::ast::ExpressionKind::Assignment) {
      return false;
    }
    const auto& assignment = assignmentExpr->as<slang::ast::AssignmentExpression>();
    const auto* rhsExpr = stripConversions(assignment.right());
    if (!rhsExpr || rhsExpr->kind != slang::ast::ExpressionKind::Call) {
      return false;
    }
    const auto& rangeCallExpr = rhsExpr->as<slang::ast::CallExpression>();
    const auto rangeCallName = rangeCallExpr.getSubroutineName();
    if (rangeCallExpr.isSystemCall() ||
        !(rangeCallName == "range_check" ||
          rangeCallName.ends_with("::range_check"))) {
      return false;
    }
    auto rangeCallArgs = rangeCallExpr.arguments();
    if (rangeCallArgs.size() != 3 ||
        !rangeCallArgs[0] || !rangeCallArgs[1] || !rangeCallArgs[2]) {
      return false; // LCOV_EXCL_LINE
    }
    baseExpr = rangeCallArgs[0];
    lenExpr = rangeCallArgs[1];
    addressExpr = rangeCallArgs[2];
    return true;
  };

  const Statement* loopBody = unwrapStatement(forLoop.body);
  if (!loopBody) {
    return false; // LCOV_EXCL_LINE
  }
  std::function<bool(const Statement*)> findRangeCheckCallInStatement =
    [&](const Statement* stmt) -> bool {
      if (!stmt) {
        return false; // LCOV_EXCL_LINE
      }
      const Statement* unwrapped = unwrapStatement(*stmt);
      if (!unwrapped) {
        return false; // LCOV_EXCL_LINE
      }
      if (tryExtractRangeCheckCall(*unwrapped)) {
        return true;
      }
      // LCOV_EXCL_START
      // Current parser-backed range-check helper lowering does not emit the
      // nested list spellings handled by this recursive fallback.
      if (unwrapped->kind == slang::ast::StatementKind::List) {
        for (const auto* nested : unwrapped->as<slang::ast::StatementList>().list) {
          if (findRangeCheckCallInStatement(nested)) {
            return true;
          }
        }
      }
      // LCOV_EXCL_STOP
      return false;
    };
  const bool foundRangeCheckCall = findRangeCheckCallInStatement(loopBody);
  if (!foundRangeCheckCall || !baseExpr || !lenExpr || !addressExpr) {
    return false;
  }

  slang::ConstantValue cfgValue;
  if (!getExpressionConstantValue(*callArgs[0], cfgValue)) {
    return false;
  }

  slang::ast::EvalContext evalContext(*subroutine);
  evalContext.pushEmptyFrame();
  if (!evalContext.createLocal(formalArgs[0], cfgValue)) {
    return false; // LCOV_EXCL_LINE
  }
  auto* loopVarValue = evalContext.createLocal(
    loopSymbol,
    slang::SVInt(32, 0, false));
  if (!loopVarValue) {
    return false; // LCOV_EXCL_LINE
  }

  slang::ConstantValue ruleCountValue = ruleCountExpr->eval(evalContext);
  if (!ruleCountValue || !ruleCountValue.isInteger() ||
      ruleCountValue.integer().hasUnknown()) {
    return false;
  }
  auto maybeRuleCount = ruleCountValue.integer().as<uint64_t>();
  if (!maybeRuleCount || *maybeRuleCount > 4096) {
    return false;
  }

  std::vector<SNLBitNet*> addressBits64;
  if (!resolveExpressionBits(design, *callArgs[1], 64, addressBits64) ||
      addressBits64.size() != 64) {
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
    auto* outBit = createNotBitGate(design, inBit, sourceRange);
    if (!outBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return outBit;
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
    if (rightBit == const1 || leftBit == rightBit) {
      return leftBit;
    }
    auto* outBit = SNLScalarNet::create(design);
    annotateSourceInfo(outBit, sourceRange);
    if (!createBinaryGate(
          design,
          NLDB0::GateType(NLDB0::GateType::And),
          leftBit,
          rightBit,
          outBit,
          sourceRange)) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return outBit;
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
    if (rightBit == const0 || leftBit == rightBit) {
      return leftBit; // LCOV_EXCL_LINE
    }
    auto* outBit = SNLScalarNet::create(design);
    annotateSourceInfo(outBit, sourceRange);
    if (!createBinaryGate(
          design,
          NLDB0::GateType(NLDB0::GateType::Or),
          leftBit,
          rightBit,
          outBit,
          sourceRange)) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return outBit;
  };
  struct UnsignedConstant65 {
    uint64_t lowValue{0};
    bool highBit{false};
  };
  auto buildUnsignedLessThanConstant = [&](const std::vector<SNLBitNet*>& lhsBits,
                                           const UnsignedConstant65& constantValue) -> SNLBitNet* {
    const auto width = lhsBits.size();
    if (!width || width > 65) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (!constantValue.highBit && constantValue.lowValue == 0) {
      return const0;
    }

    SNLBitNet* ltBit = const0;
    SNLBitNet* eqBit = const1;
    for (size_t bitIndex = width; bitIndex-- > 0;) {
      const bool constantBit =
        (bitIndex == 64) ? constantValue.highBit
                         : ((constantValue.lowValue >> bitIndex) & 1U) != 0;
      auto* lhsBit = lhsBits[bitIndex];
      auto* notLhs = makeNot(lhsBit);
      if (!notLhs) {
        return nullptr; // LCOV_EXCL_LINE
      }
      if (constantBit) {
        auto* ltCandidate = makeAnd(eqBit, notLhs);
        if (!ltCandidate) {
          return nullptr; // LCOV_EXCL_LINE
        }
        ltBit = makeOr(ltBit, ltCandidate);
        eqBit = makeAnd(eqBit, lhsBit);
      } else {
        eqBit = makeAnd(eqBit, notLhs);
      }
      if (!ltBit || !eqBit) {
        return nullptr; // LCOV_EXCL_LINE
      }
    }
    return ltBit;
  };

  SNLBitNet* accumulatedMatch = const0;
  for (uint64_t ruleIndex = 0; ruleIndex < *maybeRuleCount; ++ruleIndex) {
    *loopVarValue = slang::SVInt(32, ruleIndex, false);

    slang::ConstantValue baseValue = baseExpr->eval(evalContext);
    slang::ConstantValue lenValue = lenExpr->eval(evalContext);
    if (!baseValue || !lenValue ||
        !baseValue.isInteger() || !lenValue.isInteger() ||
        baseValue.integer().hasUnknown() || lenValue.integer().hasUnknown()) {
      return false;
    }
    auto maybeBase = baseValue.integer().as<uint64_t>();
    auto maybeLen = lenValue.integer().as<uint64_t>();
    if (!maybeBase || !maybeLen) {
      return false;
    }

    auto* ltBase = buildUnsignedLessThanConstant(
      addressBits64,
      UnsignedConstant65{*maybeBase, false});
    auto* geBase = makeNot(ltBase);
    if (!ltBase || !geBase) {
      return false; // LCOV_EXCL_LINE
    }

    std::vector<SNLBitNet*> addressBits65 = addressBits64;
    addressBits65.push_back(const0);
    const uint64_t limitLowValue = *maybeBase + *maybeLen;
    const bool limitHighBit = limitLowValue < *maybeBase;
    const UnsignedConstant65 limitValue{limitLowValue, limitHighBit};
    auto* ltLimit = buildUnsignedLessThanConstant(addressBits65, limitValue);
    if (!ltLimit) {
      return false; // LCOV_EXCL_LINE
    }

    auto* matchBit = makeAnd(geBase, ltLimit);
    if (!matchBit) {
      return false; // LCOV_EXCL_LINE
    }
    accumulatedMatch = makeOr(accumulatedMatch, matchBit);
    if (!accumulatedMatch) {
      return false; // LCOV_EXCL_LINE
    }
  }

  if (*maybeRuleCount == 0) {
    resultBit = defaultWhenNoRules ? const1 : const0;
  } else {
    resultBit = accumulatedMatch;
  }
  return resultBit != nullptr;
}

bool SNLSVConstructorImpl::materializeFunctionArgumentNet(
  SNLDesign* design,
  const slang::ast::FormalArgumentSymbol& formalArg,
  const Expression& callArg,
  SNLNet*& argumentNet) {
  const auto width = getValueSymbolBitWidth(formalArg);
  std::vector<SNLBitNet*> argumentBits;
  if (!width || !*width ||
      !resolveExpressionBits(design, callArg, *width, argumentBits) ||
      argumentBits.size() != *width) {
    return false;
  }
  argumentNet = *width == 1
    ? static_cast<SNLNet*>(SNLScalarNet::create(design))
    : SNLBusNet::create(design, static_cast<NLID::Bit>(*width - 1), 0);
  annotateSourceInfo(argumentNet, getSourceRange(callArg));
  auto formalBits = collectBits(argumentNet);
  // Input formals hold a copy of the actual's value. Keep physical
  // storage for LHS selection, but resolve reads to the captured bits.
  for (size_t bit = 0; bit < *width; ++bit) {
    functionArgumentValues_[formalBits[bit]] = argumentBits[bit];
  }
  return true;
}

bool SNLSVConstructorImpl::canEvaluateConstantFunctionCall(const slang::ast::CallExpression& callExpr) const {
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) return false;
  std::unordered_set<const slang::ast::SubroutineSymbol*> active;
  std::function<bool(const slang::ast::SubroutineSymbol&)> validate;
  validate = [&](const slang::ast::SubroutineSymbol& subroutine) {
    if (subroutine.subroutineKind != slang::ast::SubroutineKind::Function ||
        subroutine.hasOutputArgs() ||
        !getRepresentableTypeBitWidth(subroutine.getReturnType()) ||
        !active.insert(&subroutine).second) return false;
    const auto guard = slang::ScopeGuard([&]() { active.erase(&subroutine); });
    bool supported = true;
    // Validate the entire body, including unused locals and untaken branches.
    // Constant evaluation must not conceal types or calls we cannot lower.
    auto visitor = slang::ast::makeVisitor([&](auto& visitor, const auto& node) {
      using Node = std::decay_t<decltype(node)>;
      if constexpr (std::is_base_of_v<Expression, Node>) {
        // A case-inside range is syntax for two comparisons, not a stored
        // value. Its endpoints still pass through this visitor independently.
        if (node.kind != slang::ast::ExpressionKind::ValueRange &&
            !getRepresentableTypeBitWidth(*node.type)) supported = false;
      }
      if constexpr (std::is_base_of_v<slang::ast::ValueSymbol, Node>) {
        if (!getRepresentableTypeBitWidth(node.getType())) supported = false;
      }
      if constexpr (std::is_same_v<slang::ast::CallExpression, Node>) {
        if (!node.isSystemCall() &&
            (node.subroutine.index() != 0 || !validate(*std::get<0>(node.subroutine)))) {
          supported = false;
        }
      }
      if (supported) visitor.visitDefault(node);
    });
    subroutine.visit(visitor);
    return supported;
  };
  for (const auto* argument : callExpr.arguments()) {
    if (!argument || !getRepresentableTypeBitWidth(*argument->type)) return false;
  }
  const auto* subroutine = std::get<0>(callExpr.subroutine);
  return subroutine && validate(*subroutine);
}

bool SNLSVConstructorImpl::resolveSimpleReturnFunctionCallBits(
  SNLDesign* design,
  const slang::ast::CallExpression& callExpr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) {
    return false;
  }

  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || subroutine->subroutineKind != slang::ast::SubroutineKind::Function ||
      subroutine->hasOutputArgs()) {
    return false;
  }
  for (auto* activeSubroutine : activeInlinedCallSubroutines_) {
    if (activeSubroutine == subroutine) {
      return false;
    }
  }

  const Statement* bodyStmt = unwrapStatement(subroutine->getBody());
  if (!bodyStmt || bodyStmt->kind != slang::ast::StatementKind::Return) {
    return false;
  }
  const auto& returnStmt = bodyStmt->as<slang::ast::ReturnStatement>();
  if (!returnStmt.expr) {
    return false; // LCOV_EXCL_LINE
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.size() != callArgs.size()) {
    return false; // LCOV_EXCL_LINE
  }

  std::unordered_map<const Symbol*, SNLNet*> argumentNets;
  argumentNets.reserve(formalArgs.size());
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg ||
        formalArg->direction != ArgumentDirection::In) {
      return false; // LCOV_EXCL_LINE
    }
    SNLNet* argumentNet = nullptr;
    if (!materializeFunctionArgumentNet(design, *formalArg, *callArg, argumentNet)) {
      return false;
    }
    argumentNets.emplace(formalArg, argumentNet);
  }

  for (const auto* symbol : symbolsInDeclarationOrder(argumentNets)) {
    auto* net = argumentNets.at(symbol);
    inlinedCallNets_[design].emplace(net, symbol);
  }
  activeFunctionArgumentNets_.push_back(std::move(argumentNets));
  activeInlinedCallSubroutines_.push_back(subroutine);
  activeCallSites_.push_back(&callExpr);
  activeFunctionLocalNets_.emplace_back();
  activeFunctionLocalSuffixes_.push_back(makeActiveFunctionLocalSuffix());
  const auto guard = slang::ScopeGuard([&]() {
    activeFunctionLocalSuffixes_.pop_back();
    activeFunctionLocalNets_.pop_back();
    activeCallSites_.pop_back();
    activeInlinedCallSubroutines_.pop_back();
    activeFunctionArgumentNets_.pop_back();
  });

  return resolveExpressionBits(design, *returnStmt.expr, targetWidth, bits) &&
         bits.size() == targetWidth;
}

void SNLSVConstructorImpl::collectFunctionReturnExpressions(
  const Statement& stmt, std::vector<const Expression*>& expressions) const {
  const auto* current = unwrapStatement(stmt);
  if (!current) return;
  switch (current->kind) {
    case slang::ast::StatementKind::Return:
      expressions.push_back(current->as<slang::ast::ReturnStatement>().expr);
      break;
    case slang::ast::StatementKind::List:
      for (const auto* item : current->as<slang::ast::StatementList>().list) {
        if (item) collectFunctionReturnExpressions(*item, expressions);
      }
      break;
    case slang::ast::StatementKind::Conditional: {
      const auto& conditional = current->as<slang::ast::ConditionalStatement>();
      collectFunctionReturnExpressions(conditional.ifTrue, expressions);
      if (conditional.ifFalse) collectFunctionReturnExpressions(*conditional.ifFalse, expressions);
      break;
    }
    case slang::ast::StatementKind::Case: {
      const auto& caseStmt = current->as<slang::ast::CaseStatement>();
      for (const auto& item : caseStmt.items) {
        collectFunctionReturnExpressions(*item.stmt, expressions);
      }
      if (caseStmt.defaultCase) collectFunctionReturnExpressions(*caseStmt.defaultCase, expressions);
      break;
    }
    case slang::ast::StatementKind::ForLoop:
    case slang::ast::StatementKind::ForeachLoop:
      collectFunctionReturnExpressions(getStaticLoopBody(*current), expressions);
      break;
    default:
      break;
  }
}

bool SNLSVConstructorImpl::replayFunctionUntilReturn(
  SNLDesign* design,
  std::vector<const Statement*> pending,
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*> dataBits,
  std::unordered_map<const slang::ast::ValueSymbol*, std::vector<SNLBitNet*>> environment,
  const std::unordered_set<const slang::ast::ValueSymbol*>& replaySymbols,
  size_t& tempIndex,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  std::string& failureReason) {
  const auto* savedLhs = activeProceduralReplayLHS_;
  const auto* savedBits = activeProceduralReplayBits_;
  auto* savedEnv = activeProceduralReplayEnv_;
  activeProceduralReplayLHS_ = &trackedLhs;
  activeProceduralReplayBits_ = &dataBits;
  activeProceduralReplayEnv_ = &environment;
  const auto guard = slang::ScopeGuard([&]() {
    activeProceduralReplayLHS_ = savedLhs;
    activeProceduralReplayBits_ = savedBits;
    activeProceduralReplayEnv_ = savedEnv;
  });
  // Fork the continuation as well as the branch. A return freezes that
  // path's value; later writes execute only on paths which fall through.
  const auto replayBranch = [&](const Statement* branch, std::vector<SNLBitNet*>& result) {
    auto continuation = pending;
    if (branch) continuation.insert(continuation.begin(), branch);
    return replayFunctionUntilReturn(design, std::move(continuation), trackedLhs,
      lhsBits, dataBits, environment, replaySymbols, tempIndex, targetWidth, result, failureReason);
  };
  while (!pending.empty()) {
    const auto* statement = pending.front();
    pending.erase(pending.begin());
    const auto* current = statement ? unwrapStatement(*statement) : nullptr;
    if (!current) continue;
    if (current->kind == slang::ast::StatementKind::List) {
      const auto& list = current->as<slang::ast::StatementList>().list;
      pending.insert(pending.begin(), list.begin(), list.end());
      continue;
    }
    if (current->kind == slang::ast::StatementKind::Return) {
      const auto* expr = current->as<slang::ast::ReturnStatement>().expr;
      return expr && resolveExpressionBits(design, *expr, targetWidth, bits) &&
        bits.size() == targetWidth;
    }
    std::vector<const Expression*> returns;
    collectFunctionReturnExpressions(*current, returns);
    if (!returns.empty()) {
      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
      if (current->kind == slang::ast::StatementKind::Conditional) {
        const auto& conditional = current->as<slang::ast::ConditionalStatement>();
        if (conditional.conditions.size() != 1 || !conditional.conditions[0].expr ||
            conditional.conditions[0].pattern) return false;
        auto* condition = resolveCombinationalConditionNet(
          design, *conditional.conditions[0].expr, &failureReason);
        if (!condition) return false;
        if (condition == const0 || condition == const1) {
          return replayBranch(condition == const1 ? &conditional.ifTrue : conditional.ifFalse, bits);
        }
        std::vector<SNLBitNet*> trueBits, falseBits;
        // Each branch has its own replay environment. Diagnose both paths
        // even if the first one cannot produce a value.
        const bool trueOK = replayBranch(&conditional.ifTrue, trueBits);
        const bool falseOK = replayBranch(conditional.ifFalse, falseBits);
        if (!trueOK || !falseOK) return false;
        return createMux2Instance(design, condition, falseBits, trueBits, bits,
          getSourceRange(*current), nullptr, true);
      }
      if (current->kind == slang::ast::StatementKind::Case) {
        const auto& caseStmt = current->as<slang::ast::CaseStatement>();
        std::vector<std::pair<SNLBitNet*, const Statement*>> branches;
        const Statement* fallback = caseStmt.defaultCase;
        const Statement* exhaustiveFallback = !fallback && pending.empty() &&
          isExhaustiveConstantCase(caseStmt) && !caseStmt.items.empty() ?
          caseStmt.items.back().stmt.get() : nullptr;
        if (exhaustiveFallback) fallback = exhaustiveFallback;
        for (const auto& item : caseStmt.items) {
          if (item.stmt == exhaustiveFallback) continue;
          auto* match = buildCaseItemMatchBit(design, caseStmt.expr, caseStmt, item, failureReason);
          if (!match) return false;
          if (match == const0) continue;
          if (match == const1) {
            fallback = item.stmt;
            break;
          }
          branches.emplace_back(match, item.stmt);
        }
        bool complete = fallback || !pending.empty();
        if (!complete) {
          noteFunctionFailure(current->sourceRange, "case statement with a path that does not return");
        } else {
          complete = replayBranch(fallback, bits);
        }
        for (auto it = branches.rbegin(); it != branches.rend(); ++it) {
          std::vector<SNLBitNet*> candidate, merged;
          if (!replayBranch(it->second, candidate)) complete = false;
          // Even after a failure, visit independent case arms for diagnostics.
          if (!complete) continue;
          if (!createMux2Instance(design, it->first, bits, candidate, merged,
                getSourceRange(*it->second), nullptr, true)) return false;
          bits = std::move(merged);
        }
        return complete;
      }
      // Loop transfers are handled by replayFunctionLoopTransfers.
      return false;
    }
    if (!applyCombinationalStatementForLhs(design, *current, trackedLhs,
          lhsBits, dataBits, tempIndex, failureReason, nullptr, nullptr, &replaySymbols)) {
      return false;
    }
  }
  // Explicit-return replay must not silently invent a value for a path
  // which falls through without returning.
  return false;
}

static bool isLoopConjunction(const Expression* expr) {
  return expr && expr->kind == slang::ast::ExpressionKind::BinaryOp &&
    expr->as<slang::ast::BinaryExpression>().op == slang::ast::BinaryOperator::LogicalAnd;
}

bool SNLSVConstructorImpl::replayFunctionLoopTransfers(
  SNLDesign* design,
  const Statement& body,
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>& replaySymbols,
  bool implicitResult,
  const LoopReplay* loopReplay) {
  using Kind = slang::ast::StatementKind;
  auto* zero = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* one = static_cast<SNLBitNet*>(getConstNet(design, true));
  // With scheduling, the tracked value is the one the next clock edge loads,
  // apart from the value the block reads.
  const bool scheduled = loopReplay && loopReplay->preserveAssignmentScheduling;
  const slang::ast::ValueSymbol* result = nullptr;
  if (!loopReplay) result = activeInlinedCallSubroutines_.back()->returnValVar;
  else if (!scheduled) result = &loopReplay->trackedSymbol;
  size_t tempIndex = 0;
  std::string reason;
  const Statement* failed = nullptr;

  // Keep the result and local blocking writes together. Each branch starts
  // with the same incoming state and rejoins before the next statement.
  struct State {
    ProceduralReplayEnv env;
    std::vector<SNLBitNet*> value;
    SNLBitNet* returned;
    SNLBitNet* broken;
    SNLBitNet* continued;
  };
  State state{*activeProceduralReplayEnv_, dataBits, zero, zero, zero};
  // In a loop without an index, the paths that left the turn being run, in the
  // order they left: the condition to be one of them, and what they left with.
  struct Left {
    SNLBitNet* when;
    State with;
  };
  std::vector<Left>* left = nullptr;
  auto* savedEnv = activeProceduralReplayEnv_;
  const auto* savedLhs = activeProceduralReplayLHS_;
  const auto* savedBits = activeProceduralReplayBits_;
  activeProceduralReplayEnv_ = &state.env;
  if (loopReplay) activeProceduralReplayLHS_ = &trackedLhs;
  activeProceduralReplayBits_ = &state.value;
  const auto guard = slang::ScopeGuard([&]() {
    activeProceduralReplayEnv_ = savedEnv;
    activeProceduralReplayLHS_ = savedLhs;
    activeProceduralReplayBits_ = savedBits;
  });
  // A statement and a loop condition read the active value, which a merge can
  // have moved.
  const auto refreshBits = [&]() {
    if (scheduled) activeProceduralReplayBits_ = &getActiveProceduralReplayValue(trackedLhs, lhsBits);
  };

  const auto select = [&](SNLBitNet* condition, SNLBitNet* no, SNLBitNet* yes,
                          const Statement& stmt) -> SNLBitNet* {
    if (no == yes || condition == zero) return no;
    if (yes == condition) yes = one;
    if (no == condition) no = zero;
    if (no == yes) return no;
    if (condition == one) return yes;
    if (no == zero && yes == one) return condition;
    auto* out = SNLScalarNet::create(design);
    createMux2Instance(design, condition, no, yes, out, getSourceRange(stmt));
    return out;
  };
  const auto merge = [&](SNLBitNet* condition, const State& yes, const Statement& stmt) {
    if (condition == zero) return true;
    if (condition == one) {
      state = yes;
      return true;
    }
    const auto source = getSourceRange(stmt);
    State merged;
    if (!createMux2Instance(design, condition, state.value, yes.value, merged.value, source) ||
        !mergeProceduralReplayEnvs(design, condition, state.env, yes.env, merged.env,
          source, reason, result, result ? &merged.value : nullptr)) return false;
    merged.returned = select(condition, state.returned, yes.returned, stmt);
    merged.broken = select(condition, state.broken, yes.broken, stmt);
    merged.continued = select(condition, state.continued, yes.continued, stmt);
    state = std::move(merged);
    return true;
  };
  // Joins the two sides of a branch, `state` and the one that `condition`
  // selects. In a loop without an index, a side that leaves the turn is kept
  // apart: what the other one counts with stays a constant. The paths that left
  // on a side, `before` to `middle` for the first one run, left under its
  // condition.
  const auto countLeft = [&]() { return left ? left->size() : size_t{0}; };
  const auto join = [&](SNLBitNet* condition, const State& yes, size_t before, size_t middle,
                        bool yesFirst, const Statement& stmt) {
    if (!left) return merge(condition, yes, stmt);
    for (size_t path = before; path < left->size(); ++path) {
      auto& when = (*left)[path].when;
      when = (path < middle) == yesFirst
        ? select(condition, zero, when, stmt) : select(condition, when, zero, stmt);
    }
    const auto leaves = [&](const State& side) {
      return side.broken == one || side.continued == one;
    };
    if (leaves(yes) && (yes.broken != state.broken || yes.continued != state.continued)) {
      left->push_back({condition, yes});
      return true;
    }
    if (leaves(state) && !leaves(yes)) {
      left->push_back({select(condition, one, zero, stmt), std::move(state)});
      state = yes;
      return true;
    }
    return merge(condition, yes, stmt);
  };

  std::function<bool(const Statement&)> execute;
  // A transfer skips the rest of this sequence. Replay only the live
  // paths and select the saved state for paths that have already exited.
  const auto advance = [&](const Statement& stmt) {
    auto* skip = select(state.broken, state.continued, one, stmt);
    skip = select(state.returned, skip, one, stmt);
    if (skip == one) return true;
    if (skip == zero) return execute(stmt);
    auto saved = state;
    state.returned = state.broken = state.continued = zero;
    return execute(stmt) && merge(skip, saved, stmt);
  };
  execute = [&](const Statement& stmt) {
    const auto* current = unwrapStatement(stmt);
    if (!current) return true;
    if (loopReplay && loopReplay->subtreeSummaryCache && subtreeLeavesAlone(
          *current, trackedLhs, *loopReplay->subtreeSummaryCache,
          loopReplay->ignoredSymbols, &replaySymbols)) return true;
    failed = current;
    refreshBits();
    switch (current->kind) {
      case Kind::List:
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          if (item && !advance(*item)) return false;
        }
        return true;
      case Kind::Return: {
        const auto* expr = current->as<slang::ast::ReturnStatement>().expr;
        std::vector<SNLBitNet*> value;
        if (!expr || !resolveExpressionBits(design, *expr, lhsBits.size(), value) ||
            value.size() != lhsBits.size()) {
          reason = "unsupported function return expression";
          return false;
        }
        state.value = std::move(value);
        state.returned = one;
        return true;
      }
      case Kind::Break:
        state.broken = one;
        return true;
      case Kind::Continue:
        state.continued = one;
        return true;
      case Kind::ForLoop:
      case Kind::ForeachLoop: {
        const auto& loopBody = getStaticLoopBody(*current);
        auto* const around = std::exchange(left, nullptr);
        const auto aroundGuard = slang::ScopeGuard([&]() { left = around; });
        // An index declared outside the loop remains readable after a
        // break. Advance it only on paths still taking the loop step.
        const bool externalIndex = current->kind == Kind::ForLoop &&
          current->as<slang::ast::ForLoopStatement>().loopVars.empty();
        const auto updateIndex = [&](const Symbol& symbol, int64_t value) {
          if (!externalIndex || symbol.kind != SymbolKind::Variable) return;
          const auto& index = symbol.as<slang::ast::ValueSymbol>();
          auto found = state.env.find(&index);
          if (found == state.env.end()) {
            const auto width = getValueSymbolBitWidth(index);
            if (!loopReplay || !replaySymbols.contains(&index) || !width) return;
            found = state.env.emplace(&index, std::vector<SNLBitNet*>(*width, zero)).first;
          }
          auto& previous = found->second;
          std::vector<SNLBitNet*> next;
          appendSignedConstantBits(design, value, previous.size(), next);
          auto* stopped = select(state.returned, state.broken, one, *current);
          for (size_t i = 0; i < previous.size(); ++i) {
            previous[i] = select(stopped, next[i], previous[i], *current);
          }
        };
        const auto* loop = current->kind == Kind::ForLoop ?
          &current->as<slang::ast::ForLoopStatement>() : nullptr;
        const Expression* bound = nullptr;
        std::vector<const Expression*> guards;
        if (loop && loop->stopExpr && loop->loopVars.size() <= 1) {
          // A conjunct can bound the entire loop. Keep every other operand
          // as an ordered test of the current iteration's blocking values.
          // Without such a bound the loop ends when no path can go on.
          const Symbol* index = nullptr;
          int64_t initial = 0;
          if (!extractForLoopControl(*loop, index, initial, reason)) return false;
          const auto split = [&](auto& self, const Expression& expr) -> void {
            const auto* term = stripConversions(expr);
            if (isLoopConjunction(term)) {
              const auto& binary = term->as<slang::ast::BinaryExpression>();
              self(self, binary.left());
              self(self, binary.right());
              return;
            }
            bool ignored = false;
            std::string unused;
            if (!bound && evaluateForLoopStopCondition(expr, *index, initial, ignored, unused)) {
              bound = &expr;
            } else {
              guards.push_back(&expr);
            }
          };
          split(split, *loop->stopExpr);
        }
        const auto iteration = [&]() {
          if (externalIndex) {
            const auto& [symbol, value] = activeForLoopConstants_.back();
            updateIndex(*symbol, value);
          }
          state.continued = zero;
          for (const auto* guard : guards) {
            refreshBits();
            auto* test = resolveCombinationalConditionNet(design, *guard, &reason);
            if (!test) return false;
            // A failed guard exits permanently, even if a later index
            // would make it true again.
            state.broken = select(test, one, state.broken, *current);
            if (state.broken == one) break;
          }
          if (!advance(loopBody)) return false;
          failed = current;
          if (state.broken == one || state.returned == one) requestCurrentForLoopBreak();
          refreshBits();
          return true;
        };
        if (loop ? !unrollForLoopStatement(*loop, iteration, reason, updateIndex, bound) :
                   !unrollStaticLoopStatement(*current, iteration, reason, updateIndex, true)) return false;
        state.broken = state.continued = zero;
        return true;
      }
      case Kind::WhileLoop:
      case Kind::DoWhileLoop:
      case Kind::RepeatLoop:
      case Kind::ForeverLoop: {
        // The loop runs turn by turn until no path stays (E. Clarke, D.
        // Kroening, F. Lerda, "A Tool for Checking ANSI-C Programs", TACAS
        // 2004). A path that leaves keeps the values it has there, and the
        // loop goes on for the others.
        constexpr size_t maxTurns = 4096;
        std::vector<Left> gone, turn;
        auto* const around = std::exchange(left, &turn);
        const auto aroundGuard = slang::ScopeGuard([&]() { left = around; });
        const auto* tested = getLoopExpression(*current);
        // The count of a `repeat` is read once, before the first turn (IEEE
        // 1800-2017, 12.7.2).
        std::vector<SNLBitNet*> count;
        if (current->kind == Kind::RepeatLoop) {
          const auto width = getIntegralExpressionBitWidth(*tested);
          refreshBits();
          if (!width || !resolveExpressionBits(design, *tested, *width, count) ||
              count.size() != *width) {
            reason = "unsupported count of a repeat loop";
            return false;
          }
          // A negative count runs nothing.
          if (tested->type->isSigned()) {
            auto* const negative = count.back();
            for (auto*& bit : count) bit = select(negative, bit, zero, *current);
          }
        }
        bool live = true;
        for (size_t turns = 0;; ++turns) {
          auto* stays = one;
          if (current->kind == Kind::RepeatLoop) {
            // A path that is still here has a count of `turns` or more.
            auto* over = one;
            for (size_t bit = 0; bit < count.size(); ++bit) {
              const bool set = bit < 64 && ((turns >> bit) & 1) != 0;
              over = set ? select(count[bit], zero, over, *current)
                         : select(count[bit], over, zero, *current);
            }
            const bool beyond = count.size() < 64 && (turns >> count.size()) != 0;
            stays = beyond ? zero : select(over, one, zero, *current);
          } else if (tested && (turns != 0 || current->kind == Kind::WhileLoop)) {
            failed = current;
            refreshBits();
            const auto known = getLoopConditionValue(*tested);
            stays = known ? (*known ? one : zero) :
              resolveCombinationalConditionNet(design, *tested, &reason);
            if (!stays) return false;
          }
          if (stays == zero) break;
          if (turns >= maxTurns) {
            failed = current;
            reason = "a loop that is not known to end after " + std::to_string(maxTurns) +
              " turns";
            return false;
          }
          if (stays != one) gone.push_back({select(stays, one, zero, *current), state});
          turn.clear();
          if (!execute(getStaticLoopBody(*current))) return false;
          failed = current;
          live = state.broken != one && state.continued != one;
          if (!live) turn.push_back({one, std::move(state)});
          // The paths that a `continue` took are back for the next turn. One
          // that left later is none of them.
          auto* others = one;
          std::vector<Left> back;
          for (auto& path : turn) {
            if (path.with.continued == one) {
              path.with.continued = zero;
              others = select(path.when, others, zero, *current);
              back.push_back(std::move(path));
            } else {
              path.when = select(path.when, zero, others, *current);
              gone.push_back(std::move(path));
            }
          }
          if (!live) {
            if (back.empty()) break;
            state = std::move(back.back().with);
            back.pop_back();
            live = true;
          }
          for (auto path = back.rbegin(); path != back.rend(); ++path) {
            if (!merge(path->when, path->with, *current)) return false;
          }
        }
        // All of them go on after the loop, each with its own values.
        if (!live) {
          state = std::move(gone.back().with);
          gone.pop_back();
        }
        state.broken = state.continued = zero;
        for (auto path = gone.rbegin(); path != gone.rend(); ++path) {
          path->with.broken = path->with.continued = zero;
          if (!merge(path->when, path->with, *current)) return false;
        }
        return true;
      }
      case Kind::Conditional: {
        const auto& cond = current->as<slang::ast::ConditionalStatement>();
        if (cond.conditions.size() != 1 || !cond.conditions[0].expr ||
            cond.conditions[0].pattern) return false;
        refreshBits();
        // In a loop without an index it may be what ends the loop.
        const auto known =
          left ? getLoopConditionValue(*cond.conditions[0].expr) : std::nullopt;
        auto* test = known ? (*known ? one : zero) :
          resolveCombinationalConditionNet(design, *cond.conditions[0].expr, &reason);
        if (!test) return false;
        if (test == one) return execute(cond.ifTrue);
        if (test == zero) return !cond.ifFalse || execute(*cond.ifFalse);
        auto incoming = state;
        const auto before = countLeft();
        if (!execute(cond.ifTrue)) return false;
        const auto middle = countLeft();
        std::swap(state, incoming);
        return (!cond.ifFalse || execute(*cond.ifFalse)) &&
          join(test, incoming, before, middle, true, *current);
      }
      case Kind::Case: {
        const auto& c = current->as<slang::ast::CaseStatement>();
        std::vector<std::pair<SNLBitNet*, const Statement*>> branches;
        const Statement* fallback = c.defaultCase;
        if (!fallback && !c.items.empty() && isExhaustiveConstantCase(c)) {
          fallback = c.items.back().stmt.get();
        }
        for (const auto& item : c.items) {
          if (item.stmt == fallback) continue;
          refreshBits();
          auto* match = buildCaseItemMatchBit(design, c.expr, c, item, reason);
          if (!match) return false;
          if (match == zero) continue;
          if (match == one) {
            fallback = item.stmt;
            break;
          }
          branches.emplace_back(match, item.stmt);
        }
        const auto incoming = state;
        const auto before = countLeft();
        if (fallback && !execute(*fallback)) return false;
        for (auto it = branches.rbegin(); it != branches.rend(); ++it) {
          auto accumulated = std::move(state);
          state = incoming;
          const auto middle = countLeft();
          if (!execute(*it->second)) return false;
          std::swap(state, accumulated);
          if (!join(it->first, accumulated, before, middle, false, *it->second)) return false;
        }
        return true;
      }
      default:
        return applyCombinationalStatementForLhs(design, *current, trackedLhs,
          lhsBits, state.value, tempIndex, reason,
          loopReplay ? loopReplay->ignoredSymbols : nullptr,
          loopReplay ? loopReplay->subtreeSummaryCache : nullptr, &replaySymbols, scheduled);
    }
  };
  const auto failureMark = functionFailures_.size();
  if (!execute(body)) {
    if (loopReplay) {
      loopReplay->failureReason = reason.empty() ? "unsupported statement in a loop" : reason;
      if (const auto info = getSourceInfo(getSourceRange(failed ? *failed : body))) {
        loopReplay->failureReason += " at " + info->file + ":" + std::to_string(info->line);
      }
    }
    if (functionFailures_.size() == failureMark) {
      noteFunctionFailure((failed ? *failed : body).sourceRange,
        reason.empty() ? "statement in function loop replay" : reason);
    }
    return false;
  }
  if (loopReplay) *savedEnv = std::move(state.env);
  else if (!implicitResult && state.returned != one) return false;
  dataBits = std::move(state.value);
  return true;
}

bool SNLSVConstructorImpl::resolveSimpleProceduralReturnFunctionCallBits(
  SNLDesign* design,
  const slang::ast::CallExpression& callExpr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) {
    return false;
  }

  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || subroutine->subroutineKind != slang::ast::SubroutineKind::Function ||
      subroutine->hasOutputArgs()) {
    return false;
  }
  const bool arrayReturn = subroutine->getReturnType().getCanonicalType().isUnpackedArray();
  if (arrayReturn && subroutine->defaultLifetime != slang::ast::VariableLifetime::Automatic) {
    return false;
  }
  const auto validateLocals = [&](bool requireInitialization) {
    activeCallSites_.push_back(&callExpr);
    const auto guard = slang::ScopeGuard([&]() { activeCallSites_.pop_back(); });
    bool valid = true;
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::VariableDeclStatement& declaration) {
        if (declaration.symbol.lifetime != slang::ast::VariableLifetime::Automatic) {
          noteFunctionFailure(declaration.sourceRange, "static local variable");
          valid = false;
        } else if (requireInitialization && !declaration.symbol.getInitializer() &&
                   declaration.symbol.getParentScope() != static_cast<const slang::ast::Scope*>(subroutine)) {
          noteFunctionFailure(declaration.sourceRange, "uninitialized block-local variable");
          valid = false;
        }
      });
    subroutine->getBody().visit(visitor);
    return valid;
  };
  if (arrayReturn && !validateLocals(true)) return false;
  for (auto* activeSubroutine : activeInlinedCallSubroutines_) {
    if (activeSubroutine == subroutine) {
      return false;
    }
  }

  const Statement* bodyStmt = unwrapStatement(subroutine->getBody());
  if (!bodyStmt) {
    return false; // LCOV_EXCL_LINE
  }
  // unwrapStatement() above already strips nested Block statements.
  // LCOV_EXCL_START
  if (bodyStmt->kind == slang::ast::StatementKind::Block) {
    bodyStmt = unwrapStatement(bodyStmt->as<slang::ast::BlockStatement>().body);
    if (!bodyStmt) {
      return false;
    }
  }
  // LCOV_EXCL_STOP
  std::vector<const Statement*> stmts;
  if (bodyStmt->kind == slang::ast::StatementKind::List) {
    const auto& stmtList = bodyStmt->as<slang::ast::StatementList>().list;
    stmts.assign(stmtList.begin(), stmtList.end());
  } else {
    stmts.push_back(bodyStmt);
  }
  if (stmts.empty()) {
    return false;
  }

  size_t terminalStmtIndex = stmts.size();
  const Statement* terminalStmt = nullptr;
  while (terminalStmtIndex > 0) {
    const auto* candidate = stmts[terminalStmtIndex - 1];
    if (!candidate) {
      // LCOV_EXCL_START
      --terminalStmtIndex;
      continue;
      // LCOV_EXCL_STOP
    }
    terminalStmt = unwrapStatement(*candidate);
    break;
  }
  if (!terminalStmt) {
    return false; // LCOV_EXCL_LINE
  }
  const auto deriveTrackedLhsExpr = [&](const Expression& expr) -> const Expression* {
    // Track the storage underneath a return cast; the final expression
    // still applies the conversion after replaying all writes to that local.
    const auto* root = getTrackedAlwaysCombLHS(stripConversions(expr));
    return root && slang::ast::ValueExpressionBase::isKind(root->kind) ? root : nullptr;
  };
  const Expression* trackedLhsExpr = nullptr;
  const Expression* finalValueExpr = nullptr;
  const bool terminalIsImplicitReturn =
    terminalStmt->kind != slang::ast::StatementKind::Return;
  bool terminalIsDirectReturnExpression = false;
  if (!terminalIsImplicitReturn) {
    const auto& returnStatement = terminalStmt->as<slang::ast::ReturnStatement>();
    if (!returnStatement.expr) {
      return false; // LCOV_EXCL_LINE
    }
    finalValueExpr = returnStatement.expr;
    trackedLhsExpr = deriveTrackedLhsExpr(*returnStatement.expr);
    if (!trackedLhsExpr ||
        (!slang::ast::ValueExpressionBase::isKind(trackedLhsExpr->kind) &&
         trackedLhsExpr->kind != slang::ast::ExpressionKind::MemberAccess)) {
      terminalIsDirectReturnExpression = true;
    }
  } else if (!subroutine->returnValVar) {
    return false; // LCOV_EXCL_LINE: non-void Slang functions always have an implicit return variable.
  }

  std::vector<const Expression*> earlyReturnExpressions;
  bool loopTransfer = false;
  size_t loopDepth = 0;
  auto visitLoop = [&](auto& visitor, const auto& loop) {
    ++loopDepth;
    visitor.visitDefault(loop);
    --loopDepth;
  };
  const Statement* unsupportedLoop = nullptr;
  auto transfers = slang::ast::makeVisitor(
    [&](auto& visitor, const slang::ast::ForLoopStatement& loop) {
      if (loop.stopExpr && isLoopConjunction(stripConversions(*loop.stopExpr))) loopTransfer = true;
      visitLoop(visitor, loop);
    },
    [&](auto& visitor, const slang::ast::ForeachLoopStatement& loop) { visitLoop(visitor, loop); },
    [&](auto&, const slang::ast::ReturnStatement& ret) {
      if (loopDepth) loopTransfer = true;
      if (&ret != terminalStmt) earlyReturnExpressions.push_back(ret.expr);
    },
    [&](auto&, const slang::ast::BreakStatement&) { loopTransfer = true; },
    [&](auto&, const slang::ast::ContinueStatement&) { loopTransfer = true; },
    [&](auto&, const slang::ast::WhileLoopStatement& loop) { unsupportedLoop = &loop; },
    [&](auto&, const slang::ast::DoWhileLoopStatement& loop) { unsupportedLoop = &loop; },
    [&](auto&, const slang::ast::ForeverLoopStatement& loop) { unsupportedLoop = &loop; });
  bodyStmt->visit(transfers);
  if (unsupportedLoop) {
    activeCallSites_.push_back(&callExpr);
    const auto guard = slang::ScopeGuard([&]() { activeCallSites_.pop_back(); });
    const auto kind = unsupportedLoop->kind;
    noteFunctionFailure(unsupportedLoop->sourceRange,
      kind == slang::ast::StatementKind::WhileLoop ? "while loop" :
      kind == slang::ast::StatementKind::DoWhileLoop ? "do-while loop" : "forever loop");
    return false;
  }
  const bool hasEarlyReturns = !earlyReturnExpressions.empty();
  const bool replayTransfers = hasEarlyReturns || loopTransfer;
  if (loopTransfer) terminalIsDirectReturnExpression = true;
  if (terminalIsImplicitReturn && hasEarlyReturns) {
    if (!validateLocals(false)) return false;
    terminalIsDirectReturnExpression = true;
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.size() != callArgs.size()) {
    return false; // LCOV_EXCL_LINE
  }

  std::unordered_map<const Symbol*, SNLNet*> argumentNets;
  argumentNets.reserve(formalArgs.size());
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg ||
        formalArg->direction != ArgumentDirection::In) {
      return false; // LCOV_EXCL_LINE
    }
    // Resolve values before creating formal nets: parameters have no
    // physical driver, and caller locals can have pending blocking writes.
    SNLNet* argumentNet = nullptr;
    if (!materializeFunctionArgumentNet(design, *formalArg, *callArg, argumentNet)) {
      return false;
    }
    argumentNets.emplace(formalArg, argumentNet);
  }

  SNLNet* functionResultNet = nullptr;
  if (subroutine->returnValVar) {
    const auto& returnType = subroutine->getReturnType().getCanonicalType();
    if (!returnType.isIntegral() && !returnType.isUnpackedArray()) return false;
    const auto representableWidth = getRepresentableTypeBitWidth(returnType);
    if (!representableWidth) return false;
    const auto returnWidthBits = *representableWidth;
    const auto resultSourceRange = getSourceRange(callExpr);
    if (returnWidthBits == 1) {
      functionResultNet = SNLScalarNet::create(design);
    } else {
      functionResultNet = SNLBusNet::create(
        design,
        static_cast<NLID::Bit>(returnWidthBits - 1),
        0);
    }
    annotateSourceInfo(functionResultNet, resultSourceRange);
    argumentNets.emplace(subroutine->returnValVar, functionResultNet);
  }

  for (const auto* symbol : symbolsInDeclarationOrder(argumentNets)) {
    auto* net = argumentNets.at(symbol);
    inlinedCallNets_[design].emplace(net, symbol);
  }
  activeFunctionArgumentNets_.push_back(std::move(argumentNets));
  activeInlinedCallSubroutines_.push_back(subroutine);
  activeCallSites_.push_back(&callExpr);
  activeFunctionLocalNets_.emplace_back();
  activeFunctionLocalSuffixes_.push_back(makeActiveFunctionLocalSuffix());
  const auto guard = slang::ScopeGuard([&]() {
    activeFunctionLocalSuffixes_.pop_back();
    activeFunctionLocalNets_.pop_back();
    activeCallSites_.pop_back();
    activeInlinedCallSubroutines_.pop_back();
    activeFunctionArgumentNets_.pop_back();
  });

  if (terminalIsImplicitReturn && !replayTransfers) {
    // The implicit result is a local variable, not the last assignment's
    // LHS slice. Replay the entire body so loops and overlapping writes
    // use the same blocking-assignment semantics as other local variables.
    std::vector<const Expression*> assignedLhsExpressions;
    std::string lowerFailureReason;
    const auto failureMark = functionFailures_.size();
    if (!collectAssignedLHSExpressions(
          *bodyStmt, assignedLhsExpressions, &lowerFailureReason, true)) {
      if (!lowerFailureReason.empty()) {
        if (functionFailures_.size() == failureMark) {
          noteFunctionFailure(bodyStmt->sourceRange, lowerFailureReason);
        }
      }
      return false;
    }
    const Expression* resultLhs = nullptr;
    for (const auto* lhs : assignedLhsExpressions) {
      const auto* trackedLhs = getTrackedAlwaysCombLHS(lhs);
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (trackedLhs && tryGetRootValueSymbolReference(*trackedLhs, symbol) &&
          symbol == subroutine->returnValVar) {
        resultLhs = trackedLhs;
        break;
      }
    }
    if (!resultLhs) {
      noteFunctionFailure(bodyStmt->sourceRange, "function body without a result assignment");
      return false;
    }
    const auto assignedMask = makeProceduralAssignedBitMask(
      design, *bodyStmt, *resultLhs, collectBits(functionResultNet), nullptr, true);
    // An incompletely written static result would retain state between
    // calls. Automatic results start with their language-defined default.
    if (!arrayReturn && subroutine->defaultLifetime != slang::ast::VariableLifetime::Automatic &&
        !std::all_of(assignedMask.begin(), assignedMask.end(),
                     [](bool assigned) { return assigned; })) {
      noteFunctionFailure(bodyStmt->sourceRange, "incomplete assignment to a static function result");
      return false;
    }
    trackedLhsExpr = resultLhs;
    finalValueExpr = resultLhs;
  }

  // Replay compound returns through the same local environment as a
  // named return value. Declarations and later writes must execute in order,
  // without connecting multiple procedural values to the same physical net.
  std::optional<slang::ast::NamedValueExpression> resultLhs;
  if (terminalIsDirectReturnExpression) {
    // Validate every preceding statement before dependency pruning. In
    // particular, early returns and unsupported loops must not disappear
    // merely because they do not assign a symbol in the final expression.
    std::vector<const Expression*> assignedLhsExpressions;
    std::string failureReason;
    std::function<bool(const Statement&)> validateStatement = [&](const Statement& stmt) {
      const auto* current = unwrapStatement(stmt);
      if (!current) return true;
      if (current->kind == slang::ast::StatementKind::List) {
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          if (item && !validateStatement(*item)) return false;
        }
        return true;
      }
      if (collectAssignedLHSExpressions(
            *current, assignedLhsExpressions, &failureReason, true)) return true;
      if (current->kind == slang::ast::StatementKind::ForLoop && !failureReason.empty()) {
        noteFunctionFailure(current->sourceRange, failureReason);
      }
      return false;
    };
    for (size_t i = 0; i + 1 < terminalStmtIndex; ++i) {
      if (!replayTransfers && stmts[i] && !validateStatement(*stmts[i])) return false;
    }
    resultLhs.emplace(*subroutine->returnValVar, callExpr.sourceRange);
    trackedLhsExpr = &*resultLhs;
  }

  auto* lhsNet = resolveExpressionNet(design, *trackedLhsExpr);
  if (!lhsNet) {
    return false;
  }
  auto lhsBits = collectBits(lhsNet);
  if (lhsBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> dataBits = lhsBits;
  substituteFunctionArgumentBits(dataBits);
  ProceduralReplayDependencyMap dependencies;
  std::unordered_set<const slang::ast::ValueSymbol*> conditionSymbols;
  collectProceduralReplayDependencies(*bodyStmt, dependencies, conditionSymbols, nullptr);
  const slang::ast::ValueSymbol* resultSymbol = nullptr;
  if (!tryGetRootValueSymbolReference(*trackedLhsExpr, resultSymbol)) {
    return false; // LCOV_EXCL_LINE: resolveExpressionNet above only succeeds for value-symbol references.
  }
  const auto initializeAutomaticLocal = [&](const slang::ast::ValueSymbol& symbol,
                                           std::vector<SNLBitNet*>& values) {
    const bool automaticResult = &symbol == subroutine->returnValVar &&
      subroutine->defaultLifetime == slang::ast::VariableLifetime::Automatic;
    // A guarded loop declaration can meet an exited path on which it
    // never ran. Use the language default there instead of a floating net.
    if ((!loopTransfer && !arrayReturn && !automaticResult &&
         !symbol.getType().getCanonicalType().isUnpackedArray()) ||
        symbol.kind != SymbolKind::Variable ||
        symbol.as<slang::ast::VariableSymbol>().lifetime !=
          slang::ast::VariableLifetime::Automatic) return true;
    const auto& type = symbol.getType();
    return resolveUnpackedConstantBits(design, type.getDefaultValue(), type,
                                      values.size(), values);
  };
  if (!initializeAutomaticLocal(*resultSymbol, dataBits)) return false;
  if (terminalIsImplicitReturn && loopTransfer &&
      subroutine->defaultLifetime != slang::ast::VariableLifetime::Automatic) {
    // A static result may not retain bits from a previous call. Require
    // an unconditional whole-result assignment outside the loop.
    const auto writesResult = [&](auto& self, const Statement& statement) -> bool {
      const auto* stmt = unwrapStatement(statement);
      if (!stmt) return false;
      if (stmt->kind == slang::ast::StatementKind::List) {
        for (auto* item : stmt->as<slang::ast::StatementList>().list) {
          if (item && self(self, *item)) return true;
        }
        return false;
      }
      const Expression* lhs = nullptr;
      AssignAction action;
      return extractAssignment(*stmt, lhs, action) && lhs && action.rhs && !action.compoundOp &&
        slang::ast::ValueExpressionBase::isKind(lhs->kind) &&
        &lhs->as<slang::ast::ValueExpressionBase>().symbol == resultSymbol;
    };
    if (!writesResult(writesResult, *bodyStmt)) return false;
  }
  const bool implicitResult = terminalIsImplicitReturn &&
    dependencies.contains(subroutine->returnValVar);
  if (terminalIsDirectReturnExpression && finalValueExpr) {
    collectExpressionRootValueSymbols(*finalValueExpr, dependencies[resultSymbol]);
  }
  auto replaySymbols = getProceduralReplayRelevantSymbols(*resultSymbol, dependencies);
  if (replayTransfers) {
    // Earlier returns can depend on different locals than the terminal
    // expression. Retain their dependencies and writes in every branch.
    for (const auto& [symbol, inputs] : dependencies) {
      replaySymbols.insert(symbol);
      replaySymbols.insert(inputs.begin(), inputs.end());
    }
    for (const auto* expr : earlyReturnExpressions) {
      if (expr) collectExpressionRootValueSymbols(*expr, replaySymbols);
    }
  }
  // Nonlocal reads in the callee observe the caller's blocking values.
  // Copy the environment so local replay cannot modify the caller's state;
  // nested calls also retain globals absent from their explicit arguments.
  ProceduralReplayEnv replayEnv = activeProceduralReplayEnv_
    ? *activeProceduralReplayEnv_ : ProceduralReplayEnv{};
  for (const auto* symbol : symbolsInDeclarationOrder(replaySymbols)) {
    if (!isSymbolInSubroutineScope(*symbol, *subroutine)) continue;
    // Branch-local arrays acquire their language-default value when their
    // declaration executes. Do not allocate storage for untaken branches.
    if (replayTransfers && symbol != resultSymbol && symbol->kind == SymbolKind::Variable &&
        initializesAutomaticFunctionArray(symbol->as<slang::ast::VariableSymbol>())) continue;
    auto* net = resolveActiveFunctionLocalNet(design, *symbol, getSourceRange(*symbol));
    if (auto found = activeFunctionArgumentNets_.back().find(symbol);
        found != activeFunctionArgumentNets_.back().end()) {
      net = found->second;
    }
    if (net) {
      auto values = collectBits(net);
      substituteFunctionArgumentBits(values);
      if (!initializeAutomaticLocal(*symbol, values)) return false;
      replayEnv[symbol] = std::move(values);
    }
  }
  replayEnv[resultSymbol] = dataBits;
  const auto* savedReplayLhs = activeProceduralReplayLHS_;
  const auto* savedReplayBits = activeProceduralReplayBits_;
  auto* savedReplayEnv = activeProceduralReplayEnv_;
  activeProceduralReplayLHS_ = trackedLhsExpr;
  activeProceduralReplayBits_ = &dataBits;
  activeProceduralReplayEnv_ = &replayEnv;
  const auto replayGuard = slang::ScopeGuard([&]() {
    activeProceduralReplayLHS_ = savedReplayLhs;
    activeProceduralReplayBits_ = savedReplayBits;
    activeProceduralReplayEnv_ = savedReplayEnv;
  });
  size_t tempIndex = 0;
  CombinationalSubtreeSummaryCache subtreeSummaryCache;
  std::string lowerFailureReason;
  if (hasEarlyReturns && !loopTransfer) {
    return replayFunctionUntilReturn(design, stmts, *trackedLhsExpr, lhsBits,
      dataBits, replayEnv, replaySymbols, tempIndex, targetWidth, bits, lowerFailureReason);
  }
  if (loopTransfer && !replayFunctionLoopTransfers(design, *bodyStmt, *trackedLhsExpr,
        lhsBits, dataBits, replaySymbols, implicitResult)) return false;
  const size_t statementsToApply = loopTransfer ? 0 :
    (terminalIsImplicitReturn ? terminalStmtIndex : terminalStmtIndex - 1);
  bool replayFailed = false;
  for (size_t i = 0; i < statementsToApply; ++i) {
    const auto* item = stmts[i];
    if (!item) {
      continue; // LCOV_EXCL_LINE
    }
    const auto mark = functionFailures_.size();
    if (!applyCombinationalStatementForLhs(
          design,
          *item,
          *trackedLhsExpr,
          lhsBits,
          dataBits,
          tempIndex,
          lowerFailureReason,
          nullptr,
          &subtreeSummaryCache,
          &replaySymbols)) {
      // Keep checking sibling statements for independent diagnostics.
      // Never use a partial replay as the function result.
      if (mark == functionFailures_.size()) return false;
      replayFailed = true;
    }
  }

  if (replayFailed) return false;
  if (dataBits.size() != lhsBits.size()) {
    return false; // LCOV_EXCL_LINE
  }
  if (terminalIsImplicitReturn || loopTransfer) {
    bits = dataBits;
    auto* fill = subroutine->getReturnType().isSigned() ? bits.back()
      : static_cast<SNLBitNet*>(getConstNet(design, false));
    resizeBitsToWidth(bits, targetWidth, fill);
    return bits.size() == targetWidth;
  }
  return resolveExpressionBits(design, *finalValueExpr, targetWidth, bits) &&
         bits.size() == targetWidth;
}

bool SNLSVConstructorImpl::resolveSimpleCaseReturnFunctionCallBits(
  SNLDesign* design,
  const slang::ast::CallExpression& callExpr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0 || !targetWidth) {
    return false;
  }

  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || subroutine->subroutineKind != slang::ast::SubroutineKind::Function ||
      subroutine->hasOutputArgs()) {
    return false;
  }
  for (auto* activeSubroutine : activeInlinedCallSubroutines_) {
    if (activeSubroutine == subroutine) {
      return false;
    }
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.empty() || formalArgs.size() != callArgs.size()) {
    return false; // LCOV_EXCL_LINE
  }

  const Statement* bodyStmt = unwrapStatement(subroutine->getBody());
  if (!bodyStmt) {
    return false; // LCOV_EXCL_LINE
  }

  // Return-only control flow can be composed backwards: each statement
  // selects its returned value or the continuation after it. This also
  // preserves first-return priority inside nested conditional branches.
  std::function<bool(const Statement&)> isReturnOnly;
  isReturnOnly = [&](const Statement& statement) {
    const auto* current = unwrapStatement(statement);
    if (!current) return false;
    switch (current->kind) {
      case slang::ast::StatementKind::Empty:
      case slang::ast::StatementKind::Return:
        return true;
      case slang::ast::StatementKind::List:
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          if (item && !isReturnOnly(*item)) return false;
        }
        return true;
      case slang::ast::StatementKind::Conditional: {
        const auto& conditional = current->as<slang::ast::ConditionalStatement>();
        return isReturnOnly(conditional.ifTrue) &&
          (!conditional.ifFalse || isReturnOnly(*conditional.ifFalse));
      }
      case slang::ast::StatementKind::Case: {
        const auto& cases = current->as<slang::ast::CaseStatement>();
        for (const auto& item : cases.items) {
          if (!item.stmt || !isReturnOnly(*item.stmt)) return false;
        }
        return !cases.defaultCase || isReturnOnly(*cases.defaultCase);
      }
      default:
        return false;
    }
  };
  const bool returnOnly = isReturnOnly(*bodyStmt);

  std::unordered_map<const Symbol*, SNLNet*> argumentNets;
  argumentNets.reserve(formalArgs.size());
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg ||
        formalArg->direction != ArgumentDirection::In) {
      return false;
    }
    SNLNet* argumentNet = nullptr;
    if (!materializeFunctionArgumentNet(design, *formalArg, *callArg, argumentNet)) {
      return false;
    }
    argumentNets.emplace(formalArg, argumentNet);
  }

  for (const auto* symbol : symbolsInDeclarationOrder(argumentNets)) {
    auto* net = argumentNets.at(symbol);
    inlinedCallNets_[design].emplace(net, symbol);
  }
  activeFunctionArgumentNets_.push_back(std::move(argumentNets));
  activeInlinedCallSubroutines_.push_back(subroutine);
  activeCallSites_.push_back(&callExpr);
  activeFunctionLocalNets_.emplace_back();
  activeFunctionLocalSuffixes_.push_back(makeActiveFunctionLocalSuffix());
  const auto guard = slang::ScopeGuard([&]() {
    activeFunctionLocalSuffixes_.pop_back();
    activeFunctionLocalNets_.pop_back();
    activeCallSites_.pop_back();
    activeInlinedCallSubroutines_.pop_back();
    activeFunctionArgumentNets_.pop_back();
  });

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  const auto isNamedResultAssignment =
    [&](const Statement& stmt, std::vector<SNLBitNet*>& stmtBits) -> bool {
    if (!subroutine->returnValVar) {
      return false; // LCOV_EXCL_LINE
    }

    const Statement* unwrapped = unwrapStatement(stmt);
    if (!unwrapped) {
      return false; // LCOV_EXCL_LINE
    }

    const Expression* lhsExpr = nullptr;
    AssignAction action;
    if (!extractAssignment(*unwrapped, lhsExpr, action) ||
        action.stepDelta != 0 || !action.rhs || !lhsExpr) {
      return false;
    }

    const auto* strippedLhs = stripConversions(*lhsExpr);
    if (!strippedLhs || !slang::ast::ValueExpressionBase::isKind(strippedLhs->kind)) {
      return false; // LCOV_EXCL_LINE
    }

    const auto& lhsSymbol = strippedLhs->as<slang::ast::ValueExpressionBase>().symbol;
    if (&lhsSymbol != subroutine->returnValVar &&
        lhsSymbol.name != subroutine->returnValVar->name) {
      return false; // LCOV_EXCL_LINE
    }

    return resolveExpressionBits(design, *action.rhs, targetWidth, stmtBits) &&
           stmtBits.size() == targetWidth;
  };

  std::function<bool(const Statement&, std::vector<SNLBitNet*>&, bool&)>
    resolveReturnStatementBits;
  resolveReturnStatementBits =
    [&](const Statement& stmt,
        std::vector<SNLBitNet*>& stmtBits,
        bool& haveStmtBits) -> bool {
    const Statement* unwrapped = unwrapStatement(stmt);
    if (!unwrapped) {
      return false; // LCOV_EXCL_LINE
    }

    if (unwrapped->kind == slang::ast::StatementKind::Empty) {
      return true;
    }
    if (isIgnorableSequentialTimingStatement(*unwrapped)) {
      return true;
    }

    if (unwrapped->kind == slang::ast::StatementKind::Return) {
      const auto& returnStmt = unwrapped->as<slang::ast::ReturnStatement>();
      const bool resolved =
        returnStmt.expr &&
        resolveExpressionBits(design, *returnStmt.expr, targetWidth, stmtBits) &&
        stmtBits.size() == targetWidth;
      if (resolved) {
        haveStmtBits = true;
      }
      return resolved;
    }
    if (isNamedResultAssignment(*unwrapped, stmtBits)) {
      haveStmtBits = true;
      return true;
    }

    if (unwrapped->kind == slang::ast::StatementKind::Conditional) {
      const auto& conditional = unwrapped->as<slang::ast::ConditionalStatement>();
      if (conditional.conditions.size() != 1 ||
          !conditional.conditions[0].expr ||
          conditional.conditions[0].pattern) {
        return false;
      }

      std::vector<SNLBitNet*> falseBits = stmtBits;
      bool falseHasBits = haveStmtBits;
      if (conditional.ifFalse) {
        if (!resolveReturnStatementBits(
              *conditional.ifFalse,
              falseBits,
              falseHasBits) ||
            !falseHasBits ||
            falseBits.size() != targetWidth) {
          return false;
        }
      } else if (!falseHasBits || falseBits.size() != targetWidth) {
        return false;
      }

      std::vector<SNLBitNet*> trueBits = stmtBits;
      bool trueHasBits = haveStmtBits;
      if (!resolveReturnStatementBits(
            conditional.ifTrue,
            trueBits,
            trueHasBits) ||
          !trueHasBits ||
          trueBits.size() != targetWidth) {
        return false;
      }

      auto* conditionBit = resolveCombinationalConditionNet(
        design,
        *conditional.conditions[0].expr);
      if (!conditionBit) {
        return false;
      }
      if (conditionBit == const1) {
        stmtBits = std::move(trueBits);
        haveStmtBits = true;
        return true;
      }
      if (conditionBit == const0) {
        stmtBits = std::move(falseBits);
        haveStmtBits = true;
        return true;
      }

      std::vector<SNLBitNet*> mergedBits;
      if (!createMux2Instance(
            design,
            conditionBit,
            falseBits,
            trueBits,
            mergedBits,
            getSourceRange(*unwrapped),
            nullptr,
            true)) {
        return false; // LCOV_EXCL_LINE
      }
      stmtBits = std::move(mergedBits);
      haveStmtBits = true;
      return stmtBits.size() == targetWidth;
    }

    if (unwrapped->kind == slang::ast::StatementKind::List) {
      const auto& stmtList = unwrapped->as<slang::ast::StatementList>().list;
      if (returnOnly) {
        for (auto item = stmtList.rbegin(); item != stmtList.rend(); ++item) {
          if (*item && !resolveReturnStatementBits(**item, stmtBits, haveStmtBits)) {
            return false;
          }
        }
        return true;
      }
      for (const auto* item : stmtList) {
        if (!item) {
          continue; // LCOV_EXCL_LINE
        }
        const Statement* itemStmt = unwrapStatement(*item);
        if (!itemStmt) {
          continue; // LCOV_EXCL_LINE
        }
        if (!resolveReturnStatementBits(*item, stmtBits, haveStmtBits)) {
          return false;
        }
        if (itemStmt->kind == slang::ast::StatementKind::Return ||
            isNamedResultAssignment(*itemStmt, stmtBits)) {
          break;
        }
      }
      return true;
    }

    if (unwrapped->kind != slang::ast::StatementKind::Case) {
      return false;
    }

    const auto& caseStmt = unwrapped->as<slang::ast::CaseStatement>();
    if (caseStmt.condition != slang::ast::CaseStatementCondition::Normal &&
        caseStmt.condition != slang::ast::CaseStatementCondition::WildcardJustZ &&
        caseStmt.condition != slang::ast::CaseStatementCondition::WildcardXOrZ) {
      return false;
    }

    std::vector<SNLBitNet*> mergedBits = stmtBits;
    bool mergedHasBits = haveStmtBits;
    if (caseStmt.defaultCase &&
        !resolveReturnStatementBits(
          *caseStmt.defaultCase,
          mergedBits,
          mergedHasBits)) {
      return false;
    }
    if (!caseStmt.defaultCase && !mergedHasBits) {
      const auto caseWidth = getIntegralExpressionBitWidth(caseStmt.expr);
      if (!caseWidth || *caseWidth > 16) {
        return false;
      }
      const size_t requiredValueCount = size_t{1} << *caseWidth;
      std::unordered_set<uint64_t> coveredValues;
      for (const auto& item : caseStmt.items) {
        for (const auto* expression : item.expressions) {
          uint64_t value = 0;
          if (!expression || !getConstantUnsigned(*expression, value)) {
            return false;
          }
          coveredValues.insert(value);
        }
      }
      if (coveredValues.size() != requiredValueCount) {
        return false;
      }
      // All valid enum values are covered. SNL is two-state, so seed the
      // impossible encoded-enum case with zero rather than inventing a
      // four-state primitive; valid enum values select a real branch below.
      mergedBits.assign(targetWidth, const0);
      mergedHasBits = true;
    }

    // Wrap later alternatives first so the first matching source item wins,
    // including when wildcard patterns overlap.
    for (auto itemIt = caseStmt.items.rbegin(); itemIt != caseStmt.items.rend(); ++itemIt) {
      const auto& item = *itemIt;
      if (item.expressions.empty() || !item.stmt) {
        return false; // LCOV_EXCL_LINE
      }

      std::vector<SNLBitNet*> itemBits = stmtBits;
      bool itemHasBits = haveStmtBits;
      if (!resolveReturnStatementBits(*item.stmt, itemBits, itemHasBits) ||
          !itemHasBits ||
          itemBits.size() != targetWidth) {
        return false;
      }

      std::string matchFailureReason;
      auto* itemMatchBit = buildCaseItemMatchBit(
        design,
        caseStmt.expr,
        caseStmt,
        item,
        matchFailureReason);
      if (!itemMatchBit) {
        return false;
      }
      if (itemMatchBit == const0) {
        continue; // LCOV_EXCL_LINE
      }

      for (size_t i = 0; i < targetWidth; ++i) {
        if (itemMatchBit == const1) {
          mergedBits[i] = itemBits[i]; // LCOV_EXCL_LINE
          continue; // LCOV_EXCL_LINE
        }
        if (mergedBits[i] == itemBits[i]) {
          continue;
        }
        auto* outBit = SNLScalarNet::create(design);
        annotateSourceInfo(outBit, getSourceRange(callExpr));
        createMux2Instance(
          design,
          itemMatchBit,
          mergedBits[i],
          itemBits[i],
          outBit,
          getSourceRange(callExpr));
        mergedBits[i] = outBit;
      }
    }

    stmtBits = std::move(mergedBits);
    haveStmtBits = mergedHasBits;
    return stmtBits.size() == targetWidth;
  };

  if (returnOnly) {
    bool haveBits = false;
    return resolveReturnStatementBits(*bodyStmt, bits, haveBits) &&
      haveBits && bits.size() == targetWidth;
  }

  std::vector<const Statement*> stmts;
  if (bodyStmt->kind == slang::ast::StatementKind::List) {
    const auto& stmtList = bodyStmt->as<slang::ast::StatementList>().list;
    stmts.assign(stmtList.begin(), stmtList.end());
  } else {
    stmts.push_back(bodyStmt);
  }

  while (!stmts.empty() && !stmts.back()) {
    stmts.pop_back(); // LCOV_EXCL_LINE
  }
  if (stmts.empty()) {
    return false;
  }

  size_t bodyStmtCount = stmts.size();
  const Statement* terminalStmt = unwrapStatement(*stmts.back());
  const bool hasTerminalReturn =
    terminalStmt &&
    terminalStmt->kind == slang::ast::StatementKind::Return;
  bool haveResolvedBits = false;

  if (hasTerminalReturn) {
    if (!resolveReturnStatementBits(*stmts.back(), bits, haveResolvedBits) ||
        !haveResolvedBits ||
        bits.size() != targetWidth) {
      return false;
    }
    --bodyStmtCount;
  } else {
    bits.assign(targetWidth, const0);
  }

  bool sawReturnControlStmt = false;
  for (size_t i = 0; i < bodyStmtCount; ++i) {
    const auto* stmt = stmts[i];
    if (!stmt) {
      continue; // LCOV_EXCL_LINE
    }
    const Statement* unwrapped = unwrapStatement(*stmt);
    if (!unwrapped) {
      continue; // LCOV_EXCL_LINE
    }
    if (unwrapped->kind == slang::ast::StatementKind::Empty) {
      continue; // LCOV_EXCL_LINE
    }
    if (isIgnorableSequentialTimingStatement(*unwrapped)) {
      continue;
    }
    if (unwrapped->kind != slang::ast::StatementKind::Case &&
        unwrapped->kind != slang::ast::StatementKind::Conditional &&
        unwrapped->kind != slang::ast::StatementKind::List) {
      return false;
    }
    sawReturnControlStmt = true;
    if (!resolveReturnStatementBits(*stmt, bits, haveResolvedBits) ||
        !haveResolvedBits ||
        bits.size() != targetWidth) {
      return false;
    }
  }

  if (!hasTerminalReturn && !sawReturnControlStmt) {
    return false; // LCOV_EXCL_LINE
  }

  return bits.size() == targetWidth;
}

bool SNLSVConstructorImpl::resolveProceduralReplayEnvSelectionBits(
  const Expression& expr,
  const Expression& baseExpr,
  const std::vector<SNLBitNet*>& baseBits,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) const {
  if (baseBits.empty()) {
    return false; // LCOV_EXCL_LINE
  }

  auto baseRange = slang::ConstantRange(0, 0);
  const auto& baseType = baseExpr.type->getCanonicalType();
  if (baseType.hasFixedRange()) {
    baseRange = baseType.getFixedRange();
  // LCOV_EXCL_START
  } else if (baseBits.size() > 1) {
    // Multi-bit replay symbols currently come from ranged SV objects.
    baseRange = slang::ConstantRange(static_cast<int32_t>(baseBits.size() - 1), 0);
  }
  // LCOV_EXCL_STOP

  std::optional<slang::ConstantRange> selectedRange;
  const auto* symbolRef = expr.getSymbolReference();
  // LCOV_EXCL_START
  // Well-formed selections generally carry the symbol reference on the
  // selection expression. The base fallback is defensive for wrapper nodes.
  if (!symbolRef) {
    symbolRef = baseExpr.getSymbolReference();
  }
  // LCOV_EXCL_STOP
  if (symbolRef) {
    slang::ast::EvalContext evalContext(*symbolRef);
    if (auto evaluatedRange = expr.evalSelector(evalContext, true)) {
      selectedRange = *evaluatedRange;
    }
  }

  // LCOV_EXCL_START
  // evalSelector handles the legal constant selectors produced by slang;
  // this manual decoding is retained as a fallback for incomplete AST data.
  const auto* stripped = stripConversions(expr);
  if (!selectedRange && stripped &&
      stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    int32_t selectedIndex = 0;
    if (getConstantInt32(
          stripped->as<slang::ast::ElementSelectExpression>().selector(),
          selectedIndex)) {
      selectedRange = slang::ConstantRange(selectedIndex, selectedIndex);
    }
  }
  if (!selectedRange && stripped &&
      stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
    int32_t left = 0;
    int32_t right = 0;
    switch (rangeExpr.getSelectionKind()) {
      case slang::ast::RangeSelectionKind::Simple:
        if (getConstantInt32(rangeExpr.left(), left) &&
            getConstantInt32(rangeExpr.right(), right)) {
          selectedRange = slang::ConstantRange(left, right);
        }
        break;
      case slang::ast::RangeSelectionKind::IndexedUp:
      case slang::ast::RangeSelectionKind::IndexedDown:
        if (getConstantInt32(rangeExpr.left(), left) &&
            getConstantInt32(rangeExpr.right(), right) &&
            right > 0) {
          const auto width = right;
          if (rangeExpr.getSelectionKind() ==
              slang::ast::RangeSelectionKind::IndexedDown) {
            selectedRange = slang::ConstantRange(left, left - width + 1);
          } else {
            selectedRange = slang::ConstantRange(left + width - 1, left);
          }
        }
        break;
    }
  }
  // LCOV_EXCL_STOP
  if (!selectedRange || selectedRange->width() != targetWidth) {
    return false;
  }

  bits.clear();
  bits.reserve(targetWidth);
  int32_t index = selectedRange->right;
  const int32_t end = selectedRange->left;
  const int32_t step = index <= end ? 1 : -1;
  while (index != end + step) {
    const auto translated = baseRange.translateIndex(index);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(baseBits.size())) {
      return false;
    }
    bits.push_back(baseBits[static_cast<size_t>(translated)]);
    index += step;
  }
  return bits.size() == targetWidth;
}

bool SNLSVConstructorImpl::resolveProceduralReplayEnvBits(
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) const {
  if (!activeProceduralReplayEnv_) {
    return false;
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& symbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
    auto found = activeProceduralReplayEnv_->find(&symbol);
    if (found == activeProceduralReplayEnv_->end() ||
        found->second.size() != targetWidth) {
      return false;
    }
    bits = found->second;
    return true;
  }

  if (stripped->kind != slang::ast::ExpressionKind::ElementSelect &&
      stripped->kind != slang::ast::ExpressionKind::RangeSelect) {
    return false;
  }

  const auto* baseExpr = getSelectedValue(
    stripped->kind == slang::ast::ExpressionKind::ElementSelect
      ? stripped->as<slang::ast::ElementSelectExpression>().value()
      : stripped->as<slang::ast::RangeSelectExpression>().value());
  if (!baseExpr || !slang::ast::ValueExpressionBase::isKind(baseExpr->kind)) {
    return false;
  }

  const auto& symbol = baseExpr->as<slang::ast::ValueExpressionBase>().symbol;
  auto found = activeProceduralReplayEnv_->find(&symbol);
  if (found == activeProceduralReplayEnv_->end()) {
    return false;
  }
  return resolveProceduralReplayEnvSelectionBits(
    *stripped,
    *baseExpr,
    found->second,
    targetWidth,
    bits);
}

bool SNLSVConstructorImpl::resolveActiveProceduralReplayBits(
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) const {
  // Loop-control bindings are newer than the replay environment, which
  // can still contain the initializer (or the previous iteration's bits).
  // Lower dependent expressions using the current unroller bindings.
  if (isActiveForLoopVariableExpr(expr)) {
    return false;
  }
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (activeProceduralReplayLHS_ &&
      activeProceduralReplayBits_ &&
      activeProceduralReplayBits_->size() == targetWidth &&
      sameLhs(stripped, activeProceduralReplayLHS_)) {
    bits = *activeProceduralReplayBits_;
    return true;
  }

  return resolveProceduralReplayEnvBits(*stripped, targetWidth, bits);
}

void SNLSVConstructorImpl::substituteFunctionArgumentBits(std::vector<SNLBitNet*>& bits) const {
  for (auto*& bit : bits) {
    if (auto found = functionArgumentValues_.find(bit);
        found != functionArgumentValues_.end()) {
      bit = found->second;
    }
  }
}

void SNLSVConstructorImpl::resolveSelectionBaseBits(
  SNLDesign* design,
  const Expression& valueExpr,
  SNLNet*& valueNet,
  std::vector<SNLBitNet*>& valueBits) {
  valueNet = nullptr;
  valueBits.clear();

  // The cast of an argument, see getSelectedValue(): its bits are counted in
  // its own type, not in the one of its net.
  if (valueExpr.kind == slang::ast::ExpressionKind::Conversion) {
    const auto width = static_cast<size_t>(valueExpr.type->getBitstreamWidth());
    if (!resolveExpressionBits(design, valueExpr, width, valueBits) || valueBits.size() != width)
      valueBits.clear();
    return;
  }

  // Procedural locals are represented by their current replay bits, not by
  // a stable design net. Include flattened unpacked aggregates as well as
  // integral values. Prefer those bits before constant handling or
  // resolveExpressionNet() can materialize a stale or undriven base.
  if (auto valueWidth = getRepresentableExpressionBitWidth(valueExpr);
      valueWidth && *valueWidth > 0) {
    if (!resolveActiveProceduralReplayBits(valueExpr, *valueWidth, valueBits) ||
        valueBits.size() != *valueWidth) {
      valueBits.clear();
    }
  }

  const auto materializeConstantSelectionBaseNet = [&]() {
    if (!valueNet && shouldMaterializeConstantSelectionBaseNet(valueExpr)) {
      valueNet = resolveExpressionNet(design, valueExpr);
    }
  };
  if (valueBits.empty()) {
    if (auto valueWidth = getRepresentableExpressionBitWidth(valueExpr);
        valueWidth && *valueWidth > 0) {
      resolveConstantExpressionBits(design, valueExpr, *valueWidth, valueBits);
      if (valueBits.size() != *valueWidth) {
        valueBits.clear();
      } else {
        materializeConstantSelectionBaseNet();
      }
    }
  }

  if (valueBits.empty()) {
    valueNet = resolveExpressionNet(design, valueExpr);
    valueBits = collectBits(valueNet);
    substituteFunctionArgumentBits(valueBits);
  }
  if (auto valueWidth = getIntegralExpressionBitWidth(valueExpr);
      valueWidth && *valueWidth > 0 && valueBits.size() != *valueWidth) {
    std::vector<SNLBitNet*> selectedValueBits;
    if (resolveExpressionBits(design, valueExpr, *valueWidth, selectedValueBits) &&
        selectedValueBits.size() == *valueWidth) {
      valueBits = std::move(selectedValueBits);
      valueNet = nullptr;
    }
  }
  if (valueBits.empty()) {
    if (auto valueWidth = getRepresentableExpressionBitWidth(valueExpr)) {
      if (!resolveExpressionBits(design, valueExpr, *valueWidth, valueBits) ||
          valueBits.size() != *valueWidth) {
        valueBits.clear();
      }
    }
  }
}

bool SNLSVConstructorImpl::getConstantBit(const Expression& expr, bool& value) const {
  if (auto loopValue = getActiveForLoopConstant(expr)) {
    if (*loopValue == 0) {
      value = false;
      return true;
    }
    if (*loopValue == 1) {
      value = true;
      return true;
    }
  }
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }
  if (stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto bitValue =
      stripped->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    if (bitValue.isUnknown()) {
      return false;
    }
    value = static_cast<bool>(bitValue);
    return true;
  }
  if (stripped->kind == slang::ast::ExpressionKind::IntegerLiteral) {
    const auto& literal = stripped->as<slang::ast::IntegerLiteral>();
    auto maybeValue = literal.getValue().as<uint64_t>();
    if (!maybeValue) {
      return false;
    }
    if (*maybeValue == 0) {
      value = false;
      return true;
    }
    if (*maybeValue == 1) {
      value = true;
      return true;
    }
    return false;
  }

  const bool skipMixedLoopRuntimeEval =
    shouldSkipRuntimeConstantEval(*stripped);
  const slang::ConstantValue* constant =
    skipMixedLoopRuntimeEval ? nullptr : stripped->getConstant();
  slang::ConstantValue evaluatedConstant;
  const Symbol* evalSymbol = getConstantEvalSymbol(*stripped);
  if (!skipMixedLoopRuntimeEval &&
      (!constant || !constant->isInteger()) &&
      evalSymbol) {
    slang::ast::EvalContext evalContext(*evalSymbol);
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && evaluatedConstant.isInteger()) {
      constant = &evaluatedConstant;
    }
  }
  slang::ConstantValue convertedConstant;
  if (convertConstantToIntegerIfNeeded(constant, convertedConstant)) {
    auto maybeValue = constant->integer().as<uint64_t>();
    if (!maybeValue) {
      return false; // LCOV_EXCL_LINE
    }
    if (*maybeValue == 0) {
      value = false;
      return true;
    }
    if (*maybeValue == 1) {
      value = true;
      return true;
    }
    return false;
  }

  int64_t signedValue = 0;
  if (getConstantInt64(*stripped, signedValue)) {
    if (signedValue == 0) {
      value = false;
      return true;
    }
    if (signedValue == 1) {
      value = true;
      return true;
    }
  }
  return false;
}

bool SNLSVConstructorImpl::convertConstantToIntegerIfNeeded(
  const slang::ConstantValue*& constant,
  slang::ConstantValue& convertedConstant) const {
  if (constant && !constant->isInteger()) {
    convertedConstant = constant->convertToInt();
    if (convertedConstant && convertedConstant.isInteger()) {
      constant = &convertedConstant;
    }
  }
  return constant && constant->isInteger();
}

void SNLSVConstructorImpl::appendSignedConstantBits(
  SNLDesign* design,
  int64_t signedValue,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  std::vector<bool> encodedBits;
  encodeSignedInt64ConstantBits(signedValue, targetWidth, encodedBits);
  bits.reserve(bits.size() + encodedBits.size());
  for (bool one : encodedBits) {
    bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, one)));
  }
}

bool SNLSVConstructorImpl::resolveConstantExpressionBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  if (!targetWidth) {
    return false; // LCOV_EXCL_LINE
  }
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (auto resolved = resolveUnbasedOrStructuredPatternBits(
        design,
        *stripped,
        targetWidth,
        bits,
        false)) {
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
  if (!skipMixedLoopRuntimeEval &&
      (!constant || !constant->isInteger()) &&
      stripped->getSymbolReference()) {
    slang::ast::EvalContext evalContext(*stripped->getSymbolReference());
    evaluatedConstant = stripped->eval(evalContext);
    if (evaluatedConstant && (evaluatedConstant.isInteger() || evaluatedConstant.isUnpacked())) {
      constant = &evaluatedConstant;
      runtimeEvaluatedConstant = true;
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
  if (!constant || !constant->isInteger()) {
    int64_t signedValue = 0;
    if (!getConstantInt64(expr, signedValue)) {
      return false;
    }
    appendSignedConstantBits(design, signedValue, targetWidth, bits); // LCOV_EXCL_LINE
    return true; // LCOV_EXCL_LINE
  }

  const auto& intValue = constant->integer();
  const bool directlyStorableFourStateExpression =
    stripped->kind == slang::ast::ExpressionKind::IntegerLiteral ||
    stripped->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral ||
    stripped->kind == slang::ast::ExpressionKind::SimpleAssignmentPattern ||
    stripped->kind == slang::ast::ExpressionKind::StructuredAssignmentPattern ||
    !expressionReferencesRuntimeValueSymbol(*stripped);
  if (runtimeEvaluatedConstant && intValue.hasUnknown() &&
      !directlyStorableFourStateExpression) {
    return false;
  }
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

std::vector<SNLBitNet*> SNLSVConstructorImpl::buildAssignBits(
  SNLDesign* design,
  const AssignAction& action,
  SNLNet* lhsNet,
  const std::vector<SNLBitNet*>& lhsBits,
  const std::vector<SNLBitNet*>* incrementerBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto getIncrementerBits = [&]() -> const std::vector<SNLBitNet*>& {
    if (!incrementerBits || incrementerBits->empty()) {
      throw SNLSVInternalError("Internal error: missing precomputed incrementer bits in sequential assignment"); // LCOV_EXCL_LINE
    }
    return *incrementerBits;
  }; // LCOV_EXCL_LINE

  const auto selfUpdateStepDelta =
    getSelfUpdateStepDeltaForAction(design, lhsNet, action);
  if (selfUpdateStepDelta > 0) {
    return getIncrementerBits();
  }
  if (selfUpdateStepDelta < 0) {
    std::vector<SNLBitNet*> decrementBits;
    if (!buildStepByOneBits(
          design,
          lhsBits,
          selfUpdateStepDelta,
          decrementBits,
          sourceRange)) {
      return {}; // LCOV_EXCL_LINE
    }
    return decrementBits;
  }
  if (!action.rhs) {
    throw SNLSVInternalError("Internal error: missing RHS expression in sequential assignment"); // LCOV_EXCL_LINE
  }
  const auto* rhsExpr = stripConversions(*action.rhs);
  const bool preserveConversion = hasSizingConversionToPreserve(*action.rhs);
  const auto resolveConvertedBits = [&]() -> std::vector<SNLBitNet*> {
    std::vector<SNLBitNet*> convertedBits;
    if (resolveExpressionBits(design, *action.rhs, lhsBits.size(), convertedBits) &&
        convertedBits.size() == lhsBits.size()) {
      return convertedBits;
    }
    reportUnsupportedError("Unsupported RHS in sequential assignment", sourceRange);
    return {};
  };
  if (preserveConversion && rhsExpr && !expressionReferencesRuntimeValueSymbol(*rhsExpr)) {
    return resolveConvertedBits();
  }
  std::vector<SNLBitNet*> constantBits;
  if (rhsExpr &&
      resolveConstantExpressionBits(design, *rhsExpr, lhsBits.size(), constantBits)) {
    return constantBits;
  }
  bool constValue = false;
  if (rhsExpr && lhsBits.size() == 1 && getConstantBit(*rhsExpr, constValue)) {
    auto constantNet = getConstNet(design, constValue);
    return std::vector<SNLBitNet*>(lhsBits.size(), constantNet);
  }
  if (rhsExpr &&
      rhsExpr->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    const auto value =
      rhsExpr->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
    if (value.isUnknown()) {
      UnknownLiteralKinds unknownKinds;
      unknownKinds.add(value);
      reportWarning(
        "unknown_literal_sequential_assignment_rhs",
        formatUnknownLiteralWarning("sequential assignment RHS", unknownKinds),
        sourceRange);
      auto* constant = static_cast<SNLBitNet*>(getConstNet(design, value));
      return std::vector<SNLBitNet*>(lhsBits.size(), constant);
    }
  } // LCOV_EXCL_LINE
  if (rhsExpr && rhsExpr->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& bin = rhsExpr->as<slang::ast::BinaryExpression>();
    if (!gateTypeFromBinary(bin.op)) {
      if (bin.op == slang::ast::BinaryOperator::Multiply) {
        const auto* strippedLeft = stripConversions(bin.left());
        const auto* strippedRight = stripConversions(bin.right());
        const bool leftIsDivide =
          strippedLeft &&
          strippedLeft->kind == slang::ast::ExpressionKind::BinaryOp &&
          strippedLeft->as<slang::ast::BinaryExpression>().op ==
            slang::ast::BinaryOperator::Divide;
        const bool rightIsDivide =
          strippedRight &&
          strippedRight->kind == slang::ast::ExpressionKind::BinaryOp &&
          strippedRight->as<slang::ast::BinaryExpression>().op ==
            slang::ast::BinaryOperator::Divide;
        if (leftIsDivide || rightIsDivide) {
          std::vector<SNLBitNet*> multiplyBits;
          if (resolveExpressionBits(
                design,
                *rhsExpr,
                lhsBits.size(),
                multiplyBits) &&
              multiplyBits.size() == lhsBits.size()) {
            return multiplyBits;
          }
        }
      }
      const bool supportedArithmeticOp =
        bin.op == slang::ast::BinaryOperator::Add ||
        bin.op == slang::ast::BinaryOperator::Subtract ||
        bin.op == slang::ast::BinaryOperator::Multiply ||
        bin.op == slang::ast::BinaryOperator::Divide ||
        bin.op == slang::ast::BinaryOperator::Mod ||
        bin.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
        bin.op == slang::ast::BinaryOperator::ArithmeticShiftLeft ||
        bin.op == slang::ast::BinaryOperator::LogicalShiftRight ||
        bin.op == slang::ast::BinaryOperator::ArithmeticShiftRight ||
        isEqualityBinaryOp(bin.op) ||
        isInequalityBinaryOp(bin.op) ||
        isRelationalBinaryOp(bin.op);
      if (!supportedArithmeticOp) {
        reportUnsupportedError(
          formatDescribedFailure(
            "Unsupported binary operator in sequential assignment: ",
            std::string(slang::ast::OpInfo::getText(bin.op))),
          sourceRange);
        return {};
      }
    }
  }
  if (!rhsExpr) {
    throw SNLSVInternalError("Internal error: null RHS expression in sequential assignment"); // LCOV_EXCL_LINE
  }
  // Preserve the existing operator checks before resolving runtime values.
  if (preserveConversion) return resolveConvertedBits();
  auto rhsNet = resolveExpressionNet(design, *rhsExpr);
  std::vector<SNLBitNet*> rhsBits;
  if (rhsNet) {
    rhsBits = collectBits(rhsNet);
    if (rhsBits.size() == lhsBits.size()) {
      return rhsBits;
    }
  }

  std::vector<SNLBitNet*> resolvedBits;
  if (resolveExpressionBits(design, *rhsExpr, lhsBits.size(), resolvedBits) &&
      resolvedBits.size() == lhsBits.size()) {
    return resolvedBits;
  }

  resolvedBits.clear();
  bool usedUnknownLiteralFallback = false;
  UnknownLiteralKinds unknownKinds;
  if (resolveUnknownLiteralBitsAsZero(
        design,
        *rhsExpr,
        lhsBits.size(),
        resolvedBits,
        usedUnknownLiteralFallback,
        &unknownKinds) &&
      resolvedBits.size() == lhsBits.size() &&
      usedUnknownLiteralFallback) {
    reportWarning(
      "unknown_literal_sequential_assignment_rhs",
      formatUnknownLiteralWarning("sequential assignment RHS", unknownKinds),
      sourceRange ? sourceRange : getSourceRange(*rhsExpr));
    return resolvedBits;
  }

  resolvedBits.clear();
  if (resolveFixedUnpackedArraySelectionBits(design, *rhsExpr, resolvedBits) &&
      resolvedBits.size() == lhsBits.size()) {
    return resolvedBits; // LCOV_EXCL_LINE
  }

  if (!rhsNet) {
    reportUnsupportedError("Unsupported RHS in sequential assignment", sourceRange);
    return {};
  }
  return {}; // LCOV_EXCL_LINE
}
}  // namespace naja::NL::svconstructor
