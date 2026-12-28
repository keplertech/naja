// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

// Clocking blocks read by the design (IEEE 1800-2017, clause 14), and what
// changes in a time step after the registers of the design have changed: the
// registers of a block that waits for a clocking block (14.13), and what a
// checker computes (17.7.3).

namespace naja::NL::svconstructor {

namespace {

using Modeling = SNLDesignModeling;
using Role = Modeling::SNLTermRole;
using Nets = std::unordered_set<const SNLBitNet*>;

// What gives a net its value: the output of an instance, or null for an input
// of the module and for a net without a driver.
SNLInstTerm* getDrivingTerm(const SNLBitNet* net) {
  for (auto* term : net->getBitTerms())
    if (term->getDirection() != SNLTerm::Direction::Output) return nullptr;
  SNLInstTerm* driver = nullptr;
  for (auto* term : net->getInstTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Input) continue;
    if (driver || term->getDirection() != SNLTerm::Direction::Output) return nullptr;
    driver = term;
  }
  return driver;
}

SNLBitNet* getInputNet(const SNLInstance* instance) {
  for (auto* term : instance->getInstTerms())
    if (term->getDirection() == SNLTerm::Direction::Input) return term->getNet();
  return nullptr; // LCOV_EXCL_LINE a buffer and an inverter have one input
}

// The signal behind a clock net, and the edge of the signal that a rising edge
// of the net is.
struct ClockSource {
  const SNLBitNet* net = nullptr;
  bool rising = true;
  bool operator==(const ClockSource&) const = default;
};

// With `throughModules`, a module that hands the signal of one of its inputs
// to an output is passed, as for a path that a module above reads (IEEE
// 1800-2017, 23.6): the signal is the one beside the instance.
ClockSource getClockSource(const SNLBitNet* net, bool throughModules = false) {
  ClockSource source {net};
  std::unordered_set<const SNLBitNet*> seen;
  while (source.net && seen.insert(source.net).second) {
    const auto* driver = getDrivingTerm(source.net);
    const auto* model = driver ? driver->getInstance()->getModel() : nullptr;
    if (throughModules && model && !model->isPrimitive()) {
      const auto inside = getClockSource(driver->getBitTerm()->getNet(), true);
      const SNLNet* outside = nullptr;
      if (inside.net)
        for (auto* term : inside.net->getBitTerms())
          if (term->getDirection() == SNLTerm::Direction::Input)
            outside = driver->getInstance()->getInstTerm(term)->getNet();
      if (!outside) break;
      source.rising = source.rising == inside.rising;
      source.net = static_cast<const SNLBitNet*>(outside);
      continue;
    }
    const bool inverter = model && Modeling::isInv(model);
    if (!model || (!inverter && !NLDB0::isAssign(model))) break;
    source.rising = source.rising != inverter;
    source.net = getInputNet(driver->getInstance());
  }
  return source;
}

bool isLatch(const SNLDesign* model) {
  return NLDB0::isDLatch(model);
}

// A register of one clock edge, and no memory.
bool isRegister(const SNLDesign* model) {
  return model->isPrimitive() && Modeling::isSequential(model) && !NLDB0::isMemory(model) &&
         !isLatch(model);
}

bool isLogic(const SNLDesign* model) {
  return model->isPrimitive() && !Modeling::isSequential(model) && !NLDB0::isMemory(model) &&
         !isLatch(model);
}

SNLInstTerm* getTermOfRole(const SNLInstance* instance, Role role) {
  for (auto* term : instance->getInstTerms())
    if (Modeling::getTermRole(term->getBitTerm()) == role) return term;
  return nullptr;
}

ClockSource getRegisterClock(const SNLInstance* instance, bool throughModules = false) {
  const auto* clock = getTermOfRole(instance, Role::Clock);
  if (!clock || !clock->getNet()) return {};
  auto source = getClockSource(clock->getNet(), throughModules);
  if (NLDB0::isDFFN(instance->getModel())) source.rising = !source.rising;
  return source;
}

// The nets that `nets` follow without a register in between, themselves
// included, also through the modules below. A register is passed through its
// terms of `roles`, and a memory through its clock when `roles` has it. `all`
// also gets the nets inside the modules below.
Nets getFollowedNets(
  std::vector<const SNLBitNet*> nets, const std::vector<Role>& roles, Nets* all = nullptr) {
  Nets followed;
  while (nets.size() != 0) {
    const auto* net = nets.back();
    nets.pop_back();
    if (!net || !followed.insert(net).second) continue;
    if (all) all->insert(net);
    const auto* driver = getDrivingTerm(net);
    if (!driver) continue;
    const auto* instance = driver->getInstance();
    const auto* model = instance->getModel();
    Nets inside;
    if (!model->isPrimitive())
      inside = getFollowedNets({driver->getBitTerm()->getNet()}, roles, all);
    for (const auto* term : instance->getInstTerms()) {
      const auto role = Modeling::getTermRole(term->getBitTerm());
      if (term->getDirection() == SNLTerm::Direction::Output ||
          ((isRegister(model) || role == Role::Clock) &&
           std::find(roles.begin(), roles.end(), role) == roles.end()))
        continue;
      if (model->isPrimitive() || inside.contains(term->getBitTerm()->getNet()))
        nets.push_back(term->getNet());
    }
  }
  return followed;
}

// The nets that `nets` follow without a register in between, in all modules:
// also through the inputs of their module, in the modules above.
Nets getFollowedNetsOfDesign(std::vector<const SNLBitNet*> nets) {
  Nets all;
  while (nets.size() != 0) {
    Nets inside;
    getFollowedNets(nets, {}, &inside);
    nets.clear();
    for (const auto* net : inside) {
      if (!all.insert(net).second) continue;
      for (const auto* term : net->getBitTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Output) continue;
        for (const auto* instance : net->getDesign()->getSlaveInstances())
          if (const auto* outside = instance->getInstTerm(term)->getNet();
              outside && !all.contains(outside))
            nets.push_back(outside);
      }
    }
  }
  return all;
}

// Whether one of `data` follows a signal that also makes `clocks` change, in
// their module or, through its ports, in a module above.
bool followClocks(
  const std::vector<const SNLBitNet*>& data, const std::vector<const SNLBitNet*>& clocks) {
  if (data.size() == 0 || clocks.size() == 0) return false;
  const auto followed = getFollowedNets(data, {});
  const auto causes = getFollowedNets(clocks, {Role::Clock});
  if (std::any_of(causes.begin(), causes.end(), [&](const auto* net) {
        return !net->isConstant() && followed.contains(net);
      })) {
    return true;
  }
  for (const auto* instance : data.front()->getDesign()->getSlaveInstances()) {
    const auto above = [&](const Nets& nets) {
      std::vector<const SNLBitNet*> connected;
      for (const auto* net : nets) {
        for (const auto* term : net->getBitTerms()) {
          const auto* outside = instance->getInstTerm(term)->getNet();
          if (term->getDirection() != SNLTerm::Direction::Output && outside)
            connected.push_back(outside);
        }
      }
      return connected;
    };
    if (followClocks(above(followed), above(causes))) return true;
  }
  return false;
}

} // namespace

bool SNLSVConstructorImpl::losesCondition(const TimingControl& timing) {
  std::vector<const TimingControl*> events {&timing};
  if (timing.kind == slang::ast::TimingControlKind::EventList) {
    const auto& listed = timing.as<slang::ast::EventListControl>().events;
    events.assign(listed.begin(), listed.end());
  } else if (timing.kind != slang::ast::TimingControlKind::SignalEvent) {
    return false;
  }
  const std::function<bool(const slang::syntax::SyntaxNode&)> loses =
    [&](const slang::syntax::SyntaxNode& node) {
      using namespace slang::syntax;
      const bool signal = node.kind == SyntaxKind::SignalEventExpression;
      if (node.kind == SyntaxKind::IffPropertyExpr ||
          (signal && node.as<SignalEventExpressionSyntax>().iffClause)) {
        return std::none_of(events.begin(), events.end(), [&](const auto* event) {
          return event->sourceRange == node.sourceRange();
        });
      }
      // The parts of one event are expressions: an event that one of them
      // holds is another one.
      if (signal || node.kind == SyntaxKind::SimpleSequenceExpr) return false;
      for (size_t i = 0; i < node.getChildCount(); ++i)
        if (const auto* child = node.childNode(i); child && loses(*child)) return true;
      return false;
    };
  return timing.syntax && loses(*timing.syntax);
}

std::optional<SNLSVConstructorImpl::ClockingEdge> SNLSVConstructorImpl::getClockingEdge(
  const slang::ast::ClockingBlockSymbol& clocking) {
  // A clocking event that is the name of another clocking block (IEEE
  // 1800-2017, 14.10) comes after that one, in the same time step: no order is
  // given between the blocks that wait for the one and for the other.
  const auto& timing = clocking.getEvent();
  if (timing.kind != slang::ast::TimingControlKind::SignalEvent || losesCondition(timing))
    return std::nullopt;
  const auto& event = timing.as<slang::ast::SignalEventControl>();
  if (event.edge != slang::ast::EdgeKind::PosEdge && event.edge != slang::ast::EdgeKind::NegEdge)
    return std::nullopt;
  return ClockingEdge{&event.expr, event.edge, event.iffCondition};
}

bool SNLSVConstructorImpl::isInChecker(const Symbol& symbol) {
  for (const auto* scope = symbol.getParentScope();
       scope && scope->asSymbol().kind != SymbolKind::InstanceBody;
       scope = scope->asSymbol().getHierarchicalParent())
    if (scope->asSymbol().kind == SymbolKind::CheckerInstanceBody) return true;
  return false;
}

const slang::ast::ValueSymbol* SNLSVConstructorImpl::followEventControl(
  const TimingControl& timing, const Statement& body, bool& assigns) {
  using slang::ast::ValueExpressionBase;
  using slang::ast::ExpressionKind;
  const auto visitReads = [](const auto& part, const auto& visit) {
    part.visit(slang::ast::makeVisitor(
      [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
      [&](auto&, const slang::ast::NamedValueExpression& value) { visit(value); },
      [&](auto&, const slang::ast::HierarchicalValueExpression& value) { visit(value); }));
  };
  // By event, the signals with the level that they have when it wakes the
  // block; what the event control uses, and the reads of the tests that it
  // stands for.
  using Known = std::vector<std::pair<const Expression*, bool>>;
  std::vector<Known> events;
  std::unordered_set<const Symbol*> used;
  std::unordered_set<const Expression*> tests;
  // What an edge says about the signals behind it (11.4.7 and 11.4.8): when
  // `a & b` has risen both are 1, when `a | b` has fallen both are 0, and
  // `!a` has the other level than `a`.
  const std::function<void(const Expression*, bool, Known&)> learn =
    [&](const Expression* signal, bool level, Known& known) {
      signal = signal ? stripConversions(*signal) : nullptr;
      if (!signal || signal->type->isSigned() || signal->type->getBitWidth() != 1) return;
      if (signal->kind == ExpressionKind::UnaryOp) {
        const auto& unary = signal->as<slang::ast::UnaryExpression>();
        if (unary.op == slang::ast::UnaryOperator::LogicalNot ||
            unary.op == slang::ast::UnaryOperator::BitwiseNot)
          learn(&unary.operand(), !level, known);
      } else if (signal->kind == ExpressionKind::BinaryOp) {
        using Operator = slang::ast::BinaryOperator;
        const auto& binary = signal->as<slang::ast::BinaryExpression>();
        const bool both = level
          ? binary.op == Operator::BinaryAnd || binary.op == Operator::LogicalAnd
          : binary.op == Operator::BinaryOr || binary.op == Operator::LogicalOr;
        if (both)
          for (const auto* operand : {&binary.left(), &binary.right()})
            learn(operand, level, known);
      } else if (ValueExpressionBase::isKind(signal->kind) ||
                 signal->kind == ExpressionKind::ElementSelect ||
                 signal->kind == ExpressionKind::MemberAccess) {
        known.emplace_back(signal, level);
      }
    };
  auto visitEvents = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::SignalEventControl& event) {
      const auto use = [&](const ValueExpressionBase& value) { used.insert(&value.symbol); };
      visitReads(event.expr, use);
      if (event.iffCondition)
        visitReads(*event.iffCondition, [&](const ValueExpressionBase& value) {
          use(value);
          tests.insert(&value);
        });
      Known& known = events.emplace_back();
      if (event.edge == slang::ast::EdgeKind::PosEdge ||
          event.edge == slang::ast::EdgeKind::NegEdge)
        learn(&event.expr, event.edge == slang::ast::EdgeKind::PosEdge, known);
    });
  timing.visit(visitEvents);
  // A signal of two events has the level of neither for sure.
  const auto count = [&](const Expression* signal) {
    size_t found = 0;
    for (const Known& known : events)
      found += std::any_of(known.begin(), known.end(),
        [&](const auto& other) { return sameLhs(other.first, signal); });
    return found;
  };
  std::vector<const Expression*> twice;
  for (const Known& known : events)
    for (const auto& [signal, _] : known)
      if (count(signal) > 1) twice.push_back(signal);
  for (Known& known : events)
    std::erase_if(known, [&](const auto& entry) {
      return std::find(twice.begin(), twice.end(), entry.first) != twice.end();
    });
  // The reads of a part that are the signal get its level. A selected bit or
  // member is the signal only where the same one is read.
  std::unordered_set<const Expression*> given;
  const auto give = [&](const Statement& part, const Expression& signal, bool level) {
    if (ValueExpressionBase::isKind(signal.kind)) {
      visitReads(part, [&](const ValueExpressionBase& value) {
        if (&value.symbol == &signal.as<ValueExpressionBase>().symbol)
          eventControlReads_.emplace(&value, level);
      });
      return;
    }
    const auto same = [&](const Expression& read) {
      if (!sameLhs(&read, &signal)) return false;
      eventControlReads_.emplace(&read, level);
      visitReads(read, [&](const ValueExpressionBase& value) { given.insert(&value); });
      return true;
    };
    part.visit(slang::ast::makeVisitor(
      [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
      [&](auto& self, const slang::ast::ElementSelectExpression& read) {
        if (!same(read)) self.visitDefault(read);
      },
      [&](auto& self, const slang::ast::MemberAccessExpression& read) {
        if (!same(read)) self.visitDefault(read);
      }));
  };
  // The first test of a block with two events is the one of its clear: the
  // clock wakes what stands behind it.
  const slang::ast::ConditionalStatement* first = nullptr;
  if (events.size() == 1) {
    for (const auto& [signal, level] : events.front()) give(body, *signal, level);
  } else {
    body.visit(slang::ast::makeVisitor(
      [&](auto&, const slang::ast::ConditionalStatement& statement) {
        if (!first) first = &statement;
      }));
    bool tested = false;
    for (size_t i = 0; i < events.size(); ++i) {
      if (events[i].size() != 1) continue;
      const auto& [clear, level] = events[i].front();
      if (!first || first->conditions.size() != 1 ||
          getControlConditionActiveLevel(*first->conditions.front().expr, *clear) != level)
        continue;
      tested = true;
      visitReads(*first->conditions.front().expr,
        [&](const ValueExpressionBase& value) { tests.insert(&value); });
      give(first->ifTrue, *clear, level);
      if (!first->ifFalse) continue;
      give(*first->ifFalse, *clear, !level);
      // With two events the other one has woken that branch. With more, which
      // of them is not known there.
      if (events.size() == 2)
        for (const auto& [signal, risen] : events[1 - i]) give(*first->ifFalse, *signal, risen);
    }
    // Without such a test, a block with two events is built at both levels
    // of the one signal of its event control that it reads: each read has
    // the level that the signal has as the block runs (17.5, the printed
    // example with `local_sig <= rst`).
    if (!tested && events.size() == 2) {
      std::unordered_set<const Symbol*> read;
      visitReads(body, [&](const ValueExpressionBase& value) {
        if (used.contains(&value.symbol)) read.insert(&value.symbol);
      });
      for (const Known& known : events) {
        if (read.size() != 1 || known.size() != 1 ||
            !ValueExpressionBase::isKind(known.front().first->kind) ||
            &known.front().first->as<ValueExpressionBase>().symbol != *read.begin())
          continue;
        visitReads(body, [&](const ValueExpressionBase& value) {
          if (&value.symbol == *read.begin()) tests.insert(&value);
        });
        levelReadOfChecker_ = *read.begin();
      }
    }
  }
  const slang::ast::ValueSymbol* unknown = nullptr;
  // 9.4.2: a block that assigns what wakes it runs again from its own
  // assignment. The values that the reads get above are not those of a target.
  assigns = false;
  body.visit(slang::ast::makeVisitor(
    [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
    [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
      visitReads(assignment.left(), [&](const ValueExpressionBase& value) {
        if (used.contains(&value.symbol)) {
          unknown = &value.symbol;
          assigns = true;
        }
      });
      self.visitDefault(assignment);
    }));
  if (unknown) return unknown;
  visitReads(body, [&](const ValueExpressionBase& value) {
    if (used.contains(&value.symbol) && !eventControlReads_.contains(&value) &&
        !given.contains(&value) && !tests.contains(&value))
      unknown = &value.symbol;
  });
  return unknown;
}

bool SNLSVConstructorImpl::isDeclaredInModule(
  const Symbol& symbol, const InstanceBodySymbol& body) {
  for (const auto* scope = symbol.getParentScope(); scope;
       scope = scope->asSymbol().getHierarchicalParent()) {
    if (scope == &body) return true;
    if (scope->asSymbol().kind != SymbolKind::InstanceBody) continue;
    // The members of an interface instance become those of its module.
    const auto* owner = scope->asSymbol().as<InstanceBodySymbol>().parentInstance;
    if (!owner || !owner->isInterface()) return false;
  }
  return false;
}

bool SNLSVConstructorImpl::isNamedOutsideActionBlocks(
  const InstanceBodySymbol& body, const slang::ast::ValueSymbol& symbol) {
  const auto [found, isNew] = namedOutsideActionBlocks_.try_emplace(&body);
  if (isNew) {
    auto& named = found->second;
    auto visitor = slang::ast::makeVisitor(
      [&](auto&, const slang::ast::ValueExpressionBase& value) { named.insert(&value.symbol); },
      [&](auto& self, const slang::ast::ConcurrentAssertionStatement& statement) {
        statement.propertySpec.visit(self);
      },
      [&](auto& self, const slang::ast::ImmediateAssertionStatement& statement) {
        statement.cond.visit(self);
      });
    body.visit(visitor);
  }
  return found->second.contains(&symbol);
}

bool SNLSVConstructorImpl::isWrittenByActionBlocksOnly(
  const InstanceBodySymbol& body, const slang::ast::ValueSymbol& symbol) {
  const auto [found, isNew] = actionBlockWrites_.try_emplace(&body);
  if (isNew) {
    auto& writes = found->second;
    bool inside = false;
    const auto written = [&](const Expression& target) {
      const Expression* root = &target;
      for (;;) {
        if (root->kind == slang::ast::ExpressionKind::ElementSelect) {
          root = &root->as<slang::ast::ElementSelectExpression>().value();
        } else if (root->kind == slang::ast::ExpressionKind::RangeSelect) {
          root = &root->as<slang::ast::RangeSelectExpression>().value();
        } else if (root->kind == slang::ast::ExpressionKind::MemberAccess) {
          root = &root->as<slang::ast::MemberAccessExpression>().value();
        } else {
          break;
        }
      }
      if (slang::ast::ValueExpressionBase::isKind(root->kind))
        (inside ? writes.inside : writes.outside).insert(
          &root->as<slang::ast::ValueExpressionBase>().symbol);
    };
    const auto actions = [&](auto& self, const Statement* ifTrue, const Statement* ifFalse) {
      const bool before = std::exchange(inside, true);
      if (ifTrue) ifTrue->visit(self);
      if (ifFalse) ifFalse->visit(self);
      inside = before;
    };
    auto visitor = slang::ast::makeVisitor(
      [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
        written(assignment.left());
        self.visitDefault(assignment);
      },
      [&](auto& self, const slang::ast::UnaryExpression& unary) {
        using slang::ast::UnaryOperator;
        if (unary.op == UnaryOperator::Preincrement || unary.op == UnaryOperator::Predecrement ||
            unary.op == UnaryOperator::Postincrement || unary.op == UnaryOperator::Postdecrement)
          written(unary.operand());
        self.visitDefault(unary);
      },
      [&](auto& self, const slang::ast::ConcurrentAssertionStatement& statement) {
        actions(self, statement.ifTrue, statement.ifFalse);
      },
      [&](auto& self, const slang::ast::ImmediateAssertionStatement& statement) {
        actions(self, statement.ifTrue, statement.ifFalse);
      });
    body.visit(visitor);
  }
  return found->second.inside.contains(&symbol) && !found->second.outside.contains(&symbol);
}

bool SNLSVConstructorImpl::isBehindInterfacePort(
  SNLDesign* design, const slang::ast::ClockingBlockSymbol& clocking) const {
  const auto open = openInterfaceTerms_.find(design);
  if (open == openInterfaceTerms_.end()) return false;
  bool any = false;
  bool known = true;
  auto reads = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      any = true;
      known = known && std::any_of(open->second.begin(), open->second.end(),
        [&](const auto& entry) { return entry.first == &value.symbol; });
    });
  clocking.getEvent().visit(reads);
  for (const auto& sampled : clocking.members())
    if (sampled.kind == SymbolKind::ClockVar)
      if (const auto* signal = sampled.as<slang::ast::ClockVarSymbol>().getInitializer())
        signal->visit(reads);
  return any && known;
}

bool SNLSVConstructorImpl::isOwnInterfaceSignal(
  const slang::ast::HierarchicalValueExpression& value) {
  if (value.ref.isViaIfacePort())
    return value.symbol.kind == SymbolKind::Variable || value.symbol.kind == SymbolKind::Net ||
      value.symbol.kind == SymbolKind::ModportPort;
  if (value.symbol.kind != SymbolKind::Variable && value.symbol.kind != SymbolKind::Net)
    return false;
  if (value.ref.isUpward() || value.ref.path.size() < 2) return false;
  for (size_t i = 0; i + 1 < value.ref.path.size(); ++i) {
    const auto& symbol = *value.ref.path[i].symbol;
    if (symbol.kind == SymbolKind::Instance) {
      if (!symbol.as<InstanceSymbol>().isInterface()) return false;
    } else if (symbol.kind != SymbolKind::InstanceArray &&
               symbol.kind != SymbolKind::GenerateBlock &&
               symbol.kind != SymbolKind::GenerateBlockArray) {
      return false;
    }
  }
  return true;
}

const char* SNLSVConstructorImpl::getWaitFailure(
  const Statement& stmt, const InstanceBodySymbol& body) {
  const char* failure = nullptr;
  std::unordered_set<const Symbol*> called;
  stmt.visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::DisableStatement&) { failure = "a `disable` statement"; },
    [&](auto&, const slang::ast::VariableDeclStatement& declared) {
      const auto* value = declared.symbol.getInitializer();
      if (!value) return;
      if (declared.symbol.lifetime == slang::ast::VariableLifetime::Static)
        failure = "a static variable with an initial value";
      else if (const auto* found = getWaitFailure(*value, body))
        failure = found;
    },
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      if (const auto* found = getWaitFailure(value, body)) failure = found;
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      self.visitDefault(call);
      if (call.isSystemCall()) return;
      const auto* subroutine = std::get<0>(call.subroutine);
      if (called.insert(subroutine).second) subroutine->getBody().visit(self);
    }));
  return failure;
}

const char* SNLSVConstructorImpl::getWaitFailure(
  const Expression& expr, const InstanceBodySymbol& body) {
  const char* failure = nullptr;
  expr.visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::ValueExpressionBase& value) {
      const auto& symbol = value.symbol;
      // A signal of a clocking block of another module has its register in
      // the module that reads it: see createClockingBlockRegisters().
      if ((symbol.kind != SymbolKind::Variable && symbol.kind != SymbolKind::Net) ||
          (value.kind == slang::ast::ExpressionKind::HierarchicalValue &&
           value.as<slang::ast::HierarchicalValueExpression>().ref.isViaIfacePort())) {
        return;
      }
      // A variable of a called function belongs to the call.
      for (const auto* scope = symbol.getParentScope(); scope;
           scope = scope->asSymbol().getParentScope())
        if (scope->asSymbol().kind == SymbolKind::Subroutine) return;
      if (!isDeclaredInModule(symbol, body)) failure = "a path to a signal of another module";
    }));
  return failure;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::getDeclaredBits(
  SNLDesign* design, const slang::ast::ValueSymbol& value) {
  auto* net = getLoweredValueSymbolNet(design, value);
  if (!net) net = design->getNet(NLName(getLoweredSymbolName(value)));
  return net ? collectBits(net) : std::vector<SNLBitNet*>{};
}

const slang::ast::ClockingBlockSymbol* SNLSVConstructorImpl::getWaitedClockingBlock(
  const slang::ast::SignalEventControl& event) {
  if (event.expr.kind != slang::ast::ExpressionKind::ArbitrarySymbol) return nullptr;
  const auto& symbol = *event.expr.as<slang::ast::ArbitrarySymbolExpression>().symbol;
  return symbol.kind == SymbolKind::ClockingBlock
    ? &symbol.as<slang::ast::ClockingBlockSymbol>() : nullptr;
}

SNLNet* SNLSVConstructorImpl::createClockingBlockValue(
  SNLDesign* design,
  const slang::ast::ClockVarSymbol& value,
  const std::optional<slang::SourceRange>& sourceRange) {
  // IEEE 1800-2017, 14.16: a value driven through a clocking block has its
  // own schedule. It is refused rather than lost.
  if (value.direction != slang::ast::ArgumentDirection::In &&
      (value.direction != slang::ast::ArgumentDirection::InOut ||
       getDriverAnalysis().getDrivers(value).size() != 0)) {
    reportUnsupportedError("Unsupported clocking block signal '" + std::string(value.name) +
      "': the design drives it through the clocking block (IEEE 1800-2017 14.16)", sourceRange);
    return nullptr;
  }
  const auto baseName = getLoweredSymbolName(value);
  auto name = baseName;
  for (size_t suffix = 0; design->getNet(NLName(name));)
    name = baseName + "_" + std::to_string(suffix++);
  auto* net = getOrCreateNet(design, name, value.getType());
  if (!net) return nullptr; // LCOV_EXCL_LINE the type was checked before
  setLoweredValueSymbolNet(design, value, net);
  annotateSourceInfo(net, getSourceRange(value), true);
  clockingBlocks_[design].values.push_back(&value);
  return net;
}

SNLBitNet* SNLSVConstructorImpl::getClockingConditionNet(
  SNLDesign* design, const ClockingEdge& edge) {
  // IEEE 1800-2017, 9.4.2.3 and 14.3: the condition is read when the edge
  // comes, before the registers of the edge change.
  auto* net = resolveConditionNet(design, *edge.condition, "clocking_event",
    getSourceRange(*edge.condition));
  if (net) clockingConditions_.insert(net);
  return net;
}

void SNLSVConstructorImpl::createClockingBlockRegisters(
  SNLDesign* design, const InstanceBodySymbol& body) {
  const auto found = clockingBlocks_.find(design);
  if (found == clockingBlocks_.end()) return;
  const auto* savedSequentialSymbol = activeSequentialASTSymbol_;
  const auto restoreSequentialSymbol = slang::ScopeGuard([&] {
    activeSequentialASTSymbol_ = savedSequentialSymbol;
  });
  // IEEE 1800-2017, 14.13: a signal read through a clocking block has the
  // value that the signal had just before the last clocking event: a register
  // on that event holds it, and keeps it at an edge where the condition of the
  // event is false (9.4.2.3). The default skew #1step is the only one taken
  // (14.3 and 14.4). Clause 14 gives no value before the first event: the
  // register has any value there. The signal can be an expression (14.5).
  for (const auto* value : std::exchange(found->second.values, {})) {
    const auto& clocking =
      value->getParentScope()->asSymbol().as<slang::ast::ClockingBlockSymbol>();
    const auto sourceRange = getSourceRange(*value);
    const auto refuse = [&](const std::string& reason) {
      reportUnsupportedError("Unsupported clocking block signal '" + std::string(value->name) +
        "' read by the design: " + reason, sourceRange);
    };
    const auto skew = value->inputSkew.hasValue()
      ? value->inputSkew : clocking.getDefaultInputSkew();
    if (skew.edge != slang::ast::EdgeKind::None ||
        (skew.delay && skew.delay->kind != slang::ast::TimingControlKind::OneStepDelay)) {
      refuse("its input skew is not #1step");
      continue;
    }
    const auto edge = getClockingEdge(clocking);
    if (!edge) {
      refuse("its clocking block is not on one edge of a signal");
      continue;
    }
    const auto* signal = value->getInitializer();
    // The block can be one of another module, read by its path (14.7 and
    // 23.6), and its signal a path into another module (14.5): what the block
    // reads comes to this module as a path that the design reads does. A
    // block of an interface port has its signals as ports of the module
    // (14.9 and 25.5).
    bool reached = true;
    if (!isBehindInterfacePort(design, clocking))
      for (const auto* read : {signal, edge->clock, edge->condition})
        if (read) reached = createDesignReferences(design, body, *read, sourceRange) && reached;
    if (!reached) {
      refuse("its clocking block reads a signal that this module cannot reach");
      continue;
    }
    if (signal && slang::ast::ValueExpressionBase::isKind(signal->kind))
      createInferredMemoryNet(design, signal->as<slang::ast::ValueExpressionBase>().symbol);
    const auto held = collectBits(getLoweredValueSymbolNet(design, *value));
    std::vector<SNLBitNet*> data;
    if (auto* net = signal ? resolveExpressionNet(design, *signal) : nullptr)
      data = collectBits(net);
    else if (signal)
      resolveExpressionBits(design, *signal, held.size(), data);
    auto* clock = resolveClockNet(design, *edge->clock);
    auto* condition = edge->condition ? getClockingConditionNet(design, *edge) : nullptr;
    if (!clock || held.size() == 0 || data.size() != held.size() ||
        (edge->condition && !condition)) {
      refuse("its signal or its clocking event cannot be resolved");
      continue;
    }
    if (edge->edge == slang::ast::EdgeKind::NegEdge)
      clock = createNotBitGate(design, clock, sourceRange);
    activeSequentialASTSymbol_ = value;
    for (size_t bit = 0; bit < held.size(); ++bit) {
      if (condition) createDFFEInstance(design, clock, data[bit], condition, held[bit], sourceRange);
      else createDFFInstance(design, clock, data[bit], held[bit], sourceRange);
    }
    found->second.sampled.push_back({value, clock, std::move(data), held});
  }
}

void SNLSVConstructorImpl::orderClockingBlocks(
  SNLDesign* design, const InstanceBodySymbol& body) {
  createClockingBlockRegisters(design, body);
  connectDesignReferences(design, body);
  // The variables of the checkers of the module, for checkClockingBlocks().
  // Without assertions there are no checkers.
  const auto collect = [&](const Symbol& symbol) {
    if ((symbol.kind != SymbolKind::Variable && symbol.kind != SymbolKind::FormalArgument) ||
        !isInChecker(symbol)) {
      return;
    }
    if (auto* net = getLoweredValueSymbolNet(design, symbol.as<slang::ast::ValueSymbol>()))
      for (const auto* bit : collectBits(net)) checkerNets_.insert(bit);
  };
  if (options_.preserveAssertions) visitElaboratedNonGenerateMembers(body, collect);
  for (const auto& memory : inferredMemories_) {
    if (!memory.lowered || !memory.stateSymbol || !isInChecker(*memory.stateSymbol)) continue;
    for (const auto& port : memory.readPorts)
      if (port.dataNet)
        for (const auto* bit : port.dataNet->getBits()) checkerNets_.insert(bit);
  }
  // With assertions the registers of these blocks have a mark, and the model of
  // the netlist gives them the values of their moment (NLDB0::UpdateRegion).
  const bool marked = options_.preserveAssertions;
  if (marked) moduleBodies_.emplace_back(design, &body);
  const auto found = clockingBlocks_.find(design);
  if (found == clockingBlocks_.end()) return;
  auto blocks = std::move(found->second);
  clockingBlocks_.erase(found);

  // IEEE 1800-2017, 14.13: the event of a clocking block comes in the Observed
  // region, once the block has sampled its signals. No active and no
  // nonblocking event is left then (4.5; A. Lööw, "The Simulation Semantics of
  // Synthesisable Verilog", 2025, 4.1, gives the same loop over the regions):
  // the registers of the clocking event have their new values. So the
  // registers of a block that waits for the name load what their logic gives
  // for the values after the edge: logic is evaluated again when a value it
  // reads changes (4.9.1 and 9.2.2.2.1). 14.10 reads the name as the clocking
  // event itself, which 14.13 makes precise. The registers of such blocks are
  // updated later still, all of them together (4.9.4 and 10.4.2): each reads
  // the others, and itself, before that update. Two clocking blocks on the
  // same event share it (14.6). An input, a register of another clock, a
  // latch, a memory and a module below also have a value after the edge: these
  // are left out where the registers have no mark.
  std::unordered_map<const SNLInstance*, const slang::ast::ClockingBlockSymbol*> samplers;
  for (const auto& sampled : blocks.sampled)
    for (const auto* held : sampled.held)
      if (const auto* driver = getDrivingTerm(held))
        samplers.emplace(driver->getInstance(),
          &sampled.value->getParentScope()->asSymbol().as<slang::ast::ClockingBlockSymbol>());
  // The registers of a checker load sampled values, also on such an event
  // (17.5): what their logic gives before the edge.
  for (const auto& wait : blocks.waits)
    if (!wait.checker) waitingRegisters_.insert(wait.registers.begin(), wait.registers.end());
  // The netlist has no delays: a signal that a delay holds back has its old
  // value when a block that waits for a clocking block runs (9.4.1, 9.4.5 and
  // 10.3.3).
  Nets delayed;
  // The variables and nets of the module.
  Nets declared;
  std::vector<Nets> assignedAtOnce;
  if (waitingRegisters_.size() != 0) {
    for (const auto* value : collectDelayedSignals(body))
      for (const auto* bit : getDeclaredBits(design, *value)) delayed.insert(bit);
    for (const auto& [value, nets] : loweredValueSymbolNets_) {
      const auto own = nets.find(design);
      if (value->kind == SymbolKind::ClockVar || own == nets.end()) continue;
      for (const auto* bit : collectBits(own->second)) declared.insert(bit);
    }
    for (const auto* term : design->getBitTerms())
      if (term->getNet()) declared.insert(term->getNet());
    for (const auto& wait : blocks.waits) {
      auto& nets = assignedAtOnce.emplace_back();
      for (const auto* value : wait.assignedAtOnce)
        for (const auto* bit : getDeclaredBits(design, *value)) nets.insert(bit);
    }
  }
  const auto followsSample = [&](const SNLBitNet* net) {
    const auto followed = getFollowedNets({net}, {});
    return std::any_of(followed.begin(), followed.end(), [&](const auto* source) {
      const auto* driver = getDrivingTerm(source);
      return driver && samplers.contains(driver->getInstance());
    });
  };
  for (const auto& wait : blocks.waits) {
    const auto edge = getClockingEdge(*wait.clocking);
    if (wait.registers.size() == 0 || !edge) continue;
    const auto* clockTerm = getTermOfRole(wait.registers.front(), Role::Clock);
    const auto sameEvent = [&](const slang::ast::ClockingBlockSymbol& clocking) {
      const auto other = getClockingEdge(clocking);
      return &clocking == wait.clocking ||
        (other && !other->condition && !edge->condition && other->edge == edge->edge &&
         sameLhs(other->clock, edge->clock));
    };
    std::string failure;
    ClockSource source;
    // A net that rises at the clocking event.
    SNLBitNet* clock = nullptr;
    std::unordered_map<SNLBitNet*, SNLBitNet*> after;
    Nets open;
    const auto fail = [&](const std::string& reason, const SNLBitNet* net) -> SNLBitNet* {
      if (failure.size() == 0) {
        failure = reason;
        if (net && !net->isUnnamed()) failure += " ('" + net->getName().getString() + "')";
      }
      return nullptr;
    };
    const auto choose = [&](SNLBitNet* select, SNLBitNet* no, SNLBitNet* yes) -> SNLBitNet* {
      auto* chosen = SNLScalarNet::create(design);
      createMux2Instance(design, select, no, yes, chosen, wait.sourceRange);
      return chosen;
    };
    std::function<SNLBitNet*(SNLBitNet*)> getAfter;
    // The value of a register once the edge has passed: what it loads there
    // (4.9.4), unless its asynchronous reset or set is active after the edge,
    // which changes it again in the same time step (9.4.2).
    const auto loaded = [&](const SNLInstTerm* output) -> SNLBitNet* {
      const auto* instance = output->getInstance();
      const auto* model = instance->getModel();
      if (getTermOfRole(instance, Role::AsyncLoad))
        return fail("a register with an asynchronous load", output->getNet());
      const auto* outputBit = dynamic_cast<const SNLBusTermBit*>(output->getBitTerm());
      const SNLBitTerm* data = outputBit
        ? static_cast<const SNLBitTerm*>(
            model->getBusTerm(NLName("D"))->getBit(outputBit->getBit()))
        : model->getScalarTerm(NLName("D"));
      auto* value = instance->getInstTerm(data)->getNet();
      if (const auto* enable = getTermOfRole(instance, Role::Enable))
        value = choose(enable->getNet(), output->getNet(), value);
      for (const auto role : {Role::SyncReset, Role::SyncSet, Role::AsyncReset, Role::AsyncSet}) {
        const auto* control = getTermOfRole(instance, role);
        if (!control) continue;
        auto* constant = static_cast<SNLBitNet*>(
          getConstNet(design, role == Role::SyncSet || role == Role::AsyncSet));
        const bool low =
          Modeling::getActiveLevel(control->getBitTerm()) == Modeling::SNLActiveLevel::Low;
        const auto force = [&](SNLBitNet* active) {
          value = choose(active, low ? constant : value, low ? value : constant);
        };
        force(control->getNet());
        if (role == Role::SyncReset || role == Role::SyncSet) continue;
        auto* active = getAfter(control->getNet());
        if (!active) return nullptr;
        if (active != control->getNet()) force(active);
      }
      return value;
    };
    getAfter = [&](SNLBitNet* net) -> SNLBitNet* {
      // What a checker computes changes in the Reactive regions, after such a
      // block has run (17.7.3 and 4.5).
      if (!net || net->isConstant() || wait.checker) return net;
      if (const auto known = after.find(net); known != after.end()) return known->second;
      auto* driver = getDrivingTerm(net);
      auto* instance = driver ? driver->getInstance() : nullptr;
      auto* model = instance ? instance->getModel() : nullptr;
      if (checkerNets_.contains(net)) {
        if (!marked || (model && isRegister(model))) return net;
        auto* before = SNLScalarNet::create(design);
        createDFFInstance(design, clock, net, before, wait.sourceRange);
        NLDB0::setUpdateRegion(
          getDrivingTerm(before)->getInstance(), NLDB0::UpdateRegion::Sample);
        return after[net] = before;
      }
      if (delayed.contains(net)) return fail("a signal that a delay holds back", net);
      if (marked && (!model || (!isRegister(model) && !isLogic(model)))) return net;
      if (!driver) return fail("an input of the module, or a signal without one driver", net);
      if (!isRegister(model) && !isLogic(model))
        return fail("a latch, a memory or an output of another module", net);
      if (!open.insert(net).second) return marked ? net : fail("a loop without a clock", net);
      // 14.13 gives the new value to a block that reads the clocking block
      // itself. What another signal makes of it is a further event, before or
      // after the block (4.7 and 4.9.1).
      if (isLogic(model) && declared.contains(net) && followsSample(net))
        return fail("a signal that follows one of a clocking block", net);
      if (isRegister(model)) {
        if (!marked && getRegisterClock(instance, true) != source)
          return fail("a register of another clock", net);
        if (waitingRegisters_.contains(instance)) {
          // 4.7: the order of two processes is open, and `=` writes at once.
          for (size_t other = 0; other < blocks.waits.size(); ++other)
            if (&blocks.waits[other] != &wait && assignedAtOnce[other].contains(net))
              return fail("a variable that another such block assigns with `=`", net);
          return after[net] = net;
        }
        if (marked) return net;
        if (const auto sampler = samplers.find(instance);
            sampler != samplers.end() && !sameEvent(*sampler->second))
          return fail("a signal of another clocking block, whose event is not the same", net);
        return after[net] = loaded(driver);
      }
      std::vector<std::pair<SNLBitTerm*, SNLBitNet*>> inputs;
      bool changed = false;
      for (auto* term : instance->getInstTerms()) {
        if (term->getDirection() != SNLTerm::Direction::Input || !term->getNet()) continue;
        auto* input = getAfter(term->getNet());
        if (!input) return nullptr;
        changed = changed || input != term->getNet();
        inputs.emplace_back(term->getBitTerm(), input);
      }
      SNLInstance* copy = nullptr;
      if (changed) {
        copy = SNLInstance::create(design, model);
        annotateSourceInfo(copy, wait.sourceRange);
        for (auto* parameter : instance->getInstParameters())
          SNLInstParameter::create(copy, parameter->getParameter(), parameter->getValue());
        for (const auto& [term, input] : inputs) copy->getInstTerm(term)->setNet(input);
      }
      for (auto* term : instance->getInstTerms()) {
        if (term->getDirection() != SNLTerm::Direction::Output || !term->getNet()) continue;
        auto* output = term->getNet();
        if (copy) {
          output = SNLScalarNet::create(design);
          copy->getInstTerm(term->getBitTerm())->setNet(output);
        }
        after[term->getNet()] = output;
      }
      return after[net];
    };

    if (clockTerm && marked && !wait.checker) {
      clock = clockTerm->getNet();
      if (NLDB0::isDFFN(wait.registers.front()->getModel()))
        clock = createNotBitGate(design, clock, wait.sourceRange);
    }
    SNLBitNet* condition = nullptr;
    if (edge->condition && !(condition = getClockingConditionNet(design, *edge)))
      fail("a condition of the clocking event that cannot be resolved", nullptr);
    if (condition && marked) {
      if (wait.checker) {
        conditionedRegisters_.insert(wait.registers.begin(), wait.registers.end());
      } else {
        // What the condition was at the event, for the registers that change
        // after it.
        auto* atEvent = SNLScalarNet::create(design);
        createDFFInstance(design, clock, condition, atEvent, wait.sourceRange);
        condition = atEvent;
      }
    }
    for (auto* instance : wait.registers) {
      if (failure.size() != 0) break;
      source = getRegisterClock(instance, true);
      const auto* enable = getTermOfRole(instance, Role::Enable);
      std::vector<std::pair<SNLInstTerm*, SNLBitNet*>> connections;
      for (auto* term : instance->getInstTerms()) {
        const auto role = Modeling::getTermRole(term->getBitTerm());
        const bool control = role == Role::SyncReset || role == Role::SyncSet;
        if (role != Role::DataInput && role != Role::Enable && !control) continue;
        auto* value = getAfter(term->getNet());
        if (!value) break;
        // The event has a condition of its own, read before the edge: without
        // it the block does not run and the register keeps its value.
        if (condition && control &&
            Modeling::getActiveLevel(term->getBitTerm()) == Modeling::SNLActiveLevel::Low) {
          value = choose(condition, static_cast<SNLBitNet*>(getConstNet(design, true)), value);
        } else if (condition && (control || role == Role::Enable)) {
          value = createAndBitGate(design, condition, value, wait.sourceRange);
        } else if (condition && !enable) {
          const auto* data = dynamic_cast<const SNLBusTermBit*>(term->getBitTerm());
          const auto* model = instance->getModel();
          const SNLBitTerm* output = data
            ? static_cast<const SNLBitTerm*>(
                model->getBusTerm(NLName("Q"))->getBit(data->getBit()))
            : model->getScalarTerm(NLName("Q"));
          value = choose(condition, instance->getInstTerm(output)->getNet(), value);
        }
        connections.emplace_back(term, value);
      }
      if (failure.size() == 0)
        for (const auto& [term, value] : connections) term->setNet(value);
    }
    if (failure.size() != 0) {
      reportUnsupportedError(
        "Unsupported block that waits for a clocking block: its values after the clocking event "
        "(IEEE 1800-2017 14.13) depend on " + failure, wait.sourceRange);
    } else if (marked && !wait.checker) {
      auto& block = waitingBlocks_.emplace_back(WaitingBlock{wait.registers, wait.sourceRange, {}});
      for (const auto* value : wait.assignedAtOnce)
        for (const auto* bit : getDeclaredBits(design, *value)) block.assignedAtOnce.insert(bit);
    }
  }
  clockingSamples_.insert(clockingSamples_.end(),
    std::make_move_iterator(blocks.sampled.begin()), std::make_move_iterator(blocks.sampled.end()));
}

void SNLSVConstructorImpl::checkClockingBlocks() {
  Nets held;
  for (const auto& sampled : clockingSamples_)
    held.insert(sampled.held.begin(), sampled.held.end());
  const auto drives = [](const SNLInstance* instance, const Nets& nets) {
    for (const auto* term : instance->getInstTerms())
      if (term->getDirection() == SNLTerm::Direction::Output && nets.contains(term->getNet()))
        return true;
    return false;
  };

  // A clock that logic makes, such as a gate for the clock, can have both of
  // its edges in one time step: the logic follows the clock, and then what the
  // registers of that edge give it (IEEE 1800-2017, 4.4.2.2 and 4.4.2.4).
  Nets passed;
  const std::function<bool(const SNLBitNet*)> isMadeByLogic = [&](const SNLBitNet* clock) {
    const auto* net = getClockSource(clock).net;
    // A clock can pass through one module twice, as through two buffers.
    if (!net || !passed.insert(net).second) return false;
    if (const auto* driver = getDrivingTerm(net)) {
      const auto* model = driver->getInstance()->getModel();
      return model->isPrimitive() ? isLogic(model) : isMadeByLogic(driver->getBitTerm()->getNet());
    }
    for (const auto* term : net->getBitTerms())
      for (const auto* instance : net->getDesign()->getSlaveInstances())
        if (isMadeByLogic(instance->getInstTerm(term)->getNet())) return true;
    return false;
  };
  for (const auto& sampled : clockingSamples_) {
    const auto refuse = [&](const std::string& reason) {
      reportUnsupportedError("Unsupported clocking block signal '" +
        std::string(sampled.value->name) + "' read by the design: " + reason,
        getSourceRange(*sampled.value));
    };
    // IEEE 1800-2017, 14.4 and 4.4.2.1: the sampled value is the one right
    // before the clocking event, also for a signal that changes with the
    // clock. A register on that event finds such a signal changed (9.4.2).
    if (followClocks({sampled.data.begin(), sampled.data.end()}, {sampled.clock})) {
      refuse("its signal and the clock of its clocking block follow the same signal");
      continue;
    }
    // 14.13: a process that runs at the clocking event without waiting for the
    // clocking block reads the old or the new value, and no one value is
    // right. So does one on another clock that can run in the same time step
    // (4.7). The other edge of the clock comes in another time step, unless
    // logic makes the clock.
    auto otherEdge = getClockSource(sampled.clock, true);
    otherEdge.rising = !otherEdge.rising;
    passed.clear();
    const bool bothEdges = isMadeByLogic(sampled.clock);
    const char* reader = nullptr;
    const auto readBy = [&](const char* what) { if (!reader) reader = what; };
    // Follows `nets` through the logic of their module and through the modules
    // below. Returns the outputs of the module that they reach.
    const std::function<std::vector<const SNLBitTerm*>(std::vector<const SNLBitNet*>)> follow =
      [&](std::vector<const SNLBitNet*> nets) {
        std::vector<const SNLBitTerm*> outputs;
        Nets seen;
        while (nets.size() != 0) {
          const auto* net = nets.back();
          nets.pop_back();
          if (!net || !seen.insert(net).second) continue;
          if (clockingConditions_.contains(net)) readBy("the condition of a clocking event");
          for (const auto* term : net->getBitTerms())
            if (term->getDirection() != SNLTerm::Direction::Input) outputs.push_back(term);
          for (const auto* term : net->getInstTerms()) {
            const auto* instance = term->getInstance();
            const auto* model = instance->getModel();
            if (term->getDirection() == SNLTerm::Direction::Output ||
                waitingRegisters_.contains(instance)) {
              continue;
            }
            if (!model->isPrimitive()) {
              for (const auto* output : follow({term->getBitTerm()->getNet()}))
                nets.push_back(instance->getInstTerm(output)->getNet());
            } else if (NLDB0::isFormalProperty(model)) {
              // A sampled value has one value: the one before the time step.
              const auto reads = currentReads_.find(instance);
              if (reads == currentReads_.end()) continue;
              const auto& [events, atEvent, anyTime, atEachChange] = reads->second;
              if (!atEachChange && (atEvent.contains(net) || anyTime.contains(net)) &&
                  !std::all_of(events.begin(), events.end(), [&](const auto& event) {
                    auto source = getClockSource(event.first, true);
                    if (event.second == slang::ast::EdgeKind::NegEdge)
                      source.rising = !source.rising;
                    return !bothEdges && source == otherEdge &&
                      event.second != slang::ast::EdgeKind::None &&
                      event.second != slang::ast::EdgeKind::BothEdges;
                  })) {
                readBy("an assertion that reads its current value at a clock edge");
              }
            } else if (isLogic(model)) {
              for (const auto* output : instance->getInstTerms())
                if (output->getDirection() == SNLTerm::Direction::Output)
                  nets.push_back(output->getNet());
            } else if (!isRegister(model)) {
              readBy("a latch or a memory");
            } else if (Modeling::getTermRole(term->getBitTerm()) == Role::Clock) {
              readBy("the clock of a register");
            } else if ((bothEdges || getRegisterClock(instance, true) != otherEdge) &&
                       (!drives(instance, held) ||
                        Modeling::getTermRole(term->getBitTerm()) != Role::DataInput)) {
              readBy(drives(instance, checkerNets_) ? "a register of a checker"
                : bothEdges ? "a register, and logic makes the clock of the clocking block"
                : instance->getDesign() != otherEdge.net->getDesign()
                  ? "a register of another module"
                  : "a register that is not on the other edge of its clock");
            }
          }
        }
        return outputs;
      };
    std::vector<std::vector<const SNLBitNet*>> modules {
      {sampled.held.begin(), sampled.held.end()}};
    while (modules.size() != 0 && !reader) {
      const auto nets = std::move(modules.back());
      modules.pop_back();
      const auto outputs = follow(nets);
      if (outputs.size() == 0) continue;
      for (const auto* instance : outputs.front()->getDesign()->getSlaveInstances()) {
        modules.emplace_back();
        for (const auto* output : outputs)
          modules.back().push_back(instance->getInstTerm(output)->getNet());
      }
    }
    if (reader)
      refuse(std::string("it is read by ") + reader + ". Only a block of the module that waits for "
        "the clocking block, logic, a register of the module on the other edge of the clock and a "
        "sampled value of an assertion can read it");
  }

  // What a block that waits for a clocking block reads through other modules,
  // a latch or a memory: see orderClockingBlocks().
  Nets delayed;
  Nets declared;
  if (waitingBlocks_.size() != 0) {
    for (const auto& [design, body] : moduleBodies_)
      for (const auto* value : collectDelayedSignals(*body))
        for (const auto* bit : getDeclaredBits(design, *value)) delayed.insert(bit);
    for (const auto& [value, nets] : loweredValueSymbolNets_)
      if (value->kind != SymbolKind::ClockVar)
        for (const auto& [_, net] : nets)
          for (const auto* bit : collectBits(net)) declared.insert(bit);
    for (auto* design : library_->getSNLDesigns())
      for (const auto* term : design->getBitTerms())
        if (term->getNet()) declared.insert(term->getNet());
  }
  for (const auto& block : waitingBlocks_) {
    std::vector<const SNLBitNet*> data;
    for (const auto* instance : block.registers)
      for (const auto* term : instance->getInstTerms())
        if (term->getDirection() == SNLTerm::Direction::Input && term->getNet() &&
            Modeling::getTermRole(term->getBitTerm()) != Role::Clock)
          data.push_back(term->getNet());
    const auto followed = getFollowedNetsOfDesign(data);
    const bool followsSample = std::any_of(followed.begin(), followed.end(),
      [&](const auto* net) { return held.contains(net); });
    const char* failure = nullptr;
    for (const auto* net : followed) {
      if (net->isConstant() || held.contains(net)) continue;
      if (delayed.contains(net)) failure = "a signal that a delay holds back";
      if (checkerNets_.contains(net)) {
        const auto* driver = getDrivingTerm(net);
        if (!driver || !isRegister(driver->getInstance()->getModel()))
          failure = "what a checker of another module computes";
      }
      for (const auto& other : waitingBlocks_)
        if (&other != &block && other.assignedAtOnce.contains(net))
          failure = "a variable that another such block assigns with `=`";
      if (followsSample && declared.contains(net)) {
        const auto sources = getFollowedNetsOfDesign({net});
        if (std::any_of(sources.begin(), sources.end(),
                        [&](const auto* source) { return held.contains(source); }))
          failure = "a signal that follows one of a clocking block";
      }
    }
    if (failure)
      reportUnsupportedError(std::string("Unsupported block that waits for a clocking block: its "
        "values after the clocking event (IEEE 1800-2017 14.13) depend on ") + failure,
        block.sourceRange);
  }

  // IEEE 1800-2017, 4.5: what changes at a clock edge changes in this order,
  // in one time step.
  enum Moment : unsigned {
    // An input of the design, the clock among them.
    AtOnce = 1,
    // The registers of the design.
    WithRegisters = 2,
    // The signals of a clocking block, before its event (14.13).
    WithSamples = 4,
    // The registers of a block that waits for a clocking block.
    WithWaiting = 8,
    // What a checker computes from the design, and then its own registers and
    // free variables (17.7.3).
    WithCheckers = 16,
    WithCheckerRegisters = 32,
    // Not a moment: the value comes through a latch of a checker.
    ThroughLatch = 64,
    // Not a moment: a checker computes the value from registers of the design.
    OfDesignRegisters = 128
  };
  constexpr unsigned afterRegisters = WithWaiting | WithCheckers | WithCheckerRegisters;
  // A net, and whether a checker computes the value that is followed from it.
  using Followed = std::pair<const SNLBitNet*, bool>;
  struct Reach {
    unsigned moments = 0;
    std::set<std::pair<const SNLBitTerm*, bool>> inputs;
  };
  // When the value of a net can change, by what it follows in its module and in
  // the modules below, and the inputs of the module that it follows.
  const std::function<Reach(Followed)> getReach = [&](Followed start) {
    Reach reach;
    std::set<Followed> seen;
    std::vector<Followed> nets {start};
    while (nets.size() != 0) {
      auto [net, computed] = nets.back();
      nets.pop_back();
      if (!net || net->isConstant()) continue;
      const bool ofChecker = checkerNets_.contains(net);
      computed = computed || ofChecker;
      if (!seen.emplace(net, computed).second) continue;
      bool isInput = false;
      for (const auto* term : net->getBitTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Output) continue;
        reach.inputs.emplace(term, computed);
        isInput = true;
      }
      const auto* driver = getDrivingTerm(net);
      if (!driver) {
        if (ofChecker && !isInput) reach.moments |= WithCheckerRegisters;
        continue;
      }
      const auto* instance = driver->getInstance();
      const auto* model = instance->getModel();
      if (!model->isPrimitive()) {
        const auto below = getReach({driver->getBitTerm()->getNet(), computed});
        reach.moments |= below.moments;
        for (const auto& [term, inside] : below.inputs)
          nets.emplace_back(instance->getInstTerm(term)->getNet(), inside);
        continue;
      }
      const bool stored = isRegister(model) || NLDB0::isMemory(model);
      if (stored) {
        reach.moments |= ofChecker ? WithCheckerRegisters
          : computed ? WithCheckers | OfDesignRegisters
          : waitingRegisters_.contains(instance) ? WithWaiting
          : held.contains(net) ? WithSamples : WithRegisters;
      } else if (isLatch(model) && ofChecker) {
        reach.moments |= ThroughLatch;
      }
      for (const auto* term : instance->getInstTerms()) {
        const auto role = Modeling::getTermRole(term->getBitTerm());
        const bool asynchronous = role == Role::AsyncReset || role == Role::AsyncSet ||
          role == Role::AsyncLoad || role == Role::AsyncLoadData;
        if (term->getDirection() != SNLTerm::Direction::Output && role != Role::Clock &&
            (!isRegister(model) || asynchronous))
          nets.emplace_back(term->getNet(), computed);
      }
    }
    return reach;
  };
  std::map<Followed, unsigned> known;
  const std::function<unsigned(Followed)> getMoments = [&](Followed start) {
    if (const auto [found, isNew] = known.try_emplace(start); !isNew) return found->second;
    auto [moments, inputs] = getReach(start);
    const auto instances = start.first->getDesign()->getSlaveInstances();
    for (const auto& [term, computed] : inputs) {
      if (instances.size() == 0) moments |= computed ? WithCheckers : AtOnce;
      for (const auto* instance : instances)
        if (const auto* outside = instance->getInstTerm(term)->getNet())
          moments |= getMoments({outside, computed});
    }
    return known[start] = moments;
  };
  // The signals behind a clock net, up to the inputs of the design, each with
  // the edge that a rising edge of the net is.
  const std::function<std::vector<ClockSource>(ClockSource)> getClockRoots =
    [&](ClockSource clock) {
      const bool rising = clock.rising;
      clock = getClockSource(clock.net);
      clock.rising = clock.rising == rising;
      std::vector<ClockSource> roots;
      const auto instances = clock.net ? clock.net->getDesign()->getSlaveInstances()
                                       : naja::NajaCollection<SNLInstance*>();
      if (!clock.net || getDrivingTerm(clock.net) || instances.size() == 0) return std::vector {clock};
      for (const auto* term : clock.net->getBitTerms())
        for (const auto* instance : instances)
          for (const auto& root : getClockRoots({instance->getInstTerm(term)->getNet(), clock.rising}))
            roots.push_back(root);
      return roots;
    };
  // The clocks of the design: the inputs of which a register, a memory or an
  // assertion reads an edge.
  Nets clocks;
  const auto isClock = [&](const ClockSource& root) {
    return clocks.contains(root.net) && !getDrivingTerm(root.net);
  };
  // The parts of a clock period in which a value can change: with the registers
  // of the rising edge, with those of the falling edge, and after that with the
  // inputs of the design. An input that is only an asynchronous control on the
  // way is left out, as it is for the registers. OfClock is a value that logic
  // makes from the level of the clock.
  enum Part : unsigned { Rising = 1, Falling = 2, WithInputs = 4, OfClock = 8 };
  enum class Way { Logic, Latch, Asynchronous };
  const auto getParts = [&](const SNLBitNet* start) {
    unsigned parts = 0;
    std::set<std::pair<const SNLBitNet*, Way>> seen;
    std::vector<std::pair<const SNLBitNet*, Way>> nets {{start, Way::Logic}};
    while (nets.size() != 0) {
      const auto [net, way] = nets.back();
      nets.pop_back();
      if (!net || net->isConstant() || !seen.emplace(net, way).second) continue;
      const auto* driver = getDrivingTerm(net);
      if (!driver) {
        const auto instances = net->getDesign()->getSlaveInstances();
        if (clocks.contains(net)) parts |= way == Way::Logic ? OfClock : Rising | Falling;
        else if (net->getBitTerms().size() == 0) parts |= Rising;
        else if (instances.size() == 0 && way != Way::Asynchronous) parts |= WithInputs;
        for (const auto* term : net->getBitTerms())
          for (const auto* instance : instances)
            nets.emplace_back(instance->getInstTerm(term)->getNet(), way);
        continue;
      }
      const auto* model = driver->getInstance()->getModel();
      if (!model->isPrimitive()) {
        nets.emplace_back(driver->getBitTerm()->getNet(), way);
        continue;
      }
      for (const auto* term : driver->getInstance()->getInstTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Output) continue;
        const auto role = Modeling::getTermRole(term->getBitTerm());
        if (role == Role::Clock) {
          for (const auto& root : getClockRoots({term->getNet(), !NLDB0::isDFFN(model)})) {
            if (isClock(root)) parts |= root.rising ? Rising : Falling;
            else nets.emplace_back(root.net, Way::Latch);
          }
        } else if (!isRegister(model)) {
          nets.emplace_back(term->getNet(),
                            isLatch(model) && way == Way::Logic ? Way::Latch : way);
        } else if (role == Role::AsyncReset || role == Role::AsyncSet || role == Role::AsyncLoad ||
                   role == Role::AsyncLoadData) {
          nets.emplace_back(term->getNet(), Way::Asynchronous);
        }
      }
    }
    return parts;
  };
  // The value of a net while the clock has `level`, when that decides it.
  const std::function<std::optional<bool>(const SNLBitNet*, bool)> getValueAt =
    [&](const SNLBitNet* net, bool level) -> std::optional<bool> {
      if (!net) return std::nullopt;
      if (net->isConstant0() || net->isConstant1()) return net->isConstant1();
      const auto roots = getClockRoots({net, true});
      if (std::all_of(roots.begin(), roots.end(), [&](const auto& root) {
            return isClock(root) && root.rising == roots.front().rising;
          }))
        return level == roots.front().rising;
      const auto* driver = getDrivingTerm(net);
      const auto* model = driver ? driver->getInstance()->getModel() : nullptr;
      if (model && !model->isPrimitive()) return getValueAt(driver->getBitTerm()->getNet(), level);
      if (!model || !isLogic(model)) return std::nullopt;
      std::vector<std::optional<bool>> values;
      if (NLDB0::isMux2(model)) {
        const auto position = static_cast<const SNLBusTermBit*>(driver->getBitTerm())->getBit();
        const auto valueOf = [&](const SNLBitTerm* term) {
          return getValueAt(driver->getInstance()->getInstTerm(term)->getNet(), level);
        };
        const auto select = valueOf(NLDB0::getMux2Select(model));
        if (select != true) values.push_back(valueOf(NLDB0::getMux2InputA(model)->getBit(position)));
        if (select != false) values.push_back(valueOf(NLDB0::getMux2InputB(model)->getBit(position)));
        return values.front() == values.back() ? values.front() : std::nullopt;
      }
      if (NLDB0::isCompare(model) && NLDB0::isEquality(model)) {
        std::optional<bool> equal = true;
        for (const auto* bit : NLDB0::getCompareInputA(model)->getBits()) {
          const auto a = getValueAt(driver->getInstance()->getInstTerm(bit)->getNet(), level);
          const auto b = getValueAt(driver->getInstance()->getInstTerm(
            NLDB0::getCompareInputB(model)->getBit(bit->getBit()))->getNet(), level);
          if (a && b && *a != *b) return false;
          if (!a || !b) equal = std::nullopt;
        }
        return equal;
      }
      const bool isAnd = Modeling::isAnd(model) || Modeling::isNand(model);
      const bool inverted = Modeling::isInv(model) || Modeling::isNand(model) || Modeling::isNor(model);
      if (!isAnd && !inverted && !Modeling::isOr(model) && !NLDB0::isAssign(model)) return std::nullopt;
      bool isKnown = true;
      for (const auto* term : driver->getInstance()->getInstTerms()) {
        if (term->getDirection() == SNLTerm::Direction::Output) continue;
        const auto value = getValueAt(term->getNet(), level);
        if (value && *value != isAnd) return !isAnd != inverted;
        isKnown = isKnown && value;
      }
      return isKnown ? std::optional(isAnd != inverted) : std::nullopt;
    };
  // IEEE 1800-2017, 9.2.2.3: a latch passes its data until its enable falls.
  // The latch of the netlist has the values of the end of a clock period: when
  // the enable is low there, it holds those of the period before. That is what
  // the latch of a checker holds when its enable changes in one part of the
  // period and its data not in an earlier one, and when it is a phase of the
  // clock, also with a condition.
  const auto closesInTime = [&](const SNLBitNet* enable, const SNLBitNet* data) {
    auto ofEnable = getParts(enable);
    const auto ofData = getParts(data);
    if (ofData & OfClock) return false;
    if (ofEnable & OfClock) {
      if (getValueAt(enable, false) == false) return true;
      if (getValueAt(enable, true) != false) return false;
      ofEnable &= ~static_cast<unsigned>(OfClock);
      return !(ofEnable & WithInputs) || (ofEnable == WithInputs && !(ofData & ~ofEnable));
    }
    return ofEnable == 0 || ((ofEnable & (ofEnable - 1)) == 0 && !(ofData & (ofEnable - 1)));
  };
  // Whether the data of a latch follows its output, but for the branch of a
  // choice in which the latch keeps its value.
  const auto followsItself = [&](const SNLInstance* latch, const SNLInstTerm* data) {
    const SNLBitNet* output = nullptr;
    for (const auto* term : latch->getInstTerms())
      if (term->getDirection() == SNLTerm::Direction::Output &&
          (!dynamic_cast<const SNLBusTermBit*>(term->getBitTerm()) ||
           static_cast<const SNLBusTermBit*>(term->getBitTerm())->getBit() ==
             static_cast<const SNLBusTermBit*>(data->getBitTerm())->getBit()))
        output = term->getNet();
    std::vector<const SNLBitNet*> kept {data->getNet()}, read;
    Nets seen;
    while (kept.size() != 0) {
      const auto* net = kept.back();
      kept.pop_back();
      if (!net || net == output || !seen.insert(net).second) continue;
      const auto* driver = getDrivingTerm(net);
      const auto* instance = driver ? driver->getInstance() : nullptr;
      const auto* model = instance ? instance->getModel() : nullptr;
      if (model && NLDB0::isMux2(model)) {
        const auto position = static_cast<const SNLBusTermBit*>(driver->getBitTerm())->getBit();
        for (const auto* input : {NLDB0::getMux2InputA(model), NLDB0::getMux2InputB(model)})
          kept.push_back(instance->getInstTerm(input->getBit(position))->getNet());
        read.push_back(instance->getInstTerm(NLDB0::getMux2Select(model))->getNet());
      } else {
        read.push_back(net);
      }
    }
    return drives(latch, getFollowedNets(read, {}));
  };
  // Whether a value can change more than once in the time step, one of the
  // changes being of `kinds`.
  const auto changesTwice = [](unsigned moments, unsigned kinds) {
    moments &= ~static_cast<unsigned>(ThroughLatch | OfDesignRegisters);
    return (moments & kinds) != 0 && (moments & (moments - 1)) != 0;
  };
  constexpr unsigned ofClockingBlocks = WithSamples | WithWaiting;
  const std::string twice = "it can change twice in the time step of one clock edge, and the "
    "value in between is not followed (IEEE 1800-2017 4.5 and 14.13)";
  Nets reported;
  const auto refuse = [&](const std::string& what, const SNLBitNet* net,
                          const SNLInstance* reader, const std::string& reason) {
    if (net && !reported.insert(net).second) return;
    reportUnsupportedError("Unsupported " + what +
      (!net || net->isUnnamed() ? std::string() : " '" + net->getName().getString() + "'") +
      " in module '" + reader->getDesign()->getName().getString() + "': " + reason);
  };
  // What a checker computes changes after the registers of the design have
  // their new values (17.7.3), and so do the registers of a block that waits
  // for a clocking block (14.13). A clock or a latch enable made from them
  // comes that late too: what reads it finds the new values, where the netlist
  // gives those before the edge. The registers of a checker (17.5) and those of
  // a clocking block (14.4) read sampled values, which are the ones before; the
  // condition of their event is not sampled (9.4.2.3), and an input of the
  // design has one value in the time step.
  const auto check = [&](const SNLBitNet* net, bool sampling, const SNLInstance* reader) {
    if (!net || net->isConstant()) return;
    const auto moments = getMoments({net, false});
    if (sampling && (moments & ThroughLatch)) {
      refuse("clock or latch enable", net, reader, "a latch of a checker makes it");
    } else if (!sampling && (moments & afterRegisters)) {
      refuse("clock or latch enable", net, reader,
        "a checker or a block that waits for a clocking block makes it, so it changes after the "
        "registers of the design have their new values (IEEE 1800-2017 17.7.3 and 14.13)");
    } else if (changesTwice(moments, ofClockingBlocks)) {
      refuse("clock or latch enable", net, reader, twice);
    }
  };
  // What a checker computes from the registers of the design changes after
  // them (17.7.3). A reader outside the checkers that comes later than the
  // edge of the clock input, in the same time step, still finds the value from
  // before (4.5): a register or a memory on a clock that the design makes, a
  // latch, an asynchronous control. The netlist gives it the new value.
  const auto checkLateReads = [&](const SNLInstance* instance) {
    bool late = isLatch(instance->getModel());
    for (const auto* term : instance->getInstTerms())
      if (Modeling::getTermRole(term->getBitTerm()) == Role::Clock)
        for (const auto& root : getClockRoots({term->getNet(), true}))
          late = late || !isClock(root);
    for (const auto* term : instance->getInstTerms()) {
      const auto role = Modeling::getTermRole(term->getBitTerm());
      const bool asynchronous = role == Role::AsyncReset || role == Role::AsyncSet ||
        role == Role::AsyncLoad || role == Role::AsyncLoadData;
      if (term->getDirection() == SNLTerm::Direction::Output || role == Role::Clock ||
          (role == Role::Enable && isLatch(instance->getModel())) ||
          !term->getNet() || term->getNet()->isConstant() || !(late || asynchronous))
        continue;
      if (getMoments({term->getNet(), false}) & OfDesignRegisters)
        refuse("signal", term->getNet(), instance,
          "a checker computes it from registers of the design, so it changes after them, and "
          "what reads it here comes after the edge of the clock input in the same time step "
          "(IEEE 1800-2017 17.7.3 and 4.5)");
    }
  };
  for (const auto& [registers, sourceRange] : conditionalLists_) {
    // A register of the netlist has its reset value as long as its control is
    // active. When the clock makes that control too, the edge that ends the
    // step before finds it there already, and not the value from before that
    // edge (16.5.1).
    if (std::any_of(registers.begin(), registers.end(), [](const auto* instance) {
          const auto* clock = getTermOfRole(instance, Role::Clock);
          for (const auto role : {Role::AsyncReset, Role::AsyncSet, Role::AsyncLoad})
            if (const auto* control = getTermOfRole(instance, role);
                control && clock && followClocks({control->getNet()}, {clock->getNet()}))
              return true;
          return false;
        })) {
      reportUnsupportedError("Unsupported event list: an event with `iff` beside an asynchronous "
        "control that follows the same signal", sourceRange);
    }
  }
  if (checkerNets_.size() == 0 && waitingRegisters_.size() == 0 && held.size() == 0) return;
  for (const auto& [_, reads] : currentReads_)
    for (const auto& event : reads.events)
      for (const auto& root : getClockRoots({event.first, true})) clocks.insert(root.net);
  for (auto* design : library_->getSNLDesigns())
    for (const auto* instance : design->getInstances())
      for (const auto* term : instance->getInstTerms())
        if (instance->getModel()->isPrimitive() &&
            Modeling::getTermRole(term->getBitTerm()) == Role::Clock)
          for (const auto& root : getClockRoots({term->getNet(), true})) clocks.insert(root.net);
  for (auto* design : library_->getSNLDesigns()) {
    for (auto* instance : design->getInstances()) {
      const auto* model = instance->getModel();
      if (!model->isPrimitive()) continue;
      if (const auto reads = currentReads_.find(instance); reads != currentReads_.end()) {
        const auto& [events, atEvent, anyTime, atEachChange] = reads->second;
        for (const auto& event : events) check(event.first, atEvent.size() == 0, instance);
        // 16.4.1 and 16.12: an immediate assertion without a clock, also one
        // with `#0`, and a disable condition see each value that a time step
        // goes through. An input of the design has one value there.
        unsigned moments = 0;
        for (const auto* net : anyTime)
          if (!net->isConstant()) moments |= getMoments({net, false});
        if (changesTwice(moments & ~static_cast<unsigned>(AtOnce),
                         atEachChange ? ofClockingBlocks | afterRegisters : ofClockingBlocks)) {
          refuse("assertion", nullptr, instance, "what it reads at any time, or at each change, "
            "changes in several turns in the time step of one clock edge (IEEE 1800-2017 4.5, "
            "14.13 and 17.7.3)");
        }
      }
      if (!isRegister(model) && !isLatch(model)) {
        if (const auto* clock = getTermOfRole(instance, Role::Clock))
          check(clock->getNet(), false, instance);
        if (NLDB0::isMemory(model) && !drives(instance, checkerNets_)) checkLateReads(instance);
        continue;
      }
      const bool ofChecker = drives(instance, checkerNets_);
      if (!ofChecker) checkLateReads(instance);
      const bool ofClocking = drives(instance, held);
      using Region = NLDB0::UpdateRegion;
      const auto region = ofChecker
        ? conditionedRegisters_.contains(instance) ? Region::ConditionalChecker : Region::Checker
        : waitingRegisters_.contains(instance) ? Region::ClockingEvent
        : ofClocking ? Region::Sample : Region::Design;
      if (options_.preserveAssertions && region != Region::Design)
        NLDB0::setUpdateRegion(instance, region);
      const auto* condition = ofClocking ? getTermOfRole(instance, Role::Enable) : nullptr;
      const bool conditioned = conditionedRegisters_.contains(instance) ||
        (condition && (getMoments({condition->getNet(), false}) & ~static_cast<unsigned>(AtOnce)));
      const bool sampling = isRegister(model) && (ofChecker || ofClocking) && !conditioned;
      for (const auto* term : instance->getInstTerms()) {
        const auto role = Modeling::getTermRole(term->getBitTerm());
        if (role == Role::Clock || (role == Role::Enable && isLatch(model))) {
          check(term->getNet(), sampling, instance);
        } else if ((role == Role::AsyncReset || role == Role::AsyncSet ||
                    role == Role::AsyncLoad) && term->getNet() && !term->getNet()->isConstant() &&
                   changesTwice(getMoments({term->getNet(), false}) &
                                  ~static_cast<unsigned>(AtOnce), ofClockingBlocks)) {
          // 9.4.2: a pulse inside the time step is an event.
          refuse("asynchronous control", term->getNet(), instance, twice);
        } else if (role == Role::DataInput && isLatch(model) && ofChecker) {
          // 9.2.2.2.1: an open latch follows its input, here its own output.
          if (followsItself(instance, term)) {
            refuse("latch of a checker", term->getNet(), instance,
              "its value follows itself while it is open");
          } else if (!closesInTime(getTermOfRole(instance, Role::Enable)->getNet(), term->getNet())) {
            refuse("latch of a checker", term->getNet(), instance,
              "its enable can change later in a clock period than its data, or twice, and what the "
              "latch holds then is not followed (IEEE 1800-2017 9.2.2.3)");
          }
        }
      }
    }
  }
}

// Whether a latch block reads bits that it assigns, other than to keep them. It
// does not run again when they change (IEEE 1800-2017, 9.2.2.2.1 and 9.2.2.3),
// and the latch of the netlist passes them on.
bool SNLSVConstructorImpl::readsOwnLatch(const AlwaysLatchPattern& pattern) const {
  using slang::ast::ValuePath;
  const slang::ast::ValueSymbol* root = nullptr;
  std::vector<const Expression*> targets;
  appendFlattenedConcatenationLHSExpressions(*pattern.lhs, targets);
  if (pattern.defaultLhs) appendFlattenedConcatenationLHSExpressions(*pattern.defaultLhs, targets);
  if (!tryGetRootValueSymbolReference(*targets.front(), root)) return true;
  slang::ast::EvalContext context(*root);
  std::vector<ValuePath> written;
  for (const auto* target : targets) written.emplace_back(*target, context);
  bool found = false;
  const auto read = [&](const Expression& expr) {
    ValuePath::visitPaths(expr, context, [&](const ValuePath& path) {
      for (const auto& own : written)
        found = found || (path.rootSymbol() == own.rootSymbol() && path.rootSymbol() &&
          (!path.lsp || !own.lsp || (path.lspBounds.first <= own.lspBounds.second &&
                                     own.lspBounds.first <= path.lspBounds.second)));
    });
  };
  const std::function<void(const Expression&, const Expression&)> assign =
    [&](const Expression& target, const Expression& value) {
      const auto* stripped = stripConversions(value);
      if (sameLhs(stripped, &target)) return;
      if (stripped->kind != slang::ast::ExpressionKind::ConditionalOp) return read(*stripped);
      const auto& choice = stripped->as<slang::ast::ConditionalExpression>();
      for (const auto& condition : choice.conditions) read(*condition.expr);
      assign(target, choice.left());
      assign(target, choice.right());
    };
  const auto visit = [&](const Expression& target, const AssignAction& action) {
    if (assignmentActionRequiresCurrentBits(action)) found = true;
    else if (action.rhs) assign(target, *action.rhs);
  };
  read(*pattern.enableCond);
  visit(*pattern.lhs, pattern.dataAction);
  for (const auto& branch : pattern.additionalBranches) {
    read(*branch.condition);
    visit(*pattern.lhs, branch.action);
  }
  if (pattern.hasDefault)
    visit(pattern.defaultLhs ? *pattern.defaultLhs : *pattern.lhs, pattern.defaultAction);
  return found;
}

} // namespace naja::NL::svconstructor
