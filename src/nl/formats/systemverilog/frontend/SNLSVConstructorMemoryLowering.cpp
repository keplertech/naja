// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

void SNLSVConstructorImpl::prepareInferredMemories(SNLDesign* design) {
  for (auto& memory : inferredMemories_) {
    memory.lowered = false;
  }
  for (auto& memory : inferredMemories_) {
    auto* previousLoweringMemory = activeInferredMemoryLowering_;
    activeInferredMemoryLowering_ = &memory;
    const auto loweringScope = slang::ScopeGuard([&]() {
      activeInferredMemoryLowering_ = previousLoweringMemory;
    });
    std::string failureReason;
    if ((memory.combBlock &&
         lowerInferredMemoryCombinationalBlock(design, memory, failureReason)) ||
        (!memory.combBlock && !memory.directWriteActions.empty() &&
         lowerInferredMemoryDirectSequentialBlock(design, memory, failureReason))) {
      memory.lowered = true;
      continue;
    }

    if (memory.signature.independentWriteClocks) {
      reportUnsupportedError(
        "Memory '" + std::string(memory.stateSymbol->name) +
          "': independent write ports could not be lowered: " + failureReason,
        memory.sourceRange);
      throwIfUnsupportedElements();
    }

    // createNets intentionally deferred these speculative memory symbols.
    // Restore their ordinary nets before generic lowering if preparation
    // unexpectedly rejects the otherwise matched candidate.
    for (const auto* symbol :
         {memory.stateSymbol, memory.shadowSymbol, memory.commitSymbol}) {
      if (!symbol || getLoweredValueSymbolNet(design, *symbol)) {
        continue;
      }
      const auto loweredName = getLoweredSymbolName(*symbol);
      auto* net = getOrCreateNet(design, loweredName, symbol->getType());
      setLoweredValueSymbolNet(design, *symbol, net);
      annotateSourceInfo(net, getSourceRange(*symbol), true);
      bindLiveASTLink(net, *symbol);
    }
    if (!failureReason.empty()) {
      warnedUninferredMemorySymbols_.insert(memory.stateSymbol);
      std::ostringstream reason;
      reason << "Memory '" << std::string(memory.stateSymbol->name)
             << "' could not be lowered as naja_mem: " << failureReason
             << "; using generic lowering";
      reportWarning(
        "uninferred_memory_generic_lowering",
        reason.str(),
        memory.sourceRange);
    }
  }
}

SNLBitNet* SNLSVConstructorImpl::getIndependentMemoryAddressValidBit(
  SNLDesign* design, const Expression& selector, size_t addressWidth) {
  const auto width = getIntegralExpressionBitWidth(selector);
  std::vector<SNLBitNet*> bits;
  if (!width || !resolveExpressionBits(design, selector, *width, bits) || bits.empty())
    return nullptr;
  SNLBitNet* valid = static_cast<SNLBitNet*>(getConstNet(design, true));
  const auto range = getSourceRange(selector);
  for (size_t bit = addressWidth; bit < bits.size(); ++bit)
    valid = combineConditionAnd(design, valid, negateCondition(design, bits[bit], range), range);
  if (selector.type->isSigned())
    valid = combineConditionAnd(design, valid, negateCondition(design, bits.back(), range), range);
  return valid;
}

// An index outside the declared range selects no entry: a write with it
// does nothing, and a read gives 0 for two-state elements and x for others
// (IEEE 1800-2017, 7.4.6 and Table 7-1). The address of an entry is counted
// from the lowest declared index.
bool SNLSVConstructorImpl::resolveInferredMemoryEntry(
  SNLDesign* design,
  const InferredMemory& memory,
  const Expression* selector,
  std::optional<int32_t> constantIndex,
  std::vector<SNLBitNet*>& address,
  SNLBitNet*& valid) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  const auto abits = memory.signature.abits;
  const auto range = memory.stateSymbol->getType().getCanonicalType().getFixedRange();
  const int64_t low = std::min(range.left, range.right);
  const int64_t high = std::max(range.left, range.right);
  const auto constant = [&](int64_t value, size_t width) {
    std::vector<SNLBitNet*> bits;
    for (size_t bit = 0; bit < width; ++bit)
      bits.push_back(
        bit < 64 && ((static_cast<uint64_t>(value) >> bit) & 1ULL) != 0ULL ? const1 : const0);
    return bits;
  };
  valid = const1;
  int32_t index = constantIndex.value_or(0);
  if (constantIndex || (selector && getConstantInt32(*selector, index))) {
    if (index < low || index > high) valid = const0;
    address = constant(valid == const1 ? index - low : 0, abits);
    return true;
  }
  if (!selector) return false; // LCOV_EXCL_LINE
  const auto width = getIntegralExpressionBitWidth(*selector);
  const bool isSigned = selector->type->isSigned();
  // An index that cannot leave a range that starts at 0 is the address.
  if (!width || *width > 62 ||
      (low == 0 && !isSigned && (int64_t(1) << *width) - 1 <= high)) {
    return resolveExpressionBits(design, *selector, abits, address) &&
           address.size() == abits;
  }
  std::vector<SNLBitNet*> bits;
  if (!resolveExpressionBits(design, *selector, *width, bits) || bits.size() != *width)
    return false; // LCOV_EXCL_LINE
  // One bit more than the index and both bounds need, so that all three
  // compare as signed numbers.
  size_t wide = *width + 1;
  while (wide < 63 &&
         ((int64_t(1) << (wide - 1)) <= high || -(int64_t(1) << (wide - 1)) > low))
    ++wide;
  resizeBitsToWidth(bits, wide, isSigned ? bits.back() : const0);
  const auto sourceRange = getSourceRange(*selector);
  auto* below = createLessThanBit(design, bits, constant(low, wide), true, sourceRange);
  auto* above = createLessThanBit(design, constant(high, wide), bits, true, sourceRange);
  if (!below || !above) return false; // LCOV_EXCL_LINE
  valid = combineConditionAnd(
    design,
    negateCondition(design, below, sourceRange),
    negateCondition(design, above, sourceRange),
    sourceRange);
  if (low != 0) {
    std::vector<SNLBitNet*> entry;
    for (size_t bit = 0; bit < wide; ++bit) entry.push_back(SNLScalarNet::create(design));
    if (!createAddSubInstance(design, bits, constant(low, wide), entry, true, sourceRange))
      return false; // LCOV_EXCL_LINE
    bits = std::move(entry);
  }
  address.assign(bits.begin(), bits.begin() + std::min(abits, bits.size()));
  resizeBitsToWidth(address, abits, const0);
  return true;
}

SNLSVConstructorImpl::InferredMemoryReadPort* SNLSVConstructorImpl::getOrCreateInferredMemoryReadPort(
  SNLDesign* design,
  InferredMemory& memory,
  const Expression* selectorExpr,
  const std::optional<slang::SourceRange>& sourceRange,
  std::optional<int32_t> constantIndex) {
  int32_t constantSelectorIndex = constantIndex.value_or(0);
  const bool hasConstantSelector = constantIndex.has_value() ||
    (selectorExpr && getConstantInt32(*selectorExpr, constantSelectorIndex));
  std::vector<SNLBitNet*> selectorBits;
  SNLBitNet* valid = nullptr;
  if (hasConstantSelector) {
    if (auto it = memory.readPortByConstantSelectorIndex.find(constantSelectorIndex);
        it != memory.readPortByConstantSelectorIndex.end()) {
      return &memory.readPorts[it->second];
    }
    resolveInferredMemoryEntry(
      design, memory, nullptr, constantSelectorIndex, selectorBits, valid);
  } else {
    if (!resolveInferredMemoryEntry(
          design, memory, selectorExpr, std::nullopt, selectorBits, valid) ||
        selectorBits.size() != memory.signature.abits) { // LCOV_EXCL_LINE
      return nullptr; // LCOV_EXCL_LINE
    }
    if (auto it = memory.readPortBySelector.find({selectorExpr, selectorBits});
        it != memory.readPortBySelector.end()) {
      return &memory.readPorts[it->second];
    }
  }

  const auto baseName = getInferredMemoryBaseName(*memory.stateSymbol);
  const auto portIndex = memory.readPorts.size();
  auto* addrNet = getOrCreateNamedBusNet(
    design,
    joinName(joinName(baseName, "mem_raddr"), std::to_string(portIndex)),
    memory.signature.abits,
    sourceRange);
  auto* dataNet = getOrCreateNamedBusNet(
    design,
    joinName(joinName(baseName, "mem_rdata"), std::to_string(portIndex)),
    memory.signature.width,
    sourceRange);

  connectBusNetBits(design, addrNet, selectorBits, sourceRange);

  InferredMemoryReadPort port;
  port.selectorExpr = selectorExpr;
  port.selectorConstantIndex =
    hasConstantSelector ? std::optional<int32_t>(constantSelectorIndex) : std::nullopt;
  port.addrNet = addrNet;
  port.dataNet = dataNet;
  port.valid = valid;
  memory.readPorts.push_back(port);
  if (hasConstantSelector) {
    memory.readPortByConstantSelectorIndex[constantSelectorIndex] = portIndex;
  } else {
    memory.readPortBySelector.emplace(std::pair{selectorExpr, selectorBits}, portIndex);
  }
  return &memory.readPorts.back();
}

bool SNLSVConstructorImpl::tryResolveInferredMemoryReadBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false;
  }
  const auto* elementSelectExpr = stripped;
  const auto* trailingRangeSelectExpr = // LCOV_EXCL_LINE
    static_cast<const slang::ast::RangeSelectExpression*>(nullptr); // LCOV_EXCL_LINE
  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    elementSelectExpr = stripped;
  } else if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    trailingRangeSelectExpr = &stripped->as<slang::ast::RangeSelectExpression>();
    elementSelectExpr = stripConversions(trailingRangeSelectExpr->value());
    if (!elementSelectExpr ||
        elementSelectExpr->kind != slang::ast::ExpressionKind::ElementSelect) {
      return false;
    }
  } else {
    return false;
  }

  const auto& elementExpr = elementSelectExpr->as<slang::ast::ElementSelectExpression>();
  const slang::ast::ValueSymbol* stateSymbol = nullptr;
  if (getSelectedValue(elementExpr.value())->kind == slang::ast::ExpressionKind::Conversion ||
      !tryGetValueSymbolReference(elementExpr.value(), stateSymbol)) {
    return false;
  }
  auto found = inferredMemoryByStateSymbol_.find(stateSymbol);
  if (found == inferredMemoryByStateSymbol_.end()) {
    return false;
  }

  auto& memory = inferredMemories_[found->second];
  // A memory may need to read its own current entry while its write ports
  // are still being lowered. Allow that self-read on the active lowering
  // target instead of falling back to the raw state bus.
  if (!memory.lowered && &memory != activeInferredMemoryLowering_) {
    return false;
  }
  // Whole-word reads must match the inferred memory width, but nested
  // range selects like mem[idx][31:0] intentionally request a narrower
  // slice from the read-port data bus.
  if (!trailingRangeSelectExpr && targetWidth != memory.signature.width) {
    return false; // LCOV_EXCL_LINE
  }
  auto* port = getOrCreateInferredMemoryReadPort(
    design,
    memory,
    &elementExpr.selector(),
    getSourceRange(expr));
  if (!port) {
    return false; // LCOV_EXCL_LINE
  }
  auto readBits = collectBits(port->dataNet);
  if (options_.preserveAssertions && port->valid && !port->valid->isConstant1()) {
    // What a read with an index outside the range gives (Table 7-1), for
    // property checking: an equivalence check has no use for an unknown
    // value and reads the word at the address as it is.
    const auto* element =
      memory.stateSymbol->getType().getCanonicalType().getArrayElementType();
    auto* none = static_cast<SNLBitNet*>(getConstNet(
      design, element && element->isFourState() ? slang::logic_t::x : slang::logic_t(0)));
    for (auto*& bit : readBits) {
      auto* gated = SNLScalarNet::create(design);
      createMux2Instance(design, port->valid, none, bit, gated, getSourceRange(expr));
      bit = gated;
    }
  }
  if (memory.signature.independentWriteClocks) {
    auto* valid = getIndependentMemoryAddressValidBit(
      design, elementExpr.selector(), memory.signature.abits);
    if (!valid) return false;
    auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
    auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
    if (valid != const1) {
      for (auto*& bit : readBits) {
        auto* gated = SNLScalarNet::create(design);
        createMux2Instance(design, valid, const0, bit, gated, getSourceRange(expr));
        bit = gated;
      }
    }
  }
  resizeBitsToWidth(
    readBits,
    memory.signature.width,
    static_cast<SNLBitNet*>(getConstNet(design, false)));

  if (!trailingRangeSelectExpr) {
    bits = std::move(readBits);
    resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
  }

  const auto selectFromReadBits =
    [&](const slang::ast::RangeSelectExpression& rangeExpr,
        const std::vector<SNLBitNet*>& valueBits) -> bool {
      bits.clear();
      const auto& elementType = elementExpr.type->getCanonicalType();
      const auto valueRange = elementType.hasFixedRange()
        ? elementType.getFixedRange()
        : slang::ConstantRange(static_cast<int32_t>(memory.signature.width - 1), 0); // LCOV_EXCL_LINE: Slang requires a fixed-range type for a legal range-select.
      switch (rangeExpr.getSelectionKind()) {
        case slang::ast::RangeSelectionKind::Simple: {
          int32_t left = 0;
          int32_t right = 0;
          if (!getConstantInt32(rangeExpr.left(), left) ||
              !getConstantInt32(rangeExpr.right(), right)) {
            return false; // LCOV_EXCL_LINE
          }
          int32_t index = right;
          const int32_t end = left;
          const int32_t step = index <= end ? 1 : -1;
          while (index != end + step) {
            const auto translated = valueRange.translateIndex(index);
            if (translated < 0 || translated >= static_cast<int32_t>(valueBits.size())) {
              bits.clear();
              return false;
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
          int64_t lsbIndex = static_cast<int64_t>(startIndex);
          if (rangeExpr.getSelectionKind() ==
              slang::ast::RangeSelectionKind::IndexedDown) {
            lsbIndex -= static_cast<int64_t>(sliceWidth - 1);
          }
          const bool ascending = valueRange.left < valueRange.right;
          if (ascending) lsbIndex += static_cast<int64_t>(sliceWidth - 1);
          for (int32_t elem = 0; elem < sliceWidth; ++elem) {
            const int64_t elemIndex = lsbIndex +
              (ascending ? -static_cast<int64_t>(elem) : static_cast<int64_t>(elem));
            if (elemIndex < std::numeric_limits<int32_t>::min() ||
                elemIndex > std::numeric_limits<int32_t>::max()) {
              // LCOV_EXCL_START
              bits.clear();
              return false;
              // LCOV_EXCL_STOP
            }
            const auto translated =
              valueRange.translateIndex(static_cast<int32_t>(elemIndex)); // LCOV_EXCL_LINE
            if (translated < 0 || translated >= static_cast<int32_t>(valueBits.size())) { // LCOV_EXCL_LINE
              bits.clear();
              return false;
            }
            bits.push_back(valueBits[static_cast<size_t>(translated)]);
          }
          return !bits.empty();
        }
      }
      return false; // LCOV_EXCL_LINE
    };

  if (!selectFromReadBits(*trailingRangeSelectExpr, readBits)) {
    return false;
  }
  resizeBitsToWidth(bits, targetWidth, static_cast<SNLBitNet*>(getConstNet(design, false)));
  return true;
}

bool SNLSVConstructorImpl::buildInferredMemoryWriteBaseBits(
  SNLDesign* design,
  InferredMemory& memory,
  const InferredMemoryWriteAction& writeAction,
  std::vector<SNLBitNet*>& bits,
  std::vector<SNLBitNet*>* stateBits,
  std::string& failureReason) {
  auto* readPort = getOrCreateInferredMemoryReadPort(
    design,
    memory,
    writeAction.selectorExpr,
    writeAction.sourceRange);
  if (!readPort) {
    // LCOV_EXCL_START
    std::ostringstream reason;
    reason << "unable to resolve inferred memory current entry bits for "
           << std::string(memory.stateSymbol->name);
    failureReason = reason.str();
    return false;
    // LCOV_EXCL_STOP
  }

  auto baseStateBits = collectBits(readPort->dataNet);
  resizeBitsToWidth(
    baseStateBits,
    memory.signature.width,
    static_cast<SNLBitNet*>(getConstNet(design, false)));
  if (stateBits) {
    *stateBits = baseStateBits;
  }
  bits = std::move(baseStateBits);
  auto selectorBits = collectBits(readPort->addrNet);
  resizeBitsToWidth(
    selectorBits,
    memory.signature.abits,
    static_cast<SNLBitNet*>(getConstNet(design, false)));

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  for (const auto& priorPort : memory.writePorts) {
    if (priorPort.dataBits.size() != memory.signature.width) {
      // LCOV_EXCL_START
      failureReason = "internal inferred memory write data width mismatch";
      return false;
      // LCOV_EXCL_STOP
    }
    auto priorSelectorBits = collectBits(priorPort.addrNet);
    resizeBitsToWidth(
      priorSelectorBits,
      memory.signature.abits,
      static_cast<SNLBitNet*>(getConstNet(design, false)));
    auto* sameAddr = buildBitVectorEqualityBit(
      design,
      selectorBits,
      priorSelectorBits,
      writeAction.sourceRange);
    if (!sameAddr) {
      // LCOV_EXCL_START
      failureReason = "failed to compare inferred memory write addresses";
      return false;
      // LCOV_EXCL_STOP
    }
    auto* priorWe = priorPort.guardWeNet ? priorPort.guardWeNet : priorPort.weNet;
    auto* activePrior = combineConditionAnd(
      design,
      priorWe,
      sameAddr,
      writeAction.sourceRange);
    if (!activePrior || activePrior == const0) {
      continue; // LCOV_EXCL_LINE
    }
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      auto* candidateBit = priorPort.dataBits[bit];
      if (activePrior == const1) {
        bits[bit] = candidateBit; // LCOV_EXCL_LINE
        continue; // LCOV_EXCL_LINE
      }
      if (bits[bit] == candidateBit) {
        continue; // LCOV_EXCL_LINE
      }
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, writeAction.sourceRange);
      createMux2Instance(
        design,
        activePrior,
        bits[bit],
        candidateBit,
        outBit,
        writeAction.sourceRange);
      bits[bit] = outBit;
    }
  }
  return true;
}

bool SNLSVConstructorImpl::tryExtractInferredMemoryLocalSlice(
  const Expression& expr,
  const slang::ast::ValueSymbol& rootSymbol,
  int32_t selectorIndex,
  size_t entryWidth,
  size_t& bitOffset,
  size_t& bitWidth,
  std::string& failureReason) const {
  const slang::ast::Expression* selectorExpr = nullptr;
  if (!tryExtractInferredMemoryEntryTarget(
        expr,
        rootSymbol,
        entryWidth,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    return false;
  }
  int32_t constantIndex = 0;
  if (!selectorExpr || !getConstantInt32(*selectorExpr, constantIndex) ||
      constantIndex != selectorIndex) {
    failureReason = "unsupported inferred memory commit selector mismatch";
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::resolveInferredMemoryLocalBits(
  SNLDesign* design,
  const Expression& expr,
  int32_t selectorIndex,
  const InferredMemory& memory,
  const std::vector<SNLBitNet*>& stateBits,
  const std::vector<SNLBitNet*>& shadowBits,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits,
  std::string& failureReason) {
  bits.clear();
  if (!targetWidth) {
    return false; // LCOV_EXCL_LINE
  }

  auto resolveLocalSlice = [&](const slang::ast::ValueSymbol& symbol,
                               const std::vector<SNLBitNet*>& sourceBits) -> bool {
    size_t bitOffset = 0;
    size_t bitWidth = 0;
    std::string localFailureReason;
    if (!tryExtractInferredMemoryLocalSlice(
          expr,
          symbol,
          selectorIndex,
          memory.signature.width,
          bitOffset,
          bitWidth,
          localFailureReason)) {
      return false;
    }
    if (bitOffset + bitWidth > sourceBits.size()) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory local slice out of range";
      return false;
      // LCOV_EXCL_STOP
    }
    bits.assign(
      sourceBits.begin() + static_cast<std::ptrdiff_t>(bitOffset),
      sourceBits.begin() + static_cast<std::ptrdiff_t>(bitOffset + bitWidth));
    resizeBitsToWidth(
      bits,
      targetWidth,
      static_cast<SNLBitNet*>(getConstNet(design, false)));
    return true;
  };

  if (resolveLocalSlice(*memory.shadowSymbol, shadowBits)) {
    return true;
  }
  if (resolveLocalSlice(*memory.stateSymbol, stateBits)) {
    return true;
  }
  if (resolveConstantExpressionBits(design, expr, targetWidth, bits)) {
    return true;
  }

  failureReason = "unsupported inferred memory local expression";
  return false;
}

bool SNLSVConstructorImpl::inferredMemoryLocalSelectorMatches(
  const slang::ast::Expression& selectorExpr,
  const ActiveInferredMemoryLocalContext& context) {
  if (context.selectorExpr && sameLhs(&selectorExpr, context.selectorExpr)) {
    return true;
  }

  int32_t selectorIndex = 0;
  if (!getConstantInt32(selectorExpr, selectorIndex)) {
    return false;
  }
  // LCOV_EXCL_START
  if (context.selectorConstantIndex &&
      selectorIndex == *context.selectorConstantIndex) {
    return true;
  }
  int32_t contextSelectorIndex = 0;
  return context.selectorExpr &&
         getConstantInt32(*context.selectorExpr, contextSelectorIndex) &&
         selectorIndex == contextSelectorIndex;
  // LCOV_EXCL_STOP
}

bool SNLSVConstructorImpl::tryExtractActiveInferredMemoryLocalSlice(
  const Expression& expr,
  const slang::ast::ValueSymbol& rootSymbol,
  const ActiveInferredMemoryLocalContext& context,
  size_t entryWidth,
  size_t& bitOffset,
  size_t& bitWidth) {
  std::string failureReason;
  const slang::ast::Expression* selectorExpr = nullptr;
  if (!tryExtractInferredMemoryEntryTarget(
        expr,
        rootSymbol,
        entryWidth,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    return false;
  }

  return selectorExpr &&
         inferredMemoryLocalSelectorMatches(*selectorExpr, context);
}

bool SNLSVConstructorImpl::tryResolveActiveInferredMemoryLocalBits(
  SNLDesign* design,
  const Expression& expr,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  for (auto it = activeInferredMemoryLocalContexts_.rbegin();
       it != activeInferredMemoryLocalContexts_.rend();
       ++it) {
    const auto& context = *it;
    if (!context.memory || !context.stateBits || !context.shadowBits) {
      continue; // LCOV_EXCL_LINE
    }

    const auto resolveLocalSlice =
      [&](const slang::ast::ValueSymbol* symbol, // LCOV_EXCL_LINE
          const std::vector<SNLBitNet*>* sourceBits) -> bool {
        if (!symbol || !sourceBits) {
          return false;
        }
        size_t bitOffset = 0;
        size_t bitWidth = 0;
        if (!tryExtractActiveInferredMemoryLocalSlice(
              expr,
              *symbol,
              context,
              context.memory->signature.width,
              bitOffset,
              bitWidth)) {
          return false;
        }
        if (bitOffset + bitWidth > sourceBits->size()) {
          return false; // LCOV_EXCL_LINE
        }
        bits.assign(
          sourceBits->begin() + static_cast<std::ptrdiff_t>(bitOffset),
          sourceBits->begin() + static_cast<std::ptrdiff_t>(bitOffset + bitWidth)); // LCOV_EXCL_LINE
        resizeBitsToWidth(
          bits,
          targetWidth,
          static_cast<SNLBitNet*>(getConstNet(design, false)));
        return true;
      };

    if (resolveLocalSlice(context.memory->shadowSymbol, context.shadowBits) ||
        resolveLocalSlice(context.memory->stateSymbol, context.stateBits)) {
      return true;
    }
  }
  return false;
}

bool SNLSVConstructorImpl::expressionReferencesInferredMemoryLocal(
  const Expression& expr,
  const InferredMemory& memory) const {
  InferredMemoryLocalReferenceVisitor visitor{memory};
  visitor.visit(expr);
  return visitor.found;
}

SNLBitNet* SNLSVConstructorImpl::buildInferredMemoryLocalConditionBit(
  SNLDesign* design,
  const Expression& expr,
  int32_t selectorIndex,
  const InferredMemory& memory,
  const std::vector<SNLBitNet*>& stateBits,
  const std::vector<SNLBitNet*>& shadowBits,
  const std::optional<slang::SourceRange>& sourceRange,
  std::string& failureReason) {
  bool constantValue = false;
  if (tryEvaluateConstantConditionBit(expr, constantValue)) {
    return static_cast<SNLBitNet*>(getConstNet(design, constantValue));
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    // LCOV_EXCL_START
    failureReason = "unsupported inferred memory null local condition";
    return nullptr;
    // LCOV_EXCL_STOP
  }

  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
    if (unaryExpr.op == slang::ast::UnaryOperator::LogicalNot ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot) {
      auto* operandBit = buildInferredMemoryLocalConditionBit(
        design,
        unaryExpr.operand(),
        selectorIndex,
        memory,
        stateBits,
        shadowBits,
        sourceRange,
        failureReason);
      return operandBit ? negateCondition(design, operandBit, sourceRange) : nullptr;
    }
  }

  if (stripped->kind == slang::ast::ExpressionKind::BinaryOp) {
    const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
    if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd ||
        binaryExpr.op == slang::ast::BinaryOperator::LogicalOr) {
      auto* lhsBit = buildInferredMemoryLocalConditionBit(
        design,
        binaryExpr.left(),
        selectorIndex,
        memory,
        stateBits,
        shadowBits,
        sourceRange,
        failureReason);
      if (!lhsBit) {
        return nullptr;
      }
      auto* rhsBit = buildInferredMemoryLocalConditionBit(
        design,
        binaryExpr.right(),
        selectorIndex,
        memory,
        stateBits,
        shadowBits,
        sourceRange,
        failureReason);
      if (!rhsBit) {
        return nullptr;
      }
      return binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd
        ? combineConditionAnd(design, lhsBit, rhsBit, sourceRange)
        : combineConditionOr(design, lhsBit, rhsBit, sourceRange);
    }

    if (isEqualityBinaryOp(binaryExpr.op) || isInequalityBinaryOp(binaryExpr.op)) {
      auto leftWidth = getIntegralExpressionBitWidth(binaryExpr.left());
      auto rightWidth = getIntegralExpressionBitWidth(binaryExpr.right());
      if (!leftWidth || !rightWidth) {
        // LCOV_EXCL_START
        failureReason = "unsupported inferred memory local equality width";
        return nullptr;
        // LCOV_EXCL_STOP
      }
      const auto compareWidth = std::max(*leftWidth, *rightWidth);
      std::vector<SNLBitNet*> leftBits;
      std::vector<SNLBitNet*> rightBits;
      if (!resolveInferredMemoryLocalBits(
            design,
            binaryExpr.left(),
            selectorIndex,
            memory,
            stateBits,
            shadowBits,
            compareWidth,
            leftBits,
            failureReason)) {
        return nullptr;
      }
      const bool wildcardRhs =
        binaryExpr.op == slang::ast::BinaryOperator::WildcardEquality ||
        binaryExpr.op == slang::ast::BinaryOperator::WildcardInequality;
      std::vector<slang::logic_t> patternBits;
      const bool signExtend =
        binaryExpr.left().type->getCanonicalType().isSigned() &&
        binaryExpr.right().type->getCanonicalType().isSigned();
      if (wildcardRhs && resolveWildcardCaseItemPattern(
            binaryExpr.right(), compareWidth, signExtend, patternBits)) {
        for (const auto bit : patternBits) {
          rightBits.push_back(getConstNet(design, bit));
        }
      } else if (!resolveInferredMemoryLocalBits(
            design,
            binaryExpr.right(),
            selectorIndex,
            memory, // LCOV_EXCL_LINE
            stateBits,
            shadowBits,
            compareWidth,
            rightBits,
            failureReason)) {
        return nullptr;
      }

      std::vector<SNLNet*> xnorBits;
      xnorBits.reserve(compareWidth);
      for (size_t bitIndex = 0; bitIndex < compareWidth; ++bitIndex) {
        if (wildcardRhs &&
            (rightBits[bitIndex]->isConstantX() || rightBits[bitIndex]->isConstantZ())) {
          continue;
        }
        auto* xnorBit = SNLScalarNet::create(design);
        annotateSourceInfo(xnorBit, sourceRange);
        auto* xnorOut = createBinaryGate(
          design,
          NLDB0::GateType(NLDB0::GateType::Xnor),
          leftBits[bitIndex],
          rightBits[bitIndex],
          xnorBit,
          sourceRange);
        if (!xnorOut) {
          // LCOV_EXCL_START
          failureReason = "failed to build inferred memory local equality compare";
          return nullptr;
          // LCOV_EXCL_STOP
        }
        xnorBits.push_back(xnorOut);
      }

      SNLBitNet* eqBit = nullptr;
      if (xnorBits.empty()) {
        eqBit = static_cast<SNLBitNet*>(getConstNet(design, true));
      } else if (xnorBits.size() == 1) {
        eqBit = getSingleBitNet(xnorBits.front());
      } else {
        auto* eqNet = SNLScalarNet::create(design);
        annotateSourceInfo(eqNet, sourceRange);
        SNLNet* andOut = eqNet;
        if (!createGateInstance(
              design,
              NLDB0::GateType(NLDB0::GateType::And),
              xnorBits,
              andOut,
              sourceRange) ||
            !andOut) {
          // LCOV_EXCL_START
          failureReason = "failed to reduce inferred memory local equality compare";
          return nullptr;
          // LCOV_EXCL_STOP
        }
        eqBit = getSingleBitNet(andOut);
      }
      if (!eqBit) {
        // LCOV_EXCL_START
        failureReason = "failed to finalize inferred memory local equality compare";
        return nullptr;
        // LCOV_EXCL_STOP
      }
      return isInequalityBinaryOp(binaryExpr.op)
        ? negateCondition(design, eqBit, sourceRange)
        : eqBit;
    }
  }

  std::vector<SNLBitNet*> bits;
  if (!resolveInferredMemoryLocalBits(
        design,
        *stripped,
        selectorIndex,
        memory,
        stateBits,
        shadowBits,
        1,
        bits,
        failureReason) ||
      bits.empty()) {
    if (failureReason.empty()) {
      failureReason = "unsupported inferred memory local condition expression"; // LCOV_EXCL_LINE
    }
    return nullptr;
  }
  return bits.front();
}

bool SNLSVConstructorImpl::applyInferredMemoryCommitActionsForIndex(
  SNLDesign* design,
  const InferredMemory& memory,
  int32_t selectorIndex,
  const std::vector<InferredMemoryCommitAction>& actions,
  const std::vector<SNLBitNet*>& stateBits,
  const std::vector<SNLBitNet*>& shadowBits,
  std::vector<SNLBitNet*>& bits,
  std::string& failureReason) {
  bits = shadowBits;
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));

  for (const auto& action : actions) {
    if (action.selectorSymbol) {
      activeForLoopConstants_.emplace_back(action.selectorSymbol, selectorIndex);
    }
    if (!action.selectorName.empty()) {
      activeForLoopNameConstants_.emplace_back(action.selectorName, selectorIndex);
    }
    auto popSelectorContext = [&]() {
      if (action.selectorSymbol && !activeForLoopConstants_.empty()) {
        activeForLoopConstants_.pop_back();
      }
      if (!action.selectorName.empty() && !activeForLoopNameConstants_.empty()) {
        activeForLoopNameConstants_.pop_back();
      }
    };
    if (action.bitOffset + action.bitWidth > bits.size()) {
      // LCOV_EXCL_START
      failureReason = "invalid inferred memory commit target width";
      popSelectorContext();
      return false;
      // LCOV_EXCL_STOP
    }

    std::vector<SNLBitNet*> assignedBits;
    if (!resolveInferredMemoryLocalBits(
          design,
          *action.rhsExpr,
          selectorIndex,
          memory,
          stateBits,
          shadowBits,
          action.bitWidth,
          assignedBits,
          failureReason) ||
        assignedBits.size() != action.bitWidth) {
      // LCOV_EXCL_START
      if (failureReason.empty()) {
        failureReason = "unable to resolve inferred memory commit RHS bits";
      }
      // LCOV_EXCL_STOP
      popSelectorContext();
      return false;
    }

    SNLBitNet* guardBit = const1;
    for (const auto& guard : action.guards) {
      auto* conditionBit = buildInferredMemoryLocalConditionBit(
        design,
        *guard.expr,
        selectorIndex,
        memory,
        stateBits,
        shadowBits,
        guard.sourceRange,
        failureReason);
      if (!conditionBit) {
        popSelectorContext();
        return false;
      }
      if (!guard.polarity) {
        conditionBit = negateCondition(design, conditionBit, guard.sourceRange);
      }
      guardBit = combineConditionAnd(design, guardBit, conditionBit, guard.sourceRange);
      if (!guardBit) {
        // LCOV_EXCL_START
        failureReason = "failed to build inferred memory commit guard";
        popSelectorContext();
        return false;
        // LCOV_EXCL_STOP
      }
      if (guardBit == const0) {
        break;
      }
    }
    if (guardBit == const0) {
      popSelectorContext();
      continue;
    }

    for (size_t bit = 0; bit < action.bitWidth; ++bit) {
      const size_t targetBit = action.bitOffset + bit;
      if (guardBit == const1) {
        bits[targetBit] = assignedBits[bit];
        continue;
      }
      if (bits[targetBit] == assignedBits[bit]) {
        continue;
      }
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, action.sourceRange);
      createMux2Instance(
        design,
        guardBit,
        bits[targetBit],
        assignedBits[bit],
        outBit,
        action.sourceRange);
      bits[targetBit] = outBit;
    }

    popSelectorContext();
  }
  return true;
}

bool SNLSVConstructorImpl::applyInferredMemoryCommitPrograms(
  SNLDesign* design,
  const InferredMemory& memory,
  const std::vector<SNLBitNet*>& selectorBits,
  const std::vector<SNLBitNet*>& stateBits,
  const std::vector<SNLBitNet*>& shadowBits,
  const std::optional<slang::SourceRange>& sourceRange,
  std::vector<SNLBitNet*>& bits,
  std::string& failureReason) {
  bits = shadowBits;
  if (memory.commitActionsByIndex.empty()) {
    return true; // LCOV_EXCL_LINE
  }

  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  for (const auto& [index, actions] : memory.commitActionsByIndex) {
    std::vector<SNLBitNet*> candidateBits;
    if (!applyInferredMemoryCommitActionsForIndex(
          design,
          memory,
          index,
          actions,
          stateBits,
          shadowBits,
          candidateBits,
          failureReason)) {
      return false;
    }

    auto* selectBit = buildSelectorEqualsIndexBit(design, selectorBits, index, sourceRange);
    if (!selectBit) {
      // LCOV_EXCL_START
      failureReason = "failed to build inferred memory commit selector";
      return false;
      // LCOV_EXCL_STOP
    }
    if (selectBit == const0) {
      continue;
    }
    if (selectBit == const1) {
      bits = std::move(candidateBits);
      return true;
    }

    for (size_t bit = 0; bit < bits.size(); ++bit) {
      if (bits[bit] == candidateBits[bit]) {
        continue;
      }
      auto* outBit = SNLScalarNet::create(design);
      annotateSourceInfo(outBit, sourceRange);
      createMux2Instance(
        design,
        selectBit,
        bits[bit],
        candidateBits[bit],
        outBit,
        sourceRange);
      bits[bit] = outBit;
    }
  }

  return true;
}

bool SNLSVConstructorImpl::buildInferredMemoryWriteDataBits(
  SNLDesign* design,
  InferredMemory& memory,
  const InferredMemoryWriteAction& writeAction,
  std::vector<SNLBitNet*>& dataBits,
  std::vector<SNLBitNet*>* stateBits,
  std::string& failureReason) {
  if (writeAction.bitWidth == 0 ||
      writeAction.bitOffset + writeAction.bitWidth > memory.signature.width) {
    // LCOV_EXCL_START
    failureReason = "invalid inferred memory write target width";
    return false;
    // LCOV_EXCL_STOP
  }

  int32_t selectorConstantIndex = 0;
  const bool hasConstantSelector =
    writeAction.selectorExpr &&
    getConstantInt32(*writeAction.selectorExpr, selectorConstantIndex);
  const auto selectorConstantIndexOpt =
    hasConstantSelector
      ? std::optional<int32_t>(selectorConstantIndex)
      : std::nullopt;
  std::vector<SNLBitNet*> baseStateBits;
  std::vector<SNLBitNet*> shadowBits;

  if (writeAction.bitOffset == 0 &&
      writeAction.bitWidth == memory.signature.width &&
      writeAction.stepDelta == 0 &&
      !writeAction.compoundOp) {
    const bool needsStateBits = stateBits != nullptr;
    const bool rhsNeedsLocalContext =
      expressionReferencesInferredMemoryLocal(*writeAction.rhsExpr, memory);
    if (!needsStateBits &&
        !rhsNeedsLocalContext &&
        resolveExpressionBits(
          design,
          *writeAction.rhsExpr,
          memory.signature.width,
          dataBits) &&
        dataBits.size() == memory.signature.width) {
      return true;
    }
    if (!buildInferredMemoryWriteBaseBits(
          design,
          memory,
          writeAction,
          shadowBits,
          &baseStateBits,
          failureReason)) {
      return false; // LCOV_EXCL_LINE
    }
    if (stateBits) {
      *stateBits = baseStateBits;
    }
    // LCOV_EXCL_START
    activeInferredMemoryLocalContexts_.push_back({
      &memory,
      writeAction.selectorExpr,
      selectorConstantIndexOpt,
      &baseStateBits,
      &shadowBits});
    const auto localContextGuard = slang::ScopeGuard([&]() {
      activeInferredMemoryLocalContexts_.pop_back();
    });
    // LCOV_EXCL_STOP
    const bool resolved =
      resolveExpressionBits(
        design,
        *writeAction.rhsExpr,
        memory.signature.width,
        dataBits) &&
      dataBits.size() == memory.signature.width;
    if (!resolved) {
      std::ostringstream reason;
      reason << "unable to resolve inferred memory write data bits for "
             << std::string(memory.stateSymbol->name);
      failureReason = reason.str();
      return false;
    }
    return true;
  }

  if (!buildInferredMemoryWriteBaseBits(
        design,
        memory,
        writeAction,
        dataBits,
        &baseStateBits,
        failureReason)) {
    return false; // LCOV_EXCL_LINE
  }
  if (stateBits) {
    *stateBits = baseStateBits;
  }
  shadowBits = dataBits;
  // LCOV_EXCL_START
  std::vector<SNLBitNet*> currentBits(
    dataBits.begin() + static_cast<std::ptrdiff_t>(writeAction.bitOffset),
    dataBits.begin() + static_cast<std::ptrdiff_t>(writeAction.bitOffset + writeAction.bitWidth));
  // LCOV_EXCL_STOP
  AssignAction action;
  action.lhs = writeAction.lhsExpr;
  action.rhs = writeAction.rhsExpr;
  action.stepDelta = writeAction.stepDelta;
  action.compoundOp = writeAction.compoundOp;

  std::vector<SNLBitNet*> assignedBits;
  // LCOV_EXCL_START
  activeInferredMemoryLocalContexts_.push_back({
    &memory,
    writeAction.selectorExpr,
    selectorConstantIndexOpt,
    &baseStateBits,
    &shadowBits});
  // LCOV_EXCL_STOP
  const auto localContextGuard = slang::ScopeGuard([&]() {
    activeInferredMemoryLocalContexts_.pop_back();
  });
  const bool builtAssignedBits = buildCombinationalAssignBits(
    design,
    action,
    writeAction.bitWidth,
    assignedBits,
    &currentBits,
    failureReason);
  if (!builtAssignedBits ||
      assignedBits.size() != writeAction.bitWidth) {
    // LCOV_EXCL_START
    if (failureReason.empty()) {
      failureReason = "unable to resolve inferred memory partial write bits";
    }
    // LCOV_EXCL_STOP
    return false;
  }

  for (size_t bit = 0; bit < writeAction.bitWidth; ++bit) {
    dataBits[writeAction.bitOffset + bit] = assignedBits[bit];
  }
  return true;
}

bool SNLSVConstructorImpl::lowerInferredMemoryCombinationalBlock(
  SNLDesign* design,
  InferredMemory& memory,
  const std::vector<InferredMemoryWriteAction>& writeActions,
  std::string& failureReason) {
  memory.writePorts.clear();
  const auto baseName = getInferredMemoryBaseName(*memory.stateSymbol);
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  for (const auto& writeAction : writeActions) {
    const bool wrotePort = withActiveForLoopConstants(
      writeAction.loopConstantBindings,
      [&]() {
        SNLBitNet* effectiveWe = const1;
        for (const auto& guard : writeAction.guards) {
          SNLBitNet* guardBit = nullptr;
          if (guard.kind == InferredMemoryGuard::Kind::Condition) {
            std::string conditionFailureReason;
            guardBit = resolveCombinationalConditionNet(
              design,
              *guard.expr,
              &conditionFailureReason);
            if (!guardBit) {
              failureReason = conditionFailureReason.empty()
                ? "unable to resolve inferred memory condition guard" // LCOV_EXCL_LINE
                : conditionFailureReason;
              return false;
            }
          } else if (guard.kind == InferredMemoryGuard::Kind::CaseItemMatch) {
            std::string caseFailureReason;
            guardBit = buildCaseItemMatchBit(
              design,
              *guard.caseExpr,
              *guard.caseStmt,
              *guard.caseItem,
              caseFailureReason);
            if (!guardBit) {
              // LCOV_EXCL_START
              failureReason = caseFailureReason.empty()
                ? "unable to resolve inferred memory case-item guard"
                : caseFailureReason;
              // LCOV_EXCL_STOP
              return false;
            }
          } else {
            if (!guard.expr || !guard.selectorIndex) {
              // Expansion always creates selector guards with both fields.
              // LCOV_EXCL_START
              failureReason = "invalid inferred memory selector guard";
              return false;
              // LCOV_EXCL_STOP
            }
            auto selectorWidth = getIntegralExpressionBitWidth(*guard.expr);
            std::vector<SNLBitNet*> selectorBits;
            if (!selectorWidth ||
                !resolveExpressionBits(
                  design,
                  *guard.expr,
                  *selectorWidth,
                  selectorBits) ||
                selectorBits.size() != *selectorWidth) {
              failureReason = "unable to resolve inferred memory selector guard";
              return false;
            }
            guardBit = buildSelectorEqualsIndexBit(
              design,
              selectorBits,
              *guard.selectorIndex,
              guard.sourceRange);
            if (!guardBit) {
              // Selector bits and widths were validated above; only an
              // internal primitive construction failure can reach this.
              // LCOV_EXCL_START
              failureReason = "failed to build inferred memory selector guard";
              return false;
              // LCOV_EXCL_STOP
            }
          }
          if (!guard.polarity) {
            guardBit = negateCondition(design, guardBit, guard.sourceRange);
          }
          effectiveWe = combineConditionAnd(design, effectiveWe, guardBit, guard.sourceRange);
          if (!effectiveWe) {
            // LCOV_EXCL_START
            // Guard bits have already been validated as single-bit nets above, so
            // the combineConditionAnd failure path is a defensive fallback that
            // current parser-backed inferred-memory flows do not reach.
            failureReason = "failed to build inferred memory write enable";
            return false;
            // LCOV_EXCL_STOP
          }
          if (effectiveWe == const0) {
            break;
          }
        }
        if (memory.signature.independentWriteClocks) {
          auto* valid = getIndependentMemoryAddressValidBit(
            design, *writeAction.selectorExpr, memory.signature.abits);
          if (!valid) {
            failureReason = "unable to resolve full independent memory write address";
            return false;
          }
          effectiveWe = combineConditionAnd(design, effectiveWe, valid, writeAction.sourceRange);
        }
        std::vector<SNLBitNet*> selectorBits;
        SNLBitNet* inRange = nullptr;
        if (!resolveInferredMemoryEntry(
              design, memory, writeAction.selectorExpr, std::nullopt, selectorBits,
              inRange) ||
            selectorBits.size() != memory.signature.abits) {
          std::ostringstream reason;
          reason << "unable to resolve inferred memory write address bits for "
                 << std::string(memory.stateSymbol->name);
          failureReason = reason.str();
          return false;
        }
        effectiveWe = combineConditionAnd(design, effectiveWe, inRange, writeAction.sourceRange);
        if (effectiveWe == const0) {
          return true;
        }

        InferredMemoryWritePort writePort;
        writePort.writerBlock = writeAction.writerBlock;
        writePort.bitOffset = writeAction.bitOffset;
        writePort.bitWidth = writeAction.bitWidth;
        if (memory.signature.independentWriteClocks) {
          writePort.clockNet = getSingleBitNet(
            resolveExpressionNet(design, *writeAction.clockExpr));
          if (!writePort.clockNet) {
            failureReason = "unable to resolve independent memory write clock";
            return false;
          }
          if (writeAction.negativeClock) {
            writePort.clockNet = createNotBitGate(
              design, writePort.clockNet, writeAction.sourceRange);
          }
        }
        writePort.selectorExpr = writeAction.selectorExpr;
        writePort.rhsExpr = writeAction.rhsExpr;
        writePort.sourceRange = writeAction.sourceRange;
        const auto portIndex = memory.writePorts.size();
        writePort.addrNet = getOrCreateNamedBusNet(
          design,
          joinName(joinName(baseName, "mem_waddr"), std::to_string(portIndex)),
          memory.signature.abits,
          writePort.sourceRange);
        writePort.dataNet = getOrCreateNamedBusNet(
          design,
          joinName(joinName(baseName, "mem_wdata"), std::to_string(portIndex)),
          memory.signature.width,
          writePort.sourceRange);
        writePort.guardWeNet = getOrCreateNamedScalarNet(
          design,
          joinName(joinName(baseName, "mem_guard_we"), std::to_string(portIndex)),
          writePort.sourceRange);
        writePort.weNet = getOrCreateNamedScalarNet(
          design,
          joinName(joinName(baseName, "mem_we"), std::to_string(portIndex)),
          writePort.sourceRange);

        connectBusNetBits(design, writePort.addrNet, selectorBits, writePort.sourceRange);

        const bool needsCommitProgram =
          memory.commitBlock && !memory.commitActionsByIndex.empty();
        std::vector<SNLBitNet*> stateBits;
        if (memory.signature.independentWriteClocks) {
          // A partial port writes only its mask. Do not read/modify/write
          // the remaining bits: another clock may update them concurrently.
          std::vector<SNLBitNet*> assignedBits;
          if (!resolveExpressionBits(design, *writeAction.rhsExpr,
                writeAction.bitWidth, assignedBits) ||
              assignedBits.size() != writeAction.bitWidth) {
            failureReason = "unable to resolve independent memory write data";
            return false;
          }
          writePort.dataBits.assign(memory.signature.width, const0);
          for (size_t bit = 0; bit < writeAction.bitWidth; ++bit)
            writePort.dataBits[writeAction.bitOffset + bit] = assignedBits[bit];
        } else if (!buildInferredMemoryWriteDataBits(
              design,
              memory,
              writeAction,
              writePort.dataBits,
              needsCommitProgram ? &stateBits : nullptr,
              failureReason)) {
          return false;
        }
        if (needsCommitProgram) {
          std::vector<SNLBitNet*> committedBits;
          if (!applyInferredMemoryCommitPrograms(
                design,
                memory,
                selectorBits,
                stateBits,
                writePort.dataBits,
                writePort.sourceRange,
                committedBits,
                failureReason)) {
            return false;
          }
          writePort.dataBits = std::move(committedBits);
        }
        connectBusNetBits(design, writePort.dataNet, writePort.dataBits, writePort.sourceRange);
        createAssignInstance(design, effectiveWe, writePort.guardWeNet, writePort.sourceRange);
        memory.writePorts.push_back(writePort);
        return true;
      });
    if (!wrotePort) {
      return false;
    }
  }
  if (memory.writePorts.empty()) {
    failureReason = "inferred memory did not produce indexed writes";
    return false;
  }

  if (memory.signature.independentWriteClocks) {
    for (size_t i = 0; i < memory.writePorts.size(); ++i) {
      auto& port = memory.writePorts[i];
      port.maskBits.assign(memory.signature.width, const0);
      for (size_t bit = port.bitOffset; bit < port.bitOffset + port.bitWidth; ++bit) {
        SNLBitNet* mask = const1;
        for (size_t later = i + 1; later < memory.writePorts.size(); ++later) {
          const auto& next = memory.writePorts[later];
          if (next.writerBlock != port.writerBlock || bit < next.bitOffset ||
              bit >= next.bitOffset + next.bitWidth) continue;
          auto* sameAddress = buildBitVectorEqualityBit(
            design, collectBits(port.addrNet), collectBits(next.addrNet), port.sourceRange);
          auto* overrides = createAndBitGate(
            design, sameAddress, next.guardWeNet, port.sourceRange);
          mask = createAndBitGate(design, mask,
            createNotBitGate(design, overrides, port.sourceRange), port.sourceRange);
        }
        port.maskBits[bit] = mask;
      }
      createAssignInstance(design, port.guardWeNet, port.weNet);
    }
    return true;
  }

  for (size_t i = 0; i < memory.writePorts.size(); ++i) {
    auto* effectiveWe = static_cast<SNLBitNet*>(memory.writePorts[i].guardWeNet);
    auto currentSelectorBits = collectBits(memory.writePorts[i].addrNet);
    resizeBitsToWidth(
      currentSelectorBits,
      memory.signature.abits,
      static_cast<SNLBitNet*>(getConstNet(design, false)));
    for (size_t later = i + 1; later < memory.writePorts.size(); ++later) {
      auto laterSelectorBits = collectBits(memory.writePorts[later].addrNet);
      resizeBitsToWidth(
        laterSelectorBits,
        memory.signature.abits,
        static_cast<SNLBitNet*>(getConstNet(design, false)));
      auto* sameAddr = buildBitVectorEqualityBit(
        design,
        currentSelectorBits,
        laterSelectorBits,
        memory.writePorts[i].sourceRange);
      if (!sameAddr) {
        // LCOV_EXCL_START
        // The write-address selectors were already resolved to concrete bit
        // vectors earlier in this lowering path, so a later equality-build
        // failure here is only a defensive fallback.
        failureReason = "failed to compare inferred memory write addresses";
        return false;
        // LCOV_EXCL_STOP
      }
      auto* collision = createAndBitGate(
        design, sameAddr, memory.writePorts[later].guardWeNet, memory.writePorts[i].sourceRange);
      auto* noCollision = createNotBitGate(design, collision, memory.writePorts[i].sourceRange);
      effectiveWe =
        createAndBitGate(design, effectiveWe, noCollision, memory.writePorts[i].sourceRange);
    }
    createAssignInstance(design, effectiveWe, memory.writePorts[i].weNet);
  }
  return true;
}

bool SNLSVConstructorImpl::lowerInferredMemoryCombinationalBlock(
  SNLDesign* design,
  InferredMemory& memory,
  std::string& failureReason) {
  if (!memory.clockExpr) {
    // LCOV_EXCL_START
    failureReason = "inferred memory is missing a clock expression";
    return false;
    // LCOV_EXCL_STOP
  }
  if (!getSingleBitNet(resolveExpressionNet(design, *memory.clockExpr))) {
    failureReason = "unable to resolve inferred memory clock net";
    return false;
  }

  std::vector<InferredMemoryGuard> guards;
  std::vector<InferredMemoryWriteAction> writeActions;
  bool sawBaseCopy = false;
  if (!analyzeInferredMemoryCombinationalStatement(
        getBlockBody(*memory.combBlock),
        memory,
        true,
        guards,
        sawBaseCopy,
        writeActions,
        failureReason)) {
    return false;
  }
  if (!sawBaseCopy) {
    // LCOV_EXCL_START
    failureReason = "inferred memory combinational block is missing top-level shadow copy";
    return false;
    // LCOV_EXCL_STOP
  }
  if (!memory.shadowCommitGuards.empty()) {
    for (auto& writeAction : writeActions) {
      writeAction.guards.insert(
        writeAction.guards.begin(),
        memory.shadowCommitGuards.begin(),
        memory.shadowCommitGuards.end());
    }
  }
  writeActions.insert(
    writeActions.end(),
    memory.sequentialOverrideActions.begin(),
    memory.sequentialOverrideActions.end());
  return lowerInferredMemoryCombinationalBlock(design, memory, writeActions, failureReason);
}

bool SNLSVConstructorImpl::lowerInferredMemoryDirectSequentialBlock(
  SNLDesign* design,
  InferredMemory& memory,
  std::string& failureReason) {
  if (!memory.clockExpr) {
    // LCOV_EXCL_START
    // Direct inferred-memory blocks are matched only after a valid timed
    // event control has been captured, so these guards are retained as
    // defensive consistency checks.
    failureReason = "inferred memory is missing a clock expression";
    return false;
    // LCOV_EXCL_STOP
  }
  if (!getSingleBitNet(resolveExpressionNet(design, *memory.clockExpr))) {
    // LCOV_EXCL_START
    failureReason = "unable to resolve inferred memory clock net";
    return false;
    // LCOV_EXCL_STOP
  }
  if (memory.directWriteActions.empty()) {
    // LCOV_EXCL_START
    failureReason = "direct inferred memory is missing indexed writes";
    return false;
    // LCOV_EXCL_STOP
  }
  return lowerInferredMemoryCombinationalBlock(
    design,
    memory,
    memory.directWriteActions,
    failureReason);
}

void SNLSVConstructorImpl::finalizeInferredMemories(SNLDesign* design) {
  for (auto& memory : inferredMemories_) {
    if (!memory.stateSymbol || !memory.lowered) {
      continue; // LCOV_EXCL_LINE
    }

    // Whole-array consumers (including output ports) use the flattened
    // variable net rather than element-select expression lowering. Only
    // materialized variables need these taps; ordinary RAMs stay compact.
    auto* stateNet = getLoweredValueSymbolNet(design, *memory.stateSymbol);
    if (!stateNet) {
      stateNet = design->getNet(NLName(getLoweredSymbolName(*memory.stateSymbol)));
    }
    if (stateNet) {
      const auto stateBits = collectBits(stateNet);
      const auto range = memory.stateSymbol->getType().getCanonicalType().getFixedRange();
      for (int32_t index = std::min(range.left, range.right);
           index <= std::max(range.left, range.right); ++index) {
        const auto offset =
          static_cast<size_t>(range.translateIndex(index)) * memory.signature.width;
        auto* port = getOrCreateInferredMemoryReadPort(
          design, memory, nullptr, memory.sourceRange, index);
        const auto readBits = collectBits(port->dataNet);
        for (size_t bit = 0; bit < memory.signature.width; ++bit) {
          createAssignInstance(design, readBits[bit], stateBits.at(offset + bit));
        }
      }
    }

    NLDB0::MemorySignature signature = memory.signature;
    signature.readPorts = std::max<size_t>(1, memory.readPorts.size());
    signature.writePorts = std::max<size_t>(1, memory.writePorts.size());
    auto* model = NLDB0::getOrCreateMemory(signature);
    if (!model) {
      throw SNLSVInternalError("Failed to create inferred memory model"); // LCOV_EXCL_LINE
    }

    auto* inst = SNLInstance::create(
      design,
      model,
      NLName(joinName(getInferredMemoryBaseName(*memory.stateSymbol), "mem")));
    annotateSourceInfo(inst, memory.sourceRange);

    auto addInstParam = [&](const char* name, const std::string& value) {
      auto* parameter = model->getParameter(NLName(name));
      if (!parameter) {
        throw SNLSVInternalError("Failed to resolve inferred memory parameter"); // LCOV_EXCL_LINE
      }
      SNLInstParameter::create(inst, parameter, value);
    };

    addInstParam("WIDTH", std::to_string(signature.width));
    addInstParam("DEPTH", std::to_string(signature.depth));
    addInstParam("ABITS", std::to_string(signature.abits));
    addInstParam("RD_PORTS", std::to_string(signature.readPorts));
    addInstParam("WR_PORTS", std::to_string(signature.writePorts));
    if (signature.independentWriteClocks) addInstParam("MULTI_CLOCK", "1");
    addInstParam("RST_ENABLE", signature.resetMode == NLDB0::MemoryResetMode::None ? "0" : "1");
    addInstParam(
      "RST_ASYNC",
      (signature.resetMode == NLDB0::MemoryResetMode::AsyncLow ||
       signature.resetMode == NLDB0::MemoryResetMode::AsyncHigh)
        ? "1"
        : "0");
    addInstParam(
      "RST_ACTIVE_LOW",
      (signature.resetMode == NLDB0::MemoryResetMode::AsyncLow ||
       signature.resetMode == NLDB0::MemoryResetMode::SyncLow)
        ? "1"
        : "0");
    if (memory.hasInitialValue) {
      addInstParam("INIT_ENABLE", "1");
    }
    if (signature.resetMode != NLDB0::MemoryResetMode::None || memory.hasInitialValue) {
      addInstParam("INIT", memory.initialDigits
        ? std::to_string(memory.initialDigits->size()) + "'b" +
          std::string(memory.initialDigits->rbegin(), memory.initialDigits->rend())
        : encodeInitBits(memory.initBits));
    }

    auto* clkTerm = model->getScalarTerm(NLName("CLK"));
    auto* rstTerm = model->getScalarTerm(NLName("RST"));
    if (!clkTerm || !rstTerm) {
      throw SNLSVInternalError("Failed to resolve inferred memory scalar ports"); // LCOV_EXCL_LINE
    }
    auto* clkNet = getSingleBitNet(resolveExpressionNet(design, *memory.clockExpr));
    if (!clkNet) {
      throw SNLSVInternalError("Failed to resolve inferred memory clock net"); // LCOV_EXCL_LINE
    }
    inst->setTermNet(clkTerm, signature.independentWriteClocks
      ? static_cast<SNLBitNet*>(getConstNet(design, false)) : clkNet);

    SNLBitNet* rstNet = static_cast<SNLBitNet*>(getConstNet(design, false));
    if (memory.resetSignalExpr) {
      if (auto* resolved = getSingleBitNet(resolveExpressionNet(design, *memory.resetSignalExpr))) {
        rstNet = resolved;
      }
    }
    inst->setTermNet(rstTerm, rstNet);

    auto* raddrTerm = model->getBusTerm(NLName("RADDR"));
    auto* rdataTerm = model->getBusTerm(NLName("RDATA"));
    auto* waddrTerm = model->getBusTerm(NLName("WADDR"));
    auto* wdataTerm = model->getBusTerm(NLName("WDATA"));
    auto* weTerm = model->getBusTerm(NLName("WE"));
    if (!raddrTerm || !rdataTerm || !waddrTerm || !wdataTerm || !weTerm) {
      throw SNLSVInternalError("Failed to resolve inferred memory bus ports"); // LCOV_EXCL_LINE
    }

    for (size_t i = 0; i < memory.readPorts.size(); ++i) {
      inst->setTermNet(
        raddrTerm,
        static_cast<NLID::Bit>((i + 1) * signature.abits - 1),
        static_cast<NLID::Bit>(i * signature.abits),
        memory.readPorts[i].addrNet,
        static_cast<NLID::Bit>(signature.abits - 1),
        0);
      inst->setTermNet(
        rdataTerm,
        static_cast<NLID::Bit>((i + 1) * signature.width - 1),
        static_cast<NLID::Bit>(i * signature.width),
        memory.readPorts[i].dataNet,
        static_cast<NLID::Bit>(signature.width - 1),
        0);
    }
    if (memory.readPorts.empty()) {
      auto* dummyAddr = getOrCreateNamedBusNet(
        design,
        joinName(getInferredMemoryBaseName(*memory.stateSymbol), "mem_dummy_raddr"),
        signature.abits,
        memory.sourceRange);
      auto* dummyData = getOrCreateNamedBusNet(
        design,
        joinName(getInferredMemoryBaseName(*memory.stateSymbol), "mem_dummy_rdata"),
        signature.width,
        memory.sourceRange);
      auto dummyBits = collectBits(dummyAddr);
      for (auto* bit : dummyBits) {
        createAssignInstance(design, getConstNet(design, false), bit);
      }
      inst->setTermNet(raddrTerm, dummyAddr);
      inst->setTermNet(rdataTerm, dummyData);
    }

    for (size_t i = 0; i < memory.writePorts.size(); ++i) {
      if (signature.independentWriteClocks) {
        inst->getInstTerm(model->getBusTerm(NLName("WCLK"))->getBit(
          static_cast<NLID::Bit>(i)))->setNet(memory.writePorts[i].clockNet);
        auto* maskTerm = model->getBusTerm(NLName("WMASK"));
        for (size_t bit = 0; bit < signature.width; ++bit) {
          inst->getInstTerm(maskTerm->getBit(static_cast<NLID::Bit>(
            i * signature.width + bit)))->setNet(memory.writePorts[i].maskBits[bit]);
        }
      }
      inst->setTermNet(
        waddrTerm,
        static_cast<NLID::Bit>((i + 1) * signature.abits - 1),
        static_cast<NLID::Bit>(i * signature.abits),
        memory.writePorts[i].addrNet,
        static_cast<NLID::Bit>(signature.abits - 1),
        0);
      inst->setTermNet(
        wdataTerm,
        static_cast<NLID::Bit>((i + 1) * signature.width - 1),
        static_cast<NLID::Bit>(i * signature.width),
        memory.writePorts[i].dataNet,
        static_cast<NLID::Bit>(signature.width - 1),
        0);
      // Port i's enable is WE[i], matching its WADDR/WDATA slices.
      if (auto* termBit = weTerm->getBit(static_cast<NLID::Bit>(i))) {
        if (auto* instTerm = inst->getInstTerm(termBit)) {
          instTerm->setNet(memory.writePorts[i].weNet);
        }
      }
    }
  }
}
}  // namespace naja::NL::svconstructor
