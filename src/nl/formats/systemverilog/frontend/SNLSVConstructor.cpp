// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

#include "slang/syntax/SyntaxVisitor.h"

namespace naja::NL {

using namespace svconstructor;

namespace {
// Convenience cache for getLatest(): which NLDB, if any, most recently had
// a link stored. Just a hint about *where to look* -- SNLSVLiveASTLinkProperty
// (attached directly to that NLDB) is the actual source of truth. Reset to
// nullptr by SNLSVLiveASTLinkProperty::preDestroy() whenever the NLDB it
// points at is destroyed, so it can never point at freed memory: even if
// that reset were somehow missed, looking it up goes through the live
// object's own (correctly life-cycled) property list, not a disconnected
// map that could hold a stale, mismatched entry.
NLDB*& latestLiveASTLinkDB() {
  static NLDB* db = nullptr;
  return db;
}

const SNLSVLiveASTLink::Objects& emptyLiveASTLinkObjects() {
  static const SNLSVLiveASTLink::Objects objects;
  return objects;
}

NLDB* getObjectDB(const NLObject* object) {
  if (!object) {
    return nullptr;
  }
  if (auto* db = dynamic_cast<const NLDB*>(object)) {
    return const_cast<NLDB*>(db);
  }
  if (auto* design = dynamic_cast<const SNLDesign*>(object)) {
    return design->getDB();
  }
  if (auto* designObject = dynamic_cast<const SNLDesignObject*>(object)) {
    return designObject->getDB();
  }
  return nullptr;
}
}  // namespace

SNLSVLiveASTLink::~SNLSVLiveASTLink() = default;

void SNLSVLiveASTLink::bind(NLObject* object, const slang::ast::Symbol& symbol) {
  if (!object) {
    return;
  }
  auto existing = symbolByObject_.find(object);
  if (existing != symbolByObject_.end()) {
    if (existing->second == &symbol) {
      return;
    }
    auto oldObjects = objectsBySymbol_.find(existing->second);
    if (oldObjects != objectsBySymbol_.end()) {
      auto& objects = oldObjects->second;
      objects.erase(std::remove(objects.begin(), objects.end(), object), objects.end());
      if (objects.empty()) {
        objectsBySymbol_.erase(oldObjects);
      }
    }
  }
  symbolByObject_[object] = &symbol;
  auto& objects = objectsBySymbol_[&symbol];
  if (std::find(objects.begin(), objects.end(), object) == objects.end()) {
    objects.push_back(object);
  }
}

void SNLSVLiveASTLink::unbind(NLObject* object) {
  const auto found = symbolByObject_.find(object);
  if (found == symbolByObject_.end()) return;
  const auto symbols = objectsBySymbol_.find(found->second);
  if (symbols != objectsBySymbol_.end()) {
    auto& objects = symbols->second;
    objects.erase(std::remove(objects.begin(), objects.end(), object), objects.end());
    if (objects.empty()) objectsBySymbol_.erase(symbols);
  }
  symbolByObject_.erase(found);
}

const slang::ast::Symbol* SNLSVLiveASTLink::getSymbol(const NLObject* object) const {
  auto found = symbolByObject_.find(object);
  if (found == symbolByObject_.end()) {
    return nullptr;
  }
  return found->second;
}

const SNLSVLiveASTLink::Objects&
SNLSVLiveASTLink::getObjects(const slang::ast::Symbol* symbol) const {
  auto found = objectsBySymbol_.find(symbol);
  if (found == objectsBySymbol_.end()) {
    return emptyLiveASTLinkObjects();
  }
  return found->second;
}

bool SNLSVLiveASTLink::hasSymbol(const slang::ast::Symbol* symbol) const {
  return objectsBySymbol_.find(symbol) != objectsBySymbol_.end();
}

SNLSVLiveASTLinkProperty::SNLSVLiveASTLinkProperty(std::unique_ptr<SNLSVLiveASTLink> link):
  super(),
  link_(std::move(link))
{}

SNLSVLiveASTLinkProperty* SNLSVLiveASTLinkProperty::create(
  NLDB* db, std::unique_ptr<SNLSVLiveASTLink> link) {
  super::preCreate(db, Name);
  auto* property = new SNLSVLiveASTLinkProperty(std::move(link));
  property->postCreate(db);
  return property;
}

void SNLSVLiveASTLinkProperty::preDestroy() {
  if (latestLiveASTLinkDB() == getOwner()) {
    latestLiveASTLinkDB() = nullptr;
  }
  super::preDestroy();
}

void SNLSVLiveASTLinkRegistry::clear(NLDB* db) {
  if (!db) {
    return;
  }
  if (auto* property = dynamic_cast<SNLSVLiveASTLinkProperty*>(
        db->getProperty(SNLSVLiveASTLinkProperty::Name))) {
    property->destroy();
  }
}

void SNLSVLiveASTLinkRegistry::clearAll() {
  auto* universe = NLUniverse::get();
  if (!universe) {
    return;
  }
  // Snapshot first: destroying a property while iterating getDBs() would
  // invalidate that collection's underlying iterator.
  std::vector<NLDB*> dbs;
  for (auto* db : universe->getDBs()) {
    dbs.push_back(db);
  }
  for (auto* db : dbs) {
    clear(db);
  }
}

void SNLSVLiveASTLinkRegistry::store(NLDB* db, std::unique_ptr<SNLSVLiveASTLink> link) {
  if (!db) {
    return;
  }
  clear(db);  // a property named SNLSVLiveASTLinkProperty::Name may already exist on db
  if (!link) {
    return;
  }
  SNLSVLiveASTLinkProperty::create(db, std::move(link));
  latestLiveASTLinkDB() = db;
}

const SNLSVLiveASTLink* SNLSVLiveASTLinkRegistry::get(NLDB* db) {
  if (!db) {
    return nullptr;
  }
  if (auto* property = dynamic_cast<SNLSVLiveASTLinkProperty*>(
        db->getProperty(SNLSVLiveASTLinkProperty::Name))) {
    return property->getLink();
  }
  return nullptr;
}

const SNLSVLiveASTLink* SNLSVLiveASTLinkRegistry::getLatest() {
  return get(latestLiveASTLinkDB());
}

const SNLSVLiveASTLink* SNLSVLiveASTLinkRegistry::findForObject(const NLObject* object) {
  if (auto* db = getObjectDB(object)) {
    return get(db);
  }
  return nullptr;
}

const SNLSVLiveASTLink* SNLSVLiveASTLinkRegistry::findForSymbol(
  const slang::ast::Symbol* symbol) {
  if (!symbol) {
    return nullptr;
  }
  auto* universe = NLUniverse::get();
  if (!universe) {
    return nullptr;
  }
  for (auto* db : universe->getDBs()) {
    if (const auto* link = get(db)) {
      if (link->hasSymbol(symbol)) {
        return link;
      }
    }
  }
  return nullptr;
}

}  // namespace naja::NL

namespace naja::NL::svconstructor {

SNLSVConstructorImpl::SNLSVConstructorImpl(
  NLLibrary* library,
  const SNLSVConstructor::ConstructOptions& options,
  NajaProgressReporter* progress):
  library_(library),
  progress_(progress),
  options_(options),
  liveASTLink_(options.keepASTLink ? std::make_unique<SNLSVLiveASTLink>() : nullptr)
{}

void SNLSVConstructorImpl::construct(const SNLSVConstructor::Paths& paths) {
  if (!library_) {
    throw SNLSVInternalError("SNLSVConstructor requires a valid NLLibrary");
  }
  SNLSVLiveASTLinkRegistry::clear(library_->getDB());
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  initializeSVPerfReport(paths);
  const auto perfReportGuard = slang::ScopeGuard([&]() {
    finalizeSVPerfReport();
  });
#endif

  driverAnalysis_.reset();
  loweredCombinationalBlocks_.clear();
  driver_.reset();
  syntaxTrees_.clear();
  warnings_.clear();
  emittedWarnings_.clear();
  loggedWarningCodes_.clear();
  unsupportedElements_.clear();
  unsupportedElementDetails_.clear();
  unsupportedWarnings_.clear();
  emittedUnsupportedWarnings_.clear();
  reportSections_.clear();
  slangSeverityCounts_.clear();
  slangDiagnosticCount_ = 0;
  elaborationWarningCount_ = 0;
  unsupportedWarningCount_ = 0;
  unsupportedErrorCount_ = 0;
  elaborationWarningCodes_.clear();
  unsupportedWarningCodes_.clear();
  unsupportedErrorCodes_.clear();
  warningPolicyNoticeEmitted_ = false;
  diagnosticsReportFinalized_ = false;
  warnedUninferredMemorySymbols_.clear();
  handledInitialBlocks_.clear();
  resolvedEventControls_.clear();
  waitedClockingBlocks_.clear();
  eventControlReads_.clear();
  clockingBlocks_.clear();
  clockingSamples_.clear();
  waitingRegisters_.clear();
  conditionedRegisters_.clear();
  conditionalLists_.clear();
  clockingConditions_.clear();
  moduleBodies_.clear();
  waitingBlocks_.clear();
  checkerNets_.clear();
  endPointReads_.clear();
  actionRegisters_.clear();
  controlsAssertions_.reset();
  currentReads_.clear();
  checkerOutputOffsets_.clear();
  ownSymbolNames_.clear();
  sharedSymbolNames_.clear();
  readMemoryImages_.clear();
  readValueSymbols_.reset();
  unpackedValuesReadByPath_.reset();
  loweredNetInitializers_.clear();
  loweredVariableInitializers_.clear();
  inlinedCallNets_.clear();
  bitVectorExpressionCache_.clear();
  dynamicElementSelectCache_.clear();
  gateOutputCache_.clear();
  anonymousAssignAliasCandidates_.clear();
  initializeDiagnosticsReport();
  const auto diagnosticsReportGuard = slang::ScopeGuard([&]() {
    if (!diagnosticsReportFinalized_) {
      try {
        finalizeDiagnosticsReport(false, "unknown non-std exception");
      } catch (...) {
      }
    }
  });
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot(true);
#endif
  try {
    {
      NajaPerf::Scope scope("SNLSVConstructorImpl::constructWithSlangDriver");
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "parse");
      const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.parseDuration);
#endif
      if (progress_) progress_->begin("parse");
      constructWithSlangDriver(paths);
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif

    connectCheckerArrays();
    if (const auto* sourceManager = compilation_->getSourceManager()) {
      recordSlangDiagnostics(getStructuredDiagnostics(
        *sourceManager, compilation_->getAllDiagnostics()));
    }
    if (auto failure = getCompilationFailureDetails(
          *compilation_, options_.blackboxUnknownModules)) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "diagnostics_report");
      const SVPerfScopedTimer timer(
        svPerfReport_,
        svPerfReport_.diagnosticsReportDuration);
#endif
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      if (svPerfReport_.failureReason.empty()) {
        svPerfReport_.failureReason = failure->reason;
      }
#endif
      throw SNLSVSyntaxError(failure->reason, std::move(failure->diagnostics));
    }

    const auto& root = compilation_->getRoot();
    if (progress_) { progress_->finish(); progress_->begin("construct"); }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    svPerfReport_.topInstanceCount = root.topInstances.size();
#endif
    {
      NajaPerf::Scope scope("SNLSVConstructorImpl::buildTopDesigns");
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "build_top_designs");
      const SVPerfScopedTimer timer(
        svPerfReport_,
        svPerfReport_.buildTopDesignsDuration);
#endif
      for (const auto* top : root.topInstances) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        const SVPerfProgressLabelGuard topProgress(
          svPerfReport_,
          svPerfReport_.currentTopInstance,
          std::string(top->body.getDefinition().name));
        ++svPerfReport_.topInstanceBuildsStarted;
        noteSVPerfProgress();
#endif
        buildDesign(top->body, true);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        ++svPerfReport_.topInstanceBuildsCompleted;
        maybeWriteSVPerfReportSnapshot();
#endif
      }
    }
    connectUpperFormalReferences();
    checkClockingBlocks();
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif

    SNLHDLSpecialization::finalizeNames(library_);

    // Expression lowering caches can retain pointers to compiler-generated
    // nets. No construction path consults them after all top designs have
    // been built, so release them before deleting redundant alias nets.
    bitVectorExpressionCache_.clear();
    dynamicElementSelectCache_.clear();
    gateOutputCache_.clear();
    equalitySelectorsByNet_.clear();
    collapseAnonymousAssignAliases();
    std::set<SNLDesign*, SNLDesign::PointerLess> loweredDesigns;
    for (const auto& [body, design] : bodyToDesign_) {
      loweredDesigns.insert(design);
    }
    for (auto* design : loweredDesigns) {
      SNLUtils::mergeRepeatedMuxSelections(design);
      warnUndrivenInlinedCallNets(design);
    }
    for (auto* design : library_->getSNLDesigns()) {
      NLDB0::registerMemoryReads(design, [this](SNLInstance* from, SNLInstance* to) {
        if (!liveASTLink_) return;
        if (NLDB0::isMemory(from->getModel())) cloneLiveASTLink(from, to);
        liveASTLink_->unbind(from);
      });
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif

    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "dump_elaborated_ast");
      const SVPerfScopedTimer timer(
        svPerfReport_,
        svPerfReport_.elaboratedASTDumpDuration);
#endif
      dumpElaboratedASTJson(root);
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif

    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "diagnostics_report");
      const SVPerfScopedTimer timer(
        svPerfReport_,
        svPerfReport_.diagnosticsReportDuration);
#endif
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif

    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      const SVPerfProgressLabelGuard progress(
        svPerfReport_,
        svPerfReport_.currentPhase,
        "unsupported_check");
      const SVPerfScopedTimer timer(
        svPerfReport_,
        svPerfReport_.unsupportedCheckDuration);
#endif
      throwIfUnsupportedElements();
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    maybeWriteSVPerfReportSnapshot();
#endif
    persistLiveASTLink();
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    svPerfReport_.success = true;
#endif
    finalizeDiagnosticsReport(true, {});
  } catch (const std::exception& e) {
    SNLHDLSpecialization::finalizeNames(library_);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    if (svPerfReport_.failureReason.empty()) {
      svPerfReport_.failureReason = e.what();
    }
#endif
    if (!diagnosticsReportFinalized_) {
      finalizeDiagnosticsReport(false, e.what());
    }
    throw;
  } catch (...) { // LCOV_EXCL_LINE
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    if (svPerfReport_.failureReason.empty()) {
      svPerfReport_.failureReason = "unknown non-std exception";
    }
#endif
    if (!diagnosticsReportFinalized_) { // LCOV_EXCL_LINE
      finalizeDiagnosticsReport(false, "unknown non-std exception"); // LCOV_EXCL_LINE
    } // LCOV_EXCL_LINE
    throw; // LCOV_EXCL_LINE
  }
}

void SNLSVConstructorImpl::constructWithSlangDriver(const SNLSVConstructor::Paths& paths) {
  driver_ = std::make_unique<slang::driver::Driver>();
  auto& driver = *driver_;
  driver.addStandardArgs();

  std::vector<std::string> args;
  args.reserve(
    paths.size() + 8 + options_.preprocessorDefines.size() +
    options_.suppressWarnings.size());
  args.emplace_back("snl_sv_constructor");
  args.emplace_back("--translate-off-format");
  args.emplace_back("pragma,translate_off,translate_on");
  args.emplace_back("--translate-off-format");
  args.emplace_back("synthesis,translate_off,translate_on");
  args.emplace_back("--translate-off-format");
  args.emplace_back("synopsys,translate_off,translate_on");
  for (const auto& define : options_.preprocessorDefines) {
    args.emplace_back("-D" + define);
  }
  for (const auto& w : options_.suppressWarnings) {
    args.emplace_back("-Wno-" + w);
  }
  for (const auto& [frontend, arguments] : options_.frontendOptions) {
    if (frontend != "slang") {
      throw SNLSVSyntaxError("Options supplied for unavailable SystemVerilog frontend: " + frontend, {});
    }
    for (const auto& arg : arguments) {
      if (arg.empty() || arg.find('\0') != std::string::npos) {
        throw SNLSVSyntaxError("frontendOptions argument tokens must be nonempty and contain no NUL bytes", {});
      }
      args.push_back(arg);
    }
  }
  for (const auto& path : paths) {
    args.emplace_back(path.string());
  }

  std::vector<const char*> argv;
  argv.reserve(args.size());
  for (const auto& arg : args) {
    argv.push_back(arg.c_str());
  }

  bool parsed = driver.parseCommandLine(static_cast<int>(argv.size()), argv.data()) &&
                driver.processOptions();
  if (parsed) {
    assignGzipSources(driver);
    parsed = driver.parseAllSources();
  }
  if (!parsed) {
    if (auto failure = getDriverFailureDetails(driver)) {
      recordSlangDiagnostics(failure->diagnostics);
      throw SNLSVSyntaxError(failure->reason, std::move(failure->diagnostics));
    }
    throw SNLSVSyntaxError("SystemVerilog compilation failed", {});
  }

  for (const auto& tree : driver.syntaxTrees) {
    syntaxTrees_.push_back(tree);
  }
  // Preserve driver-resolved compilation options from command files
  // (for example: --top, -G parameter overrides, library maps).
  if (progress_) { progress_->finish(); progress_->begin("elaborate"); }
  compilation_ = driver.createCompilation();
  primitives_ = std::make_unique<SNLHDLPrimitives>(library_->getDB());
  std::set<std::string> definitions;
  for (const auto* definition : compilation_->getDefinitions())
    definitions.emplace(definition->name);
  for (auto* model : primitives_->models()) {
    const auto name = model->getName().getString();
    if (!definitions.insert(name).second) continue;
    // Always escape identifiers, including SV keywords and Liberty punctuation.
    const auto identifier = [](const std::string& value) {
      if (value.empty() || value.find_first_of(" \t\r\n") != std::string::npos)
        throw NLException("unrepresentable SystemVerilog primitive identifier: " + value);
      return "\\" + value + " ";
    };
    std::ostringstream source;
    source << "module " << identifier(name) << "(";
    bool first = true;
    for (auto* term : model->getTerms()) {
      if (!dynamic_cast<SNLScalarTerm*>(term) && !dynamic_cast<SNLBusTerm*>(term))
        continue; // Referenced unsupported interfaces are rejected by buildDesign.
      if (!first) source << ", ";
      first = false;
      source << (term->getDirection() == SNLTerm::Direction::Input ? "input wire " :
                 term->getDirection() == SNLTerm::Direction::Output ? "output wire " : "inout wire ");
      if (auto* bus = dynamic_cast<SNLBusTerm*>(term))
        source << "[" << bus->getMSB() << ":" << bus->getLSB() << "] ";
      source << identifier(term->getName().getString());
    }
    source << "); endmodule\n";
    auto tree = slang::syntax::SyntaxTree::fromText(
      source.str(), driver.sourceManager, "<naja-primitive:" + name + ">");
    tree->isLibraryUnit = true;
    primitiveTrees_.insert(tree.get());
    syntaxTrees_.push_back(tree);
    compilation_->addSyntaxTree(tree);
  }
}

void SNLSVConstructorImpl::bindLiveASTLink(NLObject* object, const Symbol& symbol) {
  if (liveASTLink_) {
    liveASTLink_->bind(object, symbol);
  }
}

void SNLSVConstructorImpl::cloneLiveASTLink(const NLObject* from, NLObject* to) const {
  if (!liveASTLink_ || !from || !to) {
    return;
  }
  if (auto* symbol = liveASTLink_->getSymbol(from)) {
    liveASTLink_->bind(to, *symbol);
  }
}

void SNLSVConstructorImpl::persistLiveASTLink() {
  if (!liveASTLink_) {
    return;
  }
  liveASTLink_->driver_ = std::move(driver_);
  liveASTLink_->compilation_ = std::move(compilation_);
  liveASTLink_->syntaxTrees_ = std::move(syntaxTrees_);
  SNLSVLiveASTLinkRegistry::store(library_->getDB(), std::move(liveASTLink_));
}

std::string SNLSVConstructorImpl::specializationType(const Type& type) {
  slang::ast::TypePrinter printer;
  printer.options.skipScopedTypeNames = true;
  printer.options.elideScopeNames = true;
  printer.options.fullEnumType = true;
  printer.append(type.getCanonicalType());
  return printer.toString();
}

std::string SNLSVConstructorImpl::nominalTypeIdentity(const Type& type) {
  const auto& canonical = type.getCanonicalType();
  if (const auto* element = canonical.getArrayElementType()) return nominalTypeIdentity(*element);
  if (!canonical.isEnum() && !canonical.isStruct() && !canonical.isUnion()) return {};
  const auto* scope = canonical.getParentScope();
  std::string identity = scope ? scope->asSymbol().getLexicalPath() : std::string{};
  for (auto* syntax = canonical.getSyntax(); syntax; syntax = syntax->parent) {
    if (syntax->kind == slang::syntax::SyntaxKind::TypedefDeclaration)
      return identity + "::" + std::string(syntax->as<slang::syntax::TypedefDeclarationSyntax>().name.valueText());
    if (syntax->kind == slang::syntax::SyntaxKind::TypeAssignment)
      return identity + "::" + std::string(syntax->as<slang::syntax::TypeAssignmentSyntax>().name.valueText());
  }
  return identity;
}

std::vector<SNLHDLParameter> SNLSVConstructorImpl::specializationParameters(const InstanceBodySymbol& body) {
  const auto& definition = body.getDefinition();
  const InstanceBodySymbol* defaults = nullptr;
  if (std::all_of(definition.parameters.begin(), definition.parameters.end(),
      [](const auto& parameter) { return parameter.hasDefault(); })) {
    auto [it, inserted] = defaultParameterBodies_.try_emplace(&definition, nullptr);
    if (inserted) it->second = &InstanceSymbol::createDefault(*compilation_, definition).body;
    defaults = it->second;
  }
  std::vector<SNLHDLParameter> result;
  const auto parameters = body.getParameters();
  const auto defaultParameters = defaults ? defaults->getParameters() : decltype(parameters){};
  for (size_t i = 0; i < parameters.size(); ++i) {
    const auto& parameter = *parameters[i];
    if (parameter.isLocalParam()) continue;
    const auto& symbol = parameter.symbol;
    SNLHDLParameter record;
    record.name = std::string(symbol.name);
    if (symbol.kind == SymbolKind::TypeParameter) {
      const auto& type = symbol.as<slang::ast::TypeParameterSymbol>().targetType.getType();
      const auto canonical = specializationType(type);
      record.literal = type.isUnpackedArray() && type.kind == SymbolKind::TypeAlias ? type.toString() : canonical;
      record.identity = "type:" + nominalTypeIdentity(type) + ":" + canonical;
      if (i < defaultParameters.size()) {
        const auto& defaultType = defaultParameters[i]->symbol.as<slang::ast::TypeParameterSymbol>().targetType.getType();
        record.isDefault = type.isMatching(defaultType) || record.identity ==
            "type:" + nominalTypeIdentity(defaultType) + ":" + specializationType(defaultType);
      }
    } else {
      const auto& valueSymbol = symbol.as<slang::ast::ParameterSymbol>();
      const auto& value = valueSymbol.getValue();
      const auto& type = valueSymbol.getType();
      record.literal = value.toString(slang::SVInt::MAX_BITS, true, true);
      record.identity = specializationType(type) + ":" + record.literal;
      if (i < defaultParameters.size()) {
        const auto& defaultSymbol = defaultParameters[i]->symbol.as<slang::ast::ParameterSymbol>();
        record.isDefault = specializationType(type) == specializationType(defaultSymbol.getType()) &&
            value == defaultSymbol.getValue();
      }
      if (type.isEnum()) {
        for (const auto& literal : type.getCanonicalType().as<slang::ast::EnumType>().values()) {
          if (literal.getValue() == value) {
            record.nameValue = std::string(literal.name);
            record.literal = std::string(literal.name);
            const auto* scope = literal.getParentScope();
            if (scope && scope->asSymbol().kind == SymbolKind::EnumType)
              scope = scope->asSymbol().getParentScope();
            if (scope && (scope->asSymbol().kind == SymbolKind::Package ||
                scope->asSymbol().kind == SymbolKind::ClassType))
              record.literal = scope->asSymbol().getHierarchicalPath() + "::" + record.literal;
            break;
          }
        }
      } else if (value.isString()) {
        const auto readableString = SNLHDLSpecialization::identifierValue(value.str());
        if (readableString == value.str()) record.nameValue = readableString;
        // ConstantValue's display formatter does not escape source strings.
        record.literal = "\"";
        for (unsigned char c : value.str()) {
          if (c == '\\' || c == '"') record.literal += '\\';
          if (c == '\n') record.literal += "\\n";
          else if (c == '\r') record.literal += "\\r";
          else if (c == '\t') record.literal += "\\t";
          else if (c < 32 || c >= 127) {
            record.literal += '\\';
            record.literal += char('0' + ((c >> 6) & 7));
            record.literal += char('0' + ((c >> 3) & 7));
            record.literal += char('0' + (c & 7));
          } else record.literal += c;
        }
        record.literal += '"';
        record.identity = specializationType(type) + ":" + record.literal;
      } else if (value.isReal() || value.isShortReal()) {
        record.nameValue = SNLHDLSpecialization::integerValue(record.literal);
      } else if (value.isInteger() && (type.isPredefinedInteger() || type.isSimpleBitVector())) {
        const auto& integer = value.integer();
        const auto* declared = valueSymbol.getDeclaredType()->getTypeSyntax();
        const bool inferredInteger = declared && declared->kind == slang::syntax::SyntaxKind::ImplicitType &&
            declared->as<slang::syntax::ImplicitTypeSyntax>().dimensions.empty() && integer.isSigned();
        if ((type.isPredefinedInteger() || inferredInteger) && !integer.hasUnknown()) {
          record.literal = integer.toString(slang::LiteralBase::Decimal, false);
          record.nameValue = SNLHDLSpecialization::integerValue(record.literal);
        } else {
          std::string bits;
          for (auto bit = integer.getBitWidth(); bit > 0; --bit) bits += integer[int32_t(bit - 1)].toChar();
          const auto component = SNLHDLSpecialization::bitValue(bits, type.isScalar());
          record.nameValue = component;
          const auto width = std::to_string(integer.getBitWidth());
          if (integer.hasUnknown() || bits.size() == 1)
            record.literal = width + (integer.isSigned() ? "'sb" : "'b") + bits;
          else record.literal = width + (integer.isSigned() ? "'sh" : "'h") + component.substr(1);
        }
      }
    }
    result.push_back(std::move(record));
  }
  return result;
}

std::string SNLSVConstructorImpl::specializationContext(const InstanceBodySymbol& body) {
  // Interface bindings are implicit type/alias parameters. Slang's ordinary
  // module parameter comparison does not cover them.
  std::string context;
  std::unordered_map<const Symbol*, size_t> aliases;
  const auto append = [&](const std::string& value) {
    context += std::to_string(value.size()) + ":" + value;
  };
  for (const auto* symbol : body.getPortList()) {
    if (symbol->kind != SymbolKind::InterfacePort) continue;
    const auto& port = symbol->as<slang::ast::InterfacePortSymbol>();
    append(std::string(port.name));
    const auto [connected, modport] = port.getConnection();
    if (modport) append(std::string(modport->name));
    const auto describe = [&](const auto& self, const Symbol* connection) -> void {
      if (!connection) return;
      if (connection->kind == SymbolKind::InstanceArray) {
        const auto& array = connection->as<slang::ast::InstanceArraySymbol>();
        append(array.range.toString());
        for (const auto* element : array.elements) self(self, element);
      } else if (connection->kind == SymbolKind::Instance) {
        const auto& instance = connection->as<InstanceSymbol>();
        append(std::string(instance.getDefinition().name));
        append(SNLHDLSpecialization::signature(specializationParameters(instance.body)));
      }
    };
    describe(describe, connected);
    visitInterfacePortSignals(port, [&](const std::string& name,
        const slang::ast::ModportPortSymbol& member) {
      append(name);
      append(specializationType(member.getType()));
      append(std::to_string(int(member.direction)));
      const auto [it, inserted] = aliases.try_emplace(member.internalSymbol, aliases.size());
      append(std::to_string(it->second));
    });
  }
  return context;
}

SNLDesign* SNLSVConstructorImpl::buildDesign(const InstanceBodySymbol& body, bool isTop) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  ++svPerfReport_.buildDesignCalls;
  noteSVPerfProgress();
  const auto buildDesignProgressGuard = slang::ScopeGuard([&]() {
    ++svPerfReport_.buildDesignReturns;
    noteSVPerfProgress();
  });
#endif
  const auto& definition = body.getDefinition();
  std::string defName(definition.name);
  if (progress_) progress_->advance(defName);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  const SVPerfBuildDesignStackGuard buildDesignStackGuard(svPerfReport_, defName);
  const auto makePerfScopeName = [&](const char* phase) {
    return std::string("SNLSVConstructorImpl::") + phase + "(" + defName + ")";
  };
#endif
  if (primitives_) {
    if (auto* primitive = primitives_->find(defName)) {
      SNLHDLPrimitives::validateInterface(primitive);
      if (!definition.parameters.empty())
        throw NLException("primitive parameter declarations/overrides are unsupported: " + defName);
      const auto* syntax = definition.getSyntax();
      if (!syntax || syntax->kind != slang::syntax::SyntaxKind::ModuleDeclaration)
        throw NLException("unsupported primitive HDL definition: " + defName);
      for (const auto* member : syntax->as<slang::syntax::ModuleDeclarationSyntax>().members) {
        if (member->kind != slang::syntax::SyntaxKind::PortDeclaration &&
            member->kind != slang::syntax::SyntaxKind::EmptyMember)
          throw NLException("behavioral HDL definition conflicts with primitive: " + defName);
      }
      size_t portCount = 0;
      for (const auto* symbol : body.getPortList()) {
        if (symbol->kind != SymbolKind::Port)
          throw NLException("unsupported primitive port: " + defName);
        const auto& port = symbol->as<slang::ast::PortSymbol>();
        auto* term = primitive->getTerm(NLName(std::string(port.name)));
        const auto direction = toSNLDirection(port.direction);
        if (!term || !direction || term->getDirection() != *direction ||
            port.getType().getBitWidth() != term->getWidth())
          throw NLException("primitive HDL port mismatch: " + defName + "." + std::string(port.name));
        const auto range = getRangeFromType(port.getType());
        const auto* bus = dynamic_cast<SNLBusTerm*>(term);
        if ((bus && (!range || range->left != bus->getMSB() || range->right != bus->getLSB())) ||
            (!bus && !port.getType().isScalar()))
          throw NLException("primitive HDL port bounds mismatch: " + defName + "." + std::string(port.name));
        ++portCount;
      }
      if (portCount != primitive->getTerms().size())
        throw NLException("primitive HDL interface mismatch: " + defName);
      bodyToDesign_[&body] = primitive;
      return primitive;
    }
  }
  auto existingIt = bodyToDesign_.find(&body);
  if (existingIt != bodyToDesign_.end()) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.buildDesignCacheHits;
    noteSVPerfProgress();
#endif
    return existingIt->second;
  }
  auto& representativeBodies = representativeBodiesByDefinition_[&definition];
  const bool hasInterfacePorts = std::any_of(
    body.getPortList().begin(), body.getPortList().end(),
    [](const Symbol* port) { return port->kind == SymbolKind::InterfacePort; });
  // hasSameType compares module parameters, not the types or aliasing of
  // connected interfaces. Only Slang's canonical-body cache covers those.
  for (const auto* representativeBody : representativeBodies) {
    if (hasInterfacePorts) {
      break;
    }
    if (!representativeBody || !representativeBody->hasSameType(body)) {
      continue;
    }
    auto representativeIt = bodyToDesign_.find(representativeBody);
    if (representativeIt == bodyToDesign_.end()) {
      continue; // LCOV_EXCL_LINE
    }
    bodyToDesign_[&body] = representativeIt->second;
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.buildDesignCacheHits;
    noteSVPerfProgress();
#endif
    return representativeIt->second;
  }

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  const SVPerfScopedTimer designTimer(svPerfReport_, svPerfReport_.buildDesignDuration);
  const SVPerfBuildDesignTimer buildDesignTimer(svPerfReport_, defName);
  NajaPerf::Scope buildDesignScope(makePerfScopeName("buildDesign"));
  const SVPerfProgressLabelGuard buildStep(
    svPerfReport_,
    svPerfReport_.currentLoweringStep,
    "build_design");
#endif
  auto savedInferredMemories = std::move(inferredMemories_);
  auto savedInferredMemoryByStateSymbol = std::move(inferredMemoryByStateSymbol_);
  auto savedInferredMemoryCombBlocks = std::move(inferredMemoryCombBlocks_);
  auto savedInferredMemorySequentialBlocks = std::move(inferredMemorySequentialBlocks_);
  inferredMemories_.clear();
  inferredMemoryByStateSymbol_.clear();
  inferredMemoryCombBlocks_.clear();
  inferredMemorySequentialBlocks_.clear();
  const auto inferredMemoryStateGuard = slang::ScopeGuard([&]() {
    inferredMemories_ = std::move(savedInferredMemories);
    inferredMemoryByStateSymbol_ = std::move(savedInferredMemoryByStateSymbol);
    inferredMemoryCombBlocks_ = std::move(savedInferredMemoryCombBlocks);
    inferredMemorySequentialBlocks_ = std::move(savedInferredMemorySequentialBlocks);
  });

  const auto parameters = specializationParameters(body);
  const auto context = specializationContext(body);
  std::set<std::string> sourceNames;
  for (const auto* symbol : compilation_->getDefinitions()) sourceNames.emplace(symbol->name);
  const auto name = SNLHDLSpecialization::name(library_, defName, parameters, sourceNames, context, isTop);
  if (auto* existing = library_->getSNLDesign(NLName(name)); existing && hasInterfacePorts) {
    bodyToDesign_[&body] = existing;
    representativeBodies.push_back(&body);
    return existing;
  }
  auto design = SNLDesign::create(library_, NLName(name));
  SNLHDLSpecialization::annotate(design, defName, parameters, context);
  bodyToDesign_[&body] = design;
  builtFrom_[design] = &body;
  representativeBodies.push_back(&body);
  annotateSourceInfo(design, getSourceRange(definition), true);
  bindLiveASTLink(design, body);

  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("createTerms"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "create_terms");
    ++svPerfReport_.createTermsCalls;
    const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.createTermsDuration);
#endif
    createTerms(design, body);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  MemoryWriterCensus memoryWriters;
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("inferMemories"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "infer_memories");
#endif
    // Infer memories before materializing variables so successfully
    // inferred unpacked arrays never expand into a raw SNL bit net.
    inferMemories(design, body, memoryWriters);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("createNets"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "create_nets");
    ++svPerfReport_.createNetsCalls;
    const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.createNetsDuration);
#endif
    createNets(design, body);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("connectTermsToNets"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "connect_terms_to_nets");
    ++svPerfReport_.connectTermsToNetsCalls;
    const SVPerfScopedTimer timer(
      svPerfReport_,
      svPerfReport_.connectTermsToNetsDuration);
#endif
    connectTermsToNets(design);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("prepareInferredMemories"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "prepare_inferred_memories");
#endif
    if (!validateMemoryWriters(design, memoryWriters)) {
      // Validation runs before any behavioral lowering. Remove internal
      // nets as well, leaving a port-only model for the entire module.
      std::vector<SNLNet*> nets;
      for (auto* net : design->getNets()) nets.push_back(net);
      for (auto* net : nets) net->destroy();
      design->setType(SNLDesign::Type::UserBlackBox);
      return design;
    }
    prepareInferredMemories(design);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("createContinuousAssigns"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "create_continuous_assigns");
    ++svPerfReport_.createContinuousAssignsCalls;
    const SVPerfScopedTimer timer(
      svPerfReport_,
      svPerfReport_.createContinuousAssignsDuration);
#endif
    createContinuousAssigns(design, body);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("createInstances"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "create_instances");
    ++svPerfReport_.createInstancesCalls;
    const SVPerfScopedTimer timer(svPerfReport_, svPerfReport_.createInstancesDuration);
#endif
    createInstances(design, body);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("createSequentialLogic"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "create_sequential_logic");
    ++svPerfReport_.createSequentialLogicCalls;
    const SVPerfScopedTimer timer(
      svPerfReport_,
      svPerfReport_.createSequentialLogicDuration);
#endif
    createSequentialLogic(design, body);
    createClockingBlockRegisters(design, body);
    createFormalProperties(design, body);
    // An assertion of another module can read a memory of this one by its
    // path (IEEE 1800-2017, 23.6), once the ports of the memory are made.
    if (options_.preserveAssertions) {
      for (const auto& memory : inferredMemories_) {
        if (memory.lowered && memory.stateSymbol && memory.stateSymbol->getSyntax() &&
            getUnpackedValuesReadByPath().contains(memory.stateSymbol->getSyntax()))
          createInferredMemoryNet(design, *memory.stateSymbol);
      }
    }
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    NajaPerf::Scope scope(makePerfScopeName("finalizeInferredMemories"));
    const SVPerfProgressLabelGuard step(
      svPerfReport_,
      svPerfReport_.currentLoweringStep,
      "finalize_inferred_memories");
#endif
    finalizeInferredMemories(design);
  }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  maybeWriteSVPerfReportSnapshot();
#endif
  directOpenInterfaceTerms(design);
  connectDesignReferences(design, body);
  separateVariableOutputPorts(design);
  validateLoweringCoverage(
    design, body, defName, LoweringCoverageScope::ModuleBody);
  orderClockingBlocks(design, body);

  if (options_.blackboxDetection and design->isStandard()) {
    if (design->getInstances().empty() and allNetsArePortNets(design)) {
      design->setType(SNLDesign::Type::UserBlackBox);
    }
  }

  return design;
}

SNLSVConstructorImpl::InferredMemoryGuard SNLSVConstructorImpl::makeInferredMemoryConditionGuard(
  bool polarity,
  const slang::ast::Expression* expr,
  std::optional<slang::SourceRange> sourceRange) {
  return {
    InferredMemoryGuard::Kind::Condition,
    polarity,
    expr,
    nullptr,
    nullptr,
    nullptr,
    sourceRange};
}

const Expression* SNLSVConstructorImpl::stripConnectionLValueArgConversions(
  const Expression& expr,
  bool acceptImplicitLValueArgWrapper) const {
  const Expression* current = &expr;
  while (current) {
    if (current->kind == slang::ast::ExpressionKind::Conversion) {
      if (isUnpackedStructBitstreamConversion(*current)) break;
      current = &current->as<slang::ast::ConversionExpression>().operand();
      continue;
    }
    if (current->kind == slang::ast::ExpressionKind::Assignment) {
      const auto& assign = current->as<slang::ast::AssignmentExpression>();
      // Slang represents an output argument as an implicit assignment to
      // the actual. DPI imports can retain the wrapper after elaboration
      // even when the empty-argument marker is no longer exposed through
      // isLValueArg(). Restrict that compatibility path to callers which
      // know they are handling an output actual, so an ordinary assignment
      // expression used as a value is never mistaken for a connection.
      if (assign.isLValueArg() || acceptImplicitLValueArgWrapper) {
        current = &assign.left();
        continue;
      }
    } // LCOV_EXCL_LINE
    break;
  }
  return current ? stripConversions(*current) : nullptr;
}

bool SNLSVConstructorImpl::isSymbolInSubroutineScope(
  const Symbol& symbol,
  const slang::ast::SubroutineSymbol& subroutine) const {
  for (const auto* scope = symbol.getParentScope(); scope;
       scope = scope->asSymbol().getParentScope()) {
    if (&scope->asSymbol() == &subroutine) {
      return true;
    }
  }
  return false;
}

SNLNet* SNLSVConstructorImpl::resolveActiveFunctionLocalNet(
  SNLDesign* design,
  const slang::ast::ValueSymbol& symbol,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto frameCount = std::min(
    activeFunctionLocalNets_.size(),
    activeInlinedCallSubroutines_.size());
  for (size_t reverseIndex = 0; reverseIndex < frameCount; ++reverseIndex) {
    const auto frameIndex = frameCount - reverseIndex - 1;
    auto found = activeFunctionLocalNets_[frameIndex].find(&symbol);
    if (found != activeFunctionLocalNets_[frameIndex].end()) {
      return found->second;
    }
  }

  for (size_t reverseIndex = 0; reverseIndex < frameCount; ++reverseIndex) {
    const auto frameIndex = frameCount - reverseIndex - 1;
    const auto* subroutine = activeInlinedCallSubroutines_[frameIndex];
    if (!subroutine || !isSymbolInSubroutineScope(symbol, *subroutine)) {
      continue;
    }
    // LCOV_EXCL_START
    // Unsupported inlined function-local symbol types are reported here,
    // but legal inlined locals are bitstream nets.
    if (auto unsupportedTypeReason = getUnsupportedTypeReason(symbol.getType())) {
      std::ostringstream reason;
      reason << *unsupportedTypeReason << " for symbol: " << std::string(symbol.name);
      reportUnsupportedError(reason.str(), sourceRange);
      return nullptr;
    }
    // LCOV_EXCL_STOP
    auto loweredName = getLoweredSymbolName(symbol);
    if (frameIndex < activeFunctionLocalSuffixes_.size()) {
      loweredName += "_" + activeFunctionLocalSuffixes_[frameIndex];
    }
    // Anonymous lexical blocks can declare different locals with the same
    // spelling, including arrays with different shapes. Symbol identity,
    // not that spelling, owns storage inside this call frame.
    const auto baseName = loweredName;
    size_t ordinal = 0;
    while (design->getNet(NLName(loweredName))) {
      loweredName = baseName + "__" + std::to_string(++ordinal);
    }
    auto* net = getOrCreateNet(design, loweredName, symbol.getType());
    annotateSourceInfo(net, getSourceRange(symbol));
    activeFunctionLocalNets_[frameIndex].emplace(&symbol, net);
    inlinedCallNets_[design].emplace(net, &symbol);
    return net;
  }
  return nullptr;
}

void SNLSVConstructorImpl::forgetInlinedCallNet(SNLNet* net) {
  // Alias fusion destroys tracked nets before selector simplification can
  // allocate new ones. Drop keys before their addresses can be reused.
  auto found = inlinedCallNets_.find(net->getDesign());
  if (found == inlinedCallNets_.end()) return;
  for (auto* bit : collectBits(net)) found->second.erase(bit);
  found->second.erase(net);
}

void SNLSVConstructorImpl::warnUndrivenInlinedCallNets(SNLDesign* design) {
  auto found = inlinedCallNets_.find(design);
  if (found == inlinedCallNets_.end()) return;
  for (auto* net : design->getNets()) {
    auto symbol = found->second.find(net);
    if (symbol == found->second.end()) continue;
    for (auto* bit : collectBits(net)) {
      // Check remaining connections after alias cleanup and mux-chain simplification.
      if (bit->isConstant() || bit->getComponents().empty()) continue;
      bool driven = false;
      for (auto* term : bit->getInstTerms()) {
        driven |= term->getDirection() != SNLTerm::Direction::Input;
      }
      for (auto* term : bit->getBitTerms()) {
        driven |= term->getDirection() != SNLTerm::Direction::Output;
      }
      if (!driven) {
        reportWarning(
          "undriven_inlined_local",
          "Undriven net '" + bit->getString() + "' after subroutine inlining for '" +
            std::string(symbol->second->name) + "'",
          getSourceRange(*symbol->second));
      }
    }
  }
  inlinedCallNets_.erase(found);
}

std::string SNLSVConstructorImpl::makeActiveFunctionLocalSuffix() {
  return std::string("call_") + std::to_string(activeFunctionCallSerial_++);
}

SNLNet* SNLSVConstructorImpl::resolveExpressionNet(SNLDesign* design, const Expression& expr) {
  const Expression* current = stripConnectionLValueArgConversions(expr);
  // Constants must go through expression-bit lowering, like literals.
  // Materializing a named constant as a signal creates an undriven net.
  if (current && (current->getConstant() || eventControlReads_.contains(current))) {
    return nullptr;
  }
  if (current && slang::ast::ValueExpressionBase::isKind(current->kind)) {
    const auto& valueExpr = current->as<slang::ast::ValueExpressionBase>();
    const auto& symbol = valueExpr.symbol;
    slang::ast::EvalContext evalContext(symbol);
    if (current->eval(evalContext)) {
      return nullptr;
    }
    for (auto it = activeFunctionArgumentNets_.rbegin();
         it != activeFunctionArgumentNets_.rend();
         ++it) {
      auto found = it->find(&symbol);
      if (found != it->end()) {
        return found->second;
      }
    }
    if (auto* localNet = resolveActiveFunctionLocalNet(
          design,
          symbol,
          getSourceRange(expr))) {
      return localNet;
    }
    if (auto* loweredNet = getLoweredValueSymbolNet(design, symbol)) {
      return loweredNet;
    }
    if (auto unsupportedTypeReason = getUnsupportedTypeReason(symbol.getType())) {
      std::ostringstream reason;
      reason << *unsupportedTypeReason << " for symbol: " << std::string(symbol.name);
      reportUnsupportedError(reason.str(), getSourceRange(expr));
      return nullptr;
    }
    if (symbol.kind == SymbolKind::ClockVar)
      return createClockingBlockValue(
        design, symbol.as<slang::ast::ClockVarSymbol>(), getSourceRange(expr));
    if (current->kind == slang::ast::ExpressionKind::HierarchicalValue)
      if (auto* elsewhere = createDesignReference(
            design, current->as<slang::ast::HierarchicalValueExpression>(),
            getSourceRange(expr)))
        return elsewhere;
    return createLoweredValueSymbolNet(design, symbol);
  }
  return nullptr;
}

void SNLSVConstructorImpl::separateVariableOutputPorts(SNLDesign* design) {
  std::vector<SNLInstTerm*> pins;
  for (auto* instance : design->getInstances()) {
    const auto built = builtFrom_.find(instance->getModel());
    if (built == builtFrom_.end()) continue;
    for (auto* pin : instance->getInstTerms()) {
      auto* outside = pin->getNet();
      if (!outside || pin->getDirection() != SNLTerm::Direction::Output) continue;
      bool shared = false;
      for (auto* other : outside->getInstTerms())
        shared = shared ||
          (other != pin && other->getDirection() == SNLTerm::Direction::Output);
      for (auto* term : outside->getBitTerms())
        shared = shared || term->getDirection() == SNLTerm::Direction::Input;
      if (!shared) continue;
      const SNLTerm* port = pin->getBitTerm();
      if (const auto* bit = dynamic_cast<const SNLBusTermBit*>(port)) port = bit->getBus();
      const auto* symbol = built->second->findPort(port->getName().getString());
      if (!symbol || symbol->kind != SymbolKind::Port) continue;
      const auto* inside = symbol->as<slang::ast::PortSymbol>().internalSymbol;
      if (inside && inside->kind == SymbolKind::Variable) pins.push_back(pin);
    }
  }
  for (auto* pin : pins) {
    auto* outside = pin->getNet();
    auto* own = SNLScalarNet::create(design);
    pin->setNet(own);
    createAssignInstance(design, own, outside);
  }
}

SNLNet* SNLSVConstructorImpl::createDesignReference(
  SNLDesign* design,
  const slang::ast::HierarchicalValueExpression& value,
  const std::optional<slang::SourceRange>& range) {
  return value.ref.isViaIfacePort() ? nullptr : createDesignReference(design, value.symbol, range);
}

SNLNet* SNLSVConstructorImpl::createDesignReference(
  SNLDesign* design,
  const slang::ast::ValueSymbol& symbol,
  const std::optional<slang::SourceRange>& range) {
  const auto built = builtFrom_.find(design);
  if (built == builtFrom_.end() ||
      (symbol.kind != SymbolKind::Variable && symbol.kind != SymbolKind::Net) ||
      isDeclaredInModule(symbol, *built->second))
    return nullptr;
  // Only a signal of an instance below this module is reached from it.
  bool below = false;
  for (const auto* scope = symbol.getParentScope(); scope && !below;) {
    const auto& owner = scope->asSymbol();
    if (owner.kind != SymbolKind::InstanceBody) {
      scope = owner.getParentScope();
      continue;
    }
    below = &owner == built->second;
    const auto* instance = owner.as<InstanceBodySymbol>().parentInstance;
    scope = instance ? instance->getParentScope() : nullptr;
  }
  if (!below) {
    reportUnsupportedError(
      "a path to a signal of a module that is not below this one: " +
        symbol.getHierarchicalPath(), range);
    return nullptr;
  }
  auto name = sanitizeName(symbol.getHierarchicalPath()) + "_design_ref";
  while (design->getNet(NLName(name))) name += "_";
  auto* net = getOrCreateNet(design, name, symbol.getType());
  if (!net) return nullptr;
  setLoweredValueSymbolNet(design, symbol, net);
  designReferences_.push_back({design, &symbol, net, range});
  return net;
}

bool SNLSVConstructorImpl::createDesignReferences(
  SNLDesign* design,
  const InstanceBodySymbol& body,
  const Expression& expr,
  const std::optional<slang::SourceRange>& range) {
  bool reached = true;
  expr.visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& read) {
      const auto& symbol = read.symbol;
      if ((symbol.kind != SymbolKind::Variable && symbol.kind != SymbolKind::Net) ||
          (read.kind == slang::ast::ExpressionKind::HierarchicalValue &&
           read.as<slang::ast::HierarchicalValueExpression>().ref.isViaIfacePort()) ||
          isDeclaredInModule(symbol, body) || getLoweredValueSymbolNet(design, symbol)) {
        return;
      }
      reached = createDesignReference(design, symbol, range) && reached;
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      // What a function of another module reads is not followed. A function
      // of a package reads no signal of a module.
      if (!call.isSystemCall()) {
        const auto& called = *std::get<0>(call.subroutine);
        const auto* scope = called.getParentScope();
        while (scope && scope->asSymbol().kind != SymbolKind::InstanceBody)
          scope = scope->asSymbol().getParentScope();
        if (scope && !isDeclaredInModule(called, body)) reached = false;
      }
      self.visitDefault(call);
    }));
  return reached;
}

void SNLSVConstructorImpl::connectDesignReferences(
  SNLDesign* design, const InstanceBodySymbol& body) {
  for (size_t i = 0; i < designReferences_.size(); ++i) {
    const auto reference = designReferences_[i];
    if (reference.design != design) continue;
    const auto own = collectBits(reference.net);
    // A module that assigns to the signal drives it. Any other one reads it.
    size_t driven = 0;
    for (auto* bit : own) driven += bit->isConstant() || hasOutputInstTermDriver(bit) ? 1 : 0;
    const bool write = driven != 0;
    std::vector<SNLBitNet*> bits;
    if (driven == 0 || driven == own.size())
      bits = getFormalReferenceBits(design, body, *reference.value, true, write);
    if (own.empty() || bits.size() != own.size()) {
      reportUnsupportedError(
        std::string("a path to a signal of an instance, which cannot be ") +
          (write ? "driven" : "read") + " from this module: " +
          reference.value->getHierarchicalPath(), reference.range);
      continue;
    }
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      if (write) createAssignInstance(design, own[bit], bits[bit]);
      else createAssignInstance(design, bits[bit], own[bit]);
    }
  }
  std::erase_if(designReferences_, [&](const DesignReference& reference) {
    return reference.design == design;
  });
}

SNLNet* SNLSVConstructorImpl::createLoweredValueSymbolNet(
  SNLDesign* design, const slang::ast::ValueSymbol& symbol) {
  auto loweredName = getLoweredSymbolName(symbol);
  if (isInterfaceMember(symbol)) {
    const auto baseName = loweredName;
    size_t suffix = 0;
    while (design->getNet(NLName(loweredName))) {
      loweredName = baseName + "_" + std::to_string(suffix++);
    }
  }
  auto* net = getOrCreateNet(design, loweredName, symbol.getType());
  setLoweredValueSymbolNet(design, symbol, net);
  annotateSourceInfo(net, getSourceRange(symbol), true);
  return net;
}

// The signals of an interface are nets of the module that holds the instance
// (IEEE 1800-2017, 25.3), as in Yosys, `frontends/ast/ast.cc`,
// expand_interfaces, and in sv2v, `src/Convert/Interface.hs`. The instance
// keeps what the interface itself holds, and one port for each signal joins
// the two: an output where the interface drives the signal, an input
// otherwise. `built` is the body that the model was made from.
void SNLSVConstructorImpl::connectInterfaceSignals(
  SNLInstance* inst, const InstanceBodySymbol& body, const InstanceBodySymbol& built) {
  auto* design = inst->getDesign();
  auto* model = inst->getModel();
  for (const auto& member : body.members()) {
    const auto* same = built.find(member.name);
    if (!same || same->kind != member.kind) continue;
    if (member.kind == SymbolKind::Instance) {
      // An interface inside the interface.
      if (member.as<InstanceSymbol>().isInterface())
        connectInterfaceSignals(
          inst, member.as<InstanceSymbol>().body, same->as<InstanceSymbol>().body);
      continue;
    }
    if (member.kind != SymbolKind::Variable && member.kind != SymbolKind::Net) continue;
    const auto& signal = member.as<slang::ast::ValueSymbol>();
    if (getUnsupportedTypeReason(signal.getType())) continue;
    auto* inside = getLoweredValueSymbolNet(model, same->as<slang::ast::ValueSymbol>());
    if (!inside) inside = model->getNet(NLName(getLoweredSymbolName(*same)));
    if (!inside) continue;
    auto* outside = getLoweredValueSymbolNet(design, signal);
    if (!outside) outside = createLoweredValueSymbolNet(design, signal);
    const auto insideBits = collectBits(inside);
    const auto outsideBits = collectBits(outside);
    if (insideBits.empty() || insideBits.size() != outsideBits.size()) continue;
    auto& ports = interfaceSignalPorts_[{model, insideBits}];
    if (ports.empty()) {
      // A signal that is a port of the interface has its port already: the
      // net of the port is joined to the one that the interface reads.
      for (const auto* symbol : built.getPortList()) {
        if (symbol->kind != SymbolKind::Port ||
            symbol->as<slang::ast::PortSymbol>().internalSymbol != same)
          continue;
        auto* term = model->getTerm(NLName(std::string(symbol->name)));
        auto* net = model->getNet(NLName(std::string(symbol->name)));
        if (!term || !net || term->getDirection() == SNLTerm::Direction::InOut) break;
        const auto portBits = collectBits(net);
        if (portBits.size() != insideBits.size()) break;
        for (auto* bit : portBits)
          for (auto* bitTerm : bit->getBitTerms()) {
            ports.push_back(bitTerm);
            break;
          }
        if (ports.size() != insideBits.size()) {
          ports.clear();
          break;
        }
        for (size_t i = 0; i < portBits.size(); ++i) {
          if (portBits[i] == insideBits[i]) continue;
          if (term->getDirection() == SNLTerm::Direction::Input)
            createAssignInstance(model, portBits[i], insideBits[i]);
          else
            createAssignInstance(model, insideBits[i], portBits[i]);
        }
        break;
      }
    }
    if (ports.empty()) {
      const bool driven = std::any_of(insideBits.begin(), insideBits.end(), [](SNLBitNet* bit) {
        for (auto* term : bit->getInstTerms())
          if (term->getDirection() != SNLTerm::Direction::Input) return true;
        return bit->isConstant();
      });
      const auto direction = driven ? SNLTerm::Direction::Output : SNLTerm::Direction::Input;
      auto name = sanitizeName(std::string(member.name)) + "_interface_ref";
      while (model->getTerm(NLName(name)) || model->getNet(NLName(name))) name += "_";
      if (insideBits.size() == 1) {
        auto* term = SNLScalarTerm::create(model, direction, NLName(name));
        term->setNet(insideBits.front());
        ports = {term};
      } else {
        const auto msb = static_cast<NLID::Bit>(insideBits.size() - 1);
        auto* term = SNLBusTerm::create(model, direction, msb, 0, NLName(name));
        for (NLID::Bit bit = 0; bit <= msb; ++bit) {
          term->getBit(bit)->setNet(insideBits[static_cast<size_t>(bit)]);
          ports.push_back(term->getBit(bit));
        }
      }
    }
    for (size_t i = 0; i < ports.size(); ++i) {
      auto* instTerm = inst->getInstTerm(ports[i]);
      if (!instTerm->getNet()) {
        instTerm->setNet(outsideBits[i]);
      } else if (instTerm->getNet() != outsideBits[i] &&
                 ports[i]->getDirection() != SNLTerm::Direction::InOut) {
        // What a port of the interface is connected to.
        createAssignInstance(design, instTerm->getNet(), outsideBits[i]);
      }
    }
  }
}

void SNLSVConstructorImpl::visitInterfacePortSignals(
  const slang::ast::InterfacePortSymbol& port,
  const std::function<void(const std::string&,
    const slang::ast::ModportPortSymbol&)>& visit) {
  auto [connected, modport] = port.getConnection();
  if (!connected || !modport) return;
  std::function<void(const Symbol&, const std::string&)> visitInstance;
  visitInstance = [&](const Symbol& symbol, const std::string& prefix) {
    if (symbol.kind == SymbolKind::InstanceArray) {
      size_t position = 0;
      for (const auto* element : symbol.as<slang::ast::InstanceArraySymbol>().elements) {
        visitInstance(*element, prefix + "__" + std::to_string(position++));
      }
      return;
    }
    if (symbol.kind != SymbolKind::Instance) {
      reportUnsupportedError("Unsupported interface port connection", getSourceRange(port));
      return;
    }
    const auto& ifaceBody = symbol.as<InstanceSymbol>().body;
    const auto* instanceModport = ifaceBody.find(modport->name);
    if (!instanceModport || instanceModport->kind != SymbolKind::Modport) {
      reportUnsupportedError("Missing connected interface modport", getSourceRange(port));
      return;
    }
    for (const auto& member : instanceModport->as<slang::ast::ModportSymbol>().members()) {
      if (member.kind != SymbolKind::ModportPort) continue;
      const auto& mpPort = member.as<slang::ast::ModportPortSymbol>();
      if (!mpPort.internalSymbol ||
          (mpPort.internalSymbol->kind != SymbolKind::Variable &&
           mpPort.internalSymbol->kind != SymbolKind::Net)) {
        reportUnsupportedError(
          "Unsupported interface modport member connection", getSourceRange(mpPort));
        continue;
      }
      visit(prefix + "__" + std::string(mpPort.name), mpPort);
    }
  };
  visitInstance(*connected, std::string(port.name));
}

// A port of an interface type without a modport gives the module every net
// and variable of the interface (IEEE 1800-2017, 25.5). Each is a port of
// the module, as in Yosys, `frontends/ast/ast.cc`, explode_interface_port.
void SNLSVConstructorImpl::visitOpenInterfacePortSignals(
  const slang::ast::InterfacePortSymbol& port,
  const std::function<void(const std::string&, const slang::ast::ValueSymbol&)>& visit) {
  auto [connected, modport] = port.getConnection();
  if (!connected) return;
  std::function<void(const Symbol&, const std::string&)> visitInstance;
  visitInstance = [&](const Symbol& symbol, const std::string& prefix) {
    if (symbol.kind == SymbolKind::InstanceArray) {
      size_t position = 0;
      for (const auto* element : symbol.as<slang::ast::InstanceArraySymbol>().elements)
        visitInstance(*element, prefix + "__" + std::to_string(position++));
      return;
    }
    if (symbol.kind != SymbolKind::Instance) return;
    const auto& body = symbol.as<InstanceSymbol>().body;
    const auto take = [&](const Symbol& member) {
      if (member.kind != SymbolKind::Variable && member.kind != SymbolKind::Net) return;
      if (member.getParentScope() != &body) return;
      const auto& signal = member.as<slang::ast::ValueSymbol>();
      if (getUnsupportedTypeReason(signal.getType())) return;
      visit(prefix + "__" + std::string(member.name), signal);
    };
    if (!modport) {
      for (const auto& member : body.members()) take(member);
      return;
    }
    // A modport can name a clocking block (25.5 and 14.9): the module has
    // the signals that the block samples, and those of its event.
    const auto* own = body.find(modport->name);
    if (!own || own->kind != SymbolKind::Modport) return;
    auto reads = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::ValueExpressionBase& value) { take(value.symbol); });
    for (const auto& member : own->as<slang::ast::ModportSymbol>().members()) {
      const auto* target = member.kind == SymbolKind::ModportClocking
        ? member.as<slang::ast::ModportClockingSymbol>().target : nullptr;
      if (!target || target->kind != SymbolKind::ClockingBlock) continue;
      const auto& clocking = target->as<slang::ast::ClockingBlockSymbol>();
      clocking.getEvent().visit(reads);
      for (const auto& sampled : clocking.members())
        if (sampled.kind == SymbolKind::ClockVar)
          if (const auto* signal = sampled.as<slang::ast::ClockVarSymbol>().getInitializer())
            signal->visit(reads);
    }
  };
  visitInstance(*connected, std::string(port.name));
}

// The module drives such a signal or reads it: its port is an output where
// something of the module drives it, and an input otherwise.
void SNLSVConstructorImpl::directOpenInterfaceTerms(SNLDesign* design) {
  const auto found = openInterfaceTerms_.find(design);
  if (found == openInterfaceTerms_.end()) return;
  for (const auto& [signal, term] : found->second) {
    bool driven = false;
    for (auto* bit : term->getBits()) {
      const auto* net = bit->getNet();
      if (!net) continue;
      for (auto* instTerm : net->getInstTerms())
        driven = driven || instTerm->getDirection() == SNLTerm::Direction::Output;
    }
    const auto direction = driven ? SNLTerm::Direction::Output : SNLTerm::Direction::Input;
    if (auto* scalar = dynamic_cast<SNLScalarTerm*>(term)) scalar->setDirection(direction);
    if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) bus->setDirection(direction);
  }
}

void SNLSVConstructorImpl::createTerms(SNLDesign* design, const InstanceBodySymbol& body) {
  for (const auto& sym : body.getPortList()) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.portSymbolsVisited;
    noteSVPerfProgress();
#endif
    if (sym->kind != SymbolKind::Port) {
      if (sym->kind == SymbolKind::InterfacePort) {
        visitInterfacePortSignals(sym->as<slang::ast::InterfacePortSymbol>(),
          [&](const std::string& name, const slang::ast::ModportPortSymbol& port) {
            auto direction = toSNLDirection(port.direction);
            if (!direction || getUnsupportedTypeReason(port.getType())) {
              reportUnsupportedError(
                "Unsupported interface modport member type or direction", getSourceRange(port));
              return;
            }
            SNLTerm* term = nullptr;
            auto range = getRangeFromType(port.getType());
            if (range && range->width() > 1) {
              term = SNLBusTerm::create(design, *direction,
                range->left, range->right, NLName(name));
            } else {
              term = SNLScalarTerm::create(design, *direction, NLName(name));
            }
            const auto& signal = port.internalSymbol->as<slang::ast::ValueSymbol>();
            auto* net = getLoweredValueSymbolNet(design, signal);
            if (!net) net = getOrCreateNet(design, name, port.getType());
            term->setNet(net);
            setLoweredValueSymbolNet(design, port, net);
            setLoweredValueSymbolNet(design, signal, net);
            annotateSourceInfo(term, getSourceRange(port), true);
            annotateSourceInfo(net, getSourceRange(port), true);
            bindLiveASTLink(term, port);
            bindLiveASTLink(net, port);
          });
        visitOpenInterfacePortSignals(sym->as<slang::ast::InterfacePortSymbol>(),
          [&](const std::string& name, const slang::ast::ValueSymbol& signal) {
            if (getLoweredValueSymbolNet(design, signal) || design->getTerm(NLName(name))) return;
            // The direction is set once the module is built.
            SNLTerm* term = nullptr;
            auto range = getRangeFromType(signal.getType());
            if (range && range->width() > 1) {
              term = SNLBusTerm::create(design, SNLTerm::Direction::InOut,
                range->left, range->right, NLName(name));
            } else {
              term = SNLScalarTerm::create(design, SNLTerm::Direction::InOut, NLName(name));
            }
            auto* net = getOrCreateNet(design, name, signal.getType());
            term->setNet(net);
            setLoweredValueSymbolNet(design, signal, net);
            annotateSourceInfo(term, getSourceRange(*sym), true);
            annotateSourceInfo(net, getSourceRange(signal), true);
            openInterfaceTerms_[design].emplace_back(&signal, term);
          });
        continue;
      }
      std::string portName(sym->name);
      if (portName.empty()) {
        portName = "<anonymous>";
      }
      std::ostringstream reason;
      reason << "Unsupported SystemVerilog " << getPortKindLabel(sym->kind)
             << " declaration for port: " << portName;
      reportUnsupportedError(reason.str(), getSourceRange(*sym));
      continue;
    }
    const auto& port = sym->as<PortSymbol>();
    std::string portName(port.name);
    auto direction = toSNLDirection(port.direction);
    if (!direction) {
      std::ostringstream reason;
      reason << "Unsupported SystemVerilog port direction";
      if (port.direction == ArgumentDirection::Ref) {
        reason << " 'ref'";
      }
      reason << " for port: " << portName;
      reportUnsupportedError(reason.str(), getSourceRange(port));
      continue;
    }
    if (auto unsupportedTypeReason = getUnsupportedTypeReason(port.getType())) {
      std::ostringstream reason;
      reason << *unsupportedTypeReason << " for port: " << portName;
      reportUnsupportedError(reason.str(), getSourceRange(port));
      continue;
    }
    auto range = getRangeFromType(port.getType());
    SNLTerm* term = nullptr;
    if (range && range->width() > 1) {
      term = SNLBusTerm::create(
        design,
        *direction,
        static_cast<NLID::Bit>(range->left),
        static_cast<NLID::Bit>(range->right),
        NLName(portName));
    } else {
      term = SNLScalarTerm::create(design, *direction, NLName(portName));
    }
    annotateSourceInfo(term, getSourceRange(port), true);
    bindLiveASTLink(term, port);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.portsCreated;
    noteSVPerfProgress();
#endif
  }
}

void SNLSVConstructorImpl::createNets(SNLDesign* design, const InstanceBodySymbol& body) {
  const auto moduleName = design->getName().getString();
  std::unordered_set<const SNLNet*> created;
  std::function<void(const slang::ast::Scope&)> visitScope;
  visitScope = [&](const slang::ast::Scope& scope) {
    for (const auto& sym : scope.members()) {
      if (progress_) progress_->checkpoint(sym.name);
      if (sym.kind == SymbolKind::GenerateBlock) {
        const auto& generateBlock = sym.as<slang::ast::GenerateBlockSymbol>();
        if (!generateBlock.isUninstantiated) {
          visitScope(generateBlock);
        }
        continue;
      }
      if (sym.kind == SymbolKind::GenerateBlockArray) {
        const auto& generateBlockArray =
          sym.as<slang::ast::GenerateBlockArraySymbol>();
        for (const auto* entry : generateBlockArray.entries) {
          if (entry && !entry->isUninstantiated) {
            visitScope(*entry);
          }
        }
        continue;
      }
      const auto visitChecker = [&](const slang::ast::CheckerInstanceSymbol& checker) {
        visitScope(checker.body);
      };
      if (options_.preserveAssertions && visitCheckers(sym, visitChecker)) continue;
      if (sym.kind == SymbolKind::StatementBlock && options_.preserveAssertions) {
        visitBlockCheckers(sym.as<slang::ast::StatementBlockSymbol>(), visitChecker);
        continue;
      }
      // An output of a checker is a variable of the checker (IEEE 1800-2017,
      // 17.2).
      const bool checkerOutput = sym.kind == SymbolKind::FormalArgument &&
        sym.getParentScope()->asSymbol().kind == SymbolKind::CheckerInstanceBody;
      if (sym.kind != SymbolKind::Net && sym.kind != SymbolKind::Variable && !checkerOutput) {
        continue;
      }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.netOrVariableSymbolsVisited;
      noteSVPerfProgress();
#endif
      const auto& valueSym = sym.as<ValueSymbol>();
      auto loweredName = getLoweredSymbolName(valueSym);
      // Port terms are materialized first; let connectTermsToNets own their net creation.
      if (!isInsideGenerateScope(valueSym) && !isInChecker(valueSym) &&
          design->getTerm(NLName(loweredName))) {
        continue;
      }
      bool deferredInferredMemorySymbol = false;
      for (const auto& memory : inferredMemories_) {
        if (memory.stateSymbol == &valueSym ||
            memory.shadowSymbol == &valueSym ||
            memory.commitSymbol == &valueSym) {
          deferredInferredMemorySymbol = true;
          break;
        }
      }
      if (deferredInferredMemorySymbol) {
        continue;
      }
      // Two paths can give one name, such as `u[1].r` and `u_1.r`: each checker
      // instance, as each block, has variables of its own (IEEE 1800-2017,
      // 17.3 and 27.4).
      const auto isTaken = [&](const std::string& name) {
        return created.contains(design->getNet(NLName(name))) || design->getTerm(NLName(name));
      };
      if (isTaken(loweredName)) {
        const auto shared = loweredName;
        sharedSymbolNames_.emplace(design, shared);
        for (size_t suffix = 0; isTaken(loweredName); ++suffix)
          loweredName = shared + "_" + std::to_string(suffix);
        ownSymbolNames_[&valueSym] = loweredName;
      }
      // LCOV_EXCL_START
      // Parser-backed net creation currently reaches this loop before any
      // same-design lowered net reuse is observable through design->getNet().
      if (auto* existing = design->getNet(NLName(loweredName))) {
        setLoweredValueSymbolNet(design, valueSym, existing);
        continue;
      }
      // LCOV_EXCL_STOP
      if (auto unsupportedTypeReason = getUnsupportedTypeReason(valueSym.getType())) {
        // For property checking, one that only the action blocks of
        // assertions name is not built. Nor is a covergroup: it counts what
        // a simulation samples and gives the design no value (IEEE
        // 1800-2017, 19.8).
        if (options_.preserveAssertions &&
            (!isNamedOutsideActionBlocks(body, valueSym) || valueSym.getType().isCovergroup()))
          continue;
        const auto& canonical = valueSym.getType().getCanonicalType();
        // Dynamically sized unpacked variables are currently not representable in SNL.
        std::ostringstream reason;
        reason << *unsupportedTypeReason << " for net/variable: "
               << std::string(valueSym.name);
        if (canonical.isUnpackedArray() && !canonical.hasFixedRange()) {
          reason << " (dynamic unpacked array/queue/associative array)";
        }
        reason << " in module '" << moduleName << "'";
        reportUnsupportedError(reason.str(), getSourceRange(valueSym));
        continue;
      }
      auto net = getOrCreateNet(design, loweredName, valueSym.getType());
      created.insert(net);
      setLoweredValueSymbolNet(design, valueSym, net);
      annotateSourceInfo(net, getSourceRange(valueSym), true);
      bindLiveASTLink(net, valueSym);
      if (const auto* initializer = valueSym.getInitializer()) {
        recordEqualitySelectorNet(net, *initializer);
      }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.netsCreated;
      noteSVPerfProgress();
#endif
    }
  };
  visitScope(body);
}

void SNLSVConstructorImpl::connectTermsToNets(SNLDesign* design) {
  for (auto term : design->getTerms()) {
    // Flattened interface terms are bound before lowering their body.
    if (auto* scalar = dynamic_cast<SNLScalarTerm*>(term); scalar && scalar->getNet()) continue;
    if (auto* bus = dynamic_cast<SNLBusTerm*>(term);
        bus && bus->getBitAtPosition(0)->getNet()) continue;
    auto name = term->getName().getString();
    SNLNet* net = design->getNet(NLName(name));
    if (!net) {
      if (auto busTerm = dynamic_cast<SNLBusTerm*>(term)) {
        net = SNLBusNet::create(
          design,
          busTerm->getMSB(),
          busTerm->getLSB(),
          NLName(name));
      } else {
        net = SNLScalarNet::create(design, NLName(name));
      }
      SNLAttributes::cloneAttributes(term, net);
      cloneRTLInfos(term, net);
    }
    term->setNet(net);
  }
}

void SNLSVConstructorImpl::createInstance(SNLDesign* design, const InstanceSymbol& instance) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  ++svPerfReport_.instanceSymbolsVisited;
  noteSVPerfProgress();
#endif
  const auto* canonicalBody = instance.getCanonicalBody();
  auto modelDesign = buildDesign(canonicalBody ? *canonicalBody : instance.body);
  if (modelDesign->isPrimitive() && primitiveTrees_.contains(instance.getDefinition().syntaxTree)) {
    if (const auto* syntax = instance.getSyntax(); syntax &&
        syntax->kind == slang::syntax::SyntaxKind::HierarchicalInstance) {
      for (const auto* connection : syntax->as<slang::syntax::HierarchicalInstanceSyntax>().connections)
        if (connection->kind == slang::syntax::SyntaxKind::OrderedPortConnection ||
            connection->kind == slang::syntax::SyntaxKind::EmptyPortConnection)
          throw NLException("positional primitive connections require an explicit HDL declaration: " +
              modelDesign->getName().getString());
    }
  }
  auto inst = SNLInstance::create(
    design,
    modelDesign,
    NLName(getLoweredSymbolName(instance)));
  annotateSourceInfo(inst, getSourceRange(instance), true);
  bindLiveASTLink(inst, instance);
  connectInstance(inst, instance);
  if (const auto built = builtFrom_.find(modelDesign);
      instance.isInterface() && built != builtFrom_.end())
    connectInterfaceSignals(inst, instance.body, *built->second);
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  ++svPerfReport_.instancesCreated;
  noteSVPerfProgress();
#endif
}

namespace {

// A name with a path into an element of `array`, as `u[0].q` for the array `u`.
struct ElementPathVisitor: slang::syntax::SyntaxVisitor<ElementPathVisitor> {
  explicit ElementPathVisitor(std::string_view array): array(array) {}
  std::string_view array;
  const slang::syntax::SyntaxNode* path = nullptr;
  void handle(const slang::syntax::ScopedNameSyntax& name) {
    using namespace slang::syntax;
    if (name.left->kind == SyntaxKind::IdentifierSelectName &&
        name.left->as<IdentifierSelectNameSyntax>().identifier.valueText() == array)
      path = &name;
    visitDefault(name);
  }
};

}  // namespace

void SNLSVConstructorImpl::connectCheckerArrays() {
  // Nothing is elaborated ahead of the parser when no source has a checker.
  const auto* sources = compilation_->getSourceManager();
  if (!sources || !options_.preserveAssertions) return;
  const auto buffers = sources->getAllBuffers();
  if (std::none_of(buffers.begin(), buffers.end(), [&](const auto& buffer) {
        return sources->getSourceText(buffer).find("endchecker") != std::string_view::npos;
      })) {
    return;
  }
  // No path leads into a checker (IEEE 1800-2017, 23.6). The parser reports one
  // into a single instance and does not survive one into an element of an array:
  // the load stops here.
  bool stops = false;
  std::set<std::pair<const slang::syntax::SyntaxNode*, std::string_view>> looked;
  const auto refusePaths = [&](const slang::ast::CheckerInstanceSymbol& checker) {
    const auto* holder = checker.getParentScope()->getContainingInstanceOrChecker();
    const auto* syntax = holder->kind == SymbolKind::InstanceBody
      ? holder->as<InstanceBodySymbol>().getDefinition().getSyntax()
      : holder->as<slang::ast::CheckerInstanceBodySymbol>().checker.getSyntax();
    if (!syntax || !looked.emplace(syntax, checker.getArrayName()).second) return;
    ElementPathVisitor visitor(checker.getArrayName());
    syntax->visit(visitor);
    if (!visitor.path) return;
    stops = true;
    reportUnsupportedError("Unsupported checker '" + std::string(checker.body.checker.name) +
      "': a path into its instance '" + std::string(checker.getArrayName()) +
      "' (IEEE 1800-2017 23.6)", visitor.path->sourceRange());
  };
  const std::function<void(const slang::ast::Scope&)> visit = [&](const slang::ast::Scope& scope) {
    const auto connect = [&](const slang::ast::CheckerInstanceSymbol& checker) {
      if (!checker.arrayPath.empty()) refusePaths(checker);
      connectCheckerArrayElement(checker);
      visit(checker.body);
    };
    for (const auto& member : scope.members()) {
      if (visitCheckers(member, connect)) continue;
      switch (member.kind) {
        case SymbolKind::Instance:
          visit(member.as<slang::ast::InstanceSymbol>().body);
          break;
        case SymbolKind::InstanceArray:
          visit(member.as<slang::ast::InstanceArraySymbol>());
          break;
        case SymbolKind::GenerateBlock:
          if (!member.as<slang::ast::GenerateBlockSymbol>().isUninstantiated)
            visit(member.as<slang::ast::GenerateBlockSymbol>());
          break;
        case SymbolKind::GenerateBlockArray:
          visit(member.as<slang::ast::GenerateBlockArraySymbol>());
          break;
        case SymbolKind::StatementBlock:
          visitBlockCheckers(member.as<slang::ast::StatementBlockSymbol>(), connect);
          break;
        default:
          break;
      }
    }
  };
  for (const auto* top : compilation_->getRoot().topInstances) visit(top->body);
  if (stops) throwIfUnsupportedElements();
}

void SNLSVConstructorImpl::connectCheckerArrayElement(
  const slang::ast::CheckerInstanceSymbol& checker) {
  using namespace slang::syntax;
  using slang::parsing::Token;
  using slang::parsing::TokenKind;
  if (checker.arrayPath.empty()) return;
  slang::SmallVector<slang::ConstantRange> dimensions;
  checker.getArrayDimensions(dimensions);
  auto& nodes = *compilation_;
  auto& arguments = const_cast<slang::ast::AssertionInstanceDetails&>(
    checker.body.assertionDetails).argumentMap;
  // In the order of the declaration. The contents of the checker are not looked
  // at: to build them would already give the conditions of its generate blocks
  // and its default disable condition the whole connections (IEEE 1800-2017,
  // F.4.2.1: the arguments are replaced in all of the body).
  std::vector<const Symbol*> formals;
  for (const auto& [formal, argument] : arguments) formals.push_back(formal);
  std::sort(formals.begin(), formals.end(), [](const auto* left, const auto* right) {
    return left->getIndex() < right->getIndex();
  });
  for (const auto* port : formals) {
    const auto& formal = *port;
    auto& [argument, context] = arguments.find(&formal)->second;
    const bool output = formal.kind == SymbolKind::FormalArgument;
    const auto& type = output
      ? formal.as<slang::ast::FormalArgumentSymbol>().getType().getCanonicalType()
      : formal.as<slang::ast::AssertionPortSymbol>().declaredType.getType().getCanonicalType();
    // An event, a sequence, a property and an argument without a type have no
    // size to compare: each element has the whole argument, as one instance
    // has it, and so the default value of the declaration (IEEE 1800-2017,
    // F.4.2.1).
    if (!argument || type.isUntypedType() || type.isEvent() || type.isSequenceType() ||
        type.isPropertyType() ||
        (!output && formal.as<slang::ast::AssertionPortSymbol>().defaultValueSyntax == argument)) {
      continue;
    }
    const auto* actual = context.requireSimpleExpr(*argument);
    if (!actual) continue;
    const auto& expression = Expression::bind(*actual, context);
    if (expression.bad()) continue;

    const auto location = actual->getFirstToken().location();
    const auto token = [&](TokenKind kind, std::string_view text) {
      return Token(nodes, kind, {}, text, location);
    };
    const auto number = [&](int64_t value) -> ExpressionSyntax& {
      const auto text = std::to_string(value);
      return *nodes.emplace<LiteralExpressionSyntax>(
        SyntaxKind::IntegerLiteralExpression,
        Token(nodes, TokenKind::IntegerLiteral, {},
              std::string_view(nodes.copyFrom(std::span<const char>(text)).data(), text.size()),
              location, slang::SVInt(32, static_cast<uint64_t>(value), true)));
    };
    auto* value = deepClone(*actual, nodes);
    const auto select = [&](SelectorSyntax& selector) {
      value = nodes.emplace<ElementSelectExpressionSyntax>(
        *value, *nodes.emplace<ElementSelectSyntax>(
                  token(TokenKind::OpenBracket, "["), &selector,
                  token(TokenKind::CloseBracket, "]")));
    };
    const auto refuse = [&](const char* reason) {
      reportUnsupportedError("Unsupported checker '" + std::string(checker.body.checker.name) +
          "': the connection of the port '" + std::string(formal.name) +
          "' of an array of instances " + reason, getSourceRange(expression));
    };

    // IEEE 1800-2017, 23.3.3.5 and 28.3.6: a connection of the type or the
    // size of the port goes to each element.
    const auto* connected = &expression.type->getCanonicalType();
    const auto whole = [&] {
      return connected->isEquivalent(type) || (connected->isIntegral() && type.isIntegral() &&
                                               connected->getBitWidth() == type.getBitWidth());
    };
    // A select can follow a name, and not a range select (A.8.4). An unpacked
    // array that no select can follow is left out.
    const bool selectable = NameSyntax::isKind(actual->kind) &&
      expression.kind != slang::ast::ExpressionKind::RangeSelect;
    if (!whole() && !selectable && connected->isUnpackedArray()) {
      refuse("is an unpacked array that is not named whole");
      continue;
    }
    // How many elements of a dimension stand to the left of this one:
    // arrayPath counts from the lower bound.
    const auto fromLeft = [&](size_t level) {
      const auto index = checker.arrayPath[level];
      return dimensions[level].isDescending() ? dimensions[level].width() - 1 - index : index;
    };
    size_t level = 0;
    // The dimensions of an unpacked array stand for those of the instances,
    // left index to left index: for all of them, or for none (23.3.3.5).
    while (!whole() && level < dimensions.size() &&
           connected->kind == SymbolKind::FixedSizeUnpackedArrayType) {
      const auto& array = connected->as<slang::ast::FixedSizeUnpackedArrayType>();
      if (array.range.width() != dimensions[level].width()) break;
      const auto step = static_cast<int32_t>(fromLeft(level));
      select(*nodes.emplace<BitSelectSyntax>(
        number(array.range.isDescending() ? array.range.left - step : array.range.left + step)));
      connected = &array.elementType.getCanonicalType();
      ++level;
    }
    const bool matched = level == 0 || level == dimensions.size();
    // The parts of a packed value go to the elements from the right (23.3.3.5
    // and 28.3.6).
    uint64_t instances = 1;
    uint64_t offset = 0;
    for (size_t i = level; i < dimensions.size(); ++i) {
      const auto width = dimensions[i].width();
      instances *= width;
      offset = offset * width + (width - 1 - fromLeft(i));
    }
    if (matched && whole()) {
      // One continuous assignment drives a variable (10.3.2 and 23.3.3.2). A
      // net may have more than one: that is left out.
      if (output && instances > 1) {
        refuse("is driven by several of them");
        continue;
      }
    } else if (matched && connected->isIntegral() && type.isIntegral() &&
               connected->getBitWidth() == instances * type.getBitWidth()) {
      // 28.3.6 gives the rule for any expression, with a concatenation in its
      // third example. A shift to the right (11.4.10) and a cast to the size of
      // the port leave the part of one that no select can follow.
      const auto width = type.getBitWidth();
      offset *= width;
      if (output) {
        checkerOutputOffsets_[&formal] = offset;
      } else {
        const auto range = connected->isArray() || connected->isPredefinedInteger()
          ? std::optional(connected->getFixedRange()) : std::nullopt;
        const uint64_t element = range ? connected->getBitWidth() / range->width() : 0;
        auto* const every = value;
        bool taken = selectable && element && width % element == 0;
        if (taken) {
          const auto at = [&](uint64_t bit) {
            const auto step = static_cast<int32_t>(bit / element);
            return range->isDescending() ? range->right + step : range->right - step;
          };
          if (width == element) {
            select(*nodes.emplace<BitSelectSyntax>(number(at(offset))));
          } else {
            select(*nodes.emplace<RangeSelectSyntax>(
              SyntaxKind::SimpleRangeSelect, number(at(offset + width - element)),
              token(TokenKind::Colon, ":"), number(at(offset))));
            // The checker can select a bit of its port (F.4), and the parser
            // takes no select after this one when it has the type of the port.
            taken = !Expression::bind(*value, context).type->isMatching(type);
          }
        }
        if (!taken) {
          value = every;
          const auto inside = [&](ExpressionSyntax& expr) -> ParenthesizedExpressionSyntax& {
            return *nodes.emplace<ParenthesizedExpressionSyntax>(
              token(TokenKind::OpenParenthesis, "("), expr, token(TokenKind::CloseParenthesis, ")"));
          };
          auto& shifted = *nodes.emplace<BinaryExpressionSyntax>(
            SyntaxKind::LogicalShiftRightExpression, inside(*value),
            token(TokenKind::RightShift, ">>"),
            *nodes.emplace<SyntaxList<AttributeInstanceSyntax>>(nullptr),
            number(static_cast<int64_t>(offset)));
          value = nodes.emplace<CastExpressionSyntax>(
            number(width), token(TokenKind::Apostrophe, "'"), inside(shifted));
        }
      }
    } else {
      refuse("does not have the size of the port, or of the port for each of them "
             "(IEEE 1800-2017, 23.3.3.5)");
      continue;
    }
    argument = nodes.emplace<SimplePropertyExprSyntax>(
      *nodes.emplace<SimpleSequenceExprSyntax>(*value, nullptr));
  }
}

void SNLSVConstructorImpl::createInstanceArray(
  SNLDesign* design,
  const slang::ast::InstanceArraySymbol& instanceArray) {
  for (const auto* element : instanceArray.elements) {
    if (!element) {
      continue; // LCOV_EXCL_LINE defensive: slang array elements are non-null
    }
    if (element->kind == SymbolKind::Instance) {
      createInstance(design, element->as<InstanceSymbol>());
      continue;
    }
    if (element->kind == SymbolKind::InstanceArray) {
      createInstanceArray(
        design,
        element->as<slang::ast::InstanceArraySymbol>());
    }
  }
}

void SNLSVConstructorImpl::createInstances(SNLDesign* design, const InstanceBodySymbol& body) {
  std::function<void(const slang::ast::Scope&)> visitScope;
  visitScope = [&](const slang::ast::Scope& scope) {
    for (const auto& sym : scope.members()) {
      if (progress_) progress_->checkpoint(sym.name);
      if (sym.kind == SymbolKind::GenerateBlock) {
        const auto& generateBlock = sym.as<slang::ast::GenerateBlockSymbol>();
        if (!generateBlock.isUninstantiated) {
          visitScope(generateBlock);
        }
        continue;
      }
      if (sym.kind == SymbolKind::GenerateBlockArray) {
        const auto& generateBlockArray =
          sym.as<slang::ast::GenerateBlockArraySymbol>();
        for (const auto* entry : generateBlockArray.entries) {
          if (entry && !entry->isUninstantiated) {
            visitScope(*entry);
          }
        }
        continue;
      }
      const auto visitChecker = [&](const slang::ast::CheckerInstanceSymbol& checker) {
        visitScope(checker.body);
      };
      if (options_.preserveAssertions && visitCheckers(sym, visitChecker)) continue;
      if (sym.kind == SymbolKind::StatementBlock && options_.preserveAssertions) {
        visitBlockCheckers(sym.as<slang::ast::StatementBlockSymbol>(), visitChecker);
        continue;
      }
      if (sym.kind == SymbolKind::InstanceArray) {
        createInstanceArray(
          design,
          sym.as<slang::ast::InstanceArraySymbol>());
        continue;
      }
      if (sym.kind == SymbolKind::UninstantiatedDef) {
        // Unresolved module/primitive instantiation. When enabled, model it
        // as an AutoBlackBox instead of letting the load fail.
        if (options_.blackboxUnknownModules) {
          createUnknownModuleBlackbox(
            design, sym.as<slang::ast::UninstantiatedDefSymbol>());
        }
        continue;
      }
      if (sym.kind != SymbolKind::Instance) {
        continue;
      }
      createInstance(design, sym.as<InstanceSymbol>());
    }
  };
  visitScope(body);
}

const Expression* SNLSVConstructorImpl::getUninstantiatedPortExpr(
  const slang::ast::AssertionExpr* ae) {
  if (ae == nullptr) {
    return nullptr; // LCOV_EXCL_LINE defensive: slang omits absent actuals instead
  }
  if (ae->kind == slang::ast::AssertionExprKind::Simple) {
    return &ae->as<slang::ast::SimpleAssertionExpr>().expr;
  }
  return nullptr; // LCOV_EXCL_LINE defensive: port actuals are simple expressions
}

void SNLSVConstructorImpl::createUnknownModuleBlackbox(
  SNLDesign* design,
  const slang::ast::UninstantiatedDefSymbol& uninst) {
  std::string modelName(uninst.definitionName);
  if (modelName.empty()) {
    return; // LCOV_EXCL_LINE
  }
  const auto portNames = uninst.getPortNames();
  const auto portConns = uninst.getPortConnections();

  SNLDesign* model = nullptr;
  auto it = unknownBlackboxes_.find(modelName);
  if (it != unknownBlackboxes_.end()) {
    model = it->second;
  } else {
    model = SNLDesign::create(library_, NLName(modelName));
    model->setType(SNLDesign::Type::AutoBlackBox);
    for (size_t i = 0; i < portNames.size(); ++i) {
      std::string portName(portNames[i]);
      if (portName.empty()) {
        // Ordered/unnamed connection: synthesize a positional name.
        portName = "p" + std::to_string(i);
      }
      if (model->getTerm(NLName(portName))) {
        continue; // LCOV_EXCL_LINE
      }
      size_t width = 1;
      if (i < portConns.size()) {
        if (const auto* expr = getUninstantiatedPortExpr(portConns[i])) {
          if (expr->type) {
            const auto bw = expr->type->getBitWidth();
            if (bw > 0) {
              width = bw;
            }
          }
        }
      }
      if (width > 1) {
        SNLBusTerm::create(
          model, SNLTerm::Direction::InOut,
          static_cast<NLID::Bit>(width - 1), 0, NLName(portName));
      } else {
        SNLScalarTerm::create(
          model, SNLTerm::Direction::InOut, NLName(portName));
      }
    }
    unknownBlackboxes_.emplace(modelName, model);
  }

  auto inst = SNLInstance::create(
    design, model, NLName(getLoweredSymbolName(uninst)));
  annotateSourceInfo(inst, getSourceRange(uninst), true);

  // Wire the connections we can resolve; unresolved actuals are left
  // dangling rather than failing the load.
  for (size_t i = 0; i < portNames.size(); ++i) {
    std::string portName(portNames[i]);
    if (portName.empty()) {
      portName = "p" + std::to_string(i);
    }
    auto* term = model->getTerm(NLName(portName));
    if (!term || i >= portConns.size()) {
      continue; // LCOV_EXCL_LINE defensive: slang omits absent actuals in this flow
    }
    const auto* expr = getUninstantiatedPortExpr(portConns[i]);
    if (!expr) {
      continue; // LCOV_EXCL_LINE defensive: port actuals are simple expressions
    }
    // Resolve the actual to per-bit nets. resolveExpressionBits handles
    // whole nets as well as bit/part-selects and concatenations, so it
    // covers the connection forms vendor cells use.
    auto* st = dynamic_cast<SNLScalarTerm*>(term);
    auto* bt = dynamic_cast<SNLBusTerm*>(term);
    const size_t termWidth =
      bt ? static_cast<size_t>(
             (bt->getMSB() >= bt->getLSB()
                ? bt->getMSB() - bt->getLSB()
                : bt->getLSB() - bt->getMSB()) + 1)
         : 1u;
    std::vector<SNLBitNet*> bits;
    if (!resolveExpressionBits(inst->getDesign(), *expr, termWidth, bits)) {
      // LCOV_EXCL_START
      // Kept for unusual self-determined actuals; current supported unknown
      // blackbox connections resolve through resolveExpressionBits.
      // Fallback: whole-net reference of possibly different width.
      if (auto* net = resolveExpressionNet(inst->getDesign(), *expr)) {
        bits = collectBits(net);
      }
      // LCOV_EXCL_STOP
    } // LCOV_EXCL_LINE
    if (bits.empty()) {
      continue; // LCOV_EXCL_LINE
    }
    if (st) {
      auto* si = inst->getInstTerm(st);
      if (si && bits.front()) {
        si->setNet(bits.front());
      }
    } else if (bt) {
      auto msb = bt->getMSB(), lsb = bt->getLSB();
      auto step = lsb <= msb ? 1 : -1;
      size_t idx = 0;
      for (auto b = lsb; b != msb + step && idx < bits.size();
           b += step, ++idx) {
        auto* bb = bt->getBit(b);
        auto* si = bb ? inst->getInstTerm(bb) : nullptr;
        if (si && bits[idx]) {
          si->setNet(bits[idx]);
        }
      }
    }
  }
}

void SNLSVConstructorImpl::connectInstance(SNLInstance* inst, const InstanceSymbol& instance) {
  auto model = inst->getModel();
  for (const auto* conn : instance.getPortConnections()) {
    if (!conn) {
      continue; // LCOV_EXCL_LINE
    }
    std::string portName(conn->port.name);
    if (portName.empty()) {
      continue; // LCOV_EXCL_LINE
    }
    auto term = model->getTerm(NLName(portName));
    if (!term) {
      if (conn->port.kind == SymbolKind::InterfacePort) {
        visitInterfacePortSignals(conn->port.as<slang::ast::InterfacePortSymbol>(),
          [&](const std::string& name, const slang::ast::ModportPortSymbol& port) {
            auto* flatTerm = model->getTerm(NLName(name));
            const auto* expression = port.getConnectionExpr();
            auto* signalNet = expression
              ? resolveExpressionNet(inst->getDesign(), *expression) : nullptr;
            if (!flatTerm || !signalNet || flatTerm->getWidth() != signalNet->getWidth()) {
              reportUnsupportedError(
                "Unsupported flattened interface connection for '" + name + "'",
                getSourceRange(instance));
              return;
            }
            inst->setTermNet(flatTerm, signalNet);
          });
        visitOpenInterfacePortSignals(conn->port.as<slang::ast::InterfacePortSymbol>(),
          [&](const std::string& name, const slang::ast::ValueSymbol& signal) {
            auto* flatTerm = model->getTerm(NLName(name));
            if (!flatTerm) return;
            auto* signalNet = getLoweredValueSymbolNet(inst->getDesign(), signal);
            if (!signalNet) signalNet = createLoweredValueSymbolNet(inst->getDesign(), signal);
            if (flatTerm->getWidth() != signalNet->getWidth()) {
              reportUnsupportedError(
                "Unsupported flattened interface connection for '" + name + "'",
                getSourceRange(instance));
              return;
            }
            inst->setTermNet(flatTerm, signalNet);
          });
        continue;
      }
      std::ostringstream reason;
      reason << "Unsupported instance connection: missing term '" << portName
             << "' on model '" << model->getName().getString() << "'";
      reportUnsupportedError(reason.str(), getSourceRange(instance));
      continue; // LCOV_EXCL_LINE
    }
    const Expression* expr = conn->getExpression();
    if (!expr) {
      continue;
    }
    const auto diagnosticGuard = enterDiagnosticContext(
      inst->getDesign(), "port connection", nullptr, expr);
    if (refuseWritingCalls(nullptr, expr)) continue;
    auto exprSourceRange = getSourceRange(*expr);
    const Expression* connectionExpr = stripConnectionLValueArgConversions(
      *expr, term->getDirection() == SNLTerm::Direction::Output);
    auto net = resolveExpressionNet(inst->getDesign(), *connectionExpr);

    const Expression* actualExpr = connectionExpr;
    if (term->getDirection() == SNLTerm::Direction::Input) {
      actualExpr = expr;
      while (actualExpr->kind == slang::ast::ExpressionKind::Conversion &&
             actualExpr->as<slang::ast::ConversionExpression>().isImplicit()) {
        actualExpr = &actualExpr->as<slang::ast::ConversionExpression>().operand();
      }
    }
    const auto actualWidth = getRepresentableExpressionBitWidth(*actualExpr);
    const auto formalWidth = static_cast<size_t>(term->getWidth());
    const bool resizedInputStorage = term->getDirection() == SNLTerm::Direction::Input &&
      net && static_cast<size_t>(net->getWidth()) != formalWidth;
    if (actualWidth && (*actualWidth != formalWidth || resizedInputStorage)) {
      const auto direction = term->getDirection();
      if (direction == SNLTerm::Direction::InOut) {
        reportUnsupportedError("Unsupported inout port width mismatch for port '" + portName + "'",
                               exprSourceRange);
        continue;
      }
      std::vector<SNLBitNet*> bits;
      if (direction == SNLTerm::Direction::Input) {
        if (!resolveExpressionBits(inst->getDesign(), *expr, formalWidth, bits) ||
            bits.size() != formalWidth) {
          reportUnsupportedError("Unable to resize input port '" + portName + "'", exprSourceRange);
          continue;
        }
      } else {
        if (!resolveAssignmentLHSBits(inst->getDesign(), *connectionExpr, bits, nullptr, true) || bits.empty()) {
          reportUnsupportedError("Unable to resolve output port '" + portName + "'", exprSourceRange);
          continue;
        }
        if (bits.size() > formalWidth) {
          const bool isSigned = conn->port.kind == SymbolKind::Port &&
            conn->port.as<slang::ast::PortSymbol>().getType().isSigned();
          auto* fill = isSigned ? bits[formalWidth - 1]
            : getSingleBitNet(getConstNet(inst->getDesign(), false));
          for (size_t bit = formalWidth; bit < bits.size(); ++bit)
            createAssignInstance(inst->getDesign(), fill, bits[bit], exprSourceRange);
        }
        bits.resize(formalWidth, nullptr);
      }
      connectInstanceTermBits(inst, term, bits);
      std::ostringstream reason;
      reason << "Port '" << portName << "' on instance '" << inst->getName().getString()
             << "': formal width=" << formalWidth << ", actual width=" << *actualWidth;
      if (*actualWidth != formalWidth)
        reportWarning("port_connection_width_mismatch", reason.str(), exprSourceRange);
      continue;
    }

    auto reportInstanceConnectionFailure =
      [&](const std::string& failureReason) {
      std::ostringstream reason;
      reason << "Unsupported instance connection for port '" << portName
             << "' on instance '" << inst->getName().getString()
             << "': " << failureReason;
      reportUnsupportedError(
        formatReasonWithSourceExcerpt(reason.str(), exprSourceRange),
        exprSourceRange);
    };

    auto resolveSelectableConnectionBits =
      [&](size_t targetWidth, std::vector<SNLBitNet*>& bits) -> bool {
      const bool isSelectable =
        connectionExpr->kind == slang::ast::ExpressionKind::ElementSelect ||
        connectionExpr->kind == slang::ast::ExpressionKind::RangeSelect ||
        connectionExpr->kind == slang::ast::ExpressionKind::MemberAccess;
      if (!isSelectable) {
        return false;
      }
      // Output and inout actuals name storage, not computed read values.
      if (term->getDirection() != SNLTerm::Direction::Input) {
        if (!resolveAssignmentLHSBits(inst->getDesign(), *connectionExpr, bits)) {
          return false;
        }
        return !bits.empty() && (bits.size() == targetWidth ||
          (term->getDirection() == SNLTerm::Direction::Output && bits.size() < targetWidth));
      }
      // LCOV_EXCL_START
      if (!resolveExpressionBits(inst->getDesign(), *connectionExpr, targetWidth, bits)) {
        // Selectable instance actuals that reach this helper are bit-resolvable in current
        // parser-backed flows.
        return false;
      }
      // LCOV_EXCL_STOP
      return bits.size() == targetWidth;
    };
    auto resolveExactWidthConnectionBits =
      [&](size_t targetWidth, std::vector<SNLBitNet*>& bits) -> bool {
      auto exprWidth = getIntegralExpressionBitWidth(*connectionExpr);
      // LCOV_EXCL_START
      if (!exprWidth || *exprWidth <= 0 ||
          static_cast<size_t>(*exprWidth) != targetWidth) {
        // Exact-width matching is only attempted after earlier width-screening has selected
        // a compatible connection strategy.
        return false;
      }
      // LCOV_EXCL_STOP
      if (!resolveExpressionBits(inst->getDesign(), *connectionExpr, targetWidth, bits)) {
        return false;
      }
      return bits.size() == targetWidth;
    };
    auto resolveInputWidthConnectionBits =
      [&](size_t targetWidth, std::vector<SNLBitNet*>& bits) -> bool {
      if (term->getDirection() != SNLTerm::Direction::Input) {
        return false;
      }
      if (!resolveExpressionBits(inst->getDesign(), *connectionExpr, targetWidth, bits)) {
        // LCOV_EXCL_LINE
        // Current parser-backed input connection flows only reach this fallback for
        // selectable expressions that are already bit-resolvable.
        return false;
      }
      return bits.size() == targetWidth;
    };
    auto resolveOutputLValueConnectionBits =
      [&](size_t maxWidth, std::vector<SNLBitNet*>& bits) -> bool {
      if (term->getDirection() != SNLTerm::Direction::Output) {
        return false;
      }
      // LCOV_EXCL_START
      if (!resolveAssignmentLHSBits(inst->getDesign(), *connectionExpr, bits)) {
        // Slang rejects non-assignable output actuals before constructor lowering, and the
        // remaining legal lvalues are resolved by current parser-backed flows.
        return false;
      }
      // LCOV_EXCL_STOP
      return !bits.empty() && bits.size() <= maxWidth;
    };
    auto describeTermDirection =
      [&](SNLTerm::Direction direction) -> const char* {
      switch (direction) {
        case SNLTerm::Direction::Input:
          return "input";
        case SNLTerm::Direction::Output:
          return "output";
        // LCOV_EXCL_START
        case SNLTerm::Direction::InOut:
          // Current inout mismatches report through the generic instance-connection
          // diagnostic path before this detailed direction label is surfaced.
          return "inout";
        case SNLTerm::Direction::Undefined:
          // Instance terms are always assigned a concrete direction before connection
          // lowering in current flows.
          return "undefined";
        // LCOV_EXCL_STOP
      }
      return "unknown"; // LCOV_EXCL_LINE
    };

    auto connectTermBits =
      [&](SNLTerm* targetTerm,
          const std::vector<SNLBitNet*>& bits,
          std::string* failureReason = nullptr) -> bool {
      auto setFailureReason = [&](std::string reason) {
        if (failureReason) {
          *failureReason = std::move(reason);
        }
      };
      // LCOV_EXCL_START
      if (!targetTerm || bits.empty()) {
        // connectTermBits() is only called after target-term discovery and bit collection
        // succeed.
        return false;
      }
      // LCOV_EXCL_STOP
      SNLInstance::Terms bitTerms;
      bitTerms.reserve(targetTerm->getWidth());
      // LCOV_EXCL_START
      if (auto* scalarTerm = dynamic_cast<SNLScalarTerm*>(targetTerm)) {
        // Current scalar-term fallbacks use the dedicated instTerm->setNet() path below.
        bitTerms.push_back(scalarTerm);
        // LCOV_EXCL_STOP
      } else if (auto* busTerm = dynamic_cast<SNLBusTerm*>(targetTerm)) {
        auto termMSB = busTerm->getMSB();
        auto termLSB = busTerm->getLSB();
        auto termStep = termLSB <= termMSB ? 1 : -1;
        for (auto termBit = termLSB; termBit != termMSB + termStep; termBit += termStep) {
          auto* bitTerm = busTerm->getBit(termBit);
          if (!bitTerm) {
            return false; // LCOV_EXCL_LINE
          }
          bitTerms.push_back(bitTerm);
        }
      } else {
        return false; // LCOV_EXCL_LINE
      }

      if (bitTerms.empty()) {
        return false; // LCOV_EXCL_LINE
      }

      if (bits.size() > bitTerms.size()) {
        std::ostringstream reason;
        reason << "term width is " << bitTerms.size()
               << ", actual width is " << bits.size()
               << ", direction is " << describeTermDirection(targetTerm->getDirection());
        setFailureReason(reason.str());
        return false;
      }

      const bool truncatedOutputConnection = bits.size() < bitTerms.size();
      if (truncatedOutputConnection) {
        if (targetTerm->getDirection() != SNLTerm::Direction::Output) {
          std::ostringstream reason;
          reason << "term width is " << bitTerms.size()
                 << ", actual width is " << bits.size()
                 << ", direction is " << describeTermDirection(targetTerm->getDirection());
          setFailureReason(reason.str());
          return false;
        }
        // SystemVerilog permits connecting a narrower lvalue to an output
        // port; the high-order formal bits are left open. bitTerms is
        // built from declared LSB toward MSB. That is already the low-order
        // prefix for descending ranges such as [31:0], but for ascending
        // packed ranges such as [0:31] the low-order slice is the suffix.
        if (auto* outputBusTerm = dynamic_cast<SNLBusTerm*>(targetTerm);
            outputBusTerm && bitTerms.front() && bitTerms.back() &&
            bitTerms.front()->getBit() > bitTerms.back()->getBit()) {
          bitTerms.erase(bitTerms.begin(), bitTerms.end() - bits.size());
        } else {
          bitTerms.resize(bits.size());
        }
      }
      auto connectedBits = bits;
      if (targetTerm->getDirection() != SNLTerm::Direction::Input) {
        // LCOV_EXCL_START
        // Slang rejects output/inout port actuals containing constants in
        // parser-backed construction before this normalization is reached.
        for (auto& bit: connectedBits) {
          if (bit && bit->isAssignConstant()) {
            bit = nullptr;
          }
        }
        // LCOV_EXCL_STOP
      }
      if (auto* busTerm = dynamic_cast<SNLBusTerm*>(targetTerm)) {
        if (!truncatedOutputConnection && connectedBits.size() == bitTerms.size()) {
          PackedNetRef packedRef;
          if (tryGetPackedNetRef(connectedBits, packedRef) && packedRef.net) {
            try {
              inst->setTermNet(busTerm, packedRef.net, packedRef.msb, packedRef.lsb);
              return true;
            } catch (const NLException& e) { // LCOV_EXCL_START
              setFailureReason(e.what());
              return false;
            } // LCOV_EXCL_STOP
          }
        }
      }
      try {
        inst->setTermsNets(bitTerms, connectedBits);
        // LCOV_EXCL_START
      } catch (const NLException& e) {
        setFailureReason(e.what());
        return false;
      }
      // LCOV_EXCL_STOP
      return true;
    };

    if (auto scalarTerm = dynamic_cast<SNLScalarTerm*>(term)) {
      if (net) {
        auto instTerm = inst->getInstTerm(scalarTerm);
        if (instTerm) {
          if (scalarTerm->getDirection() != SNLTerm::Direction::Input &&
              net->isAssignConstant()) {
            // LCOV_EXCL_START
            // Slang rejects scalar output ports tied directly to constants
            // before parser-backed construction reaches this point.
            continue;
            // LCOV_EXCL_STOP
          }
          try {
            instTerm->setNet(net);
            continue;
            // LCOV_EXCL_START
          } catch (const NLException& e) {
            std::vector<SNLBitNet*> connectionBits;
            if (resolveExactWidthConnectionBits(1, connectionBits)) {
              try {
                instTerm->setNet(connectionBits.front());
                continue;
              } catch (const NLException& fallbackException) {
                reportInstanceConnectionFailure(fallbackException.what());
                continue;
              }
            }
            if (resolveInputWidthConnectionBits(1, connectionBits)) {
              try {
                instTerm->setNet(connectionBits.front());
                continue;
              } catch (const NLException& fallbackException) {
                reportInstanceConnectionFailure(fallbackException.what());
                continue;
              }
            }
            reportInstanceConnectionFailure(e.what());
            continue;
          }
          // LCOV_EXCL_STOP
        } // LCOV_EXCL_LINE
      } // LCOV_EXCL_LINE
      std::vector<SNLBitNet*> connectionBits;
      if (resolveSelectableConnectionBits(1, connectionBits) ||
          resolveExactWidthConnectionBits(1, connectionBits) ||
          resolveInputWidthConnectionBits(1, connectionBits)) {
        auto instTerm = inst->getInstTerm(scalarTerm);
        if (instTerm) {
          try {
            auto* connectionBit = connectionBits.front();
            if (scalarTerm->getDirection() != SNLTerm::Direction::Input &&
                connectionBit && connectionBit->isAssignConstant()) {
              // LCOV_EXCL_START
              // Slang rejects scalar output ports tied to constant-only
              // expressions before parser-backed construction reaches this.
              continue;
              // LCOV_EXCL_STOP
            }
            instTerm->setNet(connectionBit);
            // LCOV_EXCL_START
          } catch (const NLException& e) {
            reportInstanceConnectionFailure(e.what());
            continue;
          }
          // LCOV_EXCL_STOP
        }
        continue;
      }
      std::ostringstream reason;
      reason << "Unsupported instance connection expression for port '" << portName
             << "' on instance '" << inst->getName().getString() << "'";
      reportUnsupportedError(reason.str(), exprSourceRange);
      continue;
    }
    auto busTerm = dynamic_cast<SNLBusTerm*>(term);
    auto busNet = dynamic_cast<SNLBusNet*>(net);
    if (busTerm && !busNet) {
      std::vector<SNLBitNet*> connectionBits;
      std::string failureReason;
      if (resolveSelectableConnectionBits(busTerm->getWidth(), connectionBits) ||
          resolveExactWidthConnectionBits(busTerm->getWidth(), connectionBits) ||
          resolveInputWidthConnectionBits(busTerm->getWidth(), connectionBits) ||
          resolveOutputLValueConnectionBits(busTerm->getWidth(), connectionBits)) { // LCOV_EXCL_LINE
        // LCOV_EXCL_START
        if (connectTermBits(busTerm, connectionBits, &failureReason)) {
          continue;
        }
        if (!failureReason.empty()) {
          reportInstanceConnectionFailure(failureReason);
          continue;
        }
        // LCOV_EXCL_STOP
      } // LCOV_EXCL_LINE
    }
    if (!busTerm || !busNet) {
      std::ostringstream reason;
      reason << "Unsupported instance connection net/term compatibility for port '"
             << portName << "' on instance '" << inst->getName().getString() << "'";
      reportUnsupportedError(reason.str(), exprSourceRange);
      continue;
    }
    std::string failureReason;
    if (!connectTermBits(busTerm, collectBits(busNet), &failureReason)) {
      std::vector<SNLBitNet*> connectionBits;
      // LCOV_EXCL_START
      if (resolveExactWidthConnectionBits(busTerm->getWidth(), connectionBits)) {
        if (connectTermBits(busTerm, connectionBits, &failureReason)) {
          continue;
        }
        if (!failureReason.empty()) {
          reportInstanceConnectionFailure(failureReason);
          continue;
      } // LCOV_EXCL_LINE
    }
      if (resolveInputWidthConnectionBits(busTerm->getWidth(), connectionBits)) {
        if (connectTermBits(busTerm, connectionBits, &failureReason)) {
          continue;
        }
        if (!failureReason.empty()) {
          reportInstanceConnectionFailure(failureReason);
          continue;
        }
      }
      if (resolveOutputLValueConnectionBits(busTerm->getWidth(), connectionBits)) {
        if (connectTermBits(busTerm, connectionBits, &failureReason)) {
          continue;
        }
        if (!failureReason.empty()) {
          reportInstanceConnectionFailure(failureReason);
          continue;
        }
      }
      if (!failureReason.empty()) {
        reportInstanceConnectionFailure(failureReason);
        continue;
      }
      std::ostringstream reason;
      reason << "Unsupported instance connection net/term compatibility for port '"
             << portName << "' on instance '" << inst->getName().getString() << "'";
      reportUnsupportedError(reason.str(), exprSourceRange);
      // LCOV_EXCL_STOP
    }
  }
}
}  // namespace naja::NL::svconstructor

namespace naja::NL {

SNLSVConstructor::SNLSVConstructor(NLLibrary* library):
  library_(library)
{}

void SNLSVConstructor::construct(const Paths& paths) {
  construct(paths, ConstructOptions{});
}

void SNLSVConstructor::construct(const std::filesystem::path& path) {
  construct(path, ConstructOptions{});
}

void SNLSVConstructor::construct(const Paths& paths, const ConstructOptions& options) {
  NajaPerf::Scope scope("SNLSVConstructor::construct");
  SNLSVConstructorImpl impl(library_, options, progress_ ? &progress_ : nullptr);
  impl.construct(paths);
  progress_.finish();
  progress_.begin("done");
}

void SNLSVConstructor::construct(const std::filesystem::path& path, const ConstructOptions& options) {
  construct(Paths{path}, options);
}

}  // namespace naja::NL
