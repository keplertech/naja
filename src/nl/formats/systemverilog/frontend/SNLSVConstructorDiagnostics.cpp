// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
std::chrono::milliseconds SNLSVConstructorImpl::getSVPerfSnapshotInterval() const {
  const char* intervalEnv = std::getenv("NAJA_SV_CONSTRUCTOR_REPORT_INTERVAL_MS");
  if (!intervalEnv || !*intervalEnv) {
    return std::chrono::milliseconds(5000);
  }

  char* end = nullptr;
  const auto parsed = std::strtoll(intervalEnv, &end, 10);
  if (end == intervalEnv || *end != '\0' || parsed < 0) {
    return std::chrono::milliseconds(5000);
  }
  return std::chrono::milliseconds(parsed);
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::initializeSVPerfReport(const SNLSVConstructor::Paths& paths) {
  svPerfReport_ = SVPerfReport {};

  std::string reportPath = "sv_constructor_perf.log";
  const char* reportEnv = std::getenv("NAJA_SV_CONSTRUCTOR_REPORT");
  if (reportEnv) {
    std::string overridePath(reportEnv);
    if (!overridePath.empty() && overridePath != "1") {
      reportPath = std::move(overridePath);
    }
  }

  svPerfReport_.enabled = true;
  svPerfReport_.reportPath = reportPath;
  svPerfReport_.constructStart = std::chrono::steady_clock::now();
  svPerfReport_.snapshotInterval = getSVPerfSnapshotInterval();
  svPerfReport_.inputPathCount = paths.size();
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::warnSVPerfReportWriteFailure(const std::string& details) const {
  if (svPerfReport_.writeWarningEmitted) {
    return;
  }
  svPerfReport_.writeWarningEmitted = true;
  NAJA_LOG_WARN("Unable to write SV constructor performance report: {}", details);
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::refreshSVPerfReportSnapshotCounters(
  std::chrono::steady_clock::time_point steadyNow) const {
  svPerfReport_.constructDuration = steadyNow - svPerfReport_.constructStart;
  svPerfReport_.warningCount = warnings_.size();
  svPerfReport_.unsupportedCount = unsupportedElements_.size();
  svPerfReport_.unsupportedWarningCount = unsupportedWarnings_.size();
  if (svPerfReport_.firstWarning.empty() && !warnings_.empty()) {
    svPerfReport_.firstWarning = warnings_.front();
  }
  if (svPerfReport_.firstUnsupported.empty() && !unsupportedElements_.empty()) {
    svPerfReport_.firstUnsupported = unsupportedElements_.front();
  }
  if (svPerfReport_.firstUnsupportedWarning.empty() && !unsupportedWarnings_.empty()) {
    svPerfReport_.firstUnsupportedWarning = unsupportedWarnings_.front();
  }
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::writeSVPerfReportSnapshot(
  bool finalSnapshot,
  std::chrono::steady_clock::time_point steadyNow) const {
  if (!svPerfReport_.enabled || svPerfReport_.snapshotWriteInProgress) {
    return;
  }

  svPerfReport_.snapshotWriteInProgress = true;
  const auto writeGuard = slang::ScopeGuard([&]() {
    svPerfReport_.snapshotWriteInProgress = false;
  });

  refreshSVPerfReportSnapshotCounters(steadyNow);

  const auto durationWithActiveTimers =
    [&](const std::chrono::nanoseconds& bucket) {
    auto duration = bucket;
    for (const auto& activeTimer : svPerfReport_.activeTimers) {
      if (activeTimer.bucket == &bucket) {
        duration += steadyNow - activeTimer.start;
      }
    }
    return duration;
  };
  const auto joinActiveBuildDesigns = [&]() {
    std::ostringstream stack;
    for (size_t i = 0; i < svPerfReport_.activeBuildDesigns.size(); ++i) {
      if (i != 0) {
        stack << " > ";
      }
      stack << toSingleLine(svPerfReport_.activeBuildDesigns[i]);
    }
    return stack.str();
  };

  const auto reportPath = svPerfReport_.reportPath;
  auto tmpPath = reportPath;
  tmpPath += ".tmp";

  std::ofstream output(tmpPath, std::ios::out | std::ios::trunc);
  if (!output) {
    warnSVPerfReportWriteFailure(tmpPath.string());
    return;
  }

  const auto now = std::chrono::system_clock::now();
  const auto nowTime = std::chrono::system_clock::to_time_t(now);
  std::tm localTime {};
#if defined(_WIN32)
  localtime_s(&localTime, &nowTime);
#else
  if (const auto* tm = std::localtime(&nowTime)) {
    localTime = *tm;
  }
#endif

  output << "=== SNLSVConstructor Perf Report "
         << std::put_time(&localTime, "%Y-%m-%d %H:%M:%S") << " ===\n";
  output << "snapshot.kind=" << (finalSnapshot ? "final" : "interim") << "\n";
  output << "snapshot.write_count=" << (svPerfReport_.snapshotWriteCount + 1) << "\n";
  output << "snapshot.interval_ms=" << svPerfReport_.snapshotInterval.count() << "\n";
  output << "snapshot.active_timer_count=" << svPerfReport_.activeTimers.size() << "\n";
  output << "result=";
  if (!finalSnapshot) {
    output << "in_progress\n";
  } else {
    output << (svPerfReport_.success ? "success" : "failure") << "\n";
  }
  if (!svPerfReport_.failureReason.empty()) {
    output << "failure_reason=" << toSingleLine(svPerfReport_.failureReason) << "\n";
  }
  output << "inputs.path_count=" << svPerfReport_.inputPathCount << "\n";
  output << "inputs.top_instance_count=" << svPerfReport_.topInstanceCount << "\n";
  output << "progress.phase="
         << (svPerfReport_.currentPhase.empty() ? "idle" : svPerfReport_.currentPhase)
         << "\n";
  output << "progress.lowering_step="
         << (svPerfReport_.currentLoweringStep.empty()
              ? "idle"
              : svPerfReport_.currentLoweringStep)
         << "\n";
  output << "progress.top_instance="
         << (svPerfReport_.currentTopInstance.empty()
              ? "idle"
              : toSingleLine(svPerfReport_.currentTopInstance))
         << "\n";
  output << "progress.build_design_current="
         << (svPerfReport_.activeBuildDesigns.empty()
              ? "idle"
              : toSingleLine(svPerfReport_.activeBuildDesigns.back()))
         << "\n";
  output << "progress.build_design_stack="
         << (svPerfReport_.activeBuildDesigns.empty()
              ? "idle"
              : joinActiveBuildDesigns())
         << "\n";
  output << "progress.build_design_stack_depth="
         << svPerfReport_.activeBuildDesigns.size() << "\n";
  output << "progress.max_build_design_stack_depth="
         << svPerfReport_.maxBuildDesignStackDepth << "\n";
  output << "progress.top_instance_builds_started="
         << svPerfReport_.topInstanceBuildsStarted << "\n";
  output << "progress.top_instance_builds_completed="
         << svPerfReport_.topInstanceBuildsCompleted << "\n";
  output << "progress.build_design_returns=" << svPerfReport_.buildDesignReturns << "\n";
  output << "progress.build_designs_active="
         << (svPerfReport_.buildDesignCalls - svPerfReport_.buildDesignReturns) << "\n";

  output << std::fixed << std::setprecision(3);
  output << "time.construct.total_ms=" << toMilliseconds(svPerfReport_.constructDuration)
         << "\n";
  output << "time.phase.parse_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.parseDuration)) << "\n";
  output << "time.phase.diagnostics_report_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.diagnosticsReportDuration)) << "\n";
  output << "time.phase.build_top_designs_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.buildTopDesignsDuration)) << "\n";
  output << "time.phase.dump_elaborated_ast_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.elaboratedASTDumpDuration)) << "\n";
  output << "time.phase.unsupported_check_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.unsupportedCheckDuration)) << "\n";
  output << "time.lowering.build_design_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.buildDesignDuration))
         << "\n";
  output << "time.lowering.longest_build_design_model_ms="
         << toMilliseconds(svPerfReport_.longestBuildDesignDuration) << "\n";
  output << "time.lowering.create_terms_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.createTermsDuration))
         << "\n";
  output << "time.lowering.create_nets_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.createNetsDuration))
         << "\n";
  output << "time.lowering.connect_terms_to_nets_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.connectTermsToNetsDuration)) << "\n";
  output << "time.lowering.create_continuous_assigns_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.createContinuousAssignsDuration))
         << "\n";
  output << "time.lowering.create_instances_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.createInstancesDuration))
         << "\n";
  output << "time.lowering.create_sequential_logic_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.createSequentialLogicDuration))
         << "\n";
  output << "time.lowering.collapse_anonymous_assign_aliases_ms="
         << toMilliseconds(durationWithActiveTimers(
              svPerfReport_.collapseAnonymousAssignAliasesDuration))
         << "\n";
  output << "time.lowering.annotate_source_info_ms="
         << toMilliseconds(
              durationWithActiveTimers(svPerfReport_.annotateSourceInfoDuration))
         << "\n";
  output << "time.lowering.clone_rtl_infos_ms="
         << toMilliseconds(durationWithActiveTimers(svPerfReport_.cloneRTLInfosDuration))
         << "\n";

  output << "count.design.build_calls=" << svPerfReport_.buildDesignCalls << "\n";
  output << "count.design.build_cache_hits=" << svPerfReport_.buildDesignCacheHits << "\n";
  output << "count.design.unique_built="
         << (svPerfReport_.buildDesignCalls - svPerfReport_.buildDesignCacheHits) << "\n";
  output << "count.design.longest_build_design_model="
         << (svPerfReport_.longestBuildDesignModel.empty()
              ? "none"
              : toSingleLine(svPerfReport_.longestBuildDesignModel))
         << "\n";
  output << "count.lowering.create_terms_calls=" << svPerfReport_.createTermsCalls << "\n";
  output << "count.lowering.create_nets_calls=" << svPerfReport_.createNetsCalls << "\n";
  output << "count.lowering.connect_terms_to_nets_calls="
         << svPerfReport_.connectTermsToNetsCalls << "\n";
  output << "count.lowering.create_continuous_assigns_calls="
         << svPerfReport_.createContinuousAssignsCalls << "\n";
  output << "count.lowering.create_instances_calls="
         << svPerfReport_.createInstancesCalls << "\n";
  output << "count.lowering.create_sequential_logic_calls="
         << svPerfReport_.createSequentialLogicCalls << "\n";
  output << "count.lowering.anonymous_assign_alias_candidates="
         << svPerfReport_.anonymousAssignAliasCandidates << "\n";
  output << "count.lowering.anonymous_assign_aliases_collapsed="
         << svPerfReport_.anonymousAssignAliasesCollapsed << "\n";
  output << "count.lowering.annotate_source_info_calls="
         << svPerfReport_.annotateSourceInfoCalls << "\n";
  output << "count.rtl_info.create_design_calls="
         << svPerfReport_.rtlInfoCreateDesignCalls << "\n";
  output << "count.rtl_info.create_design_object_calls="
         << svPerfReport_.rtlInfoCreateDesignObjectCalls << "\n";
  output << "count.rtl_info.set_calls=" << svPerfReport_.rtlInfoSetCalls << "\n";
  output << "count.rtl_info.clone_calls=" << svPerfReport_.rtlInfoCloneCalls << "\n";
  output << "count.rtl_info.cloned_entries="
         << svPerfReport_.rtlInfoClonedEntries << "\n";
  output << "count.symbol.port_visited=" << svPerfReport_.portSymbolsVisited << "\n";
  output << "count.symbol.port_created=" << svPerfReport_.portsCreated << "\n";
  output << "count.symbol.net_or_variable_visited="
         << svPerfReport_.netOrVariableSymbolsVisited << "\n";
  output << "count.symbol.net_created=" << svPerfReport_.netsCreated << "\n";
  output << "count.symbol.continuous_assign_visited="
         << svPerfReport_.continuousAssignsVisited << "\n";
  output << "count.symbol.instance_visited=" << svPerfReport_.instanceSymbolsVisited << "\n";
  output << "count.symbol.instance_created=" << svPerfReport_.instancesCreated << "\n";
  output << "count.symbol.procedural_block_visited="
         << svPerfReport_.proceduralBlocksVisited << "\n";
  output << "count.block.always_comb_visited="
         << svPerfReport_.alwaysCombBlocksVisited << "\n";
  output << "count.block.always_comb_lowered="
         << svPerfReport_.alwaysCombBlocksLowered << "\n";
  output << "count.block.sequential_visited="
         << svPerfReport_.sequentialBlocksVisited << "\n";
  output << "count.block.sequential_lowered="
         << svPerfReport_.sequentialBlocksLowered << "\n";
  output << "count.warning=" << svPerfReport_.warningCount << "\n";
  // Keep count.unsupported as the compatibility alias for failure-causing
  // unsupported errors. Unsupported warnings never make this count nonzero.
  output << "count.unsupported=" << svPerfReport_.unsupportedCount << "\n";
  output << "count.unsupported_error=" << svPerfReport_.unsupportedCount << "\n";
  output << "count.unsupported_warning="
         << svPerfReport_.unsupportedWarningCount << "\n";

  if (!svPerfReport_.firstWarning.empty()) {
    output << "first_warning=" << toSingleLine(svPerfReport_.firstWarning) << "\n";
  }
  if (!svPerfReport_.firstUnsupported.empty()) {
    output << "first_unsupported=" << toSingleLine(svPerfReport_.firstUnsupported) << "\n";
    output << "first_unsupported_error="
           << toSingleLine(svPerfReport_.firstUnsupported) << "\n";
  }
  if (!svPerfReport_.firstUnsupportedWarning.empty()) {
    output << "first_unsupported_warning="
           << toSingleLine(svPerfReport_.firstUnsupportedWarning) << "\n";
  }
  output << "\n";
  output.close();
  if (!output.good()) {
    warnSVPerfReportWriteFailure(tmpPath.string());
    return;
  }

  std::error_code renameError;
  std::filesystem::rename(tmpPath, reportPath, renameError);
  if (renameError) {
    std::error_code removeError;
    std::filesystem::remove(reportPath, removeError);
    renameError.clear();
    std::filesystem::rename(tmpPath, reportPath, renameError);
  }
  if (renameError) {
    warnSVPerfReportWriteFailure(renameError.message());
    std::error_code removeError;
    std::filesystem::remove(tmpPath, removeError);
    return;
  }

  svPerfReport_.lastSnapshotWrite = steadyNow;
  ++svPerfReport_.snapshotWriteCount;
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::maybeWriteSVPerfReportSnapshot(bool force) const {
  if (!svPerfReport_.enabled || svPerfReport_.snapshotInterval.count() == 0) {
    return;
  }
  const auto steadyNow = std::chrono::steady_clock::now();
  if (!force &&
      svPerfReport_.lastSnapshotWrite.time_since_epoch().count() != 0 &&
      steadyNow - svPerfReport_.lastSnapshotWrite < svPerfReport_.snapshotInterval) {
    return;
  }
  writeSVPerfReportSnapshot(false, steadyNow);
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::noteSVPerfProgress() const {
  if (!svPerfReport_.enabled || svPerfReport_.snapshotInterval.count() == 0) {
    return;
  }
  if ((++svPerfReport_.progressEventsSinceSnapshotCheck & 0x3ff) != 0) {
    return;
  }
  maybeWriteSVPerfReportSnapshot();
}
#endif

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
void SNLSVConstructorImpl::finalizeSVPerfReport() const {
  if (!svPerfReport_.enabled) {
    return;
  }

  writeSVPerfReportSnapshot(true, std::chrono::steady_clock::now());
}
#endif

std::string SNLSVConstructorImpl::escapeDiagnosticValue(std::string_view value) {
  std::string escaped;
  escaped.reserve(value.size());
  for (const char character : value) {
    switch (character) {
      case '\\': escaped += "\\\\"; break;
      case '"': escaped += "\\\""; break;
      case '\n': escaped += "\\n"; break;
      case '\r': escaped += "\\r"; break;
      case '\t': escaped += "\\t"; break;
      default: escaped += character; break;
    }
  }
  return escaped;
}

void SNLSVConstructorImpl::appendDiagnosticsReport(std::string_view text) {
  // Test-detail helpers exercise warning construction without running the
  // full construct() lifecycle. Production construction opens the report,
  // when enabled, before any diagnostic can be recorded.
  if (!diagnosticsReportStream_.is_open()) {
    return;
  }
  diagnosticsReportStream_ << text;
  diagnosticsReportStream_.flush();
  // LCOV_EXCL_START
  if (!diagnosticsReportStream_.good()) {
    std::ostringstream reason;
    reason << "Failed to write diagnostics report file: "
           << diagnosticsReportDestination();
    throw SNLSVInternalError(reason.str());
  }
  // LCOV_EXCL_STOP
}

void SNLSVConstructorImpl::writeDiagnosticsSection(
  std::string_view stage,
  std::string_view heading) {
  if (!reportSections_.insert(std::string(stage)).second) {
    return;
  }
  std::ostringstream section;
  section << "\n=== " << heading << " ===\n";
  appendDiagnosticsReport(section.str());
}

void SNLSVConstructorImpl::appendDiagnosticRecord(
  std::string_view stage,
  std::string_view severity,
  std::string_view code,
  std::string_view file,
  size_t line,
  size_t column,
  std::string_view message) {
  std::ostringstream record;
  record << "diagnostic"
         << " stage=\"" << escapeDiagnosticValue(stage) << "\""
         << " severity=\"" << escapeDiagnosticValue(severity) << "\""
         << " code=\"" << escapeDiagnosticValue(code) << "\""
         << " file=\"" << escapeDiagnosticValue(file) << "\""
         << " line=" << line
         << " column=" << column
         << " message=\"" << escapeDiagnosticValue(message) << "\"\n";
  appendDiagnosticsReport(record.str());
}

void SNLSVConstructorImpl::initializeDiagnosticsReport() {
  if (options_.diagnosticsReportPath && options_.diagnosticsReportPath->empty()) {
    options_.diagnosticsReportPath.reset();
  }
  if (!options_.diagnosticsReportPath) {
    return;
  }
  const auto& reportPath = *options_.diagnosticsReportPath;

  auto parent = reportPath.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    // LCOV_EXCL_START
    if (ec) {
      std::ostringstream reason;
      reason << "Failed to create diagnostics report directory: " << parent.string();
      throw SNLSVInternalError(reason.str());
    }
    // LCOV_EXCL_STOP
  }

  diagnosticsReportStream_.open(reportPath, std::ios::out | std::ios::trunc);
  // LCOV_EXCL_START
  if (!diagnosticsReportStream_) {
    std::ostringstream reason;
    reason << "Failed to create diagnostics report file: " << reportPath.string();
    throw SNLSVInternalError(reason.str());
  }
  // LCOV_EXCL_STOP

  std::ostringstream header;
  header << "=== Naja SystemVerilog Diagnostics ===\n"
         << "format.version=1\n"
         << "status=in_progress\n"
         << "report.path=\"" << escapeDiagnosticValue(reportPath.string()) << "\"\n"
         << "console.warning_policy=first_occurrence_per_code\n";
  appendDiagnosticsReport(header.str());
}

void SNLSVConstructorImpl::recordSlangDiagnostics(const std::vector<SNLSVDiagnostic>& diagnostics) {
  if (diagnostics.empty()) {
    return;
  }
  writeDiagnosticsSection("slang", "Slang Diagnostics");
  size_t warningCount = 0;
  size_t errorCount = 0;
  for (const auto& diagnostic : diagnostics) {
    ++slangDiagnosticCount_;
    ++slangSeverityCounts_[diagnostic.severity];
    warningCount += diagnostic.severity == "warning";
    errorCount += diagnostic.severity == "error" || diagnostic.severity == "fatal";
    appendDiagnosticRecord(
      "slang",
      diagnostic.severity,
      "slang_diagnostic",
      diagnostic.file,
      diagnostic.line,
      diagnostic.column,
      diagnostic.message);
  }
  if (options_.diagnosticsReportPath) {
    NAJA_LOG_WARN(
      "Slang emitted {} diagnostic(s) ({} warning(s), {} error(s)); see '{}'",
      diagnostics.size(), warningCount, errorCount, diagnosticsReportDestination());
  } else {
    NAJA_LOG_WARN(
      "Slang emitted {} diagnostic(s) ({} warning(s), {} error(s)); console-only",
      diagnostics.size(), warningCount, errorCount);
  }
}

void SNLSVConstructorImpl::emitWarningPolicyNotice() {
  if (warningPolicyNoticeEmitted_) {
    return;
  }
  warningPolicyNoticeEmitted_ = true;
  if (options_.diagnosticsReportPath) {
    NAJA_LOG_WARN(
      "Only the first occurrence of each SystemVerilog warning code is emitted on the "
      "console; all occurrences are written to '{}'",
      diagnosticsReportDestination());
  } else {
    NAJA_LOG_WARN(
      "Only the first occurrence of each SystemVerilog warning code is emitted on the "
      "console; diagnostics reporting is console-only");
  }
}

void SNLSVConstructorImpl::finalizeDiagnosticsReport(bool success, std::string_view failureReason) {
  if (diagnosticsReportFinalized_) {
    return; // LCOV_EXCL_LINE: Construction finalizes once; this guard protects cleanup re-entry.
  }
  if (slangDiagnosticCount_ == 0 && elaborationWarningCount_ == 0 &&
      unsupportedWarningCount_ == 0 && unsupportedErrorCount_ == 0) {
    appendDiagnosticsReport("\nNo SystemVerilog diagnostics.\n");
  }

  const auto severityCount = [&](std::string_view severity) {
    const auto it = slangSeverityCounts_.find(std::string(severity));
    return it == slangSeverityCounts_.end() ? size_t {0} : it->second;
  }; // LCOV_EXCL_LINE: Compiler-generated lambda epilogue; the lookup and return are covered above.
  std::ostringstream summary;
  summary << "\n=== Summary ===\n"
          << "summary.status=" << (success ? "success" : "failed") << "\n"
          << "count.slang.total=" << slangDiagnosticCount_ << "\n"
          << "count.slang.note=" << severityCount("note") << "\n"
          << "count.slang.warning=" << severityCount("warning") << "\n"
          << "count.slang.error=" << severityCount("error") << "\n"
          << "count.slang.fatal=" << severityCount("fatal") << "\n"
          << "count.naja_elaboration.warning_occurrences="
          << elaborationWarningCount_ << "\n"
          << "count.naja_elaboration.warning_codes="
          << elaborationWarningCodes_.size() << "\n"
          << "count.naja_unsupported_warning.occurrences="
          << unsupportedWarningCount_ << "\n"
          << "count.naja_unsupported_warning.codes="
          << unsupportedWarningCodes_.size() << "\n"
          << "count.naja_unsupported_error.occurrences="
          << unsupportedErrorCount_ << "\n"
          << "count.naja_unsupported_error.codes="
          << unsupportedErrorCodes_.size() << "\n"
          << "report.path=\""
          << escapeDiagnosticValue(diagnosticsReportDestination()) << "\"\n";
  if (!failureReason.empty()) {
    summary << "failure.reason=\"" << escapeDiagnosticValue(failureReason) << "\"\n";
  }
  appendDiagnosticsReport(summary.str());
  diagnosticsReportFinalized_ = true;

  const auto slangWarningCount = severityCount("warning");
  const auto slangErrorCount = severityCount("error") + severityCount("fatal");
  if (slangWarningCount || slangErrorCount || elaborationWarningCount_ ||
      unsupportedWarningCount_ || unsupportedErrorCount_) {
    NAJA_LOG_WARN(
      "SystemVerilog diagnostics summary: status={}, slang={} (warnings={}, errors={}), "
      "elaboration_warnings={} (codes={}), unsupported_warnings={} (codes={}), "
      "unsupported_errors={} (codes={}); report='{}'",
      success ? "success" : "failed",
      slangDiagnosticCount_,
      slangWarningCount,
      slangErrorCount,
      elaborationWarningCount_,
      elaborationWarningCodes_.size(),
      unsupportedWarningCount_,
      unsupportedWarningCodes_.size(),
      unsupportedErrorCount_,
      unsupportedErrorCodes_.size(),
      diagnosticsReportDestination());
  } else {
    NAJA_LOG_INFO(
      "SystemVerilog diagnostics summary: status={}, no diagnostics; report='{}'",
      success ? "success" : "failed",
      diagnosticsReportDestination());
  }
}

std::string SNLSVConstructorImpl::diagnosticsReportDestination() const {
  return options_.diagnosticsReportPath
    ? options_.diagnosticsReportPath->string()
    : "console-only (no report file written)";
}

void SNLSVConstructorImpl::dumpElaboratedASTJson(const slang::ast::RootSymbol& root) const {
  if (!options_.elaboratedASTJsonPath) {
    return;
  }
  const auto& jsonPath = *options_.elaboratedASTJsonPath;
  if (jsonPath.empty()) {
    throw SNLSVInternalError("Empty path for elaborated AST JSON dump");
  }

  auto parent = jsonPath.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    // LCOV_EXCL_START
    if (ec) {
      std::ostringstream reason;
      reason << "Failed to create elaborated AST JSON directory: " << parent.string();
      throw SNLSVInternalError(reason.str());
    }
    // LCOV_EXCL_STOP
  }

  slang::JsonWriter writer;
  writer.setPrettyPrint(options_.prettyPrintElaboratedASTJson);
  auto& compilation = *compilation_;
  slang::ast::ASTSerializer serializer(compilation, writer);
  serializer.setIncludeSourceInfo(options_.includeSourceInfoInElaboratedASTJson);
  serializer.serialize(root);

  std::ofstream output(jsonPath, std::ios::out | std::ios::trunc);
  // LCOV_EXCL_START
  if (!output) {
    std::ostringstream reason;
    reason << "Failed to create elaborated AST JSON file: " << jsonPath.string();
    throw SNLSVInternalError(reason.str());
  }
  // LCOV_EXCL_STOP
  output << writer.view();
  // LCOV_EXCL_START
  if (!output.good()) {
    std::ostringstream reason;
    reason << "Failed to write elaborated AST JSON file: " << jsonPath.string();
    throw SNLSVInternalError(reason.str());
  }
  // LCOV_EXCL_STOP
}

std::optional<slang::SourceRange> SNLSVConstructorImpl::getSourceRange(const Symbol& symbol) const {
  std::optional<slang::SourceRange> range;
  if (symbol.location.valid()) {
    range = slang::SourceRange(symbol.location, symbol.location);
  }
  if (auto syntax = symbol.getSyntax()) {
    auto syntaxRange = syntax->sourceRange();
    if (syntaxRange.start().valid()) {
      range = syntaxRange;
    }
  }
  return range;
}

std::optional<slang::SourceRange> SNLSVConstructorImpl::getSourceRange(const Expression& expression) const {
  if (expression.sourceRange.start().valid()) {
    return expression.sourceRange;
  }
  return std::nullopt; // LCOV_EXCL_LINE
}

std::optional<slang::SourceRange> SNLSVConstructorImpl::getSourceRange(const Statement& statement) const {
  if (statement.sourceRange.start().valid()) {
    return statement.sourceRange;
  }
  return std::nullopt; // LCOV_EXCL_LINE
}

std::optional<slang::SourceRange> SNLSVConstructorImpl::getSourceRange(const TimingControl& timing) const {
  if (!timing.sourceRange.start().valid()) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  return timing.sourceRange;
}

std::optional<SNLSVConstructorImpl::SourceInfo> SNLSVConstructorImpl::getSourceInfo(
  const std::optional<slang::SourceRange>& maybeRange) const {
  if (!maybeRange || !compilation_) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  auto sourceManager = compilation_->getSourceManager();
  if (!sourceManager) {
    return std::nullopt; // LCOV_EXCL_LINE
  }

  auto sourceRange = sourceManager->getFullyOriginalRange(*maybeRange);
  auto start = sourceRange.start();
  auto end = sourceRange.end();
  if (!start.valid()) {
    return std::nullopt; // LCOV_EXCL_LINE
  }

  start = sourceManager->getFullyOriginalLoc(start);
  if (!start.valid() || !sourceManager->isFileLoc(start)) {
    return std::nullopt; // LCOV_EXCL_LINE
  }

  if (end.valid()) {
    end = sourceManager->getFullyOriginalLoc(end);
  }
  if (!end.valid() || !sourceManager->isFileLoc(end) || end < start) {
    end = start; // LCOV_EXCL_LINE
  } else if (end > start) {
    // sourceRange end is exclusive: map to the previous character.
    end -= 1;
  }

  SourceInfo sourceInfo;
  sourceInfo.file = sourceManager->getFileName(start);
  // LCOV_EXCL_START
  if (sourceInfo.file.empty()) {
    sourceInfo.file = sourceManager->getRawFileName(start.buffer());
  }
  // LCOV_EXCL_STOP
  sourceInfo.line = sourceManager->getLineNumber(start);
  sourceInfo.column = sourceManager->getColumnNumber(start);
  sourceInfo.endLine = sourceManager->getLineNumber(end);
  sourceInfo.endColumn = sourceManager->getColumnNumber(end);
  return sourceInfo;
}

std::optional<std::string> SNLSVConstructorImpl::getSourceExcerpt(
  const std::optional<slang::SourceRange>& maybeRange,
  size_t maxLength) const {
  if (!maybeRange) {
    return std::nullopt;
  }
  if (!compilation_) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  auto* sourceManager = compilation_->getSourceManager();
  if (!sourceManager) {
    return std::nullopt; // LCOV_EXCL_LINE
  }

  auto sourceRange = sourceManager->getFullyOriginalRange(*maybeRange);
  auto start = sourceManager->getFullyOriginalLoc(sourceRange.start());
  auto end = sourceRange.end().valid()
               ? sourceManager->getFullyOriginalLoc(sourceRange.end())
               : sourceRange.end();
  if (!start.valid() || !sourceManager->isFileLoc(start)) {
    return std::nullopt;
  }
  if (!end.valid() || !sourceManager->isFileLoc(end) || end.buffer() != start.buffer()) {
    end = start + 1;
  } else if (end <= start) {
    end = start + 1;
  }

  auto sourceText = sourceManager->getSourceText(start.buffer());
  if (sourceText.empty()) {
    return std::nullopt;
  }
  auto startOffset = start.offset();
  auto endOffset = std::min(end.offset(), sourceText.size());
  if (startOffset >= sourceText.size() || startOffset >= endOffset) {
    return std::nullopt;
  }

  std::string excerpt(sourceText.substr(startOffset, endOffset - startOffset));
  std::string normalized;
  normalized.reserve(excerpt.size());
  bool previousWasSpace = false;
  for (unsigned char c : excerpt) {
    if (std::isspace(c)) {
      if (!normalized.empty() && !previousWasSpace) {
        normalized.push_back(' ');
      }
      previousWasSpace = true;
      continue;
    }
    normalized.push_back(static_cast<char>(c));
    previousWasSpace = false;
  }
  while (!normalized.empty() && normalized.back() == ' ') {
    normalized.pop_back();
  }
  if (normalized.empty()) {
    return std::nullopt;
  }
  if (normalized.size() > maxLength) {
    normalized.resize(maxLength - 3);
    normalized += "...";
  }
  return normalized;
}

std::string SNLSVConstructorImpl::formatReasonWithSourceExcerpt(
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange) const {
  auto excerpt = getSourceExcerpt(maybeRange);
  if (!excerpt) {
    return reason;
  }
  std::ostringstream message;
  message << reason << " [RTL: " << *excerpt << "]";
  return message.str();
}

void SNLSVConstructorImpl::noteFunctionFailure(
  slang::SourceRange range, const std::string& construct) const {
  if (activeCallSites_.empty() || !diagnosticContext_.design || !getSourceInfo(range)) return;
  FunctionFailure failure{range, construct, {}, {}, activeCallSites_.front()};
  for (size_t i = 0; i < activeCallSites_.size(); ++i) {
    auto site = getSourceInfo(getSourceRange(*activeCallSites_[i]));
    if (!site) return;
    failure.chain.push_back({site->file, site->line, site->column,
      i ? failure.function : diagnosticContext_.design->getName().getString(),
      i ? "function" : std::string(diagnosticContext_.kind)});
    const auto& callee = *std::get<0>(activeCallSites_[i]->subroutine);
    const auto* scope = callee.getParentScope();
    failure.function = scope && scope->asSymbol().kind == SymbolKind::Package ?
      callee.getLexicalPath() : std::string(callee.name);
  }
  functionFailures_.push_back(std::move(failure));
}

void SNLSVConstructorImpl::collectSiblingFunctionFailures() {
  // A failed operand or assignment can stop replay of a whole block. Check
  // other unconditional calls to the same functions, allowing constant calls
  // to succeed independently. Do not descend into untaken branches or loops.
  using namespace slang::ast;
  std::unordered_set<const CallExpression*> visited;
  std::unordered_set<const SubroutineSymbol*> failed;
  for (const auto& failure : functionFailures_) {
    visited.insert(failure.outerCall);
    failed.insert(std::get<0>(failure.outerCall->subroutine));
  }
  auto visitor = makeVisitor(
    [&](auto&, const CallExpression& call) {
      if (call.isSystemCall() || !failed.contains(std::get<0>(call.subroutine)) ||
          !visited.insert(&call).second) return;
      if (auto width = getIntegralExpressionBitWidth(call)) {
        std::vector<SNLBitNet*> ignored;
        resolveExpressionBits(diagnosticContext_.design, call, *width, ignored);
      }
    },
    [](auto&, const ConditionalExpression&) {},
    [](auto& v, const BinaryExpression& binary) {
      if (binary.op != BinaryOperator::LogicalAnd && binary.op != BinaryOperator::LogicalOr)
        v.visitDefault(binary);
    },
    [](auto& v, const auto& stmt) requires std::derived_from<std::decay_t<decltype(stmt)>, Statement> {
      if (stmt.kind == StatementKind::Block || stmt.kind == StatementKind::List ||
          stmt.kind == StatementKind::ExpressionStatement || stmt.kind == StatementKind::Timed)
        v.visitDefault(stmt);
    });
  if (diagnosticContext_.statement) diagnosticContext_.statement->visit(visitor);
  if (diagnosticContext_.expression) diagnosticContext_.expression->visit(visitor);
}

void SNLSVConstructorImpl::reportFunctionFailure(const FunctionFailure& failure) {
  const auto source = *getSourceInfo(failure.range);
  size_t index = 0;
  for (; index < unsupportedElementDetails_.size(); ++index) {
    const auto& error = unsupportedElementDetails_[index];
    if (error.file == source.file && error.line == source.line &&
        error.column == source.column && error.function == failure.function) break;
  }
  if (index == unsupportedElementDetails_.size()) {
    recordUnsupportedError(failure.construct + " is not supported in function '" +
      failure.function + "'", failure.range, "sv.unsupported.function_body");
    auto& error = unsupportedElementDetails_.back();
    error.file = source.file;
    error.line = source.line;
    error.column = source.column;
    error.function = failure.function;
  }
  auto& error = unsupportedElementDetails_[index];
  auto& chains = error.callChains;
  if (std::find(chains.begin(), chains.end(), failure.chain) != chains.end()) return;
  chains.push_back(failure.chain);
  std::ostringstream records;
  size_t depth = 0;
  for (const auto& frame : failure.chain) {
    std::ostringstream line;
    line << "\n   called from " << frame.file << ":" << frame.line << ":" << frame.column;
    if (frame.context == "function") {
      line << " in function '" << frame.caller << "'";
    } else {
      line << " in module '" << frame.caller << "' (" << frame.context << ")";
    }
    error.message += line.str();
    records << "function_frame file=\"" << escapeDiagnosticValue(error.file)
            << "\" line=" << error.line << " column=" << error.column
            << " function=\"" << escapeDiagnosticValue(error.function)
            << "\" chain=" << chains.size() << " depth=" << ++depth
            << " caller_file=\"" << escapeDiagnosticValue(frame.file)
            << "\" caller_line=" << frame.line << " caller_column=" << frame.column
            << " caller=\"" << escapeDiagnosticValue(frame.caller)
            << "\" context=\"" << escapeDiagnosticValue(frame.context) << "\"\n";
  }
  unsupportedElements_[index] = error.message;
  appendDiagnosticsReport(records.str());
}

void SNLSVConstructorImpl::reportUnsupportedError(
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange) {
  if (!functionFailures_.empty()) {
    // A block can also fail for an unrelated reason after a speculative
    // resolution. Only replace a wrapper that encloses the failed call.
    collectSiblingFunctionFailures();
    const auto outer = getSourceInfo(maybeRange);
    bool replaced = false;
    for (const auto& failure : functionFailures_) {
      const auto& site = failure.chain.front();
      if (outer && (site.file != outer->file ||
          std::tie(site.line, site.column) < std::tie(outer->line, outer->column) ||
          std::tie(site.line, site.column) > std::tie(outer->endLine, outer->endColumn))) {
        continue;
      }
      reportFunctionFailure(failure);
      replaced = true;
    }
    functionFailures_.clear();
    if (replaced) return;
  }
  recordUnsupportedError(reason, maybeRange, makeUnsupportedCode(reason));
}

void SNLSVConstructorImpl::recordUnsupportedError(
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange,
  std::string code) {
  std::ostringstream message;
  if (auto sourceInfo = getSourceInfo(maybeRange)) {
    message << sourceInfo->file << ":" << sourceInfo->line << ":" << sourceInfo->column
            << ": ";
  }
  message << reason;
  auto unsupported = message.str();
  // Expression lowering can retry an inlined call at different widths.
  if (!activeInlinedCallSubroutines_.empty() && !unsupportedElements_.empty() &&
      unsupportedElements_.back() == unsupported) return;
  unsupportedElements_.push_back(unsupported);
  if (code.empty()) {
    code = "sv.unsupported.error";
  }
  unsupportedElementDetails_.push_back({unsupported, code});
  auto warningCode = code;
  std::replace(warningCode.begin(), warningCode.end(), '.', '_');
  recordNajaWarning(
    "naja_unsupported_error",
    "Naja Unsupported SystemVerilog Errors",
    warningCode,
    "Unsupported error: " + reason,
    maybeRange,
    unsupportedErrorCount_,
    unsupportedErrorCodes_);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  if (svPerfReport_.enabled && svPerfReport_.firstUnsupported.empty()) {
    svPerfReport_.firstUnsupported = unsupported;
  }
#endif
}

void SNLSVConstructorImpl::reportUnsupportedWarning(
  const std::string& code,
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange) {
  std::ostringstream message;
  if (auto sourceInfo = getSourceInfo(maybeRange)) {
    message << sourceInfo->file << ":" << sourceInfo->line << ":"
            << sourceInfo->column << ": ";
  }
  message << reason;
  auto unsupported = message.str();
  if (!emittedUnsupportedWarnings_.insert(unsupported).second) {
    return;
  }
  unsupportedWarnings_.push_back(unsupported);
  recordNajaWarning(
    "naja_unsupported_warning",
    "Naja Unsupported SystemVerilog Warnings",
    code,
    "Unsupported warning: " + reason,
    maybeRange,
    unsupportedWarningCount_,
    unsupportedWarningCodes_);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  if (svPerfReport_.enabled && svPerfReport_.firstUnsupportedWarning.empty()) {
    svPerfReport_.firstUnsupportedWarning = unsupported;
  }
#endif
}

void SNLSVConstructorImpl::recordNajaWarning(
  std::string_view stage,
  std::string_view heading,
  const std::string& code,
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange,
  size_t& occurrenceCount,
  std::unordered_set<std::string>& warningCodes) {
  std::ostringstream message;
  auto sourceInfo = getSourceInfo(maybeRange);
  if (sourceInfo) {
    message << sourceInfo->file << ":" << sourceInfo->line << ":" << sourceInfo->column
            << ": ";
  }
  message << reason;
  auto warning = message.str();
  if (!emittedWarnings_.insert(warning).second) {
    return;
  }
  if (stage == "naja_elaboration") {
    warnings_.push_back(warning);
  }
  ++occurrenceCount;
  warningCodes.insert(code);
  writeDiagnosticsSection(stage, heading);
  appendDiagnosticRecord(
    stage,
    "warning",
    code,
    sourceInfo ? sourceInfo->file : std::string {},
    sourceInfo ? sourceInfo->line : 0,
    sourceInfo ? sourceInfo->column : 0,
    reason);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  if (svPerfReport_.enabled && svPerfReport_.firstWarning.empty()) {
    svPerfReport_.firstWarning = warning;
  }
#endif
  emitWarningPolicyNotice();
  if (loggedWarningCodes_.insert(code).second) {
    NAJA_LOG_WARN("{}", warning);
  }
}

void SNLSVConstructorImpl::reportWarning(
  const std::string& code,
  const std::string& reason,
  const std::optional<slang::SourceRange>& maybeRange) {
  if (reason.empty()) {
    return;
  }
  recordNajaWarning(
    "naja_elaboration",
    "Naja Elaboration Warnings",
    code,
    reason,
    maybeRange,
    elaborationWarningCount_,
    elaborationWarningCodes_);
}

void SNLSVConstructorImpl::reportCaseComparison2StateWarning(
  slang::ast::BinaryOperator op,
  const std::optional<slang::SourceRange>& maybeRange) {
  if (!isCaseComparisonBinaryOp(op)) {
    return;
  }
  std::ostringstream reason;
  reason << "Case comparison operator '" << slang::ast::OpInfo::getText(op)
         << "' lowered as 2-state comparison in SNL (X/Z distinction is not preserved)";
  reportWarning("case_comparison_two_state", reason.str(), maybeRange);
}

bool SNLSVConstructorImpl::shouldSuppressCaseComparison2StateWarning(
  const slang::ast::CaseStatement& caseStmt) const {
  if (!caseStmt.expr.type->getCanonicalType().isEnum()) {
    return false;
  }
  for (const auto& item : caseStmt.items) {
    for (const auto* itemExpr : item.expressions) {
      if (!itemExpr || !isKnown2StateConstantExpr(*itemExpr)) {
        return false;
      }
    }
  }
  return true;
}

void SNLSVConstructorImpl::throwIfUnsupportedElements() const {
  if (unsupportedElements_.empty()) {
    return;
  }
  std::ostringstream reason;
  reason << "Unsupported SystemVerilog elements encountered (" << unsupportedElements_.size()
         << "):";
  for (const auto& unsupported : unsupportedElements_) {
    reason << "\n - " << unsupported;
  }
  throw SNLSVUnsupportedConstructError(reason.str(), unsupportedElementDetails_);
}

SNLRTLInfos* SNLSVConstructorImpl::getOrCreateRTLInfos(SNLDesign* design) const {
  if (!design) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* rtlInfos = design->getRTLInfos();
  if (!rtlInfos) {
    rtlInfos = SNLRTLInfos::create(design);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.rtlInfoCreateDesignCalls;
    noteSVPerfProgress();
#endif
  }
  return rtlInfos;
}

const char* SNLSVConstructorImpl::getLoweringCoverageScopeLabel(LoweringCoverageScope scope) const {
  switch (scope) {
    case LoweringCoverageScope::ModuleBody:
      return "module body";
    case LoweringCoverageScope::GenerateBody:
      return "generate block";
  }
  return "scope"; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::isIgnorableLoweringCoverageMember(const Symbol& sym) const {
  if (sym.isType()) {
    return true;
  }

  switch (sym.kind) {
    case SymbolKind::TransparentMember:
    case SymbolKind::EmptyMember:
    case SymbolKind::StatementBlock:
    case SymbolKind::Parameter:
    case SymbolKind::TypeParameter:
    case SymbolKind::Port:
    case SymbolKind::MultiPort:
    case SymbolKind::InterfacePort:
    case SymbolKind::Modport:
    case SymbolKind::ModportPort:
    case SymbolKind::ModportClocking:
    case SymbolKind::ExplicitImport:
    case SymbolKind::WildcardImport:
    case SymbolKind::Attribute:
    case SymbolKind::Genvar:
    case SymbolKind::DefParam:
    case SymbolKind::Specparam:
    case SymbolKind::Subroutine:
    case SymbolKind::Sequence:
    case SymbolKind::Property:
    case SymbolKind::ElabSystemTask:
    // The uses of a `let` are already expanded where they stand.
    case SymbolKind::LetDecl:
      return true;
    // A checker is elaborated where it is instantiated, with the arguments
    // of the instance in the place of its ports.
    case SymbolKind::Checker:
    case SymbolKind::AssertionPort:
      return options_.preserveAssertions;
    case SymbolKind::ClockingBlock:
      // A clocking block builds nothing by itself (IEEE 1800-2017, 14.13):
      // createClockingBlockValue() makes a register for each of its signals
      // that the design reads, and a property reads the others through the
      // block.
      return true;
    default:
      return false;
  }
}

bool SNLSVConstructorImpl::isLoweredInCoverageScope(SymbolKind kind, LoweringCoverageScope scope) const {
  switch (scope) {
    case LoweringCoverageScope::ModuleBody:
      switch (kind) {
        case SymbolKind::Net:
        case SymbolKind::Variable:
        case SymbolKind::ContinuousAssign:
        case SymbolKind::Instance:
        case SymbolKind::InstanceArray:
        case SymbolKind::ProceduralBlock:
          return true;
        default:
          return false;
      }
    case LoweringCoverageScope::GenerateBody:
      switch (kind) {
        case SymbolKind::Net:
        case SymbolKind::Variable:
        case SymbolKind::ContinuousAssign:
        case SymbolKind::Instance:
        case SymbolKind::InstanceArray:
        case SymbolKind::ProceduralBlock:
          return true;
        default:
          return false;
      }
  }
  return false; // LCOV_EXCL_LINE
}

void SNLSVConstructorImpl::validateLoweringCoverage(
  SNLDesign* design,
  const slang::ast::Scope& scope,
  const std::string& moduleName,
  LoweringCoverageScope coverageScope) {
  for (const auto& sym : scope.members()) {
    if (progress_) progress_->checkpoint(sym.name);
    // A block of a procedure can hold checker instances: see below.
    if (sym.kind != SymbolKind::StatementBlock && isIgnorableLoweringCoverageMember(sym)) {
      continue;
    }

    if (sym.kind == SymbolKind::GenerateBlock) {
      const auto& generateBlock = sym.as<slang::ast::GenerateBlockSymbol>();
      if (!generateBlock.isUninstantiated) {
        validateLoweringCoverage(
          design,
          generateBlock,
          moduleName,
          LoweringCoverageScope::GenerateBody);
      }
      continue;
    }

    if (sym.kind == SymbolKind::GenerateBlockArray) {
      const auto& generateBlockArray =
        sym.as<slang::ast::GenerateBlockArraySymbol>();
      for (const auto* entry : generateBlockArray.entries) {
        if (entry && !entry->isUninstantiated) {
          validateLoweringCoverage(
            design,
            *entry,
            moduleName,
            LoweringCoverageScope::GenerateBody);
        }
      }
      continue;
    }

    // A checker instance, also one that a block of a procedure holds: its
    // contents exist as those of an instance outside a procedure do (IEEE
    // 1800-2017, 17.3).
    const auto checkerInstance = [&](const Symbol& sym) {
      if (sym.kind == SymbolKind::CheckerInstance && options_.preserveAssertions) {
        const auto& checker = sym.as<slang::ast::CheckerInstanceSymbol>().body;
        // What the elaboration in place does not give its meaning to.
        for (const auto& member : checker.members()) {
          const char* refused = nullptr;
          if (member.kind == SymbolKind::Variable &&
              member.as<slang::ast::VariableSymbol>().flags.has(
                slang::ast::VariableFlags::CheckerFreeVariable) &&
              member.as<slang::ast::VariableSymbol>().flags.has(slang::ast::VariableFlags::Const)) {
            // IEEE 1800-2017, 17.7: a constant free variable without an initial
            // value has any value at the start and never changes. It stays
            // without a driver, a free value, with the assumption that it
            // keeps its value from each time step to the next. With an
            // initial value it is a constant.
            const auto& variable = member.as<slang::ast::VariableSymbol>();
            auto* net = getLoweredValueSymbolNet(design, variable);
            const auto bits = net ? collectBits(net) : std::vector<SNLBitNet*>{};
            if (bits.empty()) {
              refused = "a `rand const` variable that is not a packed value";
            } else if (!variable.getInitializer()) {
              createFreeVariableAssumption(design, variable, bits, "constant",
                "$stable(" + std::string(variable.name) + ")");
            } else if (auto digits = getConstantDFFInitDigits(
                         *variable.getInitializer(), variable, bits.size())) {
              for (size_t bit = 0; bit < bits.size(); ++bit) {
                const auto type = (*digits)[bit] == '0' ? SNLNet::Type::Assign0 :
                  (*digits)[bit] == '1' ? SNLNet::Type::Assign1 :
                  (*digits)[bit] == 'z' ? SNLNet::Type::AssignZ : SNLNet::Type::AssignX;
                createAssignInstance(design, getSingleBitNet(getConstNet(design, type)), bits[bit],
                                    getSourceRange(variable));
              }
            } else {
              refused = "a `rand const` variable with an initial value that is not a constant";
            }
          } else if (member.kind == SymbolKind::ProceduralBlock) {
            // Its procedures are built as those of a module, an always_latch
            // one as a latch (IEEE 1800-2017, 17.5 and 9.2.2.3). What they
            // assign changes after the design (17.7.3): checkClockingBlocks()
            // refuses the clocks where that would show.
            // An action block runs in a simulation only: an output that one
            // assigns has no value where no simulation runs, apart from the
            // registers of createActionRegisters().
            bool assigned = false;
            auto target = slang::ast::makeVisitor(
              [&](auto&, const slang::ast::NamedValueExpression& named) {
                assigned = assigned ||
                  (named.symbol.kind == SymbolKind::FormalArgument &&
                   named.symbol.getParentScope()->asSymbol().kind ==
                     SymbolKind::CheckerInstanceBody);
              });
            auto action = slang::ast::makeVisitor(
              [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
                assignment.left().visit(target);
                self.visitDefault(assignment);
              });
            const auto actions = [&](const auto& stated) {
              if (stated.ifTrue) stated.ifTrue->visit(action);
              if (stated.ifFalse) stated.ifFalse->visit(action);
            };
            member.as<slang::ast::ProceduralBlockSymbol>().getBody().visit(slang::ast::makeVisitor(
              [&](auto& self, const slang::ast::ConcurrentAssertionStatement& stated) {
                // Not one whose action blocks are registers of the netlist.
                if (!actionRegisters_.contains(&stated)) actions(stated);
                self.visitDefault(stated);
              },
              [&](auto& self, const slang::ast::ImmediateAssertionStatement& stated) {
                actions(stated);
                self.visitDefault(stated);
              }));
            if (assigned) refused = "an output port that an action block assigns";
          }
          if (refused)
            reportUnsupportedError("Unsupported checker '" + std::string(checker.checker.name) +
                "' in module '" + moduleName + "': " + refused, getSourceRange(member));
        }
        // IEEE 1800-2017, 17.3: an output of a checker drives the variable or
        // the net connected to it as a continuous assignment does.
        for (const auto& connection :
             sym.as<slang::ast::CheckerInstanceSymbol>().getPortConnections()) {
          if (const auto* const* event = std::get_if<const TimingControl*>(&connection.actual);
              event && *event && losesCondition(**event)) {
            reportUnsupportedError("Unsupported checker '" + std::string(checker.checker.name) +
                "' in module '" + moduleName + "': an `iff` beside an argument that stands for a "
                "whole event", getSourceRange(**event));
          }
          if (connection.formal.kind != SymbolKind::FormalArgument) continue;
          const auto* const* bound = std::get_if<const Expression*>(&connection.actual);
          const Expression* actual = bound ? *bound : nullptr;
          if (actual && actual->kind == slang::ast::ExpressionKind::Assignment)
            actual = &actual->as<slang::ast::AssignmentExpression>().left();
          auto* net = getLoweredValueSymbolNet(
            design, connection.formal.as<slang::ast::ValueSymbol>());
          const auto bits = net ? collectBits(net) : std::vector<SNLBitNet*>{};
          std::vector<SNLBitNet*> driven;
          std::string reason;
          if (!actual) continue;
          const bool resolved = resolveAssignmentLHSBits(design, *actual, driven, &reason, true);
          // An element of an array of instances drives its part of the signal
          // (28.3.6, whose second example connects an output).
          if (const auto part = checkerOutputOffsets_.find(&connection.formal);
              part != checkerOutputOffsets_.end() && driven.size() >= part->second + bits.size()) {
            driven.erase(driven.begin(), driven.begin() + part->second);
            driven.resize(bits.size());
          }
          // The start value of a port is an initialization of its variable
          // (17.2). A latch has none in the netlist: it would be lost.
          if (connection.getOutputInitialExpr() &&
              std::any_of(bits.begin(), bits.end(), [](SNLBitNet* bit) {
                const auto terms = bit->getInstTerms();
                return std::any_of(terms.begin(), terms.end(), [](const SNLInstTerm* term) {
                  return term->getDirection() == SNLTerm::Direction::Output &&
                    NLDB0::isDLatch(term->getInstance()->getModel());
                });
              })) {
            reportUnsupportedError("Unsupported checker '" + std::string(checker.checker.name) +
                "' in module '" + moduleName + "': an output port with an initial value that an "
                "always_latch procedure assigns", getSourceRange(connection.formal));
          }
          // The connection is a continuous assignment of the port to what it
          // is connected to (IEEE 1800-2017, 17.3). One of another width
          // takes the low bits, or is filled with zeros, or with the sign
          // bit of a signed port (10.7).
          auto source = bits;
          const auto& formalType = connection.formal.as<slang::ast::ValueSymbol>().getType();
          if (resolved && !bits.empty() && driven.size() != bits.size() &&
              !checkerOutputOffsets_.contains(&connection.formal) &&
              formalType.isIntegral() && actual->type->isIntegral()) {
            source.resize(driven.size(), formalType.isSigned() ? bits.back() :
              getSingleBitNet(getConstNet(design, SNLNet::Type::Assign0)));
          }
          if (bits.empty() || !resolved || driven.size() != source.size()) {
            reportUnsupportedError("Unsupported checker '" + std::string(checker.checker.name) +
                "' in module '" + moduleName + "': an output port connected to what is not a "
                "packed variable or net of its width", getSourceRange(connection.formal));
            continue;
          }
          for (size_t bit = 0; bit < source.size(); ++bit)
            createAssignInstance(design, source[bit], driven[bit], getSourceRange(connection.formal));
        }
        validateLoweringCoverage(design, checker, moduleName, LoweringCoverageScope::GenerateBody);
        return true;
      }
      return false;
    };
    if (options_.preserveAssertions && visitCheckers(sym, checkerInstance)) continue;
    if (sym.kind == SymbolKind::StatementBlock) {
      if (options_.preserveAssertions)
        visitBlockCheckers(sym.as<slang::ast::StatementBlockSymbol>(), checkerInstance);
      continue;
    }

    if (sym.kind == SymbolKind::Net) {
      const auto& netSymbol = sym.as<slang::ast::NetSymbol>();
      if (netSymbol.getInitializer() &&
          !loweredNetInitializers_.contains(&netSymbol)) {
        // LCOV_EXCL_START
        // Parser-backed flows report unsupported net initializers during
        // continuous-assignment lowering; this remains a validation backstop.
        std::ostringstream reason;
        reason << "Unsupported net declaration initializer in "
               << getLoweringCoverageScopeLabel(coverageScope)
               << " of module '" << moduleName << "': '" << netSymbol.name
               << "' was not visited by continuous-assignment lowering";
        reportUnsupportedError(reason.str(), getSourceRange(netSymbol));
        continue;
        // LCOV_EXCL_STOP
      }
    }

    if (sym.kind == SymbolKind::Variable) {
      const auto& variableSymbol = sym.as<slang::ast::VariableSymbol>();
      if (variableSymbol.getInitializer() &&
          !variableSymbol.flags.has(slang::ast::VariableFlags::Const)) {
        if (loweredVariableInitializers_.contains(&variableSymbol)) {
          if (hasMixedInitializerDrivers(variableSymbol)) {
            reportUnsupportedError(
              "Unsupported variable declaration initializer with mixed drivers",
              getSourceRange(variableSymbol));
          }
          continue;
        }
        if (lowerNonStateVariableInitializer(design, variableSymbol)) continue;
        // A variable that is not built has no start value to give.
        const auto* holder = scope.getContainingInstance();
        // Only action blocks write the variable, and they run in a simulation
        // only (IEEE 1800-2017, 16.14.1): it stays without a driver, with any
        // value, as it does without a start value.
        if (holder && options_.preserveAssertions &&
            isWrittenByActionBlocksOnly(*holder, variableSymbol))
          continue;
        if (holder && options_.preserveAssertions &&
            !getLoweredValueSymbolNet(design, variableSymbol) &&
            getUnsupportedTypeReason(variableSymbol.getType()) &&
            (!isNamedOutsideActionBlocks(*holder, variableSymbol) ||
             variableSymbol.getType().isCovergroup()))
          continue;
        // An initializer on an otherwise unconnected variable has no
        // observable netlist behavior. This is a common lint idiom for
        // consuming intentionally unused inputs in a generate branch.
        // Keep rejecting initializers whose value is consumed because
        // those require the declaration's initial-time semantics.
        if (auto* net = getLoweredValueSymbolNet(design, variableSymbol)) {
          bool unconnected = true;
          for (auto* bit : net->getBits()) {
            if (!bit->getComponents().empty()) {
              unconnected = false;
              break;
            }
          }
          if (unconnected) {
            continue;
          }
        }
        std::ostringstream reason;
        reason << "Unsupported variable declaration initializer in "
               << getLoweringCoverageScopeLabel(coverageScope)
               << " of module '" << moduleName << "': '"
               << variableSymbol.name
               << "' requires initial-time procedural semantics";
        reportUnsupportedError(reason.str(), getSourceRange(variableSymbol));
        continue;
      }
    }

    if (isLoweredInCoverageScope(sym.kind, coverageScope) &&
        !visitCheckers(sym, [](const Symbol&) {})) {
      continue;
    }

    // An output of a checker is a variable of the checker.
    if (sym.kind == SymbolKind::FormalArgument &&
        sym.getParentScope()->asSymbol().kind == SymbolKind::CheckerInstanceBody) {
      continue;
    }

    // Unresolved instantiations are lowered to AutoBlackBox instances when
    // blackboxUnknownModules is enabled, so they are covered.
    if (sym.kind == SymbolKind::UninstantiatedDef and
        options_.blackboxUnknownModules) {
      continue;
    }

    std::ostringstream reason;
    reason << "Unsupported elaborated member in "
           << getLoweringCoverageScopeLabel(coverageScope)
           << " of module '" << moduleName << "': " << toString(sym.kind);
    if (!sym.name.empty()) {
      reason << " '" << sym.name << "'";
    }
    reportUnsupportedError(reason.str(), getSourceRange(sym));
  }
}

SNLRTLInfos* SNLSVConstructorImpl::getOrCreateRTLInfos(SNLDesignObject* designObject) const {
  if (!designObject) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* rtlInfos = designObject->getRTLInfos();
  if (!rtlInfos) {
    rtlInfos = SNLRTLInfos::create(designObject);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.rtlInfoCreateDesignObjectCalls;
    noteSVPerfProgress();
#endif
  }
  return rtlInfos;
}

// Retained metadata helper; current annotation paths set RTL info directly
// and no current caller invokes this overload.
// LCOV_EXCL_START
void SNLSVConstructorImpl::addRTLInfo(
  SNLRTLInfos* rtlInfos,
  const char* name,
  const std::string& value) const {
  if (!rtlInfos) {
    return; // LCOV_EXCL_LINE
  }
  rtlInfos->setInfo(NLName(name), value);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  ++svPerfReport_.rtlInfoSetCalls;
  noteSVPerfProgress();
#endif
}
// LCOV_EXCL_STOP

void SNLSVConstructorImpl::cloneRTLInfos(
  const SNLDesignObject* from,
  SNLDesignObject* to) const {
  if (!from || !to) {
    return; // LCOV_EXCL_LINE
  }
  auto* fromInfos = from->getRTLInfos();
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  ++svPerfReport_.rtlInfoCloneCalls;
  svPerfReport_.rtlInfoClonedEntries +=
    (fromInfos->hasSourceLoc() ? 5 : 0) + fromInfos->getInfos().size();
  noteSVPerfProgress();
  const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.cloneRTLInfosDuration);
#endif
  auto* toInfos = to->getRTLInfos();
  if (!toInfos) {
    toInfos = SNLRTLInfos::create(to);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.rtlInfoCreateDesignObjectCalls;
    noteSVPerfProgress();
#endif
  }
  toInfos->cloneInfos(*fromInfos);
  cloneLiveASTLink(from, to);
}

void SNLSVConstructorImpl::annotateSourceInfo(
  NLObject* object,
  const std::optional<slang::SourceRange>& maybeRange,
  bool declaration) const {
  auto sourceInfo = getSourceInfo(maybeRange);
  if (!sourceInfo) {
    return; // LCOV_EXCL_LINE
  }
  if (auto* design = dynamic_cast<SNLDesign*>(object)) {
    annotateSourceInfo(design, *sourceInfo, declaration);
    return;
  }
  if (auto* designObject = dynamic_cast<SNLDesignObject*>(object)) {
    annotateSourceInfo(designObject, *sourceInfo, declaration);
  }
}
}  // namespace naja::NL::svconstructor
