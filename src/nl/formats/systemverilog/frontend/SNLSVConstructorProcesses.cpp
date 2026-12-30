// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

#include <numeric>

namespace naja::NL::svconstructor {

void SNLSVConstructorImpl::createFormalProperties(SNLDesign* design, const InstanceBodySymbol& body) {
  using P = NLDB0::FormalProperty;
  auto* sourceManager = compilation_->getSourceManager();
  const auto sourceSlice = [&](slang::SourceRange range) -> std::optional<std::string> {
    const auto start = range.start(), end = range.end();
    if (!start.valid() || !end.valid() || !sourceManager->isFileLoc(start) ||
        !sourceManager->isFileLoc(end) || start.buffer() != end.buffer() || end <= start)
      return std::nullopt;
    const auto text = sourceManager->getSourceText(start.buffer());
    if (end.offset() > text.size()) return std::nullopt;
    return std::string(text.substr(start.offset(), end.offset() - start.offset()));
  };
  const auto verbatim = [&](const slang::syntax::SyntaxNode& syntax) {
    return sourceSlice(syntax.sourceRange());
  };
  const auto print = [&](const slang::syntax::SyntaxNode& syntax, bool expandMacros) {
    slang::syntax::SyntaxPrinter printer(*sourceManager);
    printer.setExpandMacros(expandMacros).setSquashNewlines(false).setIncludeSource(false);
    return printer.print(syntax).str();
  };
  auto collect = [&](const Symbol& symbol) {
    if (symbol.kind != SymbolKind::ProceduralBlock) return;
    const auto& block = symbol.as<slang::ast::ProceduralBlockSymbol>();
    ConcurrentAssertionVisitor statements;
    statements.visit(block.getBody());
    // An immediate assertion is captured like a concurrent one, with the
    // references of its condition, of the conditions of the statements around
    // it and of the event control of its block. The reader of the property
    // gives it its meaning.
    ImmediateAssertionVisitor immediates;
    if (options_.preserveAssertions &&
        block.procedureKind != slang::ast::ProceduralBlockKind::Initial &&
        block.procedureKind != slang::ast::ProceduralBlockKind::Final)
      immediates.visit(block.getBody());
    const auto capture = [&](const auto* assertion, const std::vector<const Statement*>& around) {
      constexpr bool immediate = std::is_same_v<
          std::remove_cvref_t<decltype(*assertion)>, slang::ast::ImmediateAssertionStatement>;
      if (!options_.preserveAssertions) {
        reportUnsupportedWarning("ignored_concurrent_assertion",
            "discarding concurrent assertion because preserve_assertions is disabled",
            getSourceRange(*assertion));
        return;
      }
      bool failed = false;
      const auto fail = [&](const std::string& reason) {
        if (immediate) {
          // Designs with immediate assertions loaded before these were
          // captured: what cannot be bound is left out and the load goes on.
          reportUnsupportedWarning("incomplete_immediate_assertion",
              "immediate assertion is not fully captured: " + reason,
              getSourceRange(*assertion));
          return;
        }
        failed = true;
        reportUnsupportedError("Cannot capture concurrent assertion: " + reason,
            getSourceRange(*assertion));
      };
      if ((!immediate && !block.isFromAssertion) || !assertion->syntax) {
        fail(immediate ? "it has no source text"
                       : "only module-level concurrent assertions have source-context capture");
        return;
      }
      P property;
      property.sourceFormat = "systemverilog";
      switch (assertion->assertionKind) {
        case slang::ast::AssertionKind::Assert: property.kind = P::Kind::Assert; break;
        case slang::ast::AssertionKind::Assume: property.kind = P::Kind::Assume; break;
        case slang::ast::AssertionKind::CoverProperty: property.kind = P::Kind::Cover; break;
        default: fail("only assert, assume and cover property are captured"); return;
      }
      using Syntax = std::conditional_t<immediate,
          slang::syntax::ImmediateAssertionStatementSyntax,
          slang::syntax::ConcurrentAssertionStatementSyntax>;
      const auto& syntax = assertion->syntax->template as<Syntax>();
      // The text between the parentheses: a property, or a condition.
      slang::parsing::Token openParen, closeParen;
      const slang::syntax::SyntaxNode* inner = nullptr;
      if constexpr (immediate) {
        openParen = syntax.expr->openParen;
        closeParen = syntax.expr->closeParen;
        inner = syntax.expr->expression;
      } else {
        openParen = syntax.openParen;
        closeParen = syntax.closeParen;
        inner = syntax.propertySpec;
      }
      if (auto text = sourceSlice(slang::SourceRange(openParen.range().end(), closeParen.location())))
        property.text = *text;
      else {
        property.textOrigin = P::TextOrigin::MacroExpansion;
        property.text = print(*inner, true);
      }
      property.statementText = print(syntax, true);
      property.originalText = verbatim(syntax).value_or(print(syntax, false));
      // A macro that expands to several statements is printed with the first.
      if (property.originalText.empty()) property.originalText = property.statementText;
      std::vector<SNLBitNet*> data;
      std::unordered_set<const Symbol*> declarations;
      std::unordered_set<const Symbol*> references;
      const auto declaration = [&](const Symbol& declared) {
        if (!declarations.insert(&declared).second) return;
        if (declared.kind == SymbolKind::Parameter) {
          const auto& parameter = declared.as<slang::ast::ParameterSymbol>();
          property.contextText += "localparam " + specializationType(parameter.getType()) + " " +
              std::string(parameter.name) + " = " + parameter.getValue().toString() + ";\n";
        } else if (auto* declaredSyntax = declared.getSyntax()) {
          property.contextText += print(*declaredSyntax, true) + "\n";
        }
      };
      // Delay bounds and genvars can be folded out of the assertion AST.
      // Keep their elaborated values without rewriting the stored source.
      for (auto* scope = block.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        for (const auto& member : scope->members())
          if (member.kind == SymbolKind::Parameter) declaration(member);
        if (&scope->asSymbol() == &body) break;
      }
      FormalSourceVisitor visitor;
      visitor.declaration = declaration;
      visitor.clocking = [&](const slang::ast::ClockingBlockSymbol& clocking) {
        const auto* scope = clocking.getParentScope();
        if (!scope || scope->getContainingInstance() != &body) {
          fail("clocking event cannot be bound within this module");
          return;
        }
        visitor.visitClocking(clocking);
      };
      const slang::ast::SubroutineSymbol* activeFunction = nullptr;
      std::unordered_set<const slang::ast::SubroutineSymbol*> activeFunctions;
      visitor.call = [&](const slang::ast::CallExpression& call) {
        using namespace slang::ast;
        if (call.isSystemCall()) {
          const auto name = call.getSubroutineName();
          if (name == "$global_clock" || name.ends_with("_gclk")) {
            const auto& info = std::get<CallExpression::SystemCallInfo>(call.subroutine);
            const auto* clock = compilation_->getGlobalClockingAndNoteUse(*info.scope);
            if (!clock || clock->kind != SymbolKind::ClockingBlock) {
              fail("missing global clocking declaration");
            } else {
              visitor.clocking(clock->as<ClockingBlockSymbol>());
            }
          }
          if (activeFunction && (call.hasOutputArgs() || call.getSubroutineKind() != SubroutineKind::Function)) {
            fail("function context contains a system task or an output argument");
          }
          return;
        }
        const auto* function = std::get<0>(call.subroutine);
        if (!function || function->getParentScope() != &body || !function->getSyntax() ||
            function->subroutineKind != SubroutineKind::Function ||
            function->defaultLifetime != VariableLifetime::Automatic ||
            std::ranges::any_of(function->getArguments(), [](const auto* argument) {
              return argument->direction != ArgumentDirection::In;
            })) {
          fail("call requires a module-local automatic function with input arguments");
          return;
        }
        if (declarations.contains(function)) return;
        if (!activeFunctions.insert(function).second) {
          fail("recursive function context: " + std::string(function->name));
          return;
        }
        const auto* previous = activeFunction;
        activeFunction = function;
        visitor.visit(function->getBody());
        activeFunction = previous;
        activeFunctions.erase(function);
        declaration(*function);
      };
      visitor.write = [&](const Expression& lhs) {
        if (!activeFunction) return;
        const ValueSymbol* target = nullptr;
        if (!tryGetRootValueSymbolReference(lhs, target) || !target ||
            !isSymbolInSubroutineScope(*target, *activeFunction)) {
          fail("function context writes a non-local value");
        }
      };
      visitor.reference = [&](const Expression& expr) {
        const auto& value = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (activeFunction && expr.kind == slang::ast::ExpressionKind::NamedValue &&
            isSymbolInSubroutineScope(value, *activeFunction)) return;
        if (value.kind == SymbolKind::Parameter || value.kind == SymbolKind::EnumValue) {
          declaration(value); return;
        }
        if (value.kind == SymbolKind::LocalAssertionVar) return;
        if (!references.insert(&value).second) return;
        if (expr.kind == slang::ast::ExpressionKind::HierarchicalValue ||
            (value.kind != SymbolKind::Net && value.kind != SymbolKind::Variable) ||
            !value.getType().isIntegral()) {
          fail("reference cannot be bound to a local packed net: " + std::string(value.name)); return;
        }
        auto* net = getLoweredValueSymbolNet(design, value);
        if (!net) net = design->getNet(NLName(getLoweredSymbolName(value)));
        if (!net) { fail("missing net for " + std::string(value.name)); return; }
        auto bits = collectBits(net);
        if (bits.size() != value.getType().getBitWidth()) {
          fail("net width differs from source symbol " + std::string(value.name)); return;
        }
        auto name = value.getHierarchicalPath();
        const auto prefix = body.getHierarchicalPath() + ".";
        if (name.starts_with(prefix)) name.erase(0, prefix.size());
        if (name.empty()) name = std::string(value.name);
        property.bindings.push_back({name, specializationType(value.getType()), data.size(),
            bits.size(), value.getType().isSigned(), value.getType().isFourState()});
        data.insert(data.end(), bits.begin(), bits.end());
      };
      if constexpr (immediate) {
        // No default clocking or disable condition applies: the block gives
        // the clock, and the statements around the assertion its conditions.
        if (block.getBody().kind == slang::ast::StatementKind::Timed)
          visitor.visit(block.getBody().template as<slang::ast::TimedStatement>().timing);
        for (const auto* statement : around) {
          if (statement->kind == slang::ast::StatementKind::Conditional) {
            for (const auto& condition : statement->template as<slang::ast::ConditionalStatement>().conditions)
              visitor.visit(*condition.expr);
          } else if (statement->kind == slang::ast::StatementKind::Case) {
            const auto& choice = statement->template as<slang::ast::CaseStatement>();
            visitor.visit(choice.expr);
            for (const auto& item : choice.items)
              for (const auto* expression : item.expressions) visitor.visit(*expression);
          }
        }
        visitor.visit(assertion->cond);
      } else {
      // Preserve inherited contexts as text and connect their signal references.
      if (const auto* clocking = compilation_->getDefaultClocking(*block.getParentScope())) {
        if (clocking->kind == SymbolKind::ClockingBlock)
          visitor.clocking(clocking->as<slang::ast::ClockingBlockSymbol>());
        else
          declaration(*clocking);
      }
      if (const auto* disable = compilation_->getDefaultDisable(*block.getParentScope())) {
        if (disable->syntax)
          property.contextText += "default disable iff (" +
              verbatim(*disable->syntax).value_or(print(*disable->syntax, true)) + ");\n";
        visitor.visit(*disable);
      }
      visitor.visit(*assertion);
      }
      if (failed) return;
      if (data.empty()) data.push_back(static_cast<SNLBitNet*>(getConstNet(design, false)));
      auto* model = NLDB0::getOrCreateFormalProperty(data.size());
      NLName name;
      if (syntax.label) {
        auto label = std::string(syntax.label->name.valueText());
        if (isInsideGenerateScope(block))
          label = sanitizeName(block.getParentScope()->asSymbol().getHierarchicalPath() + "." + label);
        name = NLName(label);
        // Two blocks may hold a statement of the same label.
        if (immediate && design->getInstance(name)) name = NLName();
      }
      auto* instance = SNLInstance::create(design, model, name);
      NLDB0::setFormalProperty(instance, property);
      connectInstanceTermBits(instance, NLDB0::getFormalPropertyData(model), data);
      annotateSourceInfo(instance, getSourceRange(*assertion));
      bindLiveASTLink(instance, block);
    };
    for (const auto* assertion : statements.assertions) capture(assertion, {});
    for (const auto& site : immediates.sites) capture(site.assertion, site.around);
  };
  visitElaboratedNonGenerateMembers(body, collect);
}

void SNLSVConstructorImpl::createSequentialLogic(SNLDesign* design, const InstanceBodySymbol& body) {
  const auto moduleName = design->getName().getString();
  dffInitDigitByOutputBit_.clear();
  analyzeDFFDeclarationInitializers(design, body);
  const auto uninferredMemoryWarningThreshold =
    getUninferredMemoryWarningBitThreshold();
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  const auto makeSequentialPerfScopeName = [&](const char* phase) {
    return std::string("SNLSVConstructorImpl::createSequentialLogic.") + phase + "(" +
           moduleName + ")";
  };
  const auto makeProceduralBlockPerfScopeName =
    [&](const char* phase, const slang::ast::ProceduralBlockSymbol& block) {
      std::ostringstream name;
      name << "SNLSVConstructorImpl::createSequentialLogic." << phase << "(" << moduleName;
      if (auto sourceInfo = getSourceInfo(getSourceRange(block))) {
        name << ":" << sourceInfo->line;
      }
      name << ")";
      return name.str();
    };
#endif
  std::vector<const slang::ast::ProceduralBlockSymbol*> proceduralBlocks;
  auto collectProceduralBlock = [&](const Symbol& sym) {
    if (sym.kind == SymbolKind::ProceduralBlock) {
      proceduralBlocks.push_back(&sym.as<slang::ast::ProceduralBlockSymbol>());
    }
  };
  visitElaboratedNonGenerateMembers(body, collectProceduralBlock);
  // Report source delays once, independently of speculative lowering and
  // loop replay. Only time delays are erased; event controls remain effects.
  std::unordered_set<const slang::ast::SubroutineSymbol*> visitedTimingSubroutines;
  for (const auto* block : proceduralBlocks) {
    auto visitor = slang::ast::makeVisitor(
      [&](auto& visitor, const slang::ast::CallExpression& call) {
        if (!call.isSystemCall() && call.subroutine.index() == 0) {
          const auto* subroutine = std::get<0>(call.subroutine);
          if (subroutine && visitedTimingSubroutines.insert(subroutine).second) {
            subroutine->getBody().visit(visitor);
          }
        }
        visitor.visitDefault(call);
      },
      [&](auto& visitor, const slang::ast::TimedStatement& statement) {
        if (statement.timing.kind == slang::ast::TimingControlKind::Delay) {
          reportWarning("ignored_delay_control", "ignoring delay control during synthesis",
            statement.timing.sourceRange);
        }
        visitor.visitDefault(statement);
      },
      [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
        if (const auto* timing = assignment.timingControl) {
          if (timing->kind == slang::ast::TimingControlKind::Delay) {
            reportWarning("ignored_delay_control", "ignoring intra-assignment delay during synthesis",
              timing->sourceRange);
          } else {
            reportUnsupportedError("unsupported intra-assignment event control", timing->sourceRange);
          }
        }
        visitor.visitDefault(assignment);
      });
    block->getBody().visit(visitor);
  }
  for (const auto* blockPtr : proceduralBlocks) {
    if (!blockPtr ||
        blockPtr->procedureKind != slang::ast::ProceduralBlockKind::Initial ||
        handledInitialBlocks_.contains(blockPtr)) {
      continue;
    }
    std::string ignoredFailureReason;
    if (analyzeDFFInitialBlock(design, *blockPtr, ignoredFailureReason)) {
      handledInitialBlocks_.insert(blockPtr);
    }
  }
  for (const auto* blockPtr : proceduralBlocks) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.proceduralBlocksVisited;
    maybeWriteSVPerfReportSnapshot();
#endif
    const auto& block = *blockPtr;
    auto blockSourceRange = getSourceRange(block);
    const auto context = [](slang::ast::ProceduralBlockKind kind) {
      using BlockKind = slang::ast::ProceduralBlockKind;
      switch (kind) {
        case BlockKind::AlwaysComb: return "always_comb";
        case BlockKind::AlwaysFF: return "always_ff";
        case BlockKind::AlwaysLatch: return "always_latch";
        case BlockKind::Initial: return "initial";
        case BlockKind::Final: return "final";
        default: return "always";
      }
    };
    const auto diagnosticGuard = enterDiagnosticContext(
      design, context(block.procedureKind), &block.getBody(), nullptr);
    auto lowerCombinationalBlock = [
      &](const Statement& combinationalStmt,
         bool allowNonBlockingAssignments = false) {
      std::unordered_set<const slang::ast::ValueSymbol*> ignoredSymbols;
      const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbolsPtr = nullptr;
      for (const auto& memory : inferredMemories_) {
        if (!memory.lowered) {
          continue;
        }
        if (memory.combBlock == &block && memory.shadowSymbol) {
          ignoredSymbols.insert(memory.shadowSymbol);
        }
        if (memory.commitBlock == &block && memory.commitSymbol) {
          ignoredSymbols.insert(memory.commitSymbol);
        }
      }
      if (!ignoredSymbols.empty()) {
        ignoredSymbolsPtr = &ignoredSymbols;
      }
      warnLargeUninferredMemoryAssignments(
        combinationalStmt,
        moduleName,
        ignoredSymbolsPtr,
        uninferredMemoryWarningThreshold);
      std::string combFailureReason;
      if (!lowerCombinationalProceduralBlock(
            design,
            combinationalStmt,
            blockSourceRange,
            combFailureReason,
            ignoredSymbolsPtr,
            allowNonBlockingAssignments)) {
        std::ostringstream reason;
        reason << "Unsupported combinational block in module '" << moduleName << "'";
        if (!combFailureReason.empty()) {
          reason << ": " << combFailureReason;
        }
        reportUnsupportedError(reason.str(), blockSourceRange);
        return false;
      }
      loweredCombinationalBlocks_.insert(&block);
      return true;
    };
    auto lowerAlwaysLatchBlock =
      [&](const Statement& latchStmt,
          const std::optional<slang::SourceRange>& latchSourceRange,
          std::string& latchFailureReason) -> bool {
      AlwaysLatchPattern pattern;
      if (!extractAlwaysLatchPattern(latchStmt, pattern)) {
        return lowerIndependentLatchWrites(
          design, latchStmt, latchSourceRange, latchFailureReason);
      }

      auto* lhsNet = resolveExpressionNet(design, *pattern.lhs);
      std::vector<SNLBitNet*> lhsBits;
      std::string lhsFailureReason;
      if (!resolveAssignmentLHSBits(
            design,
            *pattern.lhs,
            lhsBits,
            &lhsFailureReason,
            true) ||
          lhsBits.empty()) {
        latchFailureReason = "unable to resolve latch assignment LHS bits";
        if (!lhsFailureReason.empty()) {
          latchFailureReason += " (" + lhsFailureReason + ")";
        }
        return false;
      }

      const auto* savedActiveSequentialASTSymbol = activeSequentialASTSymbol_;
      const slang::ast::ValueSymbol* trackedSymbol = nullptr;
      if (tryGetRootValueSymbolReference(*pattern.lhs, trackedSymbol)) {
        activeSequentialASTSymbol_ = trackedSymbol;
      }
      const auto activeSequentialASTSymbolGuard = slang::ScopeGuard([&]() {
        activeSequentialASTSymbol_ = savedActiveSequentialASTSymbol;
      });

      auto baseName = getExpressionBaseName(*pattern.lhs);
      if (baseName.empty() && lhsNet && !lhsNet->isUnnamed()) {
        // LCOV_EXCL_START
        // The current always_latch lowering path only reaches here for plain named nets.
        // Keep the fallback for future latch LHS support that might route selected named
        // nets (for example member or element selects) through resolveExpressionNet().
        baseName = lhsNet->getName().getString();
        // LCOV_EXCL_STOP
      } // LCOV_EXCL_LINE

      auto getActionSourceRange = [&](const AssignAction& action) {
        if (action.rhs) {
          return getSourceRange(*action.rhs);
        }
        return latchSourceRange; // LCOV_EXCL_LINE
      };

      auto lowerLatchAssignment =
        [&](const Expression& lhsExpr,
            const AssignAction& action,
            SNLBitNet* actionEnableNet) -> bool {
        auto* actionLhsNet = resolveExpressionNet(design, lhsExpr);
        std::vector<SNLBitNet*> actionLhsBits;
        std::string actionLhsFailureReason;
        if (!resolveAssignmentLHSBits(
              design,
              lhsExpr,
              actionLhsBits,
              &actionLhsFailureReason,
              true) ||
            actionLhsBits.empty()) {
          latchFailureReason = "unable to resolve latch assignment LHS bits";
          if (!actionLhsFailureReason.empty()) {
            latchFailureReason += " (" + actionLhsFailureReason + ")";
          }
          return false;
        }

        auto actionBaseName = getExpressionBaseName(lhsExpr);
        if (actionBaseName.empty() && actionLhsNet && !actionLhsNet->isUnnamed()) {
          actionBaseName = actionLhsNet->getName().getString(); // LCOV_EXCL_LINE
        }

        std::vector<SNLBitNet*> actionIncrementerBits;
        if (needsIncrementerForAction(design, actionLhsNet, action)) {
          auto* incNet = getOrCreateNamedNet(
            design,
            joinName("inc", actionBaseName),
            actionLhsNet,
            latchSourceRange);
          auto incBits = collectBits(incNet);
          actionIncrementerBits = buildIncrementer(
            design,
            actionLhsBits,
            incBits,
            latchSourceRange);
        }

        auto dataBits = buildAssignBits(
          design,
          action,
          actionLhsNet,
          actionLhsBits,
          &actionIncrementerBits,
          getActionSourceRange(action));
        if (dataBits.empty()) {
          return false;
        }

        bool emittedVectorLatch = false;
        if (actionLhsBits.size() > 1) {
          emittedVectorLatch = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDLatch(actionLhsBits.size()),
            actionEnableNet,
            "E",
            dataBits,
            actionLhsBits,
            latchSourceRange);
        }
        if (!emittedVectorLatch) {
          for (size_t i = 0; i < actionLhsBits.size(); ++i) {
            createDLatchInstance(
              design,
              actionEnableNet,
              dataBits[i],
              actionLhsBits[i],
              latchSourceRange);
          }
        }
        return true;
      };

      auto enableSourceRange = getSourceRange(*pattern.enableCond);
      auto* enableNet = resolvePatternConditionNet(
        design,
        *pattern.enableCond,
        pattern.enablePattern,
        joinName("latch_en", baseName),
        enableSourceRange);
      if (!enableNet) {
        latchFailureReason = "unable to resolve latch enable condition net";
        return false;
      }

      if (!pattern.additionalBranches.empty()) {
        if (pattern.hasDefault &&
            (!pattern.defaultLhs ||
             !sameLhs(pattern.defaultLhs, pattern.lhs))) {
          latchFailureReason =
            "priority always_latch chain assigns a different LHS in its final else branch";
          return false;
        }

        std::vector<AlwaysLatchPattern::PriorityBranch> branches;
        branches.reserve(1 + pattern.additionalBranches.size());
        branches.push_back(
          AlwaysLatchPattern::PriorityBranch {
            pattern.enableCond,
            pattern.enablePattern,
            pattern.dataAction
          });
        branches.insert(
          branches.end(),
          pattern.additionalBranches.begin(),
          pattern.additionalBranches.end());

        std::vector<SNLBitNet*> incrementerBits;
        bool needsIncrementer = false;
        for (const auto& branch : branches) {
          needsIncrementer =
            needsIncrementer ||
            needsIncrementerForAction(design, lhsNet, branch.action);
        }
        if (pattern.hasDefault) {
          needsIncrementer =
            needsIncrementer ||
            needsIncrementerForAction(
              design,
              lhsNet,
              pattern.defaultAction);
        }
        if (needsIncrementer) {
          auto* incNet = getOrCreateNamedNet(
            design,
            joinName("inc", baseName),
            lhsNet,
            latchSourceRange);
          auto incBits = collectBits(incNet);
          incrementerBits = buildIncrementer(
            design,
            lhsBits,
            incBits,
            latchSourceRange);
        }

        if (pattern.hasDefault) {
          auto defaultBits = buildAssignBits(
            design,
            pattern.defaultAction,
            lhsNet,
            lhsBits,
            &incrementerBits,
            getActionSourceRange(pattern.defaultAction));
          if (defaultBits.empty()) {
            return false;
          }
          const bool explicitSelfAssignment =
            pattern.defaultAction.stepDelta == 0 &&
            pattern.defaultAction.rhs &&
            sameLhs(pattern.defaultAction.rhs, pattern.lhs);
          const bool bitwiseSelfAssignment =
            defaultBits.size() == lhsBits.size() &&
            std::equal(
              defaultBits.begin(),
              defaultBits.end(),
              lhsBits.begin());
          if (!explicitSelfAssignment && !bitwiseSelfAssignment) {
            latchFailureReason =
              "priority always_latch chain final else branch is not a hold";
            return false;
          }
        }

        std::vector<SNLBitNet*> branchEnableBits;
        branchEnableBits.reserve(branches.size());
        for (size_t branchIndex = 0;
             branchIndex < branches.size();
             ++branchIndex) {
          const auto& branch = branches[branchIndex];
          const auto branchSourceRange =
            getSourceRange(*branch.condition);
          auto* branchEnable = resolvePatternConditionNet(
            design,
            *branch.condition,
            branch.conditionPattern,
            joinName(
              "latch_en_" + std::to_string(branchIndex),
              baseName),
            branchSourceRange);
          if (!branchEnable) {
            latchFailureReason =
              "unable to resolve priority latch enable condition net";
            return false;
          }
          branchEnableBits.push_back(branchEnable);
        }

        std::vector<SNLBitNet*> dataBits = lhsBits;
        for (size_t reverseIndex = branches.size();
             reverseIndex > 0;
             --reverseIndex) {
          const size_t branchIndex = reverseIndex - 1;
          const auto& branch = branches[branchIndex];
          auto branchDataBits = buildAssignBits(
            design,
            branch.action,
            lhsNet,
            lhsBits,
            &incrementerBits,
            getActionSourceRange(branch.action));
          if (branchDataBits.empty()) {
            return false;
          }
          std::vector<SNLBitNet*> mergedBits;
          if (!createMux2Instance(
                design,
                branchEnableBits[branchIndex],
                dataBits,
                branchDataBits,
                mergedBits,
                getSourceRange(*branch.condition),
                nullptr,
                true)) {
            // LCOV_EXCL_START -- primitive library construction is infallible here
            latchFailureReason =
              "unable to build priority always_latch data mux";
            return false;
            // LCOV_EXCL_STOP
          }
          dataBits = std::move(mergedBits);
        }

        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
        SNLBitNet* combinedEnable = const0;
        for (auto* branchEnable : branchEnableBits) {
          if (combinedEnable == const1 || branchEnable == const0) {
            continue;
          }
          if (branchEnable == const1) {
            combinedEnable = const1;
            continue;
          }
          if (combinedEnable == const0) {
            combinedEnable = branchEnable;
            continue;
          }
          combinedEnable = getSingleBitNet(createBinaryGate(
            design,
            NLDB0::GateType(NLDB0::GateType::Or),
            combinedEnable,
            branchEnable,
            nullptr,
            latchSourceRange));
          if (!combinedEnable) {
            // LCOV_EXCL_START -- primitive library construction is infallible here
            latchFailureReason =
              "unable to build priority always_latch combined enable";
            return false;
            // LCOV_EXCL_STOP
          }
        }

        bool emittedVectorLatch = false;
        if (lhsBits.size() > 1) {
          emittedVectorLatch = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDLatch(lhsBits.size()),
            combinedEnable,
            "E",
            dataBits,
            lhsBits,
            latchSourceRange);
        }
        if (!emittedVectorLatch) {
          for (size_t i = 0; i < lhsBits.size(); ++i) {
            createDLatchInstance(
              design,
              combinedEnable,
              dataBits[i],
              lhsBits[i],
              latchSourceRange);
          }
        }
        return true;
      }

      if (pattern.hasDefault &&
          pattern.defaultLhs &&
          !sameLhs(pattern.defaultLhs, pattern.lhs)) {
        if (!lowerLatchAssignment(*pattern.lhs, pattern.dataAction, enableNet)) {
          return false;
        }

        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
        SNLBitNet* falseEnableNet = nullptr;
        if (enableNet == const0) {
          falseEnableNet = const1;
        } else if (enableNet == const1) {
          falseEnableNet = const0;
        } else {
          falseEnableNet =
            createNotBitGate(design, enableNet, enableSourceRange);
        }
        if (!falseEnableNet) {
          latchFailureReason = "unable to build latch else enable condition net"; // LCOV_EXCL_LINE
          return false; // LCOV_EXCL_LINE
        }
        return lowerLatchAssignment(
          *pattern.defaultLhs,
          pattern.defaultAction,
          falseEnableNet);
      }

      std::vector<SNLBitNet*> incrementerBits;
      if (needsIncrementerForAction(design, lhsNet, pattern.dataAction) ||
          (pattern.hasDefault &&
           needsIncrementerForAction(design, lhsNet, pattern.defaultAction))) {
        auto* incNet = getOrCreateNamedNet(
          design,
          joinName("inc", baseName),
          lhsNet,
          latchSourceRange);
        auto incBits = collectBits(incNet);
        incrementerBits = buildIncrementer(
          design,
          lhsBits,
          incBits,
          latchSourceRange);
      }

      auto dataBits = buildAssignBits(
        design,
        pattern.dataAction,
        lhsNet,
        lhsBits,
        &incrementerBits,
        getActionSourceRange(pattern.dataAction));
      if (dataBits.empty()) {
        return false;
      }

      bool defaultIsHold = !pattern.hasDefault;
      if (pattern.hasDefault) {
        auto defaultBits = buildAssignBits(
          design,
          pattern.defaultAction,
          lhsNet,
          lhsBits,
          &incrementerBits,
          getActionSourceRange(pattern.defaultAction));
        if (defaultBits.empty()) {
          return false;
        }
        const bool explicitSelfAssignment =
          pattern.defaultAction.stepDelta == 0 &&
          pattern.defaultAction.rhs &&
          sameLhs(pattern.defaultAction.rhs, pattern.lhs);
        const bool bitwiseSelfAssignment =
          defaultBits.size() == lhsBits.size() &&
          std::equal(defaultBits.begin(), defaultBits.end(), lhsBits.begin());
        defaultIsHold = explicitSelfAssignment || bitwiseSelfAssignment;
      }

      if (!defaultIsHold) {
        latchFailureReason =
          "always_latch currently supports only implicit or explicit hold default branches";
        return false;
      }

      bool emittedVectorLatch = false;
      if (lhsBits.size() > 1) {
        emittedVectorLatch = createVectorSequentialInstance(
          design,
          NLDB0::getOrCreateDLatch(lhsBits.size()),
          enableNet,
          "E",
          dataBits,
          lhsBits,
          latchSourceRange);
      }
      if (!emittedVectorLatch) {
        for (size_t i = 0; i < lhsBits.size(); ++i) {
          createDLatchInstance(
            design,
            enableNet,
            dataBits[i],
            lhsBits[i],
            latchSourceRange);
        }
      }
      return true;
    };
    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb) {
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeProceduralBlockPerfScopeName("lowerAlwaysCombBlock", block));
        ++svPerfReport_.alwaysCombBlocksVisited;
        noteSVPerfProgress();
#endif
        if (lowerCombinationalBlock(block.getBody())) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
          ++svPerfReport_.alwaysCombBlocksLowered;
          noteSVPerfProgress();
#endif
        }
      }
      continue;
    }

    if (block.procedureKind == slang::ast::ProceduralBlockKind::Initial) {
      if (handledInitialBlocks_.contains(&block)) {
        continue;
      }
      std::string dffInitFailureReason;
      if (analyzeDFFInitialBlock(design, block, dffInitFailureReason)) {
        handledInitialBlocks_.insert(&block); // LCOV_EXCL_LINE - successful init blocks are handled in the prepass
        continue; // LCOV_EXCL_LINE
      }
      std::unordered_set<const slang::ast::ValueSymbol*> assignmentRoots;
      collectInitialAssignmentRoots(block.getBody(), assignmentRoots);
      if (evaluateInitialSelfCheck(block, assignmentRoots)) {
        reportUnsupportedWarning(
          "evaluated_initial_check",
          "evaluated a constant initial self-check with no externally visible assignments",
          blockSourceRange);
        continue;
      }
      size_t evaluatedIterations = 0;
      std::string initialFailureReason;
      if (!analyzeConfigurationInitialStatement(
            block.getBody(), evaluatedIterations, initialFailureReason)) {
        std::ostringstream reason;
        reason << "Unsupported initial block in module '" << moduleName << "'";
        if (!assignmentRoots.empty() && !dffInitFailureReason.empty()) {
          reason << ": " << dffInitFailureReason;
        } else if (!initialFailureReason.empty()) {
          reason << ": " << initialFailureReason;
        } else if (!dffInitFailureReason.empty()) {
          reason << ": " << dffInitFailureReason; // LCOV_EXCL_LINE - fallback when configuration analysis has no reason
        }
        reportUnsupportedError(reason.str(), blockSourceRange);
      }
      continue;
    }

    if (block.procedureKind == slang::ast::ProceduralBlockKind::Final) {
      continue;
    }

    if (isIgnorableSequentialStatementTree(block.getBody())) {
      continue;
    }

    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysLatch) {
      const Statement* latchStmt = unwrapStatement(block.getBody());
      auto latchSourceRange = latchStmt ? getSourceRange(*latchStmt) : blockSourceRange;
      if (latchStmt && canLowerAlwaysLatchAsCombinational(*latchStmt)) {
        lowerCombinationalBlock(*latchStmt, true);
        continue;
      }
      std::string latchFailureReason;
      if (!latchStmt ||
          !lowerAlwaysLatchBlock(*latchStmt, latchSourceRange, latchFailureReason)) {
        if (!latchFailureReason.empty()) {
          std::ostringstream reason;
          reason << "Unsupported latch block in module '" << moduleName << "'";
          reason << ": " << latchFailureReason;
          reportUnsupportedError(reason.str(), latchSourceRange);
        }
      }
      continue;
    }

    if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
        block.procedureKind != slang::ast::ProceduralBlockKind::Always) {
      std::ostringstream reason;
      reason << "Unsupported procedural block in module '" << moduleName
             << "': unsupported procedure kind " << block.procedureKind
             << " (only always/always_ff/always_comb/always_latch are currently lowered)";
      reportUnsupportedError(reason.str(), blockSourceRange); // LCOV_EXCL_LINE
      continue;
    }
    std::unordered_set<const slang::ast::ValueSymbol*> ignoredSequentialSymbols;
    for (const auto& memory : inferredMemories_) {
      if (memory.lowered && memory.stateSymbol &&
          (memory.seqBlock == &block ||
           std::find(memory.writerBlocks.begin(), memory.writerBlocks.end(), &block) !=
             memory.writerBlocks.end())) {
        ignoredSequentialSymbols.insert(memory.stateSymbol);
      }
    }
    const auto* ignoredSequentialSymbolsPtr =
      ignoredSequentialSymbols.empty() ? nullptr : &ignoredSequentialSymbols;

    const Statement* stmt = &block.getBody();
    const TimingControl* timing = nullptr;
    if (stmt) {
      if (const auto* timed = findTimedStatement(*stmt)) {
        timing = &timed->timing;
        stmt = &timed->stmt;
      }
    }
    stmt = stmt ? unwrapStatement(*stmt) : nullptr;

    if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
        timing &&
        stmt &&
        isCombinationalAlwaysTimingControl(*timing)) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(makeProceduralBlockPerfScopeName("lowerAlwaysStarBlock", block));
      ++svPerfReport_.alwaysCombBlocksVisited;
      noteSVPerfProgress();
#endif
      if (lowerCombinationalBlock(*stmt)) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        ++svPerfReport_.alwaysCombBlocksLowered;
        noteSVPerfProgress();
#endif
      }
      continue;
    }

#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.sequentialBlocksVisited;
    noteSVPerfProgress();
#endif

    auto statementSourceRange = stmt ? getSourceRange(*stmt) : blockSourceRange;
    if (stmt && isIgnorableSequentialStatementTree(*stmt)) {
      continue;
    }

    // Warn about uninferred memories once per block, before any lowering
    // path is attempted. This must run unconditionally: a fast path that
    // successfully expands an uninferred memory into gates/flops would
    // otherwise hide the diagnostic. Warnings are deduplicated per symbol.
    if (stmt) {
      warnLargeUninferredMemoryAssignments(
        *stmt,
        moduleName,
        ignoredSequentialSymbolsPtr,
        uninferredMemoryWarningThreshold);
    }

    auto markSequentialBlockLowered = [&]() {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.sequentialBlocksLowered;
      noteSVPerfProgress();
#endif
    };

    auto getTopSequentialStatement = [&](const Statement& root) -> const Statement* {
      const Statement* current = unwrapStatement(root);
      while (current && current->kind == slang::ast::StatementKind::List) {
        const Statement* onlyStatement = nullptr;
        bool sawMultipleStatements = false;
        const auto& list = current->as<slang::ast::StatementList>().list;
        for (const auto* item : list) {
          const Statement* candidate = item ? unwrapStatement(*item) : nullptr;
          if (!candidate ||
              isIgnorableSequentialTimingStatement(*candidate) ||
              candidate->kind == slang::ast::StatementKind::Empty) {
            continue;
          }
          if (candidate->kind == slang::ast::StatementKind::VariableDeclaration) {
            const auto& declStmt =
              candidate->as<slang::ast::VariableDeclStatement>();
            if (declStmt.symbol.getInitializer() == nullptr) {
              continue;
            }
          }
          if (onlyStatement) {
            sawMultipleStatements = true;
            break;
          }
          onlyStatement = candidate;
        }
        if (!onlyStatement || sawMultipleStatements) {
          return current;
        }
        current = onlyStatement;
      }
      return current;
    };
    const Statement* topSequentialStmt =
      stmt ? getTopSequentialStatement(*stmt) : nullptr;

    if (timing && timing->kind == slang::ast::TimingControlKind::EventList &&
        timing->as<slang::ast::EventListControl>().events.size() == 3) {
      if (topSequentialStmt && lowerAsyncSetResetDFF(
            design, *timing, *topSequentialStmt, statementSourceRange, block)) {
        markSequentialBlockLowered();
        continue;
      }
    }

    SNLBitNet* clkNet = nullptr;
    auto clockEdge = slang::ast::EdgeKind::PosEdge;
    const Expression* asyncResetEventExpr = nullptr;
    std::optional<slang::ast::EdgeKind> asyncResetEventEdge;
    if (timing) {
      auto clockEvent = getSequentialClockEventInfo(*timing, stmt);
      if (clockEvent) {
        clockEdge = clockEvent->edge;
        clkNet = resolveEdgeEventNet(design, *clockEvent->expr);
        const auto* clockExpr = stripConversions(*clockEvent->expr);
        if (!clkNet && clockExpr &&
            clockExpr->kind == slang::ast::ExpressionKind::MemberAccess &&
            getIntegralExpressionBitWidth(*clockExpr) == 1) {
          const auto& member = clockExpr->as<slang::ast::MemberAccessExpression>();
          if (member.value().type->getCanonicalType().kind == SymbolKind::PackedStructType) {
            std::vector<SNLBitNet*> clockBits;
            if (resolveExpressionBits(design, *clockExpr, 1, clockBits) &&
                clockBits.size() == 1) {
              clkNet = clockBits.front();
            }
          }
        }
        auto asyncEvent = getSingleAsyncEventExpression(*timing, *clockEvent->expr, clockEvent->edge);
        if (asyncEvent.multiple) {
          std::ostringstream reason;
          reason << "Unsupported sequential block in module '" << moduleName
                 << "': unsupported event list with multiple async events";
          reportUnsupportedError(reason.str(), blockSourceRange);
          continue;
        }
        asyncResetEventExpr = asyncEvent.expr;
        asyncResetEventEdge = asyncEvent.edge;
      }
    }
    if (!timing) {
      clkNet = getSingleBitNet(design->getNet(NLName("clk")));
    }
    if (!clkNet) {
      std::ostringstream reason;
      reason << "Unsupported sequential block in module '" << moduleName
             << "': unable to resolve a single-bit clock net";
      reportUnsupportedError(reason.str(), blockSourceRange);
      continue;
    }

    if (topSequentialStmt) {
      std::string schedulingFailureReason;
      switch (lowerSequentialProceduralScheduling(
        design,
        *topSequentialStmt,
        clkNet,
        clockEdge,
        asyncResetEventExpr,
        asyncResetEventEdge,
        statementSourceRange,
        schedulingFailureReason,
        ignoredSequentialSymbolsPtr)) {
        case DirectSequentialConditionalLowering::Lowered:
          markSequentialBlockLowered();
          continue;
        case DirectSequentialConditionalLowering::Failed: {
          std::ostringstream reason;
          reason << "Unsupported sequential block in module '" << moduleName
                 << "': " << schedulingFailureReason;
          reportUnsupportedError(reason.str(), statementSourceRange);
          continue;
        }
        case DirectSequentialConditionalLowering::NotApplicable:
          break;
      }
    }

    AlwaysFFChain chain;
    bool extractedAlwaysFFChain = false;
    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(makeSequentialPerfScopeName("extractAlwaysFFChain"));
#endif
      extractedAlwaysFFChain =
        topSequentialStmt && extractAlwaysFFChain(*topSequentialStmt, chain);
    }
    if (!extractedAlwaysFFChain) {
      std::string multiAssignFailureReason;
      if (topSequentialStmt) {
        if (topSequentialStmt->kind == slang::ast::StatementKind::Conditional) {
          if (lowerSequentialMultiAssignmentConditional(
                design,
                *topSequentialStmt,
                clkNet,
                clockEdge,
                asyncResetEventExpr,
                asyncResetEventEdge,
                statementSourceRange,
                multiAssignFailureReason,
                ignoredSequentialSymbolsPtr)) {
            markSequentialBlockLowered();
            continue;
          }
        } else {
          bool flatListLoweringFailed = false;
          switch (lowerSequentialResetThenGuardedDirectAssignmentListFastPath(
            design,
            *topSequentialStmt,
            clkNet,
            clockEdge,
            asyncResetEventExpr,
            asyncResetEventEdge,
            statementSourceRange,
            multiAssignFailureReason,
            ignoredSequentialSymbolsPtr)) {
            case DirectSequentialConditionalLowering::Lowered:
              markSequentialBlockLowered();
              continue;
            case DirectSequentialConditionalLowering::Failed:
              flatListLoweringFailed = true;
              break;
            case DirectSequentialConditionalLowering::NotApplicable:
              break;
          }
          if (flatListLoweringFailed) {
            // Leave multiAssignFailureReason intact for the unsupported
            // diagnostic below; this path may have partially materialized
            // nets before detecting an internal lowering mismatch.
          } else {
            if (lowerSequentialDirectMultiAssignment(
                  design,
                  *topSequentialStmt,
                  clkNet,
                  clockEdge,
                  statementSourceRange,
                  multiAssignFailureReason,
                  ignoredSequentialSymbolsPtr)) {
              markSequentialBlockLowered();
              continue;
            }
          }
        }
      }
      std::ostringstream reason;
      reason << "Unsupported sequential block in module '" << moduleName
             << "': unsupported statement pattern for sequential lowering";
      if (!multiAssignFailureReason.empty()) {
        reason << " (" << multiAssignFailureReason << ")";
      }
      reportUnsupportedError(reason.str(), statementSourceRange);
      continue;
    }
    if (shouldIgnoreTrackedLHS(chain.lhs, ignoredSequentialSymbolsPtr)) {
      continue;
    }
    const bool explicitHoldDefault =
      chain.hasDefault &&
      chain.defaultAction.stepDelta == 0 &&
      chain.defaultAction.rhs &&
      sameLhs(chain.defaultAction.rhs, chain.lhs);
    if (!chain.enableCond &&
        !asyncResetEventExpr &&
        chain.resetCond &&
        explicitHoldDefault) {
      // Pattern: if (cond) q <= d; else q <= q;
      // Lower as clock-enable instead of reset+mux.
      chain.enableCond = chain.resetCond;
      chain.enableAction = chain.resetAction;
      chain.resetCond = nullptr;
      chain.resetAction = AssignAction{};
      chain.defaultAction = AssignAction{};
      chain.hasDefault = false;
    }
    auto* lhsNet = static_cast<SNLNet*>(nullptr);
    std::vector<SNLBitNet*> lhsBits;
    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(makeSequentialPerfScopeName("resolveLHS"));
#endif
      lhsNet = resolveAssignmentBaseNet(design, *chain.lhs);
      std::string lhsFailureReason;
      if (!resolveAssignmentLHSBits(design, *chain.lhs, lhsBits, &lhsFailureReason) ||
          lhsBits.empty()) {
        std::ostringstream reason;
        reason << "Unsupported sequential block in module '" << moduleName
               << "': unable to resolve assignment LHS net";
        if (!lhsFailureReason.empty()) {
          reason << " (" << lhsFailureReason << ")";
        }
        reportUnsupportedError(reason.str(), statementSourceRange);
        continue;
      }
      if (!lhsNet && lhsBits.size() == 1) {
        lhsNet = lhsBits.front(); // LCOV_EXCL_LINE
      } // LCOV_EXCL_LINE
    }

    auto baseName = getExpressionBaseName(*chain.lhs);
    if (baseName.empty() && !lhsNet->isUnnamed()) {
      baseName = lhsNet->getName().getString(); // LCOV_EXCL_LINE
    }

    auto getActionSourceRange = [&](const AssignAction& action) {
      if (action.rhs) {
        return getSourceRange(*action.rhs);
      }
      return statementSourceRange; // LCOV_EXCL_LINE
    };
    auto defaultSourceRange = chain.hasDefault
      ? getActionSourceRange(chain.defaultAction)
      : statementSourceRange;
    auto enableSourceRange = chain.enableCond
      ? getSourceRange(*chain.enableCond)
      : statementSourceRange;
    auto resetSourceRange = chain.resetCond
      ? getSourceRange(*chain.resetCond)
      : statementSourceRange; // LCOV_EXCL_LINE
    const auto* savedActiveSequentialASTSymbol = activeSequentialASTSymbol_;
    activeSequentialASTSymbol_ = &block;
    const slang::ast::ValueSymbol* activeSequentialValueSymbol = nullptr;
    if (chain.lhs &&
        tryGetRootValueSymbolReference(*chain.lhs, activeSequentialValueSymbol)) {
      activeSequentialASTSymbol_ = activeSequentialValueSymbol;
    }
    const auto activeSequentialASTSymbolGuard = slang::ScopeGuard([&]() {
      activeSequentialASTSymbol_ = savedActiveSequentialASTSymbol;
    });

    std::vector<SNLBitNet*> incrementerBits;
    if (needsIncrementerForAction(design, lhsNet, chain.resetAction) ||
        needsIncrementerForAction(design, lhsNet, chain.enableAction) ||
        (chain.hasDefault &&
         needsIncrementerForAction(design, lhsNet, chain.defaultAction))) {
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeSequentialPerfScopeName("buildIncrementer"));
#endif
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
    }

    std::vector<SNLBitNet*> defaultBits;
    if (chain.hasDefault) {
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeSequentialPerfScopeName("buildDefaultBits"));
#endif
        defaultBits = buildAssignBits(
          design,
          chain.defaultAction,
          lhsNet,
          lhsBits,
          &incrementerBits,
          defaultSourceRange);
      }
      if (defaultBits.empty()) {
        continue;
      }
    } else {
      defaultBits = lhsBits;
    }

    std::vector<SNLBitNet*> enableBits;
    if (chain.enableCond) {
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeSequentialPerfScopeName("buildEnableBits"));
#endif
        enableBits = buildAssignBits(
          design,
          chain.enableAction,
          lhsNet,
          lhsBits,
          &incrementerBits,
          getActionSourceRange(chain.enableAction));
      }
      if (enableBits.empty()) {
        continue; // LCOV_EXCL_LINE
      }
    }

    std::vector<SNLBitNet*> resetBits;
    if (chain.resetCond) {
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeSequentialPerfScopeName("buildResetBits"));
#endif
        resetBits = buildAssignBits(
          design,
          chain.resetAction,
          lhsNet,
          lhsBits,
          &incrementerBits,
          getActionSourceRange(chain.resetAction));
      }
      if (resetBits.empty()) {
        continue;
      }
      if (asyncResetEventExpr) canonicalizeSequentialResetBits(design, resetBits);
    }

    std::vector<SNLBitNet*> dataBits = defaultBits;
    SNLBitNet* enableNet = nullptr;
    bool canUseEnablePrimitive = false;
    bool defaultIsHold = !chain.hasDefault;
    if (chain.hasDefault) {
      const bool explicitSelfAssignment =
        chain.defaultAction.stepDelta == 0 &&
        chain.defaultAction.rhs &&
        sameLhs(chain.defaultAction.rhs, chain.lhs);
      const bool bitwiseSelfAssignment =
        defaultBits.size() == lhsBits.size() &&
        std::equal(defaultBits.begin(), defaultBits.end(), lhsBits.begin());
      defaultIsHold = explicitSelfAssignment || bitwiseSelfAssignment;
    }
    if (chain.enableCond) {
      enableNet = resolveConditionNet(
        design,
        *chain.enableCond,
        joinName("en", baseName),
        enableSourceRange);
      if (!enableNet) {
        std::ostringstream reason;
        reason << "Unsupported sequential block in module '" << moduleName
               << "': unable to resolve enable condition net";
        reportUnsupportedError(reason.str(), enableSourceRange);
        continue;
      }
      canUseEnablePrimitive =
        clockEdge == slang::ast::EdgeKind::PosEdge &&
        NLDB0::getDFFE() &&
        defaultIsHold;
    }

    bool useAsyncResetDFFRN = false;
    bool useAsyncResetDFFR = false;
    bool useAsyncResetDFFS = false;
    bool useAsyncResetDFFRE = false;
    bool useAsyncResetDFFSE = false;
    bool useSyncResetDFFSR = false;
    bool useSyncResetDFFSRN = false;
    bool useSyncSetDFFSS = false;
    bool useSyncSetDFFSSN = false;
    bool useSyncResetDFFSRE = false;
    bool useSyncResetDFFSRNE = false;
    bool useSyncSetDFFSSE = false;
    bool useSyncSetDFFSSNE = false;
    bool recognizedSyncResetSetIntent = false;
    SNLBitNet* asyncResetControlNet = nullptr;
    SNLBitNet* syncResetControlNet = nullptr;
    auto* constZero = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* constOne = static_cast<SNLBitNet*>(getConstNet(design, true));
    bool resetToZero = false;
    bool resetToOne = false;
    if (chain.resetCond && !resetBits.empty()) {
      resetToZero = true;
      resetToOne = true;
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
    }
    if (chain.resetCond && asyncResetEventExpr && asyncResetEventEdge && !resetBits.empty()) {
      auto* candidateResetNet =
        resolveEdgeEventNet(design, *asyncResetEventExpr);
      if (candidateResetNet) {
        if (*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
            resetToZero &&
            NLDB0::getDFFRN() &&
            isActiveLowResetConditionForSignal(*chain.resetCond, *asyncResetEventExpr)) {
          asyncResetControlNet = candidateResetNet;
          useAsyncResetDFFRN = true;
        } else if (
          *asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
          isActiveHighResetConditionForSignal(*chain.resetCond, *asyncResetEventExpr)) {
          // Prefer the combined reset+enable cells only when a usable clock
          // enable is present; otherwise emit the plain async-reset/set flop
          // (DFFR/DFFS) instead of tying the enable of a DFFRE/DFFSE high.
          const bool hasUsableEnable = chain.enableCond && canUseEnablePrimitive;
          if (resetToZero && hasUsableEnable && NLDB0::getDFFRE()) {
            asyncResetControlNet = candidateResetNet;
            useAsyncResetDFFRE = true;
          } else if (resetToOne && hasUsableEnable && NLDB0::getDFFSE()) {
            asyncResetControlNet = candidateResetNet;
            useAsyncResetDFFSE = true;
          } else if (resetToZero && NLDB0::getDFFR()) {
            asyncResetControlNet = candidateResetNet;
            useAsyncResetDFFR = true;
          } else if (resetToOne && NLDB0::getDFFS()) {
            asyncResetControlNet = candidateResetNet;
            useAsyncResetDFFS = true;
          }
        }
      }
    }
    if (chain.resetCond &&
        !asyncResetEventExpr &&
        !useAsyncResetDFFRN &&
        !useAsyncResetDFFR &&
        !useAsyncResetDFFS &&
        !useAsyncResetDFFRE &&
        !useAsyncResetDFFSE &&
        !resetBits.empty()) {
      const Expression* syncControlExpr = nullptr;
      const char* activeLowControlTerm = nullptr;
      bool activeLow = false;
      if (const auto* lowExpr = getActiveLowControlSignal(*chain.resetCond)) {
        syncControlExpr = lowExpr;
        activeLow = true;
        activeLowControlTerm = resetToZero ? "RN" : "SN";
      } else {
        syncControlExpr = stripConversions(*chain.resetCond);
      }
      auto* candidateResetNet = syncControlExpr
        ? getSingleBitNet(resolveExpressionNet(design, *syncControlExpr))
        : nullptr;
      if (candidateResetNet && (resetToZero || resetToOne)) {
        recognizedSyncResetSetIntent = true;
        syncResetControlNet = candidateResetNet;
        const bool hasUsableEnable = chain.enableCond && canUseEnablePrimitive;
        if (clockEdge == slang::ast::EdgeKind::PosEdge) {
          if (resetToZero && activeLow && hasUsableEnable && NLDB0::getDFFSRNE()) {
            useSyncResetDFFSRNE = true;
          } else if (resetToZero && !activeLow && hasUsableEnable && NLDB0::getDFFSRE()) {
            useSyncResetDFFSRE = true;
          } else if (resetToOne && activeLow && hasUsableEnable && NLDB0::getDFFSSNE()) {
            useSyncSetDFFSSNE = true;
          } else if (resetToOne && !activeLow && hasUsableEnable && NLDB0::getDFFSSE()) {
            useSyncSetDFFSSE = true;
          } else if (resetToZero && activeLow && NLDB0::getDFFSRN()) {
            useSyncResetDFFSRN = true;
          } else if (resetToZero && !activeLow && NLDB0::getDFFSR()) {
            useSyncResetDFFSR = true;
          } else if (resetToOne && activeLow && NLDB0::getDFFSSN()) {
            useSyncSetDFFSSN = true;
          } else if (resetToOne && !activeLow && NLDB0::getDFFSS()) {
            useSyncSetDFFSS = true;
          }
        }
      }
      (void)activeLowControlTerm;
    }

    bool useClockEnablePrimitive = false;
    if (chain.enableCond && canUseEnablePrimitive) {
      if (!chain.resetCond || useAsyncResetDFFRE || useAsyncResetDFFSE ||
          useSyncResetDFFSRE || useSyncResetDFFSRNE ||
          useSyncSetDFFSSE || useSyncSetDFFSSNE) {
        useClockEnablePrimitive = true;
      }
    }

    if (chain.enableCond) {
      if (useClockEnablePrimitive) {
        dataBits = enableBits;
      } else {
        {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
          NajaPerf::Scope scope(makeSequentialPerfScopeName("buildEnableMux"));
#endif
          std::vector<SNLBitNet*> enBits;
          if (!createMux2Instance(
                design,
                enableNet,
                dataBits,
                enableBits,
                enBits,
                enableSourceRange)) {
            // LCOV_EXCL_START
            std::ostringstream reason;
            reason << "Unsupported sequential block in module '" << moduleName
                   << "': unable to build enable mux";
            reportUnsupportedError(reason.str(), enableSourceRange);
            continue;
            // LCOV_EXCL_STOP
          } // LCOV_EXCL_LINE
          dataBits = std::move(enBits);
        }
      }
    }

    // Reuse the conditional emitter for async cases not handled by the
    // combined cells above. It partitions mixed constants in stable bit
    // order and preserves reset polarity and negative clock edges. The
    // enable mux already includes the default/hold and partial-write bits.
    if (chain.resetCond && asyncResetEventExpr &&
        !useAsyncResetDFFRN && !useAsyncResetDFFR && !useAsyncResetDFFS &&
        !useAsyncResetDFFRE && !useAsyncResetDFFSE) {
      std::string failureReason;
      if (!emitSequentialConditionalAssignment(
            design, *chain.lhs, lhsNet, lhsBits, std::move(dataBits), resetBits,
            *chain.resetCond, clkNet, clockEdge, asyncResetEventExpr,
            asyncResetEventEdge, statementSourceRange, failureReason)) {
        reportUnsupportedError(
          "Unsupported sequential block in module '" + moduleName + "': " + failureReason,
          resetSourceRange);
      }
      continue;
    }

    if (chain.resetCond &&
        !useAsyncResetDFFRN &&
        !useAsyncResetDFFR &&
        !useAsyncResetDFFS &&
        !useAsyncResetDFFRE &&
        !useAsyncResetDFFSE &&
        !useSyncResetDFFSR &&
        !useSyncResetDFFSRN &&
        !useSyncSetDFFSS &&
        !useSyncSetDFFSSN &&
        !useSyncResetDFFSRE &&
        !useSyncResetDFFSRNE &&
        !useSyncSetDFFSSE &&
        !useSyncSetDFFSSNE) {
      if (recognizedSyncResetSetIntent) {
        std::ostringstream reason;
        reason << "Sequential sync reset/set intent in module '" << moduleName
               << "' was lowered to mux+DFF because no matching DB0 primitive is available";
        reportUnsupportedWarning(
          "sv.sync_reset_set_lowered_to_mux_dff",
          formatReasonWithSourceExcerpt(reason.str(), resetSourceRange),
          resetSourceRange);
      }
      {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
        NajaPerf::Scope scope(makeSequentialPerfScopeName("buildResetMux"));
#endif
        auto resetNet = resolveConditionNet(
          design,
          *chain.resetCond,
          joinName("rst", baseName),
          resetSourceRange);
        if (!resetNet) {
          std::ostringstream reason;
          reason << "Unsupported sequential block in module '" << moduleName
                 << "': unable to resolve reset condition net";
          reportUnsupportedError(reason.str(), resetSourceRange);
          continue;
        }
        std::vector<SNLBitNet*> rstBits;
        if (!createMux2Instance(
              design,
              resetNet,
              dataBits,
              resetBits,
              rstBits,
              resetSourceRange)) {
          // LCOV_EXCL_START
          std::ostringstream reason;
          reason << "Unsupported sequential block in module '" << moduleName
                 << "': unable to build reset mux";
          reportUnsupportedError(reason.str(), resetSourceRange);
          continue;
          // LCOV_EXCL_STOP
        } // LCOV_EXCL_LINE
        dataBits = std::move(rstBits);
      }
    }

    auto* constEnableOne = static_cast<SNLBitNet*>(getConstNet(design, true));
    const bool useControlledPositiveEdgePrimitive =
      useAsyncResetDFFRN ||
      useAsyncResetDFFR ||
      useAsyncResetDFFS ||
      useAsyncResetDFFRE ||
      useAsyncResetDFFSE ||
      useSyncResetDFFSR ||
      useSyncResetDFFSRN ||
      useSyncSetDFFSS ||
      useSyncSetDFFSSN ||
      useSyncResetDFFSRE ||
      useSyncResetDFFSRNE ||
      useSyncSetDFFSSE ||
      useSyncSetDFFSSNE ||
      useClockEnablePrimitive;
    SNLBitNet* primitiveClkNet = clkNet;
    if (clockEdge == slang::ast::EdgeKind::NegEdge &&
        useControlledPositiveEdgePrimitive) {
      primitiveClkNet =
        createNotBitGate(design, clkNet, statementSourceRange);
      if (!primitiveClkNet) {
        // LCOV_EXCL_START -- validated clock nets and the DB0 NOT primitive cannot fail
        reportUnsupportedError(
          "Unsupported sequential block: unable to invert negedge clock for controlled primitive",
          statementSourceRange);
        continue;
        // LCOV_EXCL_STOP
      }
    }
    {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      NajaPerf::Scope scope(makeSequentialPerfScopeName("emitSequentialPrimitives"));
#endif
      bool emittedVectorSequential = false;
      if (lhsBits.size() > 1) {
        const auto width = lhsBits.size();
        if (useAsyncResetDFFRN) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFRN(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            asyncResetControlNet,
            "RN");
        } else if (useAsyncResetDFFR) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFR(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            asyncResetControlNet,
            "R");
        } else if (useAsyncResetDFFS) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFS(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            asyncResetControlNet,
            "S");
        } else if (useAsyncResetDFFRE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFRE(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            useClockEnablePrimitive ? enableNet : constEnableOne,
            "E",
            asyncResetControlNet,
            "R");
        } else if (useAsyncResetDFFSE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFSE(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            useClockEnablePrimitive ? enableNet : constEnableOne,
            "E",
            asyncResetControlNet,
            "S");
        } else if (useSyncResetDFFSR) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSR(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, syncResetControlNet, "R");
        } else if (useSyncResetDFFSRN) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSRN(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, syncResetControlNet, "RN");
        } else if (useSyncSetDFFSS) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSS(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, syncResetControlNet, "S");
        } else if (useSyncSetDFFSSN) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSSN(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, syncResetControlNet, "SN");
        } else if (useSyncResetDFFSRE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSRE(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, enableNet, "E",
            syncResetControlNet, "R");
        } else if (useSyncResetDFFSRNE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSRNE(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, enableNet, "E",
            syncResetControlNet, "RN");
        } else if (useSyncSetDFFSSE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSSE(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, enableNet, "E",
            syncResetControlNet, "S");
        } else if (useSyncSetDFFSSNE) {
          emittedVectorSequential = createVectorSequentialInstance(
            design, NLDB0::getOrCreateDFFSSNE(width), primitiveClkNet, "C",
            dataBits, lhsBits, statementSourceRange, enableNet, "E",
            syncResetControlNet, "SN");
        } else if (useClockEnablePrimitive) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFE(width),
            primitiveClkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange,
            enableNet,
            "E");
        } else if (clockEdge == slang::ast::EdgeKind::NegEdge) {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFFN(width),
            clkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange);
        } else {
          emittedVectorSequential = createVectorSequentialInstance(
            design,
            NLDB0::getOrCreateDFF(width),
            clkNet,
            "C",
            dataBits,
            lhsBits,
            statementSourceRange);
        }
      }
      if (!emittedVectorSequential) {
        for (size_t i = 0; i < lhsBits.size(); ++i) {
          if (useAsyncResetDFFRN) {
            createDFFRNInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              asyncResetControlNet,
              lhsBits[i],
              statementSourceRange);
          } else if (useAsyncResetDFFR) {
            createDFFRInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              asyncResetControlNet,
              lhsBits[i],
              statementSourceRange);
          } else if (useAsyncResetDFFS) {
            createDFFSInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              asyncResetControlNet,
              lhsBits[i],
              statementSourceRange);
          } else if (useAsyncResetDFFRE) {
            createDFFREInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              useClockEnablePrimitive ? enableNet : constEnableOne,
              asyncResetControlNet,
              lhsBits[i],
              statementSourceRange);
          } else if (useAsyncResetDFFSE) {
            createDFFSEInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              useClockEnablePrimitive ? enableNet : constEnableOne,
              asyncResetControlNet,
              lhsBits[i],
              statementSourceRange);
          } else if (useSyncResetDFFSR) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSR(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, syncResetControlNet, "R");
          } else if (useSyncResetDFFSRN) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSRN(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, syncResetControlNet, "RN");
          } else if (useSyncSetDFFSS) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSS(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, syncResetControlNet, "S");
          } else if (useSyncSetDFFSSN) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSSN(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, syncResetControlNet, "SN");
          } else if (useSyncResetDFFSRE) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSRE(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, enableNet, "E", syncResetControlNet, "R");
          } else if (useSyncResetDFFSRNE) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSRNE(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, enableNet, "E", syncResetControlNet, "RN");
          } else if (useSyncSetDFFSSE) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSSE(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, enableNet, "E", syncResetControlNet, "S");
          } else if (useSyncSetDFFSSNE) {
            createScalarSequentialInstance(
              design, NLDB0::getDFFSSNE(), primitiveClkNet, dataBits[i], lhsBits[i],
              statementSourceRange, enableNet, "E", syncResetControlNet, "SN");
          } else if (useClockEnablePrimitive) {
            createDFFEInstance(
              design,
              primitiveClkNet,
              dataBits[i],
              enableNet,
              lhsBits[i],
              statementSourceRange);
          } else {
            if (clockEdge == slang::ast::EdgeKind::NegEdge) {
              createDFFNInstance(
                design,
                clkNet,
                dataBits[i],
                lhsBits[i],
                statementSourceRange);
            } else {
              createDFFInstance(
                design,
                clkNet,
                dataBits[i],
                lhsBits[i],
                statementSourceRange);
            }
          }
        }
      }
    }
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
    ++svPerfReport_.sequentialBlocksLowered;
    noteSVPerfProgress();
#endif
  }
  // Initial-only arrays are constant tables, so dynamic reads use the
  // existing array mux lowering. Unspecified entries retain four-state X.
  std::vector<const slang::ast::ValueSymbol*> initialArrays;
  for (const auto* block : proceduralBlocks) {
    if (block->procedureKind != slang::ast::ProceduralBlockKind::Initial) continue;
    std::unordered_set<const slang::ast::ValueSymbol*> roots;
    collectInitialAssignmentRoots(block->getBody(), roots);
    for (const auto* root : symbolsInDeclarationOrder(roots)) {
      if (!root->getType().isUnpackedArray() || isLoweredInferredMemorySymbol(*root) ||
          std::find(initialArrays.begin(), initialArrays.end(), root) != initialArrays.end()) continue;
      initialArrays.push_back(root);
    }
  }
  for (const auto* root : initialArrays) {
    bool initialOnly = true;
    for (const auto* driver : getDriverAnalysis().getDrivers(*root)) {
      const auto* owner = driver->containingSymbol.get();
      if (driver->flags.has(slang::analysis::DriverFlags::Initializer) || !owner ||
          owner->kind != SymbolKind::ProceduralBlock ||
          owner->as<slang::ast::ProceduralBlockSymbol>().procedureKind !=
            slang::ast::ProceduralBlockKind::Initial) initialOnly = false;
    }
    if (!initialOnly) continue;
    auto* net = getLoweredValueSymbolNet(design, *root);
    if (!net) continue;
    for (auto* bit : collectBits(net)) {
      char digit = 'x';
      if (auto found = dffInitDigitByOutputBit_.find(bit); found != dffInitDigitByOutputBit_.end()) {
        digit = found->second.digit.value_or('x');
        found->second.consumed = true;
      }
      const auto type = digit == '0' ? SNLNet::Type::Assign0 : digit == '1' ? SNLNet::Type::Assign1 :
        digit == 'z' ? SNLNet::Type::AssignZ : SNLNet::Type::AssignX;
      createAssignInstance(design, getSingleBitNet(getConstNet(design, type)), bit, getSourceRange(*root));
    }
  }
  std::unordered_set<const slang::ast::ProceduralBlockSymbol*> reportedUnconsumedInitBlocks;
  for (const auto& [bit, initBit] : dffInitDigitByOutputBit_) {
    (void)bit;
    if (initBit.consumed || !initBit.block ||
        reportedUnconsumedInitBlocks.contains(initBit.block)) {
      continue;
    }
    reportedUnconsumedInitBlocks.insert(initBit.block);
    std::ostringstream reason;
    reason << "Unsupported initial block in module '" << moduleName
           << "': initial assignment target is not lowered as a register";
    reportUnsupportedError(reason.str(), getSourceRange(*initBit.block));
  }
  finalizeLoweredVariableDeclarationInitializers();
}

void SNLSVConstructorImpl::createContinuousAssigns(SNLDesign* design, const InstanceBodySymbol& body) {
  const auto moduleName = design->getName().getString();
  const auto resolveStaticTargets = [&](const auto& resolve, const Expression& lhs,
                                        std::vector<SNLBitNet*>& bits) -> bool {
    const auto* target = stripConversions(lhs);
    if (target->kind == slang::ast::ExpressionKind::Concatenation) {
      const auto operands = target->as<slang::ast::ConcatenationExpression>().operands();
      return std::all_of(operands.rbegin(), operands.rend(), [&](const auto* operand) {
        return resolve(resolve, *operand, bits);
      });
    }

    // Apply each selection to offsets in the physical destination net.
    const auto* base = getSelectionBaseExpression(*target);
    auto* net = base ? resolveExpressionNet(design, *base) : nullptr;
    if (!net) {
      return false;
    }
    const auto baseBits = collectBits(net);
    if (base == target) {
      bits.insert(bits.end(), baseBits.begin(), baseBits.end());
      return !baseBits.empty();
    }
    std::vector<CombinationalSelectionStep> steps;
    if (!collectCombinationalSelectionStepsFromTrackedLhs(*target, *base, steps)) {
      return false;
    }
    std::vector<size_t> offsets(baseBits.size());
    std::iota(offsets.begin(), offsets.end(), size_t{0});
    for (const auto& step : steps) {
      std::vector<size_t> selected;
      if (!applyStaticCombinationalSelectionStepOffsets(step, offsets, selected, true)) {
        return false;
      }
      offsets = std::move(selected);
    }
    for (const auto offset : offsets) {
      if (offset >= baseBits.size()) {
        return false;
      }
      bits.push_back(baseBits[offset]);
    }
    return !offsets.empty();
  };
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
      std::optional<slang::ast::NamedValueExpression> netInitializerLhs;
      const Expression* lhsExpression = nullptr;
      const Expression* rhsExpression = nullptr;
      std::optional<slang::SourceRange> assignSourceRange;
      if (sym.kind == SymbolKind::ContinuousAssign) {
        const auto& continuousAssign =
          sym.as<slang::ast::ContinuousAssignSymbol>();
        const auto& assignment = continuousAssign.getAssignment();
        if (assignment.kind != slang::ast::ExpressionKind::Assignment) {
          reportUnsupportedError(
            "Unsupported invalid continuous assignment (check slang diagnostics)",
            getSourceRange(assignment));
          continue;
        }
        const auto& assignExpr =
          assignment.as<slang::ast::AssignmentExpression>();
        lhsExpression = &assignExpr.left();
        rhsExpression = &assignExpr.right();
        assignSourceRange = getSourceRange(assignExpr);
      } else if (sym.kind == SymbolKind::Net) {
        const auto& netSymbol = sym.as<slang::ast::NetSymbol>();
        rhsExpression = netSymbol.getInitializer();
        if (!rhsExpression) {
          continue;
        }
        loweredNetInitializers_.insert(&netSymbol);
        const auto lhsRange = slang::SourceRange{
          netSymbol.location,
          netSymbol.location + netSymbol.name.length()};
        netInitializerLhs.emplace(netSymbol, lhsRange);
        lhsExpression = &*netInitializerLhs;
        assignSourceRange = getSourceRange(*rhsExpression);
      } else {
        continue;
      }
      // The whole statement: `lhs = rhs`, or a net declaration's `name = rhs`.
      std::optional<slang::SourceRange> statementRange = assignSourceRange;
      if (sym.kind == SymbolKind::Net) {
        if (const auto* syntax = sym.getSyntax()) statementRange = syntax->sourceRange();
      }
      const StatementScope statementScope(currentStatement_,
        makeSourceStatement("continuous_assignment", statementRange));
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.continuousAssignsVisited;
      noteSVPerfProgress();
#endif
    const auto diagnosticGuard = enterDiagnosticContext(
      design, sym.kind == SymbolKind::Net ? "net initializer" : "continuous assign",
      nullptr, rhsExpression);
    auto lhsNet = resolveExpressionNet(design, *lhsExpression);
    std::vector<SNLBitNet*> lhsBits;
    bool lhsResolvedAsBitSlice = false;
    bool lhsResolvedAsPackedMemberSlice = false;
    bool lhsResolvedAsPackedArrayElement = false;
    if (!lhsNet) {
      const auto* lhsExpr = stripConversions(*lhsExpression);
      const bool lhsIsSupportedSlice =
        lhsExpr &&
        (lhsExpr->kind == slang::ast::ExpressionKind::ElementSelect ||
         lhsExpr->kind == slang::ast::ExpressionKind::RangeSelect ||
         lhsExpr->kind == slang::ast::ExpressionKind::MemberAccess ||
         lhsExpr->kind == slang::ast::ExpressionKind::Concatenation);
      if (lhsExpr && lhsExpr->kind == slang::ast::ExpressionKind::Streaming) {
        std::vector<const Expression*> leaves;
        lhsResolvedAsBitSlice = collectStreamingLHSLeaves(*lhsExpr, leaves) &&
          resolveStreamingLHSBits(design, *lhsExpr, lhsBits);
      }
      if (lhsIsSupportedSlice) {
        auto lhsWidth = getRepresentableExpressionBitWidth(*lhsExpression);
        if (lhsWidth && *lhsWidth) {
          const auto lhsWidthBits = static_cast<size_t>(*lhsWidth);
          if (resolveStaticTargets(resolveStaticTargets, *lhsExpr, lhsBits) &&
              lhsBits.size() == lhsWidthBits) {
            lhsResolvedAsBitSlice = true;
            lhsResolvedAsPackedMemberSlice =
              lhsExpr->kind == slang::ast::ExpressionKind::MemberAccess;
            if (lhsExpr->kind == slang::ast::ExpressionKind::ElementSelect) {
              const auto* baseExpr = stripConversions(
                lhsExpr->as<slang::ast::ElementSelectExpression>().value());
              if (baseExpr) {
                const auto& baseType = baseExpr->type->getCanonicalType();
                if (!baseType.isUnpackedArray() && baseType.hasFixedRange()) {
                  if (const auto* elementType = baseType.getArrayElementType()) {
                    const auto& elementCanonical = elementType->getCanonicalType();
                    lhsResolvedAsPackedArrayElement =
                      elementCanonical.isBitstreamType() &&
                      static_cast<size_t>(elementCanonical.getBitstreamWidth()) ==
                        lhsBits.size() &&
                      lhsBits.size() > 1;
                  }
                }
              }
            }
            if (lhsBits.size() == 1) {
              lhsNet = lhsBits.front();
            }
          }
        }
      }
      if (!lhsResolvedAsBitSlice) {
        std::ostringstream reason;
        reason << "Unsupported LHS in continuous assign in module '" << moduleName
               << "': unable to resolve static destination bits for "
               << describeExpression(*lhsExpression);
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
      }
    }

    const auto* rhs = stripConversions(*rhsExpression);
    const auto* strippedLhs = stripConversions(*lhsExpression);
    if (strippedLhs && strippedLhs->kind == slang::ast::ExpressionKind::Streaming) {
      auto width = getExpressionBitstreamWidth(*rhsExpression);
      std::vector<SNLBitNet*> source;
      if (!width || *width < lhsBits.size() ||
          !resolveExpressionBits(design, *rhsExpression, *width, source) ||
          source.size() != *width) {
        reportUnsupportedError("Unsupported RHS in continuous streaming assignment",
          assignSourceRange);
        continue;
      }
      std::unordered_set<SNLBitNet*> destinations(lhsBits.begin(), lhsBits.end());
      if (destinations.size() != lhsBits.size()) {
        reportUnsupportedError("Unsupported overlapping continuous streaming targets",
          assignSourceRange);
        continue;
      }
      const auto offset = source.size() - lhsBits.size();
      for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
        createAssignInstance(design, source[offset + bit], lhsBits[bit], assignSourceRange);
      }
      continue;
    }

    auto unwrapSignedUnsignedCastCall = [&](const Expression* exprPtr) -> const Expression* {
      const Expression* current = exprPtr;
      while (current && current->kind == slang::ast::ExpressionKind::Call) {
        const auto& callExpr = current->as<slang::ast::CallExpression>();
        const auto subroutineName = callExpr.getSubroutineName();
        const bool isSignedCast =
          (subroutineName == "$signed" || subroutineName == "signed");
        const bool isUnsignedCast =
          (subroutineName == "$unsigned" || subroutineName == "unsigned");
        if (!isSignedCast && !isUnsignedCast) {
          break;
        }
        auto args = callExpr.arguments();
        if (args.size() != 1 || !args[0]) {
          break; // LCOV_EXCL_LINE
        }
        current = stripConversions(*args[0]);
      }
      return current;
    };

    auto tryAssignResolvedRhsBits = [&](const Expression& rhsExpr) -> bool {
      std::vector<SNLBitNet*> lhsAssignBits =
        lhsResolvedAsBitSlice
          ? lhsBits
          : (lhsNet ? collectBits(lhsNet) : std::vector<SNLBitNet*> {});
      std::vector<SNLBitNet*> rhsBits;
      if (lhsAssignBits.empty() ||
          !resolveExpressionBits(design, rhsExpr, lhsAssignBits.size(), rhsBits) ||
          rhsBits.size() != lhsAssignBits.size()) {
        return false;
      }
      for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
        createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
      }
      return true;
    };

    // Preserve integral sizing conversions, including implicit assignment
    // extension of signed selections, before taking a direct-net path.
    // Right shifts also need their elaborated width before truncation.
    const auto lhsWidth = lhsResolvedAsBitSlice
      ? lhsBits.size() : collectBits(lhsNet).size();
    const bool isRightShift = rhs->kind == slang::ast::ExpressionKind::BinaryOp &&
      (rhs->as<slang::ast::BinaryExpression>().op == slang::ast::BinaryOperator::LogicalShiftRight ||
       rhs->as<slang::ast::BinaryExpression>().op == slang::ast::BinaryOperator::ArithmeticShiftRight);
    if (hasSizingConversionToPreserve(*rhsExpression) ||
        (isRightShift && rhs->type->getBitWidth() > lhsWidth)) {
      if (!tryAssignResolvedRhsBits(*rhsExpression)) {
        reportUnsupportedError(
          "Unsupported RHS in continuous assign in module '" + moduleName +
            "': " + describeExpression(*rhs), assignSourceRange);
      }
      continue;
    }

    const auto* rhsCastUnwrapped = unwrapSignedUnsignedCastCall(rhs);
    if (rhsCastUnwrapped && rhsCastUnwrapped->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = rhsCastUnwrapped->as<slang::ast::BinaryExpression>();
      const bool useBitSliceFallbackForShift =
        lhsResolvedAsBitSlice &&
        (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
         binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft ||
         binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight ||
         binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftRight);
      if (!useBitSliceFallbackForShift &&
          binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight) {
        std::string shiftFailureReason;
        if (!createLogicalRightShiftAssign(
              design,
              lhsNet,
              binaryExpr.left(),
              binaryExpr.right(),
              assignSourceRange,
              &shiftFailureReason)) {
          if (!tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: >>";
            if (!shiftFailureReason.empty()) {
              reason << " (" << shiftFailureReason << ")";
            }
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
        }
        continue;
      }
      if (!useBitSliceFallbackForShift &&
          binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftRight) {
        std::string shiftFailureReason;
        if (!createArithmeticRightShiftAssign(
              design,
              lhsNet,
              binaryExpr.left(),
              binaryExpr.right(),
              assignSourceRange,
              &shiftFailureReason)) {
          if (!tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: >>>";
            if (!shiftFailureReason.empty()) {
              reason << " (" << shiftFailureReason << ")";
            }
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
        }
        continue;
      }
      if (!useBitSliceFallbackForShift &&
          (binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
           binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft)) {
        if (!createLogicalLeftShiftAssign(
              design,
              lhsNet,
              binaryExpr.left(),
              binaryExpr.right(),
              assignSourceRange)) {
          if (!tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
        }
        continue;
      }
    }

    std::optional<NLDB0::GateType> gateType;
    std::vector<const Expression*> operands;
    if (rhs->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = rhs->as<slang::ast::BinaryExpression>();
      const bool useBitSliceFallbackForBinary =
        lhsResolvedAsBitSlice &&
        (binaryExpr.op == slang::ast::BinaryOperator::Add ||
         binaryExpr.op == slang::ast::BinaryOperator::Subtract ||
         binaryExpr.op == slang::ast::BinaryOperator::Multiply ||
         binaryExpr.op == slang::ast::BinaryOperator::Divide ||
         binaryExpr.op == slang::ast::BinaryOperator::Mod ||
         binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftLeft ||
         binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftLeft ||
         binaryExpr.op == slang::ast::BinaryOperator::LogicalShiftRight ||
         binaryExpr.op == slang::ast::BinaryOperator::ArithmeticShiftRight);
      if (!useBitSliceFallbackForBinary) {
        if (binaryExpr.op == slang::ast::BinaryOperator::Add) {
          if (!createAddAssign(
                design,
                lhsNet,
                binaryExpr.left(),
                binaryExpr.right(),
                assignSourceRange) &&
              !tryAssignResolvedRhsBits(*rhs)) {
            reportUnsupportedError(
              "Unsupported binary expression in continuous assign: +",
              assignSourceRange);
          }
          continue;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::Multiply) {
          if (!createMultiplyAssign(
                design,
                lhsNet,
                binaryExpr.left(),
                binaryExpr.right(),
                assignSourceRange) &&
              !tryAssignResolvedRhsBits(*rhs)) {
            reportUnsupportedError(
              "Unsupported binary expression in continuous assign: *",
              assignSourceRange);
          }
          continue;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::Subtract) {
          if (!createSubAssign(
                design,
                lhsNet,
                binaryExpr.left(),
                binaryExpr.right(),
                assignSourceRange) &&
              !tryAssignResolvedRhsBits(*rhs)) {
            reportUnsupportedError(
              "Unsupported binary expression in continuous assign: -",
              assignSourceRange);
          }
          continue;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::Divide ||
            binaryExpr.op == slang::ast::BinaryOperator::Mod) {
          std::vector<SNLBitNet*> lhsAssignBits = lhsNet ? collectBits(lhsNet)
                                                         : std::vector<SNLBitNet*> {}; // LCOV_EXCL_LINE
          std::vector<SNLBitNet*> rhsBits;
          if (!lhsAssignBits.empty() &&
              resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) &&
              rhsBits.size() == lhsAssignBits.size()) {
            for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
              createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
            }
          } else {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
          continue;
        }
        if (isEqualityBinaryOp(binaryExpr.op)) {
          const bool equalityAssigned = createComparisonAssign(
            design,
            lhsNet,
            binaryExpr.left(),
            binaryExpr.right(),
            binaryExpr.op,
            assignSourceRange);
          if (equalityAssigned) {
            recordEqualitySelectorNet(lhsNet, *rhs);
          } else if (!tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
          continue;
        }
        if (isInequalityBinaryOp(binaryExpr.op)) {
          if (!createComparisonAssign(
                design,
                lhsNet,
                binaryExpr.left(),
                binaryExpr.right(),
                binaryExpr.op,
                assignSourceRange) &&
              !tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
          continue;
        }
        if (isRelationalBinaryOp(binaryExpr.op)) {
          if (!createRelationalAssign(
                design,
                lhsNet,
                binaryExpr.left(),
                binaryExpr.right(),
                binaryExpr.op,
                assignSourceRange) &&
              !tryAssignResolvedRhsBits(*rhs)) {
            std::ostringstream reason;
            reason << "Unsupported binary expression in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
          }
          continue;
        }
        gateType = gateTypeFromBinary(binaryExpr.op);
        if (!gateType) {
          std::vector<SNLBitNet*> lhsAssignBits =
            lhsResolvedAsBitSlice
              ? lhsBits
              : (lhsNet ? collectBits(lhsNet) : std::vector<SNLBitNet*> {});
          std::vector<SNLBitNet*> rhsBits;
          if (!lhsAssignBits.empty() &&
              resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) &&
              rhsBits.size() == lhsAssignBits.size()) {
            for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
              createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
            }
            continue;
          }
          std::ostringstream reason;
          reason << "Unsupported binary operator in continuous assign: "
                 << slang::ast::OpInfo::getText(binaryExpr.op);
          reportUnsupportedError(reason.str(), assignSourceRange);
          continue;
        }
        collectBinaryOperands(*rhs, binaryExpr.op, operands);
        // A chain of binary XNORs inverts once per binary operator, whereas
        // the word primitive inverts parity once for its entire operand list.
        if (binaryExpr.op == slang::ast::BinaryOperator::BinaryXnor && operands.size() % 2 == 1)
          gateType = NLDB0::GateType(NLDB0::GateType::Xor);
      }
    } else if (rhs->kind == slang::ast::ExpressionKind::UnaryOp) {
      const auto& unaryExpr = rhs->as<slang::ast::UnaryExpression>();
      const auto* operandExpr = &unaryExpr.operand();
      if (unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot && operandExpr &&
          operandExpr->kind == slang::ast::ExpressionKind::BinaryOp) {
        const auto& binaryExpr = operandExpr->as<slang::ast::BinaryExpression>();
        switch (binaryExpr.op) {
          case slang::ast::BinaryOperator::BinaryAnd:
            gateType = NLDB0::GateType(NLDB0::GateType::Nand);
            break;
          case slang::ast::BinaryOperator::BinaryOr:
            gateType = NLDB0::GateType(NLDB0::GateType::Nor);
            break;
          case slang::ast::BinaryOperator::BinaryXor:
            gateType = NLDB0::GateType(NLDB0::GateType::Xnor);
            break;
          default:
            std::vector<SNLBitNet*> lhsAssignBits =
              lhsResolvedAsBitSlice
                ? lhsBits
                : (lhsNet ? collectBits(lhsNet) : std::vector<SNLBitNet*> {});
            std::vector<SNLBitNet*> rhsBits;
            if (!lhsAssignBits.empty() &&
                resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) &&
                rhsBits.size() == lhsAssignBits.size()) {
              for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
                createAssignInstance(
                  design,
                  rhsBits[i],
                  lhsAssignBits[i],
                  assignSourceRange);
              }
              continue;
            }
            std::ostringstream reason;
            reason << "Unsupported binary operator under bitwise not in continuous assign: "
                   << slang::ast::OpInfo::getText(binaryExpr.op);
            reportUnsupportedError(reason.str(), assignSourceRange);
            continue;
        }
        if (gateType) {
          collectBinaryOperands(*operandExpr, binaryExpr.op, operands);
        }
      } else if (unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot) {
        gateType = NLDB0::GateType(NLDB0::GateType::Not);
        if (operandExpr) {
          operands.push_back(operandExpr);
        }
      }
    }

    if (gateType && !operands.empty()) {
      std::vector<SNLBitNet*> lhsGateBits;
      if (lhsResolvedAsBitSlice) {
        lhsGateBits = lhsBits;
      } else if (lhsNet) {
        lhsGateBits = collectBits(lhsNet);
      }

      if (lhsResolvedAsBitSlice || lhsGateBits.size() > 1) {
        std::string gateFailureReason;
        bool optimizedOrHandled = false;
        if (!createBitwiseOrConditionalZeroAssign(
              design,
              *gateType,
              operands,
              lhsGateBits,
              optimizedOrHandled,
              assignSourceRange,
              &gateFailureReason)) {
          std::ostringstream reason;
          reason << "Unsupported gate construction in continuous assign"
                 << " (gate=" << gateType->getString()
                 << ", lhs_width=" << lhsGateBits.size();
          if (!gateFailureReason.empty()) {
            reason << ", " << gateFailureReason; // LCOV_EXCL_LINE
          } // LCOV_EXCL_LINE
          reason << ")"; // LCOV_EXCL_LINE
          reportUnsupportedError(reason.str(), assignSourceRange); // LCOV_EXCL_LINE
        } else if (!optimizedOrHandled && !createBitwiseGateAssign(
              design,
              *gateType,
              operands,
              lhsGateBits,
              assignSourceRange,
              &gateFailureReason)) {
          std::ostringstream reason;
          reason << "Unsupported gate construction in continuous assign"
                 << " (gate=" << gateType->getString()
                 << ", lhs_width=" << lhsGateBits.size();
          if (!gateFailureReason.empty()) {
            reason << ", " << gateFailureReason;
          }
          reason << ")";
          reportUnsupportedError(reason.str(), assignSourceRange);
        }
        continue;
      }

      std::vector<SNLNet*> inputNets;
      inputNets.reserve(operands.size());
      bool ok = true;
      size_t failedOperandIndex = 0;
      std::string failedOperandReason;
      for (size_t operandIndex = 0; operandIndex < operands.size(); ++operandIndex) {
        const auto* operand = operands[operandIndex];
        std::vector<SNLBitNet*> operandBits;
        std::string operandFailureReason;
          if (!resolveGateOperandBits(
                design,
                *operand,
                1,
                operandBits,
                assignSourceRange,
                &operandFailureReason)) {
            failedOperandIndex = operandIndex;
            failedOperandReason = operandFailureReason;
            ok = false;
            break;
          }
        inputNets.push_back(operandBits.front());
      }
      if (!ok) {
        std::ostringstream reason;
        reason << "Unsupported operand in continuous gate assign"
               << " (gate=" << gateType->getString()
               << ", operand#" << failedOperandIndex;
        if (!failedOperandReason.empty()) {
          reason << ", " << failedOperandReason;
        }
        reason << ")";
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
      }

      SNLNet* gateOutNet = nullptr;
      std::string baseName = getExpressionBaseName(*lhsExpression);
      std::string gateOutName = joinName(gateType->getString(), baseName);
      if (gateType->isNOutput()) {
        gateOutNet = getOrCreateNamedNet(
          design,
          gateOutName,
          nullptr,
          assignSourceRange);
      } else {
        gateOutNet = getOrCreateNamedNet(
          design,
          gateOutName,
          lhsNet,
          assignSourceRange);
      }
      if (!createGateInstance(
            design,
            *gateType,
            inputNets,
            gateOutNet,
            assignSourceRange) ||
          !gateOutNet) {
        // LCOV_EXCL_START
        std::ostringstream reason;
        reason << "Unsupported gate construction in continuous assign"
               << " (gate=" << gateType->getString()
               << ", input_count=" << inputNets.size()
               << ", output_name=" << gateOutName
               << ", reason=createGateInstance failed)";
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
        // LCOV_EXCL_STOP
      } // LCOV_EXCL_LINE
      createAssignInstance(design, gateOutNet, lhsNet, assignSourceRange);
      continue;
    }

    if (rhs->kind == slang::ast::ExpressionKind::ConditionalOp) {
      std::vector<SNLBitNet*> lhsAssignBits;
      if (lhsResolvedAsBitSlice) {
        lhsAssignBits = lhsBits;
      } else if (lhsNet) {
        lhsAssignBits = collectBits(lhsNet);
      }

      const auto isInOut = [](const SNLBitNet* bit) {
        const auto terms = bit->getBitTerms();
        return std::any_of(terms.begin(), terms.end(), [](const auto* term) {
          return term->getDirection() == SNLTerm::Direction::InOut;
        });
      };
      const auto& conditional = rhs->as<slang::ast::ConditionalExpression>();
      if (!lhsAssignBits.empty() && std::all_of(lhsAssignBits.begin(), lhsAssignBits.end(), isInOut) &&
          !conditional.knownSide() && conditional.conditions.size() == 1 && !conditional.conditions.front().pattern) {
        const auto width = lhsAssignBits.size();
        const auto allZBits = [&](const slang::SVInt& value) {
          if (value.getBitWidth() != width || !value.hasUnknown()) return false;
          for (size_t i = 0; i < width; ++i) {
            if (!exactlyEqual(value[static_cast<int32_t>(i)], slang::logic_t::z)) return false;
          }
          return true;
        };
        const auto allZ = [&](const Expression& expression) {
          if (!expression.type->isFourState()) return false;
          const auto* operand = stripConversions(expression);
          if (operand->kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
            return exactlyEqual(operand->as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue(),
                slang::logic_t::z);
          }
          if (operand->kind == slang::ast::ExpressionKind::IntegerLiteral)
            return allZBits(operand->as<slang::ast::IntegerLiteral>().getValue());
          const auto* constant = operand->getConstant();
          return constant && constant->isInteger() && allZBits(constant->integer());
        };
        const bool yesIsZ = allZ(conditional.left());
        const bool noIsZ = allZ(conditional.right());
        if (yesIsZ != noIsZ) {
          auto* select = resolveCombinationalConditionNet(design, *conditional.conditions.front().expr);
          std::vector<SNLBitNet*> data;
          const auto& value = noIsZ ? conditional.left() : conditional.right();
          if (select && resolveExpressionBits(design, value, width, data) && data.size() == width) {
            for (size_t i = 0; i < width; ++i) {
              annotateSourceInfo(SNLRTLPrimitives::createTriStateBuffer(
                  design, data[i], select, noIsZ, lhsAssignBits[i]), assignSourceRange);
            }
            continue;
          }
        }
      }

      std::vector<SNLBitNet*> rhsBits;
      bool usedUnknownLiteralFallback = false;
      UnknownLiteralKinds unknownKinds;
      if ((!resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) ||
           rhsBits.size() != lhsAssignBits.size()) &&
          (!resolveUnknownLiteralBitsAsZero(
             design,
             *rhs,
             lhsAssignBits.size(),
             rhsBits,
             usedUnknownLiteralFallback,
             &unknownKinds) ||
           rhsBits.size() != lhsAssignBits.size() || !usedUnknownLiteralFallback)) {
        std::ostringstream reason;
        reason << "Unsupported RHS in continuous assign in module '"
               << moduleName << "': " << describeExpression(*rhs);
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
      }
      if (usedUnknownLiteralFallback) {
        reportWarning(
          "unknown_literal_continuous_assign_rhs",
          formatUnknownLiteralWarning("continuous assign RHS", unknownKinds),
          assignSourceRange);
      }
      for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
        createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
      }
      continue;
    }

    if (lhsResolvedAsBitSlice) {
      const bool rhsIsFixedStreaming =
        rhs->kind == slang::ast::ExpressionKind::Streaming &&
        rhs->as<slang::ast::StreamingConcatenationExpression>().isFixedSize();
      const auto* rhsStripped = stripConversions(*rhs);
      const bool rhsIsResizableLiteral =
        rhsStripped &&
        (rhsStripped->kind == slang::ast::ExpressionKind::IntegerLiteral ||
         rhsStripped->kind ==
           slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral);
      size_t rhsWidthBits = lhsBits.size();
      if (!rhsIsFixedStreaming && !lhsResolvedAsPackedMemberSlice &&
          !lhsResolvedAsPackedArrayElement &&
          !rhsIsResizableLiteral) {
        auto rhsWidth = getRepresentableExpressionBitWidth(*rhs);
        if (!rhsWidth || !*rhsWidth ||
            (rhs->type->getCanonicalType().isUnpackedArray() &&
             *rhsWidth != lhsBits.size())) {
          reportUnsupportedError( // LCOV_EXCL_LINE
            "Unsupported net compatibility in continuous assign", // LCOV_EXCL_LINE
            assignSourceRange); // LCOV_EXCL_LINE
          continue; // LCOV_EXCL_LINE
        }
      }
      std::vector<SNLBitNet*> rhsBits;
      bool usedUnknownLiteralFallback = false;
      UnknownLiteralKinds unknownKinds;
      if ((!resolveExpressionBits(design, *rhs, rhsWidthBits, rhsBits) ||
           rhsBits.size() != lhsBits.size()) &&
          (!resolveUnknownLiteralBitsAsZero(
             design,
             *rhs,
             rhsWidthBits,
             rhsBits,
             usedUnknownLiteralFallback,
             &unknownKinds) ||
           rhsBits.size() != lhsBits.size() || !usedUnknownLiteralFallback)) {
        std::ostringstream reason;
        reason << "Unsupported RHS in continuous assign in module '"
               << moduleName << "': " << describeExpression(*rhs);
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
      }
      if (usedUnknownLiteralFallback) {
        reportWarning(
          "unknown_literal_continuous_assign_rhs",
          formatUnknownLiteralWarning("continuous assign RHS", unknownKinds),
          assignSourceRange);
      }
      for (size_t i = 0; i < lhsBits.size(); ++i) {
        createAssignInstance(design, rhsBits[i], lhsBits[i], assignSourceRange);
      }
      continue;
    }

    auto rhsNet = isConstantValueReferenceExpression(*rhs) ?
      nullptr :
      resolveExpressionNet(design, *rhs);
    auto lhsAssignBits = collectBits(lhsNet);
    if (!rhsNet) {
      std::vector<SNLBitNet*> rhsBits;
      bool usedUnknownLiteralFallback = false;
      UnknownLiteralKinds unknownKinds;
      if (!lhsAssignBits.empty() &&
          ((resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) &&
            rhsBits.size() == lhsAssignBits.size()) ||
           // LCOV_EXCL_START
           // Once a concrete RHS net exists and the fast direct-connect path fails, unknown
           // literal trees have already been normalized through the earlier !rhsNet fallback.
           // Keep this secondary path as a defensive fallback for future expression-lowering
           // changes.
           (resolveUnknownLiteralBitsAsZero(
              design,
              *rhs,
              lhsAssignBits.size(),
              rhsBits,
              usedUnknownLiteralFallback,
              &unknownKinds) &&
            rhsBits.size() == lhsAssignBits.size() && usedUnknownLiteralFallback)
           // LCOV_EXCL_STOP
           )) {
        // LCOV_EXCL_START
        if (usedUnknownLiteralFallback) {
          reportWarning(
            "unknown_literal_continuous_assign_rhs",
            formatUnknownLiteralWarning("continuous assign RHS", unknownKinds),
            assignSourceRange);
        }
        // LCOV_EXCL_STOP
        for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
          createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
        }
        continue;
      }
      std::ostringstream reason;
      reason << "Unsupported RHS in continuous assign in module '"
             << moduleName << "': " << describeExpression(*rhs);
      reportUnsupportedError(reason.str(), assignSourceRange);
      continue;
    }
    if (!createDirectAssign(design, rhsNet, lhsNet, assignSourceRange)) {
      std::vector<SNLBitNet*> rhsBits;
      bool usedUnknownLiteralFallback = false;
      UnknownLiteralKinds unknownKinds;
      if (!lhsAssignBits.empty() &&
          ((resolveExpressionBits(design, *rhs, lhsAssignBits.size(), rhsBits) &&
            rhsBits.size() == lhsAssignBits.size()) ||
           // LCOV_EXCL_START
           // As above, once a concrete RHS net exists and the direct net-to-net connection
           // fails, parser-backed unknown-literal trees have already been consumed by the
           // earlier !rhsNet fallback.
           (resolveUnknownLiteralBitsAsZero(
              design,
              *rhs,
              lhsAssignBits.size(),
              rhsBits,
              usedUnknownLiteralFallback,
              &unknownKinds) &&
            rhsBits.size() == lhsAssignBits.size() && usedUnknownLiteralFallback)
           // LCOV_EXCL_STOP
           )) {
        if (usedUnknownLiteralFallback) {
          // LCOV_EXCL_START
          reportWarning(
            "unknown_literal_continuous_assign_rhs",
            formatUnknownLiteralWarning("continuous assign RHS", unknownKinds),
            assignSourceRange);
          // LCOV_EXCL_STOP
        } // LCOV_EXCL_LINE
        for (size_t i = 0; i < lhsAssignBits.size(); ++i) {
          createAssignInstance(design, rhsBits[i], lhsAssignBits[i], assignSourceRange);
        }
        continue;
      }
      // LCOV_EXCL_START
      // Remaining direct-connect failures after the bit-level resize fallbacks above are
      // currently diagnosed earlier by parser/type filtering in the parser-backed suite.
      reportUnsupportedError(
        "Unsupported net compatibility in continuous assign",
        assignSourceRange);
      // LCOV_EXCL_STOP
    }
    }
  };
  visitScope(body);
}
}  // namespace naja::NL::svconstructor
