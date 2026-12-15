// SPDX-FileCopyrightText: 2024 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "NLLibraryTruthTables.h"

#include <sstream>

#include "NajaPrivateProperty.h"

#include "NLDB.h"
#include "NLDB0.h"
#include "NLLibrary.h"
#include "NLException.h"

#include "SNLDesignModeling.h"

namespace {

class NLLibraryModelingProperty: public naja::NajaPrivateProperty {
  public:
    using Inherit = naja::NajaPrivateProperty;
    static const inline std::string Name = "NLLibraryModelingProperty";
    static NLLibraryModelingProperty* create(
      naja::NL::NLLibrary* library,
      const naja::NL::NLLibraryTruthTables::LibraryTruthTables& truthTables) {
      preCreate(library, Name);
      NLLibraryModelingProperty* property = new NLLibraryModelingProperty();
      property->truthTables_ = truthTables;
      property->postCreate(library);
      return property;
    }
    std::string getName() const override {
      return Name;
    }
    //LCOV_EXCL_START
    std::string getString() const override {
      return Name;
    }
    //LCOV_EXCL_STOP
    naja::NL::NLLibraryTruthTables::LibraryTruthTables getTruthTables() const {
      return truthTables_;
    }
    void setTruthTables(
      const naja::NL::NLLibraryTruthTables::LibraryTruthTables& truthTables) {
      truthTables_ = truthTables;
    }
  private:
    naja::NL::NLLibraryTruthTables::LibraryTruthTables  truthTables_ {};
};

NLLibraryModelingProperty* getProperty(const naja::NL::NLLibrary* library) {
  auto property =
    static_cast<NLLibraryModelingProperty*>(library->getProperty(NLLibraryModelingProperty::Name));
  if (property) {
    return property;
  }
  return nullptr;
}

naja::NL::SNLTruthTable canonicalizeTruthTableForLookup(
    const naja::NL::SNLTruthTable& tt) {
  const auto deps = naja::NL::SNLTruthTable::fullDependencies(tt.size());
  if (tt.isGeneric()) {
    return naja::NL::SNLTruthTable(tt.size(), tt.getGenericType(), deps);
  }
  if (tt.size() <= 6) {
    return naja::NL::SNLTruthTable(
        tt.size(), static_cast<uint64_t>(tt.bits()), deps);
  }

  std::vector<bool> bits(tt.bits().size(), false);
  for (size_t i = 0; i < bits.size(); ++i) {
    bits[i] = tt.bits().bit(i);
  }
  return naja::NL::SNLTruthTable(tt.size(), bits, deps);
}

naja::NL::SNLTruthTable getCommonTruthTable(const naja::NL::SNLDesign* design) {
  using namespace naja::NL;
  const auto count = SNLDesignModeling::getTruthTableCount(design);
  if (count == 0) {
    return {};
  }
  if (count == 1) {
    return SNLDesignModeling::getTruthTable(design);
  }

  bool first = true;
  SNLTruthTable commonTruthTable;
  for (const auto* term: design->getBitTerms()) {
    if (term->getDirection() == SNLTerm::Direction::Input) {
      continue;
    }
    auto currentTruthTable = SNLDesignModeling::getTruthTable(design, term->getFlatID());
    if (!currentTruthTable.isInitialized()) {
      return {};
    }
    if (first) {
      commonTruthTable = currentTruthTable;
      first = false;
      continue;
    }
    if (currentTruthTable != commonTruthTable) {
      return {};
    }
  }
  return commonTruthTable;
}

void addDesignTruthTable(
    naja::NL::SNLDesign* design,
    naja::NL::NLLibraryTruthTables::LibraryTruthTables& truthTables) {
  if (naja::NL::NLDB0::isMemory(design) || naja::NL::NLDB0::isShift(design) ||
      naja::NL::NLDB0::isMultiply(design) ||
      naja::NL::NLDB0::isAddSub(design) ||
      naja::NL::NLDB0::isDivMod(design)) {
    return;
  }
  if (naja::NL::NLDB0::isTableSelect(design)) {
    return;
  }
  naja::NL::SNLTruthTable tt = getCommonTruthTable(design);
  if (tt.isInitialized()) {
    auto canonicalTT = canonicalizeTruthTableForLookup(tt);
    auto it = truthTables.find(canonicalTT);
    if (it != truthTables.end()) {
      it->second.push_back(design);
    } else {
      truthTables[canonicalTT] = {design};
    }
  }
}

void addLibraryTruthTables(
    naja::NL::NLLibrary* library,
    naja::NL::NLLibraryTruthTables::LibraryTruthTables& truthTables) {
  for (auto design: library->getSNLDesigns()) {
    addDesignTruthTable(design, truthTables);
  }
  for (auto childLibrary: library->getLibraries()) {
    if (childLibrary->getType() == naja::NL::NLLibrary::Type::Primitives) {
      addLibraryTruthTables(childLibrary, truthTables);
    }
  }
}

} // namespace

namespace naja::NL {

NLLibraryTruthTables::LibraryTruthTables NLLibraryTruthTables::construct(NLLibrary* library) {
  if (library->getType() != NLLibrary::Type::Primitives) {
    return {};
  }
  LibraryTruthTables truthTables;
  addLibraryTruthTables(library, truthTables);
  if (auto property = getProperty(library)) {
    property->setTruthTables(truthTables);
  } else {
    NLLibraryModelingProperty::create(library, truthTables);
  }
  return truthTables;
}

NLLibraryTruthTables::LibraryTruthTables NLLibraryTruthTables::getTruthTables(const NLLibrary* library) {
  auto property = getProperty(library);
  if (property) {
    return property->getTruthTables();
  }
  return {};
}

std::pair<SNLDesign*, NLLibraryTruthTables::Indexes>
NLLibraryTruthTables::getDesignForTruthTable(const NLLibrary* library, const SNLTruthTable& tt) {
  if (library == nullptr) {
    return std::pair(nullptr, Indexes());
  }
  NLLibraryTruthTables::LibraryTruthTables truthTables = NLLibraryTruthTables::getTruthTables(library);
  if (truthTables.empty()) {
    return std::pair(nullptr, Indexes());
  }
  Indexes indexes;
  auto lookupTT = canonicalizeTruthTableForLookup(tt);
  auto it = truthTables.find(lookupTT);
  if (it == truthTables.end()) {
    //retry with reduced truth table
    for (uint32_t i = 0; i < lookupTT.size(); ++i) {
      if (lookupTT.hasNoInfluence(i)) {
        SNLTruthTable reducedTT = lookupTT.removeVariable(i);
        it = truthTables.find(canonicalizeTruthTableForLookup(reducedTT));
        if (it != truthTables.end()) {
          indexes.push_back(i);
          break;
        }
      }
    }
  }
  if (it == truthTables.end()) {
    return std::pair(nullptr, Indexes());
  }
  const auto& primitives = it->second;
  if (primitives.empty()) {
    return std::pair(nullptr, Indexes());
  }
  return std::pair(primitives[0], indexes);
}

std::pair<SNLDesign*, NLLibraryTruthTables::Indexes>
NLLibraryTruthTables::getDesignForTruthTable(const NLDB* db, const SNLTruthTable& tt) {
  if (db != nullptr) {
    for (auto library: db->getPrimitiveLibraries()) {
      auto result = getDesignForTruthTable(library, tt);
      if (result.first != nullptr) {
        return result;
      }
    }
  }
  return std::pair(nullptr, Indexes());
}

}  // namespace naja::NL
