// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef NAJA_SNLSV_CONSTRUCTOR_IMPL_H
#define NAJA_SNLSV_CONSTRUCTOR_IMPL_H

// Private constructor state shared by the lowering implementation files.
// Keep non-template method bodies in the corresponding .cpp files.

#include "SNLSVConstructor.h"
#ifdef NAJA_SVCONSTRUCTOR_TEST_DETAIL
#include "SNLSVConstructorTestDetail.h"
#endif

#include <algorithm>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "NajaLog.h"
#include "NajaPerf.h"
#include "NajaPrivateProperty.h"

#include "NLID.h"
#include "NLDB0.h"
#include "NLException.h"
#include "NLName.h"
#include "NLLibrary.h"
#include "NLUniverse.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTermBit.h"
#include "SNLBusTerm.h"
#include "SNLAttributes.h"
#include "SNLDesign.h"
#include "SNLDesignModeling.h"
#include "SNLDesignObject.h"
#include "SNLInstParameter.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLUtils.h"
#include "SNLParameter.h"
#include "SNLHDLSpecialization.h"
#include "SNLRTLInfos.h"
#include "SNLRTLPrimitives.h"
#include "SNLHDLMuxSelection.h"
#include "SNLHDLPrimitives.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"

#include "SNLSVConstructorException.h"

#include "slang/ast/ValuePath.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/ASTSerializer.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/analysis/AnalysisManager.h"
#include "slang/analysis/ValueDriver.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Statement.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/expressions/AssertionExpr.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CheckerSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/DiagnosticEngine.h"
#include "slang/diagnostics/DiagnosticClient.h"
#include "slang/diagnostics/Diagnostics.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/driver/Driver.h"
#include "slang/syntax/SyntaxNode.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/ast/types/TypePrinter.h"
#include "slang/syntax/SyntaxPrinter.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/text/Json.h"
#include "slang/text/SourceManager.h"
#include "slang/util/ScopeGuard.h"

namespace naja::NL::svconstructor {

// Hash tables remain useful for lookup, but walks that materialize nets or
// gates must follow declaration order. Include every enclosing scope index so
// unnamed blocks and repeated generate / function declarations remain distinct.
inline auto symbolDeclarationOrder(const slang::ast::Symbol* symbol) {
  std::vector<std::pair<slang::ast::SymbolIndex, std::string_view>> indices;
  for (auto* current = symbol; current;) {
    if (current->kind == slang::ast::SymbolKind::InstanceBody) {
      current = current->as<slang::ast::InstanceBodySymbol>().parentInstance;
      continue;
    }
    indices.emplace_back(current->getIndex(), current->name);
    const auto* parent = current->getHierarchicalParent();
    current = parent ? &parent->asSymbol() : nullptr;
  }
  std::reverse(indices.begin(), indices.end());
  return indices;
}

template<typename SymbolType>
auto symbolsInDeclarationOrder(const std::unordered_set<const SymbolType*>& symbols) {
  std::vector<const SymbolType*> ordered(symbols.begin(), symbols.end());
  std::sort(ordered.begin(), ordered.end(), [](const auto* lhs, const auto* rhs) {
    return symbolDeclarationOrder(lhs) < symbolDeclarationOrder(rhs);
  });
  return ordered;
}

template<typename SymbolType, typename Value>
auto symbolsInDeclarationOrder(const std::unordered_map<const SymbolType*, Value>& symbols) {
  std::unordered_set<const SymbolType*> keys;
  for (const auto& [symbol, value] : symbols) keys.insert(symbol);
  return symbolsInDeclarationOrder(keys);
}

using slang::ast::ArgumentDirection;
using slang::ast::Expression;
using slang::ast::InstanceBodySymbol;
using slang::ast::InstanceSymbol;
using slang::ast::PortSymbol;
using slang::ast::Statement;
using slang::ast::Symbol;
using slang::ast::SymbolKind;
using slang::ast::TimingControl;
using slang::ast::Type;
using slang::ast::ValueSymbol;



std::vector<SNLSVDiagnostic> getStructuredDiagnostics(
  const slang::SourceManager& sourceManager,
  const slang::Diagnostics& diagnostics);

std::string getDiagnosticsReport(
  const slang::SourceManager& sourceManager,
  const slang::Diagnostics& diagnostics);

struct CompilationFailureDetails {
  std::string reason;
  std::vector<SNLSVDiagnostic> diagnostics;
};

std::optional<CompilationFailureDetails> getCompilationFailureDetails(
  slang::ast::Compilation& compilation,
  bool ignoreUnknownModules = false);

void assignGzipSources(slang::driver::Driver& driver);

std::optional<CompilationFailureDetails> getDriverFailureDetails(
  const slang::driver::Driver& driver);

std::string makeUnsupportedCode(const std::string& reason);

bool allNetsArePortNets(SNLDesign* design);

bool containsUnpackedStruct(const Type& type);

bool isUnpackedStructBitstreamConversion(const Expression& expr);

bool hasSizingConversionToPreserve(const Expression& expr);

const Expression* stripConversions(const Expression& expr);

// Whether a conversion around the value of `expr` drops some of its bits.
bool dropsBits(const Expression& expr);

// The value that a select or a member access reads, without the conversions
// around it. An argument of a checker or of a `let` stands for the actual one
// cast to the type of the formal one (IEEE 1800-2017, F.4, F.4.2.1 and 11.12):
// the select counts in the range of that type, so such a cast is kept.
const Expression* getSelectedValue(const Expression& value);

void collectBinaryOperands(const Expression& expr, slang::ast::BinaryOperator op,
                           std::vector<const Expression*>& operands);

std::optional<NLDB0::GateType> gateTypeFromBinary(slang::ast::BinaryOperator op);

bool isEqualityBinaryOp(slang::ast::BinaryOperator op);

bool isInequalityBinaryOp(slang::ast::BinaryOperator op);

bool isCaseComparisonBinaryOp(slang::ast::BinaryOperator op);

bool isRelationalBinaryOp(slang::ast::BinaryOperator op);

bool isKnown2StateConstantExpr(const Expression& expr);

std::optional<SNLTerm::Direction> toSNLDirection(ArgumentDirection direction);

const char* getPortKindLabel(SymbolKind kind);

bool tryGetInt64FromSVInt(const slang::SVInt& svInt, int64_t& value);

struct UnknownLiteralKinds {
  bool hasX {false};
  bool hasZ {false};

  void add(slang::logic_t bit) {
    hasX = hasX || exactlyEqual(bit, slang::logic_t::x);
    hasZ = hasZ || exactlyEqual(bit, slang::logic_t::z);
  }

  void add(const slang::SVInt& value) {
    for (slang::bitwidth_t index = 0; index < value.getBitWidth(); ++index) {
      add(value[index]);
    }
  }

  std::string label() const {
    if (hasX && hasZ) {
      return "X and Z";
    }
    if (hasZ) {
      return "Z";
    }
    return "X";
  }
};

std::string formatUnknownLiteralWarning(
  std::string_view context,
  const UnknownLiteralKinds& kinds);

// Fixed aggregates use a flat bus; unpacked struct fields follow Slang's
// selectable offsets (first declared field at the least significant end).
std::optional<slang::bitwidth_t> getRepresentableTypeBitWidth(const Type& currentType);

std::optional<std::string> getUnsupportedTypeReason(const Type& type);

std::optional<slang::ConstantRange> getRangeFromType(const Type& type);

SNLNet* getOrCreateNet(SNLDesign* design, const std::string& name, const Type& type);

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
double toMilliseconds(std::chrono::nanoseconds duration);

std::string toSingleLine(const std::string& text);
#endif


class SNLSVConstructorImpl {
  public:
    explicit SNLSVConstructorImpl(
      NLLibrary* library,
      const SNLSVConstructor::ConstructOptions& options,
      NajaProgressReporter* progress = nullptr);

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    struct SVPerfReport {
      struct ActiveTimer {
        std::chrono::nanoseconds* bucket {nullptr};
        std::chrono::steady_clock::time_point start {};
      };

      bool enabled {false};
      std::filesystem::path reportPath {};
      std::chrono::steady_clock::time_point constructStart {};
      std::chrono::steady_clock::time_point lastSnapshotWrite {};
      std::chrono::milliseconds snapshotInterval {5000};
      std::vector<ActiveTimer> activeTimers {};
      size_t snapshotWriteCount {0};
      size_t progressEventsSinceSnapshotCheck {0};
      bool snapshotWriteInProgress {false};
      bool writeWarningEmitted {false};

      std::string currentPhase {};
      std::string currentLoweringStep {};
      std::string currentTopInstance {};
      std::vector<std::string> activeBuildDesigns {};
      size_t maxBuildDesignStackDepth {0};
      std::chrono::nanoseconds constructDuration {0};
      std::chrono::nanoseconds parseDuration {0};
      std::chrono::nanoseconds diagnosticsReportDuration {0};
      std::chrono::nanoseconds buildTopDesignsDuration {0};
      std::chrono::nanoseconds elaboratedASTDumpDuration {0};
      std::chrono::nanoseconds unsupportedCheckDuration {0};

      std::chrono::nanoseconds buildDesignDuration {0};
      std::chrono::nanoseconds longestBuildDesignDuration {0};
      std::string longestBuildDesignModel {};
      std::chrono::nanoseconds createTermsDuration {0};
      std::chrono::nanoseconds createNetsDuration {0};
      std::chrono::nanoseconds connectTermsToNetsDuration {0};
      std::chrono::nanoseconds createContinuousAssignsDuration {0};
      std::chrono::nanoseconds createInstancesDuration {0};
      std::chrono::nanoseconds createSequentialLogicDuration {0};
      std::chrono::nanoseconds collapseAnonymousAssignAliasesDuration {0};
      std::chrono::nanoseconds annotateSourceInfoDuration {0};
      std::chrono::nanoseconds cloneRTLInfosDuration {0};

      size_t inputPathCount {0};
      size_t topInstanceCount {0};
      size_t topInstanceBuildsStarted {0};
      size_t topInstanceBuildsCompleted {0};
      size_t buildDesignCalls {0};
      size_t buildDesignReturns {0};
      size_t buildDesignCacheHits {0};
      size_t createTermsCalls {0};
      size_t createNetsCalls {0};
      size_t connectTermsToNetsCalls {0};
      size_t createContinuousAssignsCalls {0};
      size_t createInstancesCalls {0};
      size_t createSequentialLogicCalls {0};
      size_t anonymousAssignAliasCandidates {0};
      size_t anonymousAssignAliasesCollapsed {0};
      size_t annotateSourceInfoCalls {0};
      size_t rtlInfoCreateDesignCalls {0};
      size_t rtlInfoCreateDesignObjectCalls {0};
      size_t rtlInfoSetCalls {0};
      size_t rtlInfoCloneCalls {0};
      size_t rtlInfoClonedEntries {0};
      size_t portSymbolsVisited {0};
      size_t portsCreated {0};
      size_t netOrVariableSymbolsVisited {0};
      size_t netsCreated {0};
      size_t continuousAssignsVisited {0};
      size_t instanceSymbolsVisited {0};
      size_t instancesCreated {0};
      size_t proceduralBlocksVisited {0};
      size_t alwaysCombBlocksVisited {0};
      size_t alwaysCombBlocksLowered {0};
      size_t sequentialBlocksVisited {0};
      size_t sequentialBlocksLowered {0};
      size_t warningCount {0};
      size_t unsupportedCount {0};
      size_t unsupportedWarningCount {0};

      bool success {false};
      std::string failureReason {};
      std::string firstUnsupported {};
      std::string firstUnsupportedWarning {};
      std::string firstWarning {};
    };

    class SVPerfScopedTimer {
      public:
        SVPerfScopedTimer(SVPerfReport& report, std::chrono::nanoseconds& bucket):
          report_((report.enabled) ? &report : nullptr),
          bucket_((report.enabled) ? &bucket : nullptr) {
          if (report_) {
            start_ = std::chrono::steady_clock::now();
            report_->activeTimers.push_back({bucket_, start_});
          }
        }

        ~SVPerfScopedTimer() {
          if (report_) {
            *bucket_ += std::chrono::steady_clock::now() - start_;
            auto& activeTimers = report_->activeTimers;
            for (auto it = activeTimers.end(); it != activeTimers.begin();) {
              --it;
              if (it->bucket == bucket_ && it->start == start_) {
                activeTimers.erase(it);
                break;
              }
            }
          }
        }

      private:
        SVPerfReport* report_ {nullptr};
        std::chrono::nanoseconds* bucket_ {nullptr};
        std::chrono::steady_clock::time_point start_ {};
    };

    class SVPerfBuildDesignTimer {
      public:
        SVPerfBuildDesignTimer(SVPerfReport& report, std::string modelName):
          report_((report.enabled) ? &report : nullptr),
          modelName_(std::move(modelName)) {
          if (report_) {
            start_ = std::chrono::steady_clock::now();
          }
        }

        ~SVPerfBuildDesignTimer() {
          if (!report_) {
            return;
          }
          const auto elapsed = std::chrono::steady_clock::now() - start_;
          if (elapsed > report_->longestBuildDesignDuration) {
            report_->longestBuildDesignDuration = elapsed;
            report_->longestBuildDesignModel = std::move(modelName_);
          }
        }

      private:
        SVPerfReport* report_ {nullptr};
        std::string modelName_ {};
        std::chrono::steady_clock::time_point start_ {};
    };

    class SVPerfProgressLabelGuard {
      public:
        SVPerfProgressLabelGuard(
          SVPerfReport& report,
          std::string& label,
          std::string value):
          label_((report.enabled) ? &label : nullptr) {
          if (label_) {
            previous_ = *label_;
            *label_ = std::move(value);
          }
        }

        ~SVPerfProgressLabelGuard() {
          if (label_) {
            *label_ = std::move(previous_);
          }
        }

      private:
        std::string* label_ {nullptr};
        std::string previous_ {};
    };

    class SVPerfBuildDesignStackGuard {
      public:
        SVPerfBuildDesignStackGuard(SVPerfReport& report, std::string designName):
          report_((report.enabled) ? &report : nullptr) {
          if (report_) {
            report_->activeBuildDesigns.push_back(std::move(designName));
            report_->maxBuildDesignStackDepth = std::max(
              report_->maxBuildDesignStackDepth,
              report_->activeBuildDesigns.size());
          }
        }

        ~SVPerfBuildDesignStackGuard() {
          if (report_ && !report_->activeBuildDesigns.empty()) {
            report_->activeBuildDesigns.pop_back();
          }
        }

      private:
        SVPerfReport* report_ {nullptr};
    };

    std::chrono::milliseconds getSVPerfSnapshotInterval() const;

    void initializeSVPerfReport(const SNLSVConstructor::Paths& paths);

    void warnSVPerfReportWriteFailure(const std::string& details) const;

    void refreshSVPerfReportSnapshotCounters(
      std::chrono::steady_clock::time_point steadyNow) const;

    void writeSVPerfReportSnapshot(
      bool finalSnapshot,
      std::chrono::steady_clock::time_point steadyNow) const;

    void maybeWriteSVPerfReportSnapshot(bool force = false) const;

    void noteSVPerfProgress() const;

    void finalizeSVPerfReport() const;
#endif

    void construct(const SNLSVConstructor::Paths& paths);

#ifdef NAJA_SVCONSTRUCTOR_TEST_DETAIL
    // LCOV_EXCL_START
    std::string testFormatReasonWithSourceExcerpt(
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange) const;

    std::optional<std::string> testGetSourceExcerpt(
      std::unique_ptr<slang::ast::Compilation> compilation,
      const std::optional<slang::SourceRange>& maybeRange,
      size_t maxLength);

    bool testTryPowerInt64(int64_t base, int64_t exponent, int64_t& value) const;

    std::optional<std::vector<int32_t>> testCollectIndexedRangeElementIndices(
      int32_t startIndex,
      int32_t sliceWidth,
      bool indexedDown) const;

    std::optional<size_t> testResolveFixedUnpackedArraySelectionBitCountFromAssignRhs(
      const std::string& sourceText);

    std::vector<bool> testEncodeUnsignedProductBits(
      uint64_t leftValue,
      uint64_t rightValue,
      size_t targetWidth) const;

    std::optional<std::string> testCreatePowerOfTwoBitsFromAssignRhs(
      const std::string& sourceText,
      size_t targetWidth);

    std::optional<size_t> testResolveWildcardPatternWidthFallback(
      const std::optional<size_t>& directWidth,
      bool canonicalIntegral,
      int32_t bitWidth) const;

    std::optional<std::string> testResolveWildcardCaseItemPatternFromAssignRhs(
      const std::string& sourceText,
      size_t targetWidth,
      bool signExtend) const;

    std::optional<std::string> testResolveUnknownLiteralBitsAsZeroFromAssignRhs(
      const std::string& sourceText,
      size_t targetWidth);

    std::optional<std::string> testResolveExpressionBitsFromAssignRhs(
      const std::string& sourceText,
      size_t targetWidth);

    std::optional<size_t> testResolveAssignmentLHSBitsFromAssignLhs(
      const std::string& sourceText,
      bool allowConcatenation);

    std::optional<detail::ResolveAssignmentLHSBitsTestResult>
    testResolveAssignmentLHSBitsResultFromAssignLhs(
      const std::string& sourceText,
      bool allowConcatenation);

    std::optional<detail::ResolveAssignmentLHSBitsTestResult>
    testResolveAssignmentLHSBitsReportedFailureFromAssignLhs(
      const std::string& sourceText,
      bool allowConcatenation);

    std::optional<std::string> testResolveConstantExpressionBitsFromAssignRhs(
      const std::string& sourceText,
      size_t targetWidth);

    std::optional<detail::FindTimedStatementTestResult>
    testFindTimedStatementFromProceduralBlock(const std::string& sourceText);

    std::optional<detail::CollectDirectAssignmentsTestResult>
    testCollectDirectAssignmentsFromProceduralBlock(const std::string& sourceText) const;

    std::optional<detail::SingleLHSFallbackPathMaxTestResult>
    testGetSingleLHSFallbackPathAssignmentMaxFromProceduralBlock(
      const std::string& sourceText) const;

    bool testAutomaticLocalReplayLHSReuseEligibility(
      bool wholeLHS,
      bool automaticLocal,
      bool hasReplayBits) const;

    std::optional<detail::ProceduralReplayEnvMergeTestResult>
    testMergeProceduralReplayEnvs();

    std::optional<detail::ActiveForLoopConstantHelpersTestResult>
    testActiveForLoopConstantHelpers();

    std::optional<detail::ForLoopStepExpressionTestResult>
    testApplyForLoopStepExpressionFromForLoop(
      const std::string& sourceText,
      int64_t initialLoopValue) const;

    std::optional<detail::ForLoopStepExpressionTestResult>
    testApplyForLoopStepExpressionFromProceduralStatement(
      const std::string& sourceText,
      int64_t initialLoopValue) const;

    std::optional<detail::ForLoopStepExpressionTestResult>
    testApplyConstantCompoundForLoopOperator(
      const std::string& opText,
      int64_t initialLoopValue,
      int64_t rhsValue) const;

    std::optional<bool> testConvertConstantToIntegerFromAssignRhs(
      const std::string& sourceText) const;

    std::optional<std::string> testAppendSignedConstantBits(
      int64_t value,
      size_t targetWidth);

    std::optional<bool> testSameExpressionStructureFromContinuousAssignRhsPair(
      const std::string& sourceText) const;

    std::vector<bool> testEncodeSignedInt64ConstantBits(
      int64_t signedValue,
      size_t targetWidth) const;

    std::string testFormatAssignmentLHSResolutionFailureReason(
      bool hasLhsNet,
      const std::string& lhsDescription,
      const std::string& failureReason) const;

    std::string testFormatSequentialConcatLeafFailureReason(
      const std::string& lhsDescription,
      const std::string& leafFailureReason) const;

    std::string testFormatDescribedFailure(
      const std::string& prefix,
      const std::string& description) const;

    std::string testFormatQuotedDescriptionFailure(
      const std::string& prefix,
      const std::string& description) const;

    bool testCheckCombinationalBlockCycles(
      SNLDesign* design, NLID::DesignObjectID firstInstanceID, std::string& reason) const;

    bool testTryCollapseAnonymousAssignAlias(SNLInstance* assignInstance);

    void testBindLiveASTLink(NLObject* object, const Symbol& symbol);
    // LCOV_EXCL_STOP
#endif

  private:
    void constructWithSlangDriver(const SNLSVConstructor::Paths& paths);

    void bindLiveASTLink(NLObject* object, const Symbol& symbol);

    void cloneLiveASTLink(const NLObject* from, NLObject* to) const;

    void persistLiveASTLink();

    static std::string escapeDiagnosticValue(std::string_view value);

    void appendDiagnosticsReport(std::string_view text);

    void writeDiagnosticsSection(
      std::string_view stage,
      std::string_view heading);

    void appendDiagnosticRecord(
      std::string_view stage,
      std::string_view severity,
      std::string_view code,
      std::string_view file,
      size_t line,
      size_t column,
      std::string_view message);

    void initializeDiagnosticsReport();

    void recordSlangDiagnostics(const std::vector<SNLSVDiagnostic>& diagnostics);

    void emitWarningPolicyNotice();

    void finalizeDiagnosticsReport(bool success, std::string_view failureReason);

    std::string diagnosticsReportDestination() const;

    void dumpElaboratedASTJson(const slang::ast::RootSymbol& root) const;

    static std::string specializationType(const Type& type);

    static std::string nominalTypeIdentity(const Type& type);

    std::vector<SNLHDLParameter> specializationParameters(const InstanceBodySymbol& body);

    std::string specializationContext(const InstanceBodySymbol& body);

    SNLDesign* buildDesign(const InstanceBodySymbol& body, bool isTop = false);

    struct SourceInfo {
      std::string file;
      size_t line {0};
      size_t column {0};
      size_t endLine {0};
      size_t endColumn {0};
    };

    struct InferredMemoryReadPort {
      const slang::ast::Expression* selectorExpr {nullptr};
      std::optional<int32_t> selectorConstantIndex {};
      SNLBusNet* addrNet {nullptr};
      SNLBusNet* dataNet {nullptr};
      // 1 where the index selects an entry of the memory.
      SNLBitNet* valid {nullptr};
    };

    struct InferredMemoryGuard {
      enum class Kind {
        Condition,
        CaseItemMatch,
        SelectorEqualsConstant
      };

      Kind kind {Kind::Condition};
      bool polarity {true};
      const slang::ast::Expression* expr {nullptr};
      const slang::ast::Expression* caseExpr {nullptr};
      const slang::ast::CaseStatement* caseStmt {nullptr};
      const slang::ast::CaseStatement::ItemGroup* caseItem {nullptr};
      std::optional<slang::SourceRange> sourceRange {};
      std::optional<int32_t> selectorIndex {};
    };

    static InferredMemoryGuard makeInferredMemoryConditionGuard(
      bool polarity,
      const slang::ast::Expression* expr,
      std::optional<slang::SourceRange> sourceRange);

    struct InferredMemoryWriteAction {
      const slang::ast::ProceduralBlockSymbol* writerBlock {nullptr};
      const slang::ast::Expression* clockExpr {nullptr};
      bool negativeClock {false};
      const slang::ast::Expression* lhsExpr {nullptr};
      const slang::ast::Expression* selectorExpr {nullptr};
      const slang::ast::Expression* rhsExpr {nullptr};
      int8_t stepDelta {0};
      std::optional<slang::ast::BinaryOperator> compoundOp {};
      size_t bitOffset {0};
      size_t bitWidth {0};
      std::vector<InferredMemoryGuard> guards {};
      std::vector<std::pair<const Symbol*, int64_t>> loopConstantBindings {};
      std::optional<slang::SourceRange> sourceRange {};
    };

    struct InferredMemoryDynamicTarget {
      const slang::ast::Expression* selectorExpr {nullptr};
      int32_t selectorIndex {0};
      size_t bitOffset {0};
      size_t bitWidth {0};
    };

    // LCOV_EXCL_START
    // Passive data holder; default member initializers here are only coverage
    // noise and do not affect lowering behavior.
    struct InferredMemoryCommitGuard {
      bool polarity {true};
      const slang::ast::Expression* expr {nullptr};
      std::optional<slang::SourceRange> sourceRange {};
    };
    // LCOV_EXCL_STOP

    struct InferredMemoryCommitAction {
      const slang::ast::Expression* rhsExpr {nullptr};
      const slang::ast::ValueSymbol* selectorSymbol {nullptr};
      std::string selectorName {};
      size_t bitOffset {0};
      size_t bitWidth {0};
      std::vector<InferredMemoryCommitGuard> guards {};
      std::optional<slang::SourceRange> sourceRange {};
    };

#ifdef NAJA_SVCONSTRUCTOR_TEST_DETAIL
  public:
    detail::InferredMemoryGuardDefaults testDefaultInferredMemoryGuardDefaults() const;
#endif

  private:

    struct InferredMemoryWritePort {
      const slang::ast::ProceduralBlockSymbol* writerBlock {nullptr};
      SNLBitNet* clockNet {nullptr};
      std::vector<SNLBitNet*> maskBits {};
      size_t bitOffset {0};
      size_t bitWidth {0};
      const slang::ast::Expression* selectorExpr {nullptr};
      const slang::ast::Expression* rhsExpr {nullptr};
      SNLBusNet* addrNet {nullptr};
      SNLBusNet* dataNet {nullptr};
      SNLScalarNet* guardWeNet {nullptr};
      SNLScalarNet* weNet {nullptr};
      std::vector<SNLBitNet*> dataBits {};
      std::optional<slang::SourceRange> sourceRange {};
    };

    struct InferredMemory {
      const slang::ast::ValueSymbol* stateSymbol {nullptr};
      const slang::ast::ValueSymbol* shadowSymbol {nullptr};
      const slang::ast::ValueSymbol* commitSymbol {nullptr};
      const slang::ast::ProceduralBlockSymbol* combBlock {nullptr};
      const slang::ast::ProceduralBlockSymbol* commitBlock {nullptr};
      const slang::ast::ProceduralBlockSymbol* seqBlock {nullptr};
      std::vector<const slang::ast::ProceduralBlockSymbol*> writerBlocks {};
      const slang::ast::Expression* clockExpr {nullptr};
      const slang::ast::Expression* resetSignalExpr {nullptr};
      NLDB0::MemorySignature signature {};
      std::vector<bool> initBits {};
      std::map<int32_t, std::vector<InferredMemoryCommitAction>> commitActionsByIndex {};
      std::vector<InferredMemoryWriteAction> directWriteActions {};
      std::vector<InferredMemoryGuard> shadowCommitGuards {};
      std::vector<InferredMemoryWriteAction> sequentialOverrideActions {};
      std::vector<InferredMemoryWritePort> writePorts {};
      std::vector<InferredMemoryReadPort> readPorts {};
      // The address too: a turn of a loop, or a call of a function, reads
      // another entry through the same indexed name (IEEE 1800-2017, 7.4.6).
      std::map<std::pair<const slang::ast::Expression*, std::vector<SNLBitNet*>>, size_t>
        readPortBySelector {};
      std::unordered_map<int32_t, size_t> readPortByConstantSelectorIndex {};
      std::optional<slang::SourceRange> sourceRange {};
      bool hasInitialValue {false};
      std::optional<std::string> initialDigits {};
      bool lowered {false};
    };

    struct ActiveInferredMemoryLocalContext {
      // During memory lowering, expressions like mem[i] = mem[i] + 1 must read
      // the in-flight write shadow for that same entry, not a freshly created
      // read port from the already-lowered memory. Keep that local context on a
      // stack because nested procedural helpers can resolve RHS expressions.
      const InferredMemory* memory {nullptr};
      const slang::ast::Expression* selectorExpr {nullptr};
      std::optional<int32_t> selectorConstantIndex {};
      const std::vector<SNLBitNet*>* stateBits {nullptr};
      const std::vector<SNLBitNet*>* shadowBits {nullptr};
    };

    struct InferredMemoryLocalReferenceVisitor {
      const InferredMemory& memory;
      bool found {false};

      template <typename T>
      void visit(const T& current) {
        if (found) {
          return;
        }
        if constexpr (std::is_same_v<T, Expression>) {
          current.visit(*this);
          return;
        }
        if constexpr (std::is_base_of_v<Expression, T>) {
          if (const Symbol* symbolRef = current.getSymbolReference()) {
            found =
              symbolRef == memory.stateSymbol ||
              symbolRef == memory.shadowSymbol;
            if (found) {
              return;
            }
          }
        }
        if constexpr (requires { current.visitExprs(*this); }) {
          current.visitExprs(*this);
        }
      }

      void visit(const slang::ast::Pattern&) {}
      void visit(const TimingControl&) {}
      void visit(const slang::ast::Constraint&) {}
      void visit(const slang::ast::AssertionExpr&) {}
    };

    std::optional<slang::SourceRange> getSourceRange(const Symbol& symbol) const;

    std::optional<slang::SourceRange> getSourceRange(const Expression& expression) const;

    std::optional<slang::SourceRange> getSourceRange(const Statement& statement) const;

    std::optional<slang::SourceRange> getSourceRange(const TimingControl& timing) const;

    std::optional<SourceInfo> getSourceInfo(
      const std::optional<slang::SourceRange>& maybeRange) const;

    std::optional<std::string> getSourceExcerpt(
      const std::optional<slang::SourceRange>& maybeRange,
      size_t maxLength = 160) const;

    std::string formatReasonWithSourceExcerpt(
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange) const;

    struct DiagnosticContext {
      SNLDesign* design;
      std::string_view kind;
      const Statement* statement;
      const Expression* expression;
    };
    auto enterDiagnosticContext(SNLDesign* design, std::string_view kind,
                                const Statement* statement, const Expression* expression) {
      diagnosticContext_ = {design, kind, statement, expression};
      return slang::ScopeGuard([this]() {
        functionFailures_.clear();
        diagnosticContext_ = {};
      });
    }
    void collectSiblingFunctionFailures();

    struct FunctionFailure {
      slang::SourceRange range;
      std::string construct;
      std::string function;
      std::vector<SNLSVCallFrame> chain;
      const slang::ast::CallExpression* outerCall;
    };
    void noteFunctionFailure(slang::SourceRange range, const std::string& construct) const;
    void reportFunctionFailure(const FunctionFailure& failure);
    void recordUnsupportedError(
      const std::string& reason,
      const std::optional<slang::SourceRange>& range,
      std::string code);

    void reportUnsupportedError(
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange = std::nullopt);

    void reportUnsupportedWarning(
      const std::string& code,
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange = std::nullopt);

    void recordNajaWarning(
      std::string_view stage,
      std::string_view heading,
      const std::string& code,
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange,
      size_t& occurrenceCount,
      std::unordered_set<std::string>& warningCodes);

    void reportWarning(
      const std::string& code,
      const std::string& reason,
      const std::optional<slang::SourceRange>& maybeRange = std::nullopt);

    void reportCaseComparison2StateWarning(
      slang::ast::BinaryOperator op,
      const std::optional<slang::SourceRange>& maybeRange = std::nullopt);

    bool shouldSuppressCaseComparison2StateWarning(
      const slang::ast::CaseStatement& caseStmt) const;

    void throwIfUnsupportedElements() const;

    SNLRTLInfos* getOrCreateRTLInfos(SNLDesign* design) const;

    enum class LoweringCoverageScope {
      ModuleBody,
      GenerateBody
    };

    const char* getLoweringCoverageScopeLabel(LoweringCoverageScope scope) const;

    bool isIgnorableLoweringCoverageMember(const Symbol& sym) const;

    bool isLoweredInCoverageScope(SymbolKind kind, LoweringCoverageScope scope) const;

    void validateLoweringCoverage(
      SNLDesign* design,
      const slang::ast::Scope& scope,
      const std::string& moduleName,
      LoweringCoverageScope coverageScope);

    // The checker instances that `sym` stands for: one instance, or each
    // element of an array of them (IEEE 1800-2017, 28.3.5, which 23.3.2 takes
    // over for modules and 17.3 refers to for checkers). False for any other
    // symbol.
    template <typename Visitor>
    static bool visitCheckers(const Symbol& sym, Visitor&& visitor) {
      if (sym.kind == SymbolKind::CheckerInstance) {
        visitor(sym.as<slang::ast::CheckerInstanceSymbol>());
        return true;
      }
      if (sym.kind != SymbolKind::InstanceArray) return false;
      bool checkers = false;
      for (const auto* element : sym.as<slang::ast::InstanceArraySymbol>().elements)
        checkers = (element && visitCheckers(*element, visitor)) || checkers;
      return checkers;
    }

    // The checker instances that the blocks of a procedure hold. The contents
    // of such an instance exist in every time step, as those of an instance
    // outside a procedure do (IEEE 1800-2017, 17.3): each is elaborated in
    // place.
    template <typename Visitor>
    void visitBlockCheckers(const slang::ast::Scope& block, Visitor&& visitor) const {
      for (const auto& sym : block.members()) {
        if (sym.kind == SymbolKind::StatementBlock)
          visitBlockCheckers(sym.as<slang::ast::StatementBlockSymbol>(), visitor);
        else
          visitCheckers(sym, visitor);
      }
    }

    template <typename Visitor>
    void visitElaboratedNonGenerateMembers(
      const slang::ast::Scope& scope,
      Visitor& visitor) const {
      for (const auto& sym : scope.members()) {
        if (progress_) progress_->checkpoint(sym.name);
        if (sym.kind == SymbolKind::GenerateBlock) {
          const auto& generateBlock = sym.as<slang::ast::GenerateBlockSymbol>();
          if (!generateBlock.isUninstantiated) {
            visitElaboratedNonGenerateMembers(generateBlock, visitor);
          }
          continue;
        }
        if (sym.kind == SymbolKind::GenerateBlockArray) {
          const auto& generateBlockArray =
            sym.as<slang::ast::GenerateBlockArraySymbol>();
          for (const auto* entry : generateBlockArray.entries) {
            if (entry && !entry->isUninstantiated) {
              visitElaboratedNonGenerateMembers(*entry, visitor);
            }
          }
          continue;
        }
        // The body of a checker instance is elaborated in place, like a
        // generate block: its variables, procedures and assertions become
        // those of the module that holds the instance.
        const auto visitChecker = [&](const slang::ast::CheckerInstanceSymbol& checker) {
          noteInferredDisable(checker.body);
          visitElaboratedNonGenerateMembers(checker.body, visitor);
        };
        if (options_.preserveAssertions && visitCheckers(sym, visitChecker)) continue;
        if (sym.kind == SymbolKind::StatementBlock && options_.preserveAssertions)
          visitBlockCheckers(sym.as<slang::ast::StatementBlockSymbol>(), visitChecker);
        visitor(sym);
      }
    }

    // Notes the instance of a checker for each `$inferred_disable` that its
    // body reads as the default value of one of its arguments: the function
    // is read where that instance stands (IEEE 1800-2017, 17.4).
    void noteInferredDisable(const slang::ast::CheckerInstanceBodySymbol& body) const;

    SNLRTLInfos* getOrCreateRTLInfos(SNLDesignObject* designObject) const;

    void addRTLInfo(
      SNLRTLInfos* rtlInfos,
      const char* name,
      const std::string& value) const;

    void cloneRTLInfos(
      const SNLDesignObject* from,
      SNLDesignObject* to) const;

    template<typename TObject>
    void annotateSourceInfo(
      TObject* object,
      const SourceInfo& sourceInfo,
      bool declaration = false) const {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.annotateSourceInfoCalls;
      noteSVPerfProgress();
      const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.annotateSourceInfoDuration);
#endif
      auto* rtlInfos = getOrCreateRTLInfos(object);
      if (!rtlInfos) {
        return; // LCOV_EXCL_LINE
      }
      if (sourceInfo.column > std::numeric_limits<std::uint32_t>::max() ||
          sourceInfo.endColumn > std::numeric_limits<std::uint32_t>::max()) {
        throw NLException("SystemVerilog source column exceeds the 32-bit coordinate limit");
      }
      const SNLSourceLoc location {
        NLName(sourceInfo.file),
        static_cast<std::uint32_t>(sourceInfo.line),
        static_cast<std::uint32_t>(sourceInfo.endLine),
        static_cast<std::uint32_t>(sourceInfo.column),
        static_cast<std::uint32_t>(sourceInfo.endColumn)};
      rtlInfos->setSourceLoc(location);
      const SNLSourceReference reference {location, NLName("slang"),
        NLName("systemverilog"), NLName("rtl")};
      if (declaration) rtlInfos->setSourceDeclaration(reference);
      else rtlInfos->addSourceOrigin(reference);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      svPerfReport_.rtlInfoSetCalls += 5;
      noteSVPerfProgress();
#endif
    }

    void annotateSourceInfo(
      NLObject* object,
      const std::optional<slang::SourceRange>& maybeRange,
      bool declaration = false) const;

    const Expression* stripConnectionLValueArgConversions(
      const Expression& expr,
      bool acceptImplicitLValueArgWrapper = false) const;

    bool isSymbolInSubroutineScope(
      const Symbol& symbol,
      const slang::ast::SubroutineSymbol& subroutine) const;

    SNLNet* resolveActiveFunctionLocalNet(
      SNLDesign* design,
      const slang::ast::ValueSymbol& symbol,
      const std::optional<slang::SourceRange>& sourceRange);

    void forgetInlinedCallNet(SNLNet* net);

    void warnUndrivenInlinedCallNets(SNLDesign* design);

    std::string makeActiveFunctionLocalSuffix(); // LCOV_EXCL_LINE

    SNLNet* resolveExpressionNet(SNLDesign* design, const Expression& expr);
    SNLNet* createLoweredValueSymbolNet(SNLDesign* design, const slang::ast::ValueSymbol& symbol);
    void visitOpenInterfacePortSignals(
      const slang::ast::InterfacePortSymbol& port,
      const std::function<void(const std::string&, const slang::ast::ValueSymbol&)>& visit);
    void directOpenInterfaceTerms(SNLDesign* design);
    // Whether anything of the module but the action blocks of its assertions
    // names the variable. A variable of a type without a form in the netlist
    // stops the run only then: an action block runs in a simulation only
    // (IEEE 1800-2017, 16.14.1).
    bool isNamedOutsideActionBlocks(
      const InstanceBodySymbol& body, const slang::ast::ValueSymbol& symbol);
    std::unordered_map<const InstanceBodySymbol*, std::unordered_set<const Symbol*>>
      namedOutsideActionBlocks_ {};
    // Whether assignments write the variable and each of them is in an action
    // block of an assertion.
    bool isWrittenByActionBlocksOnly(
      const InstanceBodySymbol& body, const slang::ast::ValueSymbol& symbol);
    struct ActionBlockWrites {
      std::unordered_set<const Symbol*> inside;
      std::unordered_set<const Symbol*> outside;
    };
    std::unordered_map<const InstanceBodySymbol*, ActionBlockWrites> actionBlockWrites_ {};
    // A clocking block of an interface that the module has as a port: what
    // the block reads are ports of the module.
    bool isBehindInterfacePort(
      SNLDesign* design, const slang::ast::ClockingBlockSymbol& clocking) const;
    void connectInterfaceSignals(
      SNLInstance* inst, const InstanceBodySymbol& body, const InstanceBodySymbol& built);

    size_t getMemoryAddressWidth(size_t depth) const;

    bool getSupportedMemorySignature(
      const Type& type,
      NLDB0::MemorySignature& signature) const;

    bool tryGetValueSymbolReference(
      const Expression& expr,
      const slang::ast::ValueSymbol*& symbol) const;

    bool tryGetRootValueSymbolReference(
      const Expression& expr,
      const slang::ast::ValueSymbol*& symbol) const;

    const Expression* getSelectionBaseExpression(const Expression& expr) const;

    bool isValueSymbolReference(
      const Expression& expr,
      const slang::ast::ValueSymbol& symbol) const;

    bool isConstantValueReferenceExpression(const Expression& expr) const;

    bool shouldIgnoreTrackedLHS(
      const Expression* expr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    SNLBusNet* getOrCreateNamedBusNet(
      SNLDesign* design,
      const std::string& baseName,
      size_t width,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLScalarNet* getOrCreateNamedScalarNet(
      SNLDesign* design,
      const std::string& baseName,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool flattenConstantValueToBits(
      const slang::ConstantValue& value,
      std::vector<bool>& bits) const;

    bool resolveUnpackedConstantBits(
      SNLDesign* design,
      const slang::ConstantValue& constant,
      const Type& type,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    std::optional<size_t> getExpressionBitstreamWidth(const Expression& expr) const;

    std::optional<std::vector<bool>> getConstantInitBits(
      const Expression& expr,
      const Symbol& evalSymbol,
      size_t totalWidth) const;

    std::string encodeInitBits(const std::vector<bool>& bits) const;

    struct DFFInitBit {
      char digit {'x'};
      const slang::ast::ProceduralBlockSymbol* block {nullptr};
      const slang::ast::VariableSymbol* variable {nullptr};
      bool consumed {false};
    };

    std::optional<std::vector<char>> getConstantDFFInitDigits(
      const Expression& expr,
      const Symbol& evalSymbol,
      size_t totalWidth) const;

    std::optional<std::string> getDFFInitValueForOutputBits(
      const std::vector<SNLBitNet*>& outputBits);

    void attachDFFInitParameter(
      SNLInstance* inst,
      const std::vector<SNLBitNet*>& outputBits);

    struct ReadMemoryImage {
      const slang::ast::ValueSymbol* symbol {nullptr};
      std::vector<std::pair<int32_t, std::string>> words {};
      bool valid {false};
    };

    const slang::ast::CallExpression* getReadMemoryCall(const Statement& stmt) const;

    const ReadMemoryImage* readMemoryFile(const slang::ast::CallExpression& call, std::string& reason);

    template<typename Callback>
    bool visitConstantInitialAssignments(
      const Statement& stmt,
      const Callback& assignment,
      std::string& failureReason,
      bool skipInferredMemories = false,
      const std::function<bool(const ReadMemoryImage&)>& readMemory = {}) {
      const auto* current = unwrapStatement(stmt);
      if (!current) return false;
      if (current->kind == slang::ast::StatementKind::List) {
        std::unordered_set<const Symbol*> loopVariables;
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          const auto* child = item ? unwrapStatement(*item) : nullptr;
          if (child && child->kind == slang::ast::StatementKind::ForLoop)
            for (const auto* variable : child->as<slang::ast::ForLoopStatement>().loopVars)
              loopVariables.insert(variable);
        }
        for (const auto* item : current->as<slang::ast::StatementList>().list) {
          const auto* child = item ? unwrapStatement(*item) : nullptr;
          if (child && child->kind == slang::ast::StatementKind::VariableDeclaration &&
              loopVariables.contains(&child->as<slang::ast::VariableDeclStatement>().symbol)) continue;
          if (item && !visitConstantInitialAssignments(*item, assignment, failureReason, skipInferredMemories, readMemory)) return false;
        }
        return true;
      }
      if (current->kind == slang::ast::StatementKind::Empty ||
          (current->kind == slang::ast::StatementKind::VariableDeclaration &&
           !current->as<slang::ast::VariableDeclStatement>().symbol.getInitializer())) return true;
      if (current->kind == slang::ast::StatementKind::Conditional) {
        const auto& conditional = current->as<slang::ast::ConditionalStatement>();
        int64_t value = 0;
        if (conditional.conditions.size() != 1 || !conditional.conditions[0].expr ||
            !evaluateConfigurationConstant(*conditional.conditions[0].expr, value)) {
          failureReason = "initialization condition is not statically decidable";
          return false;
        }
        const auto* selected = value ? &conditional.ifTrue : conditional.ifFalse;
        return !selected || visitConstantInitialAssignments(
          *selected, assignment, failureReason, skipInferredMemories, readMemory);
      }
      if (current->kind == slang::ast::StatementKind::ForLoop) {
        const auto& loop = current->as<slang::ast::ForLoopStatement>();
        if (skipInferredMemories) {
          std::unordered_set<const slang::ast::ValueSymbol*> roots;
          collectInitialAssignmentRoots(loop.body, roots);
          if (!roots.empty() && std::all_of(roots.begin(), roots.end(), [&](const auto* root) {
                return inferredMemoryByStateSymbol_.contains(root);
              })) return true;
        }
        const Symbol* symbol = nullptr;
        int64_t value = 0;
        bool stop = false;
        // Unlike general procedural replay, initialization must never silently
        // skip a runtime loop domain.
        if (!extractForLoopControl(loop, symbol, value, failureReason) || !loop.stopExpr ||
            !evaluateForLoopStopCondition(*loop.stopExpr, *symbol, value, stop, failureReason)) return false;
        return unrollForLoopStatement(loop, [&]() {
          return visitConstantInitialAssignments(loop.body, assignment, failureReason, skipInferredMemories, readMemory);
        }, failureReason);
      }
      if (const auto* call = getReadMemoryCall(*current)) {
        const auto* image = readMemoryFile(*call, failureReason);
        if (!image) return false;
        if (skipInferredMemories && inferredMemoryByStateSymbol_.contains(image->symbol)) return true;
        return readMemory && readMemory(*image);
      }
      if (isNonStructuralConfigurationAssertionAction(*current)) {
        size_t evaluatedIterations = 0;
        return analyzeConfigurationInitialStatement(*current, evaluatedIterations, failureReason);
      }
      const Expression* lhs = nullptr;
      AssignAction action;
      if (!extractAssignment(*current, lhs, action) || !lhs || !action.rhs ||
          action.stepDelta != 0 || action.compoundOp) {
        failureReason = "initial block must contain only constant assignments without timing controls";
        return false;
      }
      const auto& expr = current->as<slang::ast::ExpressionStatement>().expr;
      const auto* timing = expr.as<slang::ast::AssignmentExpression>().timingControl;
      if (timing && timing->kind != slang::ast::TimingControlKind::Delay) {
        failureReason = "initial assignment has an event control";
        return false;
      }
      return assignment(*lhs, action);
    }

    bool analyzeDFFInitialBlock(
      SNLDesign* design,
      const slang::ast::ProceduralBlockSymbol& block,
      std::string& failureReason);

    void analyzeDFFDeclarationInitializers(SNLDesign* design, const InstanceBodySymbol& body);

    slang::analysis::AnalysisManager& getDriverAnalysis();

    bool hasMixedInitializerDrivers(const slang::ast::VariableSymbol& variable);
    // Whether a procedure of the kind assigns the variable.
    bool isAssignedIn(
      const slang::ast::ValueSymbol& variable, slang::ast::ProceduralBlockKind kind);

    // Keeps what the declaration of a free variable of a checker says about
    // its value as an assumption on the bits of the variable, named after
    // the variable and `what`. The reader of the properties finds the
    // declaration behind it.
    void createFreeVariableAssumption(
      SNLDesign* design,
      const slang::ast::VariableSymbol& variable,
      const std::vector<SNLBitNet*>& bits,
      const std::string& what,
      const std::string& text);

    bool lowerNonStateVariableInitializer(
      SNLDesign* design, const slang::ast::VariableSymbol& variable);

    void finalizeLoweredVariableDeclarationInitializers();

    void connectBusNetBits(
      SNLDesign* design,
      SNLBusNet* busNet,
      const std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool tryGetTopLevelWholeArrayCopy(
      const slang::ast::ProceduralBlockSymbol& block,
      const slang::ast::ValueSymbol*& lhsSymbol,
      const slang::ast::ValueSymbol*& rhsSymbol) const;

    const slang::ast::ProceduralBlockSymbol* findWholeArrayCopyBlock(
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
      const slang::ast::ValueSymbol& lhsSymbol,
      const slang::ast::ValueSymbol& rhsSymbol,
      const slang::ast::ProceduralBlockSymbol* excludeBlock = nullptr) const;

    bool tryEvaluateConstantConditionBit(const Expression& expr, bool& value) const;

    bool tryExtractInferredMemoryEntryTarget(
      const Expression& lhsExpr,
      const slang::ast::ValueSymbol& entrySymbol,
      size_t entryWidth,
      const slang::ast::Expression*& selectorExpr,
      size_t& bitOffset,
      size_t& bitWidth,
      std::string& failureReason) const;

    bool tryExpandInferredMemoryDynamicElementTarget(
      const Expression& lhsExpr,
      const slang::ast::ValueSymbol& entrySymbol,
      size_t entryWidth,
      const slang::ast::Expression*& memorySelectorExpr,
      std::vector<InferredMemoryDynamicTarget>& targets) const;

    bool tryExtractInferredMemoryWriteTarget(
      const Expression& lhsExpr,
      const InferredMemory& memory,
      const slang::ast::Expression*& selectorExpr,
      size_t& bitOffset,
      size_t& bitWidth,
      std::string& failureReason) const;

    bool analyzeDirectSequentialMemoryWriteStatement(
      const Statement& stmt,
      const slang::ast::ValueSymbol& stateSymbol,
      const NLDB0::MemorySignature& signature,
      std::vector<InferredMemoryGuard>& guards,
      std::vector<InferredMemoryWriteAction>& actions,
      std::string& failureReason,
      const slang::ast::ValueSymbol* shadowSymbol = nullptr,
      bool* sawShadowCommit = nullptr,
      std::vector<InferredMemoryGuard>* shadowCommitGuards = nullptr) const;

    bool analyzeIndexedCommitStatement(
      const Statement& stmt,
      const slang::ast::ValueSymbol& commitSymbol,
      const slang::ast::ValueSymbol& shadowSymbol,
      const slang::ast::ValueSymbol& stateSymbol,
      size_t entryWidth,
      std::vector<InferredMemoryCommitGuard>& guards,
      std::map<int32_t, std::vector<InferredMemoryCommitAction>>& commitActionsByIndex,
      std::string& failureReason) const;

    const slang::ast::ProceduralBlockSymbol* findIndexedCommitBlock(
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
      const slang::ast::ValueSymbol& commitSymbol,
      const slang::ast::ValueSymbol& shadowSymbol,
      const slang::ast::ValueSymbol& stateSymbol,
      size_t entryWidth,
      const slang::ast::ProceduralBlockSymbol* excludeBlock,
      std::map<int32_t, std::vector<InferredMemoryCommitAction>>& commitActionsByIndex,
      std::string& failureReason) const;

    void collectTopLevelStatements(
      const Statement& stmt,
      std::vector<const Statement*>& topLevelStatements) const;

    bool findTopLevelTargetAssignment(
      const Statement& stmt,
      const slang::ast::ValueSymbol& targetSymbol,
      const Statement*& targetStmt,
      bool& found,
      std::string& failureReason) const;

    bool analyzeSharedSequentialResetInitStatement(
      const Statement& stmt,
      const slang::ast::ValueSymbol& stateSymbol,
      size_t entryWidth,
      size_t depth,
      std::vector<bool>& initBits,
      std::vector<bool>& assignedBits,
      bool& sawTargetAssignment,
      std::string& failureReason) const;

    bool tryExtractSharedSequentialResetInitBits(
      const Statement& resetStmt,
      const slang::ast::ValueSymbol& stateSymbol,
      size_t entryWidth,
      size_t depth,
      std::vector<bool>& initBits,
      std::string& failureReason) const;

    bool tryResolveInferredMemoryCommitTarget(
      const slang::ast::ValueSymbol& stateSymbol,
      const slang::ast::ValueSymbol& shadowSymbol,
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
      const Expression& rhsExpr,
      InferredMemory& memory);

    bool tryConfigureInferredMemoryResetMode(
      const Expression& resetCondition,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      InferredMemory& memory) const;

    bool tryMatchSharedSequentialMemoryBlock(
      const slang::ast::ProceduralBlockSymbol& block,
      const Statement& stmt,
      const slang::ast::ValueSymbol& stateSymbol,
      const slang::ast::ValueSymbol& shadowSymbol,
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      InferredMemory& memory);

    SNLBitNet* combineConditionAnd(
      SNLDesign* design,
      SNLBitNet* lhs,
      SNLBitNet* rhs,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* combineConditionOr(
      SNLDesign* design,
      SNLBitNet* lhs,
      SNLBitNet* rhs,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* negateCondition(
      SNLDesign* design,
      SNLBitNet* bit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool tryMatchSequentialMemoryBlock(
      const slang::ast::ProceduralBlockSymbol& block,
      const slang::ast::ValueSymbol& stateSymbol,
      const slang::ast::ValueSymbol& shadowSymbol,
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
      InferredMemory& memory);

    using MemoryWriterCensus = std::unordered_map<
      const slang::ast::ValueSymbol*,
      std::unordered_map<const slang::ast::ProceduralBlockSymbol*,
                         std::vector<const Expression*>>>;

    MemoryWriterCensus collectMemoryWriters(const slang::ast::InstanceBodySymbol& body);

    bool validateMemoryWriters(SNLDesign* design, const MemoryWriterCensus& writers);

    void collectDirectSequentialMemoryCandidates(
      const Statement& stmt,
      std::vector<const slang::ast::ValueSymbol*>& candidates,
      std::unordered_set<const slang::ast::ValueSymbol*>& seen) const;

    bool tryMatchDirectSequentialMemoryBlock(
      const slang::ast::ProceduralBlockSymbol& block,
      const slang::ast::ValueSymbol& stateSymbol,
      InferredMemory& memory,
      std::string& failureReason,
      bool allowNegativeClock = false);

    bool analyzeInferredMemoryCombinationalStatement(
      const Statement& stmt,
      const InferredMemory& memory,
      bool topLevel,
      std::vector<InferredMemoryGuard>& guards,
      bool& sawBaseCopy,
      std::vector<InferredMemoryWriteAction>& actions,
      std::string& failureReason) const;

    const Statement* getOnlyInitialStatement(
      const Statement& stmt, const slang::ast::ValueSymbol* target = nullptr) const;

    void collectInitialAssignmentRoots(
      const Statement& stmt,
      std::unordered_set<const slang::ast::ValueSymbol*>& roots) const;

    bool getForLoopInitializerExpression(
      const slang::ast::ForLoopStatement& loop,
      const Symbol*& loopSymbol,
      const Expression*& initializer) const;

    bool getSimplePositiveForLoopStep(
      const slang::ast::ForLoopStatement& loop,
      const Symbol& loopSymbol,
      int64_t& step) const;

    bool getAffineLoopExpression(
      const Expression& expr,
      const Symbol& symbol,
      int64_t& coefficient,
      int64_t& offset) const;

    bool getLessThanLoopBound(
      const slang::ast::ForLoopStatement& loop,
      const Symbol& loopSymbol,
      const Expression*& bound) const;

    bool extractUniformInitialMemoryAssignment(
      const Statement& stmt,
      const InferredMemory& memory,
      const Symbol& selectorSymbol,
      std::vector<bool>& entryBits,
      std::string& failureReason) const;

    bool analyzeUniformInitialMemoryFill(
      const Statement& stmt,
      const InferredMemory& memory,
      std::vector<bool>& initBits,
      std::string& failureReason) const;

    void mergeInitialMemoryBlocks(
      const std::vector<const slang::ast::ProceduralBlockSymbol*>& initialBlocks);

    // Whether a write of the memory uses a variable whose value at the write is
    // not the one that a port of the memory sees: the value before the clock
    // edge in a clocked block, the last one of the block in a combinational
    // block. A blocking assignment takes effect before the next statement, and
    // a nonblocking one reads its operands when it runs (IEEE 1800-2017,
    // 10.4.1 and 10.4.2).
    bool writesChangingValues(const InferredMemory& memory) const;
    void inferMemories(
      SNLDesign* /*design*/, const InstanceBodySymbol& body, MemoryWriterCensus& writerCensus);

    void prepareInferredMemories(SNLDesign* design);

    SNLBitNet* getIndependentMemoryAddressValidBit(
      SNLDesign* design, const Expression& selector, size_t addressWidth);

    // The entry of a memory that an index selects, as an address counted
    // from the lowest declared index, and whether the index selects one.
    bool resolveInferredMemoryEntry(
      SNLDesign* design,
      const InferredMemory& memory,
      const Expression* selector,
      std::optional<int32_t> constantIndex,
      std::vector<SNLBitNet*>& address,
      SNLBitNet*& valid);

    InferredMemoryReadPort* getOrCreateInferredMemoryReadPort(
      SNLDesign* design,
      InferredMemory& memory,
      const Expression* selectorExpr,
      const std::optional<slang::SourceRange>& sourceRange,
      std::optional<int32_t> constantIndex = std::nullopt);

    bool tryResolveInferredMemoryReadBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool buildInferredMemoryWriteBaseBits(
      SNLDesign* design,
      InferredMemory& memory,
      const InferredMemoryWriteAction& writeAction,
      std::vector<SNLBitNet*>& bits,
      std::vector<SNLBitNet*>* stateBits,
      std::string& failureReason);

    bool tryExtractInferredMemoryLocalSlice(
      const Expression& expr,
      const slang::ast::ValueSymbol& rootSymbol,
      int32_t selectorIndex,
      size_t entryWidth,
      size_t& bitOffset,
      size_t& bitWidth,
      std::string& failureReason) const;

    bool resolveInferredMemoryLocalBits(
      SNLDesign* design,
      const Expression& expr,
      int32_t selectorIndex,
      const InferredMemory& memory,
      const std::vector<SNLBitNet*>& stateBits,
      const std::vector<SNLBitNet*>& shadowBits,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      std::string& failureReason);

    bool inferredMemoryLocalSelectorMatches(
      const slang::ast::Expression& selectorExpr,
      const ActiveInferredMemoryLocalContext& context);
    // LCOV_EXCL_START
    bool tryExtractActiveInferredMemoryLocalSlice(
      const Expression& expr,
      const slang::ast::ValueSymbol& rootSymbol,
      const ActiveInferredMemoryLocalContext& context,
      size_t entryWidth,
      size_t& bitOffset,
      size_t& bitWidth);
    // LCOV_EXCL_STOP

    bool tryResolveActiveInferredMemoryLocalBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool expressionReferencesInferredMemoryLocal(
      const Expression& expr,
      const InferredMemory& memory) const;

    SNLBitNet* buildInferredMemoryLocalConditionBit(
      SNLDesign* design,
      const Expression& expr,
      int32_t selectorIndex,
      const InferredMemory& memory,
      const std::vector<SNLBitNet*>& stateBits,
      const std::vector<SNLBitNet*>& shadowBits,
      const std::optional<slang::SourceRange>& sourceRange,
      std::string& failureReason);

    bool applyInferredMemoryCommitActionsForIndex(
      SNLDesign* design,
      const InferredMemory& memory,
      int32_t selectorIndex,
      const std::vector<InferredMemoryCommitAction>& actions,
      const std::vector<SNLBitNet*>& stateBits,
      const std::vector<SNLBitNet*>& shadowBits,
      std::vector<SNLBitNet*>& bits,
      std::string& failureReason);

    bool applyInferredMemoryCommitPrograms(
      SNLDesign* design,
      const InferredMemory& memory,
      const std::vector<SNLBitNet*>& selectorBits,
      const std::vector<SNLBitNet*>& stateBits,
      const std::vector<SNLBitNet*>& shadowBits,
      const std::optional<slang::SourceRange>& sourceRange,
      std::vector<SNLBitNet*>& bits,
      std::string& failureReason);

    bool buildInferredMemoryWriteDataBits(
      SNLDesign* design,
      InferredMemory& memory,
      const InferredMemoryWriteAction& writeAction,
      std::vector<SNLBitNet*>& dataBits,
      std::vector<SNLBitNet*>* stateBits,
      std::string& failureReason);

    bool lowerInferredMemoryCombinationalBlock(
      SNLDesign* design,
      InferredMemory& memory,
      const std::vector<InferredMemoryWriteAction>& writeActions,
      std::string& failureReason);

    bool lowerInferredMemoryCombinationalBlock(
      SNLDesign* design,
      InferredMemory& memory,
      std::string& failureReason);

    bool lowerInferredMemoryDirectSequentialBlock(
      SNLDesign* design,
      InferredMemory& memory,
      std::string& failureReason);

    void finalizeInferredMemories(SNLDesign* design);

    void visitInterfacePortSignals(
      const slang::ast::InterfacePortSymbol& port,
      const std::function<void(const std::string&,
        const slang::ast::ModportPortSymbol&)>& visit);

    void createTerms(SNLDesign* design, const InstanceBodySymbol& body);

    void createNets(SNLDesign* design, const InstanceBodySymbol& body);

    SNLInstance* createGateInstance(SNLDesign* design, const NLDB0::GateType& type,
                                    const std::vector<SNLNet*>& inputNets, SNLNet*& outNet,
                                    const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLInstance* createWordGateInstance(
      SNLDesign* design, const NLDB0::GateType& type,
      const std::vector<std::vector<SNLBitNet*>>& operands,
      const std::vector<SNLBitNet*>& output,
      const std::optional<slang::SourceRange>& sourceRange);

    std::vector<SNLBitNet*> createWordGateResult(
      SNLDesign* design, const NLDB0::GateType& type,
      const std::vector<std::vector<SNLBitNet*>>& operands,
      const std::optional<slang::SourceRange>& sourceRange);

    bool hasNonTransferableAliasMetadata(const SNLDesignObject* object) const;

    void retainAliasSourceLocation(
      const SNLDesignObject* from,
      SNLDesignObject* producer) const;

    bool tryCollapseAnonymousAssignAlias(SNLInstance* assignInstance);

    bool tryCollapseAnonymousBusAssignAlias(SNLBusNet* alias);

    void collapseAnonymousAssignAliases();

    SNLInstance* createAssignInstance(
      SNLDesign* design,
      SNLNet* inNet,
      SNLNet* outNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createDirectAssign(
      SNLDesign* design,
      SNLNet* rhsNet,
      SNLNet* lhsNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool sameSymbolIdentity(const Symbol& left, const Symbol& right) const;

    std::optional<int64_t> getActiveForLoopConstant(const Expression& expr) const;

    static bool containsIdentifierToken(const std::string& text, std::string_view identifier);

    static std::string trimASCIIWhitespace(std::string text);

    std::optional<int64_t> getActiveForLoopConstantFromExactSourceIdentifier(
      const Expression& expr) const;

    std::optional<int64_t> getActiveForLoopConstantFromSource(const Expression& expr) const;

    std::optional<int64_t> getActiveForLoopConstantFromSourceRange(
      const std::optional<slang::SourceRange>& sourceRange) const;

    bool hasActiveForLoopContext() const;

    std::vector<std::pair<const Symbol*, int64_t>> captureActiveForLoopConstants() const;

    template <typename Callback>
    auto withActiveForLoopConstants(
      const std::vector<std::pair<const Symbol*, int64_t>>& bindings,
      Callback&& callback) const -> decltype(callback()) {
      const auto savedSize = activeForLoopConstants_.size();
      activeForLoopConstants_.insert(
        activeForLoopConstants_.end(),
        bindings.begin(),
        bindings.end());
      const auto restoreBindings = slang::ScopeGuard([&]() {
      activeForLoopConstants_.resize(savedSize);
      });
      return callback();
    }

    bool isCurrentForLoopBreakRequested() const;

    void setCurrentForLoopBreakRequested(bool value) const;

    void requestCurrentForLoopBreak() const;

    const Symbol* getConstantEvalSymbol(const Expression& expr) const;

    bool getConstantUnsigned(const Expression& expr, uint64_t& value) const;

    bool tryMultiplyInt64(int64_t lhs, int64_t rhs, int64_t& result) const;

    bool tryPowerInt64(int64_t base, int64_t exponent, int64_t& value) const;

    void encodeSignedInt64ConstantBits(
      int64_t signedValue,
      size_t targetWidth,
      std::vector<bool>& encodedBits) const;

    void encodeUnsignedProductBits(
      uint64_t leftValue,
      uint64_t rightValue,
      size_t targetWidth,
      std::vector<bool>& encodedBits) const;

    bool collectIndexedRangeElementIndices(
      int32_t startIndex,
      int32_t sliceWidth,
      bool indexedDown,
      std::vector<int32_t>& indices) const;

    bool resolveWildcardPatternWidthFallback(
      const std::optional<size_t>& directWidth,
      bool canonicalIntegral,
      int32_t bitWidth,
      size_t& resolvedWidth) const;

    std::string formatAssignmentLHSResolutionFailureReason(
      bool hasLhsNet,
      const std::string& lhsDescription,
      const std::string& failureReason) const;

    std::string formatSequentialConcatLeafFailureReason(
      const std::string& lhsDescription,
      const std::string& leafFailureReason) const;

    std::string formatDescribedFailure(
      const std::string& prefix,
      const std::string& description) const;

    std::string formatQuotedDescriptionFailure(
      const std::string& prefix,
      const std::string& description) const;

    bool convertConstant(
      const slang::ast::ConversionExpression& conversion,
      int64_t operandValue,
      int64_t& value) const;

    bool getConstantInt64(const Expression& expr, int64_t& value) const;

    void resizeBitsToWidth(
      std::vector<SNLBitNet*>& bits,
      size_t width,
      SNLBitNet* fillBit) const;

    void resizeLogicBitsToWidth(
      std::vector<slang::logic_t>& bits,
      size_t width,
      slang::logic_t fillBit) const;

    std::optional<bool> resolveUnbasedOrStructuredPatternBits(
      SNLDesign* design,
      const Expression& stripped,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      bool allowUnpackedArrayPatterns = true);

    std::optional<size_t> getIntegralExpressionBitWidth(const Expression& expr) const;

    std::optional<size_t> getRepresentableExpressionBitWidth(const Expression& expr) const;

    std::optional<size_t> getValueSymbolBitWidth(const slang::ast::ValueSymbol& symbol) const;

    bool shouldMaterializeConstantSelectionBaseNet(const Expression& expr) const;

    std::optional<size_t> getPackedElementSelectionWidth(
      const Type& valueType,
      size_t valueBitWidth) const;

    std::optional<size_t> getElementSelectAssignmentPackedWidth(
      const Type& valueType,
      size_t valueBitWidth) const;

    bool selectsNonBitstreamUnpackedElement(const Type& valueType) const;

    bool getConstantInt32(const Expression& expr, int32_t& value) const;

    bool resolveSelectBits(
      SNLDesign* design,
      const Expression& selectExpr,
      std::vector<SNLBitNet*>& bits);

    bool resolveStaticSelectableExpressionBits(
      SNLDesign* design,
      const Expression& expr,
      std::vector<SNLBitNet*>& bits);

    bool resolveSelectableExpressionBits(
      SNLDesign* design,
      const Expression& expr,
      std::vector<SNLBitNet*>& bits);

    bool extractFunctionReturnConstantBit(const Statement& stmt, bool& value) const;

    bool extractFunctionReturnExpression(const Statement& stmt, const Expression*& expr) const;

    bool getExpressionConstantValue(
      const Expression& expr,
      slang::ConstantValue& value) const;

    bool buildCaseInsideMatchBit(
      SNLDesign* design,
      const Expression& valueExpr,
      const Expression& itemExpr,
      SNLBitNet*& matchBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool resolveSimpleCaseInsideFunctionCallBit(
      SNLDesign* design,
      const slang::ast::CallExpression& callExpr,
      SNLBitNet*& resultBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool resolveRangeCheckFunctionCallBit(
      SNLDesign* design,
      const slang::ast::CallExpression& callExpr,
      SNLBitNet*& resultBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool materializeFunctionArgumentNet(
      SNLDesign* design,
      const slang::ast::FormalArgumentSymbol& formalArg,
      const Expression& callArg,
      SNLNet*& argumentNet);

    bool canEvaluateConstantFunctionCall(const slang::ast::CallExpression& callExpr) const;

    bool resolveSimpleReturnFunctionCallBits(
      SNLDesign* design,
      const slang::ast::CallExpression& callExpr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    void collectFunctionReturnExpressions(
      const Statement& stmt, std::vector<const Expression*>& expressions) const;

    bool replayFunctionUntilReturn(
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
      std::string& failureReason);

    struct LoopReplay;

    bool replayFunctionLoopTransfers(
      SNLDesign* design,
      const Statement& body,
      const Expression& trackedLhs,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      const std::unordered_set<const slang::ast::ValueSymbol*>& replaySymbols,
      bool implicitResult,
      const LoopReplay* loopReplay = nullptr);

    bool resolveSimpleProceduralReturnFunctionCallBits(
      SNLDesign* design,
      const slang::ast::CallExpression& callExpr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool resolveSimpleCaseReturnFunctionCallBits(
      SNLDesign* design,
      const slang::ast::CallExpression& callExpr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool resolveProceduralReplayEnvSelectionBits(
      const Expression& expr,
      const Expression& baseExpr,
      const std::vector<SNLBitNet*>& baseBits,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits) const;

    bool resolveProceduralReplayEnvBits(
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits) const;

    bool resolveActiveProceduralReplayBits(
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits) const;

    void substituteFunctionArgumentBits(std::vector<SNLBitNet*>& bits) const;

    void resolveSelectionBaseBits(
      SNLDesign* design,
      const Expression& valueExpr,
      SNLNet*& valueNet,
      std::vector<SNLBitNet*>& valueBits);

    bool tryResolveExpressionBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool resolveExpressionBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    // A sampled value function in a block on one clock edge (IEEE 1800-2017,
    // 16.9.3): the clock of the block samples its argument (16.14.6), and a
    // register on that clock holds each earlier sample, as CIRCT's
    // `lib/Conversion/LTLToCore/LTLToCore.cpp` and EBMC's
    // `src/ebmc/instrument_past.cpp` build them. A register starts with the
    // default sampled value of the argument (16.5.1). False where the call is
    // left out: outside such a block, with a clocking event or a gating
    // expression of its own, or with an argument that is not a variable, a
    // net or a part of one.
    bool resolveSampledValueFunctionBits(
      SNLDesign* design,
      const slang::ast::CallExpression& call,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    // The end point of a sequence, `s.triggered`, that a block of a checker
    // on one edge of a clock reads: a net that the reader of the properties
    // gives its value. False anywhere else.
    bool resolveEndPointBits(
      SNLDesign* design,
      const slang::ast::CallExpression& call,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    // The registers of what the action blocks of an assertion statement of
    // a checker assign. False, with nothing built, for an assertion outside
    // the form that the function describes.
    bool createActionRegisters(
      SNLDesign* design,
      const slang::ast::ProceduralBlockSymbol& block,
      const slang::ast::ConcurrentAssertionStatement& stated);

    bool resolveGateOperandBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      std::string* failureReason = nullptr);

    struct ConditionalZeroContribution {
      const Expression* condition {nullptr};
      const Expression* value {nullptr};
      bool invertCondition {false};
      bool constantZero {false};
    };

    struct EqualitySelectorInfo {
      const slang::ast::ValueSymbol* selectorSymbol {nullptr};
      uint64_t value {0};
    };

    bool isConstantZeroExpression(const Expression& expr) const;

    bool matchEqualitySelectorExpression(
      const Expression& expr,
      EqualitySelectorInfo& selector) const;

    void recordEqualitySelectorNet(SNLNet* net, const Expression& expr);

    bool matchConditionalZeroContribution(
      const Expression& expr,
      ConditionalZeroContribution& contribution) const;

    bool createBitwiseOrConditionalZeroAssign(
      SNLDesign* design,
      const NLDB0::GateType& gateType,
      const std::vector<const Expression*>& operands,
      const std::vector<SNLBitNet*>& lhsBits,
      bool& handled,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      std::string* failureReason = nullptr);

    bool createBitwiseGateAssign(
      SNLDesign* design,
      const NLDB0::GateType& gateType,
      const std::vector<const Expression*>& operands,
      const std::vector<SNLBitNet*>& lhsBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      std::string* failureReason = nullptr);

    bool resolveExpressionBitsOrUnknownLiteralBitsAsZero(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      bool& usedUnknownFallback,
      UnknownLiteralKinds* unknownKinds = nullptr);

    bool createAddSubInstance(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      const std::vector<SNLBitNet*>& outputBits,
      bool subtract,
      const std::optional<slang::SourceRange>& sourceRange);

    bool createAddAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool buildAddSubBits(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      std::vector<SNLBitNet*>& resultBits,
      bool subtract,
      const std::optional<slang::SourceRange>& sourceRange);

    bool addBitVectors(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      std::vector<SNLBitNet*>& sumBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool subtractBitVectors(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      std::vector<SNLBitNet*>& differenceBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createPowerOfTwoBits(
      SNLDesign* design,
      const Expression& exponentExpr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool multiplyBitVectors(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      std::vector<SNLBitNet*>& productBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createMultiplyAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createDivModResultBits(
      SNLDesign* design,
      const slang::ast::BinaryExpression& binaryExpr,
      size_t targetWidth,
      bool useRemainder,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createSubAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createComparisonAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      slang::ast::BinaryOperator op,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createEqualityAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      bool wildcardRhs = false,
      bool invert = false);

    bool createRelationalAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& leftExpr,
      const Expression& rightExpr,
      slang::ast::BinaryOperator op,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool resolveShiftAmountBits(
      SNLDesign* design,
      const Expression& shiftAmountExpr,
      size_t shiftWidth,
      std::vector<SNLBitNet*>& shiftBits,
      std::string* failureReason = nullptr);

    bool createShiftInstance(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& valueBits,
      const std::vector<SNLBitNet*>& countBits,
      const std::vector<SNLBitNet*>& outputBits,
      bool right,
      bool arithmetic,
      const std::optional<slang::SourceRange>& sourceRange);

    bool createLogicalRightShiftAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& valueExpr,
      const Expression& shiftAmountExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      std::string* failureReason = nullptr);

    bool createArithmeticRightShiftAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& valueExpr,
      const Expression& shiftAmountExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      std::string* failureReason = nullptr);

    bool createLogicalLeftShiftAssign(
      SNLDesign* design,
      SNLNet* lhsNet,
      const Expression& valueExpr,
      const Expression& shiftAmountExpr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createLessThanBit(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& left,
      const std::vector<SNLBitNet*>& right,
      bool signedCompare,
      const std::optional<slang::SourceRange>& sourceRange);

    bool tryResolveSumComparisonBits(
      SNLDesign* design,
      const Expression& sum,
      const Expression& threshold,
      size_t width,
      std::vector<SNLBitNet*>& sumBits,
      std::vector<SNLBitNet*>& thresholdBits,
      const std::optional<slang::SourceRange>& sourceRange);

    bool tryResolveLimitedPowerOfTwo(
      SNLDesign* design,
      const Expression& expr,
      size_t lowWidth,
      size_t shiftLimit,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange);

    bool isKnownOne(const Expression& expr) const;

    bool resolveLeftShiftBits(
      SNLDesign* design,
      const Expression& valueExpr,
      const Expression& shiftAmountExpr,
      size_t width,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange);

    std::vector<SNLBitNet*> buildLeftShiftBits(
      SNLDesign* design,
      std::vector<SNLBitNet*> value,
      std::vector<SNLBitNet*> count,
      const std::optional<slang::SourceRange>& sourceRange);

    bool tryResolveShiftMaskBits(
      SNLDesign* design,
      const Expression& left,
      const Expression& right,
      size_t width,
      std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange);

    SNLScalarNet* getConstNet(
      SNLDesign* design,
      SNLNet::Type::TypeEnum type);

    SNLScalarNet* getConstNet(SNLDesign* design, bool one);

    SNLScalarNet* getConstNet(SNLDesign* design, slang::logic_t value);

    std::vector<SNLBitNet*> collectBits(SNLNet* net);

    struct PackedNetRef {
      SNLNet* net {nullptr};
      NLID::Bit msb {0};
      NLID::Bit lsb {0};
    };

    size_t getPackedNetRefWidth(const PackedNetRef& ref) const;

    bool tryGetPackedNetRef(const std::vector<SNLBitNet*>& bits, PackedNetRef& ref) const;

    std::vector<SNLBitNet*> collectBits(const PackedNetRef& ref);

    void connectInstanceTermBits(
      SNLInstance* instance,
      SNLTerm* term,
      const std::vector<SNLBitNet*>& bits);

    SNLBitNet* getSingleBitNet(SNLNet* net);

    SNLBitNet* reduceBitsToTruthBit(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& bits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createLogicalImplicationBit(
      SNLDesign* design,
      SNLBitNet* lhsBit,
      SNLBitNet* rhsBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createLogicalEquivalenceBit(
      SNLDesign* design,
      SNLBitNet* lhsBit,
      SNLBitNet* rhsBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createLogicalBinaryBit(
      SNLDesign* design,
      slang::ast::BinaryOperator op,
      SNLBitNet* lhsBit,
      SNLBitNet* rhsBit,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* resolveConditionNet(
      SNLDesign* design,
      const Expression& conditionExpr,
      const std::string& condBaseName,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* resolvePatternConditionNet(
      SNLDesign* design,
      const Expression& conditionExpr,
      const slang::ast::Pattern* conditionPattern,
      const std::string& condBaseName,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    std::string getExpressionBaseName(const Expression& expr) const;

    // LCOV_EXCL_START
    std::string describeExpressionKind(slang::ast::ExpressionKind kind) const;
    // LCOV_EXCL_STOP

    // LCOV_EXCL_START
    std::string describeUnaryOperator(slang::ast::UnaryOperator op) const;
    // LCOV_EXCL_STOP

    // LCOV_EXCL_START
    std::string describeRangeSelectionKind(slang::ast::RangeSelectionKind kind) const;
    // LCOV_EXCL_STOP

    // LCOV_EXCL_START
    std::string describeExpression(const Expression& expr) const;
    // LCOV_EXCL_STOP

    std::string describeLHSForDiagnostics(const Expression& expr) const;

    // LCOV_EXCL_START
    std::string joinName(const std::string& prefix, const std::string& base) const;
    // LCOV_EXCL_STOP

    std::string sanitizeName(const std::string& text) const;

    bool isInsideGenerateScope(const Symbol& symbol) const;

    bool isInterfaceMember(const Symbol& symbol) const;

    std::string getLoweredSymbolName(const Symbol& symbol) const;

    std::string getInferredMemoryBaseName(const Symbol& symbol) const;

    SNLNet* getLoweredValueSymbolNet(
      SNLDesign* design,
      const slang::ast::ValueSymbol& symbol) const;

    void setLoweredValueSymbolNet(
      SNLDesign* design,
      const slang::ast::ValueSymbol& symbol,
      SNLNet* net);

    bool isCompatibleNet(const SNLNet* net, const SNLNet* like) const;

    SNLNet* getOrCreateNamedNet(
      SNLDesign* design,
      const std::string& baseName,
      const SNLNet* like,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    struct BitVectorExpressionCacheKey {
      enum class Kind { PowerOfTwo, TableSelect, Mux };
      Kind kind;
      SNLDesign* design {nullptr};
      size_t width {0};
      size_t elementCount {0};
      bool isSigned {false};
      std::vector<SNLBitNet*> dataBits {};
      std::vector<SNLBitNet*> selectorBits {};

      bool operator==(const BitVectorExpressionCacheKey& other) const = default;
    };

    struct BitVectorExpressionCacheKeyHash {
      size_t operator()(const BitVectorExpressionCacheKey& key) const noexcept {
        size_t hash = std::hash<SNLDesign*>{}(key.design);
        hash = hashCombine(hash, static_cast<size_t>(key.kind));
        hash = hashCombine(hash, key.width);
        hash = hashCombine(hash, key.elementCount);
        hash = hashCombine(hash, key.isSigned);
        for (auto* bit : key.dataBits) {
          hash = hashCombine(hash, std::hash<SNLBitNet*>{}(bit));
        }
        for (auto* bit : key.selectorBits) {
          hash = hashCombine(hash, std::hash<SNLBitNet*>{}(bit));
        }
        return hash;
      }
    };

    struct GateOutputCacheKey {
      SNLDesign* design {nullptr};
      std::string gateType {};
      std::vector<SNLNet*> inputs {};

      bool operator==(const GateOutputCacheKey& other) const {
        return design == other.design &&
               gateType == other.gateType &&
               inputs == other.inputs;
      }
    };

    struct GateOutputCacheKeyHash {
      size_t operator()(const GateOutputCacheKey& key) const noexcept {
        size_t hashValue = std::hash<SNLDesign*>{}(key.design);
        hashValue =
          SNLSVConstructorImpl::hashCombine(hashValue, std::hash<std::string>{}(key.gateType));
        for (auto* input : key.inputs) {
          hashValue =
            SNLSVConstructorImpl::hashCombine(hashValue, std::hash<SNLNet*>{}(input));
        }
        return hashValue;
      }
    };

    SNLNet* createGateOutput(
      SNLDesign* design,
      const NLDB0::GateType& type,
      const std::vector<SNLNet*>& inputs,
      SNLBitNet* outNet = nullptr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLNet* createBinaryGate(
      SNLDesign* design,
      const NLDB0::GateType& type,
      SNLNet* in0,
      SNLNet* in1,
      SNLBitNet* outNet = nullptr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLNet* createUnaryGate(
      SNLDesign* design,
      const NLDB0::GateType& type,
      SNLNet* in0,
      SNLBitNet* outNet = nullptr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createAndBitGate(
      SNLDesign* design,
      SNLNet* in0,
      SNLNet* in1,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    SNLBitNet* createNotBitGate(
      SNLDesign* design,
      SNLNet* in0,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    using PendingMuxSelection = SNLHDLMuxSelection<std::optional<slang::SourceRange>>;

    void annotateMuxSelectionSources(SNLBitNet* bit,
        const PendingMuxSelection::Sources& sources);

    std::vector<SNLBitNet*> emitPendingMuxSelection(SNLDesign* design,
        SNLBitNet* condition, const std::vector<SNLBitNet*>& no,
        const std::vector<SNLBitNet*>& yes, const PendingMuxSelection::Sources& sources);

    std::vector<SNLBitNet*> materializeMuxSelection(
        SNLDesign* design, PendingMuxSelection& selection);

    PendingMuxSelection mergeMuxSelection(SNLDesign* design, SNLBitNet* condition,
        PendingMuxSelection no, PendingMuxSelection yes,
        const std::optional<slang::SourceRange>& source);

    void createMux2Instance(
      SNLDesign* design,
      SNLBitNet* select,
      const PackedNetRef& inA,
      const PackedNetRef& inB,
      SNLNet* outNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    void createMux2Instance(
      SNLDesign* design,
      SNLBitNet* select,
      SNLBitNet* inA,
      SNLBitNet* inB,
      SNLBitNet* outNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool createMux2Instance(
      SNLDesign* design,
      SNLBitNet* select,
      const std::vector<SNLBitNet*>& inA,
      const std::vector<SNLBitNet*>& inB,
      std::vector<SNLBitNet*>& outBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      SNLNet* explicitOutNet = nullptr,
      bool preserveIdenticalBits = true);

    bool createTableSelectInstance(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& dataBits,
      const std::vector<SNLBitNet*>& selectorBits,
      size_t elementWidth,
      size_t elementCount,
      std::vector<SNLBitNet*>& outBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    bool buildStepByOneBits(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& inBits,
      int8_t stepDelta,
      std::vector<SNLBitNet*>& stepBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const std::vector<SNLBitNet*>* sumOutBits = nullptr);

    std::vector<SNLBitNet*> buildIncrementer(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& inBits,
      const std::vector<SNLBitNet*>& sumOutBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    enum class ProceduralAssignmentScheduling { Blocking, NonBlocking, Unknown };

    struct AssignAction {
      std::optional<std::vector<SNLBitNet*>> evaluatedBits {};
      const Expression* lhs {nullptr};
      const Expression* rhs {nullptr};
      std::vector<std::pair<const Symbol*, int64_t>> loopConstants {};
      std::vector<std::pair<std::string, int64_t>> loopNameConstants {};
      int8_t stepDelta {0};
      std::optional<slang::ast::BinaryOperator> compoundOp {};
      ProceduralAssignmentScheduling scheduling {ProceduralAssignmentScheduling::Unknown};
    };

    struct ProceduralAssignmentSchedulingSummary {
      bool hasBlocking {false};
      bool hasNonBlocking {false};
      std::unordered_map<const slang::ast::ValueSymbol*, uint8_t> schedulingBySymbol {};
    };

    bool assignmentUpdatesActiveProceduralValue(const AssignAction& action) const;

    struct DirectSequentialAssignment {
      const Expression* lhs {nullptr};
      AssignAction action {};
    };

    struct DirectSequentialAssignmentTable {
      std::vector<DirectSequentialAssignment> assignments {};
      std::unordered_map<const slang::ast::ValueSymbol*, size_t> bySymbol {};
    };

    struct GuardedSequentialCondition {
      const Expression* expr {nullptr};
      bool expectedValue {true};
    };

    struct GuardedSequentialConditionNetCacheKey {
      const Expression* expr {nullptr};
      bool expectedValue {true};

      bool operator==(const GuardedSequentialConditionNetCacheKey& other) const {
        return expr == other.expr && expectedValue == other.expectedValue;
      }
    };

    struct GuardedSequentialConditionNetCacheKeyHash {
      size_t operator()(const GuardedSequentialConditionNetCacheKey& key) const {
        const auto exprHash = std::hash<const Expression*>{}(key.expr);
        const auto valueHash = std::hash<bool>{}(key.expectedValue);
        return exprHash ^ (valueHash + 0x9e3779b9 + (exprHash << 6) + (exprHash >> 2));
      }
    };

    using GuardedSequentialConditionNetCache = std::unordered_map<
      GuardedSequentialConditionNetCacheKey,
      SNLBitNet*,
      GuardedSequentialConditionNetCacheKeyHash>;

    struct GuardedDirectSequentialAssignment {
      const Expression* lhs {nullptr};
      AssignAction action {};
      std::vector<GuardedSequentialCondition> guards {};
    };

    struct GuardedDirectSequentialAssignmentTable {
      std::vector<GuardedDirectSequentialAssignment> assignments {};
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<size_t>>
        bySymbol {};
    };

    // Per-register index of the top-level statements that drive a sequential
    // branch. Unlike DirectSequentialAssignmentTable this tolerates guarded
    // conditional assignments (if/case) as long as every top-level statement
    // writes a single integral named register, which is the common generated
    // RTL shape (e.g. XiangShan TLFIFOFixer's thousands of reset/update regs).
    struct SequentialBranchStatementIndex {
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<const Statement*>>
        bySymbol {};
      std::unordered_map<const slang::ast::ValueSymbol*, const Expression*>
        representativeLhs {};
      std::vector<const slang::ast::ValueSymbol*> order {};
    };

    struct SequentialStatementAssignmentCacheEntry {
      bool collectSucceeded {false};
      std::vector<const Expression*> lhsExpressions {};
    };

    using SequentialStatementAssignmentCache =
      std::unordered_map<const Statement*, SequentialStatementAssignmentCacheEntry>;

    enum class DirectSequentialConditionalLowering {
      NotApplicable,
      Lowered,
      Failed
    };

    struct AlwaysFFChain {
      const Expression* lhs {nullptr};
      const Expression* resetCond {nullptr};
      AssignAction resetAction {};
      const Expression* enableCond {nullptr};
      AssignAction enableAction {};
      AssignAction defaultAction {};
      bool hasDefault {false};
    };

    struct AlwaysLatchPattern {
      struct PriorityBranch {
        const Expression* condition {nullptr};
        const slang::ast::Pattern* conditionPattern {nullptr};
        AssignAction action {};
      };

      const Expression* lhs {nullptr};
      const Expression* enableCond {nullptr};
      const slang::ast::Pattern* enablePattern {nullptr};
      AssignAction dataAction {};
      std::vector<PriorityBranch> additionalBranches {};
      const Expression* defaultLhs {nullptr};
      AssignAction defaultAction {};
      bool hasDefault {false};
    };

    bool assignmentActionRequiresCurrentBits(const AssignAction& action) const;

    bool isIntegralNamedLHS(const Expression* expr) const;

    bool actionReferencesLHSRoot(
      const AssignAction& action,
      const Expression& lhsExpr) const;

    bool canLowerAlwaysLatchAsCombinational(const Statement& stmt) const;

    const Statement* unwrapStatement(const Statement& stmt) const;

    bool isDiscardedInputOnlyFunctionCall(const Expression& expr) const;

    static bool isLocalOfSubroutine(const Symbol& symbol);

    // Whether a variable lives for one run of the block that uses it: an
    // automatic one, or an argument or a local variable of a function that
    // runs in place of its call.
    bool isAutomaticVariable(const slang::ast::ValueSymbol& symbol) const;

    // Gives each variable outside the function that a call reads. The body runs
    // in one time unit, so it reads them as they are at the call (IEEE
    // 1800-2017, 13.2).
    static void forEachReadOfCall(
      const slang::ast::CallExpression& call,
      const std::function<void(const slang::ast::ValueSymbol&)>& variable);

    // Gives each variable that an assignment to `target` writes, below the
    // selects on it, and each index of these selects.
    static void forEachWritten(
      const Expression& target,
      const std::function<void(const Expression&)>& variable,
      const std::function<void(const Expression&)>& index = {});

    // Whether a call of the function writes a variable of the design that is
    // not one of the function, also through a call in it.
    bool writesOutside(const slang::ast::SubroutineSymbol& subroutine) const;
    // Whether the subroutine returns in the time step of its call: a function,
    // or a task without a statement that waits, also through the tasks that
    // it calls (IEEE 1800-2017, 13.3).
    bool returnsAtOnce(const slang::ast::SubroutineSymbol& subroutine) const;
    // Such a call of a function with inputs only, and one within an expression.
    bool isWritingCall(const slang::ast::CallExpression& call) const;
    bool hasWritingCall(const Expression& expr) const;

    // The body of a block, with the statements of a function in place of a call
    // statement that writes a variable outside the function: its arguments take
    // the values of the call first (IEEE 1800-2017, 13.4 and 13.5.1; E. Clarke,
    // D. Kroening, F. Lerda, "A Tool for Checking ANSI-C Programs", TACAS 2004).
    const Statement& getBlockBody(const slang::ast::ProceduralBlockSymbol& block) const;
    const Statement* runCallsInPlace(
      const Statement& stmt,
      const Symbol& block,
      std::vector<const slang::ast::SubroutineSymbol*>& running) const;
    const Statement* runInPlace(
      const slang::ast::CallExpression& call,
      slang::SourceRange range,
      const Symbol& block,
      std::vector<const slang::ast::SubroutineSymbol*>& running) const;

    // Reports each call left in a block, or in an expression, that writes a
    // variable outside its function. True when there is one.
    bool refuseWritingCalls(const Statement* stmt, const Expression* expr);

    bool isIgnorableSequentialTimingStatement(const Statement& stmt) const;

    // Whether `stmt` writes no other variable than the automatic ones that it
    // declares, and neither waits nor starts another process.
    bool writesOnlyItsVariables(const Statement& stmt) const;
    bool isIgnorableSequentialStatementTree(const Statement& stmt) const;

    bool evaluateConfigurationConstant(
      const Expression& expr,
      int64_t& value) const;

    bool isNonStructuralConfigurationAssertionAction(const Statement& stmt) const;

    bool analyzeConfigurationInitialStatement(
      const Statement& stmt,
      size_t& evaluatedIterations,
      std::string& failureReason);

    struct CombinationalSubtreeSummary {
      std::unordered_set<const slang::ast::ValueSymbol*> affectedSymbols {};
      std::unordered_set<const slang::ast::ValueSymbol*> nonWholeWrites {};
      bool mayBreak {false};
      bool hasUnknownEffects {false};
      bool computed {false};
    };

    using CombinationalSubtreeSummaryCache =
      std::unordered_map<const Statement*, CombinationalSubtreeSummary>;

    // A loop that applyCombinationalStatementForLhs hands over because the
    // number of its turns, or what a turn runs, depends on a signal. It is
    // unrolled up to a bound, and a jump is a guard on the statements after it
    // (IEEE 1800-2017, 12.8; D. Kroening, P. Schrammel, M. Tautschnig, "CBMC:
    // The C Bounded Model Checker", arXiv 2302.02384, 3.1 and 5.2).
    struct LoopReplay {
      const slang::ast::ValueSymbol& trackedSymbol;
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols;
      CombinationalSubtreeSummaryCache* subtreeSummaryCache;
      bool preserveAssignmentScheduling;
      std::string& failureReason;
    };

    bool subtreeLeavesAlone(
      const Statement& stmt,
      const Expression& lhsExpr,
      CombinationalSubtreeSummaryCache& cache,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols) const;
    using ProceduralReplayEnv =
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<SNLBitNet*>>;
    using PendingReplayValues =
      std::unordered_map<const slang::ast::ValueSymbol*, PendingMuxSelection>;
    using ProceduralReplayDependencyMap =
      std::unordered_map<
        const slang::ast::ValueSymbol*,
        std::unordered_set<const slang::ast::ValueSymbol*>>;

    void collectExpressionRootValueSymbols(
      const Expression& expr,
      std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const;

    bool initializesAutomaticFunctionArray(const slang::ast::VariableSymbol& symbol) const;

    void collectProceduralLHSIndexSymbols(
      const Expression& expression,
      std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const;

    void collectProceduralReplayDependencies(
      const Statement& stmt,
      ProceduralReplayDependencyMap& dependencyMap,
      const std::unordered_set<const slang::ast::ValueSymbol*>& conditionSymbols,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr) const;

    std::unordered_set<const slang::ast::ValueSymbol*> getProceduralReplayRelevantSymbols(
      const slang::ast::ValueSymbol& trackedSymbol,
      const ProceduralReplayDependencyMap& dependencyMap) const;

    const CombinationalSubtreeSummary& getOrComputeCombinationalSubtreeSummary(
      const Statement& stmt,
      CombinationalSubtreeSummaryCache& cache,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr) const;

    const slang::ast::TimedStatement* findTimedStatement(const Statement& stmt);
    // The timed statement as IEEE 1800-2017 reads its event control: an edge
    // with `iff` runs the statement only when the condition is true
    // (9.4.2.3), and the name of a clocking block is its clocking event
    // (14.10), which waitedClockingBlocks_ then holds.
    const slang::ast::TimedStatement* resolveEventControl(
      const slang::ast::TimedStatement& timed);

    // The clock edge of a clocking block, with the condition of the event.
    // None when the event is not one edge of a signal.
    struct ClockingEdge {
      const Expression* clock = nullptr;
      slang::ast::EdgeKind edge = slang::ast::EdgeKind::None;
      const Expression* condition = nullptr;
    };
    static std::optional<ClockingEdge> getClockingEdge(
      const slang::ast::ClockingBlockSymbol& clocking);
    // The clocking block that `event` names, or null.
    static const slang::ast::ClockingBlockSymbol* getWaitedClockingBlock(
      const slang::ast::SignalEventControl& event);
    // Whether the parser lost a condition of the event control: it drops an
    // `iff` that follows an argument which stands for a whole event. Such an
    // argument has no place there (IEEE 1800-2017, 16.8.1).
    static bool losesCondition(const TimingControl& timing);
    // The clocking event that `$inferred_clock` stands for in `event`, as the
    // default value of an argument of a checker, or null: the event of the
    // procedure that holds the instance of the checker, when that event is
    // one edge of a signal, or else the default clocking where the instance
    // stands (IEEE 1800-2017, 17.4).
    // `from` is the scope of what reads the event.
    const slang::ast::SignalEventControl* getInferredClockingEvent(
      const slang::ast::SignalEventControl& event, const slang::ast::Scope* from) const;
    // Whether the nets of `body` are those that `symbol` stands for.
    static bool isDeclaredInModule(const Symbol& symbol, const InstanceBodySymbol& body);
    // A signal of an interface that the module reaches through an interface
    // port or through its own instance of the interface. It is a net of the
    // module that holds the instance (IEEE 1800-2017, 25.3), as in Yosys,
    // `frontends/ast/ast.cc`, expand_interfaces, and in sv2v,
    // `src/Convert/Interface.hs`.
    static bool isOwnInterfaceSignal(const slang::ast::HierarchicalValueExpression& value);
    static bool isInChecker(const Symbol& symbol);
    // A block of a checker reads sampled values, but the variables that its
    // event control uses as they are when it runs (IEEE 1800-2017, 17.5).
    // Gives such reads the value that the event tells, and returns a variable
    // that is read where the event does not tell it, or that the block
    // assigns (`assigns`), or null.
    const slang::ast::ValueSymbol* followEventControl(
      const TimingControl& timing, const Statement& body, bool& assigns);
    // Why a block cannot wait for a clocking block with this statement or
    // expression, or null.
    static const char* getWaitFailure(
      const Statement& stmt, const InstanceBodySymbol& body);
    static const char* getWaitFailure(
      const Expression& expr, const InstanceBodySymbol& body);
    // The signals of a module that a delay holds back.
    std::unordered_set<const slang::ast::ValueSymbol*> collectDelayedSignals(
      const InstanceBodySymbol& body) const;
    // The bits of a variable or net that the module declares, ports included.
    std::vector<SNLBitNet*> getDeclaredBits(
      SNLDesign* design, const slang::ast::ValueSymbol& value);
    // The net of a signal that the design reads through a clocking block.
    SNLNet* createClockingBlockValue(
      SNLDesign* design,
      const slang::ast::ClockVarSymbol& value,
      const std::optional<slang::SourceRange>& sourceRange);
    // The registers behind those nets.
    void createClockingBlockRegisters(SNLDesign* design, const InstanceBodySymbol& body);
    // What the registers of the blocks that wait for a clocking block load.
    // Runs once every signal of the module has its driver.
    void orderClockingBlocks(SNLDesign* design, const InstanceBodySymbol& body);
    SNLBitNet* getClockingConditionNet(SNLDesign* design, const ClockingEdge& edge);
    // Refuses what reads a clocking block, a checker or a block that waits for
    // a clocking block at a moment that the netlist does not tell apart from
    // another one of the same time step. Runs once every module is connected.
    void checkClockingBlocks();
    SNLBitNet* resolveClockNet(SNLDesign* design, const Expression& clock);
    // `stmt` run at an edge with `iff` beside the edge of one asynchronous
    // control. Either event runs the statement, and the condition belongs to
    // its own event (IEEE 1800-2017, 9.4.2.1 and 9.4.2.3): it runs as `if
    // (control) stmt else if (condition) stmt`, each copy with the value that
    // the control has there. Null when what it assigns while the control is
    // active is not made of constants: that form is left out.
    const Statement* runWithConditionalEvent(
      std::span<const TimingControl* const> events,
      const slang::ast::SignalEventControl& conditional, const Statement& stmt);
    // `stmt` with the branches that it takes when `control` has the value
    // `level`.
    const Statement* runUnderControl(
      const Statement& stmt, const Expression& control, bool level);

    bool extractAssignment(const Statement& stmt, const Expression*& lhs, AssignAction& action) const;

    static constexpr size_t DefaultUninferredMemoryWarningBitThreshold = 4096;

    size_t getUninferredMemoryWarningBitThreshold() const;

    bool tryGetMemoryBitCount(
      const NLDB0::MemorySignature& signature,
      size_t& bitCount) const;

    bool isLoweredInferredMemorySymbol(const slang::ast::ValueSymbol& symbol) const;

    void warnLargeUninferredMemorySymbol(
      const slang::ast::ValueSymbol& symbol,
      const NLDB0::MemorySignature& signature,
      const std::string& moduleName,
      const std::optional<slang::SourceRange>& sourceRange,
      size_t threshold);

    void warnLargeUninferredMemoryAssignments(
      const Statement& stmt,
      const std::string& moduleName,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
      size_t threshold);

    bool sameExpressionStructure(const Expression* left, const Expression* right) const;

    bool sameLhs(const Expression* left, const Expression* right) const;

    bool isConcatenationExpression(const Expression* expr) const;

    bool appendFlattenedConcatenationLHSExpressions(
      const Expression& lhsExpr,
      std::vector<const Expression*>& lhsExpressions) const;

    bool collectStreamingLHSLeaves(
      const Expression& expr,
      std::vector<const Expression*>& leaves) const;

    bool resolveStreamingLHSBits(
      SNLDesign* design,
      const Expression& expr,
      std::vector<SNLBitNet*>& bits);

    bool applyCombinationalStreamingAssignment(
      SNLDesign* design,
      const AssignAction& action,
      const Expression& trackedLhs,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols,
      std::string& failureReason);

    bool isForLoopControlSymbolRef(const Expression& expr, const Symbol& symbol) const;

    bool isForLoopControlStepOperand(
      const Expression& expr,
      const Symbol& symbol,
      bool allowLValueReference = false) const;

    bool isActiveForLoopVariableExpr(const Expression& expr) const;

    bool replaySymbolHasConstantBits(const slang::ast::ValueSymbol& symbol) const;

    bool expressionReferencesRuntimeValueSymbol(const Expression& expr) const;

    bool shouldSkipRuntimeConstantEval(const Expression& expr) const;

    bool extractForLoopInitializerValue(
      const Expression& initializerExpr,
      const Symbol* expectedLoopSymbol,
      const Symbol*& resolvedLoopSymbol,
      int64_t& loopValue) const;

    bool extractForLoopControl(
      const slang::ast::ForLoopStatement& forStmt,
      const Symbol*& loopSymbol,
      int64_t& loopValue,
      std::string& failureReason) const;

    bool evaluateForLoopStopCondition(
      const Expression& stopExpr,
      const Symbol& loopSymbol,
      int64_t loopValue,
      bool& shouldExecuteBody,
      std::string& failureReason) const;

    std::optional<std::pair<int64_t, int64_t>> getExpressionValueRange(
      const Expression& expr) const;

    std::optional<bool> getForLoopConditionValue(
      const Expression& condition, const Symbol& loopSymbol, int64_t loopValue) const;

    std::optional<bool> getLoopConditionValue(const Expression& condition) const;

    // What the body of a loop does to the turns of the loop. A null symbol
    // stands for what is not known.
    struct LoopBodyEffects {
      std::unordered_set<const Symbol*> exitConditionSymbols;
      std::unordered_set<const Symbol*> writtenSymbols;
      bool exitsOnSignal {false};
    };

    const LoopBodyEffects& getLoopBodyEffects(const Statement& loop) const;

    bool loopExitsOnSignal(const Statement& loop) const;

    bool needsProceduralReplay(const Statement& stmt) const;

    bool evaluateForLoopStepRHS(
      const Expression& rhsExpr,
      const Symbol& loopSymbol,
      int64_t loopValue,
      int64_t& nextLoopValue,
      bool allowLValueReferenceOperand = false) const;

    bool applyConstantCompoundForLoopOperator(
      slang::ast::BinaryOperator op,
      int64_t rhsValue,
      int64_t& loopValue,
      std::string& failureReason) const;

    bool applyForLoopStepExpression(
      const Expression& stepExpr,
      const Symbol& loopSymbol,
      int64_t& loopValue,
      std::string& failureReason) const;

    // Whether a statement is a loop, and whether it is one without an index in
    // its header: a `while`, `do`, `repeat` or `forever` loop.
    static bool isLoopStatement(const Statement& stmt);
    static bool isLoopWithoutIndex(const Statement& stmt);

    // The condition of a `while` or `do` loop, or the count of a `repeat` loop.
    static const Expression* getLoopExpression(const Statement& stmt);

    const Statement& getStaticLoopBody(const Statement& stmt) const;

    bool unrollStaticLoopStatement(
      const Statement& stmt,
      const std::function<bool()>& bodyCallback,
      std::string& failureReason,
      const std::function<void(const Symbol&, int64_t)>& normalExitCallback = {},
      bool signalExits = false) const;

    bool unrollForLoopStatement(
      const slang::ast::ForLoopStatement& forStmt,
      const std::function<bool()>& bodyCallback,
      std::string& failureReason,
      const std::function<void(const Symbol&, int64_t)>& normalExitCallback = {},
      const Expression* staticStop = nullptr) const;

    bool unrollMultiVariableForLoop(
      const slang::ast::ForLoopStatement& forStmt,
      const std::function<bool()>& bodyCallback,
      std::string& failureReason) const;

    void updateProceduralReplayLoopSymbolFinalValue(
      SNLDesign* design,
      const Symbol& loopSymbol,
      int64_t loopValue,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols);

    const Expression* getTrackedProceduralReplayLHS(const Expression* lhsExpr) const;

    const Expression* getTrackedAlwaysCombLHS(const Expression* lhsExpr) const;

    const Expression* getImmediateSelectionBaseExpression(const Expression* expr) const;

    bool isTrackedSelectionSubLhsOf(
      const Expression* expr,
      const Expression* candidateBase) const;

    void appendTrackedSelectionLHS(
      const Expression* lhsExpr,
      std::vector<const Expression*>& lhsExpressions) const;

    bool isOutputLikeArgumentDirection(ArgumentDirection direction) const;

    bool isDPIImport(const slang::ast::SubroutineSymbol& subroutine) const;

    const slang::ast::CallExpression* getOutputFunctionCallExpression(
      const Statement& stmt,
      const slang::ast::SubroutineSymbol*& subroutine) const;

    bool appendOutputFunctionCallAssignedLHSExpressions(
      const Statement& stmt,
      std::vector<const Expression*>& lhsExpressions,
      bool trackAlwaysCombDynamicLHS,
      bool trackSequentialFallbackLHS,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    bool isSequentialFallbackBaseTrackingSuppressed(const Expression& expr) const;

    bool isStaticFixedUnpackedArraySelection(const Expression& expr) const;

    bool isStaticFixedPackedArraySelection(const Expression& expr) const;

    bool isStaticFixedPackedRangeSelection(const Expression& expr) const;

    const Expression* getTrackedSequentialFallbackLHS(const Expression* lhsExpr) const;

    void collectSequentialFallbackBaseTrackingSuppressedSymbols(
      const Statement& stmt,
      std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const;

    static size_t hashCombine(size_t seed, size_t value);

    struct DynamicElementSelectCacheKey {
      SNLDesign* design {nullptr};
      SNLNet* valueNet {nullptr};
      size_t targetWidth {0};
      int32_t rangeLeft {0};
      int32_t rangeRight {0};
      std::vector<SNLBitNet*> selectorBits {};

      bool operator==(const DynamicElementSelectCacheKey& other) const {
        return design == other.design &&
               valueNet == other.valueNet &&
               targetWidth == other.targetWidth &&
               rangeLeft == other.rangeLeft &&
               rangeRight == other.rangeRight &&
               selectorBits == other.selectorBits;
      }
    };

    struct DynamicElementSelectCacheKeyHash {
      size_t operator()(const DynamicElementSelectCacheKey& key) const noexcept {
        size_t hashValue = std::hash<SNLDesign*>{}(key.design);
        hashValue =
          SNLSVConstructorImpl::hashCombine(hashValue, std::hash<SNLNet*>{}(key.valueNet));
        hashValue =
          SNLSVConstructorImpl::hashCombine(hashValue, std::hash<size_t>{}(key.targetWidth));
        hashValue =
          SNLSVConstructorImpl::hashCombine(hashValue, std::hash<int32_t>{}(key.rangeLeft));
        hashValue =
          SNLSVConstructorImpl::hashCombine(hashValue, std::hash<int32_t>{}(key.rangeRight));
        for (auto* bit : key.selectorBits) {
          hashValue =
            SNLSVConstructorImpl::hashCombine(hashValue, std::hash<SNLBitNet*>{}(bit));
        }
        return hashValue;
      }
    };

    SNLBitNet* buildSelectorEqualsIndexBit(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& selectorBits,
      int32_t index,
      const std::optional<slang::SourceRange>& sourceRange,
      bool signExtendIndex = false);

    SNLBitNet* buildBitVectorEqualityBit(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& leftBits,
      const std::vector<SNLBitNet*>& rightBits,
      const std::optional<slang::SourceRange>& sourceRange);

    bool extractSameLHSFinalAssignment(
      const Statement& stmt,
      const Expression*& lhs,
      AssignAction& action) const;

    bool hasDynamicLHSSelection(const Expression& expr) const;

    bool extractAlwaysFFChain(const Statement& stmt, AlwaysFFChain& chain) const;

    // Lower independent guarded writes, including statically unrolled array writes.
    // Keep data and write enables separate so untouched bits retain their value
    // through a latch rather than a combinational feedback mux.
    bool lowerIndependentLatchWrites(
      SNLDesign* design,
      const Statement& stmt,
      const std::optional<slang::SourceRange>& sourceRange,
      std::string& failureReason,
      const std::unordered_set<SNLBitNet*>* retainedBits = nullptr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    bool extractAlwaysLatchPattern(
      const Statement& stmt,
      AlwaysLatchPattern& pattern) const;

    bool readsOwnLatch(const AlwaysLatchPattern& pattern) const;

    bool isConstantOneExpression(const Expression& expr) const;

    // AST-level detection of `lhs <= lhs + 1` / `lhs <= 1 + lhs` self-increment
    // assignments. The direct and guarded-direct sequential fast paths build
    // assignment bits without a precomputed incrementer, so these self-updates
    // must fall back to the generic sequential lowering path, which builds the
    // incrementer explicitly. Mirrors the positive (increment) case of
    // getSelfUpdateStepDeltaForAction() without requiring net resolution, which
    // is unavailable while the assignment tables are being collected.
    bool actionRhsIsSelfIncrement(
      const slang::ast::ValueSymbol& symbol,
      const AssignAction& action) const;

    int8_t getSelfUpdateStepDeltaForAction(
      SNLDesign* design,
      SNLNet* lhsNet,
      const AssignAction& action);

    bool needsIncrementerForAction(
      SNLDesign* design,
      SNLNet* lhsNet,
      const AssignAction& action);

    using ProceduralSchedulingPathState =
      std::unordered_map<const slang::ast::ValueSymbol*, uint8_t>;

    bool analyzeProceduralAssignmentScheduling(
      const Statement& stmt,
      ProceduralAssignmentSchedulingSummary& summary,
      ProceduralSchedulingPathState& pathState,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr,
      bool combinational = false) const;

    static void mergePendingWrites(
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& destination,
      const std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& source);

    bool analyzeCombinationalNonBlockingSafety(
      const Statement& stmt,
      std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& pendingNonBlocking,
      std::string& failureReason);

    bool collectDirectAssignments(
      const Statement& stmt,
      std::vector<std::pair<const Expression*, AssignAction>>& assignments,
      std::string* failureReason = nullptr) const;

    bool tryGetDirectSequentialAssignmentSymbol(
      const Expression& lhsExpr,
      const slang::ast::ValueSymbol*& symbol) const;

    bool collectDirectSequentialAssignmentTable(
      const Statement& stmt,
      DirectSequentialAssignmentTable& table,
      std::string* failureReason = nullptr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr) const;

    bool appendGuardedDirectSequentialAssignment(
      const Expression& lhsExpr,
      const AssignAction& action,
      const std::vector<GuardedSequentialCondition>& guards,
      GuardedDirectSequentialAssignmentTable& table,
      std::string* failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    bool collectGuardedDirectSequentialAssignments(
      const Statement& stmt,
      GuardedDirectSequentialAssignmentTable& table,
      std::vector<GuardedSequentialCondition>& guards,
      std::string* failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    bool collectGuardedDirectSequentialAssignmentTable(
      const Statement& stmt,
      GuardedDirectSequentialAssignmentTable& table,
      std::string* failureReason = nullptr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr) const;

    // Record a top-level branch statement under each integral named register it
    // assigns. A statement that writes several registers (e.g. a guarded block of
    // pipeline-register updates such as `if (s2_fire) begin s3_a <= ...; s3_b <=
    // ...; end`) is indexed once per distinct register, so each register's replay
    // sees exactly the statements that can drive it. Per-register replay
    // (applySequentialStatementForLhs) ignores assignments to other registers, so
    // re-walking a shared multi-register statement per register is correct and
    // keeps the cost bounded by statement size rather than the whole branch.
    // Returns false (caller treats as "not applicable") only when the statement
    // targets a non-keyable LHS, so those shapes fall back to the generic per-LHS
    // replay path.
    bool appendGuardedSequentialIndexEntry(
      const Statement& stmt,
      SequentialBranchStatementIndex& index,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    // Build a per-register statement index for one sequential conditional branch.
    // Lists/blocks are flattened; every other leaf statement (direct assignment,
    // guarded if/case) is treated as a single indexed unit and keyed under each
    // integral named register it drives. Returns false when any leaf cannot be
    // keyed to integral named registers.
    bool collectGuardedSequentialAssignmentIndex(
      const Statement& branch,
      SequentialBranchStatementIndex& index,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const;

    bool getSingleLHSFallbackPathAssignmentMax(
      const Statement& stmt,
      const Expression& trackedLhs,
      size_t& maxAssignments,
      std::string* failureReason = nullptr) const;

    bool isExhaustiveConstantCase(
      const slang::ast::CaseStatement& caseStmt) const;

    bool statementMayAssignTrackedSequentialLHS(
      const Statement& stmt,
      const Expression& trackedLhs,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
      SequentialStatementAssignmentCache* assignmentCache) const;

    bool applySequentialStatementForLhs(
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
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr,
      SequentialStatementAssignmentCache* assignmentCache = nullptr,
      PendingMuxSelection* pendingResult = nullptr);

    bool collectAssignedLHSExpressions(
      const Statement& stmt,
      std::vector<const Expression*>& lhsExpressions,
      std::string* failureReason = nullptr,
      bool trackAlwaysCombDynamicLHS = false,
      bool trackSequentialFallbackLHS = false,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr) const;

    bool resolveFixedUnpackedArraySelectionBits(
      SNLDesign* design,
      const Expression& expr,
      std::vector<SNLBitNet*>& bits);

    bool resolveAssignmentLHSBits(
      SNLDesign* design,
      const Expression& lhsExpr,
      std::vector<SNLBitNet*>& lhsBits,
      std::string* failureReason = nullptr,
      bool allowConcatenation = false);

    bool resolveAssignmentLHSBitsOrFormatFailure(
      SNLDesign* design,
      const Expression& lhsExpr,
      SNLNet* lhsNet,
      std::vector<SNLBitNet*>& lhsBits,
      std::string& failureReason,
      bool allowConcatenation = false);

    SNLNet* resolveAssignmentBaseNet(
      SNLDesign* design,
      const Expression& lhsExpr);

    SNLBitNet* resolveCombinationalConditionNet(
      SNLDesign* design,
      const Expression& conditionExpr,
      std::string* failureReason = nullptr);

    SNLBitNet* buildCaseItemMatchBit(
      SNLDesign* design,
      const Expression& caseExpr,
      const slang::ast::CaseStatement& caseStmt,
      const slang::ast::CaseStatement::ItemGroup& item,
      std::string& failureReason);

    bool resolveWildcardCaseItemPattern(
      const Expression& expr,
      size_t targetWidth,
      bool signExtend,
      std::vector<slang::logic_t>& bits) const;

    bool resolveUnknownLiteralBitsAsZero(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits,
      bool& usedUnknownFallback,
      UnknownLiteralKinds* unknownKinds = nullptr);

    bool buildCombinationalAssignBits(
      SNLDesign* design,
      const AssignAction& action,
      size_t targetWidth,
      std::vector<SNLBitNet*>& assignedBits,
      const std::vector<SNLBitNet*>* currentBits,
      std::string& failureReason);

    struct CombinationalSelectionStep {
      enum class Kind { Element, Range, Member };
      Kind kind;
      const slang::ast::ElementSelectExpression* element = nullptr;
      const slang::ast::RangeSelectExpression* range = nullptr;
      const slang::ast::MemberAccessExpression* member = nullptr;
      const Expression* expression = nullptr;
    };

    bool collectCombinationalSelectionStepsFromTrackedLhs(
      const Expression& assignedLHS,
      const Expression& trackedLhs,
      std::vector<CombinationalSelectionStep>& steps) const;

    std::optional<size_t> getElementSelectionWidth(
      const slang::ast::ElementSelectExpression& elementExpr,
      size_t valueBitWidth) const;

    bool isElementSelectionBitOffsetAddressable(
      const slang::ast::ElementSelectExpression& elementExpr) const;

    bool applyStaticCombinationalSelectionStepOffsets(
      const CombinationalSelectionStep& step,
      const std::vector<size_t>& inputOffsets,
      std::vector<size_t>& outputOffsets,
      bool ignoreInvalidWrites = false);

    bool tryApplyOutOfRangeConstantWrite(
      SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLHS,
      const AssignAction& action, const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits, std::string& failureReason, bool& handled);

    bool createIndexedVectorSelect(
      SNLDesign* design, const slang::ast::RangeSelectExpression& expression,
      const slang::ConstantRange& range, const std::vector<SNLBitNet*>& valueBits,
      size_t elementWidth, size_t sliceElements, std::vector<SNLBitNet*>& bits);

    bool buildPackedSelectionOffset(
      SNLDesign* design, const Expression& index, const slang::ConstantRange& range,
      size_t elementWidth, size_t sliceElements, bool indexedDown,
      std::vector<SNLBitNet*>& offset, bool& isSigned,
      const std::optional<slang::SourceRange>& source);

    bool tryApplyNestedPackedVectorUpdate(
      SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLhs,
      const AssignAction& action, std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason, bool& handled);

    bool tryApplyVectorUpdate(
      SNLDesign* design, const Expression& assignedLHS, const Expression& trackedLhs,
      const AssignAction& action, std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason, bool& handled);

    bool tryApplyCombinationalDynamicElementSubAssignmentForLhs(
      SNLDesign* design,
      const Expression& assignedLHS,
      const Expression& trackedLhs,
      const AssignAction& action,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled);

    bool tryApplyCombinationalElementSelectAssignmentForLhs(
      SNLDesign* design,
      const Expression& assignedLHS,
      const Expression& trackedLhs,
      const AssignAction& action,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled);

    bool tryApplyCombinationalRangeSelectAssignmentForLhs(
      SNLDesign* design,
      const Expression& assignedLHS,
      const Expression& trackedLhs,
      const AssignAction& action,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled);

    bool tryApplyCombinationalFixedSubAssignmentForLhs(
      SNLDesign* design,
      const Expression& assignedLHS,
      const Expression& trackedLhs,
      const AssignAction& action,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled);

    bool applyCombinationalConcatenationAssignment(
      SNLDesign* design,
      const AssignAction& action,
      const Expression& trackedLhs,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols,
      bool preserveAssignmentScheduling,
      std::string& failureReason);

    bool canUseReplayBitsAsAutomaticLocalLHS(
      bool wholeLHS,
      bool automaticLocal,
      bool hasReplayBits) const;

    bool applyCombinationalAssignmentToReplaySymbol(
      SNLDesign* design,
      const Expression& assignedLHS,
      const AssignAction& action,
      const std::unordered_set<const slang::ast::ValueSymbol*>& replaySymbols,
      std::string& failureReason,
      bool& handled);

    const std::vector<SNLBitNet*>& getActiveProceduralReplayValue(
      const Expression& trackedLhs,
      const std::vector<SNLBitNet*>& lhsBits) const;

    bool mergeProceduralReplayEnvs(
      SNLDesign* design,
      SNLBitNet* selectBit,
      const ProceduralReplayEnv& falseEnv,
      const ProceduralReplayEnv& trueEnv,
      ProceduralReplayEnv& mergedEnv,
      const std::optional<slang::SourceRange>& sourceRange,
      std::string& failureReason,
      const slang::ast::ValueSymbol* externallyMergedSymbol = nullptr,
      const std::vector<SNLBitNet*>* externallyMergedBits = nullptr,
      PendingReplayValues* pendingValues = nullptr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* nonWholeWrites = nullptr);

    SNLNet* createAnonymousNetForType(
      SNLDesign* design,
      const Type& type,
      const std::optional<slang::SourceRange>& sourceRange) const;

    bool assignBitsToNet(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& sourceBits,
      SNLNet* targetNet,
      const std::optional<slang::SourceRange>& sourceRange);

    bool materializeSubroutineArgumentNet(
      SNLDesign* design,
      const slang::ast::FormalArgumentSymbol& formalArg,
      const Expression& callArg,
      SNLNet*& argumentNet);

    bool tryApplyOutputActualBitsForLhs(
      SNLDesign* design,
      const Expression& actualLHS,
      const Expression& trackedLhs,
      const std::vector<SNLBitNet*>& assignedBits,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled);

    bool hasOnlyLocalSubroutineWrites(
      const slang::ast::SubroutineSymbol& subroutine,
      std::string& failureReason) const;

    bool tryApplyOutputFunctionCallForLhs(
      SNLDesign* design,
      const Statement& stmt,
      const Expression& lhsExpr,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::string& failureReason,
      bool& handled,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols = nullptr);

    bool applyCombinationalStatementForLhs(
      SNLDesign* design,
      const Statement& stmt,
      const Expression& lhsExpr,
      const std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      size_t& tempIndex,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr,
      CombinationalSubtreeSummaryCache* subtreeSummaryCache = nullptr,
      const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols = nullptr,
      bool preserveAssignmentScheduling = false,
      PendingMuxSelection* pendingResult = nullptr);

    bool hasOutputInstTermDriver(SNLBitNet* bit) const;

    std::vector<SNLBitNet*> makeCombinationalInitialBits(
      SNLDesign* design,
      const std::vector<SNLBitNet*>& lhsBits);

    bool hasDynamicSelectionInLHS(const Expression& expr) const;

    bool collectProceduralAssignmentOffsets(
      const Expression& assignedExpr,
      const Expression& lhsExpr,
      size_t lhsWidth,
      std::vector<size_t>& assignedOffsets);

    // The bits assigned on every path of a loop that ends on a signal: up to
    // the current statement, at the ends of the loop and at a `continue`.
    struct DefiniteLoopState {
      std::vector<bool> before;
      std::vector<bool> atExit;
      std::vector<bool> atContinue;
    };

    std::vector<bool> makeProceduralAssignedBitMask(
      SNLDesign* design,
      const Statement& stmt,
      const Expression& lhsExpr,
      const std::vector<SNLBitNet*>& lhsBits,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
      bool requireDefiniteAssignment = false,
      DefiniteLoopState* loopState = nullptr);

    bool checkCombinationalBlockCycles(
      SNLDesign* design,
      NLID::DesignObjectID firstInstanceID,
      std::string& failureReason) const;

    bool isPureProceduralValue(const Expression& expression);

    const std::unordered_set<const slang::ast::ValueSymbol*>& getReadValueSymbols();

    bool lowerCombinationalProceduralBlock(
      SNLDesign* design,
      const Statement& stmt,
      const std::optional<slang::SourceRange>& sourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr,
      bool allowNonBlockingAssignments = false);

    bool buildSequentialIncrementerBitsIfNeeded(
      SNLDesign* design,
      SNLNet* lhsNet,
      const std::vector<SNLBitNet*>& lhsBits,
      const std::string& baseName,
      const AssignAction& action,
      const std::optional<slang::SourceRange>& sourceRange,
      std::vector<SNLBitNet*>& incrementerBits);

    void restrictSequentialAssignmentBits(
      SNLDesign* design,
      const Statement& stmt,
      const Expression& lhsExpr,
      std::vector<SNLBitNet*>& lhsBits,
      std::vector<SNLBitNet*>& dataBits,
      std::vector<SNLBitNet*>* resetBits,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols);

    bool emitSequentialDataAssignment(
      SNLDesign* design,
      const Expression& lhsExpr,
      const std::vector<SNLBitNet*>& lhsBits,
      const std::vector<SNLBitNet*>& dataBits,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason);

    bool isSequentialBlockingTemporary(
      const Statement& statement, const slang::ast::ValueSymbol& symbol);

    bool readsEarlierSequentialBlockingWrite(
      const Statement& statement, const slang::ast::ValueSymbol& symbol);

    bool tryLowerZeroIterationSequentialLoops(const Statement& statement);

    DirectSequentialConditionalLowering lowerSequentialProceduralScheduling(
      SNLDesign* design,
      const Statement& stmt,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    void canonicalizeSequentialResetBits(
      SNLDesign* design, std::vector<SNLBitNet*>& bits);

    bool isLeadingAsyncCondition(
      const Statement& stmt,
      const Expression& asyncEventExpr,
      slang::ast::EdgeKind asyncEventEdge) const;

    // With `resetBitsByLevel`, the reset bits are what the block gives while the
    // asynchronous event is at its active level, whatever condition it tests.
    bool emitSequentialConditionalAssignment(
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
      std::string& failureReason,
      bool resetBitsByLevel = false);

    SNLBitNet* resolveGuardedSequentialConditionNet(
      SNLDesign* design,
      const GuardedSequentialCondition& guard,
      const std::string& condBaseName,
      const std::optional<slang::SourceRange>& fallbackSourceRange,
      GuardedSequentialConditionNetCache& conditionNetCache,
      std::string& failureReason);

    // A deliberately small eligibility proof: no immediate updates, calls,
    // partial targets, loops or control transfers. Scheduled writes cannot be
    // observed by subsequent expressions in this list.
    bool isSimpleScheduledStatement(const Statement& stmt) const;

    bool applyGuardedDirectSequentialAssignment(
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
      bool discardScheduledValue = false);

    DirectSequentialConditionalLowering lowerSequentialGuardedDirectAssignmentConditionalFastPath(
      SNLDesign* design,
      const slang::ast::ConditionalStatement& topCond,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    DirectSequentialConditionalLowering lowerSequentialDirectAssignmentConditionalFastPath(
      SNLDesign* design,
      const slang::ast::ConditionalStatement& topCond,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    DirectSequentialConditionalLowering lowerSequentialResetThenGuardedDirectAssignmentListFastPath(
      SNLDesign* design,
      const Statement& stmt,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    // Generalization of the direct fast path that also accepts guarded conditional
    // updates (e.g. "if (cond) reg <= next;") as long as each top-level branch
    // statement drives a single integral named register and the reset branch
    // resets every updated register. It builds a per-register statement index for
    // both branches once, then replays only the statement(s) that write each
    // register instead of replaying the whole branch per register. This turns the
    // large generated reset/update block (thousands of regs, e.g. TLFIFOFixer)
    // from O(regs * statements) into O(statements).
    DirectSequentialConditionalLowering lowerSequentialGuardedAssignmentConditionalFastPath(
      SNLDesign* design,
      const slang::ast::ConditionalStatement& topCond,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    bool lowerSequentialMultiAssignmentConditional(
      SNLDesign* design,
      const Statement& stmt,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const Expression* asyncResetEventExpr,
      const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    DirectSequentialConditionalLowering lowerSequentialGuardedDirectAssignmentListFastPath(
      SNLDesign* design,
      const Statement& stmt,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    bool lowerSequentialDirectMultiAssignment(
      SNLDesign* design,
      const Statement& stmt,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const std::optional<slang::SourceRange>& blockSourceRange,
      std::string& failureReason,
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols = nullptr);

    bool getConstantBit(const Expression& expr, bool& value) const;

    bool convertConstantToIntegerIfNeeded(
      const slang::ConstantValue*& constant,
      slang::ConstantValue& convertedConstant) const;

    void appendSignedConstantBits(
      SNLDesign* design,
      int64_t signedValue,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    bool resolveConstantExpressionBits(
      SNLDesign* design,
      const Expression& expr,
      size_t targetWidth,
      std::vector<SNLBitNet*>& bits);

    std::vector<SNLBitNet*> buildAssignBits(
      SNLDesign* design,
      const AssignAction& action,
      SNLNet* lhsNet,
      const std::vector<SNLBitNet*>& lhsBits,
      const std::vector<SNLBitNet*>* incrementerBits = nullptr,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt);

    struct ClockEventInfo {
      const Expression* expr {nullptr};
      slang::ast::EdgeKind edge {slang::ast::EdgeKind::PosEdge};
    };

    std::optional<bool> getControlConditionActiveLevel(
      const Expression& conditionExpr,
      const Expression& controlExpr) const;

    const Expression* getTopLevelSequentialCondition(const Statement* stmt) const;

    const Expression* getClockExpression(
      const TimingControl& timing,
      const Statement* stmt = nullptr);

    std::optional<ClockEventInfo> getSequentialClockEventInfo(
      const TimingControl& timing,
      const Statement* stmt = nullptr);

    bool isCombinationalAlwaysTimingControl(const TimingControl& timing) const;

    struct AsyncEventInfo {
      const Expression* expr {nullptr};
      std::optional<slang::ast::EdgeKind> edge;
      bool multiple {false};
    };

    // A block with a clock and two more edges in its event control, as a
    // register with a reset and a set has:
    //   always_ff @(posedge ck or posedge rst or posedge set)
    //     if (rst) q <= 0; else if (set) q <= 1; else q <= a;
    // The block runs at each of the three edges and at no other moment (IEEE
    // 1800-2017, 9.4.2): the register changes at an edge and keeps its value
    // otherwise (ACL2 books, S. Swords, `centaur/sv/vl/vl-svstmt.lisp`, "The
    // Verilog flop problem"; Schuiki, Kurth, Grosser and Benini, "LLHD", PLDI
    // 2020, section 2.5.3). So the set does not act when the reset ends while
    // the set is active: the next edge of the set or of the clock is what
    // gives its value. `first` and `second` are the conditions of the two
    // branches, 1 when active, and each target has the constant of each
    // branch that assigns it.
    struct SetAndReset {
      struct Target {
        std::vector<SNLBitNet*> bits;
        std::optional<std::vector<bool>> atFirst;
        std::optional<std::vector<bool>> atSecond;
      };
      SNLBitNet* first {nullptr};
      SNLBitNet* second {nullptr};
      std::vector<Target> targets;
    };
    std::optional<SetAndReset> getSetAndReset(
      SNLDesign* design,
      const TimingControl& timing,
      const Expression& clockExpr,
      slang::ast::EdgeKind clockEdge,
      const Statement* stmt);
    // After the block is built as one on the clock alone: what the two other
    // edges do to its registers.
    void applySetAndReset(
      SNLDesign* design,
      const SetAndReset& control,
      SNLBitNet* clkNet,
      slang::ast::EdgeKind clockEdge,
      const std::optional<slang::SourceRange>& sourceRange);

    AsyncEventInfo getSingleAsyncEventExpression(
      const TimingControl& timing,
      const Expression& clockExpr,
      slang::ast::EdgeKind clockEdge) const;

    bool isActiveLowResetConditionForSignal(
      const Expression& resetConditionExpr,
      const Expression& resetSignalExpr) const;

    bool isActiveHighResetConditionForSignal(
      const Expression& resetConditionExpr,
      const Expression& resetSignalExpr) const;

    const Expression* getActiveLowControlSignal(const Expression& conditionExpr) const;

    void createDFFInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDLatchInstance(
      SNLDesign* design,
      SNLNet* enableNet,
      SNLNet* dNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFNInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFRNInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* resetNNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFRInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* resetNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFSInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* setNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFEInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* enableNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFREInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* enableNet,
      SNLNet* resetNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    void createDFFSEInstance(
      SNLDesign* design,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* enableNet,
      SNLNet* setNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      const Symbol* astSymbol = nullptr);

    bool createVectorSequentialInstance(
      SNLDesign* design,
      SNLDesign* model,
      SNLNet* clockOrEnableNet,
      const char* clockOrEnableTermName,
      const std::vector<SNLBitNet*>& dataBits,
      const std::vector<SNLBitNet*>& outputBits,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      SNLNet* extraControl0 = nullptr,
      const char* extraControl0TermName = nullptr,
      SNLNet* extraControl1 = nullptr,
      const char* extraControl1TermName = nullptr,
      const Symbol* astSymbol = nullptr);

    void createScalarSequentialInstance(
      SNLDesign* design,
      SNLDesign* model,
      SNLNet* clkNet,
      SNLNet* dNet,
      SNLNet* qNet,
      const std::optional<slang::SourceRange>& sourceRange = std::nullopt,
      SNLNet* extraControl0 = nullptr,
      const char* extraControl0TermName = nullptr,
      SNLNet* extraControl1 = nullptr,
      const char* extraControl1TermName = nullptr,
      const Symbol* astSymbol = nullptr);

    // The assertion statements of a procedural block, in the order of the
    // block, each with the statements around it: their conditions decide
    // whether it is reached. With `functions`, an immediate assertion of a
    // function comes once for each statement of the block that calls the
    // function: `caller`, with the expressions of that statement in `roots`.
    struct AssertionSiteVisitor {
      struct Site {
        const slang::ast::ImmediateAssertionStatement* immediate {nullptr};
        const slang::ast::ConcurrentAssertionStatement* concurrent {nullptr};
        const Statement* caller {nullptr};
        std::vector<const Expression*> roots;
        std::vector<const Statement*> around;
        // The statement of a checker instance, for the assertions that the
        // checker holds outside its own procedures.
        const Statement* instance {nullptr};
      };
      // The expressions that a statement holds itself.
      struct Roots {
        std::vector<const Expression*> found;
        template<typename T> void visit(const T& node) {
          if constexpr (std::is_base_of_v<Expression, T>) found.push_back(&node);
        }
      };
      std::vector<Site> sites;
      // The statements of the checker instances of the block.
      std::vector<Site> instances;
      std::vector<const Statement*> around;
      bool functions {false};
      template<typename T> void visit(const T& stmt) {
        if constexpr (std::is_same_v<T, Statement>) stmt.visit(*this);
        else {
          if constexpr (std::is_same_v<T, slang::ast::ProceduralCheckerStatement>)
            instances.push_back({nullptr, nullptr, nullptr, {}, around, &stmt});
          if constexpr (std::is_same_v<T, slang::ast::ImmediateAssertionStatement>)
            sites.push_back({&stmt, nullptr, nullptr, {}, around});
          if constexpr (std::is_same_v<T, slang::ast::ConcurrentAssertionStatement>)
            sites.push_back({nullptr, &stmt, nullptr, {}, around});
          else if constexpr (requires(Roots& roots) { stmt.visitExprs(roots); }) {
            if (functions) called(stmt);
          }
          if constexpr (requires { stmt.visitStmts(*this); }) {
            around.push_back(&stmt);
            stmt.visitStmts(*this);
            around.pop_back();
          }
        }
      }
      // The immediate assertions of the functions that `stmt` calls, and of
      // those that they call, in the order of their statements.
      template<typename T> void called(const T& stmt) {
        Roots roots;
        stmt.visitExprs(roots);
        std::vector<const slang::ast::ImmediateAssertionStatement*> held;
        std::unordered_set<const slang::ast::SubroutineSymbol*> seen;
        std::function<void(const slang::ast::CallExpression&)> follow =
          [&](const slang::ast::CallExpression& call) {
            if (call.isSystemCall() || call.subroutine.index() != 0) return;
            const auto* callee = std::get<0>(call.subroutine);
            if (!seen.insert(callee).second) return;
            callee->getBody().visit(slang::ast::makeVisitor(
              [&](auto& visitor, const slang::ast::ImmediateAssertionStatement& inner) {
                held.push_back(&inner);
                visitor.visitDefault(inner);
              },
              [&](auto& visitor, const slang::ast::CallExpression& inner) {
                follow(inner);
                visitor.visitDefault(inner);
              }));
          };
        for (const auto* root : roots.found)
          root->visit(slang::ast::makeVisitor(
            [&](auto& visitor, const slang::ast::CallExpression& call) {
              follow(call);
              visitor.visitDefault(call);
            }));
        for (const auto* inner : held)
          sites.push_back({inner, nullptr, &stmt, roots.found, around});
      }
    };

    // Visit bound references without translating any property operators. Symbol
    // sets are membership-only; emitted bindings follow the AST visitation order.
    struct FormalSourceVisitor {
      std::function<void(const Expression&)> reference;
      std::function<void(const Symbol&)> declaration;
      std::function<void(const std::string&)> unsupported;
      // Asked for an element or a member of an unpacked value, before its
      // parts are visited: true when its bits were bound as a whole.
      std::function<bool(const Expression&)> operand;
      std::unordered_set<const slang::ast::AssertionInstanceExpression*> expanded;
      std::unordered_set<const slang::ast::SubroutineSymbol*> called;
      // Set while the statements of a called function are visited.
      bool inFunction = false;
      // The global clocking seen from the assertion, if any.
      const slang::ast::ClockingBlockSymbol* globalClocking = nullptr;
      // Visits the event of a clocking block that the assertion names, and
      // keeps its declaration.
      void clocking(const slang::ast::ClockingBlockSymbol& block) {
        if (!clockings.insert(&block).second) return;
        declaration(block);
        block.getEvent().visit(*this);
      }
      std::unordered_set<const slang::ast::ClockingBlockSymbol*> clockings;
      // How the value that is visited is read: sampled, as the signal of an
      // event, at the moment of that event, or at any time.
      enum class Reading { Sampled, Event, AtEvent, AnyTime };
      Reading reading = Reading::Sampled;
      slang::ast::EdgeKind edge = slang::ast::EdgeKind::None;
      // What a `const'` reads: the values of the block around the assertion.
      Reading ofTheBlock = Reading::Sampled;
      template<typename T> void visitAs(Reading as, const T& node) {
        const auto saved = std::exchange(reading, as);
        node.visit(*this);
        reading = saved;
      }
      template<typename T> void visit(const T& node) {
        if constexpr (std::is_same_v<T, Expression> || std::is_same_v<T, Statement> ||
            std::is_same_v<T, TimingControl> || std::is_same_v<T, slang::ast::AssertionExpr>) {
          node.visit(*this);
        } else {
          if constexpr (std::is_same_v<T, slang::ast::NamedValueExpression> ||
              std::is_same_v<T, slang::ast::HierarchicalValueExpression>) {
            reference(node);
            return;
          }
          if constexpr (std::is_same_v<T, slang::ast::AssertionInstanceExpression>) {
            declaration(node.symbol);
            if (!expanded.insert(&node).second || node.isRecursiveProperty) return;
            // Actuals can include values that slang folds out of the bound body.
            for (const auto& [formal, actual] : node.arguments) {
              (void)formal;
              std::visit([&](auto* argument) { if (argument) argument->visit(*this); }, actual);
            }
          }
          if constexpr (std::is_same_v<T, slang::ast::ElementSelectExpression> ||
              std::is_same_v<T, slang::ast::RangeSelectExpression> ||
              std::is_same_v<T, slang::ast::MemberAccessExpression>) {
            // Inside a function the index can be one of its variables, which
            // has no net: the select is left to the reader of the property.
            if (operand && !inFunction && !node.value().type->isIntegral() &&
                operand(node)) return;
          }
          if constexpr (std::is_base_of_v<TimingControl, T>) {
            if (losesCondition(node))
              unsupported("an `iff` beside an argument that stands for a whole event");
          }
          // IEEE 1800-2017, 9.4.2.3, 16.12 and 16.14.6.1: conditions that are
          // read at their current value.
          if constexpr (std::is_same_v<T, slang::ast::SignalEventControl>) {
            const auto saved = std::exchange(edge, node.edge);
            visitAs(Reading::Event, node.expr);
            if (node.iffCondition) visitAs(Reading::AtEvent, *node.iffCondition);
            edge = saved;
            return;
          }
          if constexpr (std::is_same_v<T, slang::ast::DisableIffAssertionExpr>) {
            visitAs(Reading::AnyTime, node.condition);
            node.expr.visit(*this);
            return;
          }
          if constexpr (std::is_same_v<T, slang::ast::AbortAssertionExpr>) {
            visitAs(node.isSync ? Reading::Sampled : Reading::AnyTime, node.condition);
            node.expr.visit(*this);
            return;
          }
          if constexpr (std::is_same_v<T, slang::ast::ConversionExpression>) {
            if (node.isConstCast) {
              visitAs(ofTheBlock, node.operand());
              return;
            }
          }
          // The start value of a variable declared in a called function.
          if constexpr (std::is_same_v<T, slang::ast::VariableDeclStatement>) {
            if (const auto* initializer = node.symbol.getInitializer()) initializer->visit(*this);
          }
          if constexpr (std::is_same_v<T, slang::ast::ForLoopStatement>) {
            for (const auto* variable : node.loopVars)
              if (const auto* initializer = variable->getInitializer()) initializer->visit(*this);
          }
          if constexpr (std::is_same_v<T, slang::ast::ArbitrarySymbolExpression>) {
            // A clocking block used as a clocking event stands for its event.
            if (node.symbol->kind == SymbolKind::ClockingBlock) {
              clocking(node.symbol->template as<slang::ast::ClockingBlockSymbol>());
              return;
            }
          }
          if constexpr (std::is_same_v<T, slang::ast::CallExpression>) {
            // $global_clock and the sampled value functions of the global
            // clock read the event of the global clocking.
            if (node.isSystemCall() && globalClocking &&
                (node.getSubroutineName() == "$global_clock" ||
                 node.getSubroutineName().ends_with("_gclk"))) {
              clocking(*globalClocking);
            }
            // A called function is kept as text, and the signals its
            // statements read are bound like those of the assertion.
            if (!node.isSystemCall() && node.subroutine.index() == 0) {
              const auto* callee = std::get<0>(node.subroutine);
              declaration(*callee);
              if (called.insert(callee).second) {
                const bool outer = inFunction;
                inFunction = true;
                callee->getBody().visit(*this);
                inFunction = outer;
              }
            }
          }
          if constexpr (requires { node.visitExprs(*this); }) node.visitExprs(*this);
          if constexpr (requires { node.visitStmts(*this); }) node.visitStmts(*this);
        }
      }
    };

    void createFormalProperties(SNLDesign* design, const InstanceBodySymbol& body);

    // The declarations of the unpacked values that are read by their path
    // anywhere in the design, the same for all instances of a module.
    const std::unordered_set<const slang::syntax::SyntaxNode*>& getUnpackedValuesReadByPath();
    std::optional<std::unordered_set<const slang::syntax::SyntaxNode*>> unpackedValuesReadByPath_ {};

    // Gives an inferred memory that an assertion reads as a whole its flat
    // net, which finalizeInferredMemories() connects to every element.
    void createInferredMemoryNet(SNLDesign* design, const slang::ast::ValueSymbol& symbol);

    // The bits of a signal that an assertion of `design` reads. A signal of an
    // instance below comes up through one output port per level, and a signal
    // of a module above comes down through one input port per level. `byPath`
    // tells a signal named with its path from one named alone.
    // With `write`, a signal of an instance below is driven from `design`
    // instead: it goes down through one input port per level.
    std::vector<SNLBitNet*> getFormalReferenceBits(
      SNLDesign* design,
      const InstanceBodySymbol& body,
      const slang::ast::ValueSymbol& value,
      bool byPath,
      bool write = false);
    std::map<std::pair<SNLDesign*, std::vector<SNLBitNet*>>, std::vector<SNLBitTerm*>>
      formalReferencePorts_;
    std::map<std::pair<SNLDesign*, std::vector<SNLBitNet*>>, std::vector<SNLBitTerm*>>
      designWritePorts_;
    // A path in the code of a module to a signal of an instance below it
    // names that signal (IEEE 1800-2017, 23.6), not one of the module with
    // the same name. The module gets a net of its own for it, which is
    // joined to the signal once the instances of the module are built.
    struct DesignReference {
      SNLDesign* design {nullptr};
      const slang::ast::ValueSymbol* value {nullptr};
      SNLNet* net {nullptr};
      std::optional<slang::SourceRange> range;
    };
    std::vector<DesignReference> designReferences_;
    SNLNet* createDesignReference(
      SNLDesign* design,
      const slang::ast::HierarchicalValueExpression& value,
      const std::optional<slang::SourceRange>& range);
    SNLNet* createDesignReference(
      SNLDesign* design,
      const slang::ast::ValueSymbol& symbol,
      const std::optional<slang::SourceRange>& range);
    // Makes a net in this module for each signal of another module that
    // `expr` reads, as for a path that the design reads (IEEE 1800-2017,
    // 23.6). False when one of them cannot be reached.
    bool createDesignReferences(
      SNLDesign* design,
      const InstanceBodySymbol& body,
      const Expression& expr,
      const std::optional<slang::SourceRange>& range);
    void connectDesignReferences(SNLDesign* design, const InstanceBodySymbol& body);
    // The connection of an output port that is a variable is a continuous
    // assignment from the port to the signal outside (IEEE 1800-2017, 23.3.3
    // and 23.3.3.2): what is inside the instance reads the variable, and not
    // another driver of that signal. Where the signal outside has another
    // driver, the port drives it through an assignment of its own.
    void separateVariableOutputPorts(SNLDesign* design);
    // The ports that join the signals of an interface to the nets of the
    // module that holds its instance.
    std::map<std::pair<SNLDesign*, std::vector<SNLBitNet*>>, std::vector<SNLBitTerm*>>
      interfaceSignalPorts_;
    // The body that each design was built from.
    std::unordered_map<const SNLDesign*, const InstanceBodySymbol*> builtFrom_;
    // The ports of a module for the signals of an interface port without a
    // modport.
    std::map<SNLDesign*, std::vector<std::pair<const slang::ast::ValueSymbol*, SNLTerm*>>>
      openInterfaceTerms_;

    // A signal of a module above, or of an instance of it: the input port that
    // brings it down is connected once the modules above are built.
    struct UpperFormalReference {
      SNLDesign* design {nullptr};
      const InstanceBodySymbol* above {nullptr};
      size_t levels {0};
      const slang::ast::ValueSymbol* value {nullptr};
      std::vector<SNLBitTerm*> ports {};
      std::vector<SNLBitNet*> bits {};
      std::optional<slang::SourceRange> range {};
    };
    std::vector<UpperFormalReference> upperFormalReferences_;

    std::vector<SNLBitNet*> createUpperFormalReference(
      SNLDesign* design,
      const InstanceBodySymbol* above,
      size_t levels,
      const slang::ast::ValueSymbol& value);

    void connectUpperFormalReferences();

    bool evaluateSelfContainedInitialBlock(
      const slang::ast::ProceduralBlockSymbol& block,
      const InstanceBodySymbol& body,
      const std::unordered_set<const slang::ast::ValueSymbol*>& assigned) const;

    void createSequentialLogic(SNLDesign* design, const InstanceBodySymbol& body);

    void createContinuousAssigns(SNLDesign* design, const InstanceBodySymbol& body);

    void connectTermsToNets(SNLDesign* design);

    void createInstance(SNLDesign* design, const InstanceSymbol& instance);

    // Gives each element of an array of checker instances its part of the
    // connections, as an element of an array of module instances has it (IEEE
    // 1800-2017, 23.3.3.5 and 28.3.6). That this holds for checkers is a
    // reading of 17.3, which connects them like modules and refers to 23.3.2.
    // Runs before the parser reads the bodies of the checkers, where the
    // arguments take the place of the formals (F.4.2.1).
    void connectCheckerArrays();
    void connectCheckerArrayElement(const slang::ast::CheckerInstanceSymbol& checker);
    // The first bit, in the signal connected to it, of an output of an element
    // of an array of checker instances.
    std::unordered_map<const Symbol*, size_t> checkerOutputOffsets_ {};

    void createInstanceArray(
      SNLDesign* design,
      const slang::ast::InstanceArraySymbol& instanceArray);

    void createInstances(SNLDesign* design, const InstanceBodySymbol& body);

    // Unwrap the self-determined port expression carried by an unknown
    // instantiation (slang wraps plain port actuals in a SimpleAssertionExpr).
    static const Expression* getUninstantiatedPortExpr(
      const slang::ast::AssertionExpr* ae);

    // Materialize (or reuse) an AutoBlackBox model for an unresolved module and
    // instantiate it. Port terms are inferred from the instantiation: names come
    // from named connections, widths from the connected expression, and the
    // direction defaults to InOut since it cannot be known from the actual.
    void createUnknownModuleBlackbox(
      SNLDesign* design,
      const slang::ast::UninstantiatedDefSymbol& uninst);

    void connectInstance(SNLInstance* inst, const InstanceSymbol& instance);

  private:
    NLLibrary* library_ {nullptr};
    NajaProgressReporter* progress_ = nullptr;
    SNLSVConstructor::ConstructOptions options_ {};
    std::unordered_map<SNLDesign*, SNLScalarNet*> const0Nets_ {};
    std::unordered_map<SNLDesign*, SNLScalarNet*> const1Nets_ {};
    std::unordered_map<SNLDesign*, SNLScalarNet*> constXNets_ {};
    std::unordered_map<SNLDesign*, SNLScalarNet*> constZNets_ {};
    std::vector<InferredMemory> inferredMemories_ {};
    std::unordered_map<const slang::ast::ValueSymbol*, size_t> inferredMemoryByStateSymbol_ {};
    std::unordered_map<const slang::ast::ProceduralBlockSymbol*, size_t>
      inferredMemoryCombBlocks_ {};
    std::unordered_map<const slang::ast::ProceduralBlockSymbol*, std::vector<size_t>>
      inferredMemorySequentialBlocks_ {};
    std::unordered_set<const slang::ast::ValueSymbol*> warnedUninferredMemorySymbols_ {};
    std::unordered_set<const slang::ast::ProceduralBlockSymbol*> handledInitialBlocks_ {};
    // The assertions whose action blocks createActionRegisters() has built.
    std::unordered_set<const slang::ast::Statement*> actionRegisters_ {};
    // Whether the design calls an assertion control task, once looked for.
    std::optional<bool> controlsAssertions_ {};
    // The answers of resolveEventControl(), and the statements it builds.
    std::unordered_map<const slang::ast::TimedStatement*, const slang::ast::TimedStatement*>
      resolvedEventControls_ {};
    std::unordered_map<const slang::ast::TimedStatement*, const slang::ast::ClockingBlockSymbol*>
      waitedClockingBlocks_ {};
    // The reads that followEventControl() knows the value of.
    std::unordered_map<const Expression*, int64_t> eventControlReads_ {};
    // The signal of the second event of a checker block that the block reads
    // where no test gives its level: the block is built at both levels of it.
    const slang::ast::Symbol* levelReadOfChecker_ {nullptr};
    // The clock of the block in work, for the sampled value functions that
    // its statements call, and whether its falling edge is meant. Null
    // outside a block on one edge of a clock.
    SNLBitNet* sampledValueClock_ {nullptr};
    // Whether a block with an event control is being built: the clock of its
    // sampled value functions is its own or none (16.9.3 and 16.14.6).
    bool inClockedBlock_ {false};
    bool sampledValueClockFalls_ {false};
    // The block of a checker in work that can read the end point of a
    // sequence, or null; and each such read with the net that stands for
    // its value, for createFormalProperties().
    struct EndPointRead {
      SNLDesign* design {nullptr};
      const slang::ast::ProceduralBlockSymbol* block {nullptr};
      const slang::ast::CallExpression* call {nullptr};
      const slang::ast::Symbol* sequence {nullptr};
      SNLBitNet* net {nullptr};
    };
    const slang::ast::ProceduralBlockSymbol* endPointBlock_ {nullptr};
    std::vector<EndPointRead> endPointReads_ {};
    // The answers of noteInferredDisable().
    mutable std::unordered_map<const Expression*, const slang::ast::CheckerInstanceBodySymbol*>
      inferredDisableReaders_ {};
    mutable std::unordered_set<const slang::ast::CheckerInstanceBodySymbol*>
      inferredDisableNoted_ {};
    // What each module has of clocking blocks: the signals that the design
    // reads through one, before and after they have their registers, and the
    // registers of each block that waits for one, with the variables that it
    // assigns with `=`. A block of a checker reads sampled values.
    struct ClockingBlockSample {
      const slang::ast::ClockVarSymbol* value = nullptr;
      const SNLBitNet* clock = nullptr;
      std::vector<SNLBitNet*> data {};
      std::vector<SNLBitNet*> held {};
    };
    struct ClockingBlockWait {
      const slang::ast::ClockingBlockSymbol* clocking = nullptr;
      std::optional<slang::SourceRange> sourceRange {};
      std::vector<SNLInstance*> registers {};
      std::unordered_set<const slang::ast::ValueSymbol*> assignedAtOnce {};
      bool checker = false;
    };
    struct ClockingBlocks {
      std::vector<const slang::ast::ClockVarSymbol*> values {};
      std::vector<ClockingBlockSample> sampled {};
      std::vector<ClockingBlockWait> waits {};
    };
    std::unordered_map<SNLDesign*, ClockingBlocks> clockingBlocks_ {};
    // The same for all modules, for checkClockingBlocks(), with the conditions
    // of the clocking events and the variables of the checkers.
    std::vector<ClockingBlockSample> clockingSamples_ {};
    std::unordered_set<const SNLInstance*> waitingRegisters_ {};
    std::unordered_set<const SNLBitNet*> clockingConditions_ {};
    // With assertions: the modules, and the blocks that wait for a clocking
    // block, for checkClockingBlocks().
    struct WaitingBlock {
      std::vector<SNLInstance*> registers {};
      std::optional<slang::SourceRange> sourceRange {};
      std::unordered_set<const SNLBitNet*> assignedAtOnce {};
    };
    std::vector<std::pair<SNLDesign*, const InstanceBodySymbol*>> moduleBodies_ {};
    std::vector<WaitingBlock> waitingBlocks_ {};
    std::unordered_set<const SNLBitNet*> checkerNets_ {};
    // The registers of the checker blocks whose event has a condition.
    std::unordered_set<const SNLInstance*> conditionedRegisters_ {};
    // The registers of each block with a condition in its event list.
    std::vector<std::pair<std::vector<SNLInstance*>, std::optional<slang::SourceRange>>>
      conditionalLists_ {};
    // The events of an assertion, and what it reads at their moment and at any
    // time. An immediate assertion without a clock runs at each change.
    struct CurrentReads {
      std::vector<std::pair<const SNLBitNet*, slang::ast::EdgeKind>> events {};
      std::unordered_set<const SNLBitNet*> atEvent {};
      std::unordered_set<const SNLBitNet*> anyTime {};
      bool atEachChange = false;
    };
    std::unordered_map<const SNLInstance*, CurrentReads> currentReads_ {};
    std::vector<SNLInstance*>* createdRegisters_ = nullptr;
    mutable slang::BumpAllocator resolvedEventControlNodes_ {};
    // The answers of getBlockBody() and writesOutside(), and why a call could
    // not run in place.
    mutable std::unordered_map<const slang::ast::ProceduralBlockSymbol*, const Statement*> blockBodies_ {};
    mutable std::unordered_map<const slang::ast::SubroutineSymbol*, bool> writesOutside_ {};
    mutable std::unordered_map<const slang::ast::SubroutineSymbol*, bool> returnsAtOnce_ {};
    mutable std::unordered_map<const slang::ast::CallExpression*, const char*> callsNotRun_ {};
    // The immediate assertions of initial blocks that are not decided at load
    // time: with preserveAssertions they are captured as formal properties.
    std::unordered_set<const Statement*> runtimeInitialAssertions_ {};
    std::unordered_map<const slang::ast::CallExpression*, ReadMemoryImage> readMemoryImages_ {};
    std::optional<std::unordered_set<const slang::ast::ValueSymbol*>> readValueSymbols_ {};
    std::unordered_map<SNLBitNet*, DFFInitBit> dffInitDigitByOutputBit_ {};
    std::unordered_set<const slang::ast::NetSymbol*> loweredNetInitializers_ {};
    std::unordered_set<const slang::ast::VariableSymbol*> loweredVariableInitializers_ {};
    const std::unordered_set<const slang::ast::ValueSymbol*>*
      suppressedSequentialFallbackBaseTrackingSymbols_ {nullptr};
    std::vector<ActiveInferredMemoryLocalContext> activeInferredMemoryLocalContexts_ {};
    InferredMemory* activeInferredMemoryLowering_ {nullptr};
    const Expression* activeProceduralReplayLHS_ {nullptr};
    const std::vector<SNLBitNet*>* activeProceduralReplayBits_ {nullptr};
    ProceduralReplayEnv* activeProceduralReplayEnv_ {nullptr};
    bool* activeClippedCombinationalWrite_ {nullptr};
    mutable std::vector<std::pair<const Symbol*, int64_t>> activeForLoopConstants_ {};
    mutable std::vector<std::pair<std::string, int64_t>> activeForLoopNameConstants_ {};
    mutable std::vector<bool> activeForLoopBreaks_ {};
    mutable std::unordered_map<const Statement*, LoopBodyEffects> loopBodyEffects_ {};
    std::unordered_map<SNLBitNet*, SNLBitNet*> functionArgumentValues_ {};
    mutable std::vector<std::unordered_map<const Symbol*, SNLNet*>> activeFunctionArgumentNets_ {};
    mutable std::vector<const slang::ast::SubroutineSymbol*> activeInlinedCallSubroutines_ {};
    const Symbol* activeSequentialASTSymbol_ {nullptr};
    std::vector<std::unordered_map<const slang::ast::ValueSymbol*, SNLNet*>>
      activeFunctionLocalNets_ {};
    std::vector<std::string> activeFunctionLocalSuffixes_ {};
    size_t activeFunctionCallSerial_ {0};
    std::unordered_map<SNLDesign*, std::unordered_map<SNLNet*, const Symbol*>> inlinedCallNets_ {};
    std::unordered_map<
      const slang::ast::ValueSymbol*,
      std::unordered_map<SNLDesign*, SNLNet*>>
      loweredValueSymbolNets_ {};
    // The signals whose flat name another one of their module has already, as
    // `u[1].r` and `u_1.r`, with the name that each has instead, and those
    // names that do not tell one signal.
    std::unordered_map<const Symbol*, std::string> ownSymbolNames_ {};
    std::set<std::pair<const SNLDesign*, std::string>> sharedSymbolNames_ {};
    std::unordered_map<
      DynamicElementSelectCacheKey,
      std::vector<SNLBitNet*>,
      DynamicElementSelectCacheKeyHash>
      dynamicElementSelectCache_ {};
    std::unordered_map<BitVectorExpressionCacheKey, std::vector<SNLBitNet*>,
                       BitVectorExpressionCacheKeyHash> bitVectorExpressionCache_ {};
    std::unordered_map<GateOutputCacheKey, SNLNet*, GateOutputCacheKeyHash>
      gateOutputCache_ {};
    std::unordered_map<SNLBitNet*, EqualitySelectorInfo> equalitySelectorsByNet_ {};
    std::vector<SNLInstance*> anonymousAssignAliasCandidates_ {};
    std::unique_ptr<SNLHDLPrimitives> primitives_;
    std::set<const slang::syntax::SyntaxTree*> primitiveTrees_;
    std::unique_ptr<slang::analysis::AnalysisManager> driverAnalysis_;
    std::unordered_set<const Symbol*> loweredCombinationalBlocks_;
    std::unique_ptr<slang::driver::Driver> driver_;
    std::unique_ptr<slang::ast::Compilation> compilation_;
    std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> syntaxTrees_;
    std::unique_ptr<SNLSVLiveASTLink> liveASTLink_;
    std::unordered_map<const InstanceBodySymbol*, SNLDesign*> bodyToDesign_;
    // AutoBlackBox models materialized for unresolved (unknown) module
    // instantiations, keyed by the unknown definition name so repeated
    // instantiations share a single model.
    std::unordered_map<std::string, SNLDesign*> unknownBlackboxes_;
    std::unordered_map<const slang::ast::DefinitionSymbol*, std::vector<const InstanceBodySymbol*>>
      representativeBodiesByDefinition_;
    std::unordered_map<const slang::ast::DefinitionSymbol*, const InstanceBodySymbol*> defaultParameterBodies_;
    std::ofstream diagnosticsReportStream_;
    std::unordered_set<std::string> reportSections_;
    std::unordered_map<std::string, size_t> slangSeverityCounts_;
    size_t slangDiagnosticCount_ {0};
    size_t elaborationWarningCount_ {0};
    size_t unsupportedWarningCount_ {0};
    size_t unsupportedErrorCount_ {0};
    std::unordered_set<std::string> elaborationWarningCodes_;
    std::unordered_set<std::string> unsupportedWarningCodes_;
    std::unordered_set<std::string> unsupportedErrorCodes_;
    bool warningPolicyNoticeEmitted_ {false};
    bool diagnosticsReportFinalized_ {false};
    std::vector<std::string> warnings_;
    std::unordered_set<std::string> emittedWarnings_;
    std::unordered_set<std::string> loggedWarningCodes_;
    std::vector<const slang::ast::CallExpression*> activeCallSites_;
    DiagnosticContext diagnosticContext_ {};
    mutable std::vector<FunctionFailure> functionFailures_;
    std::vector<std::string> unsupportedElements_;
    std::vector<SNLSVUnsupportedElement> unsupportedElementDetails_;
    std::vector<std::string> unsupportedWarnings_;
    std::unordered_set<std::string> emittedUnsupportedWarnings_;
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    mutable SVPerfReport svPerfReport_ {};
#endif
};

}  // namespace naja::NL::svconstructor

#endif
