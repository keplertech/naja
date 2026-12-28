// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

bool SNLSVConstructorImpl::assignmentUpdatesActiveProceduralValue(const AssignAction& action) const {
  return action.scheduling == ProceduralAssignmentScheduling::Blocking;
}

bool SNLSVConstructorImpl::assignmentActionRequiresCurrentBits(const AssignAction& action) const {
  return action.stepDelta != 0 || action.compoundOp.has_value();
}

bool SNLSVConstructorImpl::isIntegralNamedLHS(const Expression* expr) const {
  const auto* stripped = expr ? stripConversions(*expr) : nullptr;
  return stripped &&
         stripped->kind == slang::ast::ExpressionKind::NamedValue &&
         getIntegralExpressionBitWidth(*stripped);
}

bool SNLSVConstructorImpl::actionReferencesLHSRoot(
  const AssignAction& action,
  const Expression& lhsExpr) const {
  if (action.stepDelta != 0 || action.compoundOp.has_value() || !action.rhs) {
    return true;
  }
  const slang::ast::ValueSymbol* lhsSymbol = nullptr;
  if (!tryGetRootValueSymbolReference(lhsExpr, lhsSymbol)) {
    return true; // LCOV_EXCL_LINE
  }
  std::unordered_set<const slang::ast::ValueSymbol*> rhsSymbols;
  collectExpressionRootValueSymbols(*action.rhs, rhsSymbols);
  return rhsSymbols.contains(lhsSymbol);
}

bool SNLSVConstructorImpl::canLowerAlwaysLatchAsCombinational(const Statement& stmt) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }

  const Expression* directLhs = nullptr;
  AssignAction directAction;
  if (extractAssignment(*current, directLhs, directAction)) {
    return isIntegralNamedLHS(directLhs) &&
           !actionReferencesLHSRoot(directAction, *directLhs);
  }

  AlwaysLatchPattern pattern;
  if (!extractAlwaysLatchPattern(stmt, pattern) || !pattern.hasDefault ||
      !isIntegralNamedLHS(pattern.lhs) ||
      !pattern.defaultLhs ||
      !sameLhs(pattern.defaultLhs, pattern.lhs)) {
    return false;
  }

  if (actionReferencesLHSRoot(pattern.dataAction, *pattern.lhs) ||
      actionReferencesLHSRoot(pattern.defaultAction, *pattern.lhs)) {
    return false;
  }
  return std::none_of(
    pattern.additionalBranches.begin(),
    pattern.additionalBranches.end(),
    [&](const auto& branch) {
      return actionReferencesLHSRoot(branch.action, *pattern.lhs);
    });
}

const Statement* SNLSVConstructorImpl::unwrapStatement(const Statement& stmt) const {
  const Statement* current = &stmt;
  while (current) {
    if (current->kind == slang::ast::StatementKind::Invalid) {
      const auto* child = current->as<slang::ast::InvalidStatement>().child;
      if (child) {
        current = child;
        continue;
      }
    }
    if (current->kind == slang::ast::StatementKind::Timed) {
      const auto& timed = current->as<slang::ast::TimedStatement>();
      if (timed.timing.kind == slang::ast::TimingControlKind::Delay) {
        current = &timed.stmt;
        continue;
      }
    }
    if (current->kind == slang::ast::StatementKind::Block) {
      current = &current->as<slang::ast::BlockStatement>().body;
      continue;
    }
    if (current->kind == slang::ast::StatementKind::List) {
      const auto& list = current->as<slang::ast::StatementList>().list;
      if (list.size() == 1) {
        // LCOV_EXCL_START
        current = list[0];
        continue;
      } // LCOV_EXCL_STOP
    }
    break;
  }
  return current;
}

bool SNLSVConstructorImpl::isDiscardedInputOnlyFunctionCall(const Expression& expr) const {
  if (expr.kind != slang::ast::ExpressionKind::Call) {
    return false;
  }
  const auto& callExpr = expr.as<slang::ast::CallExpression>();
  if (callExpr.isSystemCall()) {
    // $cast as a statement writes its first argument (IEEE 1800-2017, 6.24.2).
    return callExpr.getSubroutineName() != "$cast";
  }
  if (callExpr.subroutine.index() != 0) {
    return false; // LCOV_EXCL_LINE
  }
  const auto* subroutine = std::get<0>(callExpr.subroutine);
  if (!subroutine || !returnsAtOnce(*subroutine)) {
    return false;
  }
  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr.arguments();
  if (formalArgs.size() != callArgs.size()) {
    return false; // LCOV_EXCL_LINE
  }
  for (const auto* formalArg : formalArgs) {
    if (!formalArg || formalArg->direction != ArgumentDirection::In) {
      return false;
    }
  }
  return !writesOutside(*subroutine);
}

bool SNLSVConstructorImpl::isLocalOfSubroutine(const Symbol& symbol) {
  for (const auto* scope = symbol.getParentScope(); scope;
       scope = scope->asSymbol().getParentScope()) {
    if (scope->asSymbol().kind == SymbolKind::Subroutine) return true;
  }
  return false;
}

bool SNLSVConstructorImpl::isAutomaticVariable(const slang::ast::ValueSymbol& symbol) const {
  return (symbol.kind == SymbolKind::Variable &&
      symbol.as<slang::ast::VariableSymbol>().lifetime == slang::ast::VariableLifetime::Automatic) ||
    (activeInlinedCallSubroutines_.empty() && isLocalOfSubroutine(symbol));
}

void SNLSVConstructorImpl::forEachReadOfCall(
  const slang::ast::CallExpression& call,
  const std::function<void(const slang::ast::ValueSymbol&)>& variable) {
  if (call.isSystemCall()) return;
  std::unordered_set<const Symbol*> seen {std::get<0>(call.subroutine)};
  std::get<0>(call.subroutine)->getBody().visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::CallExpression& nested) {
      self.visitDefault(nested);
      if (!nested.isSystemCall() && seen.insert(std::get<0>(nested.subroutine)).second)
        std::get<0>(nested.subroutine)->getBody().visit(self);
    },
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      if (slang::ast::VariableSymbol::isKind(value.symbol.kind) &&
          !isLocalOfSubroutine(value.symbol)) variable(value.symbol);
    }));
}

void SNLSVConstructorImpl::forEachWritten(
  const Expression& target, const std::function<void(const Expression&)>& variable,
  const std::function<void(const Expression&)>& index) {
  switch (target.kind) {
    case slang::ast::ExpressionKind::ElementSelect: {
      const auto& select = target.as<slang::ast::ElementSelectExpression>();
      if (index) index(select.selector());
      return forEachWritten(select.value(), variable, index);
    }
    case slang::ast::ExpressionKind::RangeSelect: {
      const auto& select = target.as<slang::ast::RangeSelectExpression>();
      if (index) index(select.left());
      if (index) index(select.right());
      return forEachWritten(select.value(), variable, index);
    }
    case slang::ast::ExpressionKind::MemberAccess:
      return forEachWritten(
        target.as<slang::ast::MemberAccessExpression>().value(), variable, index);
    case slang::ast::ExpressionKind::Conversion:
      return forEachWritten(
        target.as<slang::ast::ConversionExpression>().operand(), variable, index);
    case slang::ast::ExpressionKind::Concatenation:
      for (const auto* operand : target.as<slang::ast::ConcatenationExpression>().operands())
        forEachWritten(*operand, variable, index);
      return;
    case slang::ast::ExpressionKind::Streaming:
      for (const auto& stream : target.as<slang::ast::StreamingConcatenationExpression>().streams())
        forEachWritten(*stream.operand, variable, index);
      return;
    default:
      return variable(target);
  }
}

bool SNLSVConstructorImpl::writesOutside(const slang::ast::SubroutineSymbol& subroutine) const {
  const auto known = writesOutside_.find(&subroutine);
  if (known != writesOutside_.end()) return known->second;
  bool outside = false;
  std::unordered_set<const slang::ast::SubroutineSymbol*> seen {&subroutine};
  // A variable that no net stands for, as a string or a member of a class, is
  // none of the design.
  const auto written = [&](const Expression& target) {
    forEachWritten(target, [&](const Expression& variable) {
      const auto* symbol = slang::ast::ValueExpressionBase::isKind(variable.kind)
        ? &variable.as<slang::ast::ValueExpressionBase>().symbol : nullptr;
      outside = outside || (getRepresentableTypeBitWidth(*variable.type).has_value() &&
        (!symbol || (symbol->kind != SymbolKind::ClassProperty && !isLocalOfSubroutine(*symbol))));
    });
  };
  subroutine.getBody().visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
      written(assignment.left());
      self.visitDefault(assignment);
    },
    [&](auto& self, const slang::ast::UnaryExpression& unary) {
      if (slang::ast::OpInfo::isLValue(unary.op)) written(unary.operand());
      self.visitDefault(unary);
    },
    [&](auto& self, const slang::ast::VariableDeclStatement& declaration) {
      if (const auto* value = declaration.symbol.getInitializer()) value->visit(self);
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      if (!call.isSystemCall() && seen.insert(std::get<0>(call.subroutine)).second)
        std::get<0>(call.subroutine)->getBody().visit(self);
      if (call.isSystemCall() && call.getSubroutineName() == "$cast")
        written(*call.arguments().front());
      self.visitDefault(call);
    }));
  return writesOutside_[&subroutine] = outside;
}

const Statement* SNLSVConstructorImpl::runInPlace(
  const slang::ast::CallExpression& call, slang::SourceRange range, const Symbol& block,
  std::vector<const slang::ast::SubroutineSymbol*>& running) const {
  const auto& subroutine = *std::get<0>(call.subroutine);
  const auto refuse = [&](const char* reason) {
    callsNotRun_.emplace(&call, reason);
    return nullptr;
  };
  if (std::find(running.begin(), running.end(), &subroutine) != running.end())
    return refuse("it calls itself");
  // A name in the function stands for a net of the module that declares it.
  const auto moduleOf = [](const Symbol& symbol) {
    const auto* scope = symbol.getParentScope();
    while (scope && scope->asSymbol().kind != SymbolKind::InstanceBody)
      scope = scope->asSymbol().getParentScope();
    return scope;
  };
  if (!moduleOf(subroutine) || moduleOf(subroutine) != moduleOf(block))
    return refuse("it is declared outside the module of the call");

  std::vector<const Statement*> statements;
  const auto formals = subroutine.getArguments();
  const auto actuals = call.arguments();
  for (size_t i = 0; i < formals.size() && i < actuals.size(); ++i) {
    const auto& formal = *formals[i];
    auto& nodes = resolvedEventControlNodes_;
    auto* name = nodes.emplace<slang::ast::NamedValueExpression>(formal, range);
    const auto* assignment = nodes.emplace<slang::ast::AssignmentExpression>(
      std::nullopt, false, formal.getType(), *name, const_cast<Expression&>(*actuals[i]),
      nullptr, range);
    statements.push_back(nodes.emplace<slang::ast::VariableDeclStatement>(formal, range));
    statements.push_back(nodes.emplace<slang::ast::ExpressionStatement>(*assignment, range));
  }
  // The statements of the body, without a `return` that ends it.
  const auto* body = &subroutine.getBody();
  while (body->kind == slang::ast::StatementKind::Block)
    body = &body->as<slang::ast::BlockStatement>().body;
  const size_t start = statements.size();
  if (body->kind == slang::ast::StatementKind::List) {
    const auto& list = body->as<slang::ast::StatementList>().list;
    statements.insert(statements.end(), list.begin(), list.end());
  } else {
    statements.push_back(body);
  }
  const char* reason = nullptr;
  const auto checkValue = [&](const slang::ast::ReturnStatement& ending) {
    if (ending.expr && hasWritingCall(*ending.expr))
      reason = "its return value calls another such function";
  };
  if (statements.size() > start && statements.back()->kind == slang::ast::StatementKind::Return) {
    checkValue(statements.back()->as<slang::ast::ReturnStatement>());
    statements.pop_back();
  }
  // A static variable keeps its value from one call to the next (IEEE
  // 1800-2017, 13.4.2), which nothing sees when each call sets it first: the
  // first statement after its declaration that names it assigns it whole.
  const auto setFirst = [](std::span<const Statement* const> list, const Symbol& variable) {
    const auto names = [&](const auto& node) {
      bool named = false;
      node.visit(slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::VariableDeclStatement& declaration) {
          if (const auto* value = declaration.symbol.getInitializer()) value->visit(self);
        },
        [&](auto&, const slang::ast::ValueExpressionBase& value) {
          named = named || &value.symbol == &variable;
        }));
      return named;
    };
    const auto sets = [&](const Expression& expr) {
      if (expr.kind != slang::ast::ExpressionKind::Assignment) return false;
      const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
      return assignment.isBlocking() && !assignment.isCompound() &&
        assignment.left().kind == slang::ast::ExpressionKind::NamedValue &&
        assignment.left().getSymbolReference() == &variable && !names(assignment.right());
    };
    for (const auto* item : list) {
      if (!names(*item)) continue;
      if (item->kind == slang::ast::StatementKind::ExpressionStatement)
        return sets(item->as<slang::ast::ExpressionStatement>().expr);
      if (item->kind != slang::ast::StatementKind::ForLoop) return false;
      const auto& first = item->as<slang::ast::ForLoopStatement>().initializers;
      return first.size() == 1 && sets(*first.front());
    }
    return true;
  };
  const auto checkList = [&](std::span<const Statement* const> list) {
    for (size_t i = 0; i < list.size(); ++i) {
      if (list[i]->kind != slang::ast::StatementKind::VariableDeclaration) continue;
      const auto& variable = list[i]->as<slang::ast::VariableDeclStatement>().symbol;
      if (variable.lifetime == slang::ast::VariableLifetime::Static &&
          (variable.getInitializer() || !setFirst(list.subspan(i + 1), variable)))
        reason = "it has a static variable that keeps its value between calls";
    }
  };
  const auto own = std::span<const Statement* const>(statements).subspan(start);
  checkList(own);
  if (const auto* value = subroutine.returnValVar; value &&
      value->lifetime == slang::ast::VariableLifetime::Static && !setFirst(own, *value))
    reason = "it has a static variable that keeps its value between calls";
  bool returnsEarly = false;
  size_t loops = 0;
  const auto inLoop = [&](auto& self, const auto& loop) {
    ++loops;
    self.visitDefault(loop);
    --loops;
  };
  auto check = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ReturnStatement& ending) {
      returnsEarly = true;
      checkValue(ending);
      if (loops) reason = "it returns from within a loop";
    },
    [&](auto& self, const slang::ast::ForLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::ForeachLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::RepeatLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::WhileLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::DoWhileLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::ForeverLoopStatement& loop) { inLoop(self, loop); },
    [&](auto& self, const slang::ast::StatementList& list) {
      checkList(list.list);
      self.visitDefault(list);
    });
  running.push_back(&subroutine);
  for (size_t i = start; i < statements.size(); ++i) {
    statements[i]->visit(check);
    statements[i] = runCallsInPlace(*statements[i], block, running);
  }
  running.pop_back();
  if (reason) return refuse(reason);
  auto& nodes = resolvedEventControlNodes_;
  const auto listOf = [&](std::span<const Statement* const> list) -> const Statement* {
    return nodes.emplace<slang::ast::StatementList>(nodes.copyFrom(list), range);
  };
  if (returnsEarly) {
    // A loop of one turn, which each `return` leaves as a `break` (12.8).
    statements.push_back(nodes.emplace<slang::ast::BreakStatement>(range));
    const auto* body = listOf(std::span<const Statement* const>(statements).subspan(start));
    statements.resize(start);
    statements.push_back(nodes.emplace<slang::ast::ForeverLoopStatement>(*body, range));
  }
  return listOf(statements);
}

const Statement* SNLSVConstructorImpl::runCallsInPlace(
  const Statement& stmt, const Symbol& block,
  std::vector<const slang::ast::SubroutineSymbol*>& running) const {
  using slang::ast::StatementKind;
  auto& nodes = resolvedEventControlNodes_;
  const auto inner = [&](const Statement& child) {
    return runCallsInPlace(child, block, running);
  };
  // The statement `built` in place of `stmt`.
  const auto instead = [&](auto* built) -> const Statement* {
    built->syntax = stmt.syntax;
    return built;
  };
  switch (stmt.kind) {
    case StatementKind::Return:
      return instead(nodes.emplace<slang::ast::BreakStatement>(stmt.sourceRange));
    case StatementKind::ExpressionStatement: {
      const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
      if (expr.kind != slang::ast::ExpressionKind::Call) return &stmt;
      const auto& call = expr.as<slang::ast::CallExpression>();
      if (!isWritingCall(call)) return &stmt;
      const auto* run = runInPlace(call, stmt.sourceRange, block, running);
      return run ? run : &stmt;
    }
    case StatementKind::Block: {
      const auto& own = stmt.as<slang::ast::BlockStatement>();
      const auto* body = inner(own.body);
      if (body == &own.body) return &stmt;
      auto* built = nodes.emplace<slang::ast::BlockStatement>(*body, own.blockKind, own.sourceRange);
      built->blockSymbol = own.blockSymbol;
      return instead(built);
    }
    case StatementKind::List: {
      std::vector<const Statement*> list;
      bool changed = false;
      for (const auto* item : stmt.as<slang::ast::StatementList>().list) {
        list.push_back(inner(*item));
        changed = changed || list.back() != item;
      }
      if (!changed) return &stmt;
      return instead(nodes.emplace<slang::ast::StatementList>(
        nodes.copyFrom(std::span<const Statement* const>(list)), stmt.sourceRange));
    }
    case StatementKind::Timed: {
      const auto& own = stmt.as<slang::ast::TimedStatement>();
      const auto* body = inner(own.stmt);
      if (body == &own.stmt) return &stmt;
      return instead(nodes.emplace<slang::ast::TimedStatement>(own.timing, *body, own.sourceRange));
    }
    case StatementKind::Conditional: {
      const auto& own = stmt.as<slang::ast::ConditionalStatement>();
      const auto* ifTrue = inner(own.ifTrue);
      const auto* ifFalse = own.ifFalse ? inner(*own.ifFalse) : nullptr;
      if (ifTrue == &own.ifTrue && ifFalse == own.ifFalse) return &stmt;
      return instead(nodes.emplace<slang::ast::ConditionalStatement>(
        own.conditions, own.check, *ifTrue, ifFalse, own.sourceRange));
    }
    case StatementKind::Case: {
      const auto& own = stmt.as<slang::ast::CaseStatement>();
      std::vector<slang::ast::CaseStatement::ItemGroup> items(own.items.begin(), own.items.end());
      const auto* defaultCase = own.defaultCase ? inner(*own.defaultCase) : nullptr;
      bool changed = defaultCase != own.defaultCase;
      for (auto& item : items) {
        const auto* body = inner(*item.stmt);
        changed = changed || body != item.stmt;
        item.stmt = body;
      }
      if (!changed) return &stmt;
      return instead(nodes.emplace<slang::ast::CaseStatement>(
        own.condition, own.check, own.expr,
        nodes.copyFrom(std::span<const slang::ast::CaseStatement::ItemGroup>(items)),
        defaultCase, own.sourceRange));
    }
    default:
      break;
  }
  if (!isLoopStatement(stmt)) return &stmt;
  const auto& loopBody = getStaticLoopBody(stmt);
  const auto* body = inner(loopBody);
  if (body == &loopBody) return &stmt;
  switch (stmt.kind) {
    case StatementKind::ForLoop: {
      const auto& own = stmt.as<slang::ast::ForLoopStatement>();
      auto* built = nodes.emplace<slang::ast::ForLoopStatement>(
        own.initializers, own.stopExpr, own.steps, *body, own.sourceRange);
      built->loopVars = own.loopVars;
      return instead(built);
    }
    case StatementKind::ForeachLoop: {
      const auto& own = stmt.as<slang::ast::ForeachLoopStatement>();
      return instead(nodes.emplace<slang::ast::ForeachLoopStatement>(
        own.arrayRef, own.loopDims, *body, own.sourceRange));
    }
    case StatementKind::RepeatLoop:
      return instead(nodes.emplace<slang::ast::RepeatLoopStatement>(
        stmt.as<slang::ast::RepeatLoopStatement>().count, *body, stmt.sourceRange));
    case StatementKind::WhileLoop:
      return instead(nodes.emplace<slang::ast::WhileLoopStatement>(
        stmt.as<slang::ast::WhileLoopStatement>().cond, *body, stmt.sourceRange));
    case StatementKind::DoWhileLoop:
      return instead(nodes.emplace<slang::ast::DoWhileLoopStatement>(
        stmt.as<slang::ast::DoWhileLoopStatement>().cond, *body, stmt.sourceRange));
    default:
      return instead(nodes.emplace<slang::ast::ForeverLoopStatement>(*body, stmt.sourceRange));
  }
}

const Statement& SNLSVConstructorImpl::getBlockBody(
  const slang::ast::ProceduralBlockSymbol& block) const {
  const auto [known, isNew] = blockBodies_.emplace(&block, &block.getBody());
  if (isNew) {
    std::vector<const slang::ast::SubroutineSymbol*> running;
    known->second = runCallsInPlace(block.getBody(), block, running);
  }
  return *known->second;
}

bool SNLSVConstructorImpl::returnsAtOnce(const slang::ast::SubroutineSymbol& subroutine) const {
  if (subroutine.subroutineKind == slang::ast::SubroutineKind::Function) return true;
  const auto known = returnsAtOnce_.find(&subroutine);
  if (known != returnsAtOnce_.end()) return known->second;
  // A task that calls itself is given up by runInPlace().
  returnsAtOnce_[&subroutine] = true;
  bool waits = false;
  subroutine.getBody().visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::TimedStatement&) { waits = true; },
    [&](auto&, const slang::ast::WaitStatement&) { waits = true; },
    [&](auto&, const slang::ast::WaitForkStatement&) { waits = true; },
    [&](auto&, const slang::ast::WaitOrderStatement&) { waits = true; },
    [&](auto&, const slang::ast::EventTriggerStatement&) { waits = true; },
    [&](auto& self, const slang::ast::BlockStatement& block) {
      waits = waits || block.blockKind != slang::ast::StatementBlockKind::Sequential;
      self.visitDefault(block);
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      waits = waits || (!call.isSystemCall() && !returnsAtOnce(*std::get<0>(call.subroutine)));
      self.visitDefault(call);
    }));
  return returnsAtOnce_[&subroutine] = !waits;
}

bool SNLSVConstructorImpl::isWritingCall(const slang::ast::CallExpression& call) const {
  if (call.isSystemCall()) return false;
  const auto& subroutine = *std::get<0>(call.subroutine);
  return returnsAtOnce(subroutine) && !subroutine.hasOutputArgs() && writesOutside(subroutine);
}

bool SNLSVConstructorImpl::hasWritingCall(const Expression& expr) const {
  bool found = false;
  expr.visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::CallExpression& call) {
      found = found || isWritingCall(call);
      self.visitDefault(call);
    }));
  return found;
}

bool SNLSVConstructorImpl::refuseWritingCalls(const Statement* stmt, const Expression* expr) {
  bool refused = false;
  // The action of an assertion is not run.
  auto calls = slang::ast::makeVisitor(
    [](auto& self, const slang::ast::ImmediateAssertionStatement& assertion) {
      assertion.cond.visit(self);
    },
    [](auto& self, const slang::ast::VariableDeclStatement& declaration) {
      if (const auto* value = declaration.symbol.getInitializer()) value->visit(self);
    },
    [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
    [&](auto& self, const slang::ast::CallExpression& call) {
      self.visitDefault(call);
      if (!isWritingCall(call)) return;
      const auto reason = callsNotRun_.find(&call);
      reportUnsupportedError(
        "Unsupported call of '" + std::string(std::get<0>(call.subroutine)->name) +
          "', which writes a variable outside the function: " +
          (reason != callsNotRun_.end() ? reason->second : "only a call that is a statement of its own runs in place"),
        getSourceRange(call));
      refused = true;
    });
  if (stmt) stmt->visit(calls);
  if (expr) expr->visit(calls);
  return refused;
}

bool SNLSVConstructorImpl::isIgnorableSequentialTimingStatement(const Statement& stmt) const {
  switch (stmt.kind) {
    case slang::ast::StatementKind::Empty:
    case slang::ast::StatementKind::ConcurrentAssertion:
    case slang::ast::StatementKind::ImmediateAssertion:
    // A checker instance assigns nothing in the block that holds it.
    case slang::ast::StatementKind::ProceduralChecker:
      return true;
    case slang::ast::StatementKind::ExpressionStatement: {
      const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
      return isDiscardedInputOnlyFunctionCall(expr);
    }
    default:
      return false;
  }
}

bool SNLSVConstructorImpl::writesOnlyItsVariables(const Statement& stmt) const {
  std::unordered_set<const Symbol*> own;
  std::unordered_set<const Symbol*> functions;
  bool only = true;
  // The variable that an assignment writes, below the selects on it.
  const auto writes = [&](const auto& self, const Expression& target) -> void {
    switch (target.kind) {
      case slang::ast::ExpressionKind::NamedValue:
        only = only && own.contains(&target.as<slang::ast::NamedValueExpression>().symbol);
        break;
      case slang::ast::ExpressionKind::ElementSelect:
        self(self, target.as<slang::ast::ElementSelectExpression>().value());
        break;
      case slang::ast::ExpressionKind::RangeSelect:
        self(self, target.as<slang::ast::RangeSelectExpression>().value());
        break;
      case slang::ast::ExpressionKind::MemberAccess:
        self(self, target.as<slang::ast::MemberAccessExpression>().value());
        break;
      case slang::ast::ExpressionKind::Concatenation:
        for (const auto* operand : target.as<slang::ast::ConcatenationExpression>().operands())
          self(self, *operand);
        break;
      default:
        only = false;
    }
  };
  const auto declared = [&](const slang::ast::VariableSymbol& variable) {
    if (variable.lifetime == slang::ast::VariableLifetime::Automatic) own.insert(&variable);
    else only = false;
  };
  auto visitor = slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::VariableDeclStatement& declaration) {
      declared(declaration.symbol);
      self.visitDefault(declaration);
    },
    [&](auto& self, const slang::ast::ForLoopStatement& loop) {
      for (const auto* variable : loop.loopVars) declared(*variable);
      // A variable of the module that a `for` header counts with is no
      // assignment of the block either, in a block that has others.
      for (const auto* initializer : loop.initializers) {
        if (initializer->kind != slang::ast::ExpressionKind::Assignment) continue;
        if (const auto* counter =
              initializer->as<slang::ast::AssignmentExpression>().left().getSymbolReference())
          own.insert(counter);
      }
      self.visitDefault(loop);
    },
    [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
      only = only && !assignment.isNonBlocking();
      writes(writes, assignment.left());
      self.visitDefault(assignment);
    },
    [&](auto& self, const slang::ast::UnaryExpression& unary) {
      if (slang::ast::OpInfo::isLValue(unary.op)) writes(writes, unary.operand());
      self.visitDefault(unary);
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      if (!call.isSystemCall()) {
        only = only && isDiscardedInputOnlyFunctionCall(call);
        const auto* function = only ? std::get<0>(call.subroutine) : nullptr;
        if (function && functions.insert(function).second) {
          for (const auto& variable : function->membersOfType<slang::ast::VariableSymbol>())
            own.insert(&variable);
          function->getBody().visit(self);
        }
      }
      self.visitDefault(call);
    },
    // What waits, or starts another process, is no list of assignments.
    [&](auto&, const slang::ast::TimedStatement&) { only = false; },
    [&](auto&, const slang::ast::WaitStatement&) { only = false; },
    [&](auto&, const slang::ast::WaitForkStatement&) { only = false; },
    [&](auto&, const slang::ast::WaitOrderStatement&) { only = false; },
    [&](auto&, const slang::ast::DisableForkStatement&) { only = false; },
    [&](auto&, const slang::ast::EventTriggerStatement&) { only = false; },
    [&](auto&, const slang::ast::ProceduralAssignStatement&) { only = false; },
    [&](auto&, const slang::ast::ProceduralDeassignStatement&) { only = false; },
    [&](auto&, const slang::ast::RandCaseStatement&) { only = false; },
    [&](auto&, const slang::ast::RandSequenceStatement&) { only = false; });
  stmt.visit(visitor);
  return only;
}

bool SNLSVConstructorImpl::isIgnorableSequentialStatementTree(const Statement& stmt) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  // A list, a branch or a loop that writes nothing but variables that it
  // declares itself, which no other statement sees. A declaration alone is
  // read by the statements after it.
  if (current->kind != slang::ast::StatementKind::VariableDeclaration &&
      current->kind != slang::ast::StatementKind::ExpressionStatement &&
      writesOnlyItsVariables(*current)) {
    return true;
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    // The variables of a `for` header are declared next to their loop.
    std::vector<const slang::ast::ValueSymbol*> loopVariables;
    for (const auto* item : list) {
      if (item && item->kind == slang::ast::StatementKind::ForLoop) {
        const auto& loop = item->as<slang::ast::ForLoopStatement>();
        loopVariables.insert(loopVariables.end(), loop.loopVars.begin(), loop.loopVars.end());
      }
    }
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (item->kind == slang::ast::StatementKind::VariableDeclaration &&
          std::find(loopVariables.begin(), loopVariables.end(),
                    &item->as<slang::ast::VariableDeclStatement>().symbol) !=
            loopVariables.end()) {
        continue;
      }
      if (!isIgnorableSequentialStatementTree(*item)) {
        return false;
      }
    }
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    if (!isIgnorableSequentialStatementTree(conditional.ifTrue)) {
      return false;
    }
    return !conditional.ifFalse ||
           isIgnorableSequentialStatementTree(*conditional.ifFalse);
  }
  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& declStmt = current->as<slang::ast::VariableDeclStatement>();
    return declStmt.symbol.getInitializer() == nullptr;
  }
  if (current->kind == slang::ast::StatementKind::ForLoop) {
    // A loop over variables of its own header whose body only holds
    // assertions: it writes nothing of the design.
    const auto& loop = current->as<slang::ast::ForLoopStatement>();
    bool local = !loop.loopVars.empty();
    for (const auto* step : loop.steps) {
      step->visit(slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::NamedValueExpression& named) {
          local = local && std::find(loop.loopVars.begin(), loop.loopVars.end(),
                                     &named.symbol) != loop.loopVars.end();
          visitor.visitDefault(named);
        },
        [&](auto&, const slang::ast::HierarchicalValueExpression&) { local = false; },
        [&](auto&, const slang::ast::CallExpression&) { local = false; }));
    }
    return local && isIgnorableSequentialStatementTree(loop.body);
  }
  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    for (const auto& item : caseStmt.items) {
      if (!isIgnorableSequentialStatementTree(*item.stmt)) {
        return false;
      }
    }
    // The exercised sequential-ignore tree shapes currently omit default
    // case arms here; keep the recursive default probe only as a defensive
    // fallback for alternate AST forms.
    return !caseStmt.defaultCase || // LCOV_EXCL_LINE
           isIgnorableSequentialStatementTree(*caseStmt.defaultCase); // LCOV_EXCL_LINE
  }
  return false;
}

bool SNLSVConstructorImpl::evaluateConfigurationConstant(
  const Expression& expr,
  int64_t& value) const {
  if (getConstantInt64(expr, value)) {
    return true;
  }
  // Outside a simulation no command-line argument is given.
  const auto* stripped = stripConversions(expr);
  const bool negated = stripped && stripped->kind == slang::ast::ExpressionKind::UnaryOp &&
    stripped->as<slang::ast::UnaryExpression>().op == slang::ast::UnaryOperator::LogicalNot;
  if (negated) {
    stripped = stripConversions(stripped->as<slang::ast::UnaryExpression>().operand());
  }
  if (stripped && stripped->kind == slang::ast::ExpressionKind::Call &&
      stripped->as<slang::ast::CallExpression>().isSystemCall()) {
    const auto name = stripped->as<slang::ast::CallExpression>().getSubroutineName();
    if (name == "$value$plusargs" || name == "$test$plusargs") {
      value = negated ? 1 : 0;
      return true;
    }
  }
  if (activeForLoopConstants_.empty()) {
    return false;
  }

  const auto* evalSymbol = getConstantEvalSymbol(expr);
  if (!evalSymbol) {
    return false;
  }
  slang::ast::EvalContext evalContext(*evalSymbol);
  evalContext.pushEmptyFrame();
  for (const auto& [symbol, loopValue] : activeForLoopConstants_) {
    if (!symbol || !slang::ast::ValueSymbol::isKind(symbol->kind)) {
      return false; // LCOV_EXCL_LINE
    }
    const auto& valueSymbol = symbol->as<slang::ast::ValueSymbol>();
    const auto& type = valueSymbol.getType().getCanonicalType();
    if (!type.isIntegral() || type.getBitWidth() <= 0) {
      return false; // LCOV_EXCL_LINE
    }
    slang::SVInt constant(
      type.getBitWidth(),
      static_cast<uint64_t>(loopValue),
      type.isSigned());
    if (!evalContext.createLocal(&valueSymbol, std::move(constant))) {
      return false; // LCOV_EXCL_LINE
    }
  }

  auto evaluated = expr.eval(evalContext);
  if (!evaluated || !evaluated.isInteger() ||
      evaluated.integer().hasUnknown()) {
    return false;
  }
  return tryGetInt64FromSVInt(evaluated.integer(), value);
}

bool SNLSVConstructorImpl::isNonStructuralConfigurationAssertionAction(const Statement& stmt) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item && !isNonStructuralConfigurationAssertionAction(*item)) {
        return false;
      }
    }
    return true;
  }
  if (current->kind != slang::ast::StatementKind::ExpressionStatement) {
    return false;
  }
  const auto* expr = stripConversions(
    current->as<slang::ast::ExpressionStatement>().expr);
  if (!expr || expr->kind != slang::ast::ExpressionKind::Call) {
    return false;
  }
  const auto& call = expr->as<slang::ast::CallExpression>();
  if (!call.isSystemCall()) {
    return false;
  }
  const auto name = std::string(call.getSubroutineName());
  return name == "$display" || name == "$write" || name == "$info" ||
         name == "$warning" || name == "$error" || name == "$fatal" ||
         name == "$finish" || name == "$stop";
}

bool SNLSVConstructorImpl::analyzeConfigurationInitialStatement(
  const Statement& stmt,
  size_t& evaluatedIterations,
  std::string& failureReason) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Empty) return true;
  // Kept as a formal property, whose reader says whether it can be checked.
  // So are the assertions of a checker instance.
  if ((current->kind == slang::ast::StatementKind::ConcurrentAssertion ||
       current->kind == slang::ast::StatementKind::ProceduralChecker) &&
      options_.preserveAssertions) return true;
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item && !analyzeConfigurationInitialStatement(
            *item, evaluatedIterations, failureReason)) {
        return false;
      }
    }
    return true;
  }
  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto* initializer =
      current->as<slang::ast::VariableDeclStatement>().symbol.getInitializer();
    if (!initializer) return true;
    int64_t ignored = 0;
    if (getConstantInt64(*initializer, ignored)) return true;
    failureReason = "runtime variable initialization is not representable";
    return false;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    if (conditional.conditions.size() != 1 || !conditional.conditions[0].expr) {
      failureReason = "unsupported non-simple configuration condition"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
    int64_t conditionValue = 0;
    if (!evaluateConfigurationConstant(
          *conditional.conditions[0].expr, conditionValue)) {
      // Branches that only print leave no trace in the design.
      if (isNonStructuralConfigurationAssertionAction(conditional.ifTrue) &&
          (!conditional.ifFalse ||
           isNonStructuralConfigurationAssertionAction(*conditional.ifFalse))) {
        reportUnsupportedWarning(
          "discarded_configuration_check_condition",
          "discarding non-structural conditional in configuration-check initial block",
          getSourceRange(*current));
        return true;
      }
      if (options_.preserveAssertions) {
        // Either branch may run: the assertions of both are kept, each with
        // the condition that leads to it.
        return analyzeConfigurationInitialStatement(
                 conditional.ifTrue, evaluatedIterations, failureReason) &&
               (!conditional.ifFalse || analyzeConfigurationInitialStatement(
                 *conditional.ifFalse, evaluatedIterations, failureReason));
      }
      failureReason = "configuration condition is not statically decidable";
      return false;
    }
    if (conditionValue != 0) {
      return analyzeConfigurationInitialStatement(
        conditional.ifTrue, evaluatedIterations, failureReason);
    }
    return !conditional.ifFalse || analyzeConfigurationInitialStatement(
      *conditional.ifFalse, evaluatedIterations, failureReason);
  }
  if (current->kind == slang::ast::StatementKind::ForLoop) {
    const auto& loop = current->as<slang::ast::ForLoopStatement>();
    const Symbol* loopSymbol = nullptr;
    int64_t loopValue = 0;
    if (!extractForLoopControl(loop, loopSymbol, loopValue, failureReason) ||
        !loopSymbol || !loop.stopExpr || loop.steps.size() != 1 || !loop.steps.front()) {
      if (failureReason.empty()) {
        failureReason = "unsupported configuration-check for-loop control";
      }
      return false;
    }
    while (true) {
      bool execute = false;
      if (!evaluateForLoopStopCondition(
            *loop.stopExpr, *loopSymbol, loopValue, execute, failureReason)) {
        return false;
      }
      if (!execute) return true;
      if (++evaluatedIterations > 1000000) {
        failureReason = "configuration-check loop exceeds static evaluation limit"; // LCOV_EXCL_LINE
        return false; // LCOV_EXCL_LINE
      }
      activeForLoopConstants_.push_back({loopSymbol, loopValue});
      activeForLoopNameConstants_.push_back({std::string(loopSymbol->name), loopValue});
      const auto bindingGuard = slang::ScopeGuard([&]() {
        activeForLoopNameConstants_.pop_back();
        activeForLoopConstants_.pop_back();
      });
      if (!analyzeConfigurationInitialStatement(
            loop.body, evaluatedIterations, failureReason)) {
        return false;
      }
      int64_t nextValue = loopValue;
      if (!applyForLoopStepExpression(
            *loop.steps.front(), *loopSymbol, nextValue, failureReason) ||
          nextValue == loopValue) {
        if (failureReason.empty()) {
          failureReason = "configuration-check loop does not make progress";
        }
        return false;
      }
      loopValue = nextValue;
    }
  }
  if (current->kind == slang::ast::StatementKind::ImmediateAssertion) {
    const auto& assertion =
      current->as<slang::ast::ImmediateAssertionStatement>();
    int64_t conditionValue = 0;
    const bool plain = assertion.assertionKind == slang::ast::AssertionKind::Assert &&
                       !assertion.isDeferred && !assertion.isFinal;
    if (options_.preserveAssertions &&
        (!plain || !evaluateConfigurationConstant(assertion.cond, conditionValue) ||
         conditionValue == 0)) {
      // A check of the start of the design: it is captured as a formal
      // property, and its action blocks say nothing to a proof. One whose
      // condition is a constant 0 is a property that fails.
      runtimeInitialAssertions_.insert(current);
      return true;
    }
    if (!plain) {
      failureReason =
        "unsupported immediate assertion kind in configuration-check initial block";
      return false;
    }
    if (!evaluateConfigurationConstant(assertion.cond, conditionValue)) {
      const bool passActionIsNonStructural =
        !assertion.ifTrue ||
        isNonStructuralConfigurationAssertionAction(*assertion.ifTrue);
      const bool failActionIsNonStructural =
        !assertion.ifFalse ||
        isNonStructuralConfigurationAssertionAction(*assertion.ifFalse);
      if (passActionIsNonStructural && failActionIsNonStructural) {
        reportUnsupportedWarning(
          "discarded_configuration_check_runtime_assertion",
          "discarding non-structural runtime immediate assertion in "
          "configuration-check initial block",
          getSourceRange(*current));
        return true;
      }
      failureReason =
        "immediate assertion condition is not statically decidable";
      return false;
    }
    const Statement* reachableAction =
      conditionValue != 0 ? assertion.ifTrue : assertion.ifFalse;
    if (reachableAction) {
      return analyzeConfigurationInitialStatement(
        *reachableAction, evaluatedIterations, failureReason);
    }
    if (conditionValue == 0) {
      failureReason =
        "statically failed immediate assertion in configuration-check initial block";
      return false;
    }
    return true;
  }
  if (current->kind == slang::ast::StatementKind::ExpressionStatement) {
    const auto* expr = stripConversions(
      current->as<slang::ast::ExpressionStatement>().expr);
    if (!expr || expr->kind != slang::ast::ExpressionKind::Call) {
      failureReason = "arbitrary runtime expression is not representable";
      return false;
    }
    const auto& call = expr->as<slang::ast::CallExpression>();
    if (!call.isSystemCall()) {
      failureReason = "user task or function call is not representable";
      return false;
    }
    const auto name = std::string(call.getSubroutineName());
    // An assertion action control task changes which pass and fail statements
    // run, and no result of a check (IEEE 1800-2017, 20.12): the six tasks
    // named after the control types 6 to 11 of $assertcontrol, and that task
    // with one of these types.
    bool actionControl =
      name == "$assertpasson" || name == "$assertpassoff" || name == "$assertfailon" ||
      name == "$assertfailoff" || name == "$assertnonvacuouson" ||
      name == "$assertvacuousoff";
    if (name == "$assertcontrol" && !call.arguments().empty()) {
      int64_t controlType = 0;
      actionControl =
        evaluateConfigurationConstant(*call.arguments().front(), controlType) &&
        controlType >= 6 && controlType <= 11;
    }
    if (actionControl || name == "$display" || name == "$write" || name == "$info" ||
        name == "$warning" || name == "$value$plusargs" || name == "$test$plusargs") {
      reportUnsupportedWarning(
        "discarded_configuration_check_system_task_" + name.substr(1),
        "discarding non-structural system task '" + name +
          "' in configuration-check initial block",
        getSourceRange(*current));
      return true;
    }
    if (name == "$error" || name == "$fatal") {
      failureReason = "statically reachable " + name +
        " in configuration-check initial block";
      return false;
    }
    if (name == "$finish" || name == "$stop") {
      failureReason = "statically reachable " + name +
        " in configuration-check initial block";
      return false;
    }
    failureReason = "unsupported system task '" + name +
      "' in configuration-check initial block";
    return false;
  }
  failureReason =
    "timing, event, or arbitrary runtime behavior in initial block is not representable";
  return false;
}

void SNLSVConstructorImpl::collectExpressionRootValueSymbols(
  const Expression& expr,
  std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return; // LCOV_EXCL_LINE
  }

  if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    symbols.insert(&stripped->as<slang::ast::ValueExpressionBase>().symbol);
    return;
  }

  switch (stripped->kind) {
    case slang::ast::ExpressionKind::UnaryOp:
      collectExpressionRootValueSymbols(
        stripped->as<slang::ast::UnaryExpression>().operand(),
        symbols);
      return;
    case slang::ast::ExpressionKind::BinaryOp: {
      const auto& binary = stripped->as<slang::ast::BinaryExpression>();
      collectExpressionRootValueSymbols(binary.left(), symbols);
      collectExpressionRootValueSymbols(binary.right(), symbols);
      return;
    }
    case slang::ast::ExpressionKind::ElementSelect: {
      const auto& element = stripped->as<slang::ast::ElementSelectExpression>();
      collectExpressionRootValueSymbols(element.value(), symbols);
      collectExpressionRootValueSymbols(element.selector(), symbols);
      return;
    }
    case slang::ast::ExpressionKind::RangeSelect: {
      const auto& range = stripped->as<slang::ast::RangeSelectExpression>();
      collectExpressionRootValueSymbols(range.value(), symbols);
      collectExpressionRootValueSymbols(range.left(), symbols);
      collectExpressionRootValueSymbols(range.right(), symbols);
      return;
    }
    case slang::ast::ExpressionKind::MemberAccess:
      collectExpressionRootValueSymbols(
        stripped->as<slang::ast::MemberAccessExpression>().value(),
        symbols);
      return;
    case slang::ast::ExpressionKind::ConditionalOp: {
      const auto& conditional = stripped->as<slang::ast::ConditionalExpression>();
      for (const auto& condition : conditional.conditions) {
        if (condition.expr) {
          collectExpressionRootValueSymbols(*condition.expr, symbols);
        }
      }
      collectExpressionRootValueSymbols(conditional.left(), symbols);
      collectExpressionRootValueSymbols(conditional.right(), symbols);
      return;
    }
    case slang::ast::ExpressionKind::Concatenation:
      for (const auto* operand :
           stripped->as<slang::ast::ConcatenationExpression>().operands()) {
        if (operand) {
          collectExpressionRootValueSymbols(*operand, symbols);
        }
      }
      return;
    case slang::ast::ExpressionKind::Streaming:
      for (const auto& stream :
           stripped->as<slang::ast::StreamingConcatenationExpression>().streams()) {
        collectExpressionRootValueSymbols(*stream.operand, symbols);
        if (stream.withExpr) {
          collectExpressionRootValueSymbols(*stream.withExpr, symbols);
        }
      }
      return;
    case slang::ast::ExpressionKind::Replication: {
      const auto& replication = stripped->as<slang::ast::ReplicationExpression>();
      collectExpressionRootValueSymbols(replication.count(), symbols);
      collectExpressionRootValueSymbols(replication.concat(), symbols);
      return;
    }
    case slang::ast::ExpressionKind::Call:
      for (const auto* argument :
           stripped->as<slang::ast::CallExpression>().arguments()) {
        if (argument) {
          collectExpressionRootValueSymbols(*argument, symbols);
        }
      }
      forEachReadOfCall(stripped->as<slang::ast::CallExpression>(),
        [&](const slang::ast::ValueSymbol& symbol) { symbols.insert(&symbol); });
      return;
    // LCOV_EXCL_START
    case slang::ast::ExpressionKind::Assignment: {
      // Assignment expressions are legal expression tree nodes, but the
      // currently supported replay dependency cases only need their RHS
      // when such a node has already survived earlier lowering.
      const auto& assignment = stripped->as<slang::ast::AssignmentExpression>();
      collectExpressionRootValueSymbols(assignment.right(), symbols);
      return;
    }
    // LCOV_EXCL_STOP
    default:
      return;
  }
}

bool SNLSVConstructorImpl::initializesAutomaticFunctionArray(const slang::ast::VariableSymbol& symbol) const {
  return symbol.lifetime == slang::ast::VariableLifetime::Automatic &&
    symbol.getType().getCanonicalType().isUnpackedArray() &&
    !activeInlinedCallSubroutines_.empty() &&
    isSymbolInSubroutineScope(symbol, *activeInlinedCallSubroutines_.back());
}

void SNLSVConstructorImpl::collectProceduralLHSIndexSymbols(
  const Expression& expression,
  std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const {
  const auto* walking = stripConversions(expression);
  while (walking) {
    if (walking->kind == slang::ast::ExpressionKind::ElementSelect) {
      const auto& select = walking->as<slang::ast::ElementSelectExpression>();
      collectExpressionRootValueSymbols(select.selector(), symbols);
      walking = stripConversions(select.value());
    } else if (walking->kind == slang::ast::ExpressionKind::RangeSelect) {
      const auto& select = walking->as<slang::ast::RangeSelectExpression>();
      collectExpressionRootValueSymbols(select.left(), symbols);
      collectExpressionRootValueSymbols(select.right(), symbols);
      walking = stripConversions(select.value());
    } else if (walking->kind == slang::ast::ExpressionKind::MemberAccess) {
      walking = stripConversions(walking->as<slang::ast::MemberAccessExpression>().value());
    } else {
      break;
    }
  }
}

void SNLSVConstructorImpl::collectProceduralReplayDependencies(
  const Statement& stmt,
  ProceduralReplayDependencyMap& dependencyMap,
  const std::unordered_set<const slang::ast::ValueSymbol*>& conditionSymbols,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current ||
      isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::Break ||
      current->kind == slang::ast::StatementKind::Continue) {
    return;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item) {
        collectProceduralReplayDependencies(
          *item,
          dependencyMap,
          conditionSymbols,
          ignoredSymbols);
      }
    }
    return;
  }

  if (isLoopStatement(*current)) {
    auto loopConditionSymbols = conditionSymbols;
    if (loopExitsOnSignal(*current)) {
      // What a turn assigns depends on every test that can end the loop or
      // an earlier part of the turn.
      auto conditions = slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::ConditionalStatement& conditional) {
          for (const auto& condition : conditional.conditions) {
            collectExpressionRootValueSymbols(*condition.expr, loopConditionSymbols);
          }
          visitor.visitDefault(conditional);
        },
        [&](auto& visitor, const slang::ast::CaseStatement& cases) {
          collectExpressionRootValueSymbols(cases.expr, loopConditionSymbols);
          for (const auto& item : cases.items) {
            for (const auto* expr : item.expressions) {
              collectExpressionRootValueSymbols(*expr, loopConditionSymbols);
            }
          }
          visitor.visitDefault(cases);
        });
      getStaticLoopBody(*current).visit(conditions);
      if (const auto* tested = getLoopExpression(*current)) {
        collectExpressionRootValueSymbols(*tested, loopConditionSymbols);
      }
      if (current->kind == slang::ast::StatementKind::ForLoop) {
        const auto& loop = current->as<slang::ast::ForLoopStatement>();
        if (loop.stopExpr) collectExpressionRootValueSymbols(*loop.stopExpr, loopConditionSymbols);
        // So does an index that is read after the loop.
        const Symbol* index = nullptr;
        int64_t value = 0;
        std::string unusedReason;
        if (loop.loopVars.empty() && extractForLoopControl(loop, index, value, unusedReason) &&
            index->kind == SymbolKind::Variable) {
          dependencyMap[&index->as<slang::ast::ValueSymbol>()].insert(
            loopConditionSymbols.begin(), loopConditionSymbols.end());
        }
      }
    }
    collectProceduralReplayDependencies(
      getStaticLoopBody(*current),
      dependencyMap,
      loopConditionSymbols,
      ignoredSymbols);
    return;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    auto branchConditionSymbols = conditionSymbols;
    if (conditional.conditions.size() == 1 && conditional.conditions[0].expr) {
      collectExpressionRootValueSymbols(
        *conditional.conditions[0].expr,
        branchConditionSymbols);
    }
    collectProceduralReplayDependencies(
      conditional.ifTrue,
      dependencyMap,
      branchConditionSymbols,
      ignoredSymbols);
    if (conditional.ifFalse) {
      collectProceduralReplayDependencies(
        *conditional.ifFalse,
        dependencyMap,
        branchConditionSymbols,
        ignoredSymbols);
    }
    return;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    auto caseConditionSymbols = conditionSymbols;
    collectExpressionRootValueSymbols(caseStmt.expr, caseConditionSymbols);
    for (const auto& item : caseStmt.items) {
      auto itemConditionSymbols = caseConditionSymbols;
      for (const auto* expr : item.expressions) {
        if (expr) {
          collectExpressionRootValueSymbols(*expr, itemConditionSymbols);
        }
      }
      collectProceduralReplayDependencies(
        *item.stmt,
        dependencyMap,
        itemConditionSymbols,
        ignoredSymbols);
    }
    if (caseStmt.defaultCase) {
      collectProceduralReplayDependencies(
        *caseStmt.defaultCase,
        dependencyMap,
        caseConditionSymbols,
        ignoredSymbols);
    }
    return;
  }

  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& declStmt = current->as<slang::ast::VariableDeclStatement>();
    if (!declStmt.symbol.getInitializer() ||
        (ignoredSymbols && ignoredSymbols->contains(&declStmt.symbol))) {
      return;
    }
    auto& deps = dependencyMap[&declStmt.symbol];
    deps.insert(conditionSymbols.begin(), conditionSymbols.end());
    collectExpressionRootValueSymbols(*declStmt.symbol.getInitializer(), deps);
    return;
  }

  {
    const slang::ast::SubroutineSymbol* subroutine = nullptr;
    const auto* callExpr = getOutputFunctionCallExpression(*current, subroutine);
    if (callExpr && subroutine) {
      auto formalArgs = subroutine->getArguments();
      auto callArgs = callExpr->arguments();
      if (formalArgs.size() != callArgs.size()) {
        return; // LCOV_EXCL_LINE
      }
      std::unordered_set<const slang::ast::ValueSymbol*> callSymbols = conditionSymbols;
      for (size_t i = 0; i < formalArgs.size(); ++i) {
        const auto* formalArg = formalArgs[i];
        const auto* callArg = callArgs[i];
        if (!formalArg || !callArg) {
          continue; // LCOV_EXCL_LINE
        }
        if (isOutputLikeArgumentDirection(formalArg->direction)) {
          if (const auto* actualLhs = stripConnectionLValueArgConversions(*callArg, true)) {
            collectExpressionRootValueSymbols(*actualLhs, callSymbols);
          }
        } else {
          collectExpressionRootValueSymbols(*callArg, callSymbols);
        }
      }

      for (size_t i = 0; i < formalArgs.size(); ++i) {
        const auto* formalArg = formalArgs[i];
        const auto* callArg = callArgs[i];
        if (!formalArg || !callArg ||
            !isOutputLikeArgumentDirection(formalArg->direction)) {
          continue;
        }
        const auto* actualLhs = stripConnectionLValueArgConversions(*callArg, true);
        actualLhs = getTrackedAlwaysCombLHS(actualLhs);
        if (shouldIgnoreTrackedLHS(actualLhs, ignoredSymbols)) {
          continue; // LCOV_EXCL_LINE
        }
        const slang::ast::ValueSymbol* lhsSymbol = nullptr;
        if (actualLhs && tryGetRootValueSymbolReference(*actualLhs, lhsSymbol)) {
          auto& deps = dependencyMap[lhsSymbol];
          deps.insert(callSymbols.begin(), callSymbols.end());
        }
      }
      return;
    }
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    return; // LCOV_EXCL_LINE: non-assignment statements are filtered before dependency collection.
  }
  // Save the raw LHS before stripping to root so we can collect index
  // symbols from selections like arr[idx].
  const Expression* rawLhsExpr = lhsExpr;
  if (lhsExpr && stripConversions(*lhsExpr)->kind == slang::ast::ExpressionKind::Streaming) {
    std::vector<const Expression*> leaves;
    if (collectStreamingLHSLeaves(*lhsExpr, leaves)) {
      for (const auto* leaf : leaves) {
        const slang::ast::ValueSymbol* symbol = nullptr;
        const auto* root = getTrackedAlwaysCombLHS(leaf);
        if (!shouldIgnoreTrackedLHS(root, ignoredSymbols) &&
            tryGetRootValueSymbolReference(*root, symbol)) {
          auto& deps = dependencyMap[symbol];
          deps.insert(conditionSymbols.begin(), conditionSymbols.end());
          collectExpressionRootValueSymbols(*action.rhs, deps);
        }
      }
    }
    return;
  }
  if (isConcatenationExpression(lhsExpr)) {
    std::vector<const Expression*> leaves;
    appendFlattenedConcatenationLHSExpressions(*lhsExpr, leaves);
    for (const auto* leaf : leaves) {
      const auto* root = getTrackedAlwaysCombLHS(leaf);
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (!shouldIgnoreTrackedLHS(root, ignoredSymbols) &&
          tryGetRootValueSymbolReference(*root, symbol)) {
        auto& deps = dependencyMap[symbol];
        deps.insert(conditionSymbols.begin(), conditionSymbols.end());
        if (action.rhs) collectExpressionRootValueSymbols(*action.rhs, deps);
        // A simple concatenated assignment reads its selectors, not the
        // previous values of all its destinations. Compound assignments
        // do read the complete concatenation (including inter-leaf carry).
        if (action.stepDelta != 0 || action.compoundOp) {
          collectExpressionRootValueSymbols(*lhsExpr, deps);
        }
        for (const auto* destination : leaves) {
          collectProceduralLHSIndexSymbols(*destination, deps);
        }
      }
    }
    return;
  }
  lhsExpr = getTrackedAlwaysCombLHS(lhsExpr);
  if (shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
    return;
  }
  const slang::ast::ValueSymbol* lhsSymbol = nullptr;
  if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, lhsSymbol)) {
    return;
  }

  auto& deps = dependencyMap[lhsSymbol];
  deps.insert(conditionSymbols.begin(), conditionSymbols.end());
  if (action.rhs) {
    collectExpressionRootValueSymbols(*action.rhs, deps);
  }
  if (action.stepDelta != 0 || action.compoundOp) {
    deps.insert(lhsSymbol);
  }
  // Collect symbols used as index expressions in the LHS selection chain
  // (e.g. for arr[idx_base+(i>>shift)]=v, add idx_base and shift).
  // Without this, those locals wouldn't be in replaySymbols for arr's
  // tracking pass and could not be evaluated as constants.
  {
    const auto* walking =
      rawLhsExpr ? stripConversions(*rawLhsExpr) : nullptr;
    const auto* root =
      lhsExpr ? stripConversions(*lhsExpr) : nullptr;
    while (walking && walking != root) {
      if (walking->kind == slang::ast::ExpressionKind::ElementSelect) {
        const auto& elemSel =
          walking->as<slang::ast::ElementSelectExpression>();
        collectExpressionRootValueSymbols(elemSel.selector(), deps);
        walking = stripConversions(elemSel.value());
      } else if (walking->kind == slang::ast::ExpressionKind::RangeSelect) {
        const auto& rangeSel =
          walking->as<slang::ast::RangeSelectExpression>();
        collectExpressionRootValueSymbols(rangeSel.left(), deps);
        collectExpressionRootValueSymbols(rangeSel.right(), deps);
        walking = stripConversions(rangeSel.value());
      } else if (walking->kind ==
                 slang::ast::ExpressionKind::MemberAccess) {
        walking = stripConversions(
          walking->as<slang::ast::MemberAccessExpression>().value());
      } else {
        break;
      }
    }
  }
}

std::unordered_set<const slang::ast::ValueSymbol*> SNLSVConstructorImpl::getProceduralReplayRelevantSymbols(
  const slang::ast::ValueSymbol& trackedSymbol,
  const ProceduralReplayDependencyMap& dependencyMap) const {
  std::unordered_set<const slang::ast::ValueSymbol*> relevantSymbols {&trackedSymbol};
  std::vector<const slang::ast::ValueSymbol*> pending {&trackedSymbol};
  while (!pending.empty()) {
    const auto* symbol = pending.back();
    pending.pop_back();
    auto found = dependencyMap.find(symbol);
    if (found == dependencyMap.end()) {
      continue;
    }
    for (const auto* dependency : found->second) {
      if (!dependency || relevantSymbols.contains(dependency)) {
        continue;
      }
      relevantSymbols.insert(dependency);
      pending.push_back(dependency);
    }
  }
  return relevantSymbols;
}

const SNLSVConstructorImpl::CombinationalSubtreeSummary& SNLSVConstructorImpl::getOrComputeCombinationalSubtreeSummary(
  const Statement& stmt,
  CombinationalSubtreeSummaryCache& cache,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    current = &stmt; // LCOV_EXCL_LINE
  } // LCOV_EXCL_LINE

  auto [it, inserted] = cache.try_emplace(current);
  auto& summary = it->second;
  if (!inserted && summary.computed) {
    return summary;
  }

  summary = {};
  summary.computed = true;

  auto mergeSummary = [&](const CombinationalSubtreeSummary& child) {
    summary.mayBreak = summary.mayBreak || child.mayBreak;
    summary.hasUnknownEffects = summary.hasUnknownEffects || child.hasUnknownEffects;
    summary.affectedSymbols.insert(child.affectedSymbols.begin(), child.affectedSymbols.end());
    summary.nonWholeWrites.insert(child.nonWholeWrites.begin(), child.nonWholeWrites.end());
  };

  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty) {
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& declStmt = current->as<slang::ast::VariableDeclStatement>();
    if (!declStmt.symbol.getInitializer() && !initializesAutomaticFunctionArray(declStmt.symbol)) {
      return summary;
    }
    if (!ignoredSymbols || !ignoredSymbols->contains(&declStmt.symbol)) {
      summary.affectedSymbols.insert(&declStmt.symbol);
    }
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      mergeSummary(getOrComputeCombinationalSubtreeSummary(*item, cache, ignoredSymbols));
    }
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::ForeachLoop || isLoopWithoutIndex(*current)) {
    mergeSummary(getOrComputeCombinationalSubtreeSummary(
      getStaticLoopBody(*current), cache, ignoredSymbols));
    summary.mayBreak = false;
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::ForLoop) {
    const auto& forStmt = current->as<slang::ast::ForLoopStatement>();
    const Symbol* loopSymbol = nullptr;
    int64_t loopValue = 0;
    std::string loopFailureReason;
    if (extractForLoopControl(forStmt, loopSymbol, loopValue, loopFailureReason) &&
        loopSymbol &&
        loopSymbol->kind == SymbolKind::Variable) {
      const auto& valueSymbol = loopSymbol->as<slang::ast::ValueSymbol>();
      if (!ignoredSymbols || !ignoredSymbols->contains(&valueSymbol)) {
        summary.affectedSymbols.insert(&valueSymbol);
      }
    }
    mergeSummary(
      getOrComputeCombinationalSubtreeSummary(forStmt.body, cache, ignoredSymbols));
    summary.mayBreak = false;
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    mergeSummary(
      getOrComputeCombinationalSubtreeSummary(
        conditional.ifTrue,
        cache,
        ignoredSymbols));
    if (conditional.ifFalse) {
      mergeSummary(
        getOrComputeCombinationalSubtreeSummary(
          *conditional.ifFalse,
          cache,
          ignoredSymbols));
    }
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    for (const auto& item : caseStmt.items) {
      mergeSummary(
        getOrComputeCombinationalSubtreeSummary(
          *item.stmt,
          cache,
          ignoredSymbols));
    }
    if (caseStmt.defaultCase) {
      mergeSummary(
        getOrComputeCombinationalSubtreeSummary(
          *caseStmt.defaultCase,
          cache,
          ignoredSymbols));
    }
    return summary;
  }

  if (current->kind == slang::ast::StatementKind::Break ||
      current->kind == slang::ast::StatementKind::Continue) {
    summary.mayBreak = true;
    return summary;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (extractAssignment(*current, lhsExpr, action)) {
    const auto* assignedLhs = lhsExpr;
    lhsExpr = getTrackedAlwaysCombLHS(lhsExpr);
    if (!shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (lhsExpr && tryGetRootValueSymbolReference(*lhsExpr, symbol)) {
        summary.affectedSymbols.insert(symbol);
        const slang::ast::ValueSymbol* wholeSymbol = nullptr;
        if (!tryGetValueSymbolReference(*assignedLhs, wholeSymbol))
          summary.nonWholeWrites.insert(symbol);
      } else {
        summary.hasUnknownEffects = true; // LCOV_EXCL_LINE
      }
    }
    return summary;
  }

  {
    const slang::ast::SubroutineSymbol* subroutine = nullptr;
    const auto* callExpr = getOutputFunctionCallExpression(*current, subroutine);
    if (callExpr && subroutine) {
      // A call with external writes must reach lowering validation even
      // when none of its explicit copy-outs affect this tracked result.
      std::string failureReason;
      if (!hasOnlyLocalSubroutineWrites(*subroutine, failureReason)) {
        summary.hasUnknownEffects = true;
        return summary;
      }
      auto formalArgs = subroutine->getArguments();
      auto callArgs = callExpr->arguments();
      if (formalArgs.size() != callArgs.size()) {
        summary.hasUnknownEffects = true; // LCOV_EXCL_LINE
        return summary; // LCOV_EXCL_LINE
      }
      for (size_t i = 0; i < formalArgs.size(); ++i) {
        const auto* formalArg = formalArgs[i];
        const auto* callArg = callArgs[i];
        if (!formalArg || !callArg ||
            !isOutputLikeArgumentDirection(formalArg->direction)) {
          continue;
        }
        const auto* actualLhs = stripConnectionLValueArgConversions(*callArg, true);
        actualLhs = getTrackedAlwaysCombLHS(actualLhs);
        if (shouldIgnoreTrackedLHS(actualLhs, ignoredSymbols)) {
          continue; // LCOV_EXCL_LINE
        }
        const slang::ast::ValueSymbol* symbol = nullptr;
        if (actualLhs && tryGetRootValueSymbolReference(*actualLhs, symbol)) {
          summary.affectedSymbols.insert(symbol);
          summary.nonWholeWrites.insert(symbol);
        } else {
          summary.hasUnknownEffects = true; // LCOV_EXCL_LINE
        }
      }
      return summary;
    }
  }

  summary.hasUnknownEffects = true; // LCOV_EXCL_LINE
  return summary;
}

const slang::ast::TimedStatement* SNLSVConstructorImpl::findTimedStatement(const Statement& stmt) {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return nullptr; // LCOV_EXCL_LINE
  }
  if (current->kind == slang::ast::StatementKind::Timed) {
    return resolveEventControl(current->as<slang::ast::TimedStatement>());
  }
  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    const slang::ast::TimedStatement* timedStatement = nullptr;
    const Statement* unsupportedStatement = nullptr;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      const Statement* unwrapped = unwrapStatement(*item);
      if (!unwrapped) {
        continue; // LCOV_EXCL_LINE
      }
      if (unwrapped->kind == slang::ast::StatementKind::Timed) {
        if (timedStatement) {
          unsupportedStatement = unwrapped;
          break;
        }
        timedStatement = &unwrapped->as<slang::ast::TimedStatement>();
        continue;
      }
      if (isIgnorableSequentialTimingStatement(*unwrapped)) {
        continue;
      }
      unsupportedStatement = unwrapped;
      break;
    }
    if (!unsupportedStatement) {
      return timedStatement ? resolveEventControl(*timedStatement) : nullptr;
    }
    std::ostringstream reason;
    reason << "Unsupported statement list while extracting sequential timing control"
           << " (size=" << list.size();
    if (!list.empty() && list[0]) {
      reason << ", first kind=" << list[0]->kind;
    }
    reason << ", unsupported kind=" << unsupportedStatement->kind;
    reason << ")";
    reportUnsupportedError(
      reason.str(),
      getSourceRange(*current));
    return nullptr;
  }
  if (isIgnorableSequentialTimingStatement(*current)) {
    return nullptr;
  }
  std::ostringstream reason;
  reason << "Unsupported statement while extracting sequential timing control"
         << " (kind=" << current->kind
         << ", expected timed '@(...)' statement)";
  reportUnsupportedError(
    reason.str(),
    getSourceRange(*current));
  return nullptr;
}

const Statement* SNLSVConstructorImpl::runUnderControl(
  const Statement& stmt, const Expression& control, bool level) {
  using slang::ast::StatementKind;
  auto& nodes = resolvedEventControlNodes_;
  switch (stmt.kind) {
    case StatementKind::Block:
      return runUnderControl(stmt.as<slang::ast::BlockStatement>().body, control, level);
    case StatementKind::List: {
      std::vector<const Statement*> list;
      for (const auto* item : stmt.as<slang::ast::StatementList>().list)
        list.push_back(runUnderControl(*item, control, level));
      return nodes.emplace<slang::ast::StatementList>(
        nodes.copyFrom(std::span<const Statement* const>(list)), stmt.sourceRange);
    }
    case StatementKind::Conditional: {
      const auto& own = stmt.as<slang::ast::ConditionalStatement>();
      const auto active = own.conditions.size() == 1 && !own.conditions.front().pattern
        ? getControlConditionActiveLevel(*own.conditions.front().expr, control) : std::nullopt;
      if (!active) return &stmt;
      if (*active == level) return runUnderControl(own.ifTrue, control, level);
      if (own.ifFalse) return runUnderControl(*own.ifFalse, control, level);
      return nodes.emplace<slang::ast::EmptyStatement>(stmt.sourceRange);
    }
    case StatementKind::ExpressionStatement: {
      const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
      if (expr.kind != slang::ast::ExpressionKind::Assignment) return &stmt;
      const auto& own = expr.as<slang::ast::AssignmentExpression>();
      const auto* choice = stripConversions(own.right());
      if (!choice || choice->kind != slang::ast::ExpressionKind::ConditionalOp) return &stmt;
      const auto& chosen = choice->as<slang::ast::ConditionalExpression>();
      const auto active = chosen.conditions.size() == 1 && !chosen.conditions.front().pattern
        ? getControlConditionActiveLevel(*chosen.conditions.front().expr, control) : std::nullopt;
      if (!active) return &stmt;
      // The conversions around the choice hold for the operand it picks.
      std::vector<const slang::ast::ConversionExpression*> around;
      const Expression* outer = &own.right();
      while (outer != choice && outer->kind == slang::ast::ExpressionKind::Conversion) {
        around.push_back(&outer->as<slang::ast::ConversionExpression>());
        outer = &around.back()->operand();
      }
      if (outer != choice) return &stmt; // LCOV_EXCL_LINE
      // The value of the choice is one of its operands (11.4.11).
      auto* value = const_cast<Expression*>(*active == level ? &chosen.left() : &chosen.right());
      for (auto it = around.rbegin(); it != around.rend(); ++it)
        value = nodes.emplace<slang::ast::ConversionExpression>(
          *(*it)->type, (*it)->conversionKind, *value, (*it)->sourceRange);
      const auto* assignment = nodes.emplace<slang::ast::AssignmentExpression>(
        own.op, own.isNonBlocking(), *own.type, const_cast<Expression&>(own.left()), *value,
        own.timingControl, own.sourceRange);
      auto* built = nodes.emplace<slang::ast::ExpressionStatement>(*assignment, stmt.sourceRange);
      built->syntax = stmt.syntax;
      return built;
    }
    default:
      return &stmt;
  }
}

const Statement* SNLSVConstructorImpl::runWithConditionalEvent(
  std::span<const TimingControl* const> events,
  const slang::ast::SignalEventControl& conditional, const Statement& stmt) {
  const auto isEdge = [](const slang::ast::SignalEventControl& event) {
    return event.edge == slang::ast::EdgeKind::PosEdge ||
      event.edge == slang::ast::EdgeKind::NegEdge;
  };
  if (events.size() != 2) return nullptr;
  const auto* other = events[0] == &conditional ? events[1] : events[0];
  if (!other || other->kind != slang::ast::TimingControlKind::SignalEvent) return nullptr;
  const auto& control = other->as<slang::ast::SignalEventControl>();
  if (control.iffCondition || !isEdge(control) || !isEdge(conditional) ||
      control.expr.type->getBitWidth() != 1 || sameLhs(&control.expr, &conditional.expr)) {
    return nullptr;
  }
  const bool level = control.edge == slang::ast::EdgeKind::PosEdge;
  // The control is taken to become active with an edge that the block sees.
  // A level that a wire or a port brings at the start comes with one, from x
  // (IEEE 1800-2017, 9.4.2). An initial value of the control itself does not:
  // it is in place before the block waits for its first event, or can be
  // (10.5 and 4.7).
  bool initial = false;
  control.expr.visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      initial = initial || (value.symbol.kind == SymbolKind::Variable &&
        (value.symbol.getInitializer() || (!level && !value.symbol.getType().isFourState()) ||
         isAssignedIn(value.symbol, slang::ast::ProceduralBlockKind::Initial)));
    }));
  if (initial) {
    reportUnsupportedError(
      "Unsupported event list: an event with `iff` beside an asynchronous control that has an "
      "initial value", getSourceRange(control));
    return &stmt;
  }
  const auto* whileActive = runUnderControl(stmt, control.expr, level);

  // The statement runs at the edge of the control whatever the condition is,
  // and at an edge of the clock under the condition only (9.4.2.3). What it
  // assigns while the control is active does not depend on when it runs when
  // it is made of constants: an edge of the clock that the condition skips
  // then finds these values in place, and a variable keeps its value until the
  // next assignment (10.2).
  bool constant = true;
  std::unordered_set<const Symbol*> loopVariables;
  auto reads = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      constant = constant && (value.symbol.kind == SymbolKind::Parameter ||
        value.symbol.kind == SymbolKind::EnumValue || loopVariables.contains(&value.symbol));
    },
    [&](auto&, const slang::ast::CallExpression&) { constant = false; });
  const std::function<void(const Expression&)> target = [&](const Expression& expr) {
    using slang::ast::ExpressionKind;
    switch (expr.kind) {
      case ExpressionKind::NamedValue:
      case ExpressionKind::HierarchicalValue:
        return;
      case ExpressionKind::ElementSelect:
        target(expr.as<slang::ast::ElementSelectExpression>().value());
        expr.as<slang::ast::ElementSelectExpression>().selector().visit(reads);
        return;
      case ExpressionKind::RangeSelect:
        target(expr.as<slang::ast::RangeSelectExpression>().value());
        expr.as<slang::ast::RangeSelectExpression>().left().visit(reads);
        expr.as<slang::ast::RangeSelectExpression>().right().visit(reads);
        return;
      case ExpressionKind::MemberAccess:
        return target(expr.as<slang::ast::MemberAccessExpression>().value());
      case ExpressionKind::Concatenation:
        for (const auto* part : expr.as<slang::ast::ConcatenationExpression>().operands())
          target(*part);
        return;
      default:
        constant = false;
    }
  };
  whileActive->visit(slang::ast::makeVisitor(
    // An assertion and a message assign nothing.
    [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
    [](auto&, const slang::ast::ImmediateAssertionStatement&) {},
    [&](auto&, const slang::ast::ExpressionStatement& statement) {
      const auto& expr = statement.expr;
      if (expr.kind == slang::ast::ExpressionKind::Assignment) {
        const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
        constant = constant && !assignment.isCompound();
        target(assignment.left());
        assignment.right().visit(reads);
      } else {
        constant = constant && expr.kind == slang::ast::ExpressionKind::Call &&
          expr.as<slang::ast::CallExpression>().isSystemCall();
      }
    },
    [&](auto& self, const slang::ast::ForLoopStatement& loop) {
      for (const auto* variable : loop.loopVars) loopVariables.insert(variable);
      if (loop.stopExpr) loop.stopExpr->visit(reads);
      loop.body.visit(self);
    },
    [&](auto& self, const slang::ast::ConditionalStatement& choice) {
      for (const auto& condition : choice.conditions) condition.expr->visit(reads);
      choice.ifTrue.visit(self);
      if (choice.ifFalse) choice.ifFalse->visit(self);
    },
    [&](auto&, const slang::ast::VariableDeclStatement& declaration) {
      if (const auto* value = declaration.symbol.getInitializer()) value->visit(reads);
    },
    [&](auto&, const slang::ast::CaseStatement&) { constant = false; },
    [&](auto&, const slang::ast::WhileLoopStatement&) { constant = false; },
    [&](auto&, const slang::ast::DoWhileLoopStatement&) { constant = false; },
    [&](auto&, const slang::ast::ForeverLoopStatement&) { constant = false; },
    [&](auto&, const slang::ast::RepeatLoopStatement&) { constant = false; },
    [&](auto& self, const slang::ast::ForeachLoopStatement& loop) {
      for (const auto& dimension : loop.loopDims) {
        if (dimension.loopVar) loopVariables.insert(dimension.loopVar);
      }
      loop.body.visit(self);
    }));
  if (!constant) return nullptr;

  auto& nodes = resolvedEventControlNodes_;
  const auto choose = [&](const Expression& condition, const Statement& ifTrue,
                          const Statement* ifFalse) {
    const auto* conditions = nodes.emplace<slang::ast::ConditionalStatement::Condition>(
      slang::ast::ConditionalStatement::Condition{&condition});
    return nodes.emplace<slang::ast::ConditionalStatement>(
      std::span<const slang::ast::ConditionalStatement::Condition>(conditions, 1),
      slang::ast::UniquePriorityCheck::None, ifTrue, ifFalse, stmt.sourceRange);
  };
  const Expression* active = &control.expr;
  if (!level)
    active = nodes.emplace<slang::ast::UnaryExpression>(
      slang::ast::UnaryOperator::LogicalNot, *control.expr.type,
      const_cast<Expression&>(control.expr), control.expr.sourceRange, control.expr.sourceRange);
  return choose(*active, *whileActive,
    choose(*conditional.iffCondition, *runUnderControl(stmt, control.expr, !level), nullptr));
}

void SNLSVConstructorImpl::noteInferredDisable(
  const slang::ast::CheckerInstanceBodySymbol& body) const {
  if (!inferredDisableNoted_.insert(&body).second) return;
  body.visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::CallExpression& call) {
      if (call.isSystemCall() && call.getSubroutineName() == "$inferred_disable") {
        const auto* declared = &std::get<1>(call.subroutine).scope->asSymbol();
        if (declared == &body || declared == &body.checker)
          inferredDisableReaders_.emplace(&call, &body);
      }
      self.visitDefault(call);
    }));
}

const slang::ast::SignalEventControl* SNLSVConstructorImpl::getInferredClockingEvent(
  const slang::ast::SignalEventControl& event, const slang::ast::Scope* from) const {
  if (event.edge != slang::ast::EdgeKind::None || event.iffCondition ||
      event.expr.kind != slang::ast::ExpressionKind::Call)
    return nullptr;
  const auto& call = event.expr.as<slang::ast::CallExpression>();
  if (call.isSystemCall() && call.getSubroutineName() == "$global_clock") {
    // The event of the global clocking declaration nearest to the scope,
    // going up through the instances (IEEE 1800-2017, 14.14).
    // One declared in a module above is left out: its signals are not in
    // this module.
    for (const auto* scope = from; scope; scope = scope->asSymbol().getHierarchicalParent()) {
      for (const auto& block : scope->membersOfType<slang::ast::ClockingBlockSymbol>())
        if (block.isGlobal)
          return block.getEvent().kind == slang::ast::TimingControlKind::SignalEvent
            ? &block.getEvent().as<slang::ast::SignalEventControl>() : nullptr;
      if (scope->asSymbol().kind == SymbolKind::InstanceBody) break;
    }
    return nullptr;
  }
  if (!call.isSystemCall() || call.getSubroutineName() != "$inferred_clock") return nullptr;
  // The instance of the checker whose declaration has the call.
  const auto* declared = &std::get<1>(call.subroutine).scope->asSymbol();
  const slang::ast::CheckerInstanceBodySymbol* checker = nullptr;
  for (const auto* scope = from; scope && !checker;
       scope = scope->asSymbol().getHierarchicalParent()) {
    if (scope->asSymbol().kind != SymbolKind::CheckerInstanceBody) continue;
    const auto& body = scope->asSymbol().as<slang::ast::CheckerInstanceBodySymbol>();
    if (&scope->asSymbol() == declared || &body.checker == declared) checker = &body;
  }
  if (!checker || !checker->parentInstance) return nullptr;
  const auto* outside = checker->parentInstance->getParentScope();
  const TimingControl* found = nullptr;
  if (checker->isProcedural) {
    for (const auto* around = outside; around && !found;
         around = around->asSymbol().getParentScope()) {
      for (const auto& block : around->membersOfType<slang::ast::ProceduralBlockSymbol>()) {
        bool holds = false;
        block.getBody().visit(slang::ast::makeVisitor(
          [&](auto& self, const slang::ast::ProceduralCheckerStatement& statement) {
            for (const auto* held : statement.instances)
              holds = holds || held == checker->parentInstance;
            self.visitDefault(statement);
          }));
        if (!holds) continue;
        if (block.getBody().kind == slang::ast::StatementKind::Timed)
          found = &block.getBody().as<slang::ast::TimedStatement>().timing;
        break;
      }
      if (around->asSymbol().kind == SymbolKind::InstanceBody ||
          around->asSymbol().kind == SymbolKind::CheckerInstanceBody)
        break;
    }
  } else if (outside) {
    if (const auto* clocking = compilation_->getDefaultClocking(*outside);
        clocking && clocking->kind == SymbolKind::ClockingBlock)
      found = &clocking->as<slang::ast::ClockingBlockSymbol>().getEvent();
  }
  if (!found || found->kind != slang::ast::TimingControlKind::SignalEvent) return nullptr;
  const auto& inferred = found->as<slang::ast::SignalEventControl>();
  // The event found can be the inferred one of a checker around.
  if (inferred.expr.kind == slang::ast::ExpressionKind::Call &&
      inferred.expr.as<slang::ast::CallExpression>().getSubroutineName() == "$inferred_clock")
    return getInferredClockingEvent(inferred, outside);
  return &inferred;
}

const slang::ast::TimedStatement* SNLSVConstructorImpl::resolveEventControl(
  const slang::ast::TimedStatement& timed) {
  const auto [resolved, isNew] = resolvedEventControls_.emplace(&timed, &timed);
  if (!isNew) {
    return resolved->second;
  }
  // IEEE 1800-2017, 14.10: the name of a clocking block is its clocking event.
  // orderClockingBlocks() gives the registers of the block the values after
  // that event (14.13).
  const slang::ast::ClockingBlockSymbol* waited = nullptr;
  auto& nodes = resolvedEventControlNodes_;
  const auto& timing = timed.timing;
  if (losesCondition(timing)) {
    reportUnsupportedError(
      "Unsupported event control: an `iff` beside an argument that stands for a whole event",
      getSourceRange(timing));
    return resolved->second;
  }
  if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
    const auto* event = &timing.as<slang::ast::SignalEventControl>();
    if (event->edge == slang::ast::EdgeKind::None &&
        event->expr.kind == slang::ast::ExpressionKind::Call) {
      // The block of the statement tells the instance of the checker.
      const slang::ast::Scope* from = nullptr;
      for (const auto& [block, body] : blockBodies_) {
        bool holds = false;
        body->visit(slang::ast::makeVisitor(
          [&](auto& self, const slang::ast::TimedStatement& other) {
            holds = holds || &other == &timed;
            self.visitDefault(other);
          }));
        if (!holds) continue;
        from = block->getParentScope();
        break;
      }
      if (const auto* inferred = getInferredClockingEvent(*event, from)) event = inferred;
      // `$global_clock iff c` is the global clocking event under the
      // condition `c` (IEEE 1800-2017, 14.14 and 9.4.2.3).
      else if (event->iffCondition &&
               event->expr.as<slang::ast::CallExpression>().getSubroutineName() ==
                 "$global_clock") {
        const auto* plain = nodes.emplace<slang::ast::SignalEventControl>(
          event->edge, event->expr, nullptr, event->sourceRange);
        if (const auto* global = getInferredClockingEvent(*plain, from);
            global && !global->iffCondition)
          event = nodes.emplace<slang::ast::SignalEventControl>(
            global->edge, global->expr, event->iffCondition, event->sourceRange);
      }
    }
    if (const auto* clocking = getWaitedClockingBlock(*event)) {
      const auto edge = getClockingEdge(*clocking);
      if (!edge) {
        reportUnsupportedError(
          "Unsupported event control: the name of a clocking block that is not on one edge of "
          "a signal", getSourceRange(*event));
        return resolved->second;
      }
      waited = clocking;
      event = nodes.emplace<slang::ast::SignalEventControl>(
        edge->edge, *edge->clock, event->iffCondition, event->sourceRange);
    }
    const Statement* body = &timed.stmt;
    if (event->iffCondition && (event->edge == slang::ast::EdgeKind::PosEdge ||
                                event->edge == slang::ast::EdgeKind::NegEdge)) {
      // IEEE 1800-2017, 9.4.2.3: the event counts only when the condition is
      // true, so the statement runs under it like under an `if`, and what it
      // assigns keeps its value at the other edges.
      const auto* condition = nodes.emplace<slang::ast::ConditionalStatement::Condition>(
        slang::ast::ConditionalStatement::Condition{event->iffCondition});
      body = nodes.emplace<slang::ast::ConditionalStatement>(
        std::span<const slang::ast::ConditionalStatement::Condition>(condition, 1),
        slang::ast::UniquePriorityCheck::None,
        timed.stmt,
        nullptr,
        timed.stmt.sourceRange);
    }
    if (body != &timed.stmt || waited || event != &timing)
      resolved->second = nodes.emplace<slang::ast::TimedStatement>(
        *event, *body, timed.sourceRange);
  } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
    const auto& events = timing.as<slang::ast::EventListControl>().events;
    const slang::ast::SignalEventControl* conditional = nullptr;
    for (const auto* item : events) {
      if (!item || item->kind != slang::ast::TimingControlKind::SignalEvent) {
        continue; // LCOV_EXCL_LINE
      }
      const auto& event = item->as<slang::ast::SignalEventControl>();
      // The block would run after the registers of the clocking event have
      // changed (14.13) and, at the other events, before or with them: at one
      // edge it can run twice (9.4.2.1), or find either value. No register
      // does that: such a list is left out.
      if (getWaitedClockingBlock(event)) {
        reportUnsupportedError(
          "Unsupported event list: the name of a clocking block beside another event",
          getSourceRange(event));
        return resolved->second;
      }
      if (event.iffCondition) conditional = &event;
    }
    if (conditional) {
      const auto* body = runWithConditionalEvent(events, *conditional, timed.stmt);
      if (body) {
        resolved->second = nodes.emplace<slang::ast::TimedStatement>(
          timing, *body, timed.sourceRange);
      } else {
        reportUnsupportedError(
          "Unsupported event list: an event with `iff` beside other events than one "
          "asynchronous control for which the block assigns constants only",
          getSourceRange(*conditional));
      }
    }
  }
  if (waited) waitedClockingBlocks_[resolved->second] = waited;
  return resolved->second;
}

bool SNLSVConstructorImpl::extractAssignment(const Statement& stmt, const Expression*& lhs, AssignAction& action) const {
  auto current = unwrapStatement(stmt);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }
  if (current->kind != slang::ast::StatementKind::ExpressionStatement) {
    return false;
  }
  const auto& expr = current->as<slang::ast::ExpressionStatement>().expr;
  if (expr.kind == slang::ast::ExpressionKind::Assignment) {
    const auto& assign = expr.as<slang::ast::AssignmentExpression>();
    lhs = &assign.left();
    action.lhs = lhs;
    action.rhs = &assign.right();
    action.loopConstants = activeForLoopConstants_;
    action.loopNameConstants = activeForLoopNameConstants_;
    for (const auto& [symbol, value] : activeForLoopConstants_) {
      if (symbol) {
        action.loopNameConstants.emplace_back(std::string(symbol->name), value);
      }
    }
    action.stepDelta = 0;
    action.compoundOp = assign.op;
    action.scheduling = assign.isBlocking()
      ? ProceduralAssignmentScheduling::Blocking
      : assign.isNonBlocking()
        ? ProceduralAssignmentScheduling::NonBlocking
        : ProceduralAssignmentScheduling::Unknown;
    return true;
  }
  if (expr.kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unary = expr.as<slang::ast::UnaryExpression>();
    if (unary.op == slang::ast::UnaryOperator::Postincrement ||
        unary.op == slang::ast::UnaryOperator::Preincrement ||
        unary.op == slang::ast::UnaryOperator::Postdecrement ||
        unary.op == slang::ast::UnaryOperator::Predecrement) {
      lhs = &unary.operand();
      action.lhs = lhs;
      action.rhs = &unary.operand();
      action.loopConstants = activeForLoopConstants_;
      action.loopNameConstants = activeForLoopNameConstants_;
      for (const auto& [symbol, value] : activeForLoopConstants_) {
        if (symbol) {
          action.loopNameConstants.emplace_back(std::string(symbol->name), value);
        }
      }
      action.stepDelta =
        (unary.op == slang::ast::UnaryOperator::Postdecrement ||
         unary.op == slang::ast::UnaryOperator::Predecrement)
        ? static_cast<int8_t>(-1)
        : static_cast<int8_t>(1);
      action.compoundOp = std::nullopt;
      action.scheduling = ProceduralAssignmentScheduling::Blocking;
      return true;
    }
  }
  return false;
}

size_t SNLSVConstructorImpl::getUninferredMemoryWarningBitThreshold() const {
  const char* envValue = std::getenv("NAJA_SV_UNINFERRED_MEMORY_WARNING_BITS");
  if (!envValue || !*envValue || envValue[0] == '-') {
    return DefaultUninferredMemoryWarningBitThreshold;
  }
  char* end = nullptr;
  const auto parsed = std::strtoull(envValue, &end, 10);
  if (end == envValue || (end && *end != '\0')) {
    return DefaultUninferredMemoryWarningBitThreshold;
  }
  const auto maxSize = static_cast<unsigned long long>(std::numeric_limits<size_t>::max());
  if (parsed > maxSize) {
    return std::numeric_limits<size_t>::max();
  }
  return static_cast<size_t>(parsed);
}

bool SNLSVConstructorImpl::tryGetMemoryBitCount(
  const NLDB0::MemorySignature& signature,
  size_t& bitCount) const {
  if (signature.depth != 0 &&
      signature.width > std::numeric_limits<size_t>::max() / signature.depth) {
    bitCount = std::numeric_limits<size_t>::max();
    return false;
  }
  bitCount = signature.width * signature.depth;
  return true;
}

bool SNLSVConstructorImpl::isLoweredInferredMemorySymbol(const slang::ast::ValueSymbol& symbol) const {
  for (const auto& memory : inferredMemories_) {
    if (!memory.lowered) {
      continue;
    }
    if (memory.stateSymbol == &symbol ||
        memory.shadowSymbol == &symbol ||
        memory.commitSymbol == &symbol) {
      return true;
    }
  }
  return false;
}

void SNLSVConstructorImpl::warnLargeUninferredMemorySymbol(
  const slang::ast::ValueSymbol& symbol,
  const NLDB0::MemorySignature& signature,
  const std::string& moduleName,
  const std::optional<slang::SourceRange>& sourceRange,
  size_t threshold) {
  if (threshold == 0 || isLoweredInferredMemorySymbol(symbol)) {
    return;
  }

  size_t bitCount = 0;
  const bool exactBitCount = tryGetMemoryBitCount(signature, bitCount);
  if (exactBitCount && bitCount < threshold) {
    return;
  }
  if (!exactBitCount && bitCount < threshold) {
    return; // LCOV_EXCL_LINE
  }

  if (!warnedUninferredMemorySymbols_.insert(&symbol).second) {
    return;
  }

  std::ostringstream reason;
  reason << "Fixed unpacked array '" << std::string(symbol.name)
         << "' in module '" << moduleName
         << "' was not inferred as naja_mem; generic lowering may expand it into many "
         << "gates/flops (width=" << signature.width
         << ", depth=" << signature.depth
         << ", bits=";
  if (exactBitCount) {
    reason << bitCount;
  } else {
    reason << "overflow";
  }
  reason << ", warning_threshold_bits=" << threshold << ")";
  reportWarning("large_uninferred_memory", reason.str(), sourceRange);
}

void SNLSVConstructorImpl::warnLargeUninferredMemoryAssignments(
  const Statement& stmt,
  const std::string& moduleName,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  size_t threshold) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || threshold == 0) {
    return;
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration ||
      current->kind == slang::ast::StatementKind::Break ||
      current->kind == slang::ast::StatementKind::Continue) {
    return;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item) {
        warnLargeUninferredMemoryAssignments(
          *item,
          moduleName,
          ignoredSymbols,
          threshold);
      }
    }
    return;
  }

  if (isLoopStatement(*current)) {
    warnLargeUninferredMemoryAssignments(
      getStaticLoopBody(*current),
      moduleName,
      ignoredSymbols,
      threshold);
    return;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    warnLargeUninferredMemoryAssignments(
      condStmt.ifTrue,
      moduleName,
      ignoredSymbols,
      threshold);
    if (condStmt.ifFalse) {
      warnLargeUninferredMemoryAssignments(
        *condStmt.ifFalse,
        moduleName,
        ignoredSymbols,
        threshold);
    }
    return;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    for (const auto& item : caseStmt.items) {
      if (item.stmt) {
        warnLargeUninferredMemoryAssignments(
          *item.stmt,
          moduleName,
          ignoredSymbols,
          threshold);
      }
    }
    if (caseStmt.defaultCase) {
      warnLargeUninferredMemoryAssignments(
        *caseStmt.defaultCase,
        moduleName,
        ignoredSymbols,
        threshold);
    }
    return;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    return;
  }

  lhsExpr = getTrackedAlwaysCombLHS(lhsExpr);
  if (shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
    return;
  }

  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol)) {
    return;
  }

  NLDB0::MemorySignature signature;
  if (!getSupportedMemorySignature(assignedSymbol->getType(), signature)) {
    return;
  }

  warnLargeUninferredMemorySymbol(
    *assignedSymbol,
    signature,
    moduleName,
    getSourceRange(*lhsExpr),
    threshold);
}

bool SNLSVConstructorImpl::sameExpressionStructure(const Expression* left, const Expression* right) const {
  if (!left || !right) {
    return false; // LCOV_EXCL_LINE
  }
  const auto* leftExpr = stripConversions(*left);
  const auto* rightExpr = stripConversions(*right);
  if (!leftExpr || !rightExpr) {
    return false; // LCOV_EXCL_LINE
  }
  if (leftExpr == rightExpr) {
    return true;
  }
  if (leftExpr && rightExpr &&
      slang::ast::ValueExpressionBase::isKind(leftExpr->kind) &&
      slang::ast::ValueExpressionBase::isKind(rightExpr->kind)) {
    const auto& leftSym = leftExpr->as<slang::ast::ValueExpressionBase>().symbol;
    const auto& rightSym = rightExpr->as<slang::ast::ValueExpressionBase>().symbol;
    return &leftSym == &rightSym ||
           (leftSym.getParentScope() == rightSym.getParentScope() &&
            leftSym.name == rightSym.name);
  }
  int64_t leftConst = 0;
  int64_t rightConst = 0;
  if (getConstantInt64(*leftExpr, leftConst) &&
      getConstantInt64(*rightExpr, rightConst)) {
    return leftConst == rightConst;
  }
  if (leftExpr->kind != rightExpr->kind) {
    return false;
  }
  if (leftExpr->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& leftUnary = leftExpr->as<slang::ast::UnaryExpression>();
    const auto& rightUnary = rightExpr->as<slang::ast::UnaryExpression>();
    return leftUnary.op == rightUnary.op &&
           sameExpressionStructure(&leftUnary.operand(), &rightUnary.operand());
  }
  if (leftExpr->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& leftBinary = leftExpr->as<slang::ast::BinaryExpression>();
    const auto& rightBinary = rightExpr->as<slang::ast::BinaryExpression>();
    return leftBinary.op == rightBinary.op &&
           sameExpressionStructure(&leftBinary.left(), &rightBinary.left()) &&
           sameExpressionStructure(&leftBinary.right(), &rightBinary.right());
  }
  if (leftExpr->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& leftElement = leftExpr->as<slang::ast::ElementSelectExpression>();
    const auto& rightElement = rightExpr->as<slang::ast::ElementSelectExpression>();
    return sameExpressionStructure(&leftElement.value(), &rightElement.value()) &&
           sameExpressionStructure(&leftElement.selector(), &rightElement.selector());
  }
  // Member / range structural matching is retained for alternate AST
  // spellings; current parser-backed sameLhs() uses in the exercised
  // lowering flows do not rely on these deeper comparisons.
  // LCOV_EXCL_START
  if (leftExpr->kind == slang::ast::ExpressionKind::MemberAccess &&
      rightExpr->kind == slang::ast::ExpressionKind::MemberAccess) {
    const auto& leftMember = leftExpr->as<slang::ast::MemberAccessExpression>();
    const auto& rightMember = rightExpr->as<slang::ast::MemberAccessExpression>();
    if (&leftMember.member != &rightMember.member &&
        leftMember.member.name != rightMember.member.name) {
      return false;
    }
    return sameExpressionStructure(&leftMember.value(), &rightMember.value());
  }
  if (leftExpr->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& leftRange = leftExpr->as<slang::ast::RangeSelectExpression>();
    const auto& rightRange = rightExpr->as<slang::ast::RangeSelectExpression>();
    return leftRange.getSelectionKind() == rightRange.getSelectionKind() &&
           sameExpressionStructure(&leftRange.value(), &rightRange.value()) &&
           sameExpressionStructure(&leftRange.left(), &rightRange.left()) &&
           sameExpressionStructure(&leftRange.right(), &rightRange.right());
  }
  // LCOV_EXCL_STOP
  // Current parser-backed sameLhs() users in the exercised lowering flows
  // compare named values, constant-foldable indices, and simple
  // element/range/member selections. Retain the deeper concatenation /
  // conditional structural matching only as a fallback for alternate AST
  // spellings.
  // LCOV_EXCL_START
  if (leftExpr->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& leftConcat = leftExpr->as<slang::ast::ConcatenationExpression>();
    const auto& rightConcat = rightExpr->as<slang::ast::ConcatenationExpression>();
    auto leftOperands = leftConcat.operands();
    auto rightOperands = rightConcat.operands();
    if (leftOperands.size() != rightOperands.size()) {
      return false;
    }
    for (size_t i = 0; i < leftOperands.size(); ++i) {
      if (!leftOperands[i] || !rightOperands[i] ||
          !sameExpressionStructure(leftOperands[i], rightOperands[i])) {
        return false;
      }
    }
    return true;
  }
  if (leftExpr->kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& leftCond = leftExpr->as<slang::ast::ConditionalExpression>();
    const auto& rightCond = rightExpr->as<slang::ast::ConditionalExpression>();
    if (leftCond.conditions.size() != rightCond.conditions.size()) {
      return false;
    }
    for (size_t i = 0; i < leftCond.conditions.size(); ++i) {
      const auto& leftCondition = leftCond.conditions[i];
      const auto& rightCondition = rightCond.conditions[i];
      if (leftCondition.pattern || rightCondition.pattern) {
        return false;
      }
      if (!leftCondition.expr || !rightCondition.expr ||
          !sameExpressionStructure(leftCondition.expr, rightCondition.expr)) {
        return false;
      }
    }
    return sameExpressionStructure(&leftCond.left(), &rightCond.left()) &&
           sameExpressionStructure(&leftCond.right(), &rightCond.right());
  }
  return false;
  // LCOV_EXCL_STOP
}

bool SNLSVConstructorImpl::sameLhs(const Expression* left, const Expression* right) const {
  return sameExpressionStructure(left, right);
}

bool SNLSVConstructorImpl::isConcatenationExpression(const Expression* expr) const {
  const auto* stripped = expr ? stripConversions(*expr) : nullptr;
  return stripped &&
         stripped->kind == slang::ast::ExpressionKind::Concatenation;
}

bool SNLSVConstructorImpl::appendFlattenedConcatenationLHSExpressions(
  const Expression& lhsExpr,
  std::vector<const Expression*>& lhsExpressions) const {
  const auto* stripped = stripConversions(lhsExpr);
  if (stripped &&
      stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& concatExpr = stripped->as<slang::ast::ConcatenationExpression>();
    auto operands = concatExpr.operands();
    for (auto it = operands.rbegin(); it != operands.rend(); ++it) {
      if (!*it) {
        return false; // LCOV_EXCL_LINE
      }
      if (!appendFlattenedConcatenationLHSExpressions(**it, lhsExpressions)) {
        return false; // LCOV_EXCL_LINE
      }
    }
    return true;
  }

  for (const auto* existing : lhsExpressions) {
    if (sameLhs(existing, &lhsExpr)) {
      return true; // LCOV_EXCL_LINE
    }
  }
  lhsExpressions.push_back(&lhsExpr);
  return true;
}

bool SNLSVConstructorImpl::collectStreamingLHSLeaves(
  const Expression& expr,
  std::vector<const Expression*>& leaves) const {
  const auto* stripped = stripConversions(expr);
  if (stripped->kind == slang::ast::ExpressionKind::Streaming) {
    const auto& stream = stripped->as<slang::ast::StreamingConcatenationExpression>();
    if (!stream.isFixedSize()) {
      return false;
    }
    for (const auto& item : stream.streams()) {
      // Dynamic and with-clause targets need selector-aware writeback.
      if (item.withExpr || !collectStreamingLHSLeaves(*item.operand, leaves)) {
        return false;
      }
    }
    return true;
  }
  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    for (const auto* operand : stripped->as<slang::ast::ConcatenationExpression>().operands()) {
      if (!collectStreamingLHSLeaves(*operand, leaves)) {
        return false;
      }
    }
    return true;
  }
  if (hasDynamicSelectionInLHS(*stripped)) {
    return false;
  }
  leaves.push_back(stripped);
  return true;
}

bool SNLSVConstructorImpl::resolveStreamingLHSBits(
  SNLDesign* design,
  const Expression& expr,
  std::vector<SNLBitNet*>& bits) {
  const auto* stripped = stripConversions(expr);
  bits.clear();
  if (stripped->kind == slang::ast::ExpressionKind::Streaming) {
    const auto& stream = stripped->as<slang::ast::StreamingConcatenationExpression>();
    if (!stream.isFixedSize()) {
      // Leaf collection rejects dynamically sized streams before bit resolution.
      // LCOV_EXCL_START
      return false;
      // LCOV_EXCL_STOP
    }
    const auto streams = stream.streams();
    for (auto it = streams.rbegin(); it != streams.rend(); ++it) {
      std::vector<SNLBitNet*> operandBits;
      if (it->withExpr || !resolveStreamingLHSBits(design, *it->operand, operandBits)) {
        return false;
      }
      bits.insert(bits.end(), operandBits.begin(), operandBits.end());
    }
    if (bits.size() != stream.getBitstreamWidth()) {
      // A fixed stream width is the sum of its validated operand widths.
      // LCOV_EXCL_START
      return false;
      // LCOV_EXCL_STOP
    }
    // Map RHS bit positions to physical destinations. Packing the LHS
    // order is the inverse of unpacking the RHS, including a short final
    // slice when the total width is not a multiple of the slice size.
    const auto slice = stream.getSliceSize();
    if (slice && slice < bits.size()) {
      std::vector<SNLBitNet*> ordered;
      size_t end = bits.size();
      while (end) {
        const size_t begin = ((end - 1) / slice) * slice;
        ordered.insert(ordered.end(), bits.begin() + begin, bits.begin() + end);
        end = begin;
      }
      bits = std::move(ordered);
    }
    return !bits.empty();
  }
  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto operands = stripped->as<slang::ast::ConcatenationExpression>().operands();
    for (auto it = operands.rbegin(); it != operands.rend(); ++it) {
      std::vector<SNLBitNet*> operandBits;
      if (!resolveStreamingLHSBits(design, **it, operandBits)) {
        return false;
      }
      bits.insert(bits.end(), operandBits.begin(), operandBits.end());
    }
    return !bits.empty();
  }
  return !containsUnpackedStruct(*stripped->type) &&
         !hasDynamicSelectionInLHS(*stripped) &&
         resolveAssignmentLHSBits(design, *stripped, bits);
}

bool SNLSVConstructorImpl::applyCombinationalStreamingAssignment(
  SNLDesign* design,
  const AssignAction& action,
  const Expression& trackedLhs,
  const std::vector<SNLBitNet*>& lhsBits,
  std::vector<SNLBitNet*>& dataBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols,
  std::string& failureReason) {
  std::vector<const Expression*> leaves;
  if (!collectStreamingLHSLeaves(*action.lhs, leaves)) {
    // Assignment collection validates streaming leaves before replay.
    // LCOV_EXCL_START
    failureReason = "unsupported dynamic or with-clause streaming assignment LHS";
    return false;
    // LCOV_EXCL_STOP
  }
  std::vector<SNLBitNet*> destinations;
  std::unordered_map<const slang::ast::ValueSymbol*, std::vector<SNLBitNet*>> roots;
  {
    const auto* savedLhs = activeProceduralReplayLHS_;
    const auto* savedBits = activeProceduralReplayBits_;
    auto* savedEnv = activeProceduralReplayEnv_;
    activeProceduralReplayLHS_ = nullptr;
    activeProceduralReplayBits_ = nullptr;
    activeProceduralReplayEnv_ = nullptr;
    const auto guard = slang::ScopeGuard([&]() {
      activeProceduralReplayLHS_ = savedLhs;
      activeProceduralReplayBits_ = savedBits;
      activeProceduralReplayEnv_ = savedEnv;
    });
    if (!resolveStreamingLHSBits(design, *action.lhs, destinations)) {
      failureReason = "unable to resolve fixed streaming assignment LHS";
      return false;
    }
    for (const auto* leaf : leaves) {
      const auto* root = getTrackedAlwaysCombLHS(leaf);
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (!tryGetRootValueSymbolReference(*root, symbol) ||
          !resolveAssignmentLHSBits(design, *root, roots[symbol])) {
        // Successfully resolved fixed leaves already have materialized storage roots.
        // LCOV_EXCL_START
        failureReason = "unable to resolve streaming assignment storage";
        return false;
        // LCOV_EXCL_STOP
      }
    }
  }
  auto width = getExpressionBitstreamWidth(*action.rhs);
  std::vector<SNLBitNet*> source;
  const auto* savedLhs = activeProceduralReplayLHS_;
  const auto* savedBits = activeProceduralReplayBits_;
  activeProceduralReplayLHS_ = &trackedLhs;
  activeProceduralReplayBits_ = &dataBits;
  const auto guard = slang::ScopeGuard([&]() {
    activeProceduralReplayLHS_ = savedLhs;
    activeProceduralReplayBits_ = savedBits;
  });
  if (!width || *width < destinations.size() ||
      !resolveExpressionBits(design, *action.rhs, *width, source) || source.size() != *width) {
    failureReason = "unable to resolve streaming assignment RHS";
    return false;
  }
  // Streaming targets consume the most significant bits of a wider RHS.
  const auto offset = source.size() - destinations.size();
  std::unordered_map<SNLBitNet*, SNLBitNet*> replacements;
  for (size_t i = 0; i < destinations.size(); ++i) {
    if (!replacements.emplace(destinations[i], source[offset + i]).second) {
      failureReason = "unsupported overlapping streaming assignment targets";
      return false;
    }
  }
  const auto update = [&](const std::vector<SNLBitNet*>& physical, std::vector<SNLBitNet*>& values) {
    for (size_t i = 0; i < physical.size(); ++i) {
      if (auto found = replacements.find(physical[i]); found != replacements.end()) {
        values[i] = found->second;
      }
    }
  };
  update(lhsBits, dataBits);
  if (activeProceduralReplayEnv_ && replaySymbols) {
    for (const auto* symbol : symbolsInDeclarationOrder(roots)) {
      const auto& physical = roots.at(symbol);
      if (!replaySymbols->contains(symbol)) {
        continue;
      }
      auto [it, inserted] = activeProceduralReplayEnv_->try_emplace(symbol);
      if (inserted) {
        it->second = makeCombinationalInitialBits(design, physical);
      }
      if (it->second.size() != physical.size()) {
        // Replay entries retain the width of their physical storage root.
        // LCOV_EXCL_START
        failureReason = "inconsistent streaming assignment replay width";
        return false;
        // LCOV_EXCL_STOP
      }
      update(physical, it->second);
    }
  }
  return true;
}

bool SNLSVConstructorImpl::isForLoopControlSymbolRef(const Expression& expr, const Symbol& symbol) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped || !slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    return false;
  }
  const auto& exprSymbol = stripped->as<slang::ast::ValueExpressionBase>().symbol;
  return sameSymbolIdentity(exprSymbol, symbol);
}

bool SNLSVConstructorImpl::isForLoopControlStepOperand(
  const Expression& expr,
  const Symbol& symbol,
  bool allowLValueReference) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }
  if (allowLValueReference &&
      stripped->kind == slang::ast::ExpressionKind::LValueReference) {
    return true;
  }
  return isForLoopControlSymbolRef(*stripped, symbol);
}

bool SNLSVConstructorImpl::isActiveForLoopVariableExpr(const Expression& expr) const {
  if (activeForLoopConstants_.empty() && activeForLoopNameConstants_.empty()) {
    return false;
  }
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }
  if (getActiveForLoopConstant(*stripped).has_value()) {
    return true;
  }
  if (getActiveForLoopConstantFromSource(*stripped).has_value()) {
    return true;
  }
  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    return isActiveForLoopVariableExpr(
      stripped->as<slang::ast::UnaryExpression>().operand());
  }
  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    return isActiveForLoopVariableExpr(binaryExpr.left()) ||
           isActiveForLoopVariableExpr(binaryExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr =
      stripped->as<slang::ast::ElementSelectExpression>();
    return isActiveForLoopVariableExpr(elementExpr.value()) ||
           isActiveForLoopVariableExpr(elementExpr.selector());
  }
  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr =
      stripped->as<slang::ast::RangeSelectExpression>();
    return isActiveForLoopVariableExpr(rangeExpr.value()) ||
           isActiveForLoopVariableExpr(rangeExpr.left()) ||
           isActiveForLoopVariableExpr(rangeExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    return isActiveForLoopVariableExpr(
      stripped->as<slang::ast::MemberAccessExpression>().value());
  }
  if (stripped->kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& conditionalExpr =
      stripped->as<slang::ast::ConditionalExpression>();
    for (const auto& condition : conditionalExpr.conditions) {
      if (condition.expr && isActiveForLoopVariableExpr(*condition.expr)) {
        return true; // LCOV_EXCL_LINE
      }
    }
    return isActiveForLoopVariableExpr(conditionalExpr.left()) ||
           isActiveForLoopVariableExpr(conditionalExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& concatExpr =
      stripped->as<slang::ast::ConcatenationExpression>();
    for (const auto* operand : concatExpr.operands()) {
      if (operand && isActiveForLoopVariableExpr(*operand)) {
        return true; // LCOV_EXCL_LINE
      }
    }
    return false;
  }
  if (stripped->kind == slang::ast::ExpressionKind::Replication) {
    const auto& replicationExpr =
      stripped->as<slang::ast::ReplicationExpression>();
    return isActiveForLoopVariableExpr(replicationExpr.count()) ||
           isActiveForLoopVariableExpr(replicationExpr.concat());
  }
  if (stripped->kind == slang::ast::ExpressionKind::Call) {
    const auto& callExpr = stripped->as<slang::ast::CallExpression>();
    for (const auto* arg : callExpr.arguments()) {
      if (arg && isActiveForLoopVariableExpr(*arg)) {
        return true; // LCOV_EXCL_LINE
      }
    }
  }
  return false;
}

bool SNLSVConstructorImpl::replaySymbolHasConstantBits(const slang::ast::ValueSymbol& symbol) const {
  if (!activeProceduralReplayEnv_) {
    return false;
  }
  auto found = activeProceduralReplayEnv_->find(&symbol);
  if (found == activeProceduralReplayEnv_->end() || found->second.empty()) {
    return false;
  }
  for (const auto* bit : found->second) {
    if (!bit || (!bit->isConstant0() && !bit->isConstant1())) {
      return false;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::expressionReferencesRuntimeValueSymbol(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }
  if (slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& symbol =
      stripped->as<slang::ast::ValueExpressionBase>().symbol;
    if (symbol.kind == SymbolKind::Parameter ||
        getActiveForLoopConstant(*stripped).has_value() ||
        replaySymbolHasConstantBits(symbol)) {
      return false;
    }
    return true;
  }
  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    return expressionReferencesRuntimeValueSymbol(
      stripped->as<slang::ast::UnaryExpression>().operand());
  }
  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    return expressionReferencesRuntimeValueSymbol(binaryExpr.left()) ||
           expressionReferencesRuntimeValueSymbol(binaryExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr =
      stripped->as<slang::ast::ElementSelectExpression>();
    return expressionReferencesRuntimeValueSymbol(elementExpr.value()) ||
           expressionReferencesRuntimeValueSymbol(elementExpr.selector());
  }
  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr =
      stripped->as<slang::ast::RangeSelectExpression>();
    return expressionReferencesRuntimeValueSymbol(rangeExpr.value()) ||
           expressionReferencesRuntimeValueSymbol(rangeExpr.left()) ||
           expressionReferencesRuntimeValueSymbol(rangeExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    return expressionReferencesRuntimeValueSymbol(
      stripped->as<slang::ast::MemberAccessExpression>().value());
  }
  if (stripped->kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& conditionalExpr =
      stripped->as<slang::ast::ConditionalExpression>();
    for (const auto& condition : conditionalExpr.conditions) {
      if (condition.expr &&
          expressionReferencesRuntimeValueSymbol(*condition.expr)) {
        return true;
      }
    }
    return expressionReferencesRuntimeValueSymbol(conditionalExpr.left()) ||
           expressionReferencesRuntimeValueSymbol(conditionalExpr.right());
  }
  if (stripped->kind == slang::ast::ExpressionKind::Concatenation) {
    const auto& concatExpr =
      stripped->as<slang::ast::ConcatenationExpression>();
    for (const auto* operand : concatExpr.operands()) {
      if (operand && expressionReferencesRuntimeValueSymbol(*operand)) {
        return true;
      }
    }
    return false;
  }
  if (stripped->kind == slang::ast::ExpressionKind::Replication) {
    const auto& replicationExpr =
      stripped->as<slang::ast::ReplicationExpression>();
    return expressionReferencesRuntimeValueSymbol(replicationExpr.count()) ||
           expressionReferencesRuntimeValueSymbol(replicationExpr.concat());
  }
  if (stripped->kind == slang::ast::ExpressionKind::Call) {
    const auto& callExpr = stripped->as<slang::ast::CallExpression>();
    const auto subroutineName = callExpr.getSubroutineName();
    if (subroutineName == "$bits" ||
        subroutineName == "$size" ||
        subroutineName == "$left" ||
        subroutineName == "$right" ||
        subroutineName == "$high" ||
        subroutineName == "$low" ||
        subroutineName == "$dimensions") {
      return false;
    }
    for (const auto* arg : callExpr.arguments()) {
      if (arg && expressionReferencesRuntimeValueSymbol(*arg)) {
        return true;
      }
    }
  }
  return false;
}

bool SNLSVConstructorImpl::shouldSkipRuntimeConstantEval(const Expression& expr) const {
  return isActiveForLoopVariableExpr(expr) &&
         expressionReferencesRuntimeValueSymbol(expr);
}

bool SNLSVConstructorImpl::extractForLoopInitializerValue(
  const Expression& initializerExpr,
  const Symbol* expectedLoopSymbol,
  const Symbol*& resolvedLoopSymbol,
  int64_t& loopValue) const {
  resolvedLoopSymbol = expectedLoopSymbol;
  if (getConstantInt64(initializerExpr, loopValue)) {
    return resolvedLoopSymbol != nullptr;
  }

  const auto* strippedInit = stripConversions(initializerExpr);
  if (!strippedInit || strippedInit->kind != slang::ast::ExpressionKind::Assignment) {
    return false;
  }

  const auto& assignExpr = strippedInit->as<slang::ast::AssignmentExpression>();
  const auto* lhsExpr = stripConversions(assignExpr.left());
  if (!lhsExpr || !slang::ast::ValueExpressionBase::isKind(lhsExpr->kind)) {
    return false;
  }

  const auto& lhsSymbol = lhsExpr->as<slang::ast::ValueExpressionBase>().symbol;
  if (expectedLoopSymbol && &lhsSymbol != expectedLoopSymbol) {
    return false;
  }

  if (!getConstantInt64(assignExpr.right(), loopValue)) {
    return false;
  }

  resolvedLoopSymbol = &lhsSymbol;
  return true;
}

bool SNLSVConstructorImpl::extractForLoopControl(
  const slang::ast::ForLoopStatement& forStmt,
  const Symbol*& loopSymbol,
  int64_t& loopValue,
  std::string& failureReason) const {
  loopSymbol = nullptr;
  loopValue = 0;

  if (forStmt.loopVars.size() == 1 && forStmt.initializers.size() <= 1) {
    const auto* loopVar = forStmt.loopVars.front();
    if (!loopVar) {
      // LCOV_EXCL_START
      failureReason = "unsupported for-loop with null control variable";
      return false;
      // LCOV_EXCL_STOP
    }

    const Expression* initializer = loopVar->getInitializer();
    // Slang materializes a non-null initializer expression for declared
    // for-loop variables in current versions, so this fallback and
    // missing-initializer diagnostic are defensive and not reachable.
    // LCOV_EXCL_START
    if (!initializer && forStmt.initializers.size() == 1) {
      initializer = forStmt.initializers.front();
    }
    if (!initializer) {
      std::ostringstream reason;
      reason << "unsupported for-loop control variable without initializer"
             << " (name=" << std::string(loopVar->name) << ")";
      failureReason = reason.str();
      return false;
    }
    // LCOV_EXCL_STOP
    const Symbol* resolvedLoopSymbol = loopVar;
    if (!extractForLoopInitializerValue(*initializer, loopVar, resolvedLoopSymbol, loopValue)) {
      std::ostringstream reason;
      reason << "unsupported non-constant for-loop initializer for control variable '"
             << std::string(loopVar->name) << "'";
      failureReason = reason.str();
      return false;
    }
    loopSymbol = resolvedLoopSymbol;
    return true;
  }

  if (forStmt.loopVars.empty() && forStmt.initializers.size() == 1) {
    const auto* initializer = forStmt.initializers.front();
    const Symbol* resolvedLoopSymbol = nullptr;
    if (!extractForLoopInitializerValue(*initializer, nullptr, resolvedLoopSymbol, loopValue)) {
      failureReason = "unsupported non-constant for-loop initializer RHS expression";
      return false;
    }
    loopSymbol = resolvedLoopSymbol;
    return true;
  }

  std::ostringstream reason;
  reason << "unsupported for-loop initializer structure"
         << " (loop_vars=" << forStmt.loopVars.size()
         << ", initializers=" << forStmt.initializers.size() << ")";
  failureReason = reason.str();
  return false;
}

bool SNLSVConstructorImpl::evaluateForLoopStopCondition(
  const Expression& stopExpr,
  const Symbol& loopSymbol,
  int64_t loopValue,
  bool& shouldExecuteBody,
  std::string& failureReason) const {
  const auto* strippedStopExpr = stripConversions(stopExpr);
  // The loop goes on while its condition is true, that is, not zero
  // (IEEE 1800-2017, 12.7.1 and 12.4): the variable alone stands for
  // `variable != 0`, and `!` turns the condition around.
  if (strippedStopExpr && isForLoopControlSymbolRef(*strippedStopExpr, loopSymbol)) {
    shouldExecuteBody = loopValue != 0;
    return true;
  }
  if (strippedStopExpr && strippedStopExpr->kind == slang::ast::ExpressionKind::UnaryOp &&
      strippedStopExpr->as<slang::ast::UnaryExpression>().op ==
        slang::ast::UnaryOperator::LogicalNot) {
    bool inner = false;
    if (!evaluateForLoopStopCondition(
          strippedStopExpr->as<slang::ast::UnaryExpression>().operand(), loopSymbol,
          loopValue, inner, failureReason)) {
      return false;
    }
    shouldExecuteBody = !inner;
    return true;
  }
  if (!strippedStopExpr ||
      strippedStopExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    failureReason = "unsupported for-loop stop expression (expected binary comparison)";
    return false;
  }

  const auto& binaryExpr = strippedStopExpr->as<slang::ast::BinaryExpression>();
  const bool leftIsLoopVar = isForLoopControlSymbolRef(binaryExpr.left(), loopSymbol);
  const bool rightIsLoopVar = isForLoopControlSymbolRef(binaryExpr.right(), loopSymbol);
  if (leftIsLoopVar == rightIsLoopVar) {
    failureReason = "unsupported for-loop stop expression (control variable not isolated)";
    return false;
  }

  const auto& boundExpr = leftIsLoopVar ? binaryExpr.right() : binaryExpr.left();
  const auto constantField = [&](int64_t& value) {
    const auto* stripped = stripConversions(boundExpr);
    // A packed field of a copied input can be constant even when other
    // fields are signals. Use only the selected bits for loop bounds.
    if (stripped && activeProceduralReplayEnv_ && !activeInlinedCallSubroutines_.empty() &&
        stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
      const auto& member = stripped->as<slang::ast::MemberAccessExpression>();
      const auto width = getRepresentableExpressionBitWidth(member);
      const auto baseWidth = getRepresentableExpressionBitWidth(member.value());
      std::vector<SNLBitNet*> base;
      if (member.member.kind == SymbolKind::Field && member.value().type->isIntegral() &&
          width && *width && *width <= 64 && baseWidth &&
          resolveProceduralReplayEnvBits(member.value(), *baseWidth, base)) {
        const auto offset = member.member.as<slang::ast::FieldSymbol>().bitOffset;
        if (offset + *width > base.size()) return false;
        uint64_t raw = 0;
        for (size_t i = 0; i < *width; ++i) {
          const auto* bit = base[offset + i];
          if (bit && bit->isConstant1()) raw |= uint64_t{1} << i;
          else if (!bit || !bit->isConstant0()) return false;
        }
        return tryGetInt64FromSVInt(slang::SVInt(*width, raw, member.type->isSigned()), value);
      }
    }
    return false;
  };
  int64_t otherValue = 0;
  if (!getConstantInt64(boundExpr, otherValue) && !constantField(otherValue)) {
    uint64_t unsignedValue = 0;
    if (!getConstantUnsigned(boundExpr, unsignedValue) ||
        unsignedValue > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      failureReason = "unsupported non-constant for-loop bound expression";
      return false;
    }
    // getConstantInt64 already accepts unsigned constants that fit int64_t.
    // LCOV_EXCL_START
    otherValue = static_cast<int64_t>(unsignedValue);
    // LCOV_EXCL_STOP
  }

  const int64_t lhsValue = leftIsLoopVar ? loopValue : otherValue;
  const int64_t rhsValue = leftIsLoopVar ? otherValue : loopValue;
  switch (binaryExpr.op) {
    case slang::ast::BinaryOperator::LessThan:
      shouldExecuteBody = lhsValue < rhsValue;
      return true;
    case slang::ast::BinaryOperator::LessThanEqual:
      shouldExecuteBody = lhsValue <= rhsValue;
      return true;
    case slang::ast::BinaryOperator::GreaterThan:
      shouldExecuteBody = lhsValue > rhsValue;
      return true;
    case slang::ast::BinaryOperator::GreaterThanEqual:
      shouldExecuteBody = lhsValue >= rhsValue;
      return true;
    case slang::ast::BinaryOperator::Equality:
      shouldExecuteBody = lhsValue == rhsValue;
      return true;
    case slang::ast::BinaryOperator::Inequality:
      shouldExecuteBody = lhsValue != rhsValue;
      return true;
    default:
      break;
  }

  std::ostringstream reason;
  reason << "unsupported for-loop comparison operator in stop expression: "
         << slang::ast::OpInfo::getText(binaryExpr.op);
  failureReason = reason.str();
  return false;
}

bool SNLSVConstructorImpl::evaluateForLoopStepRHS(
  const Expression& rhsExpr,
  const Symbol& loopSymbol,
  int64_t loopValue,
  int64_t& nextLoopValue,
  bool allowLValueReferenceOperand) const {
  if (isForLoopControlStepOperand(rhsExpr, loopSymbol, allowLValueReferenceOperand)) {
    nextLoopValue = loopValue;
    return true;
  }

  const auto* strippedRHSExpr = stripConversions(rhsExpr);
  if (!strippedRHSExpr ||
      strippedRHSExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    return getConstantInt64(rhsExpr, nextLoopValue);
  }

  const auto& rhsBinaryExpr = strippedRHSExpr->as<slang::ast::BinaryExpression>();
  int64_t constantOperand = 0;
  const auto getStepConstant = [&](const Expression& expression, int64_t& value) {
    if (getConstantInt64(expression, value)) {
      return true;
    }
    uint64_t unsignedValue = 0;
    if (!getConstantUnsigned(expression, unsignedValue) ||
        unsignedValue > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      return false;
    }
    // getConstantInt64 already accepts unsigned constants that fit int64_t.
    // LCOV_EXCL_START
    value = static_cast<int64_t>(unsignedValue);
    return true;
    // LCOV_EXCL_STOP
  };
  switch (rhsBinaryExpr.op) {
    case slang::ast::BinaryOperator::Add:
      if (isForLoopControlStepOperand(
            rhsBinaryExpr.left(),
            loopSymbol,
            allowLValueReferenceOperand) &&
          getStepConstant(rhsBinaryExpr.right(), constantOperand)) {
        nextLoopValue = loopValue + constantOperand;
        return true;
      }
      if (isForLoopControlStepOperand(
            rhsBinaryExpr.right(),
            loopSymbol,
            allowLValueReferenceOperand) &&
          getStepConstant(rhsBinaryExpr.left(), constantOperand)) {
        nextLoopValue = constantOperand + loopValue;
        return true;
      }
      return false;
    case slang::ast::BinaryOperator::Subtract:
      if (isForLoopControlStepOperand(
            rhsBinaryExpr.left(),
            loopSymbol,
            allowLValueReferenceOperand) &&
          getConstantInt64(rhsBinaryExpr.right(), constantOperand)) {
        nextLoopValue = loopValue - constantOperand;
        return true;
      }
      if (isForLoopControlStepOperand(
            rhsBinaryExpr.right(),
            loopSymbol,
            allowLValueReferenceOperand) &&
          getConstantInt64(rhsBinaryExpr.left(), constantOperand)) {
        nextLoopValue = constantOperand - loopValue;
        return true;
      }
      return false;
    default:
      return false;
  }
}

bool SNLSVConstructorImpl::applyConstantCompoundForLoopOperator(
  slang::ast::BinaryOperator op,
  int64_t rhsValue,
  int64_t& loopValue,
  std::string& failureReason) const {
  switch (op) {
    case slang::ast::BinaryOperator::Add:
      loopValue += rhsValue;
      return true;
    case slang::ast::BinaryOperator::Subtract:
      loopValue -= rhsValue;
      return true;
    default: {
      std::ostringstream reason;
      reason << "unsupported compound for-loop assignment operator: "
             << slang::ast::OpInfo::getText(op);
      failureReason = reason.str();
      return false;
    }
  }
}

bool SNLSVConstructorImpl::applyForLoopStepExpression(
  const Expression& stepExpr,
  const Symbol& loopSymbol,
  int64_t& loopValue,
  std::string& failureReason) const {
  const auto* strippedStepExpr = stripConversions(stepExpr);
  if (!strippedStepExpr) {
    // LCOV_EXCL_START
    failureReason = "unsupported null for-loop step expression";
    return false;
    // LCOV_EXCL_STOP
  }

  if (strippedStepExpr->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = strippedStepExpr->as<slang::ast::UnaryExpression>();
    if (!isForLoopControlSymbolRef(unaryExpr.operand(), loopSymbol)) {
      failureReason = "unsupported for-loop unary step on non-control variable";
      return false;
    }
    if (unaryExpr.op == slang::ast::UnaryOperator::Preincrement ||
        unaryExpr.op == slang::ast::UnaryOperator::Postincrement) {
      ++loopValue;
      return true;
    }
    if (unaryExpr.op == slang::ast::UnaryOperator::Predecrement ||
        unaryExpr.op == slang::ast::UnaryOperator::Postdecrement) {
      --loopValue;
      return true;
    }
  } // LCOV_EXCL_LINE

  if (strippedStepExpr->kind == slang::ast::ExpressionKind::Assignment) {
    const auto& assignExpr = strippedStepExpr->as<slang::ast::AssignmentExpression>();
    if (!isForLoopControlSymbolRef(assignExpr.left(), loopSymbol)) {
      failureReason = "unsupported for-loop assignment step on non-control variable";
      return false;
    }

    if (assignExpr.isCompound()) {
      if (assignExpr.op) {
        const auto* strippedCompoundRhs = stripConversions(assignExpr.right());
        if (strippedCompoundRhs &&
            strippedCompoundRhs->kind == slang::ast::ExpressionKind::BinaryOp &&
            strippedCompoundRhs->as<slang::ast::BinaryExpression>().op == *assignExpr.op) {
          const auto& rhsBinaryExpr =
            strippedCompoundRhs->as<slang::ast::BinaryExpression>();
          int64_t constantOperand = 0;
          // LCOV_EXCL_START
          // Kept for alternate compound-step spellings. Current Slang
          // normalization routes parser-backed loop updates either through
          // evaluateForLoopStepRHS() or directly to the shared constant
          // operator helper below without hitting these direct rewrites.
          if (sameLhs(&assignExpr.left(), &rhsBinaryExpr.left()) &&
              getConstantInt64(rhsBinaryExpr.right(), constantOperand)) {
            if (*assignExpr.op == slang::ast::BinaryOperator::Add) {
              loopValue += constantOperand;
              return true;
            }
            if (*assignExpr.op == slang::ast::BinaryOperator::Subtract) {
              loopValue -= constantOperand;
              return true;
            }
          }
          if (sameLhs(&assignExpr.left(), &rhsBinaryExpr.right()) &&
              getConstantInt64(rhsBinaryExpr.left(), constantOperand)) {
            if (*assignExpr.op == slang::ast::BinaryOperator::Add) {
              loopValue = constantOperand + loopValue;
              return true;
            }
            if (*assignExpr.op == slang::ast::BinaryOperator::Subtract) {
              loopValue = constantOperand - loopValue;
              return true;
            }
          }

          int64_t nextLoopValue = 0;
          if (evaluateForLoopStepRHS(
                assignExpr.right(),
                loopSymbol,
                loopValue,
                nextLoopValue,
                true)) {
            loopValue = nextLoopValue;
            return true;
          }
        }
        // LCOV_EXCL_STOP
      }

      int64_t rhsValue = 0;
      if (!getConstantInt64(assignExpr.right(), rhsValue)) {
        int64_t nextLoopValue = 0;
        if (evaluateForLoopStepRHS(
              assignExpr.right(),
              loopSymbol,
              loopValue,
              nextLoopValue,
              true)) {
          loopValue = nextLoopValue;
          return true;
        }
        std::ostringstream reason;
        reason << "unsupported non-constant compound for-loop assignment step ("
               << describeExpression(assignExpr.right()) << ")";
        failureReason = reason.str();
        return false;
      }
      // LCOV_EXCL_START
      if (!assignExpr.op) {
        failureReason = "unsupported compound for-loop assignment without operator";
        return false;
      }
      return applyConstantCompoundForLoopOperator(
        *assignExpr.op,
        rhsValue,
        loopValue,
        failureReason);
      // LCOV_EXCL_STOP
    }

    int64_t nextLoopValue = 0;
    if (evaluateForLoopStepRHS(
          assignExpr.right(), loopSymbol, loopValue, nextLoopValue, true)) {
      loopValue = nextLoopValue;
      return true;
    }
  }

  failureReason = "unsupported for-loop step expression: " + describeExpression(*strippedStepExpr);
  return false;
}

// The least and the greatest value an expression can have, from the widths of
// the signals it reads: an interval for each operand, then for each operator
// (B. Blanchet and others, "A Static Analyzer for Large Safety-Critical
// Software", PLDI 2003, arXiv cs/0701193, 6.2.1 and 6.3). A result that may not
// fit the width of its expression (IEEE 1800-2017, 11.6) has every value of it.
std::optional<std::pair<int64_t, int64_t>> SNLSVConstructorImpl::getExpressionValueRange(
  const Expression& expr) const {
  using Range = std::pair<int64_t, int64_t>;
  const auto& type = expr.type->getCanonicalType();
  if (!type.isIntegral() || type.getBitWidth() > 61) return std::nullopt;
  const int64_t size = int64_t{1} << type.getBitWidth();
  const Range all = type.isSigned() ? Range{-size / 2, size / 2 - 1} : Range{0, size - 1};
  const auto fit = [&](int64_t low, int64_t high) -> Range {
    if (low == high) {
      const int64_t value = ((low % size) + size) % size;
      return value > all.second ? Range{value - size, value - size} : Range{value, value};
    }
    return low >= all.first && high <= all.second ? Range{low, high} : all;
  };
  if (expr.kind == slang::ast::ExpressionKind::Conversion) {
    const auto operand = getExpressionValueRange(
      expr.as<slang::ast::ConversionExpression>().operand());
    return operand ? fit(operand->first, operand->second) : all;
  }
  int64_t constant = 0;
  if (getConstantInt64(expr, constant)) return fit(constant, constant);
  if (std::vector<SNLBitNet*> bits; activeProceduralReplayEnv_ &&
      resolveActiveProceduralReplayBits(expr, type.getBitWidth(), bits)) {
    // A variable of the block being run: a bit without a constant is 0 or 1.
    Range range{0, 0};
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      const bool sign = type.isSigned() && bit + 1 == bits.size();
      const int64_t weight = sign ? -(int64_t{1} << bit) : int64_t{1} << bit;
      const bool set = bits[bit]->isConstant1();
      const bool free = !set && !bits[bit]->isConstant0();
      if (set || (free && sign)) range.first += weight;
      if (set || (free && !sign)) range.second += weight;
    }
    return range;
  }
  if (expr.kind == slang::ast::ExpressionKind::ConditionalOp) {
    const auto& choice = expr.as<slang::ast::ConditionalExpression>();
    const auto left = getExpressionValueRange(choice.left());
    const auto right = getExpressionValueRange(choice.right());
    if (!left || !right) return all;
    return fit(std::min(left->first, right->first), std::max(left->second, right->second));
  }
  if (expr.kind != slang::ast::ExpressionKind::BinaryOp) return all;
  const auto& binary = expr.as<slang::ast::BinaryExpression>();
  const auto left = getExpressionValueRange(binary.left());
  const auto right = getExpressionValueRange(binary.right());
  if (!left || !right) return all;
  const bool positive = left->first >= 0 && right->first >= 0;
  using Op = slang::ast::BinaryOperator;
  switch (binary.op) {
    case Op::Add:
      return fit(left->first + right->first, left->second + right->second);
    case Op::Subtract:
      return fit(left->first - right->second, left->second - right->first);
    case Op::Multiply:
      if (!positive || (right->second && left->second > all.second / right->second)) return all;
      return fit(left->first * right->first, left->second * right->second);
    case Op::Divide:
    case Op::Mod:
    case Op::BinaryAnd:
    case Op::LogicalShiftRight:
    case Op::ArithmeticShiftRight:
      // None of them gives more than its left operand.
      return positive ? Range{0, left->second} : all;
    default:
      return all;
  }
}

std::optional<bool> SNLSVConstructorImpl::getForLoopConditionValue(
  const Expression& condition, const Symbol& loopSymbol, int64_t loopValue) const {
  activeForLoopConstants_.emplace_back(&loopSymbol, loopValue);
  const auto guard = slang::ScopeGuard([&]() { activeForLoopConstants_.pop_back(); });
  return getLoopConditionValue(condition);
}

// The value of a loop condition when it is the same whatever the signals are.
std::optional<bool> SNLSVConstructorImpl::getLoopConditionValue(
  const Expression& condition) const {
  const auto* stripped = stripConversions(condition);
  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    using Op = slang::ast::BinaryOperator;
    const auto& binary = stripped->as<slang::ast::BinaryExpression>();
    if (binary.op == Op::LogicalAnd || binary.op == Op::LogicalOr) {
      const bool decides = binary.op == Op::LogicalOr;
      const auto left = getLoopConditionValue(binary.left());
      const auto right = getLoopConditionValue(binary.right());
      if (left == decides || right == decides) return decides;
      return left && right ? std::optional<bool>(!decides) : std::nullopt;
    }
    const auto left = getExpressionValueRange(binary.left());
    const auto right = getExpressionValueRange(binary.right());
    if (left && right) {
      const auto known = [](bool always, bool never) {
        return always ? std::optional<bool>(true) :
          never ? std::optional<bool>(false) : std::nullopt;
      };
      const bool below = left->second < right->first;
      const bool above = left->first > right->second;
      const bool same = left->first == left->second && *left == *right;
      switch (binary.op) {
        case Op::LessThan: return known(below, left->first >= right->second);
        case Op::LessThanEqual: return known(left->second <= right->first, above);
        case Op::GreaterThan: return known(above, left->second <= right->first);
        case Op::GreaterThanEqual: return known(left->first >= right->second, below);
        case Op::Equality: return known(same, below || above);
        case Op::Inequality: return known(below || above, same);
        default: break;
      }
    }
  }
  const auto range = getExpressionValueRange(condition);
  if (range && range->first == 0 && range->second == 0) return false;
  if (range && (range->first > 0 || range->second < 0)) return true;
  return std::nullopt;
}

const SNLSVConstructorImpl::LoopBodyEffects& SNLSVConstructorImpl::getLoopBodyEffects(
  const Statement& loop) const {
  const auto [found, inserted] = loopBodyEffects_.try_emplace(&loop);
  auto& effects = found->second;
  if (!inserted) return effects;
  std::vector<const Symbol*> conditions;
  auto reads = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      const auto kind = value.symbol.kind;
      if (kind != SymbolKind::Parameter && kind != SymbolKind::EnumValue) {
        conditions.push_back(&value.symbol);
      }
    },
    [&](auto& visitor, const slang::ast::CallExpression& call) {
      if (!call.isSystemCall()) conditions.push_back(nullptr);
      visitor.visitDefault(call);
    });
  auto exits = slang::ast::makeVisitor(
    // The exits of a loop inside this one are its own.
    [&](auto&, const slang::ast::ForLoopStatement&) {},
    [&](auto&, const slang::ast::ForeachLoopStatement&) {},
    [&](auto&, const slang::ast::WhileLoopStatement&) {},
    [&](auto&, const slang::ast::DoWhileLoopStatement&) {},
    [&](auto&, const slang::ast::RepeatLoopStatement&) {},
    [&](auto&, const slang::ast::ForeverLoopStatement&) {},
    [&](auto& visitor, const slang::ast::ConditionalStatement& conditional) {
      const auto outer = conditions.size();
      for (const auto& condition : conditional.conditions) {
        condition.expr->visit(reads);
        if (condition.pattern) conditions.push_back(nullptr);
      }
      conditional.ifTrue.visit(visitor);
      if (conditional.ifFalse) conditional.ifFalse->visit(visitor);
      conditions.resize(outer);
    },
    [&](auto& visitor, const slang::ast::CaseStatement& cases) {
      conditions.push_back(nullptr);
      for (const auto& item : cases.items) item.stmt->visit(visitor);
      if (cases.defaultCase) cases.defaultCase->visit(visitor);
      conditions.pop_back();
    },
    [&](auto&, const slang::ast::BreakStatement&) {
      effects.exitConditionSymbols.insert(conditions.begin(), conditions.end());
    },
    [&](auto&, const slang::ast::ContinueStatement&) { effects.exitsOnSignal = true; });
  getStaticLoopBody(loop).visit(exits);
  // An index that selects a part of a target is only read.
  auto target = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      effects.writtenSymbols.insert(&value.symbol);
    },
    [&](auto& visitor, const slang::ast::ElementSelectExpression& select) {
      select.value().visit(visitor);
    },
    [&](auto& visitor, const slang::ast::RangeSelectExpression& select) {
      select.value().visit(visitor);
    });
  auto writes = slang::ast::makeVisitor(
    [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
      assignment.left().visit(target);
      visitor.visitDefault(assignment);
    },
    [&](auto& visitor, const slang::ast::UnaryExpression& unary) {
      if (slang::ast::OpInfo::isLValue(unary.op)) unary.operand().visit(target);
      visitor.visitDefault(unary);
    },
    [&](auto& visitor, const slang::ast::CallExpression& call) {
      if (!call.isSystemCall()) effects.writtenSymbols.insert(nullptr);
      visitor.visitDefault(call);
    });
  getStaticLoopBody(loop).visit(writes);
  return effects;
}

// Whether the number of turns of a loop, or what a turn runs, depends on a
// signal: the condition of the loop reads one, or a `break` or a `continue` of
// the loop is reached under a condition that reads one. A loop without an index
// is taken as one: only the replay knows the values that end it.
bool SNLSVConstructorImpl::loopExitsOnSignal(const Statement& loop) const {
  if (isLoopWithoutIndex(loop)) return true;
  std::unordered_set<const Symbol*> indexes;
  for (const auto& [symbol, value] : activeForLoopConstants_) indexes.insert(symbol);
  if (loop.kind == slang::ast::StatementKind::ForLoop) {
    const auto& forLoop = loop.as<slang::ast::ForLoopStatement>();
    indexes.insert(forLoop.loopVars.begin(), forLoop.loopVars.end());
    const Symbol* index = nullptr;
    int64_t value = 0;
    bool execute = false;
    std::string unusedReason;
    if (forLoop.loopVars.size() <= 1 && forLoop.stopExpr &&
        extractForLoopControl(forLoop, index, value, unusedReason)) {
      if (!evaluateForLoopStopCondition(
            *forLoop.stopExpr, *index, value, execute, unusedReason)) return true;
      indexes.insert(index);
    }
  } else {
    for (const auto& dim : loop.as<slang::ast::ForeachLoopStatement>().loopDims) {
      indexes.insert(dim.loopVar);
    }
  }
  const auto& effects = getLoopBodyEffects(loop);
  return effects.exitsOnSignal || std::ranges::any_of(
    effects.exitConditionSymbols, [&](const auto* symbol) { return !indexes.contains(symbol); });
}

bool SNLSVConstructorImpl::isLoopWithoutIndex(const Statement& stmt) {
  switch (stmt.kind) {
    case slang::ast::StatementKind::WhileLoop:
    case slang::ast::StatementKind::DoWhileLoop:
    case slang::ast::StatementKind::RepeatLoop:
    case slang::ast::StatementKind::ForeverLoop:
      return true;
    default:
      return false;
  }
}

bool SNLSVConstructorImpl::isLoopStatement(const Statement& stmt) {
  return stmt.kind == slang::ast::StatementKind::ForLoop ||
         stmt.kind == slang::ast::StatementKind::ForeachLoop || isLoopWithoutIndex(stmt);
}

const Expression* SNLSVConstructorImpl::getLoopExpression(const Statement& stmt) {
  switch (stmt.kind) {
    case slang::ast::StatementKind::WhileLoop:
      return &stmt.as<slang::ast::WhileLoopStatement>().cond;
    case slang::ast::StatementKind::DoWhileLoop:
      return &stmt.as<slang::ast::DoWhileLoopStatement>().cond;
    case slang::ast::StatementKind::RepeatLoop:
      return &stmt.as<slang::ast::RepeatLoopStatement>().count;
    default:
      return nullptr;
  }
}

// Whether a block holds a loop that ends on a signal, or an `if` with several
// clauses or a pattern. The direct lowering of clocked blocks reads neither.
bool SNLSVConstructorImpl::needsProceduralReplay(const Statement& stmt) const {
  bool found = false;
  // A loop inside another one can have a bound that is an index of it.
  const auto inside = [&](auto& visitor, const Statement& loop, const auto& bind) {
    found = found || loopExitsOnSignal(loop);
    const auto size = activeForLoopConstants_.size();
    bind();
    getStaticLoopBody(loop).visit(visitor);
    activeForLoopConstants_.resize(size);
  };
  auto visitor = slang::ast::makeVisitor(
    [&](auto& visitor, const slang::ast::ConditionalStatement& conditional) {
      found = found || conditional.conditions.size() != 1 || conditional.conditions[0].pattern;
      visitor.visitDefault(conditional);
    },
    [&](auto& visitor, const slang::ast::ForLoopStatement& loop) {
      inside(visitor, loop, [&]() {
        const Symbol* index = nullptr;
        int64_t value = 0;
        std::string unusedReason;
        if (extractForLoopControl(loop, index, value, unusedReason)) {
          activeForLoopConstants_.emplace_back(index, value);
        }
      });
    },
    [&](auto& visitor, const slang::ast::ForeachLoopStatement& loop) {
      inside(visitor, loop, [&]() {
        for (const auto& dim : loop.loopDims) {
          if (dim.loopVar && dim.range) {
            activeForLoopConstants_.emplace_back(dim.loopVar, dim.range->left);
          }
        }
      });
    },
    [&](auto&, const slang::ast::WhileLoopStatement&) { found = true; },
    [&](auto&, const slang::ast::DoWhileLoopStatement&) { found = true; },
    [&](auto&, const slang::ast::RepeatLoopStatement&) { found = true; },
    [&](auto&, const slang::ast::ForeverLoopStatement&) { found = true; });
  stmt.visit(visitor);
  return found;
}

const Statement& SNLSVConstructorImpl::getStaticLoopBody(const Statement& stmt) const {
  switch (stmt.kind) {
    case slang::ast::StatementKind::ForeachLoop:
      return stmt.as<slang::ast::ForeachLoopStatement>().body;
    case slang::ast::StatementKind::WhileLoop:
      return stmt.as<slang::ast::WhileLoopStatement>().body;
    case slang::ast::StatementKind::DoWhileLoop:
      return stmt.as<slang::ast::DoWhileLoopStatement>().body;
    case slang::ast::StatementKind::RepeatLoop:
      return stmt.as<slang::ast::RepeatLoopStatement>().body;
    case slang::ast::StatementKind::ForeverLoop:
      return stmt.as<slang::ast::ForeverLoopStatement>().body;
    default:
      return stmt.as<slang::ast::ForLoopStatement>().body;
  }
}

// Unless `signalExits` is set, a loop that ends on a signal is refused: the
// caller runs every statement of every turn. With it, the turns are all those
// the loop can have, and the caller tests what ends it. A loop without an index
// gets one turn: each of them holds the same statements.
bool SNLSVConstructorImpl::unrollStaticLoopStatement(
  const Statement& stmt,
  const std::function<bool()>& bodyCallback,
  std::string& failureReason,
  const std::function<void(const Symbol&, int64_t)>& normalExitCallback,
  bool signalExits) const {
  if (!signalExits && loopExitsOnSignal(stmt)) {
    failureReason = "loop that ends on a signal";
    return false;
  }
  if (stmt.kind == slang::ast::StatementKind::ForLoop) {
    return unrollForLoopStatement(
      stmt.as<slang::ast::ForLoopStatement>(), bodyCallback,
      failureReason, normalExitCallback);
  }
  if (isLoopWithoutIndex(stmt)) {
    activeForLoopBreaks_.push_back(false);
    const auto turn = slang::ScopeGuard([&]() { activeForLoopBreaks_.pop_back(); });
    return bodyCallback();
  }
  const auto& loop = stmt.as<slang::ast::ForeachLoopStatement>();
  for (const auto& dim : loop.loopDims) {
    if (dim.loopVar && !dim.range) {
      failureReason = "unsupported foreach dimension without compile-time-known bounds";
      return false;
    }
  }
  activeForLoopBreaks_.push_back(false);
  const auto guard = slang::ScopeGuard([&]() { activeForLoopBreaks_.pop_back(); });
  size_t iterations = 0;
  std::function<bool(size_t)> visitDimension = [&](size_t dimension) {
    if (dimension == loop.loopDims.size()) {
      if (++iterations > 4096) {
        failureReason = "foreach-loop unroll iteration limit exceeded (4096)";
        return false;
      }
      return bodyCallback();
    }
    const auto& dim = loop.loopDims[dimension];
    if (!dim.loopVar) {
      return visitDimension(dimension + 1);
    }
    const int64_t step = dim.range->left <= dim.range->right ? 1 : -1;
    for (int64_t index = dim.range->left;; index += step) {
      activeForLoopConstants_.emplace_back(dim.loopVar, index);
      const auto bindingGuard = slang::ScopeGuard([&]() {
        activeForLoopConstants_.pop_back();
      });
      if (!visitDimension(dimension + 1)) return false;
      if (isCurrentForLoopBreakRequested() || index == dim.range->right) break;
    }
    return true;
  };
  return visitDimension(0);
}

bool SNLSVConstructorImpl::unrollForLoopStatement(
  const slang::ast::ForLoopStatement& forStmt,
  const std::function<bool()>& bodyCallback,
  std::string& failureReason,
  const std::function<void(const Symbol&, int64_t)>& normalExitCallback,
  const Expression* staticStop) const {
  // The turns are counted from the header of the loop alone. A body that writes
  // nothing but an index of its own gives the same whatever they are.
  const auto writesIndex = [&](const Symbol* symbol) {
    const auto& written = getLoopBodyEffects(forStmt).writtenSymbols;
    if (!written.contains(symbol) || (written.size() == 1 && !forStmt.loopVars.empty())) {
      return false;
    }
    failureReason =
      "for-loop that writes its index '" + std::string(symbol->name) + "' in its body";
    return true;
  };
  if (std::ranges::any_of(forStmt.loopVars, writesIndex)) return false;
  if (forStmt.loopVars.size() > 1 && !staticStop) {
    return unrollMultiVariableForLoop(forStmt, bodyCallback, failureReason);
  }
  const Symbol* loopSymbol = nullptr;
  int64_t loopValue = 0;
  if (!extractForLoopControl(forStmt, loopSymbol, loopValue, failureReason) ||
      writesIndex(loopSymbol)) {
    return false;
  }

  if (!staticStop) staticStop = forStmt.stopExpr;
  if (!staticStop) {
    failureReason = "unsupported for-loop without stop condition";
    return false;
  }
  if (forStmt.steps.size() != 1 || !forStmt.steps.front()) {
    failureReason = "unsupported for-loop step count (only one step expression is supported)";
    return false;
  }

  constexpr size_t kMaxForLoopUnrollIterations = 4096;
  bool firstTurn = false;
  std::string stopReason;
  const bool endsOnSignal = !evaluateForLoopStopCondition(
    *staticStop, *loopSymbol, loopValue, firstTurn, stopReason);
  const auto* body = unwrapStatement(forStmt.body);
  const bool leavesFirstTurn = body && body->kind == slang::ast::StatementKind::List &&
    std::ranges::any_of(body->as<slang::ast::StatementList>().list, [&](const auto* item) {
      const auto* statement = unwrapStatement(*item);
      return statement && statement->kind == slang::ast::StatementKind::Break;
    });
  if (endsOnSignal && !leavesFirstTurn) {
    // The loop is unrolled until its condition is 0 whatever the signals are
    // (IEEE 1800-2017, 12.7.1; E. Clarke, D. Kroening, F. Lerda, "A Tool for
    // Checking ANSI-C Programs", TACAS 2004). Count the turns first.
    int64_t value = loopValue;
    for (size_t turns = 0; getForLoopConditionValue(*staticStop, *loopSymbol, value) != false;
         ++turns) {
      if (turns >= kMaxForLoopUnrollIterations) {
        failureReason = stopReason + " that is not known to end after " +
          std::to_string(kMaxForLoopUnrollIterations) + " turns";
        return false;
      }
      if (!applyForLoopStepExpression(
            *forStmt.steps.front(), *loopSymbol, value, failureReason)) return false;
    }
  }

  activeForLoopBreaks_.push_back(false);
  auto popBreakContext = [&]() {
    if (!activeForLoopBreaks_.empty()) {
      activeForLoopBreaks_.pop_back();
    }
  };

  size_t iterationCount = 0;
  while (true) {
    setCurrentForLoopBreakRequested(false);

    bool shouldExecuteBody = false;
    std::string stopFailureReason;
    if (endsOnSignal) {
      shouldExecuteBody =
        getForLoopConditionValue(*staticStop, *loopSymbol, loopValue) != false;
    } else if (!evaluateForLoopStopCondition(
          *staticStop,
          *loopSymbol,
          loopValue,
          shouldExecuteBody,
          stopFailureReason)) {
      failureReason = stopFailureReason;
      popBreakContext();
      return false;
    }

    if (!shouldExecuteBody) {
      if (normalExitCallback) {
        normalExitCallback(*loopSymbol, loopValue);
      }
      popBreakContext();
      return true;
    }

    if (iterationCount++ >= kMaxForLoopUnrollIterations) {
      std::ostringstream reason;
      reason << "for-loop unroll iteration limit exceeded (" << kMaxForLoopUnrollIterations
             << ", variable=" << std::string(loopSymbol->name)
             << ", value=" << loopValue;
      if (auto sourceInfo = getSourceInfo(forStmt.sourceRange)) {
        reason << ", source_line=" << sourceInfo->line;
      }
      reason << ")";
      failureReason = reason.str();
      popBreakContext();
      return false;
    }

    activeForLoopConstants_.emplace_back(loopSymbol, loopValue);
    const bool bodyOk = bodyCallback();
    activeForLoopConstants_.pop_back();
    if (!bodyOk) {
      popBreakContext();
      return false;
    }
    if (isCurrentForLoopBreakRequested()) {
      popBreakContext();
      return true;
    }

    if (!applyForLoopStepExpression(
          *forStmt.steps.front(),
          *loopSymbol,
          loopValue,
          failureReason)) {
      popBreakContext();
      return false;
    }
  }
}

// A loop that declares several variables, for instance a counter and an enum
// that walks its values. Slang evaluates the initializers, the stop condition
// and the steps over the variables, which do not exist after the loop.
bool SNLSVConstructorImpl::unrollMultiVariableForLoop(
  const slang::ast::ForLoopStatement& forStmt,
  const std::function<bool()>& bodyCallback,
  std::string& failureReason) const {
  if (!forStmt.stopExpr) {
    failureReason = "unsupported for-loop without stop condition";
    return false;
  }
  slang::ast::EvalContext context(*forStmt.loopVars.front());
  context.pushEmptyFrame();
  for (const auto& [symbol, value] : activeForLoopConstants_) {
    // The variables of the loops around this one.
    const auto& variable = symbol->as<slang::ast::ValueSymbol>();
    const auto& type = variable.getType().getCanonicalType();
    if (!type.isIntegral() || !context.createLocal(&variable, slang::SVInt(
          type.getBitWidth(), static_cast<uint64_t>(value), type.isSigned()))) {
      failureReason = "unsupported type of a for-loop variable"; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
  }
  for (const auto* variable : forStmt.loopVars) {
    const auto* initializer = variable->getInitializer();
    auto value = initializer ? initializer->eval(context) : slang::ConstantValue {};
    if (!value.isInteger() || value.integer().hasUnknown() ||
        !context.createLocal(variable, std::move(value))) {
      failureReason = "unsupported non-constant for-loop initializer for control variable '" +
                      std::string(variable->name) + "'";
      return false;
    }
  }

  const size_t constantsSize = activeForLoopConstants_.size();
  activeForLoopBreaks_.push_back(false);
  const auto guard = slang::ScopeGuard([&]() {
    activeForLoopConstants_.resize(constantsSize);
    activeForLoopBreaks_.pop_back();
  });
  constexpr size_t kMaxForLoopUnrollIterations = 4096;
  for (size_t iteration = 0;; ++iteration) {
    const auto execute = forStmt.stopExpr->eval(context);
    if (!execute) {
      failureReason = "unsupported non-constant for-loop stop expression";
      return false;
    }
    if (!execute.isTrue()) {
      return true;
    }
    if (iteration >= kMaxForLoopUnrollIterations) {
      failureReason = "for-loop unroll iteration limit exceeded (" +
                      std::to_string(kMaxForLoopUnrollIterations) + ")";
      return false;
    }
    activeForLoopConstants_.resize(constantsSize);
    for (const auto* variable : forStmt.loopVars) {
      const auto* value = context.findLocal(variable);
      int64_t number = 0;
      if (!value || !value->isInteger() || !tryGetInt64FromSVInt(value->integer(), number)) {
        failureReason = "unsupported value of for-loop variable '" +
                        std::string(variable->name) + "'";
        return false;
      }
      activeForLoopConstants_.emplace_back(variable, number);
    }
    setCurrentForLoopBreakRequested(false);
    if (!bodyCallback()) {
      return false;
    }
    if (isCurrentForLoopBreakRequested()) {
      return true;
    }
    for (const auto* step : forStmt.steps) {
      if (!step->eval(context)) {
        failureReason = "unsupported for-loop step expression: " + describeExpression(*step);
        return false;
      }
    }
  }
}

void SNLSVConstructorImpl::updateProceduralReplayLoopSymbolFinalValue(
  SNLDesign* design,
  const Symbol& loopSymbol,
  int64_t loopValue,
  const std::unordered_set<const slang::ast::ValueSymbol*>* replaySymbols) {
  if (!design ||
      !activeProceduralReplayEnv_ ||
      !replaySymbols ||
      loopSymbol.kind != SymbolKind::Variable) {
    return; // LCOV_EXCL_LINE
  }

  const auto& valueSymbol = loopSymbol.as<slang::ast::ValueSymbol>();
  if (!replaySymbols->contains(&valueSymbol)) {
    return;
  }

  const auto width = getValueSymbolBitWidth(valueSymbol);
  if (!width || !*width) {
    return; // LCOV_EXCL_LINE
  }

  std::vector<SNLBitNet*> finalBits;
  appendSignedConstantBits(design, loopValue, *width, finalBits);
  (*activeProceduralReplayEnv_)[&valueSymbol] = std::move(finalBits);
}

const Expression* SNLSVConstructorImpl::getTrackedProceduralReplayLHS(const Expression* lhsExpr) const {
  if (!lhsExpr) {
    return nullptr; // LCOV_EXCL_LINE
  }
  const auto* stripped = stripConversions(*lhsExpr);
  if (!stripped) {
    return lhsExpr; // LCOV_EXCL_LINE
  }

  // Replay environments are keyed by the root storage symbol. Nested
  // selections such as `array[i].field[k]` therefore have to replay against
  // the whole `array`, not a selected entry or subfield, otherwise branches
  // can cache incompatible widths for the same symbol.
  const auto getRepresentableRootExpr = [&]() -> const Expression* {
    const auto* rootExpr = getSelectionBaseExpression(*stripped);
    if (!rootExpr ||
        (!getRepresentableExpressionBitWidth(*rootExpr) &&
         !getExpressionBitstreamWidth(*rootExpr))) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return rootExpr;
  };

  const Expression* baseExpr = nullptr;
  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    baseExpr = stripConversions(
      stripped->as<slang::ast::ElementSelectExpression>().value());
    if (const auto* rootExpr = getRepresentableRootExpr()) {
      return rootExpr;
    }
  } else if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    baseExpr = stripConversions(
      stripped->as<slang::ast::RangeSelectExpression>().value());
    if (const auto* rootExpr = getRepresentableRootExpr()) {
      return rootExpr;
    }
  } else if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    baseExpr = stripConversions(
      stripped->as<slang::ast::MemberAccessExpression>().value());
    if (!baseExpr ||
        (!getRepresentableExpressionBitWidth(*baseExpr) &&
         !getExpressionBitstreamWidth(*baseExpr))) {
      return lhsExpr; // LCOV_EXCL_LINE
    }
    if (const auto* rootExpr = getRepresentableRootExpr()) {
      return rootExpr; // LCOV_EXCL_LINE
    }
  } else {
    return lhsExpr; // LCOV_EXCL_LINE
  }

  if (!baseExpr) {
    return lhsExpr; // LCOV_EXCL_LINE
  }
  return getTrackedProceduralReplayLHS(baseExpr);
}

const Expression* SNLSVConstructorImpl::getTrackedAlwaysCombLHS(const Expression* lhsExpr) const {
  return getTrackedProceduralReplayLHS(lhsExpr);
}

const Expression* SNLSVConstructorImpl::getImmediateSelectionBaseExpression(const Expression* expr) const {
  if (!expr) {
    return nullptr; // LCOV_EXCL_LINE
  }
  const auto* stripped = stripConversions(*expr);
  if (!stripped) {
    return nullptr; // LCOV_EXCL_LINE
  }
  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    return stripConversions(
      stripped->as<slang::ast::ElementSelectExpression>().value());
  }
  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    return stripConversions(
      stripped->as<slang::ast::RangeSelectExpression>().value());
  }
  if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    return stripConversions(
      stripped->as<slang::ast::MemberAccessExpression>().value());
  }
  return nullptr;
}

bool SNLSVConstructorImpl::isTrackedSelectionSubLhsOf(
  const Expression* expr,
  const Expression* candidateBase) const {
  if (!expr || !candidateBase) {
    return false;
  }
  for (auto* currentBase = getImmediateSelectionBaseExpression(expr);
       currentBase;
       currentBase = getImmediateSelectionBaseExpression(currentBase)) {
    if (sameLhs(currentBase, candidateBase)) {
      return true;
    }
  }
  return false;
}

void SNLSVConstructorImpl::appendTrackedSelectionLHS(
  const Expression* lhsExpr,
  std::vector<const Expression*>& lhsExpressions) const {
  if (!lhsExpr) {
    return; // LCOV_EXCL_LINE
  }
  bool alreadyPresent = false;
  for (auto it = lhsExpressions.begin(); it != lhsExpressions.end();) {
    const auto* existing = *it;
    if (sameLhs(existing, lhsExpr) ||
        isTrackedSelectionSubLhsOf(lhsExpr, existing)) {
      alreadyPresent = true;
      break;
    }
    if (isTrackedSelectionSubLhsOf(existing, lhsExpr)) {
      it = lhsExpressions.erase(it);
      continue;
    }
    ++it;
  }
  if (!alreadyPresent) {
    lhsExpressions.push_back(lhsExpr);
  }
}

bool SNLSVConstructorImpl::isOutputLikeArgumentDirection(ArgumentDirection direction) const {
  return direction == ArgumentDirection::Out ||
         direction == ArgumentDirection::InOut ||
         direction == ArgumentDirection::Ref;
}

bool SNLSVConstructorImpl::isDPIImport(const slang::ast::SubroutineSymbol& subroutine) const {
  return subroutine.flags.has(slang::ast::MethodFlags::DPIImport);
}

const slang::ast::CallExpression* SNLSVConstructorImpl::getOutputFunctionCallExpression(
  const Statement& stmt,
  const slang::ast::SubroutineSymbol*& subroutine) const {
  subroutine = nullptr;
  const Statement* current = unwrapStatement(stmt);
  if (!current ||
      current->kind != slang::ast::StatementKind::ExpressionStatement) {
    return nullptr;
  }
  const auto& expr = current->as<slang::ast::ExpressionStatement>().expr;
  if (expr.kind != slang::ast::ExpressionKind::Call) {
    return nullptr;
  }
  const auto& callExpr = expr.as<slang::ast::CallExpression>();
  if (callExpr.isSystemCall() || callExpr.subroutine.index() != 0) {
    return nullptr;
  }
  const auto* callSubroutine = std::get<0>(callExpr.subroutine);
  if (!callSubroutine ||
      (callSubroutine->subroutineKind != slang::ast::SubroutineKind::Function &&
       (callSubroutine->subroutineKind != slang::ast::SubroutineKind::Task ||
        callSubroutine->defaultLifetime != slang::ast::VariableLifetime::Automatic))) {
    return nullptr;
  }
  bool hasOutputArg = false;
  for (const auto* formalArg : callSubroutine->getArguments()) {
    if (formalArg && isOutputLikeArgumentDirection(formalArg->direction)) {
      hasOutputArg = true;
      break;
    }
  }
  if (!hasOutputArg) {
    return nullptr;
  }
  subroutine = callSubroutine;
  return &callExpr;
}

bool SNLSVConstructorImpl::appendOutputFunctionCallAssignedLHSExpressions(
  const Statement& stmt,
  std::vector<const Expression*>& lhsExpressions,
  bool trackAlwaysCombDynamicLHS,
  bool trackSequentialFallbackLHS,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  const slang::ast::SubroutineSymbol* subroutine = nullptr;
  const auto* callExpr = getOutputFunctionCallExpression(stmt, subroutine);
  if (!callExpr || !subroutine) {
    return false;
  }

  auto formalArgs = subroutine->getArguments();
  auto callArgs = callExpr->arguments();
  if (formalArgs.size() != callArgs.size()) {
    return false; // LCOV_EXCL_LINE
  }
  for (size_t i = 0; i < formalArgs.size(); ++i) {
    const auto* formalArg = formalArgs[i];
    const auto* callArg = callArgs[i];
    if (!formalArg || !callArg ||
        !isOutputLikeArgumentDirection(formalArg->direction)) {
      continue;
    }
    const Expression* lhsExpr = stripConnectionLValueArgConversions(*callArg, true);
    if (trackAlwaysCombDynamicLHS) {
      lhsExpr = getTrackedAlwaysCombLHS(lhsExpr);
    } else if (trackSequentialFallbackLHS) {
      lhsExpr = getTrackedSequentialFallbackLHS(lhsExpr);
    }
    if (shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
      continue; // LCOV_EXCL_LINE
    }
    if (trackAlwaysCombDynamicLHS && lhsExpr) {
      const slang::ast::ValueSymbol* autoSym = nullptr;
      if (tryGetRootValueSymbolReference(*lhsExpr, autoSym) &&
          autoSym &&
          isAutomaticVariable(*autoSym) &&
          (activeInlinedCallSubroutines_.empty() ||
           autoSym != activeInlinedCallSubroutines_.back()->returnValVar)) {
        continue;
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
  }
  return true;
}

bool SNLSVConstructorImpl::isSequentialFallbackBaseTrackingSuppressed(const Expression& expr) const {
  if (!suppressedSequentialFallbackBaseTrackingSymbols_) {
    return false;
  }
  const slang::ast::ValueSymbol* rootSymbol = nullptr;
  return tryGetRootValueSymbolReference(expr, rootSymbol) &&
         rootSymbol &&
         suppressedSequentialFallbackBaseTrackingSymbols_->contains(rootSymbol);
}

bool SNLSVConstructorImpl::isStaticFixedUnpackedArraySelection(const Expression& expr) const {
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
    return false;
  }

  const auto canEvalSelection = [&]() {
    const auto* evalSymbol = getConstantEvalSymbol(*stripped);
    if (!evalSymbol) {
      return false; // LCOV_EXCL_LINE: static selections generally expose constants directly.
    }
    slang::ast::EvalContext evalContext(*evalSymbol);
    const auto selectedRange = stripped->evalSelector(evalContext, true);
    return selectedRange && selectedRange->width() > 0;
  };

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    if (isActiveForLoopVariableExpr(elementExpr.selector())) {
      return false;
    }
    int32_t selectedIndex = 0;
    return getConstantInt32(elementExpr.selector(), selectedIndex) ||
           canEvalSelection();
  }

  // LCOV_EXCL_START
  // Fixed unpacked range selections here preserve a legal sequential
  // fallback LHS. Current coverage reaches the element-select path; the
  // range path is equivalent after the static selector checks.
  const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
  if (isActiveForLoopVariableExpr(rangeExpr.left()) ||
      isActiveForLoopVariableExpr(rangeExpr.right())) {
    return false;
  }
  int32_t left = 0;
  int32_t right = 0;
  return (getConstantInt32(rangeExpr.left(), left) &&
          getConstantInt32(rangeExpr.right(), right)) ||
         canEvalSelection();
  // LCOV_EXCL_STOP
}

bool SNLSVConstructorImpl::isStaticFixedPackedArraySelection(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped ||
      stripped->kind != slang::ast::ExpressionKind::ElementSelect) {
    return false;
  }

  const Expression* baseExpr = getSelectionBaseExpression(*stripped);
  if (!baseExpr) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& baseType = baseExpr->type->getCanonicalType();
  if (baseType.isUnpackedArray() || !baseType.hasFixedRange()) {
    return false;
  }
  const auto* elementType = baseType.getArrayElementType();
  if (!elementType || !elementType->getCanonicalType().isBitstreamType()) {
    return false; // LCOV_EXCL_LINE: fixed packed arrays expose bitstream element types.
  }

  const auto canEvalSelection = [&]() {
    // LCOV_EXCL_START
    // Constant packed selections normally take the getConstantInt32 path.
    // Keep evalSelector as a fallback for wrapped constant expressions.
    const auto* evalSymbol = getConstantEvalSymbol(*stripped);
    if (!evalSymbol) {
      return false; // LCOV_EXCL_LINE: static selections generally expose constants directly.
    }
    slang::ast::EvalContext evalContext(*evalSymbol);
    const auto selectedRange = stripped->evalSelector(evalContext, true);
    return selectedRange && selectedRange->width() > 0;
  };
  // LCOV_EXCL_STOP

  const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
  if (isActiveForLoopVariableExpr(elementExpr.selector())) {
    return false;
  }
  const auto elementWidth = elementType->getCanonicalType().getBitstreamWidth();
  if (elementWidth <= 1 &&
      !getConstantEvalSymbol(elementExpr.selector())) {
    return false;
  }
  int32_t selectedIndex = 0;
  return getConstantInt32(elementExpr.selector(), selectedIndex) ||
         canEvalSelection(); // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::isStaticFixedPackedRangeSelection(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped ||
      stripped->kind != slang::ast::ExpressionKind::RangeSelect) {
    return false;
  }

  const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
  const auto* valueExpr = stripConversions(rangeExpr.value());
  if (!valueExpr) {
    return false; // LCOV_EXCL_LINE
  }

  const auto& valueType = valueExpr->type->getCanonicalType();
  if (valueType.isUnpackedArray() || !valueType.hasFixedRange()) {
    return false; // LCOV_EXCL_LINE
  }
  const bool isNestedSelection =
    valueExpr->kind == slang::ast::ExpressionKind::ElementSelect ||
    valueExpr->kind == slang::ast::ExpressionKind::RangeSelect ||
    valueExpr->kind == slang::ast::ExpressionKind::MemberAccess;
  if (!isNestedSelection) {
    return false;
  }
  if (!getRepresentableExpressionBitWidth(*stripped)) {
    return false; // LCOV_EXCL_LINE
  }

  // Keep concrete packed slices under another selection as their own LHS.
  // This lets the sequential fallback recognize `q[0][31:0]` as a
  // sub-write of a reset target like `q[0]`. Top-level vector slices such
  // as `y[3:1]` still collapse to `y`, preserving existing last-write-wins
  // handling for overlapping ranges.
  int32_t left = 0;
  int32_t right = 0;
  switch (rangeExpr.getSelectionKind()) {
    case slang::ast::RangeSelectionKind::Simple:
      return !isActiveForLoopVariableExpr(rangeExpr.left()) &&
             !isActiveForLoopVariableExpr(rangeExpr.right()) &&
             getConstantInt32(rangeExpr.left(), left) &&
             getConstantInt32(rangeExpr.right(), right);
    // LCOV_EXCL_START
    case slang::ast::RangeSelectionKind::IndexedUp:
    case slang::ast::RangeSelectionKind::IndexedDown:
      return !isActiveForLoopVariableExpr(rangeExpr.left()) &&
             !isActiveForLoopVariableExpr(rangeExpr.right()) &&
             getConstantInt32(rangeExpr.left(), left) &&
             getConstantInt32(rangeExpr.right(), right) &&
             right > 0;
    // LCOV_EXCL_STOP
  }
  return false; // LCOV_EXCL_LINE
}

const Expression* SNLSVConstructorImpl::getTrackedSequentialFallbackLHS(const Expression* lhsExpr) const {
  if (!lhsExpr) {
    return nullptr; // LCOV_EXCL_LINE
  }
  const auto* stripped = stripConversions(*lhsExpr);
  if (!stripped) {
    return lhsExpr; // LCOV_EXCL_LINE
  }

  if (isStaticFixedUnpackedArraySelection(*stripped)) {
    return lhsExpr;
  }
  if (isStaticFixedPackedArraySelection(*stripped)) {
    return lhsExpr;
  }
  if (isStaticFixedPackedRangeSelection(*stripped)) {
    return lhsExpr;
  }

  const Expression* baseExpr = stripped;
  bool sawTrackedSelection = false;
  while (baseExpr) {
    if (baseExpr->kind == slang::ast::ExpressionKind::ElementSelect) {
      const auto& elementExpr = baseExpr->as<slang::ast::ElementSelectExpression>();
      if (isActiveForLoopVariableExpr(elementExpr.selector())) {
        sawTrackedSelection = true; // LCOV_EXCL_LINE
      } else {
        int32_t selectorValue = 0;
        if (!getConstantInt32(elementExpr.selector(), selectorValue)) {
          sawTrackedSelection = true; // LCOV_EXCL_LINE
        }
      }
      baseExpr = stripConversions(elementExpr.value());
      continue;
    }
    if (baseExpr->kind == slang::ast::ExpressionKind::RangeSelect) {
      const auto& rangeExpr = baseExpr->as<slang::ast::RangeSelectExpression>();
      if (isActiveForLoopVariableExpr(rangeExpr.left()) ||
          isActiveForLoopVariableExpr(rangeExpr.right())) {
        sawTrackedSelection = true; // LCOV_EXCL_LINE
      } else { // LCOV_EXCL_LINE
        int32_t left = 0;
        int32_t right = 0;
        if (!getConstantInt32(rangeExpr.left(), left) ||
            !getConstantInt32(rangeExpr.right(), right)) { // LCOV_EXCL_LINE
          sawTrackedSelection = true; // LCOV_EXCL_LINE
        }
      }
      baseExpr = stripConversions(rangeExpr.value());
      continue;
    }
    if (baseExpr->kind == slang::ast::ExpressionKind::MemberAccess) {
      baseExpr = stripConversions(baseExpr->as<slang::ast::MemberAccessExpression>().value());
      continue;
    }
    break;
  }

  if (sawTrackedSelection && baseExpr &&
      (slang::ast::ValueExpressionBase::isKind(baseExpr->kind) ||
       baseExpr->kind == slang::ast::ExpressionKind::MemberAccess)) {
    if (isSequentialFallbackBaseTrackingSuppressed(*baseExpr)) {
      return lhsExpr; // LCOV_EXCL_LINE
    }
    return baseExpr; // LCOV_EXCL_LINE
  }
  const auto* trackedLhs = getTrackedProceduralReplayLHS(lhsExpr);
  if (trackedLhs != lhsExpr &&
      trackedLhs &&
      isSequentialFallbackBaseTrackingSuppressed(*trackedLhs)) {
    return lhsExpr; // LCOV_EXCL_LINE
  }
  return trackedLhs; // LCOV_EXCL_LINE
}

void SNLSVConstructorImpl::collectSequentialFallbackBaseTrackingSuppressedSymbols(
  const Statement& stmt,
  std::unordered_set<const slang::ast::ValueSymbol*>& symbols) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current ||
      isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    return;
  }

  if (current->kind == slang::ast::StatementKind::Block) {
    // LCOV_EXCL_START
    // unwrapStatement() already collapses the procedural block forms
    // emitted by current Slang parser-backed flows before this helper is
    // reached. Retain the recursion only as a defensive fallback if that
    // AST shape changes in the future.
    collectSequentialFallbackBaseTrackingSuppressedSymbols(
      current->as<slang::ast::BlockStatement>().body,
      symbols);
    return;
    // LCOV_EXCL_STOP
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      collectSequentialFallbackBaseTrackingSuppressedSymbols(*item, symbols);
    }
    return;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    collectSequentialFallbackBaseTrackingSuppressedSymbols(condStmt.ifTrue, symbols);
    if (condStmt.ifFalse) {
      collectSequentialFallbackBaseTrackingSuppressedSymbols(*condStmt.ifFalse, symbols);
    }
    return;
  }

  if (current->kind == slang::ast::StatementKind::ForLoop) {
    const auto& forStmt = current->as<slang::ast::ForLoopStatement>();
    collectSequentialFallbackBaseTrackingSuppressedSymbols(forStmt.body, symbols);
    return;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action) ||
      !lhsExpr ||
      !action.rhs ||
      action.stepDelta != 0 ||
      action.compoundOp) {
    return;
  }

  const slang::ast::ValueSymbol* lhsSymbol = nullptr;
  const slang::ast::ValueSymbol* rhsSymbol = nullptr;
  if (!tryGetValueSymbolReference(*lhsExpr, lhsSymbol) ||
      !tryGetValueSymbolReference(*action.rhs, rhsSymbol) ||
      !lhsSymbol ||
      !rhsSymbol) {
    return;
  }

  NLDB0::MemorySignature lhsSignature;
  NLDB0::MemorySignature rhsSignature;
  if (!getSupportedMemorySignature(lhsSymbol->getType(), lhsSignature) ||
      !getSupportedMemorySignature(rhsSymbol->getType(), rhsSignature) ||
      !(lhsSignature == rhsSignature)) {
    return;
  }

  const auto& lhsCanonical = lhsSymbol->getType().getCanonicalType();
  const auto* lhsElementType = lhsCanonical.getArrayElementType();
  if (!lhsElementType ||
      !lhsElementType->getCanonicalType().isIntegral()) {
    return;
  }

  symbols.insert(lhsSymbol);
}

size_t SNLSVConstructorImpl::hashCombine(size_t seed, size_t value) {
  return seed ^ (value + 0x9e3779b9 + (seed << 6) + (seed >> 2));
}

SNLBitNet* SNLSVConstructorImpl::buildSelectorEqualsIndexBit(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& selectorBits,
  int32_t index,
  const std::optional<slang::SourceRange>& sourceRange,
  bool signExtendIndex) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  SNLBitNet* equalsIndexBit = const1;
  // Decode the shared upper index bits first so candidates can reuse the
  // same prefix through the gate cache.
  for (size_t remaining = selectorBits.size(); remaining > 0; --remaining) {
    const auto bitIndex = remaining - 1;
    const bool indexOne =
      bitIndex < 32 ? ((static_cast<uint32_t>(index) >> bitIndex) & 1U) != 0U
                    : signExtendIndex && index < 0;
    auto* selectorBit = selectorBits[bitIndex];
    auto* expectedBit = indexOne ? const1 : const0;

    SNLBitNet* bitEquals = nullptr;
    if (selectorBit == expectedBit) {
      bitEquals = const1;
    } else if (selectorBit == (indexOne ? const0 : const1)) {
      bitEquals = const0;
    } else {
      bitEquals = getSingleBitNet(createBinaryGate(
        design,
        NLDB0::GateType(NLDB0::GateType::Xnor),
        selectorBit,
        expectedBit,
        nullptr,
        sourceRange));
      if (!bitEquals) {
        return nullptr; // LCOV_EXCL_LINE
      }
    }

    if (equalsIndexBit == const0 || bitEquals == const0) {
      equalsIndexBit = const0;
      break;
    }
    if (equalsIndexBit == const1) {
      equalsIndexBit = bitEquals;
      continue;
    }
    if (bitEquals == const1) {
      continue;
    }

    equalsIndexBit = getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::And),
      equalsIndexBit,
      bitEquals,
      nullptr,
      sourceRange));
    if (!equalsIndexBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
  }

  return equalsIndexBit;
}

SNLBitNet* SNLSVConstructorImpl::buildBitVectorEqualityBit(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& leftBits,
  const std::vector<SNLBitNet*>& rightBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (leftBits.size() != rightBits.size() || leftBits.empty()) {
    return nullptr; // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true)); // LCOV_EXCL_LINE
  SNLBitNet* equalsBit = const1;
  for (size_t bitIndex = 0; bitIndex < leftBits.size(); ++bitIndex) {
    auto* leftBit = leftBits[bitIndex];
    auto* rightBit = rightBits[bitIndex];
    if (!leftBit || !rightBit) {
      return nullptr; // LCOV_EXCL_LINE
    }

    SNLBitNet* bitEquals = nullptr;
    if (leftBit == rightBit) { // LCOV_EXCL_LINE
      bitEquals = const1; // LCOV_EXCL_LINE
    } else if ((leftBit == const0 && rightBit == const1) || // LCOV_EXCL_LINE
               (leftBit == const1 && rightBit == const0)) { // LCOV_EXCL_LINE
      bitEquals = const0; // LCOV_EXCL_LINE
    } else { // LCOV_EXCL_LINE
      auto* xnorBit = SNLScalarNet::create(design);
      annotateSourceInfo(xnorBit, sourceRange); // LCOV_EXCL_LINE
      bitEquals = getSingleBitNet(createBinaryGate( // LCOV_EXCL_LINE
        design,
        NLDB0::GateType(NLDB0::GateType::Xnor),
        leftBit,
        rightBit,
        xnorBit,
        sourceRange));
      if (!bitEquals) {
        return nullptr; // LCOV_EXCL_LINE
      }
    }

    if (equalsBit == const0 || bitEquals == const0) {
      equalsBit = const0; // LCOV_EXCL_LINE
      break; // LCOV_EXCL_LINE
    }
    if (equalsBit == const1) {
      equalsBit = bitEquals; // LCOV_EXCL_LINE
      continue; // LCOV_EXCL_LINE
    }
    if (bitEquals == const1) {
      continue; // LCOV_EXCL_LINE
    }

    auto* andBit = SNLScalarNet::create(design);
    annotateSourceInfo(andBit, sourceRange); // LCOV_EXCL_LINE
    equalsBit = getSingleBitNet(createBinaryGate(
      design,
      NLDB0::GateType(NLDB0::GateType::And),
      equalsBit,
      bitEquals,
      andBit,
      sourceRange));
    if (!equalsBit) {
      return nullptr; // LCOV_EXCL_LINE
    }
  }

  return equalsBit;
}

bool SNLSVConstructorImpl::extractSameLHSFinalAssignment(
  const Statement& stmt,
  const Expression*& lhs,
  AssignAction& action) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }

  const Expression* directLhs = nullptr;
  AssignAction directAction;
  if (extractAssignment(*current, directLhs, directAction)) {
    lhs = directLhs;
    action = directAction;
    return true;
  }

  if (current->kind != slang::ast::StatementKind::List) {
    return false;
  }

  const Expression* branchLhs = nullptr;
  AssignAction finalAction;
  bool sawAssignment = false;
  for (const auto* item : current->as<slang::ast::StatementList>().list) {
    if (!item) {
      continue; // LCOV_EXCL_LINE
    }

    const Expression* itemLhs = nullptr;
    AssignAction itemAction;
    if (extractSameLHSFinalAssignment(*item, itemLhs, itemAction)) {
      if (!branchLhs) {
        branchLhs = itemLhs;
      } else if (!sameLhs(itemLhs, branchLhs)) {
        return false;
      }
      finalAction = itemAction;
      sawAssignment = true;
      continue;
    }

    if (isIgnorableSequentialStatementTree(*item)) {
      continue;
    }
    return false;
  }

  if (!sawAssignment) {
    return false;
  }
  lhs = branchLhs;
  action = finalAction;
  return true;
}

bool SNLSVConstructorImpl::hasDynamicLHSSelection(const Expression& expr) const {
  const auto* current = stripConversions(expr);
  while (current) {
    if (current->kind == slang::ast::ExpressionKind::ElementSelect) {
      const auto& select = current->as<slang::ast::ElementSelectExpression>();
      int32_t index = 0;
      if (!getConstantInt32(select.selector(), index)) {
        return true;
      }
      current = stripConversions(select.value());
    } else if (current->kind == slang::ast::ExpressionKind::RangeSelect) {
      const auto& select = current->as<slang::ast::RangeSelectExpression>();
      int32_t left = 0;
      int32_t right = 0;
      if (!getConstantInt32(select.left(), left) ||
          !getConstantInt32(select.right(), right)) {
        return true;
      }
      current = stripConversions(select.value());
    } else if (current->kind == slang::ast::ExpressionKind::MemberAccess) {
      current = stripConversions(current->as<slang::ast::MemberAccessExpression>().value());
    } else {
      break;
    }
  }
  return false;
}

bool SNLSVConstructorImpl::extractAlwaysFFChain(const Statement& stmt, AlwaysFFChain& chain) const {
  auto current = unwrapStatement(stmt);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }
  if (current->kind != slang::ast::StatementKind::Conditional) {
    const Expression* lhs = nullptr;
    AssignAction action;
    if (!extractSameLHSFinalAssignment(*current, lhs, action)) {
      return false;
    }
    const auto* strippedLHS = lhs ? stripConversions(*lhs) : nullptr;
    if (!strippedLHS ||
        strippedLHS->kind != slang::ast::ExpressionKind::NamedValue) {
      return false;
    }
    if (!getIntegralExpressionBitWidth(*strippedLHS)) {
      return false;
    }
    chain.lhs = lhs;
    chain.defaultAction = action;
    chain.hasDefault = true;
    return true;
  }
  const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
  if (condStmt.conditions.size() != 1) {
    return false; // LCOV_EXCL_LINE
  }
  const Expression* lhs = nullptr;
  AssignAction resetAction;
  if (!extractSameLHSFinalAssignment(condStmt.ifTrue, lhs, resetAction)) {
    return false;
  }
  // A dynamic select is an update of the underlying storage, not a
  // register whose Q can drive the selected read expression. Replay the
  // block against its storage base to decode and merge partial writes.
  if (isConcatenationExpression(lhs) || (lhs && hasDynamicLHSSelection(*lhs))) {
    return false;
  }
  chain.lhs = lhs;
  chain.resetCond = condStmt.conditions[0].expr;
  chain.resetAction = resetAction;

  if (!condStmt.ifFalse) {
    return true;
  }

  const Statement* falseStmt = unwrapStatement(*condStmt.ifFalse);
  if (!falseStmt) {
    return true; // LCOV_EXCL_LINE
  }

  if (falseStmt->kind == slang::ast::StatementKind::Conditional) {
    const auto& enableStmt = falseStmt->as<slang::ast::ConditionalStatement>();
    if (enableStmt.conditions.size() != 1) {
      return false; // LCOV_EXCL_LINE
    }
    const Expression* enableLhs = nullptr;
    AssignAction enableAction;
    if (!extractSameLHSFinalAssignment(enableStmt.ifTrue, enableLhs, enableAction)) {
      return false;
    }
    if (!sameLhs(enableLhs, chain.lhs)) {
      return false;
    }
    chain.enableCond = enableStmt.conditions[0].expr;
    chain.enableAction = enableAction;

    if (enableStmt.ifFalse) {
      const Expression* defaultLhs = nullptr;
      AssignAction defaultAction;
      if (!extractSameLHSFinalAssignment(
            *enableStmt.ifFalse,
            defaultLhs,
            defaultAction)) {
        return false;
      }
      if (!sameLhs(defaultLhs, chain.lhs)) {
        return false;
      }
      chain.defaultAction = defaultAction;
      chain.hasDefault = true;
    }
    return true;
  }

  const Expression* defaultLhs = nullptr;
  AssignAction defaultAction;
  if (!extractSameLHSFinalAssignment(*falseStmt, defaultLhs, defaultAction)) {
    return false;
  }
  if (!sameLhs(defaultLhs, chain.lhs)) {
    return false;
  }
  chain.defaultAction = defaultAction;
  chain.hasDefault = true;
  return true;
}

bool SNLSVConstructorImpl::lowerIndependentLatchWrites(
  SNLDesign* design,
  const Statement& stmt,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string& failureReason,
  const std::unordered_set<SNLBitNet*>* retainedBits,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) {
  struct BitWrite {
    SNLBitNet* output;
    SNLBitNet* data;
    SNLBitNet* enable;
  };
  std::vector<BitWrite> writes;
  std::unordered_map<SNLBitNet*, size_t> writeIndices;
  std::unordered_set<const slang::ast::ValueSymbol*> readSymbols;
  std::unordered_set<const slang::ast::ValueSymbol*> writtenSymbols;
  std::unordered_set<const slang::ast::ValueSymbol*> loopVariables;
  std::unordered_map<const slang::ast::ValueSymbol*, ProceduralAssignmentScheduling> scheduling;
  // The combinational storage path replays blocking values in program order.
  // Physical nets are the incoming values; guarded writes replace only the
  // selected bits. Pre-seeding avoids treating an absent branch as don't-care.
  ProceduralReplayEnv replayEnv;
  std::unordered_set<const slang::ast::ValueSymbol*> automaticLocals;
  std::unordered_map<SNLBitNet*, std::pair<const slang::ast::ValueSymbol*, size_t>> replayOffsets;
  if (retainedBits) {
    std::vector<const Expression*> targets;
    if (!collectAssignedLHSExpressions(stmt, targets, &failureReason, true, false, ignoredSymbols)) return false;
    for (const auto* target : targets) {
      const slang::ast::ValueSymbol* symbol = nullptr;
      std::vector<SNLBitNet*> bits;
      if (!tryGetRootValueSymbolReference(*target, symbol) ||
          !getRepresentableTypeBitWidth(symbol->getType()) ||
          !resolveAssignmentLHSBits(design, *target, bits, &failureReason, true)) {
        failureReason = "latch replay requires fixed representable storage targets";
        return false;
      }
      replayEnv[symbol] = bits;
      for (size_t bit = 0; bit < bits.size(); ++bit) replayOffsets[bits[bit]] = {symbol, bit};
    }
  }
  auto* savedEnv = activeProceduralReplayEnv_;
  if (retainedBits) activeProceduralReplayEnv_ = &replayEnv;
  const auto replayGuard = slang::ScopeGuard([&]() { activeProceduralReplayEnv_ = savedEnv; });
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto mux = [&](SNLBitNet* select, SNLBitNet* low, SNLBitNet* high) -> SNLBitNet* {
    if (select == const0 || low == high) {
      return low;
    }
    if (select == const1) {
      return high;
    }
    std::vector<SNLBitNet*> result;
    if (!createMux2Instance(design, select, {low}, {high}, result,
                            sourceRange, nullptr, true) || result.size() != 1) {
      // Canonical mux construction with validated one-bit nets cannot fail.
      // LCOV_EXCL_START
      return nullptr;
      // LCOV_EXCL_STOP
    }
    return result.front();
  };
  auto collectReads = [&](const Expression& expression) {
    bool supported = true;
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::ValueExpressionBase& value) {
        readSymbols.insert(&value.symbol);
      },
      [&](auto& visitor, const slang::ast::CallExpression& call) {
        // Blocking replay can reuse the normal expression lowering for pure
        // calls. Output arguments and other effects still require scheduling.
        if (!retainedBits || !isPureProceduralValue(call)) supported = false;
        else visitor.visitDefault(call);
      },
      [&](auto&, const slang::ast::AssignmentExpression&) { supported = false; },
      [&](auto& visitor, const slang::ast::UnaryExpression& unary) {
        using Op = slang::ast::UnaryOperator;
        if (unary.op == Op::Preincrement || unary.op == Op::Postincrement ||
            unary.op == Op::Predecrement || unary.op == Op::Postdecrement) {
          supported = false;
        } else {
          visitor.visitDefault(unary);
        }
      });
    expression.visit(visitor);
    if (!supported) {
      failureReason = "calls and expression side effects in independent latch writes are unsupported: " +
        describeExpression(expression);
      if (const auto info = getSourceInfo(getSourceRange(expression))) {
        failureReason += " at " + info->file + ":" + std::to_string(info->line);
      }
    }
    return supported;
  };
  auto mergeReplay = [&](ProceduralReplayEnv& low, const ProceduralReplayEnv& high,
                         SNLBitNet* select) {
    std::unordered_set<const slang::ast::ValueSymbol*> symbols;
    for (const auto& [symbol, bits] : low) symbols.insert(symbol);
    for (const auto* symbol : symbolsInDeclarationOrder(symbols)) {
      const auto found = high.find(symbol);
      if (found == high.end()) continue;
      auto& bits = low.at(symbol);
      for (size_t bit = 0; bit < bits.size(); ++bit) {
        bits[bit] = mux(select, bits[bit], found->second[bit]);
        if (!bits[bit]) return false;
      }
    }
    return true;
  };
  std::function<bool(const Statement&, SNLBitNet*)> visit;
  // The paths that have left the loop by a `break` or its condition, and those
  // that have left the turn by a `continue` (IEEE 1800-2017, 12.8): the
  // statements that follow run on the others only, as a jump is a guard in
  // D. Kroening, P. Schrammel, M. Tautschnig, "CBMC: The C Bounded Model
  // Checker", arXiv 2302.02384, 5.2.
  auto* broken = const0;
  auto* continued = const0;
  const auto visitLive = [&](const Statement& statement, SNLBitNet* guard) {
    auto* left = mux(broken, continued, const1);
    if (left == const0) return visit(statement, guard);
    if (!left || left == const1) return left != nullptr;
    const auto incoming = replayEnv;
    auto* const incomingBroken = std::exchange(broken, const0);
    auto* const incomingContinued = std::exchange(continued, const0);
    if (!visit(statement, mux(left, guard, const0))) return false;
    broken = mux(left, broken, incomingBroken);
    continued = mux(left, continued, incomingContinued);
    return broken && continued && mergeReplay(replayEnv, incoming, left);
  };
  visit = [&](const Statement& statement, SNLBitNet* guard) -> bool {
    const auto* current = unwrapStatement(statement);
    if (!current || guard == const0 || current->kind == slang::ast::StatementKind::Empty) {
      return true;
    }
    if (current->kind == slang::ast::StatementKind::Break ||
        current->kind == slang::ast::StatementKind::Continue) {
      (current->kind == slang::ast::StatementKind::Break ? broken : continued) = const1;
      return true;
    }
    // Kept as a formal property, whose reader says whether it can be checked.
    if (options_.preserveAssertions &&
        (current->kind == slang::ast::StatementKind::ConcurrentAssertion ||
         current->kind == slang::ast::StatementKind::ImmediateAssertion ||
         current->kind == slang::ast::StatementKind::ProceduralChecker)) return true;
    if (current->kind == slang::ast::StatementKind::List) {
      const auto& list = current->as<slang::ast::StatementList>().list;
      for (const auto* item : list) {
        const auto* child = item ? unwrapStatement(*item) : nullptr;
        if (child && child->kind == slang::ast::StatementKind::ForLoop) {
          for (const auto* variable : child->as<slang::ast::ForLoopStatement>().loopVars) {
            loopVariables.insert(variable);
          }
        }
      }
      for (const auto* item : list) {
        if (item && !visitLive(*item, guard)) {
          return false;
        }
      }
      return true;
    }
    if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
      const auto& variable = current->as<slang::ast::VariableDeclStatement>().symbol;
      if (loopVariables.contains(&variable) ||
          (ignoredSymbols && ignoredSymbols->contains(&variable))) return true;
      if (retainedBits) {
        if (variable.lifetime == slang::ast::VariableLifetime::Automatic) {
          const auto& type = variable.getType();
          const auto width = getRepresentableTypeBitWidth(type);
          std::vector<SNLBitNet*> initial;
          const auto* initializer = variable.getInitializer();
          if (initializer && !collectReads(*initializer)) return false;
          if (!width || (initializer
                ? !resolveExpressionBits(design, *initializer, *width, initial)
                : !resolveUnpackedConstantBits(design, type.getDefaultValue(), type, *width, initial))) {
            failureReason = "unable to initialize automatic local in latch replay";
            return false;
          }
          replayEnv[&variable] = std::move(initial);
          automaticLocals.insert(&variable);
          return true;
        }
        if (!variable.getInitializer()) return true;
      }
    }
    if (isLoopStatement(*current)) {
      const auto& loop = *current;
      if (isLoopWithoutIndex(loop)) {
        failureReason = "`while`, `do`, `repeat` or `forever` loop in a block that models latches";
        return false;
      }
      const auto* forLoop = loop.kind == slang::ast::StatementKind::ForLoop
        ? &loop.as<slang::ast::ForLoopStatement>() : nullptr;
      if (forLoop && forLoop->loopVars.empty() && loopExitsOnSignal(loop)) {
        failureReason = "loop that ends on a signal and has its index declared outside it";
        return false;
      }
      const bool unrolled = unrollStaticLoopStatement(loop, [&]() {
        if (forLoop && forLoop->loopVars.size() == 1 && !getForLoopConditionValue(
              *forLoop->stopExpr, *activeForLoopConstants_.back().first,
              activeForLoopConstants_.back().second)) {
          if (!collectReads(*forLoop->stopExpr)) return false;
          auto* more = resolveCombinationalConditionNet(design, *forLoop->stopExpr, &failureReason);
          if (!more) return false;
          broken = mux(more, const1, broken);
        }
        continued = const0;
        if (!broken || !visitLive(getStaticLoopBody(loop), guard)) return false;
        if (broken == const1) requestCurrentForLoopBreak();
        return true;
      }, failureReason, {}, true);
      broken = continued = const0;
      return unrolled;
    }
    if (current->kind == slang::ast::StatementKind::Conditional) {
      const auto& conditional = current->as<slang::ast::ConditionalStatement>();
      if (conditional.conditions.size() != 1 || !conditional.conditions[0].expr ||
          conditional.conditions[0].pattern) {
        failureReason = "unsupported condition in independent latch writes";
        return false;
      }
      const auto& condition = *conditional.conditions[0].expr;
      if (!collectReads(condition)) {
        return false;
      }
      auto* select = resolveCombinationalConditionNet(design, condition, &failureReason);
      if (!select) {
        return false;
      }
      auto* trueGuard = mux(select, const0, guard);
      auto* falseGuard = mux(select, guard, const0);
      if (!trueGuard || !falseGuard) return false;
      // Each branch observes its own blocking writes without the outer
      // guard. Merge only when leaving the branch; otherwise unreachable
      // retained values can create false feedback between assigned bits.
      const auto incoming = replayEnv;
      if (!visit(conditional.ifTrue, trueGuard)) return false;
      const auto trueValues = std::move(replayEnv);
      auto* const trueBroken = std::exchange(broken, const0);
      auto* const trueContinued = std::exchange(continued, const0);
      replayEnv = incoming;
      if (conditional.ifFalse && !visit(*conditional.ifFalse, falseGuard)) return false;
      const auto falseValues = std::move(replayEnv);
      broken = mux(select, broken, trueBroken);
      continued = mux(select, continued, trueContinued);
      replayEnv = incoming;
      return broken && continued && mergeReplay(replayEnv, falseValues, const1) &&
        mergeReplay(replayEnv, trueValues, select);
    }
    if (current->kind == slang::ast::StatementKind::Case) {
      const auto& caseStmt = current->as<slang::ast::CaseStatement>();
      if (!collectReads(caseStmt.expr)) return false;
      // Freeze all matches before visiting any arm: arm writes must not
      // change the selector used for later arms of the same case.
      std::vector<SNLBitNet*> matches;
      for (const auto& item : caseStmt.items) {
        for (const auto* expression : item.expressions) {
          if (!collectReads(*expression)) return false;
        }
        auto* match = buildCaseItemMatchBit(design, caseStmt.expr, caseStmt, item, failureReason);
        if (!match) return false;
        matches.push_back(match);
      }
      const auto incoming = replayEnv;
      auto merged = incoming;
      auto* mergedBroken = const0;
      auto* mergedContinued = const0;
      const auto mergeExits = [&](SNLBitNet* selected) {
        mergedBroken = mux(selected, mergedBroken, std::exchange(broken, const0));
        mergedContinued = mux(selected, mergedContinued, std::exchange(continued, const0));
        return mergedBroken && mergedContinued;
      };
      auto* remaining = const1;
      size_t index = 0;
      for (const auto& item : caseStmt.items) {
        auto* selected = mux(matches[index], const0, remaining);
        remaining = mux(matches[index++], remaining, const0);
        auto* selectedGuard = selected ? mux(selected, const0, guard) : nullptr;
        replayEnv = incoming;
        if (!selectedGuard || !remaining || !visit(*item.stmt, selectedGuard) ||
            !mergeExits(selected) || !mergeReplay(merged, replayEnv, selected)) return false;
      }
      if (caseStmt.defaultCase) {
        replayEnv = incoming;
        auto* defaultGuard = mux(remaining, const0, guard);
        if (!defaultGuard || !visit(*caseStmt.defaultCase, defaultGuard) ||
            !mergeExits(remaining) || !mergeReplay(merged, replayEnv, remaining)) return false;
      }
      broken = mergedBroken;
      continued = mergedContinued;
      replayEnv = std::move(merged);
      return true;
    }
    const Expression* lhs = nullptr;
    AssignAction action;
    if (!extractAssignment(*current, lhs, action) || !action.rhs ||
        (!retainedBits && assignmentActionRequiresCurrentBits(action))) {
      failureReason = "unsupported statement in independent latch writes: " + std::string(toString(current->kind));
      if (const auto info = getSourceInfo(getSourceRange(*current))) {
        failureReason += " at " + info->file + ":" + std::to_string(info->line);
      }
      return false;
    }
    if (shouldIgnoreTrackedLHS(lhs, ignoredSymbols)) return true;
    const auto& assignment = current->as<slang::ast::ExpressionStatement>().expr;
    if (assignment.kind == slang::ast::ExpressionKind::Assignment &&
        assignment.as<slang::ast::AssignmentExpression>().timingControl) {
      failureReason = "timed independent latch writes are unsupported";
      return false;
    }
    if (retainedBits && !isConcatenationExpression(lhs)) {
      const auto* root = getTrackedAlwaysCombLHS(lhs);
      const slang::ast::ValueSymbol* symbol = nullptr;
      if (!root || !tryGetRootValueSymbolReference(*root, symbol) ||
          !replayEnv.contains(symbol)) {
        failureReason = "unable to resolve latch replay storage root";
        return false;
      }
      if (scheduling.contains(symbol) && scheduling.at(symbol) != action.scheduling) {
        failureReason = "mixed blocking and nonblocking latch writes";
        return false;
      }
      scheduling[symbol] = action.scheduling;
      writtenSymbols.insert(symbol);
      if (!isPureProceduralValue(*lhs)) {
        failureReason = "unsupported expression effects in latch assignment target: " + describeExpression(*lhs);
        if (const auto info = getSourceInfo(getSourceRange(*lhs))) {
          failureReason += " at " + info->file + ":" + std::to_string(info->line);
        }
        return false;
      }
      if (!collectReads(*action.rhs)) return false;
      collectProceduralLHSIndexSymbols(*lhs, readSymbols);
      const bool automatic = automaticLocals.contains(symbol);
      std::vector<SNLBitNet*> physical;
      activeProceduralReplayEnv_ = nullptr;
      bool resolved = true;
      if (automatic) physical = replayEnv.at(symbol);
      else resolved = resolveAssignmentLHSBits(design, *root, physical, &failureReason, true);
      activeProceduralReplayEnv_ = &replayEnv;
      const auto width = getRepresentableExpressionBitWidth(*lhs);
      if (!resolved || !width || !*width || physical.size() != replayEnv.at(symbol).size()) {
        failureReason = "unable to resolve latch assignment shape";
        return false;
      }
      std::vector<SNLBitNet*> current;
      if (assignmentActionRequiresCurrentBits(action) &&
          !resolveExpressionBits(design, *lhs, *width, current)) {
        failureReason = "unable to read latch assignment target";
        return false;
      }
      std::vector<SNLBitNet*> replacement;
      if (!buildCombinationalAssignBits(design, action, *width, replacement,
            assignmentActionRequiresCurrentBits(action) ? &current : nullptr, failureReason)) return false;
      auto evaluated = action;
      evaluated.evaluatedBits = replacement;
      evaluated.compoundOp.reset();
      evaluated.stepDelta = 0;
      const auto update = [&](const AssignAction& write, std::vector<SNLBitNet*>& value) {
        if (sameLhs(lhs, root)) {
          value = *write.evaluatedBits;
          return true;
        }
        bool handled = false;
        if (!tryApplyOutOfRangeConstantWrite(
              design, *lhs, *root, write, physical, value, failureReason, handled)) return false;
        if (handled) return true;
        if (!tryApplyCombinationalDynamicElementSubAssignmentForLhs(
              design, *lhs, *root, write, physical, value, failureReason, handled)) return false;
        if (handled) return true;
        if (!tryApplyCombinationalElementSelectAssignmentForLhs(
              design, *lhs, *root, write, physical, value, failureReason, handled)) return false;
        if (handled) return true;
        if (!tryApplyCombinationalRangeSelectAssignmentForLhs(
              design, *lhs, *root, write, physical, value, failureReason, handled)) return false;
        if (handled) return true;
        if (!tryApplyCombinationalFixedSubAssignmentForLhs(
              design, *lhs, *root, write, physical, value, failureReason, handled)) return false;
        if (!handled) {
          failureReason = "unsupported selected latch assignment: " + describeExpression(*lhs);
          if (const auto info = getSourceInfo(getSourceRange(*lhs))) {
            failureReason += " at " + info->file + ":" + std::to_string(info->line);
          }
        }
        return handled;
      };
      // Unselected D bits are unused when their write enable is low. Keep
      // retained Q values in replay only, so plain writes do not feed Q back
      // through a vector update into the latch data cone.
      std::vector<SNLBitNet*> data(physical.size(), const0);
      if (!update(evaluated, data)) return false;
      // Replay the identical destination with one-valued replacement bits to
      // compute its write mask. Indexes and RHSs still observe pre-write values.
      // This reuses the normal bounds, layout and unknown-index semantics.
      evaluated.evaluatedBits = std::vector<SNLBitNet*>(*width, const1);
      std::vector<SNLBitNet*> mask(physical.size(), const0);
      if (!update(evaluated, mask)) return false;
      std::vector<size_t> possible;
      if (sameLhs(lhs, root)) {
        for (size_t bit = 0; bit < physical.size(); ++bit) possible.push_back(bit);
      } else if (!collectProceduralAssignmentOffsets(*lhs, *root, physical.size(), possible)) {
        failureReason = "unable to determine selected latch write bits";
        return false;
      }
      for (const auto bit : possible) {
        auto* enable = mux(mask[bit], const0, guard);
        if (!enable) return false;
        if (enable == const0) continue;
        if (assignmentUpdatesActiveProceduralValue(action)) {
          auto& value = replayEnv.at(symbol)[bit];
          value = mux(mask[bit], value, data[bit]);
          if (!value) return false;
        }
        if (automatic) continue;
        auto [it, inserted] = writeIndices.emplace(physical[bit], writes.size());
        if (inserted) writes.push_back({physical[bit], data[bit], enable});
        else {
          auto& write = writes[it->second];
          write.data = mux(enable, write.data, data[bit]);
          write.enable = mux(enable, write.enable, const1);
          if (!write.data || !write.enable) return false;
        }
      }
      return true;
    }
    std::vector<const Expression*> leaves;
    appendFlattenedConcatenationLHSExpressions(*lhs, leaves);
    for (const auto* leaf : leaves) {
      const slang::ast::ValueSymbol* root = nullptr;
      if (!tryGetRootValueSymbolReference(*leaf, root) || hasDynamicSelectionInLHS(*leaf)) {
        failureReason = "independent latch writes require statically selected targets";
        return false;
      }
      if (scheduling.contains(root) && scheduling.at(root) != action.scheduling) {
        failureReason = "mixed blocking and nonblocking independent latch writes";
        return false;
      }
      scheduling[root] = action.scheduling;
      writtenSymbols.insert(root);
    }
    if (!collectReads(*action.rhs)) {
      return false;
    }
    std::vector<SNLBitNet*> lhsBits;
    // Resolve destinations as storage, not as the current procedural value.
    if (retainedBits) activeProceduralReplayEnv_ = nullptr;
    const bool resolvedLHS = resolveAssignmentLHSBits(design, *lhs, lhsBits, &failureReason, true);
    if (retainedBits) activeProceduralReplayEnv_ = &replayEnv;
    if (!resolvedLHS ||
        lhsBits.empty()) {
      return false;
    }
    std::vector<SNLBitNet*> dataBits;
    if (retainedBits) {
      if (!buildCombinationalAssignBits(
            design, action, lhsBits.size(), dataBits, nullptr, failureReason)) return false;
    } else {
      dataBits = buildAssignBits(design, action, resolveExpressionNet(design, *lhs),
                                lhsBits, nullptr, sourceRange);
    }
    if (dataBits.size() != lhsBits.size()) {
      failureReason = "unable to resolve independent latch data";
      return false;
    }
    for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
      if (retainedBits && assignmentUpdatesActiveProceduralValue(action)) {
        const auto offset = replayOffsets.find(lhsBits[bit]);
        if (offset == replayOffsets.end()) {
          failureReason = "unable to map latch replay destination";
          return false;
        }
        auto& value = replayEnv.at(offset->second.first)[offset->second.second];
        value = dataBits[bit];
        if (!value) return false;
      }
      auto [it, inserted] = writeIndices.emplace(lhsBits[bit], writes.size());
      if (inserted) {
        writes.push_back({lhsBits[bit], dataBits[bit], guard});
      } else {
        auto& write = writes[it->second];
        write.data = mux(guard, write.data, dataBits[bit]);
        write.enable = mux(guard, write.enable, const1);
        if (!write.data || !write.enable) {
          // Canonical mux construction with validated one-bit nets cannot fail.
          // LCOV_EXCL_START
          return false;
          // LCOV_EXCL_STOP
        }
      }
    }
    return true;
  };
  if (!visit(stmt, const1)) {
    return false;
  }
  // Independent always_latch writes exclude read-after-write and feedback.
  // The combinational storage mode above carries a blocking replay environment.
  for (const auto* symbol : writtenSymbols) {
    if (!retainedBits && readSymbols.contains(symbol)) {
      failureReason = "independent latch writes read a variable assigned in the same block";
      return false;
    }
  }
  for (const auto& write : writes) {
    if (write.enable == const1 || (retainedBits && !retainedBits->contains(write.output))) {
      createAssignInstance(design, write.data, write.output, sourceRange);
    } else {
      createDLatchInstance(design, write.enable, write.data, write.output, sourceRange);
    }
  }
  return true;
}

bool SNLSVConstructorImpl::extractAlwaysLatchPattern(
  const Statement& stmt,
  AlwaysLatchPattern& pattern) const {
  auto current = unwrapStatement(stmt);
  if (!current || current->kind != slang::ast::StatementKind::Conditional) {
    return false;
  }
  const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
  if (condStmt.conditions.size() != 1 || !condStmt.conditions.front().expr) {
    return false;
  }

  const Expression* lhs = nullptr;
  AssignAction dataAction;
  if (!extractAssignment(condStmt.ifTrue, lhs, dataAction)) {
    return false;
  }
  pattern.lhs = lhs;
  pattern.enableCond = condStmt.conditions.front().expr;
  pattern.enablePattern = condStmt.conditions.front().pattern;
  pattern.dataAction = dataAction;

  const Statement* falseStmt = condStmt.ifFalse;
  while (falseStmt) {
    const auto* unwrappedFalse = unwrapStatement(*falseStmt);
    if (!unwrappedFalse) {
      return true; // LCOV_EXCL_LINE
    }
    if (unwrappedFalse->kind != slang::ast::StatementKind::Conditional) {
      const Expression* defaultLhs = nullptr;
      AssignAction defaultAction;
      if (!extractAssignment(*unwrappedFalse, defaultLhs, defaultAction)) {
        return isIgnorableSequentialStatementTree(*unwrappedFalse);
      }
      pattern.defaultLhs = defaultLhs;
      pattern.defaultAction = defaultAction;
      pattern.hasDefault = true;
      return true;
    }

    const auto& nextCond =
      unwrappedFalse->as<slang::ast::ConditionalStatement>();
    if (nextCond.conditions.size() != 1 ||
        !nextCond.conditions.front().expr) {
      return false;
    }
    const Expression* branchLhs = nullptr;
    AssignAction branchAction;
    if (!extractAssignment(nextCond.ifTrue, branchLhs, branchAction) ||
        !sameLhs(branchLhs, pattern.lhs)) {
      return false;
    }
    pattern.additionalBranches.push_back(
      AlwaysLatchPattern::PriorityBranch {
        nextCond.conditions.front().expr,
        nextCond.conditions.front().pattern,
        branchAction
      });
    falseStmt = nextCond.ifFalse;
  }
  return true;
}

bool SNLSVConstructorImpl::isConstantOneExpression(const Expression& expr) const {
  uint64_t unsignedValue = 0;
  if (getConstantUnsigned(expr, unsignedValue)) {
    return unsignedValue == 1;
  }
  bool constantBit = false;
  return getConstantBit(expr, constantBit) && constantBit;
}

bool SNLSVConstructorImpl::actionRhsIsSelfIncrement(
  const slang::ast::ValueSymbol& symbol,
  const AssignAction& action) const {
  if (!action.rhs) {
    return false;
  }
  const auto* rhsExpr = stripConversions(*action.rhs);
  if (!rhsExpr || rhsExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    return false;
  }
  const auto& bin = rhsExpr->as<slang::ast::BinaryExpression>();
  if (bin.op != slang::ast::BinaryOperator::Add) {
    return false;
  }
  return (isValueSymbolReference(bin.left(), symbol) &&
          isConstantOneExpression(bin.right())) ||
         (isValueSymbolReference(bin.right(), symbol) &&
          isConstantOneExpression(bin.left()));
}

int8_t SNLSVConstructorImpl::getSelfUpdateStepDeltaForAction(
  SNLDesign* design,
  SNLNet* lhsNet,
  const AssignAction& action) {
  if (action.stepDelta > 0) {
    return 1;
  }
  if (action.stepDelta < 0) {
    return -1;
  }
  if (!action.rhs) {
    return 0; // LCOV_EXCL_LINE
  }
  if (!lhsNet) {
    return 0;
  }
  const auto* rhsExpr = stripConversions(*action.rhs);
  if (!rhsExpr || rhsExpr->kind != slang::ast::ExpressionKind::BinaryOp) {
    return 0;
  }
  const auto& bin = rhsExpr->as<slang::ast::BinaryExpression>();
  if (bin.op != slang::ast::BinaryOperator::Add &&
      bin.op != slang::ast::BinaryOperator::Subtract) {
    return 0;
  }
  auto leftNet = resolveExpressionNet(design, bin.left());
  auto rightNet = resolveExpressionNet(design, bin.right());
  if (bin.op == slang::ast::BinaryOperator::Add) {
    if (leftNet == lhsNet && isConstantOneExpression(bin.right())) {
      return 1;
    }
    if (rightNet == lhsNet && isConstantOneExpression(bin.left())) {
      return 1;
    }
    return 0;
  }
  if (leftNet == lhsNet && isConstantOneExpression(bin.right())) {
    return -1;
  }
  return 0;
}

bool SNLSVConstructorImpl::needsIncrementerForAction(
  SNLDesign* design,
  SNLNet* lhsNet,
  const AssignAction& action) {
  return getSelfUpdateStepDeltaForAction(design, lhsNet, action) > 0;
}

bool SNLSVConstructorImpl::analyzeProceduralAssignmentScheduling(
  const Statement& stmt,
  ProceduralAssignmentSchedulingSummary& summary,
  ProceduralSchedulingPathState& pathState,
  std::string& failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  bool combinational) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current ||
      isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& variable =
      current->as<slang::ast::VariableDeclStatement>().symbol;
    if (!variable.getInitializer() ||
        variable.lifetime != slang::ast::VariableLifetime::Automatic ||
        (ignoredSymbols && ignoredSymbols->contains(&variable))) {
      return true;
    }

    // An automatic declaration initializer executes as a blocking
    // procedural assignment whenever control reaches the declaration. Make
    // it visible to scheduling analysis so sequential lowering selects the
    // dependency-aware replay path instead of resolving consumers through
    // the declaration's otherwise undriven design net.
    summary.hasBlocking = true;
    summary.schedulingBySymbol[&variable] |= 1u;
    const uint8_t currentMasks =
      pathState.contains(&variable) ? pathState[&variable] : 1u;
    uint8_t nextMasks = 0u;
    for (uint8_t mask = 0; mask < 4; ++mask) {
      if ((currentMasks & static_cast<uint8_t>(1u << mask)) == 0u) {
        continue;
      }
      const auto nextMask = static_cast<uint8_t>(mask | 1u);
      nextMasks |= static_cast<uint8_t>(1u << nextMask);
    }
    pathState[&variable] = nextMasks;
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    // Slang represents `for (int i = ...; ...)` with a surrounding list
    // that contains both i's declaration statement and the ForLoop node;
    // the loop also references i through loopVars. That declaration is
    // static elaboration bookkeeping for unrolling, not a runtime blocking
    // assignment that should select scheduling replay.
    std::unordered_set<const slang::ast::ValueSymbol*> effectiveIgnoredSymbols;
    bool foundLoopVariable = false;
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      const auto* listItem = item ? unwrapStatement(*item) : nullptr;
      if (!listItem || listItem->kind != slang::ast::StatementKind::ForLoop) {
        continue;
      }
      for (const auto* loopVar :
           listItem->as<slang::ast::ForLoopStatement>().loopVars) {
        if (loopVar) {
          if (!foundLoopVariable && ignoredSymbols) {
            effectiveIgnoredSymbols = *ignoredSymbols;
          }
          foundLoopVariable = true;
          effectiveIgnoredSymbols.insert(loopVar);
        }
      }
    }
    const auto* effectiveIgnoredSymbolsPtr = foundLoopVariable
      ? &effectiveIgnoredSymbols
      : ignoredSymbols;
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item && !analyzeProceduralAssignmentScheduling(
            *item,
            summary,
            pathState,
            failureReason,
            effectiveIgnoredSymbolsPtr, combinational)) {
        return false;
      }
    }
    return true;
  }

  const auto mergeBranchStates = [](
    const ProceduralSchedulingPathState& left,
    const ProceduralSchedulingPathState& right,
    ProceduralSchedulingPathState& merged) {
    merged.clear();
    for (const auto& [symbol, leftMasks] : left) {
      const auto rightIt = right.find(symbol);
      const auto rightMasks = rightIt == right.end() ? 1u : rightIt->second;
      merged[symbol] = static_cast<uint8_t>(leftMasks | rightMasks);
    }
    for (const auto& [symbol, rightMasks] : right) {
      if (!left.contains(symbol)) {
        merged[symbol] = static_cast<uint8_t>(1u | rightMasks);
      }
    }
  };

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    auto trueState = pathState;
    if (!analyzeProceduralAssignmentScheduling(
          conditional.ifTrue, summary, trueState, failureReason, ignoredSymbols, combinational)) {
      return false; // LCOV_EXCL_LINE: recursive scheduling-analysis failure propagation.
    }
    auto falseState = pathState;
    if (conditional.ifFalse && !analyzeProceduralAssignmentScheduling(
          *conditional.ifFalse, summary, falseState, failureReason, ignoredSymbols, combinational)) {
      return false; // LCOV_EXCL_LINE: recursive scheduling-analysis failure propagation.
    }
    mergeBranchStates(trueState, falseState, pathState);
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    ProceduralSchedulingPathState mergedState;
    bool sawBranch = false;
    const auto analyzeBranch = [&](const Statement& branch) {
      auto branchState = pathState;
      if (!analyzeProceduralAssignmentScheduling(
            branch, summary, branchState, failureReason, ignoredSymbols, combinational)) {
        return false; // LCOV_EXCL_LINE: recursive scheduling-analysis failure propagation.
      }
      if (!sawBranch) {
        mergedState = std::move(branchState);
        sawBranch = true;
      } else {
        ProceduralSchedulingPathState nextMerged;
        mergeBranchStates(mergedState, branchState, nextMerged);
        mergedState = std::move(nextMerged);
      }
      return true;
    };
    if (caseStmt.defaultCase && !analyzeBranch(*caseStmt.defaultCase)) {
      return false; // LCOV_EXCL_LINE: case-branch analysis failure propagation.
    }
    for (const auto& item : caseStmt.items) {
      if (item.stmt && !analyzeBranch(*item.stmt)) {
        return false; // LCOV_EXCL_LINE: case-item analysis failure propagation.
      }
    }
    if (!caseStmt.defaultCase) {
      ProceduralSchedulingPathState nextMerged;
      mergeBranchStates(mergedState, pathState, nextMerged);
      mergedState = std::move(nextMerged);
      sawBranch = true;
    }
    if (sawBranch) {
      pathState = std::move(mergedState);
    }
    return true;
  }

  if (isLoopStatement(*current)) {
    return analyzeProceduralAssignmentScheduling(
      getStaticLoopBody(*current),
      summary, pathState, failureReason, ignoredSymbols, combinational);
  }

  const Expression* lhs = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhs, action) ||
      shouldIgnoreTrackedLHS(lhs, ignoredSymbols)) {
    return true;
  }
  if (action.scheduling == ProceduralAssignmentScheduling::Unknown) {
    failureReason = "assignment has unsupported procedural scheduling semantics"; // LCOV_EXCL_LINE
    return false; // LCOV_EXCL_LINE: Slang assignments are classified blocking or non-blocking.
  }
  const uint8_t schedulingBit =
    action.scheduling == ProceduralAssignmentScheduling::Blocking ? 1u : 2u;
  summary.hasBlocking |= schedulingBit == 1u;
  summary.hasNonBlocking |= schedulingBit == 2u;
  std::vector<const Expression*> leaves;
  if (lhs) appendFlattenedConcatenationLHSExpressions(*lhs, leaves);
  for (const auto* leaf : leaves) {
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetRootValueSymbolReference(*leaf, symbol) || !symbol ||
        shouldIgnoreTrackedLHS(leaf, ignoredSymbols)) {
      continue;
    }
    summary.schedulingBySymbol[symbol] |= schedulingBit;
    const uint8_t currentMasks = pathState.contains(symbol) ? pathState[symbol] : 1u;
    uint8_t nextMasks = 0u;
    for (uint8_t mask = 0; mask < 4; ++mask) {
      if ((currentMasks & static_cast<uint8_t>(1u << mask)) == 0u) {
        continue;
      }
      const auto nextMask = static_cast<uint8_t>(mask | schedulingBit);
      if (nextMask == 3u && !combinational) {
        failureReason =
          "mixed blocking and non-blocking assignments to procedural target '" +
          std::string(symbol->name) +
          "' can execute on the same control-flow path and cannot be represented "
          "by the current netlist scheduling model";
        return false;
      }
      nextMasks |= static_cast<uint8_t>(1u << nextMask);
    }
    pathState[symbol] = nextMasks;
  }
  return true;
}

void SNLSVConstructorImpl::mergePendingWrites(
  std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& destination,
  const std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& source) {
  for (const auto& [symbol, bits] : source) {
    auto& merged = destination[symbol];
    merged.resize(bits.size(), false);
    for (size_t bit = 0; bit < bits.size(); ++bit) merged[bit] = merged[bit] || bits[bit];
  }
}

bool SNLSVConstructorImpl::analyzeCombinationalNonBlockingSafety(
  const Statement& stmt,
  std::unordered_map<const slang::ast::ValueSymbol*, std::vector<bool>>& pendingNonBlocking,
  std::string& failureReason) {
  const auto rejectPendingRead = [this, &pendingNonBlocking, &failureReason](
    const Expression& expr) {
    std::unordered_set<const slang::ast::ValueSymbol*> reads;
    collectExpressionRootValueSymbols(expr, reads);
    // Input-only calls can still read nonlocal variables. Include callee
    // bodies when checking whether a pending NBA value would be consumed.
    if (!pendingNonBlocking.empty()) {
      std::unordered_set<const slang::ast::SubroutineSymbol*> visited;
      auto visitor = slang::ast::makeVisitor(
        [&](auto&, const slang::ast::ValueExpressionBase& value) { reads.insert(&value.symbol); },
        [&](auto& visitor, const slang::ast::CallExpression& call) {
          visitor.visitDefault(call);
          if (!call.isSystemCall() && call.subroutine.index() == 0) {
            const auto* subroutine = std::get<0>(call.subroutine);
            if (subroutine && visited.insert(subroutine).second) subroutine->getBody().visit(visitor);
          }
        });
      expr.visit(visitor);
    }
    for (const auto* pending : symbolsInDeclarationOrder(pendingNonBlocking)) {
      if (pending && reads.contains(pending)) {
        failureReason =
          "scheduling-sensitive combinational block reads '" +
          std::string(pending->name) +
          "' after an earlier non-blocking assignment on the same control-flow path";
        return false;
      }
    }
    return true;
  };

  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind == slang::ast::StatementKind::Empty ||
      isIgnorableSequentialTimingStatement(*current)) return true;
  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& variable = current->as<slang::ast::VariableDeclStatement>().symbol;
    const auto* initializer = variable.getInitializer();
    return variable.lifetime != slang::ast::VariableLifetime::Automatic ||
      !initializer || rejectPendingRead(*initializer);
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item && !analyzeCombinationalNonBlockingSafety(
            *item, pendingNonBlocking, failureReason)) {
        return false;
      }
    }
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    for (const auto& condition : conditional.conditions) {
      if (condition.expr && !rejectPendingRead(*condition.expr)) return false;
    }
    auto truePending = pendingNonBlocking;
    if (!analyzeCombinationalNonBlockingSafety(
          conditional.ifTrue, truePending, failureReason)) {
      return false;
    }
    auto falsePending = pendingNonBlocking;
    if (conditional.ifFalse && !analyzeCombinationalNonBlockingSafety(
          *conditional.ifFalse, falsePending, failureReason)) {
      return false;
    }
    mergePendingWrites(truePending, falsePending);
    pendingNonBlocking = std::move(truePending);
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    if (!rejectPendingRead(caseStmt.expr)) return false;
    auto merged = pendingNonBlocking;
    for (const auto& item : caseStmt.items) {
      for (const auto* expr : item.expressions) {
        if (expr && !rejectPendingRead(*expr)) return false;
      }
      auto branchPending = pendingNonBlocking;
      if (item.stmt && !analyzeCombinationalNonBlockingSafety(
            *item.stmt, branchPending, failureReason)) {
        return false;
      }
      mergePendingWrites(merged, branchPending);
    }
    if (caseStmt.defaultCase) {
      auto branchPending = pendingNonBlocking;
      if (!analyzeCombinationalNonBlockingSafety(
            *caseStmt.defaultCase, branchPending, failureReason)) {
        return false;
      }
      mergePendingWrites(merged, branchPending);
    }
    pendingNonBlocking = std::move(merged);
    return true;
  }
  if (isLoopStatement(*current)) {
    if (current->kind == slang::ast::StatementKind::ForLoop) {
      const auto* stop = current->as<slang::ast::ForLoopStatement>().stopExpr;
      if (stop && !rejectPendingRead(*stop)) return false;
    }
    const auto* tested = getLoopExpression(*current);
    if (tested && !rejectPendingRead(*tested)) return false;
    const auto& body = getStaticLoopBody(*current);
    ProceduralAssignmentSchedulingSummary bodySummary;
    ProceduralSchedulingPathState bodyPathState;
    std::string bodyFailureReason;
    if (!analyzeProceduralAssignmentScheduling(
          body, bodySummary, bodyPathState, bodyFailureReason)) {
      failureReason = bodyFailureReason; // LCOV_EXCL_LINE
      return false; // LCOV_EXCL_LINE
    }
    if (bodySummary.hasNonBlocking) {
      failureReason =
        "scheduling-sensitive combinational non-blocking assignment inside a loop "
        "has cyclic or iteration-order-dependent behavior";
      return false;
    }
    return analyzeCombinationalNonBlockingSafety(
      body, pendingNonBlocking, failureReason);
  }

  const Expression* lhs = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhs, action)) return true;
  if (action.rhs && !rejectPendingRead(*action.rhs)) return false;
  std::vector<const Expression*> leaves;
  if (lhs) appendFlattenedConcatenationLHSExpressions(*lhs, leaves);
  std::unordered_set<const slang::ast::ValueSymbol*> targets;
  for (const auto* leaf : leaves) {
    const slang::ast::ValueSymbol* lhsSymbol = nullptr;
    tryGetRootValueSymbolReference(*leaf, lhsSymbol);
    if (lhsSymbol) targets.insert(lhsSymbol);
    std::unordered_set<const slang::ast::ValueSymbol*> lhsReads;
    collectExpressionRootValueSymbols(*leaf, lhsReads);
    if (lhsSymbol) lhsReads.erase(lhsSymbol);
    for (const auto* pending : symbolsInDeclarationOrder(pendingNonBlocking)) {
      if (pending && lhsReads.contains(pending)) {
        failureReason =
          "scheduling-sensitive combinational assignment uses '" +
          std::string(pending->name) +
          "' as an index after an earlier non-blocking assignment";
        return false;
      }
    }
  }
  for (const auto* leaf : leaves) {
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetRootValueSymbolReference(*leaf, symbol) || !symbol) continue;
    const auto width = getRepresentableTypeBitWidth(symbol->getType());
    if (!width) {
      failureReason = "unable to resolve combinational assignment target width";
      return false;
    }
    std::vector<size_t> offsets;
    const auto* root = getTrackedAlwaysCombLHS(leaf);
    if (!root || !collectProceduralAssignmentOffsets(*leaf, *root, *width, offsets)) {
      offsets.resize(*width);
      std::iota(offsets.begin(), offsets.end(), 0);
    }
    if (action.scheduling == ProceduralAssignmentScheduling::Blocking) {
      if (auto found = pendingNonBlocking.find(symbol); found != pendingNonBlocking.end()) {
        for (auto bit : offsets) {
          if (found->second[bit]) {
            failureReason = "blocking assignment follows a non-blocking assignment to overlapping bits of '" +
              std::string(symbol->name) + "' on the same control-flow path";
            return false;
          }
        }
      }
    } else {
      auto& pending = pendingNonBlocking[symbol];
      pending.resize(*width, false);
      for (auto bit : offsets) pending[bit] = true;
    }
  }
  if (action.scheduling == ProceduralAssignmentScheduling::NonBlocking) {
    if (targets.empty()) {
      failureReason =
        "scheduling-sensitive combinational non-blocking assignment has an ambiguous target";
      return false;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::collectDirectAssignments(
  const Statement& stmt,
  std::vector<std::pair<const Expression*, AssignAction>>& assignments,
  std::string* failureReason) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current)) {
    return true; // LCOV_EXCL_LINE: timing controls are rejected before replay lowering in supported always_comb.
  }
  if (current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::Block) {
    // LCOV_EXCL_START
    // Current parser-backed flows reach this helper through
    // unwrapStatement()-normalized StatementList nodes rather than raw
    // Block statements. Keep the recursion for robustness if Slang starts
    // preserving that wrapper here.
    return collectDirectAssignments(
      current->as<slang::ast::BlockStatement>().body,
      assignments,
      failureReason);
    // LCOV_EXCL_STOP
  }
  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!collectDirectAssignments(*item, assignments, failureReason)) {
        return false;
      }
    }
    return true;
  }

  const Expression* lhs = nullptr;
  AssignAction action;
  if (extractAssignment(*current, lhs, action)) {
    assignments.emplace_back(lhs, action);
    return true;
  }

  std::ostringstream reason;
  reason << "expected direct assignment statement in reset branch (kind="
         << current->kind << ")";
  setFailureReason(reason.str());
  return false;
}

bool SNLSVConstructorImpl::tryGetDirectSequentialAssignmentSymbol(
  const Expression& lhsExpr,
  const slang::ast::ValueSymbol*& symbol) const {
  if (!isIntegralNamedLHS(&lhsExpr)) {
    return false;
  }
  return tryGetValueSymbolReference(lhsExpr, symbol);
}

bool SNLSVConstructorImpl::collectDirectSequentialAssignmentTable(
  const Statement& stmt,
  DirectSequentialAssignmentTable& table,
  std::string* failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  std::vector<std::pair<const Expression*, AssignAction>> directAssignments;
  if (!collectDirectAssignments(stmt, directAssignments, failureReason)) {
    return false;
  }

  table.assignments.clear();
  table.bySymbol.clear();
  table.assignments.reserve(directAssignments.size());
  table.bySymbol.reserve(directAssignments.size());
  for (const auto& [lhsExpr, action] : directAssignments) {
    if (!lhsExpr) {
      return false; // LCOV_EXCL_LINE
    }
    if (shouldIgnoreTrackedLHS(lhsExpr, ignoredSymbols)) {
      continue;
    }
    if (action.stepDelta != 0 || action.compoundOp || !action.rhs) {
      setFailureReason(
        "direct sequential fast path supports only simple assignment actions");
      return false;
    }
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      setFailureReason(formatDescribedFailure(
        "direct sequential fast path supports only integral named LHS targets: ",
        describeExpression(*lhsExpr)));
      return false;
    }
    if (actionRhsIsSelfIncrement(*symbol, action)) {
      setFailureReason(
        "direct sequential fast path does not support self-increment assignment actions");
      return false;
    }
    const auto assignmentIndex = table.assignments.size();
    const auto insertResult = table.bySymbol.emplace(symbol, assignmentIndex);
    if (!insertResult.second) {
      setFailureReason(formatDescribedFailure(
        "direct sequential fast path does not support duplicate LHS target: ",
        describeExpression(*lhsExpr)));
      return false;
    }
    table.assignments.push_back(DirectSequentialAssignment{lhsExpr, action});
  }
  return true;
}

bool SNLSVConstructorImpl::appendGuardedDirectSequentialAssignment(
  const Expression& lhsExpr,
  const AssignAction& action,
  const std::vector<GuardedSequentialCondition>& guards,
  GuardedDirectSequentialAssignmentTable& table,
  std::string* failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };
  if (shouldIgnoreTrackedLHS(&lhsExpr, ignoredSymbols)) {
    return true;
  }
  if (action.stepDelta != 0 || action.compoundOp || !action.rhs) {
    setFailureReason(
      "guarded direct sequential fast path supports only simple assignment actions");
    return false;
  }

  const slang::ast::ValueSymbol* symbol = nullptr;
  if (!tryGetDirectSequentialAssignmentSymbol(lhsExpr, symbol) || !symbol) {
    setFailureReason(formatDescribedFailure(
      "guarded direct sequential fast path supports only integral named LHS targets: ",
      describeExpression(lhsExpr)));
    return false;
  }
  if (actionRhsIsSelfIncrement(*symbol, action)) {
    setFailureReason(
      "guarded direct sequential fast path does not support self-increment assignment actions");
    return false;
  }

  const auto assignmentIndex = table.assignments.size();
  table.assignments.push_back(
    GuardedDirectSequentialAssignment{&lhsExpr, action, guards});
  table.bySymbol[symbol].push_back(assignmentIndex);
  return true;
}

bool SNLSVConstructorImpl::collectGuardedDirectSequentialAssignments(
  const Statement& stmt,
  GuardedDirectSequentialAssignmentTable& table,
  std::vector<GuardedSequentialCondition>& guards,
  std::string* failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty) {
    return true;
  }
  if (current->kind == slang::ast::StatementKind::VariableDeclaration) {
    const auto& declStmt = current->as<slang::ast::VariableDeclStatement>();
    if (!declStmt.symbol.getInitializer()) {
      return true;
    }
    setFailureReason(
      "guarded direct sequential fast path does not support initialized local variables");
    return false;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!collectGuardedDirectSequentialAssignments(
            *item,
            table,
            guards,
            failureReason,
            ignoredSymbols)) {
        return false;
      }
    }
    return true;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (extractAssignment(*current, lhsExpr, action)) {
    if (!lhsExpr) {
      return false; // LCOV_EXCL_LINE
    }
    return appendGuardedDirectSequentialAssignment(
      *lhsExpr,
      action,
      guards,
      table,
      failureReason,
      ignoredSymbols);
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    if (conditional.conditions.size() != 1 ||
        !conditional.conditions[0].expr ||
        conditional.conditions[0].pattern) {
      setFailureReason("guarded direct sequential fast path supports only simple if conditions");
      return false;
    }

    bool constantCondition = false;
    if (tryEvaluateConstantConditionBit(
          *conditional.conditions[0].expr,
          constantCondition)) {
      const Statement* selectedStmt =
        constantCondition ? &conditional.ifTrue : conditional.ifFalse;
      return !selectedStmt ||
             collectGuardedDirectSequentialAssignments(
               *selectedStmt,
               table,
               guards,
               failureReason,
               ignoredSymbols);
    }

    guards.push_back(GuardedSequentialCondition{
      conditional.conditions[0].expr,
      true});
    if (!collectGuardedDirectSequentialAssignments(
          conditional.ifTrue,
          table,
          guards,
          failureReason,
          ignoredSymbols)) {
      guards.pop_back();
      return false;
    }
    guards.pop_back();

    if (conditional.ifFalse) {
      guards.push_back(GuardedSequentialCondition{
        conditional.conditions[0].expr,
        false});
      if (!collectGuardedDirectSequentialAssignments(
            *conditional.ifFalse,
            table,
            guards,
            failureReason,
            ignoredSymbols)) {
        guards.pop_back();
        return false;
      }
      guards.pop_back();
    }
    return true;
  }

  std::ostringstream reason;
  reason << "guarded direct sequential fast path does not support statement kind "
         << current->kind;
  setFailureReason(reason.str());
  return false;
}

bool SNLSVConstructorImpl::collectGuardedDirectSequentialAssignmentTable(
  const Statement& stmt,
  GuardedDirectSequentialAssignmentTable& table,
  std::string* failureReason,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  table.assignments.clear();
  table.bySymbol.clear();
  std::vector<GuardedSequentialCondition> guards;
  return collectGuardedDirectSequentialAssignments(
    stmt,
    table,
    guards,
    failureReason,
    ignoredSymbols);
}

bool SNLSVConstructorImpl::appendGuardedSequentialIndexEntry(
  const Statement& stmt,
  SequentialBranchStatementIndex& index,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  std::vector<const Expression*> lhsExpressions;
  if (!collectAssignedLHSExpressions(
        stmt, lhsExpressions, nullptr, false, false, ignoredSymbols)) {
    return false;
  }
  // Index the statement at most once per register, even when the same register
  // is assigned in several arms of the statement.
  std::unordered_set<const slang::ast::ValueSymbol*> statementSymbols;
  for (const auto* lhsExpr : lhsExpressions) {
    if (!lhsExpr) {
      continue; // LCOV_EXCL_LINE
    }
    const slang::ast::ValueSymbol* symbol = nullptr;
    if (!tryGetDirectSequentialAssignmentSymbol(*lhsExpr, symbol) || !symbol) {
      return false;
    }
    if (!statementSymbols.insert(symbol).second) {
      continue;
    }
    auto [it, inserted] = index.bySymbol.try_emplace(symbol);
    if (inserted) {
      index.order.push_back(symbol);
      index.representativeLhs[symbol] = lhsExpr;
    }
    it->second.push_back(&stmt);
  }
  // A statement that drives no tracked register (e.g. a fully ignored memory
  // write or a bookkeeping statement) contributes nothing to the index.
  return true;
}

bool SNLSVConstructorImpl::collectGuardedSequentialAssignmentIndex(
  const Statement& branch,
  SequentialBranchStatementIndex& index,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  const Statement* current = unwrapStatement(branch);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }
  switch (current->kind) {
    case slang::ast::StatementKind::Empty:
      return true;
    case slang::ast::StatementKind::Block:
      return collectGuardedSequentialAssignmentIndex(
        current->as<slang::ast::BlockStatement>().body, index, ignoredSymbols);
    case slang::ast::StatementKind::List: {
      const auto& list = current->as<slang::ast::StatementList>().list;
      for (const auto* item : list) {
        if (!item) {
          continue; // LCOV_EXCL_LINE
        }
        if (!collectGuardedSequentialAssignmentIndex(*item, index, ignoredSymbols)) {
          return false;
        }
      }
      return true;
    }
    default:
      return appendGuardedSequentialIndexEntry(*current, index, ignoredSymbols);
  }
}

bool SNLSVConstructorImpl::getSingleLHSFallbackPathAssignmentMax(
  const Statement& stmt,
  const Expression& trackedLhs,
  size_t& maxAssignments,
  std::string* failureReason) const {
  auto setFailureReason = [&](std::string reason) {
    if (failureReason) {
      *failureReason = std::move(reason);
    }
  };

  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    maxAssignments = 0; // LCOV_EXCL_LINE
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    maxAssignments = 0;
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Block) {
    // LCOV_EXCL_START
    // unwrapStatement() above already strips nested Block statements in the
    // parser-backed flows that reach this helper. Keep the recursion for
    // robustness if the call pattern changes.
    return getSingleLHSFallbackPathAssignmentMax(
      current->as<slang::ast::BlockStatement>().body,
      trackedLhs,
      maxAssignments,
      failureReason);
    // LCOV_EXCL_STOP
  }

  if (current->kind == slang::ast::StatementKind::List) {
    size_t totalAssignments = 0;
    const auto& list = current->as<slang::ast::StatementList>().list;
    for (const auto* item : list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      size_t itemAssignments = 0;
      if (!getSingleLHSFallbackPathAssignmentMax(
            *item,
            trackedLhs,
            itemAssignments,
            failureReason)) {
        return false;
      }
      totalAssignments += itemAssignments;
      if (totalAssignments > 1) {
        setFailureReason(
          "single-LHS fallback path contains multiple direct assignments");
        return false;
      }
    }
    maxAssignments = totalAssignments;
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    size_t trueAssignments = 0;
    if (!getSingleLHSFallbackPathAssignmentMax(
          condStmt.ifTrue,
          trackedLhs,
          trueAssignments,
          failureReason)) {
      return false;
    }
    size_t falseAssignments = 0;
    if (condStmt.ifFalse &&
        !getSingleLHSFallbackPathAssignmentMax(
          *condStmt.ifFalse,
          trackedLhs,
          falseAssignments,
          failureReason)) {
      return false;
    }
    maxAssignments = std::max(trueAssignments, falseAssignments);
    return true;
  }

  if (isLoopStatement(*current)) {
    const auto& forStmt = *current;
    size_t loopAssignments = 0;
    std::string loopFailureReason;
    if (!unrollStaticLoopStatement(
          forStmt,
          [&]() {
            size_t bodyAssignments = 0;
            if (!getSingleLHSFallbackPathAssignmentMax(
                  getStaticLoopBody(forStmt),
                  trackedLhs,
                  bodyAssignments,
                  failureReason)) {
              return false; // LCOV_EXCL_LINE
            }
            loopAssignments += bodyAssignments;
            return true;
          },
          failureReason ? *failureReason : loopFailureReason)) {
      return false; // LCOV_EXCL_LINE
    }
    maxAssignments = loopAssignments;
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    size_t caseMaxAssignments = 0;
    if (caseStmt.defaultCase) {
      size_t defaultAssignments = 0;
      if (!getSingleLHSFallbackPathAssignmentMax(
            *caseStmt.defaultCase,
            trackedLhs,
            defaultAssignments,
            failureReason)) {
        return false; // LCOV_EXCL_LINE
      }
      caseMaxAssignments = defaultAssignments;
    }

    for (const auto& item : caseStmt.items) {
      size_t itemAssignments = 0;
      if (!getSingleLHSFallbackPathAssignmentMax(
            *item.stmt,
            trackedLhs,
            itemAssignments,
            failureReason)) {
        return false; // LCOV_EXCL_LINE
      }
      caseMaxAssignments = std::max(caseMaxAssignments, itemAssignments);
    }
    maxAssignments = caseMaxAssignments;
    return true;
  }

  const Expression* lhs = nullptr;
  AssignAction action;
  if (extractAssignment(*current, lhs, action)) {
    maxAssignments = sameLhs(lhs, &trackedLhs) ? 1 : 0;
    return true;
  }

  std::vector<const Expression*> statementLHSExpressions;
  if (collectAssignedLHSExpressions(
        *current,
        statementLHSExpressions,
        nullptr,
        false,
        true)) {
    for (const auto* statementLHSExpr : statementLHSExpressions) {
      if (sameLhs(statementLHSExpr, &trackedLhs)) {
        std::ostringstream reason;
        reason << "single-LHS fallback encountered unsupported statement kind "
               << "(kind=" << current->kind << ")";
        setFailureReason(reason.str());
        return false;
      }
    }
    maxAssignments = 0;
    return true;
  }

  std::ostringstream reason;
  reason << "single-LHS fallback encountered unsupported statement kind "
         << "(kind=" << current->kind << ")";
  setFailureReason(reason.str());
  return false;
}

bool SNLSVConstructorImpl::isExhaustiveConstantCase(
  const slang::ast::CaseStatement& caseStmt) const {
  const bool wildcard =
    caseStmt.condition == slang::ast::CaseStatementCondition::WildcardXOrZ;
  if (caseStmt.defaultCase ||
      (!wildcard && caseStmt.condition != slang::ast::CaseStatementCondition::Normal)) {
    return false; // LCOV_EXCL_LINE
  }

  auto selectorWidth = getIntegralExpressionBitWidth(caseStmt.expr);
  if (!selectorWidth || *selectorWidth == 0 || *selectorWidth > 12) {
    return false; // LCOV_EXCL_LINE
  }

  const auto valueCount = static_cast<size_t>(1ULL << *selectorWidth);
  std::vector<bool> covered(valueCount, false);
  for (const auto& item : caseStmt.items) {
    if (item.expressions.empty()) {
      return false; // LCOV_EXCL_LINE
    }
    for (const auto* itemExpr : item.expressions) {
      if (!itemExpr) {
        return false; // LCOV_EXCL_LINE
      }
      if (wildcard) {
        const auto itemWidth = getIntegralExpressionBitWidth(*itemExpr);
        if (!itemWidth) return false;
        const bool bothSigned = caseStmt.expr.type->isSigned() && itemExpr->type->isSigned();
        const auto compareWidth = std::max(*selectorWidth, *itemWidth);
        std::vector<slang::logic_t> pattern;
        if (!resolveWildcardCaseItemPattern(*itemExpr, compareWidth, bothSigned, pattern)) {
          return false;
        }
        for (size_t value = 0; value < valueCount; ++value) {
          bool matches = true;
          const bool fill = bothSigned && bool((value >> (*selectorWidth - 1)) & 1u);
          for (size_t bit = 0; bit < pattern.size(); ++bit) {
            const bool selectorBit = bit < *selectorWidth ? bool((value >> bit) & 1u) : fill;
            if (!pattern[bit].isUnknown() &&
                static_cast<bool>(pattern[bit]) != selectorBit) {
              matches = false;
              break;
            }
          }
          covered[value] = covered[value] || matches;
        }
        continue;
      }
      uint64_t itemValue = 0;
      if (!getConstantUnsigned(*itemExpr, itemValue) ||
          itemValue >= static_cast<uint64_t>(valueCount)) {
        return false; // LCOV_EXCL_LINE
      }
      covered[static_cast<size_t>(itemValue)] = true;
    }
  }

  return std::all_of(covered.begin(), covered.end(), [](bool value) {
    return value;
  });
}

bool SNLSVConstructorImpl::statementMayAssignTrackedSequentialLHS(
  const Statement& stmt,
  const Expression& trackedLhs,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols,
  SequentialStatementAssignmentCache* assignmentCache) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return false; // LCOV_EXCL_LINE
  }

  const std::vector<const Expression*>* statementLHSExpressions = nullptr;
  bool collectSucceeded = false;
  if (assignmentCache) {
    auto [it, inserted] = assignmentCache->try_emplace(current);
    auto& entry = it->second;
    if (inserted) {
      entry.collectSucceeded = collectAssignedLHSExpressions(
        *current,
        entry.lhsExpressions,
        nullptr,
        false,
        true,
        ignoredSymbols);
    }
    collectSucceeded = entry.collectSucceeded;
    statementLHSExpressions = &entry.lhsExpressions;
  } else {
    std::vector<const Expression*> uncachedLHSExpressions;
    collectSucceeded = collectAssignedLHSExpressions(
      *current,
      uncachedLHSExpressions,
      nullptr,
      false,
      true,
      ignoredSymbols);
    if (!collectSucceeded) {
      return true;
    }
    for (const auto* statementLHSExpr : uncachedLHSExpressions) {
      if (!statementLHSExpr) {
        continue; // LCOV_EXCL_LINE
      }
      if (sameLhs(statementLHSExpr, &trackedLhs) ||
          isTrackedSelectionSubLhsOf(statementLHSExpr, &trackedLhs) ||
          isTrackedSelectionSubLhsOf(&trackedLhs, statementLHSExpr)) {
        return true;
      }
    }
    return false;
  }

  if (!collectSucceeded) {
    return true;
  }

  for (const auto* statementLHSExpr : *statementLHSExpressions) {
    if (!statementLHSExpr) {
      continue; // LCOV_EXCL_LINE
    }
    if (sameLhs(statementLHSExpr, &trackedLhs) ||
        isTrackedSelectionSubLhsOf(statementLHSExpr, &trackedLhs) ||
        isTrackedSelectionSubLhsOf(&trackedLhs, statementLHSExpr)) {
      return true;
    }
  }
  return false;
}
}  // namespace naja::NL::svconstructor
