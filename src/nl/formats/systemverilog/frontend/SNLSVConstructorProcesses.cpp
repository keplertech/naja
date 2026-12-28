// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

std::vector<SNLBitNet*> SNLSVConstructorImpl::getFormalReferenceBits(
  SNLDesign* design,
  const InstanceBodySymbol& body,
  const slang::ast::ValueSymbol& value,
  bool byPath,
  bool write) {
  // The module that declares the signal, and the instances from it up to
  // this module. The signal is looked for in the module that declares it
  // only: a module above can hold another signal of the same name.
  const InstanceBodySymbol* declaring = nullptr;
  std::vector<const InstanceSymbol*> path;
  bool below = false;
  for (const auto* scope = value.getParentScope(); scope;) {
    const auto& symbol = scope->asSymbol();
    if (symbol.kind != SymbolKind::InstanceBody) {
      scope = symbol.getParentScope();
      continue;
    }
    const auto& owner = symbol.as<InstanceBodySymbol>();
    if (!declaring) declaring = &owner;
    below = &owner == &body;
    if (below || !owner.parentInstance) break;
    path.push_back(owner.parentInstance);
    scope = owner.parentInstance->getParentScope();
  }
  const auto bitsIn = [&](SNLDesign* owner) {
    // A name that two signals of the module share is that of the port, if one
    // of them is a port, and does not tell which otherwise.
    const auto getNamedNet = [&](const std::string& name) {
      const bool isPort = owner->getTerm(NLName(name)) &&
        value.getParentScope()->asSymbol().kind == SymbolKind::InstanceBody;
      return isPort || !sharedSymbolNames_.contains({owner, name})
        ? owner->getNet(NLName(name)) : nullptr;
    };
    auto* net = getLoweredValueSymbolNet(owner, value);
    if (!net) net = getNamedNet(getLoweredSymbolName(value));
    if (!net && declaring) {
      // The model can be built from another instance of the same module,
      // whose nets in generate blocks carry the path of that instance.
      const auto name = value.getHierarchicalPath();
      const auto prefix = declaring->getHierarchicalPath();
      for (const auto& [built, model] : bodyToDesign_) {
        if (net || model != owner || built == declaring || !name.starts_with(prefix)) continue;
        net = getNamedNet(
          sanitizeName(built->getHierarchicalPath() + name.substr(prefix.size())));
      }
    }
    return net ? collectBits(net) : std::vector<SNLBitNet*>();
  };
  if (!below) {
    // A signal of an interface port is the one of the interface with that name
    // (IEEE 1800-2017, 25.5.4). It has its net beside the port.
    if (!byPath || value.kind == SymbolKind::ModportPort) return bitsIn(design);
    // So has the signal of an interface port without a modport (25.5).
    if (const auto open = openInterfaceTerms_.find(design); open != openInterfaceTerms_.end())
      for (const auto& [signal, term] : open->second)
        if (signal == &value) return bitsIn(design);
    // The closest module above that holds the signal or the instance it is in.
    size_t levels = 1;
    for (const auto* instance = body.parentInstance; instance; ++levels) {
      const auto* scope = instance->getParentScope();
      while (scope && scope->asSymbol().kind != SymbolKind::InstanceBody)
        scope = scope->asSymbol().getParentScope();
      if (!scope) break;
      const auto& above = scope->asSymbol().as<InstanceBodySymbol>();
      for (const auto* holder = value.getParentScope(); holder;) {
        const auto& symbol = holder->asSymbol();
        if (&symbol == &above) return createUpperFormalReference(design, &above, levels, value);
        const auto* parent = symbol.kind == SymbolKind::InstanceBody
          ? symbol.as<InstanceBodySymbol>().parentInstance : nullptr;
        holder = parent ? parent->getParentScope() : symbol.getParentScope();
      }
      instance = above.parentInstance;
    }
    return {};
  }
  // A signal of an interface instance of this module is a net of the module
  // (IEEE 1800-2017, 25.3).
  if (isDeclaredInModule(value, body)) return bitsIn(design);
  std::vector<SNLInstance*> instances;
  auto* model = design;
  for (auto it = path.rbegin(); it != path.rend(); ++it) {
    auto* instance = model->getInstance(NLName(getLoweredSymbolName(**it)));
    if (!instance) return {};
    instances.push_back(instance);
    model = instance->getModel();
  }
  auto bits = bitsIn(model);
  for (auto it = instances.rbegin(); it != instances.rend() && !bits.empty(); ++it) {
    auto* instance = *it;
    auto* lower = instance->getModel();
    auto* upper = instance->getDesign();
    // One output port of the model for the signal, shared by its instances.
    // For a signal that is driven from above, one input port.
    auto& ports = (write ? designWritePorts_ : formalReferencePorts_)[{lower, bits}];
    if (ports.empty() && write) {
      // A variable has one driver (IEEE 1800-2017, 6.5), and the drivers of
      // a net are not resolved here: the signal must have no other one.
      for (auto* bit : bits) {
        bool driven = bit->isConstant() || hasOutputInstTermDriver(bit);
        for (auto* term : bit->getBitTerms())
          driven = driven || term->getDirection() != SNLTerm::Direction::Output;
        if (driven) return {};
      }
    }
    const auto direction = write ? SNLTerm::Direction::Input : SNLTerm::Direction::Output;
    if (ports.empty()) {
      // A module with ports alone is no longer one without a body: the
      // signal goes through it, by an assignment of its own.
      if (!write && lower->getInstances().empty() && builtFrom_.contains(lower)) {
        if (lower->isUserBlackBox()) lower->setType(SNLDesign::Type::Standard);
        for (auto& bit : bits) {
          auto* through = SNLScalarNet::create(lower);
          createAssignInstance(lower, bit, through);
          bit = through;
        }
      }
      auto name = sanitizeName(std::string(value.name)) +
        (write ? "_design_ref" : "_formal_ref");
      while (lower->getTerm(NLName(name)) || lower->getNet(NLName(name))) name += "_";
      if (bits.size() == 1) {
        auto* term = SNLScalarTerm::create(lower, direction, NLName(name));
        term->setNet(bits.front());
        // In an instance that leaves the port open the signal is as declared.
        if (write) bindLiveASTLink(term, value);
        ports = {term};
      } else {
        const auto msb = static_cast<NLID::Bit>(bits.size() - 1);
        auto* term = SNLBusTerm::create(lower, direction, msb, 0, NLName(name));
        if (write) bindLiveASTLink(term, value);
        for (NLID::Bit bit = 0; bit <= msb; ++bit) {
          term->getBit(bit)->setNet(bits[static_cast<size_t>(bit)]);
          ports.push_back(term->getBit(bit));
        }
      }
    }
    // Its net beside this instance.
    std::vector<SNLBitNet*> above;
    for (auto* port : ports) {
      auto* instTerm = instance->getInstTerm(port);
      if (!instTerm->getNet()) {
        auto netName = instance->getName().getString() + "_" + port->getName().getString() +
            (ports.size() == 1 ? "" : "_" + std::to_string(port->getBit()));
        while (upper->getNet(NLName(netName))) netName += "_";
        instTerm->setNet(SNLScalarNet::create(upper, NLName(netName)));
      }
      above.push_back(instTerm->getNet());
    }
    bits = std::move(above);
  }
  return bits;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::createUpperFormalReference(
  SNLDesign* design,
  const InstanceBodySymbol* above,
  size_t levels,
  const slang::ast::ValueSymbol& value) {
  for (const auto& known : upperFormalReferences_)
    if (known.design == design && known.value == &value) return known.bits;
  const auto width = getRepresentableTypeBitWidth(value.getType());
  if (!width || !*width) return {};
  UpperFormalReference reference {design, above, levels, &value, {}, {}, getSourceRange(value)};
  auto name = sanitizeName(std::string(value.name)) + "_formal_ref";
  while (design->getTerm(NLName(name)) || design->getNet(NLName(name))) name += "_";
  if (*width == 1) {
    auto* term = SNLScalarTerm::create(design, SNLTerm::Direction::Input, NLName(name));
    auto* net = SNLScalarNet::create(design, NLName(name));
    term->setNet(net);
    reference.ports = {term};
    reference.bits = {net};
  } else {
    const auto msb = static_cast<NLID::Bit>(*width - 1);
    auto* term = SNLBusTerm::create(design, SNLTerm::Direction::Input, msb, 0, NLName(name));
    auto* net = SNLBusNet::create(design, msb, 0, NLName(name));
    for (NLID::Bit bit = 0; bit <= msb; ++bit) {
      term->getBit(bit)->setNet(net->getBit(bit));
      reference.ports.push_back(term->getBit(bit));
      reference.bits.push_back(net->getBit(bit));
    }
  }
  upperFormalReferences_.push_back(reference);
  return reference.bits;
}

void SNLSVConstructorImpl::connectUpperFormalReferences() {
  std::unordered_set<SNLBitNet*> missing;
  // A level in between gets a reference of its own, at the end of the list.
  for (size_t i = 0; i < upperFormalReferences_.size(); ++i) {
    const auto reference = upperFormalReferences_[i];
    std::vector<SNLInstance*> instances;
    for (auto* instance : reference.design->getSlaveInstances()) instances.push_back(instance);
    for (auto* instance : instances) {
      auto* upper = instance->getDesign();
      const auto bits = reference.levels == 1
        ? getFormalReferenceBits(upper, *reference.above, *reference.value, true)
        : createUpperFormalReference(upper, reference.above, reference.levels - 1, *reference.value);
      if (bits.size() != reference.bits.size()) {
        missing.insert(reference.bits.begin(), reference.bits.end());
        continue;
      }
      for (size_t bit = 0; bit < bits.size(); ++bit)
        instance->getInstTerm(reference.ports[bit])->setNet(bits[bit]);
    }
  }
  // An assertion that reads a signal without a net loses the name of its
  // binding, and its reader reports that it cannot be checked. The binding
  // stays: the others are found by their place.
  for (const auto& reference : upperFormalReferences_) {
    if (!missing.contains(reference.bits.front())) continue;
    reportUnsupportedWarning("incomplete_concurrent_assertion",
        "concurrent assertion is not fully captured: missing net for " +
          std::string(reference.value->name), reference.range);
    for (auto* instance : reference.design->getInstances()) {
      if (!NLDB0::isFormalProperty(instance->getModel())) continue;
      auto property = NLDB0::getFormalProperty(instance);
      const auto* data = NLDB0::getFormalPropertyData(instance->getModel());
      for (auto& binding : property.bindings) {
        auto* net = instance->getInstTerm(
            data->getBit(static_cast<NLID::Bit>(binding.offset)))->getNet();
        if (missing.contains(static_cast<SNLBitNet*>(net))) binding.name += " (no net)";
      }
      NLDB0::setFormalProperty(instance, property);
    }
  }
}

namespace {

// The variables of the header of a loop: they live for one run of the loop.
std::vector<const Symbol*> getLoopVariables(const Statement& loop) {
  std::vector<const Symbol*> variables;
  if (loop.kind == slang::ast::StatementKind::ForLoop) {
    const auto& declared = loop.as<slang::ast::ForLoopStatement>().loopVars;
    variables.assign(declared.begin(), declared.end());
  } else if (loop.kind == slang::ast::StatementKind::ForeachLoop) {
    for (const auto& dimension : loop.as<slang::ast::ForeachLoopStatement>().loopDims)
      if (dimension.loopVar) variables.push_back(dimension.loopVar);
  }
  return variables;
}

// Visits the left side of each assignment of a statement, and the operand of
// each increment or decrement: with `blocking`, not those of the nonblocking
// assignments. Those of a function or task that the statement calls count too,
// at the place of the call, which `assigned` gets as its second argument.
template<typename Callback>
void visitAssigned(const Statement& statement, bool blocking, const Callback& assigned) {
  std::unordered_set<const Symbol*> called;
  std::optional<slang::SourceLocation> caller;
  const auto give = [&](const Expression& target) {
    assigned(target, caller.value_or(target.sourceRange.start()));
  };
  statement.visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
      if (!blocking || !assignment.isNonBlocking()) give(assignment.left());
      self.visitDefault(assignment);
    },
    [&](auto& self, const slang::ast::UnaryExpression& unary) {
      if (slang::ast::OpInfo::isLValue(unary.op)) give(unary.operand());
      self.visitDefault(unary);
    },
    [&](auto& self, const slang::ast::CallExpression& call) {
      self.visitDefault(call);
      if (call.isSystemCall()) return;
      const auto* subroutine = std::get<0>(call.subroutine);
      if (!caller) called.clear();
      if (!called.insert(subroutine).second) return;
      const auto outer = caller;
      if (!caller) caller = call.sourceRange.start();
      subroutine->getBody().visit(self);
      caller = outer;
    }));
}

// Visits the variables that an assignment to `target` writes, without those
// that its indices read.
template<typename Callback>
void visitWritten(const Expression& target, const Callback& written) {
  target.visit(slang::ast::makeVisitor(
    [&](auto&, const slang::ast::NamedValueExpression& value) { written(value.symbol); },
    [&](auto&, const slang::ast::HierarchicalValueExpression& value) { written(value.symbol); },
    [&](auto& self, const slang::ast::ElementSelectExpression& select) {
      select.value().visit(self);
    },
    [&](auto& self, const slang::ast::RangeSelectExpression& select) {
      select.value().visit(self);
    }));
}

// Whether the body of a loop writes a variable of the header of the loop.
bool writesLoopVariable(const Statement& body, const std::vector<const Symbol*>& variables) {
  bool written = false;
  visitAssigned(body, false, [&](const Expression& target, slang::SourceLocation) {
    visitWritten(target, [&](const slang::ast::ValueSymbol& value) {
      written = written ||
        std::find(variables.begin(), variables.end(), &value) != variables.end();
    });
  });
  return written;
}

// The turns of the `for` and `foreach` loops around a statement, outermost
// first, when the loops run on constants: for each turn the values of the loop
// variables. Nothing when a loop is not of that kind, or beyond 4096 turns.
using LoopValues = std::vector<std::pair<const Symbol*, int64_t>>;
std::optional<std::vector<LoopValues>> constantLoopTurns(
  const std::vector<const Statement*>& around,
  const Symbol& block) {
  constexpr size_t maxTurns = 4096;
  std::vector<LoopValues> turns;
  slang::ast::EvalContext context(block);
  context.pushEmptyFrame();
  const std::function<bool(size_t, const LoopValues&)> walk =
    [&](size_t index, const LoopValues& outer) {
      while (index < around.size() && around[index]->kind != slang::ast::StatementKind::ForLoop &&
             around[index]->kind != slang::ast::StatementKind::ForeachLoop) {
        switch (around[index]->kind) {
          case slang::ast::StatementKind::RepeatLoop:
          case slang::ast::StatementKind::WhileLoop:
          case slang::ast::StatementKind::DoWhileLoop:
          case slang::ast::StatementKind::ForeverLoop:
            return false;
          default:
            ++index;
        }
      }
      if (index == around.size()) {
        turns.push_back(outer);
        return turns.size() <= maxTurns;
      }
      if (around[index]->kind == slang::ast::StatementKind::ForeachLoop) {
        // The last dimension runs fastest (IEEE 1800-2017, 12.7.3).
        const auto& dimensions = around[index]->as<slang::ast::ForeachLoopStatement>().loopDims;
        const std::function<bool(size_t, const LoopValues&)> elements =
          [&](size_t dimension, const LoopValues& chosen) {
            if (dimension == dimensions.size()) return walk(index + 1, chosen);
            const auto& [range, variable] = dimensions[dimension];
            if (!variable) return elements(dimension + 1, chosen);
            if (!range) return false;
            const int64_t step = range->left <= range->right ? 1 : -1;
            for (int64_t value = range->left;; value += step) {
              auto inner = chosen;
              inner.emplace_back(variable, value);
              context.createLocal(variable, slang::SVInt(32, static_cast<uint64_t>(value), true));
              if (!elements(dimension + 1, inner)) return false;
              if (value == range->right) return true;
            }
          };
        return elements(0, outer);
      }
      const auto& loop = around[index]->as<slang::ast::ForLoopStatement>();
      // The variables of the loop: those of its header, or those that its
      // header assigns, declared before the loop (IEEE 1800-2017, 12.7.1).
      // The second kind must be out of the reach of every other process, as
      // a variable of an unnamed block is: no path names it (6.21).
      std::vector<const slang::ast::ValueSymbol*> variables(
        loop.loopVars.begin(), loop.loopVars.end());
      if (!loop.stopExpr || variables.empty() == loop.initializers.empty()) return false;
      for (const auto* variable : loop.loopVars) {
        const auto* initializer = variable->getInitializer();
        auto value = initializer ? initializer->eval(context) : slang::ConstantValue();
        if (!value.isInteger()) return false;
        context.createLocal(variable, std::move(value));
      }
      for (const auto* initializer : loop.initializers) {
        if (initializer->kind != slang::ast::ExpressionKind::Assignment) return false;
        const auto& assignment = initializer->as<slang::ast::AssignmentExpression>();
        if (assignment.isCompound() || assignment.isNonBlocking() || assignment.timingControl ||
            assignment.left().kind != slang::ast::ExpressionKind::NamedValue) return false;
        const auto& variable = assignment.left().as<slang::ast::NamedValueExpression>().symbol;
        const auto* scope = variable.getParentScope();
        if (variable.kind != SymbolKind::Variable || !variable.getType().isIntegral() ||
            !scope || scope->asSymbol().kind != SymbolKind::StatementBlock ||
            !scope->asSymbol().name.empty()) return false;
        auto value = assignment.right().eval(context);
        if (!value.isInteger()) return false;
        context.createLocal(&variable, std::move(value));
        variables.push_back(&variable);
      }
      if (writesLoopVariable(loop.body, {variables.begin(), variables.end()})) return false;
      for (size_t turn = 0;; ++turn) {
        const auto more = loop.stopExpr->eval(context);
        if (more.bad() || turn > maxTurns) return false;
        if (!more.isTrue()) return true;
        auto inner = outer;
        for (const auto* variable : variables) {
          const auto* value = context.findLocal(variable);
          const auto number = value && value->isInteger()
            ? value->integer().as<int64_t>() : std::optional<int64_t>();
          if (!number) return false;
          inner.emplace_back(variable, *number);
        }
        if (!walk(index + 1, inner)) return false;
        for (const auto* step : loop.steps)
          if (step->eval(context).bad()) return false;
      }
    };
  if (!walk(0, {})) return std::nullopt;
  return turns;
}

// Appends the bits of a value in the order of its bit stream (IEEE 1800-2017,
// 6.24.3), least significant bit first: the first element of an array and the
// first member of a structure are the most significant. The net of an unpacked
// structure has its first member at the least significant end instead.
void appendBitStream(
  const Type& type,
  std::span<SNLBitNet* const> bits,
  std::vector<SNLBitNet*>& stream) {
  const auto& canonical = type.getCanonicalType();
  if (canonical.kind == SymbolKind::UnpackedStructType) {
    const auto& fields = canonical.as<slang::ast::UnpackedStructType>().fields;
    for (auto field = fields.rbegin(); field != fields.rend(); ++field) {
      const auto width = getRepresentableTypeBitWidth((*field)->getType()).value_or(0);
      appendBitStream((*field)->getType(), bits.last(width), stream);
      bits = bits.first(bits.size() - width);
    }
  } else if (canonical.isUnpackedArray()) {
    const auto& element = *canonical.getArrayElementType();
    const auto width = getRepresentableTypeBitWidth(element).value_or(0);
    for (; width != 0 && bits.size() >= width; bits = bits.subspan(width))
      appendBitStream(element, bits.first(width), stream);
  } else {
    stream.insert(stream.end(), bits.begin(), bits.end());
  }
}

// Whether an event control reads a sequence or a named event, itself or its
// `triggered`. A block that waits for one runs when the sequence ends (IEEE
// 1800-2017, 9.4.2.4) or when the event is triggered (15.5.2), not when a
// signal changes.
bool readsSequenceOrNamedEvent(const slang::ast::TimingControl& timing) {
  bool found = false;
  const auto check = [&](const slang::ast::Expression& expr) {
    found = found || expr.type->isSequenceType() || expr.type->isEvent();
  };
  auto visitor = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::AssertionInstanceExpression& instance) { check(instance); },
    [&](auto&, const slang::ast::NamedValueExpression& value) { check(value); },
    [&](auto&, const slang::ast::HierarchicalValueExpression& value) { check(value); },
    [&](auto& self, const slang::ast::ElementSelectExpression& select) {
      check(select);
      self.visitDefault(select);
    });
  timing.visit(visitor);
  return found;
}

// An unpacked value is bound to an assertion as a whole up to this width.
constexpr size_t maxUnpackedReferenceWidth = 65536;

// The width of a value that an assertion can be bound to: a packed one, or an
// unpacked one of a fixed size with packed elements and members only.
size_t getReferenceWidth(const Type& type) {
  if (type.isIntegral()) return type.getBitWidth();
  const auto width = getRepresentableTypeBitWidth(type).value_or(0);
  return width <= maxUnpackedReferenceWidth ? width : 0;
}

}  // namespace

std::unordered_set<const slang::ast::ValueSymbol*> SNLSVConstructorImpl::collectDelayedSignals(
  const InstanceBodySymbol& body) const {
  std::unordered_set<const slang::ast::ValueSymbol*> delayed;
  const auto note = [&](const Expression& target) {
    visitWritten(target, [&](const slang::ast::ValueSymbol& value) { delayed.insert(&value); });
  };
  const auto collect = [&](const Symbol& symbol) {
    if (symbol.kind == SymbolKind::Net) {
      if (symbol.as<slang::ast::NetSymbol>().getDelay())
        delayed.insert(&symbol.as<slang::ast::ValueSymbol>());
    } else if (symbol.kind == SymbolKind::ContinuousAssign) {
      const auto& assign = symbol.as<slang::ast::ContinuousAssignSymbol>();
      const auto& assignment = assign.getAssignment();
      if (assign.getDelay() && assignment.kind == slang::ast::ExpressionKind::Assignment)
        note(assignment.as<slang::ast::AssignmentExpression>().left());
    } else if (symbol.kind == SymbolKind::PrimitiveInstance) {
      const auto& gate = symbol.as<slang::ast::PrimitiveInstanceSymbol>();
      if (gate.getDelay())
        for (const auto* connection : gate.getPortConnections())
          if (connection && connection->kind == slang::ast::ExpressionKind::Assignment)
            note(connection->as<slang::ast::AssignmentExpression>().left());
    } else if (symbol.kind == SymbolKind::ProceduralBlock) {
      const auto& statement = symbol.as<slang::ast::ProceduralBlockSymbol>().getBody();
      bool waits = false;
      statement.visit(slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::TimedStatement& timed) {
          waits = waits || timed.timing.kind == slang::ast::TimingControlKind::Delay;
          self.visitDefault(timed);
        },
        [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
          if (assignment.timingControl) note(assignment.left());
          self.visitDefault(assignment);
        }));
      if (waits) visitAssigned(statement, false, [&](const Expression& target, slang::SourceLocation) {
        note(target);
      });
    }
  };
  visitElaboratedNonGenerateMembers(body, collect);
  return delayed;
}

const std::unordered_set<const slang::syntax::SyntaxNode*>&
SNLSVConstructorImpl::getUnpackedValuesReadByPath() {
  if (!unpackedValuesReadByPath_) {
    unpackedValuesReadByPath_.emplace();
    compilation_->getRoot().visit(slang::ast::makeVisitor(
      [&](auto&, const slang::ast::HierarchicalValueExpression& value) {
        if (!value.symbol.getType().isIntegral() && value.symbol.getSyntax())
          unpackedValuesReadByPath_->insert(value.symbol.getSyntax());
      }));
  }
  return *unpackedValuesReadByPath_;
}

void SNLSVConstructorImpl::createInferredMemoryNet(
  SNLDesign* design,
  const slang::ast::ValueSymbol& symbol) {
  if (!inferredMemoryByStateSymbol_.contains(&symbol) ||
      !getReferenceWidth(symbol.getType()) || getLoweredValueSymbolNet(design, symbol)) return;
  auto* net = getOrCreateNet(design, getLoweredSymbolName(symbol), symbol.getType());
  setLoweredValueSymbolNet(design, symbol, net);
  annotateSourceInfo(net, getSourceRange(symbol), true);
}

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
  // The assertions of functions that a block reaches through a call.
  std::unordered_set<const Statement*> reached;
  auto collect = [&](const Symbol& symbol) {
    if (symbol.kind != SymbolKind::ProceduralBlock) return;
    const auto& block = symbol.as<slang::ast::ProceduralBlockSymbol>();
    const bool initial = block.procedureKind == slang::ast::ProceduralBlockKind::Initial;
    const bool final = block.procedureKind == slang::ast::ProceduralBlockKind::Final;
    // An immediate assertion is captured like a concurrent one, with the
    // references of its condition, of the conditions of the statements around
    // it and of the event control of its block. The reader of the property
    // gives it its meaning. One of a function is captured at each statement
    // that calls the function from a block that runs with the design.
    // IEEE 1800-2017, 17.3: an assertion that a checker holds outside its own
    // procedures is tried, for an instance inside a procedure, when that
    // procedure reaches the instance. It is captured with that procedure.
    if (block.isFromAssertion) {
      bool held = false;
      for (const auto* scope = block.getParentScope();
           scope && scope->asSymbol().kind != SymbolKind::InstanceBody;
           scope = scope->asSymbol().getHierarchicalParent()) {
        if (scope->asSymbol().kind == SymbolKind::CheckerInstanceBody)
          held = scope->asSymbol().template as<slang::ast::CheckerInstanceBodySymbol>().isProcedural;
      }
      if (held) return;
    }
    AssertionSiteVisitor found;
    found.functions = options_.preserveAssertions && !initial && !final;
    found.visit(block.getBody());
    // `own` is the block that holds the assertion: `block`, or for a checker
    // instance that `block` holds the one that the assertion makes inside
    // the checker.
    const auto capture = [&](const auto* assertion, const AssertionSiteVisitor::Site& site,
                             const slang::ast::ProceduralBlockSymbol& own) {
      const auto& around = site.around;
      constexpr bool immediate = std::is_same_v<
          std::remove_cvref_t<decltype(*assertion)>, slang::ast::ImmediateAssertionStatement>;
      // The end point of a sequence that the block reads is captured like an
      // assertion, with what the sequence and its clock read: the reader of
      // the properties gives the net of the read its value.
      constexpr bool endPoint = std::is_same_v<
          std::remove_cvref_t<decltype(*assertion)>, EndPointRead>;
      const auto where = [&] {
        if constexpr (endPoint) return getSourceRange(*assertion->call);
        else return getSourceRange(*assertion);
      };
      const Statement* self = nullptr;
      if constexpr (!endPoint) self = assertion;
      // Shows a visitor the property of a concurrent assertion, or the read.
      const auto visitRead = [&](auto& reader) {
        if constexpr (endPoint) assertion->call->visit(reader);
        else if constexpr (!immediate) assertion->propertySpec.visit(reader);
      };
      if (!options_.preserveAssertions) {
        reportUnsupportedWarning("ignored_concurrent_assertion",
            "discarding concurrent assertion because preserve_assertions is disabled",
            where());
        return;
      }
      const auto fail = [&](const std::string& reason) {
        // What cannot be bound is left out and the load goes on: one
        // assertion does not stop a design. The reader of the property
        // reports the assertion it cannot translate.
        reportUnsupportedWarning(
            immediate ? "incomplete_immediate_assertion" : "incomplete_concurrent_assertion",
            std::string(immediate ? "immediate" : "concurrent") +
              " assertion is not fully captured: " + reason,
            where());
      };
      // A concurrent assertion that cannot be kept at all has no property
      // to report it: it is refused.
      const auto refuse = [&](const std::string& reason) {
        if (immediate) return fail(reason);
        reportUnsupportedError("Cannot capture concurrent assertion: " + reason, where());
      };
      P property;
      property.sourceFormat = "systemverilog";
      std::string labelText;
      if constexpr (endPoint) {
        property.kind = P::Kind::Define;
        if (assertion->call->syntax) property.text = print(*assertion->call->syntax, true);
        property.text.erase(0, property.text.find_first_not_of(" \t\r\n"));
        property.text.erase(property.text.find_last_not_of(" \t\r\n") + 1);
        if (property.text.size() == 0) property.text = "triggered"; // LCOV_EXCL_LINE
        property.statementText = property.originalText = property.text;
      } else {
      if (!assertion->syntax) {
        refuse("it has no source text"); // LCOV_EXCL_LINE
        return; // LCOV_EXCL_LINE
      }
      switch (assertion->assertionKind) {
        case slang::ast::AssertionKind::Assert: property.kind = P::Kind::Assert; break;
        // A restriction limits the traces of a proof like an assumption
        // (IEEE 1800-2017, 16.14.4).
        case slang::ast::AssertionKind::Assume:
        case slang::ast::AssertionKind::Restrict: property.kind = P::Kind::Assume; break;
        // A cover of a sequence is reached by any match of it (16.14.3).
        case slang::ast::AssertionKind::CoverProperty:
        case slang::ast::AssertionKind::CoverSequence: property.kind = P::Kind::Cover; break;
        default:
          refuse("an expect statement waits in its procedure for the end of its property, "
                 "which is not captured");
          return;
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
      if (syntax.label) labelText = std::string(syntax.label->name.valueText());
      }
      std::vector<SNLBitNet*> data;
      if constexpr (endPoint) {
        // The first bit of DATA: the net that the read stands for.
        property.bindings.push_back({"(" + property.text + ")", "bit", 0, 1, false, false});
        data.push_back(assertion->net);
      }
      std::unordered_set<const Symbol*> declarations;
      std::unordered_map<const Symbol*, std::vector<SNLBitNet*>> references;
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
      for (auto* scope = own.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        for (const auto& member : scope->members())
          if (member.kind == SymbolKind::Parameter) declaration(member);
        if (&scope->asSymbol() == &body) break;
      }
      // The variable of a loop around the assertion has the value of one turn
      // of the loop (IEEE 1800-2017, 16.14.6.1): it has no net.
      std::unordered_set<const Symbol*> loopVariables;
      for (const auto* statement : around)
        for (const auto* variable : getLoopVariables(*statement)) loopVariables.insert(variable);
      FormalSourceVisitor visitor;
      // The statements of a block read the values that they find when its event
      // comes, and in a checker sampled values (IEEE 1800-2017, 17.5).
      using Reading = FormalSourceVisitor::Reading;
      if (block.getBody().kind == slang::ast::StatementKind::Timed && !isInChecker(block)) {
        const auto& timing = block.getBody().template as<slang::ast::TimedStatement>().timing;
        auto events = slang::ast::makeVisitor(
          [&](auto&, const slang::ast::SignalEventControl& event) {
            if (&event == &timing || event.edge != slang::ast::EdgeKind::None)
              visitor.ofTheBlock = Reading::AtEvent;
          });
        timing.visit(events);
      }
      CurrentReads reads;
      if constexpr (immediate) {
        // Without a clock it runs at each change of what it reads (16.3 and
        // 16.4), but for a final one, at the end of the time step (16.4.1).
        if (visitor.ofTheBlock == Reading::Sampled && !isInChecker(block) &&
            !(assertion->isDeferred && assertion->isFinal)) {
          visitor.ofTheBlock = Reading::AnyTime;
          reads.atEachChange = true;
        }
      }
      const auto note = [&](const std::vector<SNLBitNet*>& bits) {
        for (const auto* bit : bits) {
          if (visitor.reading == Reading::Event) reads.events.emplace_back(bit, visitor.edge);
          else if (visitor.reading == Reading::AtEvent) reads.atEvent.insert(bit);
          else if (visitor.reading == Reading::AnyTime) reads.anyTime.insert(bit);
        }
      };
      visitor.declaration = declaration;
      visitor.unsupported = [&](const std::string& reason) {
        reportUnsupportedError("Cannot capture assertion: " + reason, where());
      };
      for (const auto* scope = own.getParentScope(); scope && !visitor.globalClocking;
           scope = scope->asSymbol().getHierarchicalParent()) {
        for (const auto& member : scope->membersOfType<slang::ast::ClockingBlockSymbol>())
          if (member.isGlobal) { visitor.globalClocking = &member; break; }
      }
      visitor.reference = [&](const Expression& expr) {
        const auto& value = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (value.kind == SymbolKind::Parameter || value.kind == SymbolKind::EnumValue) {
          declaration(value); return;
        }
        // The name of a pattern and the iterator of an array method have the
        // value that they are given as the expression is read (IEEE 1800-2017,
        // 12.6 and 7.12).
        if (value.kind == SymbolKind::LocalAssertionVar || value.kind == SymbolKind::PatternVar ||
            value.kind == SymbolKind::Iterator || loopVariables.contains(&value)) return;
        // An argument or a variable of a called function is not a signal.
        for (const auto* scope = value.getParentScope(); scope;
             scope = scope->asSymbol().getParentScope()) {
          if (scope->asSymbol().kind == SymbolKind::Subroutine) return;
          if (scope->asSymbol().kind == SymbolKind::InstanceBody) break;
        }
        if (const auto [known, isNew] = references.try_emplace(&value); !isNew) {
          note(known->second);
          return;
        }
        if (value.kind == SymbolKind::ClockVar) {
          // A signal read through a clocking block. With the default input
          // skew, what the block samples at its event is what a property on
          // that event samples (IEEE 1800-2017, 14.13 and 16.5.1): the bits
          // of the signal, bound under the name the property reads.
          const auto& sampled = value.as<slang::ast::ClockVarSymbol>();
          const auto& clocking =
            sampled.getParentScope()->asSymbol().as<slang::ast::ClockingBlockSymbol>();
          // A clocking block of an interface port has its signals as ports
          // of the module (25.5).
          const bool behindPort = isBehindInterfacePort(design, clocking);
          visitor.clocking(clocking);
          const auto skew = sampled.inputSkew.hasValue()
            ? sampled.inputSkew : clocking.getDefaultInputSkew();
          const auto* signal = sampled.getInitializer();
          const auto width = getReferenceWidth(value.getType());
          std::vector<SNLBitNet*> bits;
          if (skew.edge != slang::ast::EdgeKind::None ||
              (skew.delay && skew.delay->kind != slang::ast::TimingControlKind::OneStepDelay)) {
            fail("signal of a clocking block with another input skew than #1step: " +
                 std::string(value.name));
            return;
          }
          if (signal && !behindPort && getWaitFailure(*signal, body)) {
            // What it samples can be a signal of an instance below (14.5),
            // and the block itself one of another module (14.7 and 23.6):
            // the bits come through the instance, as for a path that the
            // property reads itself.
            bool reached = true;
            auto paths = slang::ast::makeVisitor(
              [&](auto&, const slang::ast::ValueExpressionBase& read) {
                if (!reached || isDeclaredInModule(read.symbol, body) ||
                    (read.symbol.kind != SymbolKind::Variable &&
                     read.symbol.kind != SymbolKind::Net) ||
                    getLoweredValueSymbolNet(design, read.symbol)) return;
                const auto below = getFormalReferenceBits(design, body, read.symbol, true);
                const auto width = getReferenceWidth(read.symbol.getType());
                if (below.empty() || below.size() != width) {
                  reached = false;
                  return;
                }
                auto name = sanitizeName(read.symbol.getHierarchicalPath()) + "_sampled_ref";
                while (design->getNet(NLName(name))) name += "_";
                SNLNet* net = nullptr;
                if (width == 1) {
                  net = SNLScalarNet::create(design, NLName(name));
                  createAssignInstance(design, below.front(), static_cast<SNLBitNet*>(net));
                } else {
                  auto* bus = SNLBusNet::create(
                    design, static_cast<NLID::Bit>(width - 1), 0, NLName(name));
                  for (size_t bit = 0; bit < width; ++bit)
                    createAssignInstance(
                      design, below[bit], bus->getBit(static_cast<NLID::Bit>(bit)));
                  net = bus;
                }
                setLoweredValueSymbolNet(design, read.symbol, net);
              });
            signal->visit(paths);
            if (!reached) {
              fail("signal of a clocking block that is a path into another module: " +
                   std::string(value.name));
              return;
            }
          }
          if (signal && slang::ast::ValueExpressionBase::isKind(signal->kind))
            createInferredMemoryNet(design, signal->as<slang::ast::ValueExpressionBase>().symbol);
          if (!signal || !width || !resolveExpressionBits(design, *signal, width, bits) ||
              bits.size() != width) {
            fail("signal of a clocking block cannot be bound: " + std::string(value.name));
            return;
          }
          auto name = value.getHierarchicalPath();
          const auto prefix = body.getHierarchicalPath() + ".";
          if (name.starts_with(prefix)) name.erase(0, prefix.size());
          property.bindings.push_back({name, specializationType(value.getType()), data.size(),
              bits.size(), value.getType().isSigned(), value.getType().isFourState()});
          appendBitStream(value.getType(), bits, data);
          note(references[&value] = bits);
          return;
        }
        // An output of a checker is a variable of the checker.
        const bool checkerOutput = value.kind == SymbolKind::FormalArgument &&
          value.getParentScope()->asSymbol().kind == SymbolKind::CheckerInstanceBody;
        const auto width = getReferenceWidth(value.getType());
        if ((value.kind != SymbolKind::Net && value.kind != SymbolKind::Variable &&
             value.kind != SymbolKind::ModportPort && !checkerOutput) || !width) {
          fail("reference cannot be bound to a local net: " + std::string(value.name)); return;
        }
        createInferredMemoryNet(design, value);
        // The event of a clocking block of another module names the signals of
        // that module (14.10 and 14.14).
        auto bits = getFormalReferenceBits(design, body, value,
            expr.kind == slang::ast::ExpressionKind::HierarchicalValue ||
              !isDeclaredInModule(value, body));
        // A variable that lives for one run of a block has no net: a reader
        // runs the block for its value.
        if (bits.empty() && value.kind == SymbolKind::Variable &&
            value.as<slang::ast::VariableSymbol>().lifetime ==
              slang::ast::VariableLifetime::Automatic) return;
        if (bits.empty()) { fail("missing net for " + std::string(value.name)); return; }
        if (bits.size() != width) {
          fail("net width differs from source symbol " + std::string(value.name)); return;
        }
        auto name = value.getHierarchicalPath();
        const auto prefix = body.getHierarchicalPath() + ".";
        if (name.starts_with(prefix)) name.erase(0, prefix.size());
        if (name.empty()) name = std::string(value.name);
        property.bindings.push_back({name, specializationType(value.getType()), data.size(),
            bits.size(), value.getType().isSigned(), value.getType().isFourState()});
        appendBitStream(value.getType(), bits, data);
        note(references[&value] = bits);
      };
      std::unordered_map<std::string, const Expression*> operands;
      visitor.operand = [&](const Expression& expr) {
        // The bits of the element or member are made here, from the flat
        // net of the unpacked value, and bound under the text of the operand.
        const auto width = expr.type->isIntegral() ? expr.type->getBitWidth() : 0;
        if (!width || !expr.syntax) return false;
        // Only an operand made of signals and constants of this module: a
        // variable of a block or of the assertion has no net of its own.
        bool plain = true;
        std::vector<const slang::ast::ValueSymbol*> elsewhere;
        expr.visit(slang::ast::makeVisitor(
          [&](auto&, const slang::ast::NamedValueExpression& named) {
            const auto& value = named.symbol;
            if (value.kind == SymbolKind::Parameter || value.kind == SymbolKind::EnumValue) return;
            const auto* scope = value.getParentScope();
            while (scope && (scope->asSymbol().kind == SymbolKind::GenerateBlock ||
                             scope->asSymbol().kind == SymbolKind::GenerateBlockArray))
              scope = scope->asSymbol().getParentScope();
            if ((value.kind != SymbolKind::Net && value.kind != SymbolKind::Variable) ||
                !scope || &scope->asSymbol() != &body) plain = false;
          },
          [&](auto&, const slang::ast::HierarchicalValueExpression& named) {
            elsewhere.push_back(&named.symbol);
          },
          [&](auto&, const slang::ast::CallExpression&) { plain = false; }));
        // The indices that are not constant are bound too: the reader of the
        // property tells where one is outside its array (IEEE 1800-2017,
        // 7.4.6). An element that a constant puts there has no net.
        std::vector<const Expression*> indices;
        for (const auto* part = &expr; plain;) {
          if (part->kind == slang::ast::ExpressionKind::MemberAccess) {
            part = &part->as<slang::ast::MemberAccessExpression>().value();
          } else if (part->kind == slang::ast::ExpressionKind::ElementSelect) {
            const auto& select = part->as<slang::ast::ElementSelectExpression>();
            int32_t index = 0;
            slang::ast::EvalContext evalContext(body);
            if (!getConstantInt32(select.selector(), index)) {
              // A constant that is no number is no index either.
              if (select.selector().eval(evalContext)) plain = false;
              indices.push_back(&select.selector());
            } else if (select.value().type->hasFixedRange() &&
                       !select.value().type->getFixedRange().containsPoint(index)) {
              plain = false;
            }
            part = &select.value();
          } else break;
        }
        if (!plain) return false;
        // The select is made here, from the bits of the signal elsewhere.
        ProceduralReplayEnv known;
        for (const auto* value : elsewhere) {
          auto flat = getFormalReferenceBits(design, body, *value, true);
          if (flat.empty()) return false;
          known.emplace(value, std::move(flat));
        }
        // Parentheses keep the name apart from the path of a signal.
        auto text = print(*expr.syntax, true);
        text.erase(0, text.find_first_not_of(" \t\r\n"));
        text.erase(text.find_last_not_of(" \t\r\n") + 1);
        auto name = "(" + text + ")";
        if (auto [same, added] = operands.emplace(name, &expr); !added) {
          if (same->second == &expr) return true;
          name += " #" + std::to_string(operands.size());
          operands.emplace(name, &expr);
        }
        auto* savedReplayEnv = activeProceduralReplayEnv_;
        if (!known.empty()) activeProceduralReplayEnv_ = &known;
        const auto replayEnvGuard = slang::ScopeGuard([&]() {
          activeProceduralReplayEnv_ = savedReplayEnv;
        });
        std::vector<SNLBitNet*> bits;
        if (!resolveExpressionBits(design, expr, width, bits) || bits.size() != width) {
          fail("operand of an unpacked value cannot be bound: " + name);
          return true;
        }
        property.bindings.push_back({name, specializationType(*expr.type), data.size(),
            bits.size(), expr.type->isSigned(), expr.type->isFourState()});
        data.insert(data.end(), bits.begin(), bits.end());
        note(bits);
        if (liveASTLink_) liveASTLink_->bindOperand(expr, name);
        for (const auto* index : indices) visitor.visit(*index);
        return true;
      };
      // The block gives the clock, and the statements around the assertion
      // its conditions.
      const auto context = [&]() {
        if (block.getBody().kind == slang::ast::StatementKind::Timed)
          visitor.visit(block.getBody().template as<slang::ast::TimedStatement>().timing);
        else if (block.procedureKind == slang::ast::ProceduralBlockKind::Always) {
          // The event control can be the first statement of the block, as in
          // `always begin @(e); ... end` (IEEE 1800-2017, 9.2.2.1 and 9.4.2).
          const Statement* first = unwrapStatement(block.getBody());
          if (first && first->kind == slang::ast::StatementKind::List &&
              !first->template as<slang::ast::StatementList>().list.empty())
            first = unwrapStatement(*first->template as<slang::ast::StatementList>().list.front());
          if (first && first->kind == slang::ast::StatementKind::Timed)
            visitor.visit(first->template as<slang::ast::TimedStatement>().timing);
        }
        for (const auto* statement : around) {
          if (statement->kind == slang::ast::StatementKind::Conditional) {
            for (const auto& condition : statement->template as<slang::ast::ConditionalStatement>().conditions)
              visitor.visit(*condition.expr);
          } else if (statement->kind == slang::ast::StatementKind::Case) {
            const auto& choice = statement->template as<slang::ast::CaseStatement>();
            visitor.visit(choice.expr);
            for (const auto& item : choice.items)
              for (const auto* expression : item.expressions) visitor.visit(*expression);
          } else if (statement->kind == slang::ast::StatementKind::ImmediateAssertion) {
            // The assertion stands in the action block of another one.
            visitor.visit(statement->template as<slang::ast::ImmediateAssertionStatement>().cond);
          }
        }
      };
      // The reader of the property follows what the block runs before the
      // assertion (IEEE 1800-2017, 16.3 and 16.14.6.1) when the turns of a
      // loop around the assertion are not constants, when the block can leave
      // that loop, or when a condition around the assertion reads a variable
      // that the block assigns with a blocking assignment. So it does when a
      // const cast in a concurrent assertion, or the condition of an immediate
      // one, reads such a variable. It then reads what the statements of the
      // block read as they run: their conditions and what they assign at once.
      const auto follow = [&]() {
        bool reads = !constantLoopTurns(around, block);
        // A block without an edge in its event control runs when a signal
        // that it reads changes (IEEE 1800-2017, 9.2.2.2 and 9.4.2.2), and a
        // concurrent assertion in it is tried when such a run reaches it
        // (16.14.6): its reader needs every signal that the block reads.
        bool onAChange = false;
        if constexpr (!immediate) {
          onAChange = true;
          auto edges = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::SignalEventControl& event) {
              onAChange = onAChange && event.edge == slang::ast::EdgeKind::None;
            });
          if (block.getBody().kind == slang::ast::StatementKind::Timed)
            block.getBody().template as<slang::ast::TimedStatement>().timing.visit(edges);
          reads = reads || onAChange;
        }
        // A `disable` ends a named block before the statements after it.
        block.getBody().visit(slang::ast::makeVisitor(
          [&](auto&, const slang::ast::DisableStatement&) { reads = true; }));
        const Statement* outermost = nullptr;
        for (const auto* statement : around) {
          if (!isLoopStatement(*statement)) continue;
          if (!outermost) outermost = statement;
          statement->visit(slang::ast::makeVisitor(
            [&](auto&, const slang::ast::BreakStatement&) { reads = true; },
            [&](auto&, const slang::ast::ContinueStatement&) { reads = true; }));
        }
        if (!reads) {
          // What is named on the left side of a blocking assignment. In a
          // block without a clock, a variable that nothing assigns from the
          // assertion on is read as the block leaves it.
          std::unordered_set<const Symbol*> assigned;
          auto left = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& value) { assigned.insert(&value.symbol); },
            [&](auto&, const slang::ast::HierarchicalValueExpression& value) { assigned.insert(&value.symbol); });
          bool clocked = !immediate;
          block.getBody().visit(slang::ast::makeVisitor(
            [&](auto&, const slang::ast::SignalEventControl& event) {
              clocked = clocked || event.edge != slang::ast::EdgeKind::None;
            }));
          const Statement* place = outermost ? outermost
                                 : site.caller ? site.caller
                                 : site.instance ? site.instance : self;
          const auto from = place->sourceRange.start();
          visitAssigned(block.getBody(), true, [&](const Expression& target, slang::SourceLocation at) {
            if (clocked || at >= from) target.visit(left);
          });
          // A variable that lives for one run of the block has no net: it is
          // what the block has left in it. A concurrent assertion keeps it with
          // the attempt.
          const auto ofTheRun = [](const Symbol& symbol) {
            return symbol.kind == SymbolKind::Variable &&
              symbol.as<slang::ast::VariableSymbol>().lifetime ==
                slang::ast::VariableLifetime::Automatic;
          };
          const auto check = [&](const slang::ast::ValueExpressionBase& value) {
            reads = reads || ((assigned.contains(&value.symbol) || ofTheRun(value.symbol)) &&
                              !loopVariables.contains(&value.symbol));
          };
          std::unordered_set<const Symbol*> called;
          auto named = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& value) { check(value); },
            [&](auto&, const slang::ast::HierarchicalValueExpression& value) { check(value); },
            [&](auto& self, const slang::ast::CallExpression& call) {
              // What a called function reads, it reads for its caller.
              self.visitDefault(call);
              if (call.isSystemCall()) return;
              const auto* subroutine = std::get<0>(call.subroutine);
              if (called.insert(subroutine).second) subroutine->getBody().visit(self);
            });
          auto kept = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& value) {
              reads = reads || (ofTheRun(value.symbol) && !loopVariables.contains(&value.symbol));
            });
          const auto condition = [&](auto& reader) {
            if constexpr (!immediate) return;
            else if (site.caller)
              for (const auto* root : site.roots) root->visit(reader);
            else assertion->cond.visit(reader);
          };
          condition(named);
          visitRead(kept);
          for (const auto* statement : around) {
            if (statement->kind == slang::ast::StatementKind::Conditional) {
              for (const auto& condition : statement->template as<slang::ast::ConditionalStatement>().conditions)
                condition.expr->visit(named);
            } else if (statement->kind == slang::ast::StatementKind::Case) {
              const auto& choice = statement->template as<slang::ast::CaseStatement>();
              choice.expr.visit(named);
              for (const auto& item : choice.items)
                for (const auto* expression : item.expressions) expression->visit(named);
            } else if (statement->kind == slang::ast::StatementKind::ImmediateAssertion) {
              statement->template as<slang::ast::ImmediateAssertionStatement>().cond.visit(named);
            }
          }
          auto casts = slang::ast::makeVisitor(
            [&](auto& self, const slang::ast::ConversionExpression& cast) {
              if (cast.isConstCast) cast.operand().visit(named);
              else self.visitDefault(cast);
            });
          visitRead(casts);
        }
        if (!reads) return;
        block.getBody().visit(slang::ast::makeVisitor(
          [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
          [&](auto& self, const slang::ast::ImmediateAssertionStatement& checked) {
            visitor.visit(checked.cond);
            self.visitDefault(checked);
          },
          [&](auto&, const slang::ast::VariableDeclStatement& declared) {
            // A variable that lives for one run of the block has no net.
            if (declared.symbol.lifetime == slang::ast::VariableLifetime::Automatic)
              loopVariables.insert(&declared.symbol);
            if (const auto* initializer = declared.symbol.getInitializer()) visitor.visit(*initializer);
          },
          [&](auto& self, const slang::ast::ForLoopStatement& loop) {
            for (const auto* variable : loop.loopVars) {
              loopVariables.insert(variable);
              if (const auto* initializer = variable->getInitializer()) visitor.visit(*initializer);
            }
            for (const auto* initializer : loop.initializers) visitor.visit(*initializer);
            if (loop.stopExpr) visitor.visit(*loop.stopExpr);
            for (const auto* step : loop.steps) visitor.visit(*step);
            loop.body.visit(self);
          },
          [&](auto& self, const slang::ast::WhileLoopStatement& loop) {
            visitor.visit(loop.cond);
            loop.body.visit(self);
          },
          [&](auto& self, const slang::ast::DoWhileLoopStatement& loop) {
            visitor.visit(loop.cond);
            loop.body.visit(self);
          },
          [&](auto& self, const slang::ast::RepeatLoopStatement& loop) {
            visitor.visit(loop.count);
            loop.body.visit(self);
          },
          [&](auto& self, const slang::ast::ForeachLoopStatement& loop) {
            for (const auto* variable : getLoopVariables(loop)) loopVariables.insert(variable);
            loop.body.visit(self);
          },
          [&](auto& self, const slang::ast::ConditionalStatement& conditional) {
            for (const auto& condition : conditional.conditions) visitor.visit(*condition.expr);
            self.visitDefault(conditional);
          },
          [&](auto& self, const slang::ast::CaseStatement& choice) {
            visitor.visit(choice.expr);
            for (const auto& item : choice.items)
              for (const auto* expression : item.expressions) visitor.visit(*expression);
            self.visitDefault(choice);
          },
          [&](auto&, const slang::ast::ExpressionStatement& statement) {
            // A nonblocking assignment gives nothing to what runs after it.
            if (onAChange || statement.expr.kind != slang::ast::ExpressionKind::Assignment ||
                !statement.expr.template as<slang::ast::AssignmentExpression>().isNonBlocking())
              visitor.visit(statement.expr);
          }));
      };
      visitor.reading = visitor.ofTheBlock;
      if constexpr (immediate) {
        // No default clocking or disable condition applies.
        context();
        if (!block.isFromAssertion && !initial) follow();
        // An assertion of a function reads what the calling statement reads,
        // through the functions it calls.
        if (site.caller)
          for (const auto* root : site.roots) visitor.visit(*root);
        else
          visitor.visit(assertion->cond);
      } else {
      // An assertion inside procedural code can take its clock from the
      // block and is checked under the conditions that lead to it (IEEE
      // 1800-2017, 16.14.6).
      if (!block.isFromAssertion) context();
      if (!endPoint && !block.isFromAssertion && !initial) follow();
      visitor.reading = Reading::Sampled;
      // Preserve inherited contexts as text and connect their signal references.
      if (const auto* clocking = compilation_->getDefaultClocking(*own.getParentScope())) {
        if (clocking->kind == SymbolKind::ClockingBlock)
          visitor.clocking(clocking->as<slang::ast::ClockingBlockSymbol>());
        else
          declaration(*clocking);
      }
      if (const auto* disable = compilation_->getDefaultDisable(*own.getParentScope())) {
        if (disable->syntax)
          property.contextText += "default disable iff (" +
              verbatim(*disable->syntax).value_or(print(*disable->syntax, true)) + ");\n";
        visitor.visitAs(Reading::AnyTime, *disable);
      }
      // An inferred value function that is the default value of an argument
      // of a checker is read where the checker is instantiated (IEEE
      // 1800-2017, 17.4): the default clocking and the default disable
      // condition in force there.
      bool inferred = false;
      auto calls = slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::CallExpression& call) {
          const auto name = call.getSubroutineName();
          inferred = inferred || name == "$inferred_clock" || name == "$inferred_disable";
          self.visitDefault(call);
        });
      visitRead(calls);
      // A property or a sequence that a clocking block declares has the
      // clocking event of the block (IEEE 1800-2017, 16.16, rule b).
      {
        auto declared = slang::ast::makeVisitor(
          [&](auto& self, const slang::ast::AssertionInstanceExpression& instance) {
            const auto* holder = instance.symbol.getParentScope();
            if (holder && holder->asSymbol().kind == SymbolKind::ClockingBlock)
              visitor.visit(
                holder->asSymbol().template as<slang::ast::ClockingBlockSymbol>().getEvent());
            self.visitDefault(instance);
          });
        visitRead(declared);
      }
      // The function can also stand in the default clocking or in the default
      // disable condition of the checker. A checker inside another checker
      // is followed through its instance (17.3).
      if (const auto* clocking = compilation_->getDefaultClocking(*own.getParentScope());
          clocking && clocking->kind == SymbolKind::ClockingBlock)
        clocking->template as<slang::ast::ClockingBlockSymbol>().getEvent().visit(calls);
      if (const auto* disable = compilation_->getDefaultDisable(*own.getParentScope()))
        disable->visit(calls);
      if (!block.isFromAssertion && block.getBody().kind == slang::ast::StatementKind::Timed) {
        const auto& timing = block.getBody().template as<slang::ast::TimedStatement>().timing;
        timing.visit(calls);
        // The clock of a block of the checker can be the one of the procedure
        // that holds the instance.
        if (timing.kind == slang::ast::TimingControlKind::SignalEvent)
          if (const auto* event = getInferredClockingEvent(
                timing.template as<slang::ast::SignalEventControl>(), block.getParentScope()))
            visitor.visit(*event);
      }
      for (const auto* scope = own.getParentScope(); inferred && scope;
           scope = scope->asSymbol().getHierarchicalParent()) {
        if (scope->asSymbol().kind != SymbolKind::CheckerInstanceBody) continue;
        const auto& checker = scope->asSymbol().template as<slang::ast::CheckerInstanceBodySymbol>();
        if (!checker.parentInstance) continue;
        const auto* outside = checker.parentInstance->getParentScope();
        if (const auto* clocking = compilation_->getDefaultClocking(*outside);
            clocking && clocking->kind == SymbolKind::ClockingBlock)
          visitor.visit(clocking->template as<slang::ast::ClockingBlockSymbol>().getEvent());
        if (const auto* disable = compilation_->getDefaultDisable(*outside))
          visitor.visitAs(Reading::AnyTime, *disable);
      }
      if constexpr (endPoint) visitor.visit(*assertion->call);
      else visitor.visit(*assertion);
      }
      if (data.empty()) data.push_back(static_cast<SNLBitNet*>(getConstNet(design, false)));
      auto* model = NLDB0::getOrCreateFormalProperty(data.size());
      // An assertion in a loop is one assertion for each turn, named after the
      // values of the loop variables.
      std::vector<LoopValues> turns {{}};
      if (auto counted = constantLoopTurns(around, block)) turns = std::move(*counted);
      for (const auto& turn : turns) {
        NLName name;
        if constexpr (endPoint) {
          // Named after its net.
          auto named = assertion->net->getName().getString();
          while (design->getInstance(NLName(named))) named += "_";
          name = NLName(named);
        }
        if (labelText.size() != 0) {
          auto label = labelText;
          for (const auto& [variable, value] : turn) label += "_" + std::to_string(value);
          if (isInsideGenerateScope(own) ||
              own.getParentScope()->asSymbol().kind == SymbolKind::CheckerInstanceBody)
            label = sanitizeName(own.getParentScope()->asSymbol().getHierarchicalPath() + "." + label);
          name = NLName(label);
          // Two blocks may hold a statement of the same label, and so may two
          // calls of one function.
          for (size_t next = 1; site.caller && design->getInstance(name); ++next)
            name = NLName(label + "_" + std::to_string(next));
          if (design->getInstance(name)) name = NLName();
        }
        auto* instance = SNLInstance::create(design, model, name);
        NLDB0::setFormalProperty(instance, property);
        connectInstanceTermBits(instance, NLDB0::getFormalPropertyData(model), data);
        if (!reads.events.empty() || !reads.anyTime.empty())
          currentReads_.emplace(instance, reads);
        // An assertion of a function stands where the function is called.
        annotateSourceInfo(instance,
            site.caller ? getSourceRange(*site.caller) : where());
        bindLiveASTLink(instance, own);
        if (liveASTLink_) {
          if constexpr (endPoint) liveASTLink_->bindDefinition(instance, *assertion->call);
          else liveASTLink_->bindAssertion(
            instance, {assertion, site.caller ? site.caller : site.instance, turn});
        }
      }
    };
    for (const auto& site : found.sites) {
      if (site.concurrent) capture(site.concurrent, site, block);
      // An initial block keeps the assertions that its evaluation at load
      // time left to the run.
      else if (options_.preserveAssertions &&
               (!initial || runtimeInitialAssertions_.contains(site.immediate))) {
        capture(site.immediate, site, block);
        if (site.caller) reached.insert(site.immediate);
      }
    }
    // The assertions that a checker instance of the block holds outside its
    // own procedures, and those of the checker instances inside it: each is
    // as if it stood where the instance stands (IEEE 1800-2017, 17.3), with
    // the conditions around the instance and what the block runs before it.
    for (const auto& site : found.instances) {
      if (!options_.preserveAssertions) break;
      for (const auto* held : site.instance->as<slang::ast::ProceduralCheckerStatement>().instances) {
        if (held->kind != SymbolKind::CheckerInstance) continue;
        auto stated = [&](const Symbol& member) {
          if (member.kind != SymbolKind::ProceduralBlock) return;
          const auto& own = member.as<slang::ast::ProceduralBlockSymbol>();
          if (!own.isFromAssertion) return;
          AssertionSiteVisitor inside;
          inside.visit(own.getBody());
          for (const auto& one : inside.sites) {
            if (one.concurrent) capture(one.concurrent, site, own);
            else capture(one.immediate, site, own);
          }
        };
        visitElaboratedNonGenerateMembers(
          held->as<slang::ast::CheckerInstanceSymbol>().body, stated);
      }
    }
    // The end points of sequences that the block reads (IEEE 1800-2017,
    // 17.7.3).
    for (size_t index = 0; index < endPointReads_.size(); ++index) {
      const auto read = endPointReads_[index];
      if (read.design == design && read.block == &block)
        capture(&read, AssertionSiteVisitor::Site{}, block);
    }
  };
  visitElaboratedNonGenerateMembers(body, collect);
  if (!options_.preserveAssertions) return;
  // An assertion of a function or a task of the module that no block reaches
  // is not checked: it is named, not left out in silence.
  auto unreached = [&](const Symbol& symbol) {
    if (symbol.kind != SymbolKind::Subroutine) return;
    symbol.as<slang::ast::SubroutineSymbol>().getBody().visit(slang::ast::makeVisitor(
      [&](auto& visitor, const slang::ast::ImmediateAssertionStatement& assertion) {
        if (!reached.contains(&assertion))
          reportUnsupportedWarning("incomplete_immediate_assertion",
              "immediate assertion is not captured: no statement of a procedural block calls `" +
                std::string(symbol.name) + "`",
              getSourceRange(assertion));
        visitor.visitDefault(assertion);
      }));
  };
  visitElaboratedNonGenerateMembers(body, unreached);
}

// Runs an initial block that checks constants with variables of its own, which
// nothing else in the module reads or writes. False when it is not such a
// block, or when a check of it does not hold.
bool SNLSVConstructorImpl::evaluateSelfContainedInitialBlock(
  const slang::ast::ProceduralBlockSymbol& block,
  const InstanceBodySymbol& body,
  const std::unordered_set<const slang::ast::ValueSymbol*>& assigned) const {
  bool selfContained = !assigned.empty();
  for (const auto* variable : assigned)
    selfContained = selfContained && variable->kind == SymbolKind::Variable &&
                    !variable->getFirstPortBackref();
  if (!selfContained) return false;
  const auto use = [&](const slang::ast::ValueExpressionBase& expr) {
    if (assigned.contains(&expr.symbol)) selfContained = false;
  };
  body.visit(slang::ast::makeVisitor(
    [&](auto& visitor, const slang::ast::ProceduralBlockSymbol& other) {
      if (&other != &block) visitor.visitDefault(other);
    },
    [&](auto&, const slang::ast::NamedValueExpression& expr) { use(expr); },
    [&](auto&, const slang::ast::HierarchicalValueExpression& expr) { use(expr); }));
  if (!selfContained) return false;
  slang::ast::EvalContext context(block);
  context.pushEmptyFrame();
  for (const auto* variable : assigned)
    context.createLocal(variable, variable->getType().getDefaultValue());
  return block.getBody().eval(context) == Statement::EvalResult::Success;
}

SNLBitNet* SNLSVConstructorImpl::resolveClockNet(SNLDesign* design, const Expression& clock) {
  if (auto* net = getSingleBitNet(resolveExpressionNet(design, clock))) return net;
  // Any other clock, such as v[2] or a & b, is a wire that carries the value
  // of the expression (IEEE 1800-2017, 10.3.2; A. Lööw, "The Simulation
  // Semantics of Synthesisable Verilog", 2025, 3.1). An edge is detected on
  // the lowest bit of the expression (9.4.2).
  const auto width = getIntegralExpressionBitWidth(clock);
  std::vector<SNLBitNet*> bits;
  if (width && *width && resolveExpressionBits(design, clock, *width, bits) &&
      bits.size() == *width) {
    return bits.front();
  }
  return nullptr;
}

// The action blocks of an assertion statement of a checker that assign
// constants to variables of the checker. The pass statements run when the
// property is true and the fail statements when it is false. They run in
// the Reactive region, in the same time step as the end of the attempt
// (IEEE 1800-2017, 16.14.1); B. Tabbara, message sv-cc 1694 of the committee's public archive
// (5 January 2004), tells success and failure for each attempt with the time
// at which it ended. A checker variable may be assigned by a procedural
// assignment (17.7.1), and 17.3 prints a checker whose output the action
// blocks of an assertion assign. A property that is one Boolean on one edge
// of a clock has an attempt at each tick, which ends at that tick on the
// sampled values. So each variable is a register on that clock: it loads the
// constant of the pass statements where the Boolean holds and the one of the
// fail statements where it does not, and keeps its value where the
// statements that run do not assign it. As a register of a procedure of the
// checker, it changes after the design (17.7.3).
// Left as they were: `assume` and `cover`, a property that is more than one
// Boolean, a disable condition (a disabled attempt runs neither statement,
// 16.12), a clock that is not one edge, a value that is not a constant, a
// variable that something else assigns too, statements other than these
// assignments and messages, and a design with an assertion control task.
bool SNLSVConstructorImpl::createActionRegisters(
  SNLDesign* design,
  const slang::ast::ProceduralBlockSymbol& block,
  const slang::ast::ConcurrentAssertionStatement& stated) {
  using slang::ast::AssertionExprKind;
  using slang::ast::StatementKind;
  if (stated.assertionKind != slang::ast::AssertionKind::Assert) return false;
  const auto* scope = block.getParentScope();
  const auto* checker = scope;
  while (checker && checker->asSymbol().kind != SymbolKind::CheckerInstanceBody &&
         checker->asSymbol().kind != SymbolKind::InstanceBody)
    checker = checker->asSymbol().getParentScope();
  if (!checker || checker->asSymbol().kind != SymbolKind::CheckerInstanceBody) return false;

  struct Write {
    const slang::ast::ValueSymbol* variable {nullptr};
    const Expression* value {nullptr};
  };
  std::unordered_set<const slang::ast::AssignmentExpression*> own;
  const auto collect = [&](const auto& self, const Statement* statement,
                           std::vector<Write>& writes) -> bool {
    if (!statement) return true;
    if (statement->kind == StatementKind::Block) {
      const auto& held = statement->as<slang::ast::BlockStatement>();
      return held.blockKind == slang::ast::StatementBlockKind::Sequential &&
        self(self, &held.body, writes);
    }
    if (statement->kind == StatementKind::List) {
      for (const auto* item : statement->as<slang::ast::StatementList>().list)
        if (!self(self, item, writes)) return false;
      return true;
    }
    if (statement->kind == StatementKind::ExpressionStatement &&
        statement->as<slang::ast::ExpressionStatement>().expr.kind ==
          slang::ast::ExpressionKind::Assignment) {
      const auto& assignment = statement->as<slang::ast::ExpressionStatement>().expr
        .as<slang::ast::AssignmentExpression>();
      if (assignment.isCompound() || assignment.timingControl ||
          assignment.left().kind != slang::ast::ExpressionKind::NamedValue)
        return false;
      const auto& variable = assignment.left().as<slang::ast::NamedValueExpression>().symbol;
      const auto* holder = variable.getParentScope();
      if (!holder || holder->asSymbol().kind != SymbolKind::CheckerInstanceBody ||
          (variable.kind != SymbolKind::FormalArgument && variable.kind != SymbolKind::Variable) ||
          (variable.kind == SymbolKind::Variable &&
           variable.as<slang::ast::VariableSymbol>().flags.has(
             slang::ast::VariableFlags::CheckerFreeVariable)) ||
          !variable.getType().isIntegral())
        return false;
      for (const auto& write : writes)
        if (write.variable == &variable) return false;
      writes.push_back({&variable, &assignment.right()});
      own.insert(&assignment);
      return true;
    }
    return statement->kind == StatementKind::Empty ||
      isIgnorableSequentialStatementTree(*statement);
  };
  std::vector<Write> pass;
  std::vector<Write> fail;
  if (!collect(collect, stated.ifTrue, pass) || !collect(collect, stated.ifFalse, fail) ||
      (pass.empty() && fail.empty()))
    return false;
  // An assertion control task can stop the pass or the fail statements, or
  // the check itself (IEEE 1800-2017, 20.12): with one anywhere in the
  // design, the statements are not known to run.
  if (!controlsAssertions_) {
    static const std::unordered_set<std::string_view> tasks {
      "$assertcontrol", "$asserton", "$assertoff", "$assertkill", "$assertpasson",
      "$assertpassoff", "$assertfailon", "$assertfailoff", "$assertnonvacuouson",
      "$assertvacuousoff"};
    bool found = false;
    compilation_->getRoot().visit(slang::ast::makeVisitor(
      [&](auto& self, const slang::ast::CallExpression& call) {
        found = found || (call.isSystemCall() && tasks.contains(call.getSubroutineName()));
        self.visitDefault(call);
      },
      // The body of a checker instance is not among its members.
      [&](auto& self, const slang::ast::CheckerInstanceSymbol& instance) {
        instance.body.visit(self);
      },
      [&](auto& self, const slang::ast::ProceduralCheckerStatement& statement) {
        for (const auto* instance : statement.instances)
          if (instance->kind == SymbolKind::CheckerInstance)
            instance->template as<slang::ast::CheckerInstanceSymbol>().body.visit(self);
      }));
    controlsAssertions_ = found;
  }
  if (*controlsAssertions_) return false;

  // One Boolean on one edge of a clock, without a disable condition.
  const slang::ast::AssertionExpr* spec = &stated.propertySpec;
  const TimingControl* clocking = nullptr;
  if (spec->kind == AssertionExprKind::Clocking) {
    const auto& clocked = spec->as<slang::ast::ClockingAssertionExpr>();
    clocking = &clocked.clocking;
    spec = &clocked.expr;
  } else if (const auto* declared = compilation_->getDefaultClocking(*scope);
             declared && declared->kind == SymbolKind::ClockingBlock) {
    clocking = &declared->as<slang::ast::ClockingBlockSymbol>().getEvent();
  }
  if (!clocking || clocking->kind != slang::ast::TimingControlKind::SignalEvent ||
      spec->kind != AssertionExprKind::Simple || compilation_->getDefaultDisable(*scope))
    return false;
  const auto* event = &clocking->as<slang::ast::SignalEventControl>();
  if (const auto* inferred = getInferredClockingEvent(*event, scope)) event = inferred;
  const auto& simple = spec->as<slang::ast::SimpleAssertionExpr>();
  const bool falls = event->edge == slang::ast::EdgeKind::NegEdge;
  if (event->iffCondition || (!falls && event->edge != slang::ast::EdgeKind::PosEdge) ||
      simple.repetition || !simple.expr.type->isIntegral())
    return false;

  // Nothing else assigns the variables, and each value is a constant.
  struct Register {
    std::vector<SNLBitNet*> bits;
    std::optional<std::vector<char>> pass;
    std::optional<std::vector<char>> fail;
  };
  std::vector<std::pair<const slang::ast::ValueSymbol*, Register>> registers;
  const auto registerOf = [&](const Write& write) -> Register* {
    for (auto& [variable, held] : registers)
      if (variable == write.variable) return &held;
    auto* net = getLoweredValueSymbolNet(design, *write.variable);
    auto bits = net ? collectBits(net) : std::vector<SNLBitNet*>{};
    for (const auto* bit : bits) {
      const auto terms = bit->getInstTerms();
      if (std::any_of(terms.begin(), terms.end(), [](const SNLInstTerm* term) {
            return term->getDirection() != SNLTerm::Direction::Input;
          }))
        return nullptr;
    }
    if (bits.empty()) return nullptr;
    return &registers.emplace_back(write.variable, Register{std::move(bits), {}, {}}).second;
  };
  const auto constants = [&](const std::vector<Write>& writes, bool passes) {
    for (const auto& write : writes) {
      auto* held = registerOf(write);
      if (!held) return false;
      auto digits = getConstantDFFInitDigits(*write.value, block, held->bits.size());
      if (!digits || std::any_of(digits->begin(), digits->end(), [](char digit) {
            return digit != '0' && digit != '1';
          }))
        return false;
      (passes ? held->pass : held->fail) = std::move(digits);
    }
    return true;
  };
  if (!constants(pass, true) || !constants(fail, false)) return false;
  bool shared = false;
  auto target = slang::ast::makeVisitor(
    [&](auto&, const slang::ast::NamedValueExpression& named) {
      for (const auto& [variable, held] : registers) shared = shared || variable == &named.symbol;
    });
  checker->asSymbol().visit(slang::ast::makeVisitor(
    [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
      if (!own.contains(&assignment)) assignment.left().visit(target);
      self.visitDefault(assignment);
    },
    [&](auto& self, const slang::ast::UnaryExpression& unary) {
      if (slang::ast::OpInfo::isLValue(unary.op)) unary.operand().visit(target);
      self.visitDefault(unary);
    }));
  if (shared) return false;

  auto* clock = resolveClockNet(design, event->expr);
  if (!clock) return false;
  const auto source = getSourceRange(stated);
  // The Boolean reads sampled values: those before the edge, which a
  // register loads.
  auto* const outerClock = std::exchange(sampledValueClock_, clock);
  const bool outerFalls = std::exchange(sampledValueClockFalls_, falls);
  const bool outerClocked = std::exchange(inClockedBlock_, true);
  auto* holds = resolveConditionNet(design, simple.expr, "action", source);
  sampledValueClock_ = outerClock;
  sampledValueClockFalls_ = outerFalls;
  inClockedBlock_ = outerClocked;
  if (!holds) return false;
  for (auto& [variable, held] : registers) {
    for (size_t bit = 0; bit < held.bits.size(); ++bit) {
      const auto value = [&](const std::optional<std::vector<char>>& digits) -> SNLBitNet* {
        return digits ? static_cast<SNLBitNet*>(getConstNet(design, (*digits)[bit] == '1'))
                      : held.bits[bit];
      };
      auto* yes = value(held.pass);
      auto* no = value(held.fail);
      auto* data = yes;
      if (yes != no) {
        data = SNLScalarNet::create(design);
        createMux2Instance(design, holds, no, yes, data, source);
      }
      if (falls) createDFFNInstance(design, clock, data, held.bits[bit], source, &block);
      else createDFFInstance(design, clock, data, held.bits[bit], source, &block);
    }
  }
  actionRegisters_.insert(&stated);
  if (liveASTLink_) liveASTLink_->bindActions(stated);
  return true;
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
    if (block.procedureKind != slang::ast::ProceduralBlockKind::Final &&
        refuseWritingCalls(&getBlockBody(block), nullptr)) continue;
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
      if (isInChecker(block) && readsOwnLatch(pattern)) {
        latchFailureReason = "a latch block of a checker reads a variable that it assigns";
        return false;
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
        if (lowerCombinationalBlock(getBlockBody(block))) {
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
      collectInitialAssignmentRoots(getBlockBody(block), assignmentRoots);
      if (evaluateSelfContainedInitialBlock(block, body, assignmentRoots)) {
        reportUnsupportedWarning(
          "evaluated_initial_check",
          "initial block reads only what it assigns: its checks hold, it adds no logic",
          blockSourceRange);
        continue;
      }
      size_t evaluatedIterations = 0;
      std::string initialFailureReason;
      if (!analyzeConfigurationInitialStatement(
            getBlockBody(block), evaluatedIterations, initialFailureReason)) {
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

    if (const auto* stated = block.isFromAssertion && options_.preserveAssertions
          ? unwrapStatement(getBlockBody(block)) : nullptr;
        stated && stated->kind == slang::ast::StatementKind::ConcurrentAssertion)
      createActionRegisters(
        design, block, stated->as<slang::ast::ConcurrentAssertionStatement>());
    if (isIgnorableSequentialStatementTree(getBlockBody(block))) {
      continue;
    }

    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysLatch) {
      const Statement* latchStmt = unwrapStatement(getBlockBody(block));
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

    const Statement* stmt = &getBlockBody(block);
    const TimingControl* timing = nullptr;
    ClockingBlockWait wait;
    bool conditionalList = false;
    std::unordered_set<const Symbol*> conditions;
    if (stmt) {
      if (const auto* timed = findTimedStatement(*stmt)) {
        timing = &timed->timing;
        stmt = &timed->stmt;
        wait.checker = isInChecker(block);
        if (const auto waited = waitedClockingBlocks_.find(timed);
            waited != waitedClockingBlocks_.end()) {
          wait.clocking = waited->second;
          wait.sourceRange = blockSourceRange;
          visitAssigned(*stmt, true, [&](const Expression& target, slang::SourceLocation) {
            visitWritten(target, [&](const slang::ast::ValueSymbol& value) {
              wait.assignedAtOnce.insert(&value);
            });
          });
        }
        if (wait.checker) {
          auto named = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& value) {
              conditions.insert(&value.symbol);
            },
            [&](auto&, const slang::ast::HierarchicalValueExpression& value) {
              conditions.insert(&value.symbol);
            });
          auto events = slang::ast::makeVisitor(
            [&](auto&, const slang::ast::SignalEventControl& event) {
              if (event.iffCondition) event.iffCondition->visit(named);
            });
          timing->visit(events);
        }
        if (timing->kind == slang::ast::TimingControlKind::EventList) {
          for (const auto* event : timing->as<slang::ast::EventListControl>().events)
            conditionalList = conditionalList ||
              (event->kind == slang::ast::TimingControlKind::SignalEvent &&
               event->as<slang::ast::SignalEventControl>().iffCondition);
        }
        if (wait.clocking || conditionalList || !conditions.empty())
          createdRegisters_ = &wait.registers;
      }
    }
    const auto endWait = slang::ScopeGuard([&] {
      createdRegisters_ = nullptr;
      if (!conditions.empty())
        conditionedRegisters_.insert(wait.registers.begin(), wait.registers.end());
      if (conditionalList) conditionalLists_.emplace_back(wait.registers, blockSourceRange);
      if (wait.clocking) clockingBlocks_[design].waits.push_back(std::move(wait));
    });
    if (wait.clocking && !isBehindInterfacePort(design, *wait.clocking)) {
      // The block can be one of another module (IEEE 1800-2017, 14.10 and
      // 23.6): the signals of its event come to this module as a path that
      // the design reads does.
      bool reached = true;
      if (const auto edge = getClockingEdge(*wait.clocking))
        for (const auto* read : {edge->clock, edge->condition})
          if (read)
            reached = createDesignReferences(design, body, *read, blockSourceRange) && reached;
      if (!reached) {
        reportUnsupportedError("Unsupported event control: the name of a clocking block whose "
          "event this module cannot reach", blockSourceRange);
        continue;
      }
    }
    if (wait.clocking && !conditions.empty()) {
      // IEEE 1800-2017, 14.13 and 9.4.2.3: the condition is read as the
      // clocking block triggers its event, after the registers of the edge
      // have changed, and the rest of a checker's block before (17.5).
      reportUnsupportedError("Unsupported event control: the name of a clocking block with `iff` "
        "in a checker", blockSourceRange);
      continue;
    }
    if (wait.clocking) {
      const char* failure = wait.checker ? nullptr : getWaitFailure(*stmt, body);
      if (failure) {
        reportUnsupportedError(
          std::string("Unsupported block that waits for a clocking block: it has ") + failure,
          blockSourceRange);
        continue;
      }
    }
    levelReadOfChecker_ = nullptr;
    if (wait.checker && !wait.clocking) {
      // 17.5: what the event control of a checker's block uses is not
      // sampled, in the block neither. It has changed when the block runs
      // (17.7.3), where the netlist gives the value before the edge.
      bool assigns = false;
      if (const auto* read = followEventControl(*timing, *stmt, assigns)) {
        reportUnsupportedError(std::string("Unsupported checker block: it ") +
          (assigns ? "assigns '" : "reads '") + std::string(read->name) +
          "', which its event control also uses (IEEE 1800-2017 17.5)", blockSourceRange);
        continue;
      }
    }
    stmt = stmt ? unwrapStatement(*stmt) : nullptr;

    // Neither logic nor a register describes such a block. One that only
    // holds assertions or messages builds nothing.
    if (timing && stmt && readsSequenceOrNamedEvent(*timing) &&
        !isIgnorableSequentialStatementTree(*stmt)) {
      reportUnsupportedError(
        "Unsupported event control: it reads a sequence or a named event, which "
        "no signal of the design stands for (IEEE 1800-2017 9.4.2.4 and 15.5.2)",
        getSourceRange(*timing));
      continue;
    }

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

    SNLBitNet* clkNet = nullptr;
    auto clockEdge = slang::ast::EdgeKind::PosEdge;
    const Expression* asyncResetEventExpr = nullptr;
    std::optional<slang::ast::EdgeKind> asyncResetEventEdge;
    // A set and a reset: the block is built as one on its clock, and what the
    // two other edges do is added when it is left.
    std::optional<SetAndReset> setAndReset;
    const auto setAndResetGuard = slang::ScopeGuard([&]() {
      if (setAndReset && clkNet)
        applySetAndReset(design, *setAndReset, clkNet, clockEdge, blockSourceRange);
    });
    if (timing) {
      auto clockEvent = getSequentialClockEventInfo(*timing, stmt);
      if (clockEvent) {
        clockEdge = clockEvent->edge;
        clkNet = resolveClockNet(design, *clockEvent->expr);
        auto asyncEvent = getSingleAsyncEventExpression(*timing, *clockEvent->expr, clockEvent->edge);
        if (asyncEvent.multiple) {
          // For property checking only.
          if (options_.preserveAssertions)
            setAndReset = getSetAndReset(design, *timing, *clockEvent->expr, clockEvent->edge, stmt);
          if (!setAndReset) {
            std::ostringstream reason;
            reason << "Unsupported sequential block in module '" << moduleName
                   << "': unsupported event list with multiple async events";
            reportUnsupportedError(reason.str(), blockSourceRange);
            continue;
          }
        }
        asyncResetEventExpr = asyncEvent.expr;
        asyncResetEventEdge = asyncEvent.edge;
      }
    }
    if (!clkNet) {
      std::ostringstream reason;
      reason << "Unsupported sequential block in module '" << moduleName
             << "': unable to resolve a single-bit clock net";
      reportUnsupportedError(reason.str(), blockSourceRange);
      continue;
    }
    // The clock of the sampled value functions of the block (IEEE 1800-2017,
    // 16.9.3 and 16.14.6): the one edge that the block waits for.
    sampledValueClock_ = nullptr;
    sampledValueClockFalls_ = clockEdge == slang::ast::EdgeKind::NegEdge;
    if (!asyncResetEventExpr && timing->kind == slang::ast::TimingControlKind::SignalEvent &&
        !timing->as<slang::ast::SignalEventControl>().iffCondition)
      sampledValueClock_ = clkNet;
    inClockedBlock_ = true;
    // A block of a checker on one edge of a clock can read the end point of
    // a sequence (17.7.3).
    endPointBlock_ = wait.checker && sampledValueClock_ ? &block : nullptr;
    const auto sampledValueClockGuard = slang::ScopeGuard([&]() {
      sampledValueClock_ = nullptr;
      inClockedBlock_ = false;
      endPointBlock_ = nullptr;
    });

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
        getSingleBitNet(resolveExpressionNet(design, *asyncResetEventExpr));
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
  // For property checking, so is any variable that only initial blocks
  // assign: it has the value they leave from the first clock edge on. A bit
  // of two states that they leave out is 0 (IEEE 1800-2017, 6.8, table 6-7).
  std::vector<const slang::ast::ValueSymbol*> initialArrays;
  for (const auto* block : proceduralBlocks) {
    if (block->procedureKind != slang::ast::ProceduralBlockKind::Initial) continue;
    std::unordered_set<const slang::ast::ValueSymbol*> roots;
    collectInitialAssignmentRoots(getBlockBody(*block), roots);
    for (const auto* root : symbolsInDeclarationOrder(roots)) {
      if ((!root->getType().isUnpackedArray() && !options_.preserveAssertions) ||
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
      char digit = root->getType().isFourState() ? 'x' : '0';
      if (auto found = dffInitDigitByOutputBit_.find(bit); found != dffInitDigitByOutputBit_.end()) {
        digit = found->second.digit;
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
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.continuousAssignsVisited;
      noteSVPerfProgress();
#endif
    const auto diagnosticGuard = enterDiagnosticContext(
      design, sym.kind == SymbolKind::Net ? "net initializer" : "continuous assign",
      nullptr, rhsExpression);
    if (refuseWritingCalls(nullptr, rhsExpression)) continue;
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
          if (resolveExpressionBits(design, *lhsExpression, lhsWidthBits, lhsBits) &&
              lhsBits.size() == lhsWidthBits &&
              !lhsBits.empty()) {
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
        // LCOV_EXCL_START
        // Legal continuous-assign LHS forms are handled above as named nets, selections, or
        // concatenations. Remaining unresolved cases correspond to unsupported/non-
        // representable lvalues that are diagnosed earlier during type/lhs resolution.
        std::ostringstream reason;
        reason << "Unsupported LHS in continuous assign in module '" << moduleName << "'";
        reportUnsupportedError(reason.str(), assignSourceRange);
        continue;
      } // LCOV_EXCL_STOP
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
