// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "NLDB0.h"

#include "NLUniverse.h"
#include "NLBitDependencies.h"
#include "NLException.h"

#include "SNLScalarTerm.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLScalarNet.h"
#include "SNLParameter.h"
#include "SNLInstance.h"
#include "SNLInstParameter.h"
#include "SNLDesignModeling.h"
#include "SNLAttributes.h"
#include "SNLRTLInfos.h"
#include "SNLInstTerm.h"

#include <cstdint>
#include <charconv>
#include <functional>
#include <cctype>
#include <limits>
#include <locale>
#include <iomanip>
#include <set>
#include <sstream>
#include <vector>
#if defined(_MSC_VER)
  #include <intrin.h>
#endif
namespace {
  // Canonical snapshot identities. Advance NLDB0::LibraryIDVersion when
  // changing an existing family ID.
  enum : naja::NL::NLID::LibraryID {
    // Root and connectivity.
    RootLibraryID = 0,
    AssignLibraryID,
    Mux2LibraryID,
    TableSelectLibraryID,

    // Word-level arithmetic.
    AddLibraryID,
    SubtractLibraryID,
    MultiplyLibraryID,
    DivModLibraryID,
    DivModUnsignedLibraryID,
    DivModSignedLibraryID,
    ShiftLibraryID,

    // Storage and sequential primitives.
    MemoryLibraryID,
    DLatchLibraryID,
    DFFLibraryID,
    DFFNLibraryID,
    DFFRNLibraryID,
    DFFRLibraryID,
    DFFSLibraryID,
    DFFELibraryID,
    DFFRELibraryID,
    DFFSELibraryID,
    DFFSRLibraryID,
    DFFSRNLibraryID,
    DFFSSLibraryID,
    DFFSSNLibraryID,
    DFFSRELibraryID,
    DFFSRNELibraryID,
    DFFSSELibraryID,
    DFFSSNELibraryID,

    // Combinational indexed updates.
    VectorUpdateLibraryID,
    VectorSelectLibraryID,

    FormalPropertyLibraryID,
    ALDFFLibraryID,
    WordBitwiseGateLibraryID,

    EqualLibraryID,
    LessUnsignedLibraryID,
    LessSignedLibraryID,

    // One ID per GateType; designID carries fan-in or fan-out.
    ScalarGateLibraryIDBase,
    AsyncSetResetDFFLibraryID = ScalarGateLibraryIDBase +
        naja::NL::NLDB0::GateType::Unknown,
    TriStateBufferLibraryID
  };

  constexpr naja::NL::NLID::DesignID ScalarPrimitiveDesignID = 1;
  constexpr naja::NL::NLID::DesignID FADesignID = 1;

  constexpr naja::NL::NLID::DesignObjectID Term0ID = 0;
  constexpr naja::NL::NLID::DesignObjectID Term1ID = 1;
  constexpr naja::NL::NLID::DesignObjectID Term2ID = 2;
  constexpr naja::NL::NLID::DesignObjectID Term3ID = 3;
  constexpr naja::NL::NLID::DesignObjectID Term4ID = 4;

  constexpr const char* AssignName = "assign";
  constexpr const char* FAName = "naja_fa";
  constexpr const char* MemoryPrefix = "naja_mem__";
  constexpr const char* MemoryLibraryName = "MEMORY";
  constexpr const char* DivModLibraryName = "naja_divmod";
  constexpr const char* DivModUnsignedLibraryName = "unsigned";
  constexpr const char* DivModSignedLibraryName = "signed";
  constexpr const char* DivModPrefix = "naja_divmod__";
  constexpr const char* TableSelectName = "naja_table_select";
  constexpr const char* TableSelectPrefix = "naja_table_select__";
  constexpr const char* Mux2Name = "naja_mux2";
  constexpr const char* Mux2ScalarName = "naja_mux2__w1";
  constexpr const char* Mux2Prefix = "naja_mux2__w";
  constexpr const char* ALDFFName = "naja_aldff";
  constexpr const char* ALDFFPrefix = "naja_aldff__w";
  constexpr const char* AsyncSetResetDFFName = "naja_dff_async_sr";
  constexpr auto AsyncSetResetBinaryEdgeID = naja::NL::NLID::DesignID{1} << 31;
  constexpr const char* DFFName = "naja_dff";
  constexpr const char* DFFPrefix = "naja_dff__w";
  constexpr const char* DLatchName = "naja_dlatch";
  constexpr const char* DLatchPrefix = "naja_dlatch__w";
  constexpr const char* DFFNName = "naja_dffn";
  constexpr const char* DFFNPrefix = "naja_dffn__w";
  constexpr const char* DFFRNName = "naja_dffrn";
  constexpr const char* DFFRNPrefix = "naja_dffrn__w";
  constexpr const char* DFFRName = "naja_dffr";
  constexpr const char* DFFRPrefix = "naja_dffr__w";
  constexpr const char* DFFSName = "naja_dffs";
  constexpr const char* DFFSPrefix = "naja_dffs__w";
  constexpr const char* DFFEName = "naja_dffe";
  constexpr const char* DFFEPrefix = "naja_dffe__w";
  constexpr const char* DFFREName = "naja_dffre";
  constexpr const char* DFFREPrefix = "naja_dffre__w";
  constexpr const char* DFFSEName = "naja_dffse";
  constexpr const char* DFFSEPrefix = "naja_dffse__w";
  constexpr const char* DFFSRName = "naja_dffsr";
  constexpr const char* DFFSRPrefix = "naja_dffsr__w";
  constexpr const char* DFFSRNName = "naja_dffsrn";
  constexpr const char* DFFSRNPrefix = "naja_dffsrn__w";
  constexpr const char* DFFSSName = "naja_dffss";
  constexpr const char* DFFSSPrefix = "naja_dffss__w";
  constexpr const char* DFFSSNName = "naja_dffssn";
  constexpr const char* DFFSSNPrefix = "naja_dffssn__w";
  constexpr const char* DFFSREName = "naja_dffsre";
  constexpr const char* DFFSREPrefix = "naja_dffsre__w";
  constexpr const char* DFFSRNEName = "naja_dffsrne";
  constexpr const char* DFFSRNEPrefix = "naja_dffsrne__w";
  constexpr const char* DFFSSEName = "naja_dffsse";
  constexpr const char* DFFSSEPrefix = "naja_dffsse__w";
  constexpr const char* DFFSSNEName = "naja_dffssne";
  constexpr const char* DFFSSNEPrefix = "naja_dffssne__w";

  naja::NL::SNLTruthTable getMux2TruthTable() {
    uint64_t bits = 0;
    for (uint64_t i = 0; i < 8; ++i) {
      bool a = (i & 0x1) != 0;
      bool b = (i & 0x2) != 0;
      bool s = (i & 0x4) != 0;
      bool y = s ? b : a;
      if (y) {
        bits |= (1ULL << i);
      }
    }
    return naja::NL::SNLTruthTable(
      3, bits, naja::NL::SNLTruthTable::fullDependencies(3));
  }

  std::string getMux2InternalName(size_t width) {
    std::ostringstream name;
    name << Mux2Prefix << width;
    return name.str();
  }

  std::string getWidthInternalName(const char* prefix, size_t width) {
    std::ostringstream name;
    name << prefix << width;
    return name.str();
  }

  void addDFFInitParameter(naja::NL::SNLDesign* design, size_t width) {
    naja::NL::SNLParameter::create(
      design,
      naja::NL::NLName("INIT"),
      naja::NL::SNLParameter::Type::Binary,
      naja::NL::NLDB0::getUndefinedDFFInitValue(width));
  }

  std::string getDivModInternalName(const naja::NL::NLDB0::DivModSignature& signature) {
    std::ostringstream name;
    name << DivModPrefix
         << (signature.isSigned ? "s" : "u")
         << "_w" << signature.width;
    return name.str();
  }

  std::string getTableSelectInternalName(
      const naja::NL::NLDB0::TableSelectSignature& signature) {
    std::ostringstream name;
    name << TableSelectPrefix
         << "w" << signature.width
         << "_d" << signature.depth
         << "_a" << signature.abits;
    return name.str();
  }

  naja::NL::NLLibrary* getRootLibraryByID() {
    auto* db0 = naja::NL::NLDB0::getDB0();
    if (!db0) {
      return nullptr;
    }
    return db0->getLibrary(naja::NL::NLID::LibraryID(RootLibraryID));
  }

  naja::NL::NLLibrary* getPrimitiveLibrary(naja::NL::NLID::LibraryID id) {
    auto* rootLibrary = naja::NL::NLDB0::getDB0RootLibrary();
    if (!rootLibrary) {
      return nullptr;
    }
    return rootLibrary->getLibrary(id);
  }

  naja::NL::NLLibrary* getOrCreatePrimitiveLibrary(
      naja::NL::NLID::LibraryID id,
      const char* name) {
    if (auto* existing = getPrimitiveLibrary(id)) {
      return existing;
    }
    auto* rootLibrary = naja::NL::NLDB0::getDB0RootLibrary();
    if (!rootLibrary) {
      return nullptr;
    }
    return naja::NL::NLLibrary::create(
      rootLibrary,
      id,
      naja::NL::NLLibrary::Type::Primitives,
      naja::NL::NLName(name));
  }

  naja::NL::NLLibrary* getDivModSignednessLibrary(bool isSigned) {
    auto* divModLibrary = getPrimitiveLibrary(DivModLibraryID);
    if (!divModLibrary) {
      return nullptr;
    }
    return divModLibrary->getLibrary(
      isSigned ? DivModSignedLibraryID : DivModUnsignedLibraryID);
  }

  naja::NL::NLLibrary* getOrCreateDivModSignednessLibrary(bool isSigned) {
    if (auto* existing = getDivModSignednessLibrary(isSigned)) {
      return existing;
    }
    auto* divModLibrary = getOrCreatePrimitiveLibrary(DivModLibraryID, DivModLibraryName);
    if (!divModLibrary) {
      return nullptr;
    }
    return naja::NL::NLLibrary::create(
      divModLibrary,
      isSigned ? DivModSignedLibraryID : DivModUnsignedLibraryID,
      naja::NL::NLLibrary::Type::Primitives,
      naja::NL::NLName(isSigned ? DivModSignedLibraryName : DivModUnsignedLibraryName));
  }

  bool isPrimitiveInLibrary(
      const naja::NL::SNLDesign* design,
      naja::NL::NLID::LibraryID libraryID) {
    return design && design->isPrimitive() && naja::NL::NLDB0::isDB0Primitive(design) &&
           design->getLibrary() == getPrimitiveLibrary(libraryID);
  }

  bool isWidthPrimitive(
      const naja::NL::SNLDesign* design,
      naja::NL::NLID::LibraryID libraryID,
      const char* scalarName,
      const char* prefix) {
    if (!isPrimitiveInLibrary(design, libraryID) || design->isUnnamed()) {
      return false;
    }
    const auto& name = design->getName().getString();
    return (design->getID() == ScalarPrimitiveDesignID && name == scalarName) ||
           name.rfind(prefix, 0) == 0;
  }

  template<typename CreatePrimitive>
  naja::NL::SNLDesign* getOrCreateWidthPrimitive(
    naja::NL::NLID::LibraryID libraryID,
    const char* libraryName,
    const char* scalarName,
    const char* prefix,
    size_t width,
    CreatePrimitive createPrimitive) {
    auto* primitiveLibrary = getOrCreatePrimitiveLibrary(libraryID, libraryName);
    if (!primitiveLibrary) {
      return nullptr;
    }
    if (width == 0) {
      throw naja::NL::NLException("NLDB0 width primitive: invalid width");
    }
    if (width > std::numeric_limits<naja::NL::NLID::DesignID>::max()) {
      throw naja::NL::NLException("NLDB0 width primitive: width does not fit a design ID");
    }
    if (width == 1) {
      return primitiveLibrary->getSNLDesign(naja::NL::NLID::DesignID(ScalarPrimitiveDesignID));
    }
    const auto id = naja::NL::NLID::DesignID(width);
    if (auto* existing = primitiveLibrary->getSNLDesign(id)) {
      return existing;
    }
    createPrimitive(primitiveLibrary, width);
    return primitiveLibrary->getSNLDesign(id);
  }

  naja::NL::SNLDesignModeling::BitTerms collectBitTerms(naja::NL::SNLBusTerm& busTerm) {
    naja::NL::SNLDesignModeling::BitTerms bitTerms;
    for (auto* bitTerm: busTerm.getBits()) {
      bitTerms.push_back(bitTerm);
    }
    return bitTerms;
  }

  naja::NL::SNLDesignModeling::BooleanExpression makeTermExpression(
      naja::NL::SNLBitTerm* term,
      bool inverted = false) {
    using Expression = naja::NL::SNLDesignModeling::BooleanExpression;
    Expression expression;
    auto root = expression.addTerm(term);
    if (inverted) {
      root = expression.addOperation(Expression::Operator::Not, {root});
    }
    expression.root = root;
    return expression;
  }

  naja::NL::SNLDesignModeling::SequentialModel makeDB0SequentialModel(
      const naja::NL::SNLDesign* design,
      naja::NL::SNLBitTerm* clock,
      naja::NL::SNLDesignModeling::SequentialModel::Kind kind,
      bool invertedClock = false) {
    using Modeling = naja::NL::SNLDesignModeling;
    using Expression = Modeling::BooleanExpression;
    using Role = Modeling::SNLTermRole;
    Modeling::SequentialModel model;
    model.kind = kind;
    model.clockedOn = makeTermExpression(clock, invertedClock);

    std::vector<naja::NL::SNLBitTerm*> dataTerms;
    std::vector<naja::NL::SNLBitTerm*> outputTerms;
    naja::NL::SNLBitTerm* enable = nullptr;
    naja::NL::SNLBitTerm* clear = nullptr;
    naja::NL::SNLBitTerm* preset = nullptr;
    for (auto* term : design->getBitTerms()) {
      const auto role = Modeling::getTermRole(term);
      if (role == Role::DataInput) {
        dataTerms.push_back(term);
      } else if (role == Role::DataOutput) {
        outputTerms.push_back(term);
      } else if (role == Role::Enable && term != clock) {
        enable = term;
      } else if (role == Role::AsyncReset || role == Role::SyncReset) {
        clear = term;
      } else if (role == Role::AsyncSet || role == Role::SyncSet) {
        preset = term;
      }
    }
    if (dataTerms.size() != outputTerms.size() || dataTerms.empty()) {
      throw naja::NL::NLException("Invalid DB0 sequential primitive interface");
    }

    for (size_t stateIndex = 0; stateIndex < outputTerms.size(); ++stateIndex) {
      Modeling::SequentialState state;
      auto data = state.nextState.addTerm(dataTerms[stateIndex]);
      if (enable != nullptr) {
        auto enableNode = state.nextState.addTerm(enable);
        auto current = state.nextState.addState(stateIndex);
        auto enabledData = state.nextState.addOperation(
            Expression::Operator::And, {enableNode, data});
        auto disabled = state.nextState.addOperation(
            Expression::Operator::Not, {enableNode});
        auto heldState = state.nextState.addOperation(
            Expression::Operator::And, {disabled, current});
        data = state.nextState.addOperation(
            Expression::Operator::Or, {enabledData, heldState});
      }
      state.nextState.root = data;
      if (clear != nullptr) {
        state.clear = makeTermExpression(
            clear,
            Modeling::getResetActiveLevel(clear) ==
                Modeling::SNLActiveLevel::Low);
      }
      if (preset != nullptr) {
        state.preset = makeTermExpression(
            preset,
            Modeling::getResetActiveLevel(preset) ==
                Modeling::SNLActiveLevel::Low);
      }
      state.clearPresetValue =
          Modeling::SequentialState::ClearPresetValue::One;
      model.states.push_back(std::move(state));

      Modeling::SequentialOutput output;
      output.term = outputTerms[stateIndex];
      output.function.root = output.function.addState(stateIndex);
      model.outputs.push_back(std::move(output));
    }
    return model;
  }

  void setDB0SequentialModel(
      naja::NL::SNLDesign* design,
      naja::NL::SNLBitTerm* clock,
      naja::NL::SNLDesignModeling::SequentialModel::Kind kind,
      bool invertedClock = false) {
    naja::NL::SNLDesignModeling::setSequentialModel(
      design, makeDB0SequentialModel(design, clock, kind, invertedClock));
  }

  std::string getMemoryResetModeSuffix(naja::NL::NLDB0::MemoryResetMode mode) {
    switch (mode) {
      case naja::NL::NLDB0::MemoryResetMode::None:
        return "none";
      case naja::NL::NLDB0::MemoryResetMode::AsyncLow:
        return "async_low";
      case naja::NL::NLDB0::MemoryResetMode::AsyncHigh:
        return "async_high";
      case naja::NL::NLDB0::MemoryResetMode::SyncLow:
        return "sync_low";
      case naja::NL::NLDB0::MemoryResetMode::SyncHigh:
        return "sync_high";
    }
    return "unknown"; // LCOV_EXCL_LINE
  }

  std::string memoryReadConfigValue(const naja::NL::NLDB0::MemorySignature& signature) {
    std::string result;
    for (const auto& port : signature.readConfigs) {
      if (!result.empty()) result += "_";
      const auto writeClock = port.writeClockPort ? *port.writeClockPort + 1 : 0;
      result += std::to_string(unsigned(port.clocked) | (unsigned(port.enabled) << 1) |
        (unsigned(port.resetMode) << 2) | (unsigned(port.mode) << 5) | (unsigned(port.enableActiveLow) << 7) |
        (unsigned(port.sharedWriteClock) << 8) | (writeClock << 9));
    }
    return result;
  }

  void parseMemoryReadConfigs(naja::NL::NLDB0::MemorySignature& signature,
      const std::string& value) {
    if (value.empty()) return;
    std::istringstream stream(value);
    std::string token;
    while (std::getline(stream, token, '_')) {
      size_t config = 0;
      const auto end = std::from_chars(token.data(), token.data()+token.size(), config);
      if (end.ec != std::errc() || end.ptr != token.data()+token.size() || ((config >> 2) & 7) > 4 ||
          ((config >> 5) & 3) > 2)
        throw naja::NL::NLException("Invalid memory read configuration");
      signature.readConfigs.push_back({bool(config & 1), bool(config & 2),
        naja::NL::NLDB0::MemoryResetMode((config >> 2) & 7),
        naja::NL::NLDB0::MemoryReadMode((config >> 5) & 3), bool(config & 128), bool(config & 256),
        config >> 9 ? std::optional<size_t>{(config >> 9) - 1} : std::nullopt});
    }
    if (signature.readConfigs.size() != signature.readPorts || memoryReadConfigValue(signature) != value)
      throw naja::NL::NLException("Invalid or noncanonical memory read configuration");
  }

  std::string getMemoryInternalName(const naja::NL::NLDB0::MemorySignature& signature) {
    std::ostringstream name;
    name << MemoryPrefix
         << "w" << signature.width
         << "_d" << signature.depth
         << "_a" << signature.abits
         << "_r" << signature.readPorts
         << "_w" << signature.writePorts
         << "_rst_" << getMemoryResetModeSuffix(signature.resetMode);
    if (signature.independentWriteClocks) name << "_multi_clock";
    if (!signature.readConfigs.empty()) name << "_rd_" << memoryReadConfigValue(signature);
    return name.str();
  }

  void createMemoryPrimitive(
    naja::NL::NLLibrary* memoryLibrary,
    const naja::NL::NLDB0::MemorySignature& signature) {
    using namespace naja::NL;
    auto memory = SNLDesign::create(
      memoryLibrary,
      SNLDesign::Type::Primitive,
      NLName(getMemoryInternalName(signature)));

    SNLParameter::create(
      memory, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(signature.width));
    SNLParameter::create(
      memory, NLName("DEPTH"), SNLParameter::Type::Decimal, std::to_string(signature.depth));
    SNLParameter::create(
      memory, NLName("ABITS"), SNLParameter::Type::Decimal, std::to_string(signature.abits));
    SNLParameter::create(
      memory,
      NLName("RD_PORTS"),
      SNLParameter::Type::Decimal,
      std::to_string(signature.readPorts));
    SNLParameter::create(
      memory,
      NLName("WR_PORTS"),
      SNLParameter::Type::Decimal,
      std::to_string(signature.writePorts));
    SNLParameter::create(
      memory,
      NLName("RST_ENABLE"),
      SNLParameter::Type::Boolean,
      signature.resetMode == NLDB0::MemoryResetMode::None ? "0" : "1");
    SNLParameter::create(
      memory,
      NLName("RST_ASYNC"),
      SNLParameter::Type::Boolean,
      (signature.resetMode == NLDB0::MemoryResetMode::AsyncLow ||
       signature.resetMode == NLDB0::MemoryResetMode::AsyncHigh)
        ? "1"
        : "0");
    SNLParameter::create(
      memory,
      NLName("RST_ACTIVE_LOW"),
      SNLParameter::Type::Boolean,
      (signature.resetMode == NLDB0::MemoryResetMode::AsyncLow ||
       signature.resetMode == NLDB0::MemoryResetMode::SyncLow)
        ? "1"
        : "0");
    SNLParameter::create(
      memory, NLName("INIT_ENABLE"), SNLParameter::Type::Boolean, "0");
    SNLParameter::create(memory, NLName("INIT"), SNLParameter::Type::Binary, "1'b0");

    if (signature.independentWriteClocks) {
      SNLParameter::create(memory, NLName("MULTI_CLOCK"), SNLParameter::Type::Boolean, "1");
      SNLBusTerm::create(memory, SNLTerm::Direction::Input,
        static_cast<NLID::Bit>(signature.writePorts - 1), 0, NLName("WCLK"));
      SNLBusTerm::create(memory, SNLTerm::Direction::Input,
        static_cast<NLID::Bit>(signature.writePorts * signature.width - 1), 0, NLName("WMASK"));
    }
    if (signature.writePorts) {
      SNLScalarTerm::create(memory, SNLTerm::Direction::Input, NLName("CLK"));
      SNLScalarTerm::create(memory, SNLTerm::Direction::Input, NLName("RST"));
    }
    SNLBusTerm::create(memory, SNLTerm::Direction::Input, static_cast<NLID::Bit>(signature.readPorts * signature.abits - 1), 0, NLName("RADDR"));
    SNLBusTerm::create(memory, SNLTerm::Direction::Output, static_cast<NLID::Bit>(signature.readPorts * signature.width - 1), 0, NLName("RDATA"));
    if (signature.writePorts) {
      SNLBusTerm::create(memory, SNLTerm::Direction::Input, static_cast<NLID::Bit>(signature.writePorts * signature.abits - 1), 0, NLName("WADDR"));
      SNLBusTerm::create(memory, SNLTerm::Direction::Input, static_cast<NLID::Bit>(signature.writePorts * signature.width - 1), 0, NLName("WDATA"));
      SNLBusTerm::create(memory, SNLTerm::Direction::Input, static_cast<NLID::Bit>(signature.writePorts - 1), 0, NLName("WE"));
    }

    if (!signature.readConfigs.empty()) {
      SNLParameter::create(memory, NLName("RD_CONFIG"), SNLParameter::Type::String,
        memoryReadConfigValue(signature));
      SNLParameter::create(memory, NLName("RD_INIT"), SNLParameter::Type::Binary,
        NLDB0::getUndefinedDFFInitValue(signature.width * signature.readPorts));
      SNLParameter::create(memory, NLName("RD_RESET_VALUE"), SNLParameter::Type::Binary, "1'b0");
      for (const auto* name : {"RCLK", "REN", "RRST"})
        SNLBusTerm::create(memory, SNLTerm::Direction::Input,
          static_cast<NLID::Bit>(signature.readPorts - 1), 0, NLName(name));
    }
    auto* clk = memory->getScalarTerm(NLName("CLK"));
    auto* rst = memory->getScalarTerm(NLName("RST"));
    auto* raddr = memory->getBusTerm(NLName("RADDR"));
    auto* rdata = memory->getBusTerm(NLName("RDATA"));
    auto* waddr = memory->getBusTerm(NLName("WADDR"));
    auto* wdata = memory->getBusTerm(NLName("WDATA"));
    auto* we = memory->getBusTerm(NLName("WE"));
    SNLDesignModeling::BitTerms rdataBits;
    for (size_t port = 0; port < signature.readPorts; ++port)
      if (signature.readConfigs.empty() || !signature.readConfigs[port].clocked)
        for (size_t bit = 0; bit < signature.width; ++bit)
          rdataBits.push_back(rdata->getBit(port*signature.width+bit));
    if (signature.writePorts) {
      if (!signature.independentWriteClocks && !rdataBits.empty()) {
        SNLDesignModeling::addClockToOutputsArcs(clk, rdataBits);
      }

      SNLDesignModeling::BitTerms writeInputs = collectBitTerms(*waddr);
      auto wdataBits = collectBitTerms(*wdata);
      writeInputs.insert(writeInputs.end(), wdataBits.begin(), wdataBits.end());
      auto weBits = collectBitTerms(*we);
      writeInputs.insert(writeInputs.end(), weBits.begin(), weBits.end());
      writeInputs.push_back(rst);
      if (signature.independentWriteClocks) {
        auto* clocks = memory->getBusTerm(NLName("WCLK"));
        auto* masks = memory->getBusTerm(NLName("WMASK"));
        for (size_t port = 0; port < signature.writePorts; ++port) {
          SNLDesignModeling::BitTerms inputs;
          for (size_t bit = 0; bit < signature.abits; ++bit)
            inputs.push_back(waddr->getBit(static_cast<NLID::Bit>(port * signature.abits + bit)));
          for (size_t bit = 0; bit < signature.width; ++bit) {
            inputs.push_back(wdata->getBit(static_cast<NLID::Bit>(port * signature.width + bit)));
            inputs.push_back(masks->getBit(static_cast<NLID::Bit>(port * signature.width + bit)));
          }
          inputs.push_back(we->getBit(static_cast<NLID::Bit>(port)));
          auto* clock = clocks->getBit(static_cast<NLID::Bit>(port));
          SNLDesignModeling::setTermRole(clock, SNLDesignModeling::SNLTermRole::Clock);
          for (size_t bit = 0; bit < signature.width; ++bit)
            SNLDesignModeling::setTermRole(masks->getBit(static_cast<NLID::Bit>(port * signature.width + bit)),
              SNLDesignModeling::SNLTermRole::MemoryWriteEnable);
          SNLDesignModeling::addInputsToClockArcs(inputs, clock);
          if (!rdataBits.empty()) SNLDesignModeling::addClockToOutputsArcs(clock, rdataBits);
        }
      } else {
        SNLDesignModeling::addInputsToClockArcs(writeInputs, clk);
      }
    }

    for (size_t readPort = 0; readPort < signature.readPorts; ++readPort) {
      naja::NL::SNLDesignModeling::BitTerms readAddrBits;
      for (size_t bit = 0; bit < signature.abits; ++bit) {
        readAddrBits.push_back(static_cast<SNLBitTerm*>(
          raddr->getBit(static_cast<NLID::Bit>(readPort * signature.abits + bit))));
      }
      naja::NL::SNLDesignModeling::BitTerms readDataBits;
      for (size_t bit = 0; bit < signature.width; ++bit) {
        readDataBits.push_back(static_cast<SNLBitTerm*>(
          rdata->getBit(static_cast<NLID::Bit>(readPort * signature.width + bit))));
      }
      if (!signature.readConfigs.empty() && signature.readConfigs[readPort].clocked) {
        const auto& config = signature.readConfigs[readPort];
        SNLBitTerm* clock = clk;
        if (config.writeClockPort) clock = memory->getBusTerm(NLName("WCLK"))->getBit(*config.writeClockPort);
        else if (!config.sharedWriteClock) clock = memory->getBusTerm(NLName("RCLK"))->getBit(readPort);
        SNLDesignModeling::setTermRole(clock, SNLDesignModeling::SNLTermRole::Clock);
        if (config.enabled) {
          auto* enable = memory->getBusTerm(NLName("REN"))->getBit(readPort);
          SNLDesignModeling::setTermRole(enable, SNLDesignModeling::SNLTermRole::Enable,
            config.enableActiveLow ? SNLDesignModeling::SNLActiveLevel::Low : SNLDesignModeling::SNLActiveLevel::High);
          readAddrBits.push_back(enable);
        }
        if (config.resetMode != NLDB0::MemoryResetMode::None)
          readAddrBits.push_back(memory->getBusTerm(NLName("RRST"))->getBit(readPort));
        SNLDesignModeling::addInputsToClockArcs(readAddrBits, clock);
        SNLDesignModeling::addClockToOutputsArcs(clock, readDataBits);
      } else {
        SNLDesignModeling::addCombinatorialArcs(readAddrBits, readDataBits);
      }
    }
  }

  void createDivModPrimitive(
    naja::NL::NLLibrary* divModSignednessLibrary,
    const naja::NL::NLDB0::DivModSignature& signature) {
    using namespace naja::NL;
    auto divmod = SNLDesign::create(
      divModSignednessLibrary,
      NLID::DesignID(signature.width),
      SNLDesign::Type::Primitive,
      NLName(getDivModInternalName(signature)));

    SNLParameter::create(
      divmod, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(signature.width));
    SNLParameter::create(
      divmod,
      NLName("SIGNED"),
      SNLParameter::Type::Boolean,
      signature.isSigned ? "1" : "0");

    auto dividend = SNLBusTerm::create(
      divmod,
      Term0ID,
      SNLTerm::Direction::Input,
      static_cast<NLID::Bit>(signature.width - 1),
      0,
      NLName("A"));
    auto divisor = SNLBusTerm::create(
      divmod,
      Term1ID,
      SNLTerm::Direction::Input,
      static_cast<NLID::Bit>(signature.width - 1),
      0,
      NLName("B"));
    auto quotient = SNLBusTerm::create(
      divmod,
      Term2ID,
      SNLTerm::Direction::Output,
      static_cast<NLID::Bit>(signature.width - 1),
      0,
      NLName("Q"));
    auto remainder = SNLBusTerm::create(
      divmod,
      Term3ID,
      SNLTerm::Direction::Output,
      static_cast<NLID::Bit>(signature.width - 1),
      0,
      NLName("R"));

    SNLDesignModeling::BitTerms inputs;
    auto dividendBits = collectBitTerms(*dividend);
    auto divisorBits = collectBitTerms(*divisor);
    inputs.insert(inputs.end(), dividendBits.begin(), dividendBits.end());
    inputs.insert(inputs.end(), divisorBits.begin(), divisorBits.end());

    SNLDesignModeling::BitTerms outputs;
    auto quotientBits = collectBitTerms(*quotient);
    auto remainderBits = collectBitTerms(*remainder);
    outputs.insert(outputs.end(), quotientBits.begin(), quotientBits.end());
    outputs.insert(outputs.end(), remainderBits.begin(), remainderBits.end());

    SNLDesignModeling::addCombinatorialArcs(inputs, outputs);
  }

  inline bool parity64(uint64_t x) {
#if defined(_MSC_VER)
    return (__popcnt64(x) & 1) != 0;
#else
    return __builtin_parityll(x);
#endif
  }

  std::vector<uint64_t> getInputFlatTermDependencies(
      const naja::NL::SNLDesign* design) {
    std::vector<size_t> deps;
    size_t flatPos = 0;
    for (auto term : design->getBitTerms()) {
      if (term->getDirection() != naja::NL::SNLTerm::Direction::Output) {
        deps.push_back(flatPos);
      }
      ++flatPos;
    }
    return naja::NL::NLBitDependencies::encodeBits(deps);
  }

  void createAssignPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto assign = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(AssignName));
    auto assignInput = SNLScalarTerm::create(
      assign, Term0ID, SNLTerm::Direction::Input);
    auto assignOutput = SNLScalarTerm::create(
      assign, Term1ID, SNLTerm::Direction::Output);

    auto assignFT = SNLScalarNet::create(assign);
    assignInput->setNet(assignFT);
    assignOutput->setNet(assignFT);
    SNLDesignModeling::addCombinatorialArcs({assignInput}, {assignOutput});
  }

  void createFAPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto fa = SNLDesign::create(
      rootLibrary, NLID::DesignID(FADesignID), SNLDesign::Type::Primitive, NLName(FAName));
    auto inA  = SNLScalarTerm::create(fa, Term0ID, SNLTerm::Direction::Input,  NLName("A"));
    auto inB  = SNLScalarTerm::create(fa, Term1ID, SNLTerm::Direction::Input,  NLName("B"));
    auto inCI = SNLScalarTerm::create(fa, Term2ID, SNLTerm::Direction::Input,  NLName("CI"));
    auto outS = SNLScalarTerm::create(fa, Term3ID, SNLTerm::Direction::Output, NLName("S"));
    auto outCO= SNLScalarTerm::create(fa, Term4ID, SNLTerm::Direction::Output, NLName("CO"));
    SNLDesignModeling::addCombinatorialArcs({inA, inB, inCI}, {outS, outCO});
  }

  void createDFFPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dff = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFName));
    SNLParameter::create(dff, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dff, 1);
    auto dffClock = SNLScalarTerm::create(dff, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffData = SNLScalarTerm::create(dff, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffOutput = SNLScalarTerm::create(dff, Term2ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffClock, {dffOutput});
    SNLDesignModeling::addInputsToClockArcs({dffData}, dffClock);
    SNLDesignModeling::setTermRole(dffClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    setDB0SequentialModel(
      dff, dffClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDLatchPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dlatch = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DLatchName));
    SNLParameter::create(dlatch, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    auto dlatchEnable = SNLScalarTerm::create(dlatch, Term0ID, SNLTerm::Direction::Input, NLName("E"));
    auto dlatchData = SNLScalarTerm::create(dlatch, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dlatchOutput = SNLScalarTerm::create(dlatch, Term2ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dlatchEnable, {dlatchOutput});
    SNLDesignModeling::addInputsToClockArcs({dlatchData}, dlatchEnable);
    SNLDesignModeling::setTermRole(dlatchEnable, SNLDesignModeling::SNLTermRole::Enable);
    SNLDesignModeling::setTermRole(dlatchData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dlatchOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    setDB0SequentialModel(
      dlatch, dlatchEnable, SNLDesignModeling::SequentialModel::Kind::Latch);
  }

  void createDFFNPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffn = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFNName));
    SNLParameter::create(dffn, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffn, 1);
    auto dffnClock = SNLScalarTerm::create(dffn, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffnData = SNLScalarTerm::create(dffn, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffnOutput = SNLScalarTerm::create(dffn, Term2ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffnClock, {dffnOutput});
    SNLDesignModeling::addInputsToClockArcs({dffnData}, dffnClock);
    SNLDesignModeling::setTermRole(dffnClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffnData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffnOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    setDB0SequentialModel(
      dffn, dffnClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop, true);
  }

  void createDFFRNPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffrn = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFRNName));
    SNLParameter::create(dffrn, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffrn, 1);
    auto dffrnClock = SNLScalarTerm::create(dffrn, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffrnData = SNLScalarTerm::create(dffrn, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffrnResetN = SNLScalarTerm::create(dffrn, Term2ID, SNLTerm::Direction::Input, NLName("RN"));
    auto dffrnOutput = SNLScalarTerm::create(dffrn, Term3ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffrnClock, {dffrnOutput});
    SNLDesignModeling::addInputsToClockArcs({dffrnData, dffrnResetN}, dffrnClock);
    SNLDesignModeling::setTermRole(dffrnClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffrnData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffrnOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffrnResetN, SNLDesignModeling::SNLTermRole::AsyncReset, SNLDesignModeling::SNLActiveLevel::Low);
    setDB0SequentialModel(
      dffrn, dffrnClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDFFRPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffr = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFRName));
    SNLParameter::create(dffr, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffr, 1);
    auto dffrClock = SNLScalarTerm::create(dffr, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffrData = SNLScalarTerm::create(dffr, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffrReset = SNLScalarTerm::create(dffr, Term2ID, SNLTerm::Direction::Input, NLName("R"));
    auto dffrOutput = SNLScalarTerm::create(dffr, Term3ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffrClock, {dffrOutput});
    SNLDesignModeling::addInputsToClockArcs({dffrData, dffrReset}, dffrClock);
    SNLDesignModeling::setTermRole(dffrClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffrData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffrOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffrReset, SNLDesignModeling::SNLTermRole::AsyncReset, SNLDesignModeling::SNLActiveLevel::High);
    setDB0SequentialModel(
      dffr, dffrClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDFFSPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffs = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFSName));
    SNLParameter::create(dffs, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffs, 1);
    auto dffsClock = SNLScalarTerm::create(dffs, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffsData = SNLScalarTerm::create(dffs, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffsSet = SNLScalarTerm::create(dffs, Term2ID, SNLTerm::Direction::Input, NLName("S"));
    auto dffsOutput = SNLScalarTerm::create(dffs, Term3ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffsClock, {dffsOutput});
    SNLDesignModeling::addInputsToClockArcs({dffsData, dffsSet}, dffsClock);
    SNLDesignModeling::setTermRole(dffsClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffsData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffsOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffsSet, SNLDesignModeling::SNLTermRole::AsyncSet, SNLDesignModeling::SNLActiveLevel::High);
    setDB0SequentialModel(
      dffs, dffsClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDFFEPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffe = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFEName));
    SNLParameter::create(dffe, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffe, 1);
    auto dffeClock = SNLScalarTerm::create(dffe, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffeData = SNLScalarTerm::create(dffe, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffeEnable = SNLScalarTerm::create(dffe, Term2ID, SNLTerm::Direction::Input, NLName("E"));
    auto dffeOutput = SNLScalarTerm::create(dffe, Term3ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffeClock, {dffeOutput});
    SNLDesignModeling::addInputsToClockArcs({dffeData, dffeEnable}, dffeClock);
    SNLDesignModeling::setTermRole(dffeClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffeData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffeOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffeEnable, SNLDesignModeling::SNLTermRole::Enable);
    setDB0SequentialModel(
      dffe, dffeClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDFFREPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffre = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFREName));
    SNLParameter::create(dffre, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffre, 1);
    auto dffreClock = SNLScalarTerm::create(dffre, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffreData = SNLScalarTerm::create(dffre, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffreEnable = SNLScalarTerm::create(dffre, Term2ID, SNLTerm::Direction::Input, NLName("E"));
    auto dffreReset = SNLScalarTerm::create(dffre, Term3ID, SNLTerm::Direction::Input, NLName("R"));
    auto dffreOutput = SNLScalarTerm::create(dffre, Term4ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffreClock, {dffreOutput});
    SNLDesignModeling::addInputsToClockArcs({dffreData, dffreEnable, dffreReset}, dffreClock);
    SNLDesignModeling::setTermRole(dffreClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffreData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffreOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffreEnable, SNLDesignModeling::SNLTermRole::Enable);
    SNLDesignModeling::setTermRole(dffreReset, SNLDesignModeling::SNLTermRole::AsyncReset, SNLDesignModeling::SNLActiveLevel::High);
    setDB0SequentialModel(
      dffre, dffreClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createDFFSEPrimitive(naja::NL::NLLibrary* rootLibrary) {
    using namespace naja::NL;
    auto dffse = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(DFFSEName));
    SNLParameter::create(dffse, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(dffse, 1);
    auto dffseClock = SNLScalarTerm::create(dffse, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto dffseData = SNLScalarTerm::create(dffse, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    auto dffseEnable = SNLScalarTerm::create(dffse, Term2ID, SNLTerm::Direction::Input, NLName("E"));
    auto dffseSet = SNLScalarTerm::create(dffse, Term3ID, SNLTerm::Direction::Input, NLName("S"));
    auto dffseOutput = SNLScalarTerm::create(dffse, Term4ID, SNLTerm::Direction::Output, NLName("Q"));
    SNLDesignModeling::addClockToOutputsArcs(dffseClock, {dffseOutput});
    SNLDesignModeling::addInputsToClockArcs({dffseData, dffseEnable, dffseSet}, dffseClock);
    SNLDesignModeling::setTermRole(dffseClock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(dffseData, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(dffseOutput, SNLDesignModeling::SNLTermRole::DataOutput);
    SNLDesignModeling::setTermRole(dffseEnable, SNLDesignModeling::SNLTermRole::Enable);
    SNLDesignModeling::setTermRole(dffseSet, SNLDesignModeling::SNLTermRole::AsyncSet, SNLDesignModeling::SNLActiveLevel::High);
    setDB0SequentialModel(
      dffse, dffseClock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createSequentialWidthPrimitive(
    naja::NL::NLLibrary* rootLibrary,
    const char* prefix,
    size_t width,
    const char* asyncControlName,
    bool enableControl,
    naja::NL::SNLDesignModeling::SNLTermRole asyncControlRole =
      naja::NL::SNLDesignModeling::SNLTermRole::Other,
    naja::NL::SNLDesignModeling::SNLActiveLevel asyncControlLevel =
      naja::NL::SNLDesignModeling::SNLActiveLevel::NA,
    bool invertedClock = false) {
    using namespace naja::NL;
    auto seq = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(width),
      SNLDesign::Type::Primitive,
      NLName(getWidthInternalName(prefix, width)));
    SNLParameter::create(
      seq, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
    addDFFInitParameter(seq, width);
    auto clock = SNLScalarTerm::create(seq, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto data = SNLBusTerm::create(
      seq, Term1ID, SNLTerm::Direction::Input, static_cast<NLID::Bit>(width - 1), 0, NLName("D"));
    SNLScalarTerm* enable = nullptr;
    if (enableControl) {
      enable = SNLScalarTerm::create(seq, Term2ID, SNLTerm::Direction::Input, NLName("E"));
    }
    SNLScalarTerm* asyncControl = nullptr;
    if (asyncControlName) {
      asyncControl = SNLScalarTerm::create(
        seq,
        enableControl ? Term3ID : Term2ID,
        SNLTerm::Direction::Input,
        NLName(asyncControlName));
    }
    auto output = SNLBusTerm::create(
      seq,
      enableControl && asyncControlName ? Term4ID :
        (enableControl || asyncControlName ? Term3ID : Term2ID),
      SNLTerm::Direction::Output,
      static_cast<NLID::Bit>(width - 1),
      0,
      NLName("Q"));

    auto dataBits = collectBitTerms(*data);
    auto outputBits = collectBitTerms(*output);
    SNLDesignModeling::BitTerms clockInputs = dataBits;
    if (enable) {
      clockInputs.push_back(enable);
    }
    if (asyncControl) {
      clockInputs.push_back(asyncControl);
    }
    SNLDesignModeling::addClockToOutputsArcs(clock, outputBits);
    SNLDesignModeling::addInputsToClockArcs(clockInputs, clock);
    SNLDesignModeling::setTermRole(clock, SNLDesignModeling::SNLTermRole::Clock);
    for (auto* term : dataBits) {
      SNLDesignModeling::setTermRole(term, SNLDesignModeling::SNLTermRole::DataInput);
    }
    for (auto* term : outputBits) {
      SNLDesignModeling::setTermRole(term, SNLDesignModeling::SNLTermRole::DataOutput);
    }
    if (enable) {
      SNLDesignModeling::setTermRole(enable, SNLDesignModeling::SNLTermRole::Enable);
    }
    if (asyncControl) {
      SNLDesignModeling::setTermRole(asyncControl, asyncControlRole, asyncControlLevel);
    }
    setDB0SequentialModel(
      seq,
      clock,
      SNLDesignModeling::SequentialModel::Kind::FlipFlop,
      invertedClock);
  }

  void createSyncDFFPrimitive(
    naja::NL::NLLibrary* rootLibrary,
    const char* name,
    const char* controlName,
    bool enableControl,
    naja::NL::SNLDesignModeling::SNLTermRole controlRole,
    naja::NL::SNLDesignModeling::SNLActiveLevel controlLevel) {
    using namespace naja::NL;
    auto seq = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(ScalarPrimitiveDesignID),
      SNLDesign::Type::Primitive,
      NLName(name));
    SNLParameter::create(seq, NLName("WIDTH"), SNLParameter::Type::Decimal, "1");
    addDFFInitParameter(seq, 1);
    auto clock = SNLScalarTerm::create(seq, Term0ID, SNLTerm::Direction::Input, NLName("C"));
    auto data = SNLScalarTerm::create(seq, Term1ID, SNLTerm::Direction::Input, NLName("D"));
    SNLScalarTerm* enable = nullptr;
    if (enableControl) {
      enable = SNLScalarTerm::create(seq, Term2ID, SNLTerm::Direction::Input, NLName("E"));
    }
    auto control = SNLScalarTerm::create(
      seq,
      enableControl ? Term3ID : Term2ID,
      SNLTerm::Direction::Input,
      NLName(controlName));
    auto output = SNLScalarTerm::create(
      seq,
      enableControl ? Term4ID : Term3ID,
      SNLTerm::Direction::Output,
      NLName("Q"));
    SNLDesignModeling::BitTerms clockInputs {data, control};
    if (enable) {
      clockInputs.push_back(enable);
    }
    SNLDesignModeling::addClockToOutputsArcs(clock, {output});
    SNLDesignModeling::addInputsToClockArcs(clockInputs, clock);
    SNLDesignModeling::setTermRole(clock, SNLDesignModeling::SNLTermRole::Clock);
    SNLDesignModeling::setTermRole(data, SNLDesignModeling::SNLTermRole::DataInput);
    SNLDesignModeling::setTermRole(output, SNLDesignModeling::SNLTermRole::DataOutput);
    if (enable) {
      SNLDesignModeling::setTermRole(enable, SNLDesignModeling::SNLTermRole::Enable);
    }
    SNLDesignModeling::setTermRole(control, controlRole, controlLevel);
    setDB0SequentialModel(
      seq, clock, SNLDesignModeling::SequentialModel::Kind::FlipFlop);
  }

  void createSequentialWidthPrimitive(
    naja::NL::NLLibrary* rootLibrary,
    const char* prefix,
    size_t width,
    const char* latchEnableName) {
    using namespace naja::NL;
    auto seq = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(width),
      SNLDesign::Type::Primitive,
      NLName(getWidthInternalName(prefix, width)));
    SNLParameter::create(
      seq, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
    auto enable = SNLScalarTerm::create(seq, Term0ID, SNLTerm::Direction::Input, NLName(latchEnableName));
    auto data = SNLBusTerm::create(
      seq, Term1ID, SNLTerm::Direction::Input, static_cast<NLID::Bit>(width - 1), 0, NLName("D"));
    auto output = SNLBusTerm::create(
      seq, Term2ID, SNLTerm::Direction::Output, static_cast<NLID::Bit>(width - 1), 0, NLName("Q"));
    auto dataBits = collectBitTerms(*data);
    auto outputBits = collectBitTerms(*output);
    SNLDesignModeling::addClockToOutputsArcs(enable, outputBits);
    SNLDesignModeling::addInputsToClockArcs(dataBits, enable);
    SNLDesignModeling::setTermRole(enable, SNLDesignModeling::SNLTermRole::Enable);
    for (auto* term : dataBits) {
      SNLDesignModeling::setTermRole(term, SNLDesignModeling::SNLTermRole::DataInput);
    }
    for (auto* term : outputBits) {
      SNLDesignModeling::setTermRole(term, SNLDesignModeling::SNLTermRole::DataOutput);
    }
    setDB0SequentialModel(
      seq, enable, SNLDesignModeling::SequentialModel::Kind::Latch);
  }

  void createMux2Primitive(naja::NL::NLLibrary* rootLibrary, size_t width) {
    using namespace naja::NL;
    auto mux2 = SNLDesign::create(
      rootLibrary,
      NLID::DesignID(width),
      SNLDesign::Type::Primitive,
      NLName(getMux2InternalName(width)));
    SNLParameter::create(
      mux2, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
    auto inA = SNLBusTerm::create(
      mux2, Term0ID, SNLTerm::Direction::Input, static_cast<NLID::Bit>(width - 1), 0, NLName("A"));
    auto inB = SNLBusTerm::create(
      mux2, Term1ID, SNLTerm::Direction::Input, static_cast<NLID::Bit>(width - 1), 0, NLName("B"));
    auto sel = SNLScalarTerm::create(mux2, Term2ID, SNLTerm::Direction::Input, NLName("S"));
    auto out = SNLBusTerm::create(
      mux2, Term3ID, SNLTerm::Direction::Output, static_cast<NLID::Bit>(width - 1), 0, NLName("Y"));

    std::vector<SNLTruthTable> truthTables(width, getMux2TruthTable());

    for (size_t bit = 0; bit < width; ++bit) {
      auto* inABit = inA->getBit(static_cast<NLID::Bit>(bit));
      auto* inBBit = inB->getBit(static_cast<NLID::Bit>(bit));
      auto* outBit = out->getBit(static_cast<NLID::Bit>(bit));
      SNLDesignModeling::BitTerms inputs;
      inputs.push_back(inABit);
      inputs.push_back(inBBit);
      inputs.push_back(sel);
      SNLDesignModeling::BitTerms outputs;
      outputs.push_back(outBit);
      SNLDesignModeling::addCombinatorialArcs(inputs, outputs);
    }
    SNLDesignModeling::setTruthTables(mux2, truthTables);
  }

  void createTableSelectPrimitive(
    naja::NL::NLLibrary* tableSelectLibrary,
    const naja::NL::NLDB0::TableSelectSignature& signature) {
    using namespace naja::NL;
    auto tableSelect = SNLDesign::create(
      tableSelectLibrary,
      SNLDesign::Type::Primitive,
      NLName(getTableSelectInternalName(signature)));
    SNLParameter::create(
      tableSelect, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(signature.width));
    SNLParameter::create(
      tableSelect, NLName("DEPTH"), SNLParameter::Type::Decimal, std::to_string(signature.depth));
    SNLParameter::create(
      tableSelect, NLName("ABITS"), SNLParameter::Type::Decimal, std::to_string(signature.abits));

    auto* data = SNLBusTerm::create(
      tableSelect,
      Term0ID,
      SNLTerm::Direction::Input,
      static_cast<NLID::Bit>(signature.width * signature.depth - 1),
      0,
      NLName("DATA"));
    auto* addr = SNLBusTerm::create(
      tableSelect,
      Term1ID,
      SNLTerm::Direction::Input,
      static_cast<NLID::Bit>(signature.abits - 1),
      0,
      NLName("ADDR"));
    auto* out = SNLBusTerm::create(
      tableSelect,
      Term2ID,
      SNLTerm::Direction::Output,
      static_cast<NLID::Bit>(signature.width - 1),
      0,
      NLName("Y"));

    auto addrBits = collectBitTerms(*addr);
    for (size_t bit = 0; bit < signature.width; ++bit) {
      SNLDesignModeling::BitTerms inputs = addrBits;
      for (size_t row = 0; row < signature.depth; ++row) {
        inputs.push_back(data->getBit(static_cast<NLID::Bit>(row * signature.width + bit)));
      }
      SNLDesignModeling::addCombinatorialArcs(
        inputs,
        {out->getBit(static_cast<NLID::Bit>(bit))});
    }
  }

  size_t getMemoryDecimalParameter(const naja::NL::SNLDesign* design, const char* name) {
    auto* parameter = design ? design->getParameter(naja::NL::NLName(name)) : nullptr;
    if (!parameter) {
      throw naja::NL::NLException(
          std::string("NLDB0 memory primitive is missing parameter ") + name);
    }
    return static_cast<size_t>(std::stoull(parameter->getValue()));
  }

  size_t getMemoryDecimalParameter(const naja::NL::SNLInstance* instance, const char* name) {
    if (!instance) {
      throw naja::NL::NLException("NLDB0::getMemorySignature: null instance"); // LCOV_EXCL_LINE
    }
    if (auto* instParameter = instance->getInstParameter(naja::NL::NLName(name))) {
      return static_cast<size_t>(std::stoull(instParameter->getValue()));
    }
    return getMemoryDecimalParameter(instance->getModel(), name);
  }

  size_t getDivModDecimalParameter(const naja::NL::SNLDesign* design, const char* name) {
    auto* parameter = design ? design->getParameter(naja::NL::NLName(name)) : nullptr;
    if (!parameter) {
      throw naja::NL::NLException(
          std::string("NLDB0 divmod primitive is missing parameter ") + name);
    }
    return static_cast<size_t>(std::stoull(parameter->getValue()));
  }

  size_t getDivModDecimalParameter(const naja::NL::SNLInstance* instance, const char* name) {
    if (!instance) {
      throw naja::NL::NLException("NLDB0::getDivModSignature: null instance"); // LCOV_EXCL_LINE
    }
    if (auto* instParameter = instance->getInstParameter(naja::NL::NLName(name))) {
      return static_cast<size_t>(std::stoull(instParameter->getValue()));
    }
    return getDivModDecimalParameter(instance->getModel(), name);
  }

  naja::NL::NLDB0::MemoryResetMode getMemoryResetMode(bool resetEnable,
                                                      bool resetAsync,
                                                      bool resetActiveLow) {
    if (resetEnable == 0) {
      return naja::NL::NLDB0::MemoryResetMode::None;
    }
    if (resetAsync != 0) {
      return resetActiveLow != 0 ? naja::NL::NLDB0::MemoryResetMode::AsyncLow
                                 : naja::NL::NLDB0::MemoryResetMode::AsyncHigh;
    }
    return resetActiveLow != 0 ? naja::NL::NLDB0::MemoryResetMode::SyncLow
                               : naja::NL::NLDB0::MemoryResetMode::SyncHigh;
  }

  naja::NL::NLLibrary* getMemoryLibrary() {
    auto* rootLibrary = naja::NL::NLDB0::getDB0RootLibrary();
    if (!rootLibrary) {
      return nullptr;
    }
    return rootLibrary->getLibrary(naja::NL::NLName(MemoryLibraryName));
  }

  naja::NL::NLLibrary* getOrCreateMemoryLibrary() {
    if (auto* existing = getMemoryLibrary()) {
      return existing;
    }
    auto* rootLibrary = naja::NL::NLDB0::getDB0RootLibrary();
    if (!rootLibrary) {
      return nullptr;
    }
    return naja::NL::NLLibrary::create(
        rootLibrary,
        MemoryLibraryID,
        naja::NL::NLLibrary::Type::Primitives,
        naja::NL::NLName(MemoryLibraryName));
  }

  naja::NL::NLLibrary* getTableSelectLibrary() {
    return getPrimitiveLibrary(TableSelectLibraryID);
  }

  naja::NL::NLLibrary* getOrCreateTableSelectLibrary() {
    if (auto* existing = getTableSelectLibrary()) {
      return existing;
    }
    return getOrCreatePrimitiveLibrary(TableSelectLibraryID, TableSelectName);
  }

  size_t getDecimalParameter(
      const naja::NL::NLDB0::PrimitiveParameters& parameters, const char* name) {
    auto it = parameters.find(name);
    if (it == parameters.end()) {
      throw naja::NL::NLException(
          std::string("NLDB0::getOrCreatePrimitive: missing parameter ") + name);
    }
    return static_cast<size_t>(std::stoull(it->second));
  }

  bool parseBooleanParameter(const std::string& value, const char* name) {
    if (value == "0") return false;
    if (value == "1") return true;
    throw naja::NL::NLException(
        std::string("NLDB0: invalid boolean parameter ") + name);
  }

  bool getBooleanParameter(
      const naja::NL::NLDB0::PrimitiveParameters& parameters, const char* name) {
    auto it = parameters.find(name);
    if (it == parameters.end()) {
      throw naja::NL::NLException(
          std::string("NLDB0::getOrCreatePrimitive: missing parameter ") + name);
    }
    return parseBooleanParameter(it->second, name);
  }

  bool getBooleanParameter(const naja::NL::SNLDesign* design, const char* name) {
    auto* parameter = design ? design->getParameter(naja::NL::NLName(name)) : nullptr;
    if (!parameter) {
      throw naja::NL::NLException(std::string("NLDB0: missing boolean parameter ") + name);
    }
    return parseBooleanParameter(parameter->getValue(), name);
  }

  bool getBooleanParameter(const naja::NL::SNLInstance* instance, const char* name) {
    if (instance) {
      if (auto* parameter = instance->getInstParameter(naja::NL::NLName(name))) {
        return parseBooleanParameter(parameter->getValue(), name);
      }
    }
    return getBooleanParameter(instance ? instance->getModel() : nullptr, name);
  }

  naja::NL::NLDB0::MemorySignature memorySignatureFromParameters(
      const naja::NL::NLDB0::PrimitiveParameters& parameters) {
    naja::NL::NLDB0::MemorySignature signature;
    signature.width = getDecimalParameter(parameters, "WIDTH");
    signature.depth = getDecimalParameter(parameters, "DEPTH");
    signature.abits = getDecimalParameter(parameters, "ABITS");
    signature.readPorts = getDecimalParameter(parameters, "RD_PORTS");
    signature.writePorts = getDecimalParameter(parameters, "WR_PORTS");
    signature.independentWriteClocks = parameters.contains("MULTI_CLOCK") &&
      getBooleanParameter(parameters, "MULTI_CLOCK");
    signature.resetMode = getMemoryResetMode(
        getBooleanParameter(parameters, "RST_ENABLE"),
        getBooleanParameter(parameters, "RST_ASYNC"),
        getBooleanParameter(parameters, "RST_ACTIVE_LOW"));
    if (auto config = parameters.find("RD_CONFIG"); config != parameters.end())
      parseMemoryReadConfigs(signature, config->second);
    return signature;
  }

  naja::NL::NLDB0::TableSelectSignature tableSelectSignatureFromParameters(
      const naja::NL::NLDB0::PrimitiveParameters& parameters) {
    naja::NL::NLDB0::TableSelectSignature signature;
    signature.width = getDecimalParameter(parameters, "WIDTH");
    signature.depth = getDecimalParameter(parameters, "DEPTH");
    signature.abits = getDecimalParameter(parameters, "ABITS");
    return signature;
  }

}

namespace naja::NL {

NLDB0::GateType::GateType(const GateTypeEnum& typeEnum):
  gateTypeEnum_(typeEnum) 
{}

NLDB0::GateType::GateType(const std::string& name):
  gateTypeEnum_(GateType::Unknown) {
  if (name == "and") {
    gateTypeEnum_ = GateType::And;
  } else if (name == "nand") {
    gateTypeEnum_ = GateType::Nand;
  } else if (name == "or") {
    gateTypeEnum_ = GateType::Or;
  } else if (name == "nor") {
    gateTypeEnum_ = GateType::Nor;
  } else if (name == "xor") {
    gateTypeEnum_ = GateType::Xor;
  } else if (name == "xnor") {
    gateTypeEnum_ = GateType::Xnor;
  } else if (name == "buf") {
    gateTypeEnum_ = GateType::Buf;
  } else if (name == "not") {
    gateTypeEnum_ = GateType::Not;
  }
}

bool NLDB0::GateType::isNInput() const {
  return gateTypeEnum_ == GateType::And
    or gateTypeEnum_ == GateType::Nand
    or gateTypeEnum_ == GateType::Or
    or gateTypeEnum_ == GateType::Nor
    or gateTypeEnum_ == GateType::Xor
    or gateTypeEnum_ == GateType::Xnor;
}

bool NLDB0::GateType::isNOutput() const {
  return gateTypeEnum_ == GateType::Buf
    or gateTypeEnum_ == GateType::Not;
}

std::string NLDB0::GateType::getString() const {
  switch (gateTypeEnum_) {
    case GateType::And:
      return "and";
    case GateType::Nand:
      return "nand";
    case GateType::Or:
      return "or";
    case GateType::Nor:
      return "nor";
    case GateType::Xor:
      return "xor";
    case GateType::Xnor:
      return "xnor";
    case GateType::Buf:
      return "buf";
    case GateType::Not:
      return "not";
    case GateType::Unknown:
      return "UNKNOWN";
  }
  return "Bug"; //LCOV_EXCL_LINE
}

std::string NLDB0::formatBitVectorValue(
  size_t width,
  std::string_view msbToLsbDigits,
  bool isSigned) {
  if (width == 0 || msbToLsbDigits.size() != width) {
    throw NLException("NLDB0::formatBitVectorValue: invalid width");
  }
  std::ostringstream literal;
  literal << width << (isSigned ? "'sb" : "'b");
  for (char digit : msbToLsbDigits) {
    const char normalized = static_cast<char>(
      std::tolower(static_cast<unsigned char>(digit)));
    if (normalized != '0' && normalized != '1' &&
        normalized != 'x' && normalized != 'z') {
      throw NLException("NLDB0::formatBitVectorValue: invalid digit");
    }
    literal << normalized;
  }
  return literal.str();
}

std::string NLDB0::formatDFFInitValue(
  size_t width,
  std::string_view msbToLsbDigits) {
  return formatBitVectorValue(width, msbToLsbDigits);
}

std::string NLDB0::getUndefinedDFFInitValue(size_t width) {
  return formatDFFInitValue(width, std::string(width, 'x'));
}

NLDB* NLDB0::create(NLUniverse* universe) {
  NLDB* db = NLDB::create(universe);
  assert(db->getID() == 0);

  auto rootLibrary =
    NLLibrary::create(db, RootLibraryID, NLLibrary::Type::Primitives, NLName(RootLibraryName));

  auto assignLibrary =
    NLLibrary::create(rootLibrary, AssignLibraryID, NLLibrary::Type::Primitives, NLName(AssignName));
  auto mux2Library =
    NLLibrary::create(rootLibrary, Mux2LibraryID, NLLibrary::Type::Primitives, NLName(Mux2Name));
  NLLibrary::create(
    rootLibrary, TableSelectLibraryID, NLLibrary::Type::Primitives, NLName(TableSelectName));
  auto divModLibrary =
    NLLibrary::create(rootLibrary, DivModLibraryID, NLLibrary::Type::Primitives, NLName(DivModLibraryName));
  NLLibrary::create(
    divModLibrary, DivModUnsignedLibraryID, NLLibrary::Type::Primitives, NLName(DivModUnsignedLibraryName));
  NLLibrary::create(
    divModLibrary, DivModSignedLibraryID, NLLibrary::Type::Primitives, NLName(DivModSignedLibraryName));
  auto dlatchLibrary =
    NLLibrary::create(rootLibrary, DLatchLibraryID, NLLibrary::Type::Primitives, NLName(DLatchName));
  auto dffLibrary =
    NLLibrary::create(rootLibrary, DFFLibraryID, NLLibrary::Type::Primitives, NLName(DFFName));
  auto dffnLibrary =
    NLLibrary::create(rootLibrary, DFFNLibraryID, NLLibrary::Type::Primitives, NLName(DFFNName));
  auto dffrnLibrary =
    NLLibrary::create(rootLibrary, DFFRNLibraryID, NLLibrary::Type::Primitives, NLName(DFFRNName));
  auto dffrLibrary =
    NLLibrary::create(rootLibrary, DFFRLibraryID, NLLibrary::Type::Primitives, NLName(DFFRName));
  auto dffsLibrary =
    NLLibrary::create(rootLibrary, DFFSLibraryID, NLLibrary::Type::Primitives, NLName(DFFSName));
  auto dffeLibrary =
    NLLibrary::create(rootLibrary, DFFELibraryID, NLLibrary::Type::Primitives, NLName(DFFEName));
  auto dffreLibrary =
    NLLibrary::create(rootLibrary, DFFRELibraryID, NLLibrary::Type::Primitives, NLName(DFFREName));
  auto dffseLibrary =
    NLLibrary::create(rootLibrary, DFFSELibraryID, NLLibrary::Type::Primitives, NLName(DFFSEName));
  auto dffsrLibrary =
    NLLibrary::create(rootLibrary, DFFSRLibraryID, NLLibrary::Type::Primitives, NLName(DFFSRName));
  auto dffsrnLibrary =
    NLLibrary::create(rootLibrary, DFFSRNLibraryID, NLLibrary::Type::Primitives, NLName(DFFSRNName));
  auto dffssLibrary =
    NLLibrary::create(rootLibrary, DFFSSLibraryID, NLLibrary::Type::Primitives, NLName(DFFSSName));
  auto dffssnLibrary =
    NLLibrary::create(rootLibrary, DFFSSNLibraryID, NLLibrary::Type::Primitives, NLName(DFFSSNName));
  auto dffsreLibrary =
    NLLibrary::create(rootLibrary, DFFSRELibraryID, NLLibrary::Type::Primitives, NLName(DFFSREName));
  auto dffsrneLibrary =
    NLLibrary::create(rootLibrary, DFFSRNELibraryID, NLLibrary::Type::Primitives, NLName(DFFSRNEName));
  auto dffsseLibrary =
    NLLibrary::create(rootLibrary, DFFSSELibraryID, NLLibrary::Type::Primitives, NLName(DFFSSEName));
  auto dffssneLibrary =
    NLLibrary::create(rootLibrary, DFFSSNELibraryID, NLLibrary::Type::Primitives, NLName(DFFSSNEName));

  createAssignPrimitive(assignLibrary);
  createFAPrimitive(rootLibrary);
  createMux2Primitive(mux2Library, 1);
  createDFFPrimitive(dffLibrary);
  createDLatchPrimitive(dlatchLibrary);
  createDFFNPrimitive(dffnLibrary);
  createDFFRNPrimitive(dffrnLibrary);
  createDFFRPrimitive(dffrLibrary);
  createDFFSPrimitive(dffsLibrary);
  createDFFEPrimitive(dffeLibrary);
  createDFFREPrimitive(dffreLibrary);
  createDFFSEPrimitive(dffseLibrary);
  createSyncDFFPrimitive(
    dffsrLibrary, DFFSRName, "R", false,
    SNLDesignModeling::SNLTermRole::SyncReset,
    SNLDesignModeling::SNLActiveLevel::High);
  createSyncDFFPrimitive(
    dffsrnLibrary, DFFSRNName, "RN", false,
    SNLDesignModeling::SNLTermRole::SyncReset,
    SNLDesignModeling::SNLActiveLevel::Low);
  createSyncDFFPrimitive(
    dffssLibrary, DFFSSName, "S", false,
    SNLDesignModeling::SNLTermRole::SyncSet,
    SNLDesignModeling::SNLActiveLevel::High);
  createSyncDFFPrimitive(
    dffssnLibrary, DFFSSNName, "SN", false,
    SNLDesignModeling::SNLTermRole::SyncSet,
    SNLDesignModeling::SNLActiveLevel::Low);
  createSyncDFFPrimitive(
    dffsreLibrary, DFFSREName, "R", true,
    SNLDesignModeling::SNLTermRole::SyncReset,
    SNLDesignModeling::SNLActiveLevel::High);
  createSyncDFFPrimitive(
    dffsrneLibrary, DFFSRNEName, "RN", true,
    SNLDesignModeling::SNLTermRole::SyncReset,
    SNLDesignModeling::SNLActiveLevel::Low);
  createSyncDFFPrimitive(
    dffsseLibrary, DFFSSEName, "S", true,
    SNLDesignModeling::SNLTermRole::SyncSet,
    SNLDesignModeling::SNLActiveLevel::High);
  createSyncDFFPrimitive(
    dffssneLibrary, DFFSSNEName, "SN", true,
    SNLDesignModeling::SNLTermRole::SyncSet,
    SNLDesignModeling::SNLActiveLevel::Low);

  return db;
}

NLDB* NLDB0::getDB0() {
  return NLUniverse::getDB0();
}

bool NLDB0::isDB0(const NLDB* db) {
  return db and db == getDB0();
}

NLLibrary* NLDB0::getDB0RootLibrary() {
  return getRootLibraryByID();
}

bool NLDB0::isDB0Library(const NLLibrary* library) {
  auto topLibrary = getDB0RootLibrary();
  if (!library || !topLibrary) {
    return false;
  }
  if (library == topLibrary) {
    return true;
  }
  if (library->isRoot()) {
    return false;
  }
  return isDB0Library(library->getParentLibrary());
}

bool NLDB0::isDB0Primitive(const SNLDesign* design) {
  return design and isDB0Library(design->getLibrary());
}

bool NLDB0::isMemory(const SNLDesign* design) {
  return design && design->isPrimitive() && design->getLibrary() == getMemoryLibrary();
}

NLDB0::MemorySignature NLDB0::getMemorySignature(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemorySignature: design is not a memory primitive");
  }
  MemorySignature signature;
  signature.width = getMemoryDecimalParameter(design, "WIDTH");
  signature.depth = getMemoryDecimalParameter(design, "DEPTH");
  signature.abits = getMemoryDecimalParameter(design, "ABITS");
  signature.readPorts = getMemoryDecimalParameter(design, "RD_PORTS");
  signature.writePorts = getMemoryDecimalParameter(design, "WR_PORTS");
  signature.independentWriteClocks = design->getParameter(NLName("MULTI_CLOCK")) &&
    getBooleanParameter(design, "MULTI_CLOCK");
  signature.resetMode = getMemoryResetMode(
      getBooleanParameter(design, "RST_ENABLE"),
      getBooleanParameter(design, "RST_ASYNC"),
      getBooleanParameter(design, "RST_ACTIVE_LOW"));
  if (auto* config = design->getParameter(NLName("RD_CONFIG")))
    parseMemoryReadConfigs(signature, config->getValue());
  return signature;
}

NLDB0::MemorySignature NLDB0::getMemorySignature(const SNLInstance* instance) {
  if (!instance || !isMemory(instance->getModel())) {
    throw NLException("NLDB0::getMemorySignature: instance is not a memory primitive");
  }
  MemorySignature signature;
  signature.width = getMemoryDecimalParameter(instance, "WIDTH");
  signature.depth = getMemoryDecimalParameter(instance, "DEPTH");
  signature.abits = getMemoryDecimalParameter(instance, "ABITS");
  signature.readPorts = getMemoryDecimalParameter(instance, "RD_PORTS");
  signature.writePorts = getMemoryDecimalParameter(instance, "WR_PORTS");
  signature.independentWriteClocks = instance->getModel()->getParameter(NLName("MULTI_CLOCK")) &&
    getBooleanParameter(instance, "MULTI_CLOCK");
  signature.resetMode = getMemoryResetMode(
      getBooleanParameter(instance, "RST_ENABLE"),
      getBooleanParameter(instance, "RST_ASYNC"),
      getBooleanParameter(instance, "RST_ACTIVE_LOW"));
  if (auto* config = instance->getModel()->getParameter(NLName("RD_CONFIG"))) {
    if (auto* override = instance->getInstParameter(NLName("RD_CONFIG"));
        override && override->getValue() != config->getValue())
      throw NLException("Memory RD_CONFIG is structural and cannot be overridden");
    parseMemoryReadConfigs(signature, config->getValue());
  }
  return signature;
}

SNLScalarTerm* NLDB0::getMemoryClock(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryClock: design is not a memory primitive");
  }
  return design->getScalarTerm(NLName("CLK"));
}

SNLScalarTerm* NLDB0::getMemoryReset(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryReset: design is not a memory primitive");
  }
  return design->getScalarTerm(NLName("RST"));
}

SNLBusTerm* NLDB0::getMemoryReadAddress(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryReadAddress: design is not a memory primitive");
  }
  return design->getBusTerm(NLName("RADDR"));
}

SNLBusTerm* NLDB0::getMemoryReadData(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryReadData: design is not a memory primitive");
  }
  return design->getBusTerm(NLName("RDATA"));
}

SNLBusTerm* NLDB0::getMemoryWriteAddress(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryWriteAddress: design is not a memory primitive");
  }
  return design->getBusTerm(NLName("WADDR"));
}

SNLBusTerm* NLDB0::getMemoryWriteData(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryWriteData: design is not a memory primitive");
  }
  return design->getBusTerm(NLName("WDATA"));
}

SNLBusTerm* NLDB0::getMemoryWriteEnable(const SNLDesign* design) {
  if (!isMemory(design)) {
    throw NLException("NLDB0::getMemoryWriteEnable: design is not a memory primitive");
  }
  return design->getBusTerm(NLName("WE"));
}

bool NLDB0::isMultiply(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(MultiplyLibraryID);
}

size_t NLDB0::getMultiplyWidth(const SNLDesign* design) {
  if (!isMultiply(design)) {
    throw NLException("NLDB0::getMultiplyWidth: design is not a multiply primitive");
  }
  return getMemoryDecimalParameter(design, "WIDTH");
}

size_t NLDB0::getMultiplyWidth(const SNLInstance* instance) {
  if (!instance || !isMultiply(instance->getModel())) {
    throw NLException("NLDB0::getMultiplyWidth: instance is not a multiply primitive");
  }
  const auto width = getMultiplyWidth(instance->getModel());
  if (auto* parameter = instance->getInstParameter(NLName("WIDTH"));
      parameter && parameter->getValue() != std::to_string(width)) {
    throw NLException("NLDB0::getMultiplyWidth: instance width differs from its model");
  }
  return width;
}

SNLBusTerm* NLDB0::getMultiplyInputA(const SNLDesign* design) {
  getMultiplyWidth(design);
  return design->getBusTerm(Term0ID);
}

SNLBusTerm* NLDB0::getMultiplyInputB(const SNLDesign* design) {
  getMultiplyWidth(design);
  return design->getBusTerm(Term1ID);
}

SNLBusTerm* NLDB0::getMultiplyOutput(const SNLDesign* design) {
  getMultiplyWidth(design);
  return design->getBusTerm(Term2ID);
}

SNLDesign* NLDB0::getOrCreateMultiply(size_t width) {
  if (!width || width - 1 > static_cast<size_t>(std::numeric_limits<NLID::Bit>::max()) ||
      width > static_cast<size_t>(std::numeric_limits<NLID::DesignID>::max())) {
    throw NLException("NLDB0::getOrCreateMultiply: invalid multiply width");
  }
  auto* library = getOrCreatePrimitiveLibrary(MultiplyLibraryID, "naja_mul");
  if (!library) return nullptr;
  const auto id = static_cast<NLID::DesignID>(width);
  if (auto* existing = library->getSNLDesign(id)) return existing;
  auto* model = SNLDesign::create(library, id, SNLDesign::Type::Primitive,
      NLName("naja_mul__w" + std::to_string(width)));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal,
      std::to_string(width));
  auto* a = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input,
      width - 1, 0, NLName("A"));
  auto* b = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input,
      width - 1, 0, NLName("B"));
  auto* y = SNLBusTerm::create(model, Term2ID, SNLTerm::Direction::Output,
      width - 1, 0, NLName("Y"));
  auto inputs = collectBitTerms(*a);
  const auto bBits = collectBitTerms(*b);
  inputs.insert(inputs.end(), bBits.begin(), bBits.end());
  SNLDesignModeling::addCombinatorialArcs(inputs, collectBitTerms(*y));
  return model;
}

bool NLDB0::isCompare(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      (design->getLibrary() == getPrimitiveLibrary(EqualLibraryID) ||
       design->getLibrary() == getPrimitiveLibrary(LessUnsignedLibraryID) ||
       design->getLibrary() == getPrimitiveLibrary(LessSignedLibraryID));
}

bool NLDB0::isEquality(const SNLDesign* design) {
  return isCompare(design) && design->getLibrary()->getID() == EqualLibraryID;
}

bool NLDB0::isSignedCompare(const SNLDesign* design) {
  return isCompare(design) && design->getLibrary()->getID() == LessSignedLibraryID;
}

size_t NLDB0::getCompareWidth(const SNLDesign* design) {
  if (!isCompare(design)) throw NLException("Design is not a comparison primitive");
  return getMemoryDecimalParameter(design, "WIDTH");
}

size_t NLDB0::getCompareWidth(const SNLInstance* instance) {
  if (!instance || !isCompare(instance->getModel()))
    throw NLException("Instance is not a comparison primitive");
  const auto* model = instance->getModel();
  const auto width = getCompareWidth(model);
  for (const auto* name : {"WIDTH", "SIGNED"}) {
    if (auto* parameter = instance->getInstParameter(NLName(name));
        parameter && (!model->getParameter(NLName(name)) ||
            parameter->getValue() != model->getParameter(NLName(name))->getValue()))
      throw NLException("Comparison instance parameters differ from its model");
  }
  return width;
}

SNLBusTerm* NLDB0::getCompareInputA(const SNLDesign* design) {
  getCompareWidth(design);
  return design->getBusTerm(Term0ID);
}

SNLBusTerm* NLDB0::getCompareInputB(const SNLDesign* design) {
  getCompareWidth(design);
  return design->getBusTerm(Term1ID);
}

SNLScalarTerm* NLDB0::getCompareOutput(const SNLDesign* design) {
  getCompareWidth(design);
  return design->getScalarTerm(Term2ID);
}

SNLDesign* NLDB0::getOrCreateCompare(size_t width, bool equality, bool isSigned) {
  if (!width || width - 1 > static_cast<size_t>(std::numeric_limits<NLID::Bit>::max()) ||
      width > static_cast<size_t>(std::numeric_limits<NLID::DesignID>::max()))
    throw NLException("Invalid comparison width");
  if (equality && isSigned) throw NLException("Equality has no signed variant");
  const auto name = equality ? "naja_eq" : "naja_lt";
  const auto family = equality ? EqualLibraryID : isSigned ? LessSignedLibraryID : LessUnsignedLibraryID;
  auto* library = getOrCreatePrimitiveLibrary(family,
      equality ? name : isSigned ? "naja_lt_signed" : "naja_lt_unsigned");
  if (!library) return nullptr;
  const auto id = static_cast<NLID::DesignID>(width);
  if (auto* existing = library->getSNLDesign(id)) return existing;
  auto* model = SNLDesign::create(library, id, SNLDesign::Type::Primitive,
      NLName(std::string(name) + "__w" + std::to_string(width) + (isSigned ? "_s" : "")));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
  if (!equality)
    SNLParameter::create(model, NLName("SIGNED"), SNLParameter::Type::Decimal, isSigned ? "1" : "0");
  auto* a = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input, width - 1, 0, NLName("A"));
  auto* b = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input, width - 1, 0, NLName("B"));
  auto* y = SNLScalarTerm::create(model, Term2ID, SNLTerm::Direction::Output, NLName("Y"));
  auto inputs = collectBitTerms(*a);
  const auto bBits = collectBitTerms(*b);
  inputs.insert(inputs.end(), bBits.begin(), bBits.end());
  SNLDesignModeling::addCombinatorialArcs(inputs, {y});
  return model;
}

bool NLDB0::isAddSub(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      (design->getLibrary() == getPrimitiveLibrary(AddLibraryID) ||
       design->getLibrary() == getPrimitiveLibrary(SubtractLibraryID));
}

bool NLDB0::isSubtract(const SNLDesign* design) {
  return isAddSub(design) && design->getLibrary()->getID() == SubtractLibraryID;
}

size_t NLDB0::getAddSubWidth(const SNLDesign* design) {
  if (!isAddSub(design)) {
    throw NLException("NLDB0::getAddSubWidth: design is not an add/subtract primitive");
  }
  return getMemoryDecimalParameter(design, "WIDTH");
}

size_t NLDB0::getAddSubWidth(const SNLInstance* instance) {
  if (!instance || !isAddSub(instance->getModel())) {
    throw NLException("NLDB0::getAddSubWidth: instance is not an add/subtract primitive");
  }
  const auto width = getAddSubWidth(instance->getModel());
  if (auto* parameter = instance->getInstParameter(NLName("WIDTH"));
      parameter && parameter->getValue() != std::to_string(width)) {
    throw NLException("NLDB0::getAddSubWidth: instance width differs from its model");
  }
  return width;
}

SNLBusTerm* NLDB0::getAddSubInputA(const SNLDesign* design) {
  getAddSubWidth(design);
  return design->getBusTerm(Term0ID);
}

SNLBusTerm* NLDB0::getAddSubInputB(const SNLDesign* design) {
  getAddSubWidth(design);
  return design->getBusTerm(Term1ID);
}

SNLBusTerm* NLDB0::getAddSubOutput(const SNLDesign* design) {
  getAddSubWidth(design);
  return design->getBusTerm(Term2ID);
}

SNLDesign* NLDB0::getOrCreateAddSub(size_t width, bool subtract) {
  if (!width || width - 1 > static_cast<size_t>(std::numeric_limits<NLID::Bit>::max()) ||
      width > static_cast<size_t>(std::numeric_limits<NLID::DesignID>::max())) {
    throw NLException("NLDB0::getOrCreateAddSub: invalid add/subtract width");
  }
  const auto name = subtract ? "naja_sub" : "naja_add";
  auto* library = getOrCreatePrimitiveLibrary(
      subtract ? SubtractLibraryID : AddLibraryID, name);
  if (!library) return nullptr;
  const auto id = static_cast<NLID::DesignID>(width);
  if (auto* existing = library->getSNLDesign(id)) return existing;
  auto* model = SNLDesign::create(library, id, SNLDesign::Type::Primitive,
      NLName(std::string(name) + "__w" + std::to_string(width)));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal,
      std::to_string(width));
  auto* a = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input,
      width - 1, 0, NLName("A"));
  auto* b = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input,
      width - 1, 0, NLName("B"));
  auto* y = SNLBusTerm::create(model, Term2ID, SNLTerm::Direction::Output,
      width - 1, 0, NLName("Y"));
  auto inputs = collectBitTerms(*a);
  const auto bBits = collectBitTerms(*b);
  inputs.insert(inputs.end(), bBits.begin(), bBits.end());
  SNLDesignModeling::addCombinatorialArcs(inputs, collectBitTerms(*y));
  return model;
}

bool NLDB0::isWordBitwiseGate(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(WordBitwiseGateLibraryID);
}

NLDB0::GateType NLDB0::getWordBitwiseGateType(const SNLDesign* design) {
  return getWordBitwiseGateSignature(design).type;
}

NLDB0::WordBitwiseGateSignature NLDB0::getWordBitwiseGateSignature(const SNLDesign* design) {
  if (!isWordBitwiseGate(design)) throw NLException("Design is not a bitwise gate primitive");
  return {GateType(GateType::GateTypeEnum(getMemoryDecimalParameter(design, "GATE_TYPE"))),
      getMemoryDecimalParameter(design, "OPERANDS"), getMemoryDecimalParameter(design, "WIDTH")};
}

NLDB0::WordBitwiseGateSignature NLDB0::getWordBitwiseGateSignature(const SNLInstance* instance) {
  if (!instance) throw NLException("Null bitwise gate instance");
  const auto signature = getWordBitwiseGateSignature(instance->getModel());
  for (const auto& [name, value] : PrimitiveParameters{
      {"GATE_TYPE", std::to_string(int(GateType::GateTypeEnum(signature.type)))},
      {"OPERANDS", std::to_string(signature.nbOperands)}, {"WIDTH", std::to_string(signature.width)}}) {
    if (auto* parameter = instance->getInstParameter(NLName(name));
        parameter && parameter->getValue() != value)
      throw NLException("Bitwise gate instance signature differs from its model");
  }
  return signature;
}

SNLBusTerm* NLDB0::getWordBitwiseGateOperand(const SNLDesign* design, size_t operand) {
  if (operand >= getWordBitwiseGateSignature(design).nbOperands)
    throw NLException("Bitwise gate operand index out of range");
  return design->getBusTerm(NLID::DesignObjectID(operand + 1));
}

SNLBusTerm* NLDB0::getWordBitwiseGateOutput(const SNLDesign* design) {
  getWordBitwiseGateSignature(design);
  return design->getBusTerm(Term0ID);
}

SNLDesign* NLDB0::getOrCreateWordBitwiseGate(const GateType& type, size_t nbOperands, size_t width) {
  const bool unary = type == GateType::Buf || type == GateType::Not;
  if ((!type.isNInput() && !unary) || (unary ? nbOperands != 1 : nbOperands < 2) ||
      !width || width - 1 > size_t(std::numeric_limits<NLID::Bit>::max()) ||
      nbOperands >= std::numeric_limits<NLID::DesignObjectID>::max() ||
      nbOperands + 1 > std::numeric_limits<NLID::DesignObjectID>::max() / width)
    throw NLException("NLDB0::getOrCreateWordBitwiseGate: invalid type, operand count or width");
  auto* library = getOrCreatePrimitiveLibrary(WordBitwiseGateLibraryID, "naja_bitwise");
  if (!library) return nullptr;
  const auto name = NLName("naja_bitwise_" + type.getString() + "__n" +
      std::to_string(nbOperands) + "_w" + std::to_string(width));
  if (auto* existing = library->getSNLDesign(name)) return existing;
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive, name);
  for (const auto& [parameter, value] : PrimitiveParameters{
      {"GATE_TYPE", std::to_string(int(GateType::GateTypeEnum(type)))},
      {"OPERANDS", std::to_string(nbOperands)}, {"WIDTH", std::to_string(width)}})
    SNLParameter::create(model, NLName(parameter), SNLParameter::Type::Decimal, value);
  auto* output = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Output,
      width - 1, 0, NLName("Y"));
  for (size_t operand = 0; operand < nbOperands; ++operand) {
    auto* input = SNLBusTerm::create(model, NLID::DesignObjectID(operand + 1),
        SNLTerm::Direction::Input, width - 1, 0, NLName("A" + std::to_string(operand)));
    for (size_t bit = 0; bit < width; ++bit)
      SNLDesignModeling::addCombinatorialArcs({input->getBit(bit)}, {output->getBit(bit)});
  }
  return model;
}

SNLTruthTable NLDB0::getWordBitwiseGateTruthTable(const SNLDesign* design, size_t flatTermID) {
  const auto signature = getWordBitwiseGateSignature(design);
  const SNLBusTermBit* output = nullptr;
  for (auto* bit : getWordBitwiseGateOutput(design)->getBusBits())
    if (bit->getOrderID() == flatTermID) { output = bit; break; }
  if (!output) throw NLException("Bitwise gate truth table requires an output bit");
  std::vector<size_t> inputs;
  for (size_t operand = 0; operand < signature.nbOperands; ++operand)
    inputs.push_back(getWordBitwiseGateOperand(design, operand)->getBit(output->getBit())->getOrderID());
  const auto deps = NLBitDependencies::encodeBits(inputs);
  switch (signature.type) {
    case GateType::Buf: return SNLTruthTable(1, 0b10, deps);
    case GateType::Not: return SNLTruthTable(1, 0b01, deps);
    case GateType::And: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::AND, deps);
    case GateType::Nand: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::NAND, deps);
    case GateType::Or: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::OR, deps);
    case GateType::Nor: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::NOR, deps);
    case GateType::Xor: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::XOR, deps);
    case GateType::Xnor: return SNLTruthTable(signature.nbOperands, SNLTruthTable::GenericType::XNOR, deps);
    default: throw NLException("Invalid bitwise gate type"); // LCOV_EXCL_LINE
  }
}

bool NLDB0::isShift(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(ShiftLibraryID);
}

NLDB0::ShiftSignature NLDB0::getShiftSignature(const SNLDesign* design) {
  if (!isShift(design)) {
    throw NLException("NLDB0::getShiftSignature: design is not a shift primitive");
  }
  return {getMemoryDecimalParameter(design, "WIDTH"),
          getMemoryDecimalParameter(design, "COUNT_WIDTH"),
          getBooleanParameter(design, "RIGHT"),
          getBooleanParameter(design, "ARITHMETIC")};
}

NLDB0::ShiftSignature NLDB0::getShiftSignature(const SNLInstance* instance) {
  if (!instance || !isShift(instance->getModel())) {
    throw NLException("NLDB0::getShiftSignature: instance is not a shift primitive");
  }
  auto signature = getShiftSignature(instance->getModel());
  // Dimensions and operation are part of the canonical model identity.
  for (const auto& [name, value] : PrimitiveParameters{
      {"WIDTH", std::to_string(signature.width)},
      {"COUNT_WIDTH", std::to_string(signature.countWidth)},
      {"RIGHT", std::to_string(signature.right)},
      {"ARITHMETIC", std::to_string(signature.arithmetic)}}) {
    if (auto* parameter = instance->getInstParameter(NLName(name));
        parameter && parameter->getValue() != value) {
      throw NLException("NLDB0::getShiftSignature: instance signature differs from its model");
    }
  }
  return signature;
}

SNLBusTerm* NLDB0::getShiftData(const SNLDesign* design) {
  getShiftSignature(design);
  return design->getBusTerm(Term0ID);
}

SNLBusTerm* NLDB0::getShiftCount(const SNLDesign* design) {
  getShiftSignature(design);
  return design->getBusTerm(Term1ID);
}

SNLBusTerm* NLDB0::getShiftOutput(const SNLDesign* design) {
  getShiftSignature(design);
  return design->getBusTerm(Term2ID);
}

SNLDesign* NLDB0::getOrCreateShift(const ShiftSignature& signature) {
  const auto maxBit = static_cast<size_t>(std::numeric_limits<NLID::Bit>::max());
  if (!signature.width || !signature.countWidth || signature.width - 1 > maxBit ||
      signature.countWidth - 1 > maxBit || (signature.arithmetic && !signature.right)) {
    throw NLException("NLDB0::getOrCreateShift: invalid shift signature");
  }
  auto* library = getOrCreatePrimitiveLibrary(ShiftLibraryID, "naja_shift");
  if (!library) return nullptr;
  const auto name = NLName("naja_shift__w" + std::to_string(signature.width) +
      "_c" + std::to_string(signature.countWidth) + "_r" + std::to_string(signature.right) +
      "_a" + std::to_string(signature.arithmetic));
  if (auto* existing = library->getSNLDesign(name)) return existing;
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive, name);
  for (const auto& [parameter, value] : PrimitiveParameters{
      {"WIDTH", std::to_string(signature.width)},
      {"COUNT_WIDTH", std::to_string(signature.countWidth)}}) {
    SNLParameter::create(model, NLName(parameter), SNLParameter::Type::Decimal, value);
  }
  for (const auto& [parameter, value] : PrimitiveParameters{
      {"RIGHT", std::to_string(signature.right)},
      {"ARITHMETIC", std::to_string(signature.arithmetic)}}) {
    SNLParameter::create(model, NLName(parameter), SNLParameter::Type::Boolean, value);
  }
  auto* data = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input,
      signature.width - 1, 0, NLName("DATA"));
  auto* count = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input,
      signature.countWidth - 1, 0, NLName("COUNT"));
  auto* output = SNLBusTerm::create(model, Term2ID, SNLTerm::Direction::Output,
      signature.width - 1, 0, NLName("Y"));
  // Conservative combinational dependencies retain all count bits, including
  // high bits which select the oversized-count fill value.
  auto inputs = collectBitTerms(*data);
  const auto countBits = collectBitTerms(*count);
  inputs.insert(inputs.end(), countBits.begin(), countBits.end());
  SNLDesignModeling::addCombinatorialArcs(inputs, collectBitTerms(*output));
  return model;
}

bool NLDB0::isVectorUpdate(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(VectorUpdateLibraryID) &&
      !design->isUnnamed() && design->getName().getString().rfind("naja_vector_update__", 0) == 0;
}

NLDB0::VectorUpdateSignature NLDB0::getVectorUpdateSignature(const SNLDesign* design) {
  if (!isVectorUpdate(design)) throw NLException("Design is not a vector update primitive");
  const auto* signedParameter = design->getParameter(NLName("SIGNED"));
  if (!signedParameter) throw NLException("Vector update primitive is missing SIGNED");
  return {getMemoryDecimalParameter(design, "WIDTH"),
      getMemoryDecimalParameter(design, "UPDATE_WIDTH"),
      getMemoryDecimalParameter(design, "ABITS"),
      parseBooleanParameter(signedParameter->getValue(), "SIGNED")};
}

NLDB0::VectorUpdateSignature NLDB0::getVectorUpdateSignature(const SNLInstance* instance) {
  if (!instance) throw NLException("Null vector update instance");
  const auto signature = getVectorUpdateSignature(instance->getModel());
  for (const auto* name : {"WIDTH", "UPDATE_WIDTH", "ABITS", "SIGNED"}) {
    if (auto* parameter = instance->getInstParameter(NLName(name))) {
      if (parameter->getValue() != instance->getModel()->getParameter(NLName(name))->getValue())
        throw NLException("Vector update instance signature differs from its canonical model");
    }
  }
  return signature;
}

SNLBusTerm* NLDB0::getVectorUpdateBase(const SNLDesign* design) {
  getVectorUpdateSignature(design); return design->getBusTerm(Term0ID);
}
SNLBusTerm* NLDB0::getVectorUpdateData(const SNLDesign* design) {
  getVectorUpdateSignature(design); return design->getBusTerm(Term1ID);
}
SNLBusTerm* NLDB0::getVectorUpdateOffset(const SNLDesign* design) {
  getVectorUpdateSignature(design); return design->getBusTerm(Term2ID);
}
SNLScalarTerm* NLDB0::getVectorUpdateEnable(const SNLDesign* design) {
  getVectorUpdateSignature(design); return design->getScalarTerm(Term3ID);
}
SNLBusTerm* NLDB0::getVectorUpdateOutput(const SNLDesign* design) {
  getVectorUpdateSignature(design); return design->getBusTerm(Term4ID);
}

SNLDesign* NLDB0::getOrCreateVectorUpdate(const VectorUpdateSignature& signature) {
  const auto maxBit = size_t(std::numeric_limits<NLID::Bit>::max());
  if (!signature.width || !signature.updateWidth || !signature.abits ||
      signature.width - 1 > maxBit || signature.updateWidth - 1 > maxBit ||
      signature.abits - 1 > maxBit ||
      uint64_t(signature.width) + 2 * uint64_t(signature.updateWidth) > maxBit ||
      uint64_t(signature.updateWidth) + signature.abits + 2 > std::numeric_limits<uint32_t>::max())
    throw NLException("Invalid vector update signature");
  auto* library = getOrCreatePrimitiveLibrary(VectorUpdateLibraryID, "naja_vector_update");
  if (!library) return nullptr;
  const auto name = NLName("naja_vector_update__w" + std::to_string(signature.width) +
      "_u" + std::to_string(signature.updateWidth) + "_a" + std::to_string(signature.abits) +
      "_s" + std::to_string(signature.isSigned));
  if (auto* model = library->getSNLDesign(name)) return model;
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive, name);
  for (const auto& [parameter, value] : PrimitiveParameters{
      {"WIDTH", std::to_string(signature.width)},
      {"UPDATE_WIDTH", std::to_string(signature.updateWidth)},
      {"ABITS", std::to_string(signature.abits)}})
    SNLParameter::create(model, NLName(parameter), SNLParameter::Type::Decimal, value);
  SNLParameter::create(model, NLName("SIGNED"), SNLParameter::Type::Boolean,
      std::to_string(signature.isSigned));
  auto* base = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input,
      signature.width - 1, 0, NLName("BASE"));
  auto* data = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input,
      signature.updateWidth - 1, 0, NLName("DATA"));
  auto* offset = SNLBusTerm::create(model, Term2ID, SNLTerm::Direction::Input,
      signature.abits - 1, 0, NLName("OFFSET"));
  auto* enable = SNLScalarTerm::create(model, Term3ID, SNLTerm::Direction::Input, NLName("EN"));
  auto* output = SNLBusTerm::create(model, Term4ID, SNLTerm::Direction::Output,
      signature.width - 1, 0, NLName("Y"));
  auto controls = collectBitTerms(*data);
  const auto addressBits = collectBitTerms(*offset);
  controls.insert(controls.end(), addressBits.begin(), addressBits.end());
  controls.push_back(enable);
  // All output lanes share the controls. Declare that Cartesian group once:
  // declaring a group per output repeatedly checks every preceding group for
  // overlaps, making wide array updates quadratic in the flattened width.
  SNLDesignModeling::addCombinatorialArcs(controls, collectBitTerms(*output));
  for (auto* term : output->getBits()) {
    SNLDesignModeling::addCombinatorialArcs({base->getBit(term->getBit())}, {term});
  }
  return model;
}

SNLTruthTable NLDB0::getVectorUpdateTruthTable(const SNLDesign* design, size_t flatTermID) {
  const auto signature = getVectorUpdateSignature(design);
  const SNLBusTermBit* output = nullptr;
  for (const auto* term : getVectorUpdateOutput(design)->getBusBits())
    if (term->getOrderID() == flatTermID) output = term;
  if (!output) throw NLException("Vector update truth table requires an output bit");
  std::vector<size_t> deps{getVectorUpdateBase(design)->getBit(output->getBit())->getOrderID()};
  for (const auto* port : {getVectorUpdateData(design), getVectorUpdateOffset(design)})
    for (const auto* bit : port->getBits()) deps.push_back(bit->getOrderID());
  deps.push_back(getVectorUpdateEnable(design)->getOrderID());
  return SNLTruthTable::VectorUpdate({uint32_t(signature.width), uint32_t(signature.updateWidth),
      uint32_t(signature.abits), uint32_t(output->getBit()), signature.isSigned},
      NLBitDependencies::encodeBits(deps));
}

bool NLDB0::isVectorSelect(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(VectorSelectLibraryID) &&
      !design->isUnnamed() && design->getName().getString().rfind("naja_vector_select__", 0) == 0;
}

NLDB0::VectorSelectSignature NLDB0::getVectorSelectSignature(const SNLDesign* design) {
  if (!isVectorSelect(design)) throw NLException("Design is not a vector select primitive");
  const auto* signedParameter = design->getParameter(NLName("SIGNED"));
  if (!signedParameter) throw NLException("Vector select primitive is missing SIGNED");
  return {getMemoryDecimalParameter(design, "WIDTH"),
      getMemoryDecimalParameter(design, "SELECT_WIDTH"),
      getMemoryDecimalParameter(design, "ABITS"),
      parseBooleanParameter(signedParameter->getValue(), "SIGNED")};
}

NLDB0::VectorSelectSignature NLDB0::getVectorSelectSignature(const SNLInstance* instance) {
  if (!instance) throw NLException("Null vector select instance");
  const auto signature = getVectorSelectSignature(instance->getModel());
  for (const auto* name : {"WIDTH", "SELECT_WIDTH", "ABITS", "SIGNED"}) {
    if (auto* parameter = instance->getInstParameter(NLName(name))) {
      if (parameter->getValue() != instance->getModel()->getParameter(NLName(name))->getValue())
        throw NLException("Vector select instance signature differs from its canonical model");
    }
  }
  return signature;
}

SNLBusTerm* NLDB0::getVectorSelectData(const SNLDesign* design) {
  getVectorSelectSignature(design); return design->getBusTerm(Term0ID);
}
SNLBusTerm* NLDB0::getVectorSelectOffset(const SNLDesign* design) {
  getVectorSelectSignature(design); return design->getBusTerm(Term1ID);
}
SNLBusTerm* NLDB0::getVectorSelectOutput(const SNLDesign* design) {
  getVectorSelectSignature(design); return design->getBusTerm(Term2ID);
}

SNLDesign* NLDB0::getOrCreateVectorSelect(const VectorSelectSignature& signature) {
  const auto maxBit = size_t(std::numeric_limits<NLID::Bit>::max());
  if (!signature.width || !signature.selectWidth || !signature.abits ||
      signature.width - 1 > maxBit || signature.selectWidth - 1 > maxBit ||
      signature.abits - 1 > maxBit ||
      uint64_t(signature.width) + 2 * uint64_t(signature.selectWidth) > maxBit ||
      uint64_t(signature.width) + signature.abits > std::numeric_limits<uint32_t>::max())
    throw NLException("Invalid vector select signature");
  auto* library = getOrCreatePrimitiveLibrary(VectorSelectLibraryID, "naja_vector_select");
  if (!library) return nullptr;
  const auto name = NLName("naja_vector_select__w" + std::to_string(signature.width) +
      "_r" + std::to_string(signature.selectWidth) + "_a" + std::to_string(signature.abits) +
      "_s" + std::to_string(signature.isSigned));
  if (auto* model = library->getSNLDesign(name)) return model;
  auto* model = SNLDesign::create(library, SNLDesign::Type::Primitive, name);
  for (const auto& [parameter, value] : PrimitiveParameters{
      {"WIDTH", std::to_string(signature.width)},
      {"SELECT_WIDTH", std::to_string(signature.selectWidth)},
      {"ABITS", std::to_string(signature.abits)}})
    SNLParameter::create(model, NLName(parameter), SNLParameter::Type::Decimal, value);
  SNLParameter::create(model, NLName("SIGNED"), SNLParameter::Type::Boolean,
      std::to_string(signature.isSigned));
  auto* data = SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input,
      signature.width - 1, 0, NLName("DATA"));
  auto* offset = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input,
      signature.abits - 1, 0, NLName("OFFSET"));
  auto* output = SNLBusTerm::create(model, Term2ID, SNLTerm::Direction::Output,
      signature.selectWidth - 1, 0, NLName("Y"));
  auto inputs = collectBitTerms(*data);
  const auto addressBits = collectBitTerms(*offset);
  inputs.insert(inputs.end(), addressBits.begin(), addressBits.end());
  SNLDesignModeling::addCombinatorialArcs(inputs, collectBitTerms(*output));
  return model;
}

SNLTruthTable NLDB0::getVectorSelectTruthTable(const SNLDesign* design, size_t flatTermID) {
  const auto signature = getVectorSelectSignature(design);
  const SNLBusTermBit* output = nullptr;
  for (const auto* term : getVectorSelectOutput(design)->getBusBits())
    if (term->getOrderID() == flatTermID) output = term;
  if (!output) throw NLException("Vector select truth table requires an output bit");
  std::vector<size_t> deps;
  for (const auto* port : {getVectorSelectData(design), getVectorSelectOffset(design)})
    for (const auto* bit : port->getBits()) deps.push_back(bit->getOrderID());
  return SNLTruthTable::VectorSelect({uint32_t(signature.width), uint32_t(signature.selectWidth),
      uint32_t(signature.abits), uint32_t(output->getBit()), signature.isSigned},
      NLBitDependencies::encodeBits(deps));
}

bool NLDB0::isTableSelect(const SNLDesign* design) {
  return design && design->isPrimitive() && design->getLibrary() == getTableSelectLibrary() &&
         !design->isUnnamed() &&
         design->getName().getString().rfind(TableSelectPrefix, 0) == 0;
}

NLDB0::TableSelectSignature NLDB0::getTableSelectSignature(const SNLDesign* design) {
  if (!isTableSelect(design)) {
    throw NLException("NLDB0::getTableSelectSignature: design is not a table select primitive");
  }
  TableSelectSignature signature;
  signature.width = getMemoryDecimalParameter(design, "WIDTH");
  signature.depth = getMemoryDecimalParameter(design, "DEPTH");
  signature.abits = getMemoryDecimalParameter(design, "ABITS");
  return signature;
}

NLDB0::TableSelectSignature NLDB0::getTableSelectSignature(const SNLInstance* instance) {
  if (!instance || !isTableSelect(instance->getModel())) {
    throw NLException("NLDB0::getTableSelectSignature: instance is not a table select primitive");
  }
  auto signature = getTableSelectSignature(instance->getModel());
  if (instance->getInstParameter(NLName("WIDTH"))) {
    signature.width = getMemoryDecimalParameter(instance, "WIDTH");
  }
  if (instance->getInstParameter(NLName("DEPTH"))) {
    signature.depth = getMemoryDecimalParameter(instance, "DEPTH");
  }
  if (instance->getInstParameter(NLName("ABITS"))) {
    signature.abits = getMemoryDecimalParameter(instance, "ABITS");
  }
  return signature;
}

SNLBusTerm* NLDB0::getTableSelectData(const SNLDesign* design) {
  if (!isTableSelect(design)) {
    throw NLException("NLDB0::getTableSelectData: design is not a table select primitive");
  }
  return design->getBusTerm(NLName("DATA"));
}

SNLBusTerm* NLDB0::getTableSelectAddress(const SNLDesign* design) {
  if (!isTableSelect(design)) {
    throw NLException("NLDB0::getTableSelectAddress: design is not a table select primitive");
  }
  return design->getBusTerm(NLName("ADDR"));
}

SNLBusTerm* NLDB0::getTableSelectOutput(const SNLDesign* design) {
  if (!isTableSelect(design)) {
    throw NLException("NLDB0::getTableSelectOutput: design is not a table select primitive");
  }
  return design->getBusTerm(NLName("Y"));
}

SNLTruthTable NLDB0::getTableSelectTruthTable(const SNLDesign* design, size_t flatTermID) {
  if (!isTableSelect(design)) {
    throw NLException("NLDB0::getTableSelectTruthTable: design is not a table select primitive");
  }
  auto signature = getTableSelectSignature(design);
  if (signature.abits > std::numeric_limits<uint32_t>::max() ||
      signature.depth > std::numeric_limits<uint32_t>::max()) {
    throw NLException("NLDB0::getTableSelectTruthTable: signature does not fit truth table metadata");
  }

  const SNLBitTerm* outputTerm = nullptr;
  for (const auto* term: design->getBitTerms()) {
    if (term->getOrderID() == flatTermID) {
      outputTerm = term;
      break;
    }
  }
  if (!outputTerm ||
      outputTerm->getDirection() != SNLTerm::Direction::Output ||
      outputTerm->getID() != Term2ID) {
    std::ostringstream reason;
    reason << "Term ID " << flatTermID
           << " is not an output in table select design <"
           << design->getName().getString() << ">";
    throw NLException(reason.str());
  }

  const size_t outputBit = static_cast<size_t>(outputTerm->getBit());
  if (outputBit >= signature.width) {
    throw NLException("NLDB0::getTableSelectTruthTable: output bit is out of range");
  }

  auto* data = getTableSelectData(design);
  auto* addr = getTableSelectAddress(design);
  std::vector<size_t> deps;
  deps.reserve(signature.abits + signature.depth);
  for (auto* addrBit: addr->getBits()) {
    deps.push_back(addrBit->getOrderID());
  }
  for (size_t row = 0; row < signature.depth; ++row) {
    const auto dataBit = static_cast<NLID::Bit>(row * signature.width + outputBit);
    deps.push_back(data->getBit(dataBit)->getOrderID());
  }

  return SNLTruthTable::TableSelect(
      static_cast<uint32_t>(signature.abits),
      static_cast<uint32_t>(signature.depth),
      NLBitDependencies::encodeBits(deps));
}

bool NLDB0::isDivMod(const SNLDesign* design) {
  if (!design || !design->isPrimitive() || !isDB0Primitive(design) || design->isUnnamed()) {
    return false;
  }
  auto* library = design->getLibrary();
  if (!library || library->isRoot()) {
    return false;
  }
  const auto libraryID = library->getID();
  if (libraryID != DivModUnsignedLibraryID && libraryID != DivModSignedLibraryID) {
    return false;
  }
  return library->getParentLibrary() == getPrimitiveLibrary(DivModLibraryID) &&
         design->getName().getString().rfind(DivModPrefix, 0) == 0;
}

NLDB0::DivModSignature NLDB0::getDivModSignature(const SNLDesign* design) {
  if (!isDivMod(design)) {
    throw NLException("NLDB0::getDivModSignature: design is not a divmod primitive");
  }
  DivModSignature signature;
  signature.width = getDivModDecimalParameter(design, "WIDTH");
  signature.isSigned = getBooleanParameter(design, "SIGNED");
  return signature;
}

NLDB0::DivModSignature NLDB0::getDivModSignature(const SNLInstance* instance) {
  if (!instance || !isDivMod(instance->getModel())) {
    throw NLException("NLDB0::getDivModSignature: instance is not a divmod primitive");
  }
  DivModSignature signature;
  signature.width = getDivModDecimalParameter(instance, "WIDTH");
  signature.isSigned = getBooleanParameter(instance, "SIGNED");
  return signature;
}

SNLBusTerm* NLDB0::getDivModDividend(const SNLDesign* design) {
  if (!isDivMod(design)) {
    throw NLException("NLDB0::getDivModDividend: design is not a divmod primitive");
  }
  return design->getBusTerm(Term0ID);
}

SNLBusTerm* NLDB0::getDivModDivisor(const SNLDesign* design) {
  if (!isDivMod(design)) {
    throw NLException("NLDB0::getDivModDivisor: design is not a divmod primitive");
  }
  return design->getBusTerm(Term1ID);
}

SNLBusTerm* NLDB0::getDivModQuotient(const SNLDesign* design) {
  if (!isDivMod(design)) {
    throw NLException("NLDB0::getDivModQuotient: design is not a divmod primitive");
  }
  return design->getBusTerm(Term2ID);
}

SNLBusTerm* NLDB0::getDivModRemainder(const SNLDesign* design) {
  if (!isDivMod(design)) {
    throw NLException("NLDB0::getDivModRemainder: design is not a divmod primitive");
  }
  return design->getBusTerm(Term3ID);
}

SNLTruthTable NLDB0::getDivModTruthTable(
    const SNLDesign* design,
    size_t flatTermID) {
  if (!isDivMod(design)) {
    throw NLException(
        "NLDB0::getDivModTruthTable: design is not a divmod primitive");
  }

  const auto signature = getDivModSignature(design);
  if (signature.width == 0 ||
      signature.width > std::numeric_limits<uint32_t>::max()) {
    throw NLException(
        "NLDB0::getDivModTruthTable: width does not fit truth table metadata");
  }

  const SNLBitTerm* outputTerm = nullptr;
  for (const auto* term : design->getBitTerms()) {
    if (term->getOrderID() == flatTermID) {
      outputTerm = term;
      break;
    }
  }
  const auto* quotient = getDivModQuotient(design);
  const auto* remainder = getDivModRemainder(design);
  if (!outputTerm ||
      outputTerm->getDirection() != SNLTerm::Direction::Output ||
      (outputTerm->getID() != quotient->getID() &&
       outputTerm->getID() != remainder->getID())) {
    std::ostringstream reason;
    reason << "Term ID " << flatTermID
           << " is not an output in divmod design <"
           << design->getName().getString() << ">";
    throw NLException(reason.str());
  }

  const auto outputBit = static_cast<size_t>(outputTerm->getBit());
  if (outputBit >= signature.width) {
    throw NLException(
        "NLDB0::getDivModTruthTable: output bit is out of range");
  }

  std::vector<size_t> dependencies;
  dependencies.reserve(signature.width * 2);
  for (const auto* operand :
       {getDivModDividend(design), getDivModDivisor(design)}) {
    for (const auto* bit : operand->getBits()) {
      dependencies.push_back(bit->getOrderID());
    }
  }

  const auto result = outputTerm->getID() == quotient->getID()
      ? SNLTruthTable::DivModResult::QUOTIENT
      : SNLTruthTable::DivModResult::REMAINDER;
  return SNLTruthTable::DivMod(
      static_cast<uint32_t>(signature.width),
      signature.isSigned,
      result,
      static_cast<uint32_t>(outputBit),
      NLBitDependencies::encodeBits(dependencies));
}

namespace {

// Decode a memory INIT literal ("<n>'h..." or "<n>'b...", as written by
// SNLRTLPrimitives::createROM) into count bits, least significant first.
// Returns false when a digit is x or z: such contents have no binary table.
bool decodeMemoryInitBits(
    const std::string& literal,
    size_t count,
    std::vector<bool>& bits) {
  const auto quote = literal.find('\'');
  if (quote == std::string::npos || quote + 1 >= literal.size()) {
    throw naja::NL::NLException(
        "NLDB0::getRomTruthTable: unsupported INIT literal " + literal);
  }
  const char base = static_cast<char>(
      std::tolower(static_cast<unsigned char>(literal[quote + 1])));
  const unsigned digitBits = base == 'h' ? 4 : base == 'b' ? 1 : 0;
  if (digitBits == 0) {
    throw naja::NL::NLException(
        "NLDB0::getRomTruthTable: unsupported INIT literal " + literal);
  }
  std::vector<bool> msbFirst;
  for (size_t i = quote + 2; i < literal.size(); ++i) {
    const char c = static_cast<char>(
        std::tolower(static_cast<unsigned char>(literal[i])));
    if (c == '_') {
      continue;
    }
    if (c == 'x' || c == 'z') {
      return false;
    }
    unsigned digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<unsigned>(c - '0');
    } else if (base == 'h' && c >= 'a' && c <= 'f') {
      digit = 10u + static_cast<unsigned>(c - 'a');
    } else {
      throw naja::NL::NLException(
          "NLDB0::getRomTruthTable: unsupported INIT literal " + literal);
    }
    if (digit >= (1u << digitBits)) {
      throw naja::NL::NLException(
          "NLDB0::getRomTruthTable: unsupported INIT literal " + literal);
    }
    for (unsigned b = digitBits; b-- > 0;) {
      msbFirst.push_back(((digit >> b) & 1u) != 0);
    }
  }
  bits.assign(count, false);
  for (size_t i = 0; i < msbFirst.size(); ++i) {
    if (!msbFirst[i]) {
      continue;
    }
    const size_t bit = msbFirst.size() - 1 - i;
    if (bit >= count) {
      throw naja::NL::NLException(
          "NLDB0::getRomTruthTable: INIT literal exceeds the memory contents");
    }
    bits[bit] = true;
  }
  return true;
}

}  // namespace

SNLTruthTable NLDB0::getRomTruthTable(
    const SNLInstance* instance,
    size_t flatTermID) {
  if (!instance || !isMemory(instance->getModel())) {
    throw NLException("NLDB0::getRomTruthTable: instance is not a memory primitive");
  }
  const auto* design = instance->getModel();
  const auto signature = getMemorySignature(instance);
  if (signature.writePorts != 0) {
    throw NLException("NLDB0::getRomTruthTable: memory is not read-only");
  }
  const auto* rdata = getMemoryReadData(design);
  const SNLBitTerm* outputTerm = nullptr;
  for (const auto* term : design->getBitTerms()) {
    if (term->getOrderID() == flatTermID) {
      outputTerm = term;
      break;
    }
  }
  if (!outputTerm || outputTerm->getID() != rdata->getID()) {
    std::ostringstream reason;
    reason << "Term ID " << flatTermID
           << " is not a read-data bit in memory design <"
           << design->getName().getString() << ">";
    throw NLException(reason.str());
  }
  const auto readPortIndex = static_cast<const SNLBusTermBit*>(outputTerm)->getBit() / signature.width;
  if (!signature.readConfigs.empty() && signature.readConfigs[readPortIndex].clocked) return SNLTruthTable();
  if (signature.abits >= 64 ||
      signature.depth > (uint64_t{1} << signature.abits)) {
    throw NLException(
        "NLDB0::getRomTruthTable: signature does not fit truth table metadata");
  }
  // Contents are undefined without INIT; x/z digits have no binary table.
  if (!getBooleanParameter(instance, "INIT_ENABLE")) {
    return SNLTruthTable();
  }
  const auto* initParameter = instance->getInstParameter(NLName("INIT"));
  const std::string init = initParameter
      ? initParameter->getValue()
      : design->getParameter(NLName("INIT"))->getValue();
  std::vector<bool> bits;
  if (!decodeMemoryInitBits(init, signature.width * signature.depth, bits)) {
    return SNLTruthTable();
  }
  const auto bit = static_cast<size_t>(outputTerm->getBit());
  const size_t port = bit / signature.width;
  const size_t lane = bit % signature.width;
  SNLTruthTable::RomMetadata rom;
  rom.addressSize = static_cast<uint32_t>(signature.abits);
  rom.depth = static_cast<uint32_t>(signature.depth);
  rom.column.reserve(signature.depth);
  for (size_t row = 0; row < signature.depth; ++row) {
    rom.column.push_back(bits[row * signature.width + lane]);
  }
  const auto* raddr = getMemoryReadAddress(design);
  std::vector<size_t> dependencies;
  dependencies.reserve(signature.abits);
  for (size_t k = 0; k < signature.abits; ++k) {
    dependencies.push_back(
        raddr->getBit(static_cast<NLID::Bit>(port * signature.abits + k))
            ->getOrderID());
  }
  return SNLTruthTable::Rom(rom, NLBitDependencies::encodeBits(dependencies));
}

SNLTruthTable NLDB0::getWordTruthTable(
    const SNLDesign* design,
    size_t flatTermID) {
  const bool addSub = isAddSub(design);
  const bool multiply = isMultiply(design);
  const bool shift = isShift(design);
  const bool compare = isCompare(design);
  if (!addSub && !multiply && !shift && !compare) {
    throw NLException(
        "NLDB0::getWordTruthTable: design is not a word arithmetic primitive");
  }
  const SNLBusTerm* first = shift ? getShiftData(design)
      : compare ? getCompareInputA(design)
      : addSub ? getAddSubInputA(design) : getMultiplyInputA(design);
  const SNLBusTerm* second = shift ? getShiftCount(design)
      : compare ? getCompareInputB(design)
      : addSub ? getAddSubInputB(design) : getMultiplyInputB(design);
  const SNLTerm* output = compare ? static_cast<SNLTerm*>(getCompareOutput(design)) : shift ? getShiftOutput(design)
      : addSub ? getAddSubOutput(design) : getMultiplyOutput(design);
  const SNLBitTerm* outputTerm = nullptr;
  for (const auto* term : design->getBitTerms()) {
    if (term->getOrderID() == flatTermID) {
      outputTerm = term;
      break;
    }
  }
  if (!outputTerm || outputTerm->getID() != output->getID()) {
    std::ostringstream reason;
    reason << "Term ID " << flatTermID
           << " is not an output in word arithmetic design <"
           << design->getName().getString() << ">";
    throw NLException(reason.str());
  }
  const auto width = static_cast<size_t>(first->getWidth());
  const auto secondWidth = static_cast<size_t>(second->getWidth());
  // LCOV_EXCL_START
  if (width > std::numeric_limits<uint32_t>::max() / 2 ||
      secondWidth > std::numeric_limits<uint32_t>::max() / 2) {
    throw NLException(
        "NLDB0::getWordTruthTable: width does not fit truth table metadata");
  }
  // LCOV_EXCL_STOP
  std::vector<size_t> dependencies;
  dependencies.reserve(width + secondWidth);
  for (const auto* operand : {first, second}) {
    for (const auto* bit : operand->getBits()) {
      dependencies.push_back(bit->getOrderID());
    }
  }
  const auto outputBit = compare ? 0u : static_cast<uint32_t>(outputTerm->getBit());
  const auto encoded = NLBitDependencies::encodeBits(dependencies);
  if (compare) {
    return SNLTruthTable::Compare(static_cast<uint32_t>(width), isEquality(design),
        isSignedCompare(design), encoded);
  }
  if (shift) {
    const auto signature = getShiftSignature(design);
    return SNLTruthTable::Shift(
        static_cast<uint32_t>(width), static_cast<uint32_t>(secondWidth),
        signature.right, signature.arithmetic, outputBit, encoded);
  }
  if (addSub) {
    return SNLTruthTable::AddSub(
        static_cast<uint32_t>(width), isSubtract(design), outputBit, encoded);
  }
  return SNLTruthTable::Multiply(static_cast<uint32_t>(width), outputBit, encoded);
}

SNLTruthTable NLDB0::getPrimitiveTruthTable(const SNLDesign* design) {
  if (isTriStateBuffer(design)) {
    return SNLTruthTable();
  }
  if (isWordBitwiseGate(design)) {
    if (getWordBitwiseGateSignature(design).width != 1)
      throw NLException("Bitwise gate requires an output-bit truth table");
    return getWordBitwiseGateTruthTable(design, getWordBitwiseGateOutput(design)->getBit(0)->getOrderID());
  }
  if (isCompare(design)) return getWordTruthTable(design, getCompareOutput(design)->getOrderID());
  if (isAddSub(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: add/subtract primitive has no truth table");
  }
  if (isMultiply(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: multiply primitive has no truth table");
  }
  if (isShift(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: shift primitive has no truth table");
  }
  if (isVectorSelect(design))
    throw NLException("Vector select requires an output-bit truth table");
  if (isVectorUpdate(design))
    throw NLException("Vector update requires an output-bit truth table");
  if (isMemory(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: memory primitive has no truth table");
  }
  if (isDivMod(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: divmod primitive has no truth table");
  }
  if (isTableSelect(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: table select primitive has no truth table");
  }
  if (isAssign(design)) {
    return SNLTruthTable(1, 0b10, getInputFlatTermDependencies(design));
  }
  if (isFA(design)) {
    throw NLException("NLDB0::getPrimitiveTruthTable: FA has two outputs, use getFASumTruthTable/getFACoutTruthTable");
  }
  if (isMux2(design)) {
    return getMux2TruthTable();
  }

  if (isNOutputScalarGate(design)) {
    size_t size = design->getBusTerm(NLID::DesignObjectID(0))->getWidth();
    if (size != 1) {
      throw NLException("NLDB0::getPrimitiveTruthTable: gate with more than 1 output is not supported");
    }
    auto type = GateType(design->getLibrary()->getName().getString());
    const auto deps = getInputFlatTermDependencies(design);
    switch (type) {
      case GateType::Buf:
        return SNLTruthTable(1, 0b10, deps);
      case GateType::Not:
        return SNLTruthTable(1, 0b01, deps);
      // LCOV_EXCL_START
      default:
        break;
      // LCOV_EXCL_STOP
    }
  }

  if (isNInputScalarGate(design)) {
    size_t size = design->getBusTerm(NLID::DesignObjectID(1))->getWidth();
    const auto deps = getInputFlatTermDependencies(design);
    auto type = GateType(design->getLibrary()->getName().getString());
    switch (type) {
      case GateType::And: {
        SNLTruthTable tt(size, SNLTruthTable::GenericType::AND, deps);
        return tt;
      }
      case GateType::Nand: {
        SNLTruthTable tt(size, SNLTruthTable::GenericType::NAND, deps);
        return tt;
      }
      case GateType::Or: {        
        SNLTruthTable tt(size, SNLTruthTable::GenericType::OR, deps);
        return tt;
      }
      case GateType::Nor: {
        SNLTruthTable tt(size, SNLTruthTable::GenericType::NOR, deps);
        return tt;
      }
      case GateType::Xor: {
        SNLTruthTable tt(size, SNLTruthTable::GenericType::XOR, deps);
        return tt;
      }
      case GateType::Xnor: {
        SNLTruthTable tt(size, SNLTruthTable::GenericType::XNOR, deps);
        return tt;  
      }
      // LCOV_EXCL_START
      default:
        break;
      // LCOV_EXCL_STOP
    }
  }

  std::string designName = design->getLibrary()->getName().getString() + "." + design->getName().getString();
  throw NLException("NLDB0::getPrimitiveTruthTable: unsupported primitive type: " + designName);
}

SNLDesign* NLDB0::getOrCreateDivMod(const DivModSignature& signature) {
  auto* divModLibrary = getOrCreateDivModSignednessLibrary(signature.isSigned);
  if (!divModLibrary) {
    return nullptr;
  }
  if (signature.width == 0) {
    throw NLException("NLDB0::getOrCreateDivMod: invalid divmod signature");
  }
  if (signature.width > std::numeric_limits<NLID::DesignID>::max()) {
    throw NLException("NLDB0::getOrCreateDivMod: width does not fit a design ID");
  }
  const auto id = NLID::DesignID(signature.width);
  if (auto* existing = divModLibrary->getSNLDesign(id)) {
    return existing;
  }
  createDivModPrimitive(divModLibrary, signature);
  return divModLibrary->getSNLDesign(id);
}

SNLDesign* NLDB0::getOrCreateMemory(const MemorySignature& signature) {
  auto* memoryLibrary = getOrCreateMemoryLibrary();
  if (!memoryLibrary) {
    return nullptr;
  }
  if (signature.width == 0 || signature.depth == 0 || signature.abits == 0 ||
      signature.readPorts == 0 ||
      (signature.writePorts == 0 &&
       (signature.resetMode != MemoryResetMode::None || signature.independentWriteClocks)) ||
      (signature.independentWriteClocks && signature.resetMode != MemoryResetMode::None)) {
    throw NLException("NLDB0::getOrCreateMemory: invalid memory signature");
  }
  if (!signature.readConfigs.empty()) {
    if (signature.readConfigs.size() != signature.readPorts)
      throw NLException("NLDB0::getOrCreateMemory: invalid read configuration count");
    for (const auto& port : signature.readConfigs) {
      if ((port.sharedWriteClock && (!port.clocked || signature.independentWriteClocks || !signature.writePorts)) ||
          (port.writeClockPort && (!port.clocked || !signature.independentWriteClocks ||
            *port.writeClockPort >= signature.writePorts || *port.writeClockPort >= (SIZE_MAX >> 9))) ||
          (port.mode != MemoryReadMode::ReadFirst &&
           (signature.resetMode != MemoryResetMode::None ||
            (!port.sharedWriteClock && !(port.writeClockPort && port.mode == MemoryReadMode::WriteFirst)))) ||
          unsigned(port.resetMode) > 4 || unsigned(port.mode) > 2 ||
          (!port.enabled && port.enableActiveLow) ||
          (!port.clocked && (port.enabled || port.resetMode != MemoryResetMode::None ||
                            port.mode != MemoryReadMode::ReadFirst)))
        throw NLException("NLDB0::getOrCreateMemory: invalid read configuration");
    }
  }
  const auto name = NLName(getMemoryInternalName(signature));
  if (auto* existing = memoryLibrary->getSNLDesign(name)) {
    return existing;
  }
  createMemoryPrimitive(memoryLibrary, signature);
  return memoryLibrary->getSNLDesign(name);
}

void NLDB0::registerMemoryReads(SNLDesign* design,
    const std::function<void(SNLInstance*, SNLInstance*)>& onReplace) {
  if (!getMemoryLibrary()) return;
  std::vector<SNLInstance*> memories;
  for (auto* instance : design->getInstances())
    if (isMemory(instance->getModel())) memories.push_back(instance);
  // Most elaborated designs contain no memories. Avoid classifying every
  // instance and collecting register connectivity unless there is work to do.
  if (memories.empty()) return;

  using Bits = std::vector<SNLBitNet*>;
  // Inspect the driven lane only: other lanes of a word gate cannot prove
  // anything about this control signal. Retain scalar gate-level recognition.
  const auto gateInputs = [](SNLInstTerm* output, const GateType& type) {
    Bits inputs;
    if (output->getDirection() != SNLTerm::Direction::Output) return inputs;
    auto* instance = output->getInstance();
    auto* model = instance->getModel();
    if (isWordBitwiseGate(model)) {
      const auto signature = getWordBitwiseGateSignature(model);
      if (signature.type != type) return inputs;
      const auto lane = static_cast<SNLBusTermBit*>(output->getBitTerm())->getBit();
      for (size_t operand = 0; operand < signature.nbOperands; ++operand)
        inputs.push_back(instance->getInstTerm(getWordBitwiseGateOperand(model, operand)->getBit(lane))->getNet());
    } else if (isScalarGate(model) && getScalarGateName(model) == type.getString()) {
      if (type.isNOutput()) inputs.push_back(instance->getInstTerm(getScalarGateSingleTerm(model))->getNet());
      else for (auto* term : getScalarGateNTerms(model)->getBits())
        inputs.push_back(instance->getInstTerm(term)->getNet());
    }
    return inputs;
  };
  const auto nets = [](SNLInstance* instance, const char* name) {
    Bits result;
    auto* term = instance->getModel()->getTerm(NLName(name));
    if (!term) return result;
    if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
      for (size_t bit = 0; bit < size_t(bus->getWidth()); ++bit)
        result.push_back(instance->getInstTerm(bus->getBit(bit))->getNet());
    } else result.push_back(instance->getInstTerm(static_cast<SNLBitTerm*>(term))->getNet());
    return result;
  };
  const auto control = [&](SNLInstance* instance, const char* name) -> SNLBitNet* {
    const auto bits = nets(instance, name);
    return bits.empty() ? nullptr : bits.front();
  };
  struct Register {
    SNLInstance* instance;
    Bits input, output;
    SNLBitNet *clock, *enable, *reset;
    MemoryReadConfig config;
    std::string initial;
    char resetValue;
    std::vector<SNLInstance*> logic {};
    std::string resetBits {};
  };
  std::vector<Register> registers;
  for (auto* instance : design->getInstances()) {
    auto* model = instance->getModel();
    if (isMemory(model)) continue;
    const bool syncLow = isDFFSRN(model) || isDFFSRNE(model);
    const bool syncHigh = isDFFSR(model) || isDFFSRE(model) || isDFFSS(model) || isDFFSSE(model);
    const bool asyncLow = isDFFRN(model);
    const bool asyncHigh = isDFFR(model) || isDFFRE(model) || isDFFS(model) || isDFFSE(model);
    if (!(isDFF(model) || isDFFE(model) || syncLow || syncHigh || asyncLow || asyncHigh)) continue;
    Register reg {instance, nets(instance, "D"), nets(instance, "Q"), control(instance, "C"),
      control(instance, "E"), nullptr, {}, {}, '0'};
    reg.config.clocked = true;
    reg.config.enabled = reg.enable != nullptr;
    reg.config.resetMode = syncLow ? MemoryResetMode::SyncLow : syncHigh ? MemoryResetMode::SyncHigh :
      asyncLow ? MemoryResetMode::AsyncLow : asyncHigh ? MemoryResetMode::AsyncHigh : MemoryResetMode::None;
    reg.reset = control(instance, syncLow || asyncLow ? "RN" : "R");
    if (isDFFS(model) || isDFFSE(model) || isDFFSS(model) || isDFFSSE(model)) {
      reg.reset = control(instance, "S"); reg.resetValue = '1';
    }
    if (!reg.clock || reg.input.empty() || reg.input.size() != reg.output.size() ||
        (reg.config.resetMode != MemoryResetMode::None && !reg.reset)) continue;
    auto* initial = instance->getInstParameter(NLName("INIT"));
    reg.initial = initial ? initial->getValue() : model->getParameter(NLName("INIT"))->getValue();
    const auto prefix = std::to_string(reg.input.size()) + "'b";
    if (!reg.initial.starts_with(prefix) || reg.initial.size() != prefix.size()+reg.input.size()) continue;
    reg.initial.erase(0, prefix.size());
    registers.push_back(std::move(reg));
  }
  // Resolve assign aliases without letting cyclic connectivity recurse forever.
  // Boolean normalization and plain assign aliases have different sources.
  std::unordered_map<SNLBitNet*, SNLBitNet*> sources[2];
  const auto source = [&](SNLBitNet* net, bool boolean = false) {
    auto& cache = sources[boolean];
    const auto found = cache.find(net);
    if (found != cache.end()) return found->second;
    auto* original = net;
    std::set<SNLBitNet*> visited;
    while (net && visited.insert(net).second) {
      SNLBitNet* input = nullptr;
      for (auto* term : net->getInstTerms()) {
        if (isAssign(term->getInstance()->getModel()) && term->getBitTerm() == getAssignOutput()) {
          input = term->getInstance()->getInstTerm(getAssignInput())->getNet(); break;
        }
      }
      if (!input && boolean) {
        for (auto* term : net->getInstTerms()) {
          auto* instance = term->getInstance();
          auto* model = instance->getModel();
          if (!isMux2(model) || term->getDirection() != SNLTerm::Direction::Output ||
              getMux2InputA(model)->getWidth() != 1) continue;
          auto* a = instance->getInstTerm(getMux2InputA(model)->getBit(0))->getNet();
          auto* b = instance->getInstTerm(getMux2InputB(model)->getBit(0))->getNet();
          if (a && b && a->isConstant0() && b->isConstant1())
            input = instance->getInstTerm(getMux2Select(model))->getNet();
        }
      }
      if (!input) break;
      net = input;
    }
    cache.emplace(original, net);
    return net;
  };
  std::unordered_map<SNLBitNet*, SNLInstTerm*> muxOutputs;
  const auto muxOutput = [&](SNLBitNet* net) -> SNLInstTerm* {
    if (!net) return nullptr;
    const auto found = muxOutputs.find(net);
    if (found != muxOutputs.end()) return found->second;
    SNLInstTerm* output = nullptr;
    for (auto* term : net->getInstTerms())
      if (isMux2(term->getInstance()->getModel()) && term->getDirection() == SNLTerm::Direction::Output)
        output = term;
    muxOutputs.emplace(net, output);
    return output;
  };
  std::set<SNLInstance*> consumed;
  for (auto* memory : memories) {
    // Connectivity is stable while matching one memory. Reuse driver and
    // alias lookups, including failed matches on high-fanout nets.
    // Replacements below can change drivers, so start fresh for each memory.
    for (auto& cache : sources) cache.clear();
    muxOutputs.clear();
    auto signature = getMemorySignature(memory);
    if (!signature.readConfigs.empty()) continue;
    const auto data = nets(memory, "RDATA");
    const auto addresses = nets(memory, "RADDR");
    struct Port { Bits address, data; MemoryReadConfig config; SNLBitNet *clock, *enable, *reset;
      std::string initial, resetValue; };
    std::vector<Port> ports;
    std::vector<SNLInstance*> remove;
    auto candidates = registers;
    const auto writeData = nets(memory, "WDATA");
    const auto writeAddress = nets(memory, "WADDR");
    for (auto& reg : candidates) {
      bool valid = true;
      std::optional<MemoryReadConfig> config;
      SNLBitNet *enable = reg.enable, *reset = reg.reset;
      for (size_t bit = 0; bit < reg.input.size(); ++bit) {
        auto resolved = reg;
        std::set<SNLBitNet*> visiting;
        std::function<SNLBitNet*(SNLBitNet*)> resolve = [&](SNLBitNet* net) -> SNLBitNet* {
          net = source(net);
          if (!net || !visiting.insert(net).second) return nullptr;
          if (std::find(data.begin(), data.end(), net) != data.end()) return net;
          auto* output = muxOutput(net);
          if (!output) return nullptr;
          auto* mux = output->getInstance();
          auto* model = mux->getModel();
          const auto index = static_cast<SNLBusTermBit*>(output->getBitTerm())->getBit();
          auto* select = control(mux, "S");
          auto* a = mux->getInstTerm(getMux2InputA(model)->getBit(index))->getNet();
          auto* b = mux->getInstTerm(getMux2InputB(model)->getBit(index))->getNet();
          for (bool memoryInB : {false, true}) {
            auto saved = resolved;
            auto* result = resolve(memoryInB ? b : a);
            if (!result) { resolved = std::move(saved); continue; }
            auto* other = source(memoryInB ? a : b);
            if (other == source(reg.output[bit]) && !resolved.enable && !resolved.reset) {
              resolved.config.enabled = true;
              resolved.config.enableActiveLow = !memoryInB;
              resolved.enable = select;
            } else if (other && (other->isConstant0() || other->isConstant1()) && !resolved.reset) {
              resolved.config.resetMode = memoryInB ? MemoryResetMode::SyncLow : MemoryResetMode::SyncHigh;
              resolved.reset = select;
              resolved.resetValue = other->isConstant1() ? '1' : '0';
            } else if (!memoryInB && signature.writePorts == 1 && !signature.independentWriteClocks &&
                       signature.resetMode == MemoryResetMode::None &&
                       source(select, true) == source(control(memory, "WE"), true) &&
                       reg.clock == control(memory, "CLK")) {
              const auto position = std::find(data.begin(), data.end(), result) - data.begin();
              const auto port = position / signature.width;
              const auto wordBit = position % signature.width;
              bool sameAddress = true;
              for (size_t i = 0; i < signature.abits; ++i)
                sameAddress &= source(addresses[port*signature.abits+i]) == source(writeAddress[i]);
              if (!sameAddress || source(writeData[wordBit]) != other) { resolved = std::move(saved); continue; }
              resolved.config.mode = MemoryReadMode::WriteFirst;
            } else if (memoryInB && !resolved.enable && !resolved.reset) {
              // Sequential lowering can factor `if reset ... else if enable`
              // into read_guard ? memory : (reset ? value : Q). Preserve the
              // reset's priority only when the read guard excludes it.
              auto* resetOutput = muxOutput(other);
              if (!resetOutput) { resolved = std::move(saved); continue; }
              auto* resetMux = resetOutput->getInstance();
              const auto resetBit = static_cast<SNLBusTermBit*>(resetOutput->getBitTerm())->getBit();
              auto* resetA = source(resetMux->getInstTerm(getMux2InputA(resetMux->getModel())->getBit(resetBit))->getNet());
              auto* resetB = source(resetMux->getInstTerm(getMux2InputB(resetMux->getModel())->getBit(resetBit))->getNet());
              auto* reset = source(control(resetMux, "S"), true);
              const bool low = resetB == source(reg.output[bit]);
              auto* value = low ? resetA : resetB;
              auto* feedback = low ? resetB : resetA;
              if (feedback != source(reg.output[bit]) || !value || (!value->isConstant0() && !value->isConstant1())) {
                resolved = std::move(saved); continue;
              }
              std::function<bool(SNLBitNet*, size_t)> excludesReset = [&](SNLBitNet* guard, size_t depth) {
                if (!guard || depth > 64) return false;
                guard = source(guard, true);
                if (low && guard == reset) return true;
                for (auto* pin : guard->getInstTerms()) {
                  const auto inverted = gateInputs(pin, GateType::Not);
                  if (!low && inverted.size() == 1 && source(inverted.front(), true) == reset) return true;
                  for (auto* input : gateInputs(pin, GateType::And))
                    if (excludesReset(input, depth+1)) return true;
                }
                return false;
              };
              if (!excludesReset(select, 0)) { resolved = std::move(saved); continue; }
              resolved.config.enabled = true;
              resolved.config.resetMode = low ? MemoryResetMode::SyncLow : MemoryResetMode::SyncHigh;
              resolved.enable = select; resolved.reset = reset;
              resolved.resetValue = value->isConstant1() ? '1' : '0';
              resolved.logic.push_back(resetMux);
            } else { resolved = std::move(saved); continue; }
            resolved.logic.push_back(mux);
            return result;
          }
          return nullptr;
        };
        auto* input = resolve(reg.input[bit]);
        if (!input || (config && (*config != resolved.config || enable != resolved.enable || reset != resolved.reset))) {
          valid = false; break;
        }
        config = resolved.config; enable = resolved.enable; reset = resolved.reset;
        reg.input[bit] = input;
        reg.resetBits.push_back(resolved.resetValue);
        for (auto* logic : resolved.logic)
          if (std::find(reg.logic.begin(), reg.logic.end(), logic) == reg.logic.end()) reg.logic.push_back(logic);
      }
      if (!valid) { reg.input.clear(); continue; }
      reg.config = *config; reg.enable = enable; reg.reset = reset;
      reg.config.sharedWriteClock = signature.writePorts && !signature.independentWriteClocks &&
        source(reg.clock) == source(control(memory, "CLK"));
      bool holdsOnWrite = reg.config.enableActiveLow &&
        source(enable, true) == source(control(memory, "WE"), true);
      if (reg.config.enabled && !reg.config.enableActiveLow && enable) {
        auto* enableSource = source(enable, true);
        for (auto* pin : enableSource->getInstTerms()) {
          const auto inverted = gateInputs(pin, GateType::Not);
          if (inverted.size() == 1 && source(inverted.front(), true) ==
              source(control(memory, "WE"), true)) holdsOnWrite = true;
        }
      }
      if (reg.config.enabled && holdsOnWrite && signature.writePorts == 1 &&
          !signature.independentWriteClocks && signature.resetMode == MemoryResetMode::None &&
          reg.clock == control(memory, "CLK")) {
        const auto position = std::find(data.begin(), data.end(), reg.input.front()) - data.begin();
        const auto port = position / signature.width;
        bool sameAddress = true;
        for (size_t i = 0; i < signature.abits; ++i)
          sameAddress &= source(addresses[port*signature.abits+i]) == source(writeAddress[i]);
        if (sameAddress) {
          reg.config.mode = MemoryReadMode::NoChange;
          reg.config.enabled = false; reg.config.enableActiveLow = false; reg.enable = nullptr;
        }
      }
    }
    for (size_t p = 0; p < signature.readPorts; ++p) {
      const auto offset = p * signature.width;
      Port original {Bits(addresses.begin()+p*signature.abits, addresses.begin()+(p+1)*signature.abits),
        Bits(data.begin()+offset, data.begin()+offset+signature.width), {}, nullptr, nullptr, nullptr,
        std::string(signature.width, 'x'), std::string(signature.width, '0')};
      std::set<SNLInstance*> portAbsorbed;
      std::vector<Port> registeredPorts;
      while (true) {
        std::vector<std::pair<Register*, size_t>> matched;
        for (size_t bit = 0; bit < signature.width; ++bit) {
          Register* match = nullptr; size_t position = 0;
          for (auto& reg : candidates) {
            if (consumed.contains(reg.instance)) continue;
            for (size_t i = 0; i < reg.input.size(); ++i)
              if (source(reg.input[i]) == original.data[bit]) { match = &reg; position = i; break; }
            if (match) break;
          }
          if (!match || (!matched.empty() &&
              (match->clock != matched.front().first->clock || match->enable != matched.front().first->enable ||
               match->reset != matched.front().first->reset || match->config != matched.front().first->config))) break;
          matched.emplace_back(match, position);
        }
        if (matched.size() != signature.width) break;
        // A word register may not be split across memory and non-memory bits.
        bool complete = true;
        for (const auto& [reg, position] : matched) {
          size_t count = 0;
          for (const auto& item : matched) if (item.first == reg) ++count;
          if (count != reg->input.size()) complete = false;
        }
        if (!complete) break;
        Port registered = original;
        auto* first = matched.front().first;
        registered.config = first->config; registered.clock = first->clock;
        registered.enable = first->enable; registered.reset = first->reset;
        std::set<SNLInstance*> absorbed;
        for (size_t bit = 0; bit < matched.size(); ++bit) {
          auto [reg, position] = matched[bit];
          registered.data[bit] = reg->output[position];
          registered.initial[signature.width-1-bit] = reg->initial[reg->input.size()-1-position];
          registered.resetValue[signature.width-1-bit] = reg->resetBits.empty() ? reg->resetValue : reg->resetBits[position];
          absorbed.insert(reg->instance);
        }
        std::set<SNLInstance*> logic;
        for (const auto& [reg, position] : matched)
          for (auto* mux : reg->logic) logic.insert(mux);
        bool changed;
        do {
          changed = false;
          for (auto it = logic.begin(); it != logic.end();) {
            bool shared = false;
            for (auto* term : (*it)->getInstTerms()) if (term->getDirection() == SNLTerm::Direction::Output) {
              auto* net = term->getNet();
              if (!net) continue;
              if (!net->getBitTerms().empty()) shared = true;
              for (auto* user : net->getInstTerms())
                if (user->getInstance() != *it && !absorbed.contains(user->getInstance()) && !consumed.contains(user->getInstance()) && !logic.contains(user->getInstance()))
                  shared = true;
            }
            if (shared) { it = logic.erase(it); changed = true; } else ++it;
          }
        } while (changed);
        for (auto* instance : logic) absorbed.insert(instance);
        registeredPorts.push_back(std::move(registered));
        for (auto* instance : absorbed) {
          portAbsorbed.insert(instance);
          consumed.insert(instance);
        }
      }
      bool otherReader = registeredPorts.empty();
      for (auto* net : original.data) {
        if (!net->getBitTerms().empty()) otherReader = true;
        for (auto* term : net->getInstTerms())
          if (term->getInstance() != memory && !portAbsorbed.contains(term->getInstance()) &&
              !consumed.contains(term->getInstance())) otherReader = true;
      }
      if (otherReader) ports.push_back(original);
      for (auto& port : registeredPorts) ports.push_back(std::move(port));
      for (auto* instance : design->getInstances())
        if (portAbsorbed.contains(instance) && std::find(remove.begin(), remove.end(), instance) == remove.end())
          remove.push_back(instance);
    }
    if (remove.empty()) continue;
    signature.readPorts = ports.size();
    for (const auto& port : ports) signature.readConfigs.push_back(port.config);
    auto* model = getOrCreateMemory(signature);
    auto* replacement = SNLInstance::create(design, model);
    SNLAttributes::cloneAttributes(memory, replacement);
    if (auto* infos = memory->getRTLInfos()) SNLRTLInfos::create(replacement)->cloneInfos(*infos);
    for (auto* term : memory->getConnectedInstTerms()) {
      const auto name = term->getBitTerm()->getName();
      auto* oldBus = dynamic_cast<SNLBusTermBit*>(term->getBitTerm());
      const auto busName = oldBus ? oldBus->getBus()->getName() : name;
      if (busName == NLName("RADDR") || busName == NLName("RDATA")) continue;
      auto* target = oldBus ? static_cast<SNLBitTerm*>(model->getBusTerm(busName)->getBit(oldBus->getBit())) :
        static_cast<SNLBitTerm*>(model->getScalarTerm(name));
      replacement->getInstTerm(target)->setNet(term->getNet());
    }
    for (auto* parameter : memory->getInstParameters()) {
      const auto name = parameter->getName();
      if (name != NLName("RD_PORTS"))
        SNLInstParameter::create(replacement, model->getParameter(name), parameter->getValue());
    }
    std::string initial, resetValue;
    for (size_t p = 0; p < ports.size(); ++p) {
      const auto& port = ports[p];
      for (size_t bit = 0; bit < signature.width; ++bit)
        replacement->getInstTerm(getMemoryReadData(model)->getBit(p*signature.width+bit))->setNet(port.data[bit]);
      for (size_t bit = 0; bit < signature.abits; ++bit)
        replacement->getInstTerm(getMemoryReadAddress(model)->getBit(p*signature.abits+bit))->setNet(port.address[bit]);
      for (const auto& [name, net] : std::vector<std::pair<const char*, SNLBitNet*>>{
          {"RCLK", port.clock}, {"REN", port.enable}, {"RRST", port.reset}})
        replacement->getInstTerm(model->getBusTerm(NLName(name))->getBit(p))->setNet(net);
      initial = port.initial + initial; resetValue = port.resetValue + resetValue;
    }
    SNLInstParameter::create(replacement, model->getParameter(NLName("RD_INIT")),
      formatBitVectorValue(initial.size(), initial));
    SNLInstParameter::create(replacement, model->getParameter(NLName("RD_RESET_VALUE")),
      formatBitVectorValue(resetValue.size(), resetValue));
    const auto name = memory->getName();
    if (onReplace) onReplace(memory, replacement);
    memory->destroy(); replacement->setName(name);
    for (auto* instance : remove) {
      if (onReplace) onReplace(instance, replacement);
      instance->destroy();
    }
  }
}

SNLDesign* NLDB0::getOrCreateTableSelect(const TableSelectSignature& signature) {
  auto* tableSelectLibrary = getOrCreateTableSelectLibrary();
  if (!tableSelectLibrary) {
    return nullptr;
  }
  if (signature.width == 0 || signature.depth == 0 || signature.abits == 0) {
    throw NLException("NLDB0::getOrCreateTableSelect: invalid table select signature");
  }
  if (signature.depth > std::numeric_limits<size_t>::max() / signature.width) {
    throw NLException("NLDB0::getOrCreateTableSelect: data width overflow");
  }
  const auto dataWidth = signature.width * signature.depth;
  const auto maxBit = static_cast<size_t>(std::numeric_limits<NLID::Bit>::max());
  if (dataWidth - 1 > maxBit ||
      signature.width - 1 > maxBit ||
      signature.abits - 1 > maxBit) {
    throw NLException("NLDB0::getOrCreateTableSelect: bus bound does not fit a bit ID");
  }
  const auto name = NLName(getTableSelectInternalName(signature));
  if (auto* existing = tableSelectLibrary->getSNLDesign(name)) {
    return existing;
  }
  createTableSelectPrimitive(tableSelectLibrary, signature);
  return tableSelectLibrary->getSNLDesign(name);
}

SNLDesign* NLDB0::getAssign() {
  auto* assignLibrary = getPrimitiveLibrary(AssignLibraryID);
  if (assignLibrary) {
    return assignLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

bool NLDB0::isAssign(const SNLDesign* design) {
  return design and design == getAssign();
}

SNLScalarTerm* NLDB0::getAssignInput() {
  auto assign = getAssign();
  if (assign) {
    return assign->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getAssignOutput() {
  auto assign = getAssign();
  if (assign) {
    return assign->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateTriStateBuffer(bool activeHigh, bool knownOne) {
  auto* library = getOrCreatePrimitiveLibrary(TriStateBufferLibraryID, "naja_tristate");
  const NLID::DesignID id = (activeHigh ? 1 : 2) + (knownOne ? 2 : 0);
  if (auto* existing = library->getSNLDesign(id)) {
    return existing;
  }
  const std::string name = activeHigh ? "naja_tristate_high" : "naja_tristate_low";
  auto* design = SNLDesign::create(library, id, SNLDesign::Type::Primitive,
      NLName(knownOne ? name + "__known_one" : name));
  auto* input = SNLScalarTerm::create(design, Term0ID, SNLTerm::Direction::Input, NLName("A"));
  auto* enable = SNLScalarTerm::create(design, Term1ID, SNLTerm::Direction::Input, NLName("E"));
  auto* output = SNLScalarTerm::create(design, Term2ID, SNLTerm::Direction::Output, NLName("Y"));
  SNLDesignModeling::addCombinatorialArcs({input, enable}, {output});
  return design;
}

bool NLDB0::isTriStateBuffer(const SNLDesign* design) {
  return design && design->getLibrary() == getPrimitiveLibrary(TriStateBufferLibraryID);
}

bool NLDB0::isTriStateBufferActiveHigh(const SNLDesign* design) {
  return isTriStateBuffer(design) && design->getID() % 2 == 1;
}

bool NLDB0::isTriStateBufferKnownOne(const SNLDesign* design) {
  return isTriStateBuffer(design) && design->getID() > 2;
}

SNLScalarTerm* NLDB0::getTriStateBufferInput(const SNLDesign* design) {
  return design->getScalarTerm(Term0ID);
}

SNLScalarTerm* NLDB0::getTriStateBufferEnable(const SNLDesign* design) {
  return design->getScalarTerm(Term1ID);
}

SNLScalarTerm* NLDB0::getTriStateBufferOutput(const SNLDesign* design) {
  return design->getScalarTerm(Term2ID);
}

SNLDesign* NLDB0::getFA() {
  auto primitives = getDB0RootLibrary();
  if (primitives) {
    return primitives->getSNLDesign(NLID::DesignID(FADesignID));
  }
  return nullptr;
}

bool NLDB0::isFA(const SNLDesign* design) {
  return design and design == getFA();
}

SNLScalarTerm* NLDB0::getFAInputA() {
  auto fa = getFA();
  if (fa) { return fa->getScalarTerm(Term0ID); }
  return nullptr;
}

SNLScalarTerm* NLDB0::getFAInputB() {
  auto fa = getFA();
  if (fa) { return fa->getScalarTerm(Term1ID); }
  return nullptr;
}

SNLScalarTerm* NLDB0::getFAInputCI() {
  auto fa = getFA();
  if (fa) { return fa->getScalarTerm(Term2ID); }
  return nullptr;
}

SNLScalarTerm* NLDB0::getFAOutputS() {
  auto fa = getFA();
  if (fa) { return fa->getScalarTerm(Term3ID); }
  return nullptr;
}

SNLScalarTerm* NLDB0::getFAOutputCO() {
  auto fa = getFA();
  if (fa) { return fa->getScalarTerm(Term4ID); }
  return nullptr;
}

// Sum = A XOR B XOR CI: odd-parity of 3 inputs
// Row encoding: bit i of 'bits' is the output for input combination i
// i=0b000->0, 001->1, 010->1, 011->0, 100->1, 101->0, 110->0, 111->1
// bits = 0b10010110 = 0x96
SNLTruthTable NLDB0::getFASumTruthTable() {
  auto fa = getFA();
  const auto deps = fa ? getInputFlatTermDependencies(fa)
                       : SNLTruthTable::fullDependencies(3);
  return SNLTruthTable(3, 0x96ULL, deps);
}

// Cout = majority(A,B,CI): output 1 when at least 2 inputs are 1
// i=0b000->0, 001->0, 010->0, 011->1, 100->0, 101->1, 110->1, 111->1
// bits = 0b11101000 = 0xE8
SNLTruthTable NLDB0::getFACoutTruthTable() {
  auto fa = getFA();
  const auto deps = fa ? getInputFlatTermDependencies(fa)
                       : SNLTruthTable::fullDependencies(3);
  return SNLTruthTable(3, 0xE8ULL, deps);
}

SNLDesign* NLDB0::getMux2() {
  auto* mux2Library = getPrimitiveLibrary(Mux2LibraryID);
  if (mux2Library) {
    return mux2Library->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateMux2(size_t width) {
  if (width == 0) {
    throw NLException("NLDB0::getOrCreateMux2: invalid width");
  }
  return getOrCreateWidthPrimitive(
    Mux2LibraryID,
    Mux2Name,
    Mux2ScalarName,
    Mux2Prefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createMux2Primitive(primitives, width);
    });
}

bool NLDB0::isMux2(const SNLDesign* design) {
  return isWidthPrimitive(design, Mux2LibraryID, Mux2ScalarName, Mux2Prefix);
}

SNLBusTerm* NLDB0::getMux2InputA(const SNLDesign* mux2) {
  if (mux2) {
    return mux2->getBusTerm(Term0ID);
  }
  return nullptr;
}

SNLBusTerm* NLDB0::getMux2InputA() {
  return getMux2InputA(getMux2());
}

SNLBusTerm* NLDB0::getMux2InputB(const SNLDesign* mux2) {
  if (mux2) {
    return mux2->getBusTerm(Term1ID);
  }
  return nullptr;
}

SNLBusTerm* NLDB0::getMux2InputB() {
  return getMux2InputB(getMux2());
}

SNLScalarTerm* NLDB0::getMux2Select(const SNLDesign* mux2) {
  if (mux2) {
    return mux2->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getMux2Select() {
  return getMux2Select(getMux2());
}

SNLBusTerm* NLDB0::getMux2Output(const SNLDesign* mux2) {
  if (mux2) {
    return mux2->getBusTerm(Term3ID);
  }
  return nullptr;
}

SNLBusTerm* NLDB0::getMux2Output() {
  return getMux2Output(getMux2());
}

SNLDesign* NLDB0::getOrCreateALDFF(size_t width) {
  if (!width || width > size_t(std::numeric_limits<NLID::Bit>::max())) {
    throw NLException("NLDB0::getOrCreateALDFF: invalid width");
  }
  auto* library = getOrCreatePrimitiveLibrary(ALDFFLibraryID, ALDFFName);
  if (!library) return nullptr;
  if (auto* model = library->getSNLDesign(NLID::DesignID(width))) return model;
  auto* model = SNLDesign::create(library, NLID::DesignID(width),
      SNLDesign::Type::Primitive, NLName(getWidthInternalName(ALDFFPrefix, width)));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
  addDFFInitParameter(model, width);
  auto* clock = SNLScalarTerm::create(model, Term0ID, SNLTerm::Direction::Input, NLName("C"));
  auto* data = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input, width - 1, 0, NLName("D"));
  auto* load = SNLScalarTerm::create(model, Term2ID, SNLTerm::Direction::Input, NLName("L"));
  auto* asyncData = SNLBusTerm::create(model, Term3ID, SNLTerm::Direction::Input, width - 1, 0, NLName("AD"));
  auto* output = SNLBusTerm::create(model, Term4ID, SNLTerm::Direction::Output, width - 1, 0, NLName("Q"));
  using Modeling = SNLDesignModeling;
  using Role = Modeling::SNLTermRole;
  Modeling::setTermRole(clock, Role::Clock, Modeling::SNLActiveLevel::High);
  Modeling::setTermRole(load, Role::AsyncLoad, Modeling::SNLActiveLevel::High);
  auto dataBits = collectBitTerms(*data);
  auto asyncBits = collectBitTerms(*asyncData);
  auto outputBits = collectBitTerms(*output);
  for (auto* bit : dataBits) Modeling::setTermRole(bit, Role::DataInput);
  for (auto* bit : asyncBits) Modeling::setTermRole(bit, Role::AsyncLoadData);
  for (auto* bit : outputBits) Modeling::setTermRole(bit, Role::DataOutput);
  auto clockInputs = dataBits;
  clockInputs.insert(clockInputs.end(), asyncBits.begin(), asyncBits.end());
  clockInputs.push_back(load);
  Modeling::addInputsToClockArcs(clockInputs, clock);
  Modeling::addClockToOutputsArcs(clock, outputBits);
  Modeling::addInputsToClockArcs(asyncBits, load);
  Modeling::addClockToOutputsArcs(load, outputBits);
  Modeling::SequentialModel sequence;
  sequence.clockedOn = makeTermExpression(clock);
  auto d = dataBits.begin();
  auto ad = asyncBits.begin();
  for (auto* q : outputBits) {
    Modeling::SequentialState state;
    state.nextState = makeTermExpression(*d++);
    state.asyncLoad = makeTermExpression(load);
    state.asyncLoadData = makeTermExpression(*ad++);
    Modeling::SequentialOutput out;
    out.term = q;
    out.function.root = out.function.addState(sequence.states.size());
    sequence.states.push_back(std::move(state));
    sequence.outputs.push_back(std::move(out));
  }
  Modeling::setSequentialModel(model, sequence);
  return model;
}

bool NLDB0::isALDFF(const SNLDesign* design) {
  return isWidthPrimitive(design, ALDFFLibraryID, ALDFFName, ALDFFPrefix);
}

SNLDesign* NLDB0::getOrCreateAsyncSetResetDFF(size_t width, AsyncSetResetDFF mode) {
  constexpr auto modeCount = 16u;
  if (!width || width >= AsyncSetResetBinaryEdgeID / modeCount) {
    throw NLException("NLDB0::getOrCreateAsyncSetResetDFF: invalid width");
  }
  const unsigned flags = (mode.fallingClock ? 1u : 0u) |
      (mode.activeLowSet ? 2u : 0u) | (mode.activeLowReset ? 4u : 0u) |
      (mode.setDominates ? 8u : 0u);
  const auto id = NLID::DesignID(width * modeCount + flags) |
      (mode.binaryEdges ? AsyncSetResetBinaryEdgeID : 0);
  const unsigned verilogMode = flags | (mode.binaryEdges ? 16u : 0u);
  auto* library = getOrCreatePrimitiveLibrary(AsyncSetResetDFFLibraryID, AsyncSetResetDFFName);
  if (!library) return nullptr;
  if (auto* model = library->getSNLDesign(id)) return model;
  const auto name = getWidthInternalName("naja_dff_async_sr__w", width) +
      "__m" + std::to_string(verilogMode);
  auto* model = SNLDesign::create(library, id, SNLDesign::Type::Primitive, NLName(name));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
  SNLParameter::create(model, NLName("MODE"), SNLParameter::Type::Decimal, std::to_string(verilogMode));
  addDFFInitParameter(model, width);
  auto* clock = SNLScalarTerm::create(model, Term0ID, SNLTerm::Direction::Input, NLName("C"));
  auto* data = SNLBusTerm::create(model, Term1ID, SNLTerm::Direction::Input, width - 1, 0, NLName("D"));
  auto* set = SNLScalarTerm::create(model, Term2ID, SNLTerm::Direction::Input, NLName("S"));
  auto* reset = SNLScalarTerm::create(model, Term3ID, SNLTerm::Direction::Input, NLName("R"));
  auto* output = SNLBusTerm::create(model, Term4ID, SNLTerm::Direction::Output, width - 1, 0, NLName("Q"));
  using Modeling = SNLDesignModeling;
  using Level = Modeling::SNLActiveLevel;
  using Role = Modeling::SNLTermRole;
  Modeling::setTermRole(clock, Role::Clock, mode.fallingClock ? Level::Low : Level::High);
  Modeling::setTermRole(set, Role::AsyncSet, mode.activeLowSet ? Level::Low : Level::High);
  Modeling::setTermRole(reset, Role::AsyncReset, mode.activeLowReset ? Level::Low : Level::High);
  auto dataBits = collectBitTerms(*data);
  auto outputBits = collectBitTerms(*output);
  for (auto* bit : dataBits) Modeling::setTermRole(bit, Role::DataInput);
  for (auto* bit : outputBits) Modeling::setTermRole(bit, Role::DataOutput);
  dataBits.insert(dataBits.end(), {set, reset});
  Modeling::addInputsToClockArcs(dataBits, clock);
  Modeling::addClockToOutputsArcs(clock, outputBits);
  Modeling::addClockToOutputsArcs(set, outputBits);
  Modeling::addClockToOutputsArcs(reset, outputBits);
  auto sequence = makeDB0SequentialModel(model, clock, Modeling::SequentialModel::Kind::FlipFlop,
      mode.fallingClock);
  sequence.binaryEdges = mode.binaryEdges;
  for (auto& state : sequence.states) {
    using Priority = Modeling::SequentialState::ClearPresetValue;
    state.clearPresetValue = mode.setDominates ? Priority::One : Priority::Zero;
    state.sampleClearPresetOnAssertion = true;
  }
  Modeling::setSequentialModel(model, sequence);
  return model;
}

bool NLDB0::isAsyncSetResetDFF(const SNLDesign* design) {
  return isWidthPrimitive(design, AsyncSetResetDFFLibraryID, AsyncSetResetDFFName,
      "naja_dff_async_sr__w");
}

SNLDesign* NLDB0::getDFF() {
  auto* dffLibrary = getPrimitiveLibrary(DFFLibraryID);
  if (dffLibrary) {
    return dffLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFF(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFLibraryID,
    DFFName,
    DFFName,
    DFFPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(primitives, DFFPrefix, width, nullptr, false);
    });
}

bool NLDB0::isDFF(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFLibraryID, DFFName, DFFPrefix);
}

SNLScalarTerm* NLDB0::getDFFClock() {
  auto dff = getDFF();
  if (dff) {
    return dff->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFData() {
  auto dff = getDFF();
  if (dff) {
    return dff->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFOutput() {
  auto dff = getDFF();
  if (dff) {
    return dff->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDLatch() {
  auto* dlatchLibrary = getPrimitiveLibrary(DLatchLibraryID);
  if (dlatchLibrary) {
    return dlatchLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDLatch(size_t width) {
  return getOrCreateWidthPrimitive(
    DLatchLibraryID,
    DLatchName,
    DLatchName,
    DLatchPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(primitives, DLatchPrefix, width, "E");
    });
}

bool NLDB0::isDLatch(const SNLDesign* design) {
  return isWidthPrimitive(design, DLatchLibraryID, DLatchName, DLatchPrefix);
}

SNLScalarTerm* NLDB0::getDLatchEnable() {
  auto dlatch = getDLatch();
  if (dlatch) {
    return dlatch->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDLatchData() {
  auto dlatch = getDLatch();
  if (dlatch) {
    return dlatch->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDLatchOutput() {
  auto dlatch = getDLatch();
  if (dlatch) {
    return dlatch->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFN() {
  auto* dffnLibrary = getPrimitiveLibrary(DFFNLibraryID);
  if (dffnLibrary) {
    return dffnLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFN(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFNLibraryID,
    DFFNName,
    DFFNName,
    DFFNPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives,
        DFFNPrefix,
        width,
        nullptr,
        false,
        SNLDesignModeling::SNLTermRole::Other,
        SNLDesignModeling::SNLActiveLevel::NA,
        true);
    });
}

bool NLDB0::isDFFN(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFNLibraryID, DFFNName, DFFNPrefix);
}

SNLScalarTerm* NLDB0::getDFFNClock() {
  auto dffn = getDFFN();
  if (dffn) {
    return dffn->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFNData() {
  auto dffn = getDFFN();
  if (dffn) {
    return dffn->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFNOutput() {
  auto dffn = getDFFN();
  if (dffn) {
    return dffn->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFRN() {
  auto* dffrnLibrary = getPrimitiveLibrary(DFFRNLibraryID);
  if (dffrnLibrary) {
    return dffrnLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFRN(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFRNLibraryID,
    DFFRNName,
    DFFRNName,
    DFFRNPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives, DFFRNPrefix, width, "RN", false,
        SNLDesignModeling::SNLTermRole::AsyncReset,
        SNLDesignModeling::SNLActiveLevel::Low);
    });
}

bool NLDB0::isDFFRN(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFRNLibraryID, DFFRNName, DFFRNPrefix);
}

SNLScalarTerm* NLDB0::getDFFRNClock() {
  auto dffrn = getDFFRN();
  if (dffrn) {
    return dffrn->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFRNData() {
  auto dffrn = getDFFRN();
  if (dffrn) {
    return dffrn->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFRNResetN() {
  auto dffrn = getDFFRN();
  if (dffrn) {
    return dffrn->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFRNOutput() {
  auto dffrn = getDFFRN();
  if (dffrn) {
    return dffrn->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFR() {
  auto* dffrLibrary = getPrimitiveLibrary(DFFRLibraryID);
  if (dffrLibrary) {
    return dffrLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFR(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFRLibraryID,
    DFFRName,
    DFFRName,
    DFFRPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives, DFFRPrefix, width, "R", false,
        SNLDesignModeling::SNLTermRole::AsyncReset,
        SNLDesignModeling::SNLActiveLevel::High);
    });
}

bool NLDB0::isDFFR(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFRLibraryID, DFFRName, DFFRPrefix);
}

SNLScalarTerm* NLDB0::getDFFRClock() {
  auto dffr = getDFFR();
  if (dffr) {
    return dffr->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFRData() {
  auto dffr = getDFFR();
  if (dffr) {
    return dffr->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFRReset() {
  auto dffr = getDFFR();
  if (dffr) {
    return dffr->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFROutput() {
  auto dffr = getDFFR();
  if (dffr) {
    return dffr->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFS() {
  auto* dffsLibrary = getPrimitiveLibrary(DFFSLibraryID);
  if (dffsLibrary) {
    return dffsLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFS(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFSLibraryID,
    DFFSName,
    DFFSName,
    DFFSPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives, DFFSPrefix, width, "S", false,
        SNLDesignModeling::SNLTermRole::AsyncSet,
        SNLDesignModeling::SNLActiveLevel::High);
    });
}

bool NLDB0::isDFFS(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFSLibraryID, DFFSName, DFFSPrefix);
}

SNLScalarTerm* NLDB0::getDFFSClock() {
  auto dffs = getDFFS();
  if (dffs) {
    return dffs->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSData() {
  auto dffs = getDFFS();
  if (dffs) {
    return dffs->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSSet() {
  auto dffs = getDFFS();
  if (dffs) {
    return dffs->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSOutput() {
  auto dffs = getDFFS();
  if (dffs) {
    return dffs->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFE() {
  auto* dffeLibrary = getPrimitiveLibrary(DFFELibraryID);
  if (dffeLibrary) {
    return dffeLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFE(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFELibraryID,
    DFFEName,
    DFFEName,
    DFFEPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(primitives, DFFEPrefix, width, nullptr, true);
    });
}

bool NLDB0::isDFFE(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFELibraryID, DFFEName, DFFEPrefix);
}

SNLScalarTerm* NLDB0::getDFFEClock() {
  auto dffe = getDFFE();
  if (dffe) {
    return dffe->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFEData() {
  auto dffe = getDFFE();
  if (dffe) {
    return dffe->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFEEnable() {
  auto dffe = getDFFE();
  if (dffe) {
    return dffe->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFEOutput() {
  auto dffe = getDFFE();
  if (dffe) {
    return dffe->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFRE() {
  auto* dffreLibrary = getPrimitiveLibrary(DFFRELibraryID);
  if (dffreLibrary) {
    return dffreLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFRE(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFRELibraryID,
    DFFREName,
    DFFREName,
    DFFREPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives, DFFREPrefix, width, "R", true,
        SNLDesignModeling::SNLTermRole::AsyncReset,
        SNLDesignModeling::SNLActiveLevel::High);
    });
}

bool NLDB0::isDFFRE(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFRELibraryID, DFFREName, DFFREPrefix);
}

SNLScalarTerm* NLDB0::getDFFREClock() {
  auto dffre = getDFFRE();
  if (dffre) {
    return dffre->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFREData() {
  auto dffre = getDFFRE();
  if (dffre) {
    return dffre->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFREEnable() {
  auto dffre = getDFFRE();
  if (dffre) {
    return dffre->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFREReset() {
  auto dffre = getDFFRE();
  if (dffre) {
    return dffre->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFREOutput() {
  auto dffre = getDFFRE();
  if (dffre) {
    return dffre->getScalarTerm(Term4ID);
  }
  return nullptr;
}

SNLDesign* NLDB0::getDFFSE() {
  auto* dffseLibrary = getPrimitiveLibrary(DFFSELibraryID);
  if (dffseLibrary) {
    return dffseLibrary->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));
  }
  return nullptr;
}

SNLDesign* NLDB0::getOrCreateDFFSE(size_t width) {
  return getOrCreateWidthPrimitive(
    DFFSELibraryID,
    DFFSEName,
    DFFSEName,
    DFFSEPrefix,
    width,
    [](NLLibrary* primitives, size_t width) {
      createSequentialWidthPrimitive(
        primitives, DFFSEPrefix, width, "S", true,
        SNLDesignModeling::SNLTermRole::AsyncSet,
        SNLDesignModeling::SNLActiveLevel::High);
    });
}

bool NLDB0::isDFFSE(const SNLDesign* design) {
  return isWidthPrimitive(design, DFFSELibraryID, DFFSEName, DFFSEPrefix);
}

SNLScalarTerm* NLDB0::getDFFSEClock() {
  auto dffse = getDFFSE();
  if (dffse) {
    return dffse->getScalarTerm(Term0ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSEData() {
  auto dffse = getDFFSE();
  if (dffse) {
    return dffse->getScalarTerm(Term1ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSEEnable() {
  auto dffse = getDFFSE();
  if (dffse) {
    return dffse->getScalarTerm(Term2ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSESet() {
  auto dffse = getDFFSE();
  if (dffse) {
    return dffse->getScalarTerm(Term3ID);
  }
  return nullptr;
}

SNLScalarTerm* NLDB0::getDFFSEOutput() {
  auto dffse = getDFFSE();
  if (dffse) {
    return dffse->getScalarTerm(Term4ID);
  }
  return nullptr;
}

#define DEFINE_SYNC_DFF_FAMILY(API, LIBID, NAME, PREFIX, CONTROL_NAME, CONTROL_ROLE, CONTROL_LEVEL) \
SNLDesign* NLDB0::get##API() {                                                                      \
  auto* lib = getPrimitiveLibrary(LIBID);                                                           \
  if (lib) {                                                                                        \
    return lib->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));                              \
  }                                                                                                 \
  return nullptr;                                                                                   \
}                                                                                                   \
SNLDesign* NLDB0::getOrCreate##API(size_t width) {                                                  \
  return getOrCreateWidthPrimitive(                                                                 \
    LIBID,                                                                                          \
    NAME,                                                                                           \
    NAME,                                                                                           \
    PREFIX,                                                                                         \
    width,                                                                                          \
    [](NLLibrary* primitives, size_t width) {                                                        \
      createSequentialWidthPrimitive(                                                               \
        primitives, PREFIX, width, CONTROL_NAME, false,                                             \
        SNLDesignModeling::SNLTermRole::CONTROL_ROLE,                                               \
        SNLDesignModeling::SNLActiveLevel::CONTROL_LEVEL);                                          \
    });                                                                                             \
}                                                                                                   \
bool NLDB0::is##API(const SNLDesign* design) {                                                      \
  return isWidthPrimitive(design, LIBID, NAME, PREFIX);                                             \
}

DEFINE_SYNC_DFF_FAMILY(DFFSR, DFFSRLibraryID, DFFSRName, DFFSRPrefix, "R", SyncReset, High)
DEFINE_SYNC_DFF_FAMILY(DFFSRN, DFFSRNLibraryID, DFFSRNName, DFFSRNPrefix, "RN", SyncReset, Low)
DEFINE_SYNC_DFF_FAMILY(DFFSS, DFFSSLibraryID, DFFSSName, DFFSSPrefix, "S", SyncSet, High)
DEFINE_SYNC_DFF_FAMILY(DFFSSN, DFFSSNLibraryID, DFFSSNName, DFFSSNPrefix, "SN", SyncSet, Low)
#undef DEFINE_SYNC_DFF_FAMILY

#define DEFINE_SYNC_DFFE_FAMILY(API, LIBID, NAME, PREFIX, CONTROL_NAME, CONTROL_ROLE, CONTROL_LEVEL) \
SNLDesign* NLDB0::get##API() {                                                                       \
  auto* lib = getPrimitiveLibrary(LIBID);                                                            \
  if (lib) {                                                                                         \
    return lib->getSNLDesign(NLID::DesignID(ScalarPrimitiveDesignID));                               \
  }                                                                                                  \
  return nullptr;                                                                                    \
}                                                                                                    \
SNLDesign* NLDB0::getOrCreate##API(size_t width) {                                                   \
  return getOrCreateWidthPrimitive(                                                                  \
    LIBID,                                                                                           \
    NAME,                                                                                            \
    NAME,                                                                                            \
    PREFIX,                                                                                          \
    width,                                                                                           \
    [](NLLibrary* primitives, size_t width) {                                                         \
      createSequentialWidthPrimitive(                                                                \
        primitives, PREFIX, width, CONTROL_NAME, true,                                               \
        SNLDesignModeling::SNLTermRole::CONTROL_ROLE,                                                \
        SNLDesignModeling::SNLActiveLevel::CONTROL_LEVEL);                                           \
    });                                                                                              \
}                                                                                                    \
bool NLDB0::is##API(const SNLDesign* design) {                                                       \
  return isWidthPrimitive(design, LIBID, NAME, PREFIX);                                              \
}

DEFINE_SYNC_DFFE_FAMILY(DFFSRE, DFFSRELibraryID, DFFSREName, DFFSREPrefix, "R", SyncReset, High)
DEFINE_SYNC_DFFE_FAMILY(DFFSRNE, DFFSRNELibraryID, DFFSRNEName, DFFSRNEPrefix, "RN", SyncReset, Low)
DEFINE_SYNC_DFFE_FAMILY(DFFSSE, DFFSSELibraryID, DFFSSEName, DFFSSEPrefix, "S", SyncSet, High)
DEFINE_SYNC_DFFE_FAMILY(DFFSSNE, DFFSSNELibraryID, DFFSSNEName, DFFSSNEPrefix, "SN", SyncSet, Low)
#undef DEFINE_SYNC_DFFE_FAMILY

SNLScalarTerm* NLDB0::getDFFSRClock() { return getDFFSR() ? getDFFSR()->getScalarTerm(Term0ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRData() { return getDFFSR() ? getDFFSR()->getScalarTerm(Term1ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRReset() { return getDFFSR() ? getDFFSR()->getScalarTerm(Term2ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSROutput() { return getDFFSR() ? getDFFSR()->getScalarTerm(Term3ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRNClock() { return getDFFSRN() ? getDFFSRN()->getScalarTerm(Term0ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRNData() { return getDFFSRN() ? getDFFSRN()->getScalarTerm(Term1ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRNResetN() { return getDFFSRN() ? getDFFSRN()->getScalarTerm(Term2ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSRNOutput() { return getDFFSRN() ? getDFFSRN()->getScalarTerm(Term3ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSClock() { return getDFFSS() ? getDFFSS()->getScalarTerm(Term0ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSData() { return getDFFSS() ? getDFFSS()->getScalarTerm(Term1ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSSet() { return getDFFSS() ? getDFFSS()->getScalarTerm(Term2ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSOutput() { return getDFFSS() ? getDFFSS()->getScalarTerm(Term3ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSNClock() { return getDFFSSN() ? getDFFSSN()->getScalarTerm(Term0ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSNData() { return getDFFSSN() ? getDFFSSN()->getScalarTerm(Term1ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSNSetN() { return getDFFSSN() ? getDFFSSN()->getScalarTerm(Term2ID) : nullptr; }
SNLScalarTerm* NLDB0::getDFFSSNOutput() { return getDFFSSN() ? getDFFSSN()->getScalarTerm(Term3ID) : nullptr; }

NLLibrary* NLDB0::getOrCreateScalarGateLibrary(const GateType& type) {
  auto gateLib = getScalarGateLibrary(type);
  if (gateLib) {
    return gateLib;
  }
  auto rootLib = getDB0RootLibrary();
  if (not rootLib) {
    return nullptr;
  }
  auto libraryID = static_cast<NLID::LibraryID>(
    ScalarGateLibraryIDBase + static_cast<int>(static_cast<GateType::GateTypeEnum>(type)));
  return NLLibrary::create(rootLib, libraryID, NLLibrary::Type::Primitives, NLName(type.getString()));
}

NLLibrary* NLDB0::getScalarGateLibrary(const GateType& type) {
  auto rootLib = getDB0RootLibrary();
  if (not rootLib) {
    return nullptr;
  }
  auto gateLib = rootLib->getLibrary(NLName(type.getString()));
  if (gateLib) {
    return gateLib;
  }
  return nullptr;
}

bool NLDB0::isScalarGateLibrary(const NLLibrary* library) {
  if (library->isRoot()) {
    return false;
  }
  auto rootLib = getDB0RootLibrary();
  if (library->getParentLibrary() != rootLib) {
    return false;
  }
  auto type = GateType(library->getName().getString());
  return type != GateType::Unknown;
}

SNLDesign* NLDB0::getOrCreateNOutputScalarGate(const GateType& type, size_t nbOutputs) {
  if (not type.isNOutput()) {
    throw NLException(
      "NLDB0::getOrCreateNOutputScalarGate: type " + type.getString() + " is not an NOutput gate"
    );
  }
  if (nbOutputs == 0) {
    throw NLException("NLDB0::getOrCreateNOutputScalarGate: nbOutputs is 0");
  }
  auto gateLibrary = getOrCreateScalarGateLibrary(type);
  if (not gateLibrary) {
    throw NLException("NLDB0::getOrCreateNOutputScalarGate: cannot create gate library");
  }
  std::string gateName(type.getString() + "_" + std::to_string(nbOutputs));
  auto gate = gateLibrary->getSNLDesign(NLName(gateName));
  if (not gate) {
    //Canonical design ID = fan-out, so the model reference is self-describing.
    gate = SNLDesign::create(
      gateLibrary, NLID::DesignID(nbOutputs), SNLDesign::Type::Primitive, NLName(gateName));
    auto outputs =
      SNLBusTerm::create(gate, SNLTerm::Direction::Output, NLID::Bit(nbOutputs-1), 0);
    auto input = SNLScalarTerm::create(gate, SNLTerm::Direction::Input);
    SNLDesignModeling::addCombinatorialArcs({input}, collectBitTerms(*outputs));
  }
  return gate;
}

SNLDesign* NLDB0::getOrCreateNInputScalarGate(const GateType& type, size_t nbInputs) {
  if (not type.isNInput()) {
    throw NLException("NLDB0::getOrCreateNInputScalarGate: type is not an NInput gate");
  }
  if (nbInputs == 0) {
    throw NLException("NLDB0::getOrCreateNInputScalarGate: nbInputs is 0");
  }
  auto gateLibrary = getOrCreateScalarGateLibrary(type);
  if (not gateLibrary) {
    throw NLException("NLDB0::getOrCreateNInputScalarGate: cannot create gate library");
  }
  std::string gateName(type.getString() + "_" + std::to_string(nbInputs));
  auto gate = gateLibrary->getSNLDesign(NLName(gateName));
  if (not gate) {
    //Canonical design ID = fan-in, so the model reference is self-describing.
    gate = SNLDesign::create(
      gateLibrary, NLID::DesignID(nbInputs), SNLDesign::Type::Primitive, NLName(gateName));
    auto output = SNLScalarTerm::create(gate, SNLTerm::Direction::Output);
    auto inputs =
      SNLBusTerm::create(gate, SNLTerm::Direction::Input, NLID::Bit(nbInputs-1), 0);
    SNLDesignModeling::addCombinatorialArcs(collectBitTerms(*inputs), {output});
  }
  return gate;
}

std::string NLDB0::getScalarGateName(const SNLDesign* design) {
  if (not isScalarGate(design)) {
    return std::string();
  }
  auto lib = design->getLibrary();
  auto type = GateType(lib->getName().getString());
  return type.getString();
}

bool NLDB0::isNInputScalarGate(const SNLDesign* design) {
  if (not design) {
    return false;
  }
  auto lib = design->getLibrary();
  if (not isScalarGateLibrary(lib)) {
    return false;
  }
  auto type = GateType(lib->getName().getString());
  return type.isNInput();
}

bool NLDB0::isNOutputScalarGate(const SNLDesign* design) {
  if (not design) {
    return false;
  }
  auto lib = design->getLibrary();
  if (not isScalarGateLibrary(lib)) {
    return false;
  }
  auto type = GateType(lib->getName().getString());
  return type.isNOutput();
}

bool NLDB0::isScalarGate(const SNLDesign* design) {
  if (not design) {
    return false;
  }
  auto lib = design->getLibrary();
  if (not isScalarGateLibrary(lib)) {
    return false;
  }
  auto type = GateType(lib->getName().getString());
  return type != GateType::Unknown;
}

SNLScalarTerm* NLDB0::getScalarGateSingleTerm(const SNLDesign* gate) {
  if (isNInputScalarGate(gate)) {
    return gate->getScalarTerm(NLID::DesignObjectID(0));
  } else if (isNOutputScalarGate(gate)) {
    return gate->getScalarTerm(NLID::DesignObjectID(1));
  }
  return nullptr;
}

SNLBusTerm* NLDB0::getScalarGateNTerms(const SNLDesign* gate) {
  if (isNInputScalarGate(gate)) {
    return gate->getBusTerm(NLID::DesignObjectID(1));
  } else if (isNOutputScalarGate(gate)) {
    return gate->getBusTerm(NLID::DesignObjectID(0));
  }
  return nullptr;
}

void NLDB0::FormalProperty::validate(size_t width) const {
  const auto validText = [](const std::string& value) {
    return value.find('\0') == std::string::npos;
  };
  if (!width || unsigned(kind) > unsigned(Kind::Cover) ||
      unsigned(textOrigin) > unsigned(TextOrigin::MacroExpansion) || sourceFormat.empty() ||
      text.empty() || statementText.empty() || originalText.empty())
    throw NLException("Invalid formal property source capture");
  for (const auto* value : {&sourceFormat, &text, &statementText, &originalText, &contextText})
    if (!validText(*value)) throw NLException("NUL in formal property text");
  size_t offset = 0;
  std::set<std::string> names;
  for (const auto& binding : bindings) {
    if (binding.name.empty() || binding.type.empty() || !validText(binding.name) ||
        !validText(binding.type) || !names.insert(binding.name).second ||
        !binding.width || binding.offset != offset || binding.width > width - offset)
      throw NLException("Invalid formal property signal binding");
    offset += binding.width;
  }
  // Constant-only properties have one unused DATA input tied to zero.
  if (offset != width && !(bindings.empty() && width == 1))
    throw NLException("Formal property bindings do not cover DATA");
}

namespace {
std::string encodeFormalBindings(const NLDB0::FormalProperty& property) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << "FPB1 " << property.bindings.size();
  for (const auto& binding : property.bindings)
    out << ' ' << std::quoted(binding.name) << ' ' << std::quoted(binding.type)
        << ' ' << binding.offset << ' ' << binding.width << ' '
        << unsigned(binding.isSigned) << ' ' << unsigned(binding.isFourState);
  return out.str();
}
}

SNLDesign* NLDB0::getOrCreateFormalProperty(size_t width) {
  if (!width || width > size_t(std::numeric_limits<NLID::Bit>::max()) - 2)
    throw NLException("Invalid formal property width");
  auto* library = getOrCreatePrimitiveLibrary(FormalPropertyLibraryID, "naja_formal_property");
  if (!library) return nullptr;
  if (auto* model = library->getSNLDesign(NLID::DesignID(width))) return model;
  auto* model = SNLDesign::create(library, NLID::DesignID(width), SNLDesign::Type::Primitive,
      NLName("naja_formal_property__w" + std::to_string(width)));
  SNLParameter::create(model, NLName("WIDTH"), SNLParameter::Type::Decimal, std::to_string(width));
  for (const auto* name : {"SOURCE_FORMAT", "PROPERTY_TEXT", "STATEMENT_TEXT",
      "ORIGINAL_TEXT", "CONTEXT_TEXT", "BINDINGS"})
    SNLParameter::create(model, NLName(name), SNLParameter::Type::String, "");
  SNLParameter::create(model, NLName("KIND"), SNLParameter::Type::Decimal, "0");
  SNLParameter::create(model, NLName("TEXT_ORIGIN"), SNLParameter::Type::Decimal, "0");
  SNLBusTerm::create(model, Term0ID, SNLTerm::Direction::Input, width - 1, 0, NLName("DATA"));
  return model;
}

bool NLDB0::isFormalProperty(const SNLDesign* design) {
  return design && design->isPrimitive() &&
      design->getLibrary() == getPrimitiveLibrary(FormalPropertyLibraryID);
}

size_t NLDB0::getFormalPropertyWidth(const SNLDesign* design) {
  if (!isFormalProperty(design)) throw NLException("Design is not a formal property primitive");
  const auto width = getMemoryDecimalParameter(design, "WIDTH");
  if (width != design->getID()) throw NLException("Invalid canonical formal property width");
  return width;
}

size_t NLDB0::getFormalPropertyWidth(const SNLInstance* instance) {
  if (!instance) throw NLException("Null formal property instance");
  const auto width = getFormalPropertyWidth(instance->getModel());
  if (auto* parameter = instance->getInstParameter(NLName("WIDTH")))
    if (parameter->getValue() != std::to_string(width))
      throw NLException("Formal property instance width differs from its canonical model");
  return width;
}

SNLBusTerm* NLDB0::getFormalPropertyData(const SNLDesign* design) {
  getFormalPropertyWidth(design); return design->getBusTerm(Term0ID);
}

void NLDB0::setFormalProperty(SNLInstance* instance, const FormalProperty& property) {
  property.validate(getFormalPropertyWidth(instance));
  const PrimitiveParameters values{{"SOURCE_FORMAT", property.sourceFormat},
      {"PROPERTY_TEXT", property.text}, {"STATEMENT_TEXT", property.statementText},
      {"ORIGINAL_TEXT", property.originalText}, {"CONTEXT_TEXT", property.contextText},
      {"KIND", std::to_string(unsigned(property.kind))},
      {"TEXT_ORIGIN", std::to_string(unsigned(property.textOrigin))},
      {"BINDINGS", encodeFormalBindings(property)}};
  for (const auto& [name, value] : values) {
    if (auto* parameter = instance->getInstParameter(NLName(name))) parameter->setValue(value);
    else SNLInstParameter::create(instance, instance->getModel()->getParameter(NLName(name)), value);
  }
}

NLDB0::FormalProperty NLDB0::getFormalProperty(const SNLInstance* instance) {
  const auto width = getFormalPropertyWidth(instance);
  const auto value = [&](const char* name) {
    const auto* parameter = instance->getInstParameter(NLName(name));
    if (!parameter) throw NLException(std::string("Formal property is missing ") + name);
    return parameter->getValue();
  };
  FormalProperty property;
  const auto kind = value("KIND"), origin = value("TEXT_ORIGIN");
  if (kind != "0" && kind != "1" && kind != "2") throw NLException("Invalid formal property kind");
  if (origin != "0" && origin != "1") throw NLException("Invalid formal property text origin");
  property.kind = FormalProperty::Kind(kind[0] - '0');
  property.textOrigin = FormalProperty::TextOrigin(origin[0] - '0');
  property.sourceFormat = value("SOURCE_FORMAT");
  property.text = value("PROPERTY_TEXT");
  property.statementText = value("STATEMENT_TEXT");
  property.originalText = value("ORIGINAL_TEXT");
  property.contextText = value("CONTEXT_TEXT");
  const auto bindings = value("BINDINGS");
  std::istringstream in(bindings);
  in.imbue(std::locale::classic());
  std::string version;
  size_t count;
  if (!(in >> version >> count) || version != "FPB1" || count > bindings.size() / 12)
    throw NLException("Invalid or unsupported formal property BINDINGS");
  for (size_t i = 0; i < count; ++i) {
    FormalProperty::Binding binding;
    unsigned isSigned, isFourState;
    if (!(in >> std::quoted(binding.name) >> std::quoted(binding.type) >> binding.offset >>
        binding.width >> isSigned >> isFourState) || isSigned > 1 || isFourState > 1)
      throw NLException("Invalid formal property binding record");
    binding.isSigned = isSigned;
    binding.isFourState = isFourState;
    property.bindings.push_back(std::move(binding));
  }
  property.validate(width);
  if (encodeFormalBindings(property) != bindings)
    throw NLException("Noncanonical formal property BINDINGS");
  return property;
}

SNLDesign* NLDB0::getOrCreatePrimitive(
    NLID::LibraryID libraryID,
    NLID::DesignID designID,
    const PrimitiveParameters& parameters) {
  // Width-based families use designID; compound signatures use parameters.
  switch (libraryID) {
    case AsyncSetResetDFFLibraryID:
      return getOrCreateAsyncSetResetDFF((designID & ~AsyncSetResetBinaryEdgeID) >> 4,
          {bool(designID & 1), bool(designID & 2), bool(designID & 4), bool(designID & 8),
           bool(designID & AsyncSetResetBinaryEdgeID)});
    case ALDFFLibraryID:
      return getOrCreateALDFF(designID);
    case FormalPropertyLibraryID:
      return getOrCreateFormalProperty(designID);
    case RootLibraryID:
      return (designID == FADesignID) ? getFA() : nullptr;
    case AssignLibraryID:
      return getAssign();
    case TriStateBufferLibraryID:
      return designID >= 1 && designID <= 4 ?
          getOrCreateTriStateBuffer(designID % 2 == 1, designID > 2) : nullptr;
    case Mux2LibraryID:
      return getOrCreateMux2(designID);
    case VectorUpdateLibraryID:
      return getOrCreateVectorUpdate({getDecimalParameter(parameters, "WIDTH"),
          getDecimalParameter(parameters, "UPDATE_WIDTH"), getDecimalParameter(parameters, "ABITS"),
          getBooleanParameter(parameters, "SIGNED")});
    case VectorSelectLibraryID:
      return getOrCreateVectorSelect({getDecimalParameter(parameters, "WIDTH"),
          getDecimalParameter(parameters, "SELECT_WIDTH"), getDecimalParameter(parameters, "ABITS"),
          getBooleanParameter(parameters, "SIGNED")});
    case TableSelectLibraryID:
      return getOrCreateTableSelect(tableSelectSignatureFromParameters(parameters));
    case EqualLibraryID:
      return getOrCreateCompare(size_t(designID), true);
    case LessUnsignedLibraryID:
      return getOrCreateCompare(size_t(designID), false);
    case LessSignedLibraryID:
      return getOrCreateCompare(size_t(designID), false, true);
    case AddLibraryID:
      return getOrCreateAddSub(size_t(designID), false);
    case SubtractLibraryID:
      return getOrCreateAddSub(size_t(designID), true);
    case MultiplyLibraryID:
      return getOrCreateMultiply(size_t(designID));
    case DivModUnsignedLibraryID:
      return getOrCreateDivMod(DivModSignature{size_t(designID), false});
    case DivModSignedLibraryID:
      return getOrCreateDivMod(DivModSignature{size_t(designID), true});
    case WordBitwiseGateLibraryID: {
      const auto type = getDecimalParameter(parameters, "GATE_TYPE");
      if (type >= size_t(GateType::Unknown)) throw NLException("Invalid bitwise gate type parameter");
      return getOrCreateWordBitwiseGate(GateType(GateType::GateTypeEnum(type)),
          getDecimalParameter(parameters, "OPERANDS"), getDecimalParameter(parameters, "WIDTH"));
    }
    case ShiftLibraryID:
      return getOrCreateShift({getDecimalParameter(parameters, "WIDTH"),
          getDecimalParameter(parameters, "COUNT_WIDTH"),
          getBooleanParameter(parameters, "RIGHT"),
          getBooleanParameter(parameters, "ARITHMETIC")});
    case MemoryLibraryID:
      return getOrCreateMemory(memorySignatureFromParameters(parameters));
    case DLatchLibraryID:
      return getOrCreateDLatch(designID);
    case DFFLibraryID:
      return getOrCreateDFF(designID);
    case DFFNLibraryID:
      return getOrCreateDFFN(designID);
    case DFFRNLibraryID:
      return getOrCreateDFFRN(designID);
    case DFFRLibraryID:
      return getOrCreateDFFR(designID);
    case DFFSLibraryID:
      return getOrCreateDFFS(designID);
    case DFFELibraryID:
      return getOrCreateDFFE(designID);
    case DFFRELibraryID:
      return getOrCreateDFFRE(designID);
    case DFFSELibraryID:
      return getOrCreateDFFSE(designID);
    case DFFSRLibraryID:
      return getOrCreateDFFSR(designID);
    case DFFSRNLibraryID:
      return getOrCreateDFFSRN(designID);
    case DFFSSLibraryID:
      return getOrCreateDFFSS(designID);
    case DFFSSNLibraryID:
      return getOrCreateDFFSSN(designID);
    case DFFSRELibraryID:
      return getOrCreateDFFSRE(designID);
    case DFFSRNELibraryID:
      return getOrCreateDFFSRNE(designID);
    case DFFSSELibraryID:
      return getOrCreateDFFSSE(designID);
    case DFFSSNELibraryID:
      return getOrCreateDFFSSNE(designID);
    default:
      break;
  }
  //Gate libraries: one reserved ID per GateType, designID = fan-in/out.
  if (libraryID >= ScalarGateLibraryIDBase &&
      libraryID < ScalarGateLibraryIDBase + static_cast<int>(GateType::Unknown)) {
    GateType type(GateType::GateTypeEnum(libraryID - ScalarGateLibraryIDBase));
    if (type.isNInput()) {
      return getOrCreateNInputScalarGate(type, designID);
    }
    if (type.isNOutput()) {
      return getOrCreateNOutputScalarGate(type, designID);
    }
  }
  return nullptr;
}

}  // namespace naja::NL
