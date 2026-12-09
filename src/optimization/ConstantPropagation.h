// SPDX-FileCopyrightText: 2024 The Naja authors
// <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>

#include "DNL.h"
#include <unordered_map>
#include "SNLTruthTable.h"

using namespace naja::NL;
using namespace naja::DNL;

namespace naja::NAJA_OPT {

class ConstantPropagation {
 public:

  enum Type { AND = 1, OR, XOR, NAND, NOR, XNOR, INV, BUF, HA, DFF, MUX, OAI };

  ConstantPropagation() { }
  void collectConstants();
  void run();
  // Getting all constant isos
  const std::set<DNLID>& getConstants0() const { return constants0_; }
  const std::set<DNLID>& getConstants1() const { return constants1_; }
  void initializeTypesID();
  const std::vector<std::tuple<std::vector<NLID::DesignObjectID>, 
    std::vector<std::pair<NLID::DesignObjectID, int>>, DNLID>>&
      getPartialConstantReaders() const {
    return partialConstantReaders_;
  }
  void setTruthTableEngine(bool value) {
    truthTableEngine_ = value;
  }
  void setNormalizedUniquification(bool value) {
    normalizedUniquification_ = value;
  }
 private:
   
  unsigned computeOutputValueForConstantInstance(DNLID instanceID);
  unsigned computeOutputValueForPartiallyConstantInstance(DNLID instanceID);
  unsigned computeOutputValue(DNLID instanceID);
  unsigned computeOutputBitValue(const DNLInstanceFull& instance,
                                 const SNLTruthTable& table);
  //void computOuputValuesforHalfAdder(DNLID instanceID);
  void performConstantPropagationAnalysis();
  void propagateConstants();
  void changeDriverToLocal0(SNLInstTerm* term, DNLID id);
  void changeDriverToLocal1(SNLInstTerm* term, DNLID id);
  DNLFull* dnl_ = nullptr;
  // A design ID is only unique within its library; keep the full identity.
  std::unordered_map<NLID, Type> designNLID2Type_;
  std::set<DNLID> initialConstants0_;
  std::set<DNLID> initialConstants1_;
  std::set<DNLID> constants0_;
  std::set<DNLID> constants1_;
  std::set<DNLID> partialConstantInstances_;
  std::vector<std::tuple<std::vector<NLID::DesignObjectID>, size_t, DNLID>>
      constant0Readers_;
  std::vector<SNLBitTerm*> constant0TopReaders_;
  std::vector<std::tuple<std::vector<NLID::DesignObjectID>, size_t, DNLID>>
      constant1Readers_;
  std::vector<std::tuple<std::vector<NLID::DesignObjectID>, std::vector<std::pair<NLID::DesignObjectID, int>>, DNLID>>
      partialConstantReaders_;
  std::vector<SNLBitTerm*> constant1TopReaders_;
  bool truthTableEngine_ = false;
  bool normalizedUniquification_ = true;
};

}  // namespace naja::NAJA_OPT
