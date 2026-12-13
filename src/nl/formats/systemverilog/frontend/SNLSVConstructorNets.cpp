// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

SNLInstance* SNLSVConstructorImpl::createGateInstance(SNLDesign* design, const NLDB0::GateType& type,
                                const std::vector<SNLNet*>& inputNets, SNLNet*& outNet,
                                const std::optional<slang::SourceRange>& sourceRange) {
  if (inputNets.empty()) return nullptr;
  if (!outNet) {
    outNet = SNLScalarNet::create(design);
    annotateSourceInfo(outNet, sourceRange);
  }
  std::vector<std::vector<SNLBitNet*>> operands;
  for (auto* input : inputNets) operands.push_back(collectBits(input));
  return createWordGateInstance(design, type, operands, collectBits(outNet), sourceRange);
}

SNLInstance* SNLSVConstructorImpl::createWordGateInstance(
  SNLDesign* design, const NLDB0::GateType& type,
  const std::vector<std::vector<SNLBitNet*>>& operands,
  const std::vector<SNLBitNet*>& output,
  const std::optional<slang::SourceRange>& sourceRange) {
  using K = SNLRTLPrimitives::GateKind;
  K kind;
  switch (type) {
    case NLDB0::GateType::And: kind = K::And; break;
    case NLDB0::GateType::Nand: kind = K::Nand; break;
    case NLDB0::GateType::Or: kind = K::Or; break;
    case NLDB0::GateType::Nor: kind = K::Nor; break;
    case NLDB0::GateType::Xor: kind = K::Xor; break;
    case NLDB0::GateType::Xnor: kind = K::Xnor; break;
    case NLDB0::GateType::Buf: kind = K::Buf; break;
    case NLDB0::GateType::Not: kind = K::Not; break;
    default: return nullptr;
  }
  // A reduction with one lane is a unary operation, not a lane-wise reduction.
  if (operands.size() == 1 && type.isNInput())
    kind = (kind == K::Nand || kind == K::Nor || kind == K::Xnor) ? K::Not : K::Buf;
  auto* instance = SNLRTLPrimitives::createWordBitwiseGate(design, kind, operands, output);
  annotateSourceInfo(instance, sourceRange);
  return instance;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::createWordGateResult(
  SNLDesign* design, const NLDB0::GateType& type,
  const std::vector<std::vector<SNLBitNet*>>& operands,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto width = operands.front().size();
  std::vector<SNLBitNet*> result(width, nullptr);
  std::vector<size_t> pending;
  std::vector<size_t> laneResult(width);
  std::unordered_map<GateOutputCacheKey, size_t, GateOutputCacheKeyHash> pendingResults;
  std::vector<std::vector<SNLBitNet*>> normalized(operands.size());
  for (size_t lane = 0; lane < width; ++lane) {
    auto*& value = result[lane];
    auto* a = operands[0][lane];
    if (operands.size() == 1 && type == NLDB0::GateType::Not && a->isConstant()) {
      value = a->isConstant0() ? getConstNet(design, true) : a->isConstant1() ?
          getConstNet(design, false) : getConstNet(design, slang::logic_t::x);
    } else if (operands.size() == 2) {
      auto* b = operands[1][lane];
      if (type == NLDB0::GateType::And) {
        if (a->isConstant0() || b->isConstant0()) value = getConstNet(design, false);
        else if (a->isConstant1()) value = b;
        else if (b->isConstant1()) value = a;
      } else if (type == NLDB0::GateType::Or) {
        if (a->isConstant1() || b->isConstant1()) value = getConstNet(design, true);
        else if (a->isConstant0()) value = b;
        else if (b->isConstant0()) value = a;
      } else if (type == NLDB0::GateType::Xor) {
        if (a->isConstant0()) value = b;
        else if (b->isConstant0()) value = a;
      }
    }
    if (value) {
      if (value->isConstantZ()) value = getConstNet(design, slang::logic_t::x);
      continue;
    }
    // Share existing lane results, including width-one control expressions.
    // Lookup only: pointer hashing never drives observable traversal order.
    GateOutputCacheKey key{design, type.getString(), {}};
    for (const auto& operand : operands) key.inputs.push_back(operand[lane]);
    if (const auto found = gateOutputCache_.find(key); found != gateOutputCache_.end()) {
      value = getSingleBitNet(found->second);
      continue;
    }
    const auto [found, inserted] = pendingResults.emplace(std::move(key), pending.size());
    laneResult[lane] = found->second;
    if (!inserted) continue;
    pending.push_back(lane);
    for (size_t operand = 0; operand < operands.size(); ++operand)
      normalized[operand].push_back(operands[operand][lane]);
  }
  if (pending.empty()) return result;
  auto* output = pending.size() == 1 ? static_cast<SNLNet*>(SNLScalarNet::create(design)) :
      SNLBusNet::create(design, pending.size() - 1, 0);
  annotateSourceInfo(output, sourceRange);
  auto bits = collectBits(output);
  createWordGateInstance(design, type, normalized, bits, sourceRange);
  for (size_t index = 0; index < pending.size(); ++index) {
    GateOutputCacheKey key{design, type.getString(), {}};
    for (const auto& operand : normalized) key.inputs.push_back(operand[index]);
    gateOutputCache_.emplace(std::move(key), bits[index]);
  }
  for (size_t lane = 0; lane < width; ++lane)
    if (!result[lane]) result[lane] = bits[laneResult[lane]];
  return result;
}

bool SNLSVConstructorImpl::hasNonTransferableAliasMetadata(const SNLDesignObject* object) const {
  if (!object ||
      !object->getAttributes().empty() ||
      !object->getProperties().empty()) {
    return true;
  }
  if (liveASTLink_ && liveASTLink_->getSymbol(object)) {
    return true;
  }
  const auto* rtlInfos = object->getRTLInfos();
  return rtlInfos && (!rtlInfos->getInfos().empty() || rtlInfos->getSourceDeclaration());
}

void SNLSVConstructorImpl::retainAliasSourceLocation(
  const SNLDesignObject* from,
  SNLDesignObject* producer) const {
  if (!from || !producer) {
    return; // LCOV_EXCL_LINE
  }
  const auto* fromInfos = from->getRTLInfos();
  if (!fromInfos) return;
  auto* producerInfos = getOrCreateRTLInfos(producer);
  for (const auto& origin: fromInfos->getSourceOrigins()) {
    producerInfos->addSourceOrigin(origin);
  }
  if (!fromInfos->hasSourceLoc()) return;
  if (producerInfos && producerInfos->hasSourceLoc()) {
    return;
  }
  producerInfos = getOrCreateRTLInfos(producer);
  producerInfos->setSourceLoc(*fromInfos->getSourceLoc());
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  svPerfReport_.rtlInfoSetCalls += 5;
  noteSVPerfProgress();
#endif
}

bool SNLSVConstructorImpl::tryCollapseAnonymousAssignAlias(SNLInstance* assignInstance) {
  if (!assignInstance || !NLDB0::isAssign(assignInstance->getModel())) {
    return false;
  }
  auto* assignInput = assignInstance->getInstTerm(NLDB0::getAssignInput());
  auto* assignOutput = assignInstance->getInstTerm(NLDB0::getAssignOutput());
  if (!assignInput || !assignOutput) {
    return false; // LCOV_EXCL_LINE
  }

  if (auto* busBit = dynamic_cast<SNLBusNetBit*>(assignInput->getNet())) {
    return tryCollapseAnonymousBusAssignAlias(busBit->getBus());
  }

  auto* aliasNet = dynamic_cast<SNLScalarNet*>(assignInput->getNet());
  auto* destinationNet = dynamic_cast<SNLBitNet*>(assignOutput->getNet());
  if (!aliasNet ||
      !destinationNet ||
      aliasNet == destinationNet ||
      !aliasNet->isUnnamed() ||
      aliasNet->getType() != SNLNet::Type::Standard ||
      destinationNet->getType() != SNLNet::Type::Standard ||
      !aliasNet->getBitTerms().empty() ||
      hasNonTransferableAliasMetadata(aliasNet) ||
      hasNonTransferableAliasMetadata(assignInstance)) {
    return false;
  }

  // The alias must have exactly one producer and exactly one consumer: the
  // assign input being removed. Direct incident-component traversal keeps
  // this proportional to the connectivity of the candidate net.
  if (aliasNet->getComponents().size() != 2) {
    return false;
  }
  SNLInstTerm* producerOutput = nullptr;
  for (auto* component : aliasNet->getComponents()) {
    auto* instTerm = dynamic_cast<SNLInstTerm*>(component);
    if (!instTerm) {
      return false; // LCOV_EXCL_LINE
    }
    if (instTerm == assignInput) {
      continue;
    }
    if (producerOutput ||
        instTerm->getDirection() != SNLTerm::Direction::Output ||
        !instTerm->getInstance() ||
        NLDB0::isAssign(instTerm->getInstance()->getModel())) {
      return false;
    }
    producerOutput = instTerm;
  }
  if (!producerOutput) {
    // With exactly two unique components, one is assignInput and the other
    // either becomes producerOutput or returns from the loop above.
    return false; // LCOV_EXCL_LINE defensive: component invariant
  }

  // The destination may have loads and an output port, but the candidate
  // assign must be its only driver. Input/inout design ports are themselves
  // externally driven and therefore cannot accept the producer directly.
  for (auto* instTerm : destinationNet->getInstTerms()) {
    if (instTerm == assignOutput) {
      continue;
    }
    if (!instTerm || instTerm->getDirection() != SNLTerm::Direction::Input) {
      return false;
    }
  }
  for (auto* bitTerm : destinationNet->getBitTerms()) {
    if (!bitTerm || bitTerm->getDirection() != SNLTerm::Direction::Output) {
      return false;
    }
  }

  auto* producer = producerOutput->getInstance();
  retainAliasSourceLocation(aliasNet, producer);
  retainAliasSourceLocation(assignInstance, producer);
  producerOutput->setNet(destinationNet);
  assignInstance->destroy();
  forgetInlinedCallNet(aliasNet);
  aliasNet->destroy();
  return true;
}

bool SNLSVConstructorImpl::tryCollapseAnonymousBusAssignAlias(SNLBusNet* alias) {
  if (!alias || !alias->isUnnamed() ||
      hasNonTransferableAliasMetadata(alias)) {
    return false;
  }
  const auto aliasBits = collectBits(alias);
  std::vector<SNLInstance*> assigns;
  std::vector<SNLInstTerm*> producers;
  std::vector<SNLBitNet*> destinations;
  SNLInstance* producer = nullptr;
  SNLBusNet* destination = nullptr;
  for (auto* bit : aliasBits) {
    if (bit->getType() != SNLNet::Type::Standard ||
        !bit->getBitTerms().empty() || bit->getComponents().size() != 2 ||
        hasNonTransferableAliasMetadata(bit)) {
      return false;
    }
    SNLInstTerm* producerOutput = nullptr;
    SNLInstance* assign = nullptr;
    for (auto* component : bit->getComponents()) {
      auto* term = dynamic_cast<SNLInstTerm*>(component);
      if (!term || !term->getInstance()) {
        return false; // LCOV_EXCL_LINE defensive: no design terms, inst terms have owners
      }
      if (NLDB0::isAssign(term->getInstance()->getModel()) &&
          term->getBitTerm() == NLDB0::getAssignInput()) {
        assign = term->getInstance();
      } else if (term->getDirection() == SNLTerm::Direction::Output &&
                 !NLDB0::isAssign(term->getInstance()->getModel())) {
        producerOutput = term;
      } else {
        return false;
      }
    }
    if (!assign || !producerOutput ||
        hasNonTransferableAliasMetadata(assign)) {
      return false;
    }
    if (producer && producer != producerOutput->getInstance()) {
      return false;
    }
    producer = producerOutput->getInstance();
    auto* assignOutput = assign->getInstTerm(NLDB0::getAssignOutput());
    auto* destinationBit = dynamic_cast<SNLBusNetBit*>(assignOutput->getNet());
    if (!destinationBit || destinationBit->getBus() == alias ||
        destinationBit->getType() != SNLNet::Type::Standard) {
      return false;
    }
    if (destination && destination != destinationBit->getBus()) {
      return false;
    }
    destination = destinationBit->getBus();
    for (auto* term : destinationBit->getInstTerms()) {
      if (term != assignOutput &&
          (term->getDirection() != SNLTerm::Direction::Input ||
           term->getInstance() == producer)) {
        return false;
      }
    }
    for (auto* term : destinationBit->getBitTerms()) {
      if (term->getDirection() != SNLTerm::Direction::Output) {
        return false;
      }
    }
    assigns.push_back(assign);
    producers.push_back(producerOutput);
    destinations.push_back(destinationBit);
  }
  // Fuse only a complete bus-to-bus mapping in significance order. Partial
  // slices, reordering, extension, and truncation keep their assignments.
  if (!destination || destinations != collectBits(destination)) {
    return false;
  }
  retainAliasSourceLocation(alias, producer);
  for (size_t bit = 0; bit < assigns.size(); ++bit) {
    retainAliasSourceLocation(aliasBits[bit], producer);
    retainAliasSourceLocation(assigns[bit], producer);
    producers[bit]->setNet(destinations[bit]);
    assigns[bit]->destroy();
  }
  forgetInlinedCallNet(alias);
  alias->destroy();
  return true;
}

void SNLSVConstructorImpl::collapseAnonymousAssignAliases() {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
  const SVPerfScopedTimer timer(
    svPerfReport_,
    svPerfReport_.collapseAnonymousAssignAliasesDuration);
  svPerfReport_.anonymousAssignAliasCandidates =
    anonymousAssignAliasCandidates_.size();
#endif
  // A successful bus fusion destroys every assign sourced by that bus.
  // Deduplicate all candidates before mutating connectivity.
  std::unordered_set<SNLBusNet*> buses;
  std::vector<SNLInstance*> candidates;
  for (auto* candidate : anonymousAssignAliasCandidates_) {
    auto* input = candidate->getInstTerm(NLDB0::getAssignInput());
    auto* bit = dynamic_cast<SNLBusNetBit*>(input->getNet());
    if (!bit || buses.insert(bit->getBus()).second) {
      candidates.push_back(candidate);
    }
  }
  for (auto* candidate : candidates) {
    if (tryCollapseAnonymousAssignAlias(candidate)) {
#ifdef NAJA_ENABLE_SV_CONSTRUCTOR_PERF_REPORT
      ++svPerfReport_.anonymousAssignAliasesCollapsed;
#endif
    }
  }
  anonymousAssignAliasCandidates_.clear();
}

SNLInstance* SNLSVConstructorImpl::createAssignInstance(
  SNLDesign* design,
  SNLNet* inNet,
  SNLNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!inNet || !outNet || outNet->isAssignConstant()) {
    return nullptr; // LCOV_EXCL_LINE: Callers resolve non-null sources and writable, nonconstant destinations.
  }
  auto assignGate = NLDB0::getAssign();
  auto assignInput = NLDB0::getAssignInput();
  auto assignOutput = NLDB0::getAssignOutput();
  if (auto* outBit = dynamic_cast<SNLBitNet*>(outNet)) {
    for (auto* instTerm : outBit->getInstTerms()) {
      if (!instTerm ||
          instTerm->getBitTerm() != assignOutput ||
          !instTerm->getInstance() ||
          !NLDB0::isAssign(instTerm->getInstance()->getModel())) {
        continue;
      }
      auto* inputTerm = instTerm->getInstance()->getInstTerm(assignInput);
      if (inputTerm && inputTerm->getNet() == inNet) {
        return instTerm->getInstance();
      }
    }
  }
  auto assignInst = SNLInstance::create(design, assignGate);
  annotateSourceInfo(assignInst, sourceRange);
  if (assignInput) {
    if (auto inTerm = assignInst->getInstTerm(assignInput)) {
      inTerm->setNet(inNet);
    }
  }
  if (assignOutput) {
    if (auto outTerm = assignInst->getInstTerm(assignOutput)) {
      outTerm->setNet(outNet);
    }
  }
  if (auto* scalarInput = dynamic_cast<SNLScalarNet*>(inNet);
      scalarInput && scalarInput->isUnnamed()) {
    anonymousAssignAliasCandidates_.push_back(assignInst);
  } else if (auto* busInput = dynamic_cast<SNLBusNetBit*>(inNet);
             busInput && busInput->getBus()->isUnnamed()) {
    anonymousAssignAliasCandidates_.push_back(assignInst);
  }
  return assignInst;
}

bool SNLSVConstructorImpl::createDirectAssign(
  SNLDesign* design,
  SNLNet* rhsNet,
  SNLNet* lhsNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!rhsNet || !lhsNet) {
    return false; // LCOV_EXCL_LINE
  }
  if (auto lhsScalar = dynamic_cast<SNLScalarNet*>(lhsNet)) {
    auto rhsScalar = dynamic_cast<SNLScalarNet*>(rhsNet);
    if (!rhsScalar) {
      return false;
    }
    createAssignInstance(design, rhsScalar, lhsScalar, sourceRange);
    return true;
  }
  auto lhsBus = dynamic_cast<SNLBusNet*>(lhsNet);
  auto rhsBus = dynamic_cast<SNLBusNet*>(rhsNet);
  if (!lhsBus || !rhsBus) {
    return false; // LCOV_EXCL_LINE: Context sizing materializes scalar-to-bus conversions before direct net assignment.
  }
  if (lhsBus->getWidth() != rhsBus->getWidth()) {
    return false;
  }
  auto lhsBit = lhsBus->getMSB();
  auto rhsBit = rhsBus->getMSB();
  auto lhsDesc = lhsBus->getMSB() > lhsBus->getLSB();
  auto rhsDesc = rhsBus->getMSB() > rhsBus->getLSB();
  auto lhsStop = lhsDesc ? -1 : 1;
  auto rhsStop = rhsDesc ? -1 : 1;
  while (lhsBit != lhsBus->getLSB() + lhsStop &&
         rhsBit != rhsBus->getLSB() + rhsStop) {
    auto lhsNetBit = lhsBus->getBit(lhsBit);
    auto rhsNetBit = rhsBus->getBit(rhsBit);
    if (lhsNetBit && rhsNetBit) {
      createAssignInstance(design, rhsNetBit, lhsNetBit, sourceRange);
    }
    lhsDesc ? --lhsBit : ++lhsBit;
    rhsDesc ? --rhsBit : ++rhsBit;
  }
  return true;
}

SNLScalarNet* SNLSVConstructorImpl::getConstNet(
  SNLDesign* design,
  SNLNet::Type::TypeEnum type) {
  std::unordered_map<SNLDesign*, SNLScalarNet*>* cache = nullptr;
  switch (type) {
    case SNLNet::Type::Assign0: cache = &const0Nets_; break;
    case SNLNet::Type::Assign1: cache = &const1Nets_; break;
    case SNLNet::Type::AssignX: cache = &constXNets_; break;
    case SNLNet::Type::AssignZ: cache = &constZNets_; break;
    default:
      // All callers select one of the four assign-constant types above.
      throw SNLSVInternalError("Internal error: non-assign type requested as constant net"); // LCOV_EXCL_LINE
  }
  auto it = cache->find(design);
  if (it != cache->end()) {
    return it->second;
  }
  auto net = SNLScalarNet::create(design);
  net->setType(type);
  (*cache)[design] = net;
  return net;
}

SNLScalarNet* SNLSVConstructorImpl::getConstNet(SNLDesign* design, bool one) {
  return getConstNet(
    design,
    one ? SNLNet::Type::Assign1 : SNLNet::Type::Assign0);
}

SNLScalarNet* SNLSVConstructorImpl::getConstNet(SNLDesign* design, slang::logic_t value) {
  if (exactlyEqual(value, slang::logic_t(0))) {
    return getConstNet(design, SNLNet::Type::Assign0);
  }
  if (exactlyEqual(value, slang::logic_t(1))) {
    return getConstNet(design, SNLNet::Type::Assign1);
  }
  if (exactlyEqual(value, slang::logic_t::x)) {
    return getConstNet(design, SNLNet::Type::AssignX);
  }
  if (exactlyEqual(value, slang::logic_t::z)) {
    return getConstNet(design, SNLNet::Type::AssignZ);
  }
  // slang::logic_t only represents 0, 1, X, and Z.
  throw SNLSVInternalError("Internal error: invalid four-state constant value"); // LCOV_EXCL_LINE
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::collectBits(SNLNet* net) {
  std::vector<SNLBitNet*> bits;
  if (!net) {
    return bits; // LCOV_EXCL_LINE
  }
  if (auto* bit = dynamic_cast<SNLBitNet*>(net)) {
    bits.push_back(bit);
    return bits;
  }
  auto bus = dynamic_cast<SNLBusNet*>(net);
  if (!bus) {
    return bits; // LCOV_EXCL_LINE
  }
  auto msb = bus->getMSB();
  auto lsb = bus->getLSB();
  auto step = lsb <= msb ? 1 : -1;
  for (auto bit = lsb; bit != msb + step; bit += step) {
    if (auto busBit = bus->getBit(bit)) {
      bits.push_back(busBit);
    }
  }
  return bits;
}

size_t SNLSVConstructorImpl::getPackedNetRefWidth(const PackedNetRef& ref) const {
  if (!ref.net) {
    return 0; // LCOV_EXCL_LINE
  }
  if (dynamic_cast<SNLScalarNet*>(ref.net)) {
    return 1;
  }
  return static_cast<size_t>(ref.msb >= ref.lsb ? ref.msb - ref.lsb + 1 : ref.lsb - ref.msb + 1);
}

bool SNLSVConstructorImpl::tryGetPackedNetRef(const std::vector<SNLBitNet*>& bits, PackedNetRef& ref) const {
  if (bits.empty()) {
    return false; // LCOV_EXCL_LINE
  }
  if (bits.size() == 1) {
    ref = PackedNetRef{bits.front(), 0, 0}; // LCOV_EXCL_LINE: Width-one ports and state use scalar paths before packed-range optimization.
    return true; // LCOV_EXCL_LINE
  }

  auto* firstBusBit = dynamic_cast<SNLBusNetBit*>(bits.front());
  if (!firstBusBit) {
    return false;
  }
  auto* bus = firstBusBit->getBus();
  int direction = 0;
  for (size_t i = 1; i < bits.size(); ++i) {
    auto* currentBusBit = dynamic_cast<SNLBusNetBit*>(bits[i]);
    auto* previousBusBit = dynamic_cast<SNLBusNetBit*>(bits[i - 1]);
    if (!currentBusBit || !previousBusBit || currentBusBit->getBus() != bus) {
      return false;
    }
    const auto delta = currentBusBit->getBit() - previousBusBit->getBit();
    if (delta != 1 && delta != -1) {
      return false;
    }
    if (direction == 0) {
      direction = delta;
    } else if (delta != direction) {
      return false;
    }
  }
  auto* lastBusBit = dynamic_cast<SNLBusNetBit*>(bits.back());
  if (!lastBusBit) {
    return false; // LCOV_EXCL_LINE
  }
  ref = PackedNetRef{bus, lastBusBit->getBit(), firstBusBit->getBit()};
  return true;
}

// Current callers connect PackedNetRef ranges directly; this inverse helper
// is retained for future callers and has no current execution path.
// LCOV_EXCL_START
std::vector<SNLBitNet*> SNLSVConstructorImpl::collectBits(const PackedNetRef& ref) {
  if (!ref.net) {
    return {}; // LCOV_EXCL_LINE
  }
  if (auto* bit = dynamic_cast<SNLBitNet*>(ref.net)) {
    return {bit};
  }
  std::vector<SNLBitNet*> bits;
  auto* bus = static_cast<SNLBusNet*>(ref.net);
  const auto step = ref.lsb <= ref.msb ? 1 : -1;
  for (auto bit = ref.lsb; bit != ref.msb + step; bit += step) {
    if (auto* busBit = bus->getBit(bit)) {
      bits.push_back(busBit);
    }
  }
  return bits;
}
// LCOV_EXCL_STOP

void SNLSVConstructorImpl::connectInstanceTermBits(
  SNLInstance* instance,
  SNLTerm* term,
  const std::vector<SNLBitNet*>& bits) {
  if (!instance || !term || bits.size() != static_cast<size_t>(term->getWidth())) {
    throw SNLSVInternalError("Internal error: primitive terminal width mismatch"); // LCOV_EXCL_LINE: Primitive terminals and bit vectors are constructed from the same validated width.
  }
  SNLInstance::Terms orderedTerms;
  orderedTerms.reserve(bits.size());
  if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
    const auto step = bus->getMSB() >= bus->getLSB() ? 1 : -1;
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      orderedTerms.push_back(bus->getBit(
        bus->getLSB() + step * static_cast<NLID::Bit>(bit)));
    }
  } else {
    // Current callers connect only DB0 bus terminals, including width one.
    orderedTerms.push_back(static_cast<SNLBitTerm*>(term)); // LCOV_EXCL_LINE alternate scalar terminal
  }
  instance->setTermsNets(orderedTerms, bits);
}

SNLBitNet* SNLSVConstructorImpl::getSingleBitNet(SNLNet* net) {
  if (!net) {
    return nullptr;
  }
  if (auto bit = dynamic_cast<SNLBitNet*>(net)) {
    return bit;
  }
  auto bus = dynamic_cast<SNLBusNet*>(net);
  if (!bus || bus->getWidth() != 1) {
    return nullptr;
  }
  return bus->getBit(bus->getMSB()); // LCOV_EXCL_LINE
}

SNLBitNet* SNLSVConstructorImpl::reduceBitsToTruthBit(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (bits.empty()) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  SNLBitNet* reducedBit = const0;
  for (auto* bit : bits) {
    if (bit == const1) {
      return const1;
    }
    if (bit == const0) {
      continue;
    }
    if (reducedBit == const0) {
      reducedBit = bit;
      continue;
    }
    if (reducedBit == bit) {
      continue;
    }
    auto* nextBit = SNLScalarNet::create(design);
    annotateSourceInfo(nextBit, sourceRange);
    if (!createBinaryGate(
          design,
          NLDB0::GateType(NLDB0::GateType::Or),
          reducedBit,
          bit,
          nextBit,
          sourceRange)) {
      return nullptr; // LCOV_EXCL_LINE
    }
    reducedBit = nextBit;
  }
  return reducedBit;
}

SNLBitNet* SNLSVConstructorImpl::createLogicalImplicationBit(
  SNLDesign* design,
  SNLBitNet* lhsBit,
  SNLBitNet* rhsBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!lhsBit || !rhsBit) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (lhsBit == const0 || rhsBit == const1 || lhsBit == rhsBit) {
    return const1;
  }
  if (lhsBit == const1) {
    return rhsBit;
  }
  if (rhsBit == const0) {
    return createNotBitGate(design, lhsBit, sourceRange);
  }

  auto* notLhs = createNotBitGate(design, lhsBit, sourceRange);
  if (!notLhs) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* outBit = SNLScalarNet::create(design);
  annotateSourceInfo(outBit, sourceRange);
  return getSingleBitNet(createBinaryGate(
    design,
    NLDB0::GateType(NLDB0::GateType::Or),
    notLhs,
    rhsBit,
    outBit,
    sourceRange));
}

SNLBitNet* SNLSVConstructorImpl::createLogicalEquivalenceBit(
  SNLDesign* design,
  SNLBitNet* lhsBit,
  SNLBitNet* rhsBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!lhsBit || !rhsBit) {
    return nullptr; // LCOV_EXCL_LINE
  }
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (lhsBit == rhsBit) {
    return const1;
  }
  if (lhsBit == const1) {
    return rhsBit;
  }
  if (rhsBit == const1) {
    return lhsBit;
  }
  if (lhsBit == const0) {
    return createNotBitGate(design, rhsBit, sourceRange);
  }
  if (rhsBit == const0) {
    return createNotBitGate(design, lhsBit, sourceRange);
  }

  auto* outBit = SNLScalarNet::create(design);
  annotateSourceInfo(outBit, sourceRange);
  return getSingleBitNet(createBinaryGate(
    design,
    NLDB0::GateType(NLDB0::GateType::Xnor),
    lhsBit,
    rhsBit,
    outBit,
    sourceRange));
}

SNLBitNet* SNLSVConstructorImpl::createLogicalBinaryBit(
  SNLDesign* design,
  slang::ast::BinaryOperator op,
  SNLBitNet* lhsBit,
  SNLBitNet* rhsBit,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (op == slang::ast::BinaryOperator::LogicalImplication) {
    return createLogicalImplicationBit(design, lhsBit, rhsBit, sourceRange);
  }
  if (op == slang::ast::BinaryOperator::LogicalEquivalence) {
    return createLogicalEquivalenceBit(design, lhsBit, rhsBit, sourceRange);
  }
  return nullptr; // LCOV_EXCL_LINE
}

SNLBitNet* SNLSVConstructorImpl::resolveConditionNet(
  SNLDesign* design,
  const Expression& conditionExpr,
  const std::string& condBaseName,
  const std::optional<slang::SourceRange>& sourceRange) {
  const auto* stripped = stripConversions(conditionExpr);
  if (!stripped) {
    return nullptr; // LCOV_EXCL_LINE
  }
  bool constantBit = false;
  if (getConstantBit(*stripped, constantBit)) {
    return static_cast<SNLBitNet*>(getConstNet(design, constantBit));
  }

  auto resolveSingleBitExpression = [&](const Expression& expr) -> SNLBitNet* {
    const auto* strippedExpr = stripConversions(expr);
    if (!strippedExpr) {
      return nullptr; // LCOV_EXCL_LINE
    }
    if (strippedExpr->kind == slang::ast::ExpressionKind::ConditionalOp) {
      const auto& conditionalExpr =
        strippedExpr->as<slang::ast::ConditionalExpression>();
      if (const auto* knownSide = conditionalExpr.knownSide()) {
        return resolveConditionNet(
          design,
          *knownSide,
          joinName("cond_known", condBaseName),
          sourceRange);
      }
      if (conditionalExpr.conditions.size() != 1 ||
          !conditionalExpr.conditions.front().expr) {
        return nullptr; // LCOV_EXCL_LINE: Slang ternaries have exactly one condition with a non-null expression.
      }

      auto conditionalSourceRange =
        sourceRange ? sourceRange : getSourceRange(*strippedExpr);
      auto* selectBit = resolvePatternConditionNet(
        design,
        *conditionalExpr.conditions.front().expr,
        conditionalExpr.conditions.front().pattern,
        joinName("cond_sel", condBaseName),
        conditionalSourceRange);
      if (!selectBit) {
        return nullptr;
      }

      auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
      auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
      if (selectBit == const1) {
        return resolveConditionNet(
          design,
          conditionalExpr.left(),
          joinName("cond_true", condBaseName),
          conditionalSourceRange);
      }
      if (selectBit == const0) {
        return resolveConditionNet(
          design,
          conditionalExpr.right(),
          joinName("cond_false", condBaseName),
          conditionalSourceRange);
      }

      auto* trueBit = resolveConditionNet(
        design,
        conditionalExpr.left(),
        joinName("cond_true", condBaseName),
        conditionalSourceRange);
      auto* falseBit = resolveConditionNet(
        design,
        conditionalExpr.right(),
        joinName("cond_false", condBaseName),
        conditionalSourceRange);
      if (!trueBit || !falseBit) {
        return nullptr;
      }
      if (trueBit == falseBit) {
        return trueBit;
      }

      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, conditionalSourceRange);
      createMux2Instance(
        design,
        selectBit,
        falseBit,
        trueBit,
        outBit,
        conditionalSourceRange);
      return outBit;
    }
    if (strippedExpr->kind == slang::ast::ExpressionKind::BinaryOp) {
      const auto& binaryExpr = strippedExpr->as<slang::ast::BinaryExpression>();
      const auto logicalOp =
        (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd) ||
        (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr);
      const auto leftWidth = getIntegralExpressionBitWidth(binaryExpr.left());
      const auto rightWidth = getIntegralExpressionBitWidth(binaryExpr.right());
      const auto bitwiseSingleBitOp =
        leftWidth && *leftWidth == 1 &&
        rightWidth && *rightWidth == 1 &&
        ((binaryExpr.op == slang::ast::BinaryOperator::BinaryAnd) ||
         (binaryExpr.op == slang::ast::BinaryOperator::BinaryOr));
      if (logicalOp || bitwiseSingleBitOp) {
        auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
        auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
        auto* lhsBit = resolveConditionNet(
          design,
          binaryExpr.left(),
          joinName("cond_l", condBaseName),
          sourceRange);
        if (!lhsBit) {
          return nullptr;
        }

        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd && lhsBit == const0) {
          return const0;
        }
        if (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr && lhsBit == const1) {
          return const1;
        }

        auto* rhsBit = resolveConditionNet(
          design,
          binaryExpr.right(),
          joinName("cond_r", condBaseName),
          sourceRange);
        if (!rhsBit) {
          return nullptr;
        }

        const bool isAndOp =
          binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd ||
          binaryExpr.op == slang::ast::BinaryOperator::BinaryAnd;
        if (isAndOp) {
          if (rhsBit == const0) {
            return const0;
          }
          if (lhsBit == const1) {
            return rhsBit;
          }
          if (rhsBit == const1) {
            return lhsBit;
          }
          if (lhsBit == rhsBit) {
            return lhsBit;
          }
        } else {
          if (rhsBit == const1) {
            return const1;
          }
          if (lhsBit == const0) {
            return rhsBit;
          }
          if (rhsBit == const0) {
            return lhsBit;
          }
          if (lhsBit == rhsBit) {
            return lhsBit;
          }
        }

        auto logicalSourceRange = sourceRange ? sourceRange : getSourceRange(*strippedExpr);
        auto* outBit = SNLScalarNet::create(design);
        annotateSourceInfo(outBit, logicalSourceRange);
        const auto gateType = isAndOp
          ? NLDB0::GateType(NLDB0::GateType::And)
          : NLDB0::GateType(NLDB0::GateType::Or);
        return getSingleBitNet(createBinaryGate(
          design,
          gateType,
          lhsBit,
          rhsBit,
          outBit,
          logicalSourceRange));
      }
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalImplication ||
          binaryExpr.op == slang::ast::BinaryOperator::LogicalEquivalence) {
        auto* lhsBit = resolveConditionNet(
          design,
          binaryExpr.left(),
          joinName("cond_l", condBaseName),
          sourceRange);
        auto* rhsBit = resolveConditionNet(
          design,
          binaryExpr.right(),
          joinName("cond_r", condBaseName),
          sourceRange);
        if (!lhsBit || !rhsBit) {
          return nullptr;
        }
        auto logicalSourceRange = sourceRange ? sourceRange : getSourceRange(*strippedExpr);
        return createLogicalBinaryBit(
          design,
          binaryExpr.op,
          lhsBit,
          rhsBit,
          logicalSourceRange);
      }

      if (!isEqualityBinaryOp(binaryExpr.op) && !isInequalityBinaryOp(binaryExpr.op)) {
        if (isRelationalBinaryOp(binaryExpr.op)) {
          auto* compareBit = SNLScalarNet::create(design);
          auto compareSourceRange = sourceRange ? sourceRange : getSourceRange(*strippedExpr);
          annotateSourceInfo(compareBit, compareSourceRange);
          if (!createRelationalAssign(
                design,
                compareBit,
                binaryExpr.left(),
                binaryExpr.right(),
                binaryExpr.op,
                compareSourceRange)) {
            return nullptr; // LCOV_EXCL_LINE
          }
          return compareBit;
        }
      } else {
        auto* compareBit = SNLScalarNet::create(design);
        auto compareSourceRange = sourceRange ? sourceRange : getSourceRange(*strippedExpr);
        annotateSourceInfo(compareBit, compareSourceRange);
        const bool ok = createComparisonAssign(
          design,
          compareBit,
          binaryExpr.left(),
          binaryExpr.right(),
          binaryExpr.op,
          compareSourceRange);
        if (!ok) {
          return nullptr;
        }
        return compareBit;
      }
    }
    if (strippedExpr->kind == slang::ast::ExpressionKind::UnaryOp) {
      const auto& unaryExpr = strippedExpr->as<slang::ast::UnaryExpression>();
      const bool isReductionOp =
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseAnd ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseOr ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseXor ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNand ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNor ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseXnor;
      if (isReductionOp) {
        auto exprWidth = getIntegralExpressionBitWidth(*strippedExpr);
        if (!exprWidth || *exprWidth != 1) {
          return nullptr; // LCOV_EXCL_LINE
        }
        std::vector<SNLBitNet*> exprBits;
        if (!resolveExpressionBits(design, *strippedExpr, 1, exprBits) ||
            exprBits.size() != 1) {
          return nullptr; // LCOV_EXCL_LINE
        }
        return exprBits.front();
      }
    }
    if (auto* bit = getSingleBitNet(resolveExpressionNet(design, *strippedExpr))) {
      return bit;
    }
    // For direct Call conditions (user functions, DPI calls, system calls):
    // try resolving and reducing the integral result first; if that fails,
    // fall back to constant-false so the enclosing sequential block can
    // still be lowered.
    if (strippedExpr->kind == slang::ast::ExpressionKind::Call) {
      auto callWidth = getIntegralExpressionBitWidth(*strippedExpr);
      if (callWidth && *callWidth) {
        std::vector<SNLBitNet*> callBits;
        if (resolveExpressionBits(design, *strippedExpr, *callWidth, callBits) &&
            callBits.size() == *callWidth) {
          if (*callWidth == 1) {
            return callBits.front();
          }
          return reduceBitsToTruthBit(design, callBits, sourceRange);
        }
        // Non-synthesizable / unresolvable call: treat as constant-0
        // for structural netlist purposes.
        return static_cast<SNLBitNet*>(getConstNet(design, false));
      }
      return nullptr;
    }
    auto exprWidth = getIntegralExpressionBitWidth(*strippedExpr);
    if (!exprWidth || !*exprWidth) {
      return nullptr;
    }
    std::vector<SNLBitNet*> exprBits;
    if (!resolveExpressionBits(
          design,
          *strippedExpr,
          static_cast<size_t>(*exprWidth),
          exprBits) ||
        exprBits.size() != static_cast<size_t>(*exprWidth)) {
      return nullptr;
    }
    return reduceBitsToTruthBit(design, exprBits, sourceRange);
  };

  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
    if (unaryExpr.op == slang::ast::UnaryOperator::LogicalNot) {
      auto operandNet = resolveConditionNet(
        design,
        unaryExpr.operand(),
        joinName("cond_not_in", condBaseName),
        sourceRange);
      if (!operandNet) {
        return nullptr;
      }

      auto condNet = getOrCreateNamedNet(
        design,
        joinName("cond_not", condBaseName),
        nullptr,
        sourceRange);
      auto condBit = getSingleBitNet(condNet);
      if (!condBit) {
        return nullptr; // LCOV_EXCL_LINE
      }
      createUnaryGate(
        design,
        NLDB0::GateType(NLDB0::GateType::Not),
        operandNet,
        condBit,
        sourceRange);
      return condBit;
    }
  }

  return resolveSingleBitExpression(conditionExpr);
}

SNLBitNet* SNLSVConstructorImpl::resolvePatternConditionNet(
  SNLDesign* design,
  const Expression& conditionExpr,
  const slang::ast::Pattern* conditionPattern,
  const std::string& condBaseName,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!conditionPattern) {
    return resolveConditionNet(design, conditionExpr, condBaseName, sourceRange);
  }
  if (conditionPattern->kind == slang::ast::PatternKind::Wildcard) {
    return static_cast<SNLBitNet*>(getConstNet(design, true));
  }
  if (conditionPattern->kind != slang::ast::PatternKind::Constant) {
    return nullptr;
  }

  auto conditionSourceRange = sourceRange;
  if (!conditionSourceRange) {
    conditionSourceRange = conditionPattern->sourceRange; // LCOV_EXCL_LINE
  }
  const auto& constantPattern =
    conditionPattern->as<slang::ast::ConstantPattern>();
  SNLBitNet* matchBit = nullptr;
  if (!buildCaseInsideMatchBit(
        design,
        conditionExpr,
        constantPattern.expr,
        matchBit,
        conditionSourceRange) ||
      !matchBit) {
    return nullptr;
  }
  return matchBit;
}

std::string SNLSVConstructorImpl::getExpressionBaseName(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (stripped && slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    const auto& valueExpr = stripped->as<slang::ast::ValueExpressionBase>();
    return getLoweredSymbolName(valueExpr.symbol);
  }
  return {}; // LCOV_EXCL_LINE
}

std::string SNLSVConstructorImpl::describeExpressionKind(slang::ast::ExpressionKind kind) const {
  if (kind == slang::ast::ExpressionKind::Invalid) {
    return "InvalidExpression";
  }
  if (kind == slang::ast::ExpressionKind::UnaryOp) {
    return "UnaryOp";
  }
  if (kind == slang::ast::ExpressionKind::BinaryOp) {
    return "BinaryOp";
  }
  if (kind == slang::ast::ExpressionKind::ElementSelect) {
    return "ElementSelect";
  }
  if (kind == slang::ast::ExpressionKind::RangeSelect) {
    return "RangeSelect";
  }
  if (kind == slang::ast::ExpressionKind::MemberAccess) {
    return "MemberAccess";
  }
  if (kind == slang::ast::ExpressionKind::Concatenation) {
    return "Concatenation";
  }
  if (kind == slang::ast::ExpressionKind::Streaming) {
    return "Streaming";
  }
  if (kind == slang::ast::ExpressionKind::Replication) {
    return "Replication";
  }
  if (kind == slang::ast::ExpressionKind::ConditionalOp) {
    return "ConditionalOp";
  }
  if (kind == slang::ast::ExpressionKind::Inside) {
    return "Inside";
  }
  if (kind == slang::ast::ExpressionKind::NamedValue) {
    return "NamedValue";
  }
  if (kind == slang::ast::ExpressionKind::IntegerLiteral) {
    return "IntegerLiteral";
  }
  if (kind == slang::ast::ExpressionKind::UnbasedUnsizedIntegerLiteral) {
    return "UnbasedUnsizedIntegerLiteral";
  }
  if (kind == slang::ast::ExpressionKind::ValueRange) {
    return "ValueRange";
  }
  if (kind == slang::ast::ExpressionKind::Conversion) {
    return "Conversion";
  }
  if (kind == slang::ast::ExpressionKind::SimpleAssignmentPattern) {
    return "SimpleAssignmentPattern";
  }
  if (kind == slang::ast::ExpressionKind::StructuredAssignmentPattern) {
    return "StructuredAssignmentPattern";
  }
  if (kind == slang::ast::ExpressionKind::ReplicatedAssignmentPattern) {
    return "ReplicatedAssignmentPattern";
  }
  if (kind == slang::ast::ExpressionKind::Call) {
    return "Call";
  }
  std::ostringstream fallback;
  fallback << "kind#" << static_cast<int>(kind);
  return fallback.str();
}

std::string SNLSVConstructorImpl::describeUnaryOperator(slang::ast::UnaryOperator op) const {
  if (op == slang::ast::UnaryOperator::BitwiseNot) {
    return "~";
  }
  if (op == slang::ast::UnaryOperator::LogicalNot) {
    return "!";
  }
  std::ostringstream fallback;
  fallback << "op#" << static_cast<int>(op);
  return fallback.str();
}

std::string SNLSVConstructorImpl::describeRangeSelectionKind(slang::ast::RangeSelectionKind kind) const {
  switch (kind) {
    case slang::ast::RangeSelectionKind::Simple:
      return "Simple";
    case slang::ast::RangeSelectionKind::IndexedUp:
      return "IndexedUp";
    case slang::ast::RangeSelectionKind::IndexedDown:
      return "IndexedDown";
  }
  std::ostringstream fallback; // LCOV_EXCL_LINE: All Slang RangeSelectionKind values are handled above.
  fallback << "kind#" << static_cast<int>(kind); // LCOV_EXCL_LINE
  return fallback.str(); // LCOV_EXCL_LINE
}

std::string SNLSVConstructorImpl::describeExpression(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return "expr=<null>"; // LCOV_EXCL_LINE: stripConversions on a bound expression reference retains a non-null expression.
  }
  std::ostringstream description;
  description << describeExpressionKind(stripped->kind);
  if (stripped->kind == slang::ast::ExpressionKind::Invalid) {
    description << " (Slang rejected the expression; check Slang diagnostics)";
    // InvalidExpression has no source range; its retained child can still
    // identify the expression that failed semantic checking.
    const auto* child = stripped->as<slang::ast::InvalidExpression>().child;
    if (child) {
      const auto range = getSourceRange(*child);
      if (const auto info = getSourceInfo(range)) {
        description << " at " << info->file << ":" << info->line << ":" << info->column;
      }
      if (const auto excerpt = getSourceExcerpt(range)) {
        description << " [" << *excerpt << "]";
      }
    }
  } else if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    description << " op=" << slang::ast::OpInfo::getText(binaryExpr.op);
  } else if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
    description << " op=" << describeUnaryOperator(unaryExpr.op);
  } else if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    const auto* valueExpr = stripConversions(elementExpr.value());
    const auto* selectorExpr = stripConversions(elementExpr.selector());
    if (valueExpr) {
      description << " value=" << describeExpressionKind(valueExpr->kind);
      auto valueBaseName = getExpressionBaseName(*valueExpr);
      if (!valueBaseName.empty()) {
        description << "(" << valueBaseName << ")";
      }
    }
    if (selectorExpr) {
      description << " index=" << describeExpressionKind(selectorExpr->kind);
      int32_t selectedIndex = 0;
      if (getConstantInt32(*selectorExpr, selectedIndex)) {
        description << "(" << selectedIndex << ")";
      }
    }
  } else if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    const auto& memberExpr = stripped->as<slang::ast::MemberAccessExpression>();
    description << " member=" << std::string(memberExpr.member.name);
    const auto* memberBase = stripConversions(memberExpr.value());
    if (memberBase && slang::ast::ValueExpressionBase::isKind(memberBase->kind)) {
      description << " owner="
                  << std::string(
                       memberBase->as<slang::ast::ValueExpressionBase>().symbol.name);
    }
  } else if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
    description << " sel=" << describeRangeSelectionKind(rangeExpr.getSelectionKind());
    const auto* valueExpr = stripConversions(rangeExpr.value());
    const auto* leftExpr = stripConversions(rangeExpr.left());
    const auto* rightExpr = stripConversions(rangeExpr.right());
    if (valueExpr) {
      description << " value=" << describeExpressionKind(valueExpr->kind);
      auto valueBaseName = getExpressionBaseName(*valueExpr);
      if (!valueBaseName.empty()) {
        description << "(" << valueBaseName << ")";
      }
    }
    if (leftExpr) {
      description << " left=" << describeExpressionKind(leftExpr->kind);
      int32_t leftConst = 0;
      if (getConstantInt32(*leftExpr, leftConst)) {
        description << "(" << leftConst << ")";
      }
    }
    if (rightExpr) {
      description << " right=" << describeExpressionKind(rightExpr->kind);
      int32_t rightConst = 0;
      if (getConstantInt32(*rightExpr, rightConst)) {
        description << "(" << rightConst << ")";
      }
    }
  }
  if (auto width = getIntegralExpressionBitWidth(*stripped)) {
    description << " width=" << *width;
  }
  auto baseName = getExpressionBaseName(*stripped);
  if (!baseName.empty()) {
    description << " base=" << baseName;
  }
  return description.str();
}

std::string SNLSVConstructorImpl::describeLHSForDiagnostics(const Expression& expr) const {
  auto baseName = getExpressionBaseName(expr);
  if (!baseName.empty()) {
    return baseName;
  }
  return describeExpression(expr);
}

std::string SNLSVConstructorImpl::joinName(const std::string& prefix, const std::string& base) const {
  if (prefix.empty()) {
    return base; // LCOV_EXCL_LINE: All current callers provide a nonempty naming prefix.
  }
  if (base.empty()) {
    return prefix;
  }
  return prefix + "_" + base;
}

std::string SNLSVConstructorImpl::sanitizeName(const std::string& text) const {
  std::string sanitized;
  sanitized.reserve(text.size());
  bool previousWasSeparator = false;
  for (unsigned char ch : text) {
    if (std::isalnum(ch)) {
      sanitized.push_back(static_cast<char>(ch));
      previousWasSeparator = false;
      continue;
    }
    if (!sanitized.empty() && !previousWasSeparator) {
      sanitized.push_back('_');
      previousWasSeparator = true;
    }
  }
  if (!sanitized.empty() && sanitized.back() == '_') {
    sanitized.pop_back(); // LCOV_EXCL_LINE
  }
  return sanitized.empty() ? std::string("unnamed") : sanitized;
}

bool SNLSVConstructorImpl::isInsideGenerateScope(const Symbol& symbol) const {
  for (const auto* scope = symbol.getParentScope(); scope;
       scope = scope->asSymbol().getParentScope()) {
    const auto kind = scope->asSymbol().kind;
    if (kind == SymbolKind::GenerateBlock || kind == SymbolKind::GenerateBlockArray) {
      return true;
    }
  }
  return false;
}

bool SNLSVConstructorImpl::isInterfaceMember(const Symbol& symbol) const {
  const auto* scope = symbol.getParentScope();
  if (!scope || scope->asSymbol().kind != SymbolKind::InstanceBody) return false;
  const auto* instance = scope->asSymbol().as<InstanceBodySymbol>().parentInstance;
  return instance && instance->isInterface();
}

std::string SNLSVConstructorImpl::getLoweredSymbolName(const Symbol& symbol) const {
  const auto* parentScope = symbol.getParentScope();
  const bool useHierarchicalName =
    isInsideGenerateScope(symbol) ||
    isInterfaceMember(symbol) ||
    (parentScope && parentScope->asSymbol().kind != SymbolKind::InstanceBody);
  if (!useHierarchicalName) {
    return std::string(symbol.name);
  }
  auto hierarchicalPath = symbol.getHierarchicalPath();
  if (hierarchicalPath.empty()) {
    return sanitizeName(std::string(symbol.name)); // LCOV_EXCL_LINE
  }
  auto name = sanitizeName(hierarchicalPath);
  // Slang omits anonymous lexical blocks from hierarchical paths. Their
  // declaration indices distinguish same-spelled locals deterministically;
  // otherwise separate processes can accidentally share physical storage.
  for (auto* scope = parentScope; scope; scope = scope->asSymbol().getParentScope()) {
    const auto& owner = scope->asSymbol();
    if (owner.kind == SymbolKind::StatementBlock && owner.name.empty()) {
      name += "__block_" + std::to_string(static_cast<uint32_t>(owner.getIndex()));
    }
    if (owner.kind == SymbolKind::InstanceBody) break;
  }
  return name;
}

std::string SNLSVConstructorImpl::getInferredMemoryBaseName(const Symbol& symbol) const {
  // Preserve existing memory names outside generate scopes for downstream matching.
  return isInsideGenerateScope(symbol) ? getLoweredSymbolName(symbol) :
    std::string(symbol.name);
}

SNLNet* SNLSVConstructorImpl::getLoweredValueSymbolNet(
  SNLDesign* design,
  const slang::ast::ValueSymbol& symbol) const {
  auto found = loweredValueSymbolNets_.find(&symbol);
  if (found == loweredValueSymbolNets_.end()) {
    return nullptr;
  }
  auto designFound = found->second.find(design);
  if (designFound == found->second.end()) {
    return nullptr;
  }
  return designFound->second;
}

void SNLSVConstructorImpl::setLoweredValueSymbolNet(
  SNLDesign* design,
  const slang::ast::ValueSymbol& symbol,
  SNLNet* net) {
  loweredValueSymbolNets_[&symbol][design] = net;
}

bool SNLSVConstructorImpl::isCompatibleNet(const SNLNet* net, const SNLNet* like) const {
  if (!net || !like) {
    return false;
  }
  if (auto likeBus = dynamic_cast<const SNLBusNet*>(like)) {
    auto bus = dynamic_cast<const SNLBusNet*>(net);
    if (!bus) {
      return false;
    }
    return bus->getMSB() == likeBus->getMSB() && bus->getLSB() == likeBus->getLSB();
  }
  return dynamic_cast<const SNLScalarNet*>(net) != nullptr;
}

SNLNet* SNLSVConstructorImpl::getOrCreateNamedNet(
  SNLDesign* design,
  const std::string& baseName,
  const SNLNet* like,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto name = baseName.empty() ? std::string("tmp") : baseName;
  int suffix = 0;
  while (true) {
    if (auto existing = design->getNet(NLName(name))) {
      if (isCompatibleNet(existing, like)) {
        return existing;
      }
    } else {
      if (auto likeBus = dynamic_cast<const SNLBusNet*>(like)) {
        auto net = SNLBusNet::create(
          design,
          likeBus->getMSB(),
          likeBus->getLSB(),
          NLName(name));
        annotateSourceInfo(net, sourceRange);
        return net;
      }
      auto net = SNLScalarNet::create(design, NLName(name));
      annotateSourceInfo(net, sourceRange);
      return net;
    }
    name = baseName + "_" + std::to_string(suffix++);
  }
}

SNLNet* SNLSVConstructorImpl::createGateOutput(
  SNLDesign* design,
  const NLDB0::GateType& type,
  const std::vector<SNLNet*>& inputs,
  SNLBitNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (inputs.empty()) {
    return nullptr; // LCOV_EXCL_LINE
  }
  if (!outNet) {
    GateOutputCacheKey key {design, type.getString(), inputs};
    if (auto cacheIt = gateOutputCache_.find(key);
        cacheIt != gateOutputCache_.end()) {
      return cacheIt->second;
    }

    SNLNet* gateOutNet = nullptr;
    if (!createGateInstance(design, type, inputs, gateOutNet, sourceRange) ||
        !gateOutNet) {
      return nullptr; // LCOV_EXCL_LINE
    }
    gateOutputCache_.emplace(std::move(key), gateOutNet);
    return gateOutNet;
  }

  SNLNet* gateOutNet = outNet;
  createGateInstance(design, type, inputs, gateOutNet, sourceRange);
  return gateOutNet;
}

SNLNet* SNLSVConstructorImpl::createBinaryGate(
  SNLDesign* design,
  const NLDB0::GateType& type,
  SNLNet* in0,
  SNLNet* in1,
  SNLBitNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  SNLNet* simplified = nullptr;
  const auto name = type.getString();
  const auto isZero = [](SNLNet* net) { return net && net->isConstant0(); };
  const auto isOne = [](SNLNet* net) { return net && net->isConstant1(); };
  if (name == "and") {
    if (isZero(in0) || isZero(in1)) simplified = getConstNet(design, false);
    else if (isOne(in0)) simplified = in1;
    else if (isOne(in1)) simplified = in0;
  } else if (name == "or") {
    if (isOne(in0) || isOne(in1)) simplified = getConstNet(design, true);
    else if (isZero(in0)) simplified = in1;
    else if (isZero(in1)) simplified = in0;
  } else if (name == "xor") {
    if (isZero(in0)) simplified = in1;
    else if (isZero(in1)) simplified = in0;
  }
  if (simplified && simplified->isConstantZ()) {
    simplified = getConstNet(design, slang::logic_t::x);
  }
  if (simplified) {
    if (outNet && outNet != simplified) {
      createAssignInstance(design, simplified, outNet, sourceRange);
      return outNet;
    }
    return simplified;
  }
  return createGateOutput(design, type, std::vector<SNLNet*> { in0, in1 }, outNet, sourceRange);
}

SNLNet* SNLSVConstructorImpl::createUnaryGate(
  SNLDesign* design,
  const NLDB0::GateType& type,
  SNLNet* in0,
  SNLBitNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  return createGateOutput(design, type, std::vector<SNLNet*> { in0 }, outNet, sourceRange);
}

SNLBitNet* SNLSVConstructorImpl::createAndBitGate(
  SNLDesign* design,
  SNLNet* in0,
  SNLNet* in1,
  const std::optional<slang::SourceRange>& sourceRange) {
  return static_cast<SNLBitNet*>(
    createBinaryGate(design, NLDB0::GateType(NLDB0::GateType::And), in0, in1, nullptr, sourceRange));
}

SNLBitNet* SNLSVConstructorImpl::createNotBitGate(
  SNLDesign* design,
  SNLNet* in0,
  const std::optional<slang::SourceRange>& sourceRange) {
  return static_cast<SNLBitNet*>(
    createUnaryGate(design, NLDB0::GateType(NLDB0::GateType::Not), in0, nullptr, sourceRange));
}

void SNLSVConstructorImpl::annotateMuxSelectionSources(SNLBitNet* bit,
    const PendingMuxSelection::Sources& sources) {
  for (const auto& source : sources) {
    annotateSourceInfo(bit, source);
    for (auto* term : bit->getInstTerms())
      if (term->getDirection() == SNLTerm::Direction::Output)
        annotateSourceInfo(term->getInstance(), source);
  }
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::emitPendingMuxSelection(SNLDesign* design,
    SNLBitNet* condition, const std::vector<SNLBitNet*>& no,
    const std::vector<SNLBitNet*>& yes, const PendingMuxSelection::Sources& sources) {
  std::vector<SNLBitNet*> result;
  if (!createMux2Instance(design, condition, no, yes, result, sources.back()))
    throw SNLSVInternalError("Internal error: pending mux width mismatch"); // LCOV_EXCL_LINE: Pending mux branches are built and merged at the tracked value width.
  if (sources.size() > 1) for (size_t i = 0; i < result.size(); ++i)
    if (result[i] != no[i] && result[i] != yes[i])
      annotateMuxSelectionSources(result[i], sources);
  return result;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::materializeMuxSelection(
    SNLDesign* design, PendingMuxSelection& selection) {
  return selection.materialize([&](auto* condition, const auto& no,
      const auto& yes, const auto& sources) {
    return emitPendingMuxSelection(design, condition, no, yes, sources);
  });
}

SNLSVConstructorImpl::PendingMuxSelection SNLSVConstructorImpl::mergeMuxSelection(SNLDesign* design, SNLBitNet* condition,
    PendingMuxSelection no, PendingMuxSelection yes,
    const std::optional<slang::SourceRange>& source) {
  return PendingMuxSelection::merge(condition, std::move(no), std::move(yes), source,
    [&](bool isAnd, auto* a, auto* b, const auto& sources) {
      auto* bit = static_cast<SNLBitNet*>(createBinaryGate(design,
        NLDB0::GateType(isAnd ? NLDB0::GateType::And : NLDB0::GateType::Or),
        a, b, nullptr, sources.back()));
      annotateMuxSelectionSources(bit, sources);
      return bit;
    }, [&](auto* guard, const auto& a, const auto& b, const auto& sources) {
      return emitPendingMuxSelection(design, guard, a, b, sources);
    });
}

void SNLSVConstructorImpl::createMux2Instance(
  SNLDesign* design,
  SNLBitNet* select,
  const PackedNetRef& inA,
  const PackedNetRef& inB,
  SNLNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!select || !inA.net || !inB.net || !outNet) {
    return; // LCOV_EXCL_LINE
  }
  const auto width = static_cast<size_t>(outNet->getWidth());
  if (width != getPackedNetRefWidth(inA) || width != getPackedNetRefWidth(inB)) {
    throw SNLSVInternalError("Internal error: mux width mismatch"); // LCOV_EXCL_LINE
  }

  auto* mux2 = NLDB0::getOrCreateMux2(width);
  auto* inst = SNLInstance::create(design, mux2);
  annotateSourceInfo(inst, sourceRange);
  auto* aTerm = NLDB0::getMux2InputA(mux2);
  auto* bTerm = NLDB0::getMux2InputB(mux2);
  auto* sTerm = NLDB0::getMux2Select(mux2);
  auto* yTerm = NLDB0::getMux2Output(mux2);
  inst->setTermNet(aTerm, inA.net, inA.msb, inA.lsb);
  inst->setTermNet(bTerm, inB.net, inB.msb, inB.lsb);
  inst->setTermNet(sTerm, select);
  inst->setTermNet(yTerm, outNet);
}

void SNLSVConstructorImpl::createMux2Instance(
  SNLDesign* design,
  SNLBitNet* select,
  SNLBitNet* inA,
  SNLBitNet* inB,
  SNLBitNet* outNet,
  const std::optional<slang::SourceRange>& sourceRange) {
  createMux2Instance(
    design,
    select,
    PackedNetRef{inA, 0, 0},
    PackedNetRef{inB, 0, 0},
    outNet,
    sourceRange);
}

bool SNLSVConstructorImpl::createMux2Instance(
  SNLDesign* design,
  SNLBitNet* select,
  const std::vector<SNLBitNet*>& inA,
  const std::vector<SNLBitNet*>& inB,
  std::vector<SNLBitNet*>& outBits,
  const std::optional<slang::SourceRange>& sourceRange,
  SNLNet* explicitOutNet,
  bool preserveIdenticalBits) {
  if (inA.size() != inB.size() || inA.empty()) {
    return false; // LCOV_EXCL_LINE
  }
  if (preserveIdenticalBits && !explicitOutNet) {
    bool hasIdenticalBits = false;
    for (size_t bit = 0; bit < inA.size(); ++bit) {
      if (inA[bit] == inB[bit]) {
        hasIdenticalBits = true;
        break;
      }
    }
    if (hasIdenticalBits) {
      outBits.assign(inA.size(), nullptr);
      size_t bit = 0;
      while (bit < inA.size()) {
        if (inA[bit] == inB[bit]) {
          outBits[bit] = inA[bit];
          ++bit;
          continue;
        }

        const size_t firstChanged = bit;
        while (bit < inA.size() && inA[bit] != inB[bit]) {
          ++bit;
        }

        std::vector<SNLBitNet*> changedA(
          inA.begin() + static_cast<std::ptrdiff_t>(firstChanged), inA.begin() + static_cast<std::ptrdiff_t>(bit));
        std::vector<SNLBitNet*> changedB(
          inB.begin() + static_cast<std::ptrdiff_t>(firstChanged), inB.begin() + static_cast<std::ptrdiff_t>(bit));
        std::vector<SNLBitNet*> changedOut;
        if (!createMux2Instance(
              design,
              select,
              changedA,
              changedB,
              changedOut,
              sourceRange,
              nullptr,
              preserveIdenticalBits)) {
          return false; // LCOV_EXCL_LINE
        }
        if (changedOut.size() != changedA.size()) {
          return false; // LCOV_EXCL_LINE
        }
        std::copy(
          changedOut.begin(),
          changedOut.end(),
          outBits.begin() + static_cast<std::ptrdiff_t>(firstChanged));
      }
      return true;
    }
  }
  BitVectorExpressionCacheKey cacheKey {
    BitVectorExpressionCacheKey::Kind::Mux, design, inA.size(), 0,
    false, inA, {select}};
  cacheKey.dataBits.insert(cacheKey.dataBits.end(), inB.begin(), inB.end());
  if (!explicitOutNet) {
    if (const auto cached = bitVectorExpressionCache_.find(cacheKey);
        cached != bitVectorExpressionCache_.end()) {
      outBits = cached->second;
      return true;
    }
  }
  SNLNet* outNet = explicitOutNet;
  if (outNet) {
    // Width-checked explicit output nets are screened by the callers before
    // they choose this generic mux-builder helper. Keep the mismatch guard
    // only as a defensive backstop for future call paths.
    // LCOV_EXCL_START
    if (static_cast<size_t>(outNet->getWidth()) != inA.size()) {
      return false;
    }
    // LCOV_EXCL_STOP
  } else if (inA.size() == 1) {
    auto* outBit = SNLScalarNet::create(design);
    annotateSourceInfo(outBit, sourceRange);
    outNet = outBit;
  } else {
    auto* outBus = SNLBusNet::create(
      design,
      static_cast<NLID::Bit>(inA.size() - 1),
      0);
    annotateSourceInfo(outBus, sourceRange);
    outNet = outBus;
  }
  // Connect input bits directly, including constants, concatenations, and
  // reordered slices. They do not need an intermediate packed bus.
  auto* inst = SNLRTLPrimitives::createMux(design, select, inA, inB, outNet);
  annotateSourceInfo(inst, sourceRange);
  outBits = collectBits(outNet);
  if (!explicitOutNet) {
    bitVectorExpressionCache_.emplace(std::move(cacheKey), outBits);
  }
  return true;
}

bool SNLSVConstructorImpl::createTableSelectInstance(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& dataBits,
  const std::vector<SNLBitNet*>& selectorBits,
  size_t elementWidth,
  size_t elementCount,
  std::vector<SNLBitNet*>& outBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  if (!design ||
      dataBits.empty() ||
      selectorBits.empty() ||
      elementWidth == 0 ||
      elementCount == 0 ||
      dataBits.size() != elementWidth * elementCount) {
    return false; // LCOV_EXCL_LINE
  }

  BitVectorExpressionCacheKey cacheKey {
    BitVectorExpressionCacheKey::Kind::TableSelect, design, elementWidth, elementCount,
    false, dataBits, selectorBits};
  if (const auto cached = bitVectorExpressionCache_.find(cacheKey);
      cached != bitVectorExpressionCache_.end()) {
    outBits = cached->second;
    return true;
  }

  SNLNet* outNet = nullptr;
  if (elementWidth == 1) {
    outNet = SNLScalarNet::create(design);
  } else {
    outNet = SNLBusNet::create(
      design,
      static_cast<NLID::Bit>(elementWidth - 1),
      0);
  }
  annotateSourceInfo(outNet, sourceRange);

  if (std::all_of(dataBits.begin(), dataBits.end(), [](auto* bit) { return bit && bit->isConstant(); })) {
    auto* inst = SNLRTLPrimitives::createROM(design, dataBits, selectorBits, outNet);
    annotateSourceInfo(inst, sourceRange);
    outBits = collectBits(outNet);
    bitVectorExpressionCache_.emplace(std::move(cacheKey), outBits);
    return outBits.size() == elementWidth;
  }
  auto* model = NLDB0::getOrCreateTableSelect(
    NLDB0::TableSelectSignature {
      elementWidth,
      elementCount,
      selectorBits.size()
    });
  if (!model) {
    return false; // LCOV_EXCL_LINE
  }

  auto* inst = SNLInstance::create(design, model);
  annotateSourceInfo(inst, sourceRange);
  auto addInstParam = [&](const char* name, const std::string& value) {
    auto* parameter = model->getParameter(NLName(name));
    if (!parameter) {
      // LCOV_EXCL_START
      throw SNLSVInternalError(
        "Failed to resolve table-select parameter");
      // LCOV_EXCL_STOP defensive primitive-contract failure
    }
    SNLInstParameter::create(inst, parameter, value);
  };
  addInstParam("WIDTH", std::to_string(elementWidth));
  addInstParam("DEPTH", std::to_string(elementCount));
  addInstParam("ABITS", std::to_string(selectorBits.size()));
  connectInstanceTermBits(inst, NLDB0::getTableSelectData(model), dataBits);
  connectInstanceTermBits(inst, NLDB0::getTableSelectAddress(model), selectorBits);
  inst->setTermNet(NLDB0::getTableSelectOutput(model), outNet);
  outBits = collectBits(outNet);
  bitVectorExpressionCache_.emplace(std::move(cacheKey), outBits);
  return outBits.size() == elementWidth;
}

bool SNLSVConstructorImpl::createFAInstance(
  SNLDesign* design,
  SNLBitNet* inA,
  SNLBitNet* inB,
  SNLBitNet* inCI,
  SNLBitNet* outS,
  SNLBitNet* outCO,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto fa = NLDB0::getFA();
  if (!fa) { return false; }
  if (!outS || !outCO) {
    return false; // LCOV_EXCL_LINE
  }
  auto inst = SNLInstance::create(design, fa);
  annotateSourceInfo(inst, sourceRange);
  if (auto t = NLDB0::getFAInputA())  { if (auto it = inst->getInstTerm(t)) it->setNet(inA); }
  if (auto t = NLDB0::getFAInputB())  { if (auto it = inst->getInstTerm(t)) it->setNet(inB); }
  if (auto t = NLDB0::getFAInputCI()) { if (auto it = inst->getInstTerm(t)) it->setNet(inCI); }
  if (auto t = NLDB0::getFAOutputS())  { if (auto it = inst->getInstTerm(t)) it->setNet(outS); }
  if (auto t = NLDB0::getFAOutputCO()) { if (auto it = inst->getInstTerm(t)) it->setNet(outCO); }
  return true;
}

bool SNLSVConstructorImpl::buildStepByOneBits(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& inBits,
  int8_t stepDelta,
  std::vector<SNLBitNet*>& stepBits,
  const std::optional<slang::SourceRange>& sourceRange,
  const std::vector<SNLBitNet*>* sumOutBits,
  const std::vector<SNLBitNet*>* carryOutBits) {
  if (stepDelta != 1 && stepDelta != -1) {
    return false; // LCOV_EXCL_LINE
  }
  if ((sumOutBits && sumOutBits->size() != inBits.size()) ||
      (carryOutBits && carryOutBits->size() != inBits.size())) {
    throw SNLSVInternalError("Internal error: invalid step-by-one scratch nets"); // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto* addendBit = stepDelta > 0 ? const0 : const1;
  auto* carry = stepDelta > 0 ? const1 : const0;

  stepBits.clear();
  stepBits.reserve(inBits.size());
  for (size_t i = 0; i < inBits.size(); ++i) {
    auto* sumNet = sumOutBits ? (*sumOutBits)[i] : SNLScalarNet::create(design);
    auto* carryNet = carryOutBits ? (*carryOutBits)[i] : SNLScalarNet::create(design);
    if (!sumOutBits) {
      annotateSourceInfo(sumNet, sourceRange);
    }
    if (!carryOutBits) {
      annotateSourceInfo(carryNet, sourceRange);
    }
    if (!createFAInstance(
          design,
          inBits[i],
          addendBit,
          carry,
          sumNet,
          carryNet,
          sourceRange)) {
      return false; // LCOV_EXCL_LINE
    }
    stepBits.push_back(sumNet);
    carry = carryNet;
  }
  return true;
}

std::vector<SNLBitNet*> SNLSVConstructorImpl::buildIncrementer(
  SNLDesign* design,
  const std::vector<SNLBitNet*>& inBits,
  const std::vector<SNLBitNet*>& sumOutBits,
  const std::vector<SNLBitNet*>& carryOutBits,
  const std::optional<slang::SourceRange>& sourceRange) {
  std::vector<SNLBitNet*> sumBits;
  if (!buildStepByOneBits(
        design,
        inBits,
        1,
        sumBits,
        sourceRange,
        &sumOutBits,
        &carryOutBits)) {
    throw SNLSVInternalError("Internal error: failed to build incrementer"); // LCOV_EXCL_LINE
  }
  return sumBits;
}
}  // namespace naja::NL::svconstructor
