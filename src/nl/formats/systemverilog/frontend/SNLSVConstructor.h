// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "NajaProgress.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "NajaPrivateProperty.h"

namespace slang::ast {
class Compilation;
class Expression;
class Statement;
class Symbol;
}

namespace slang::driver {
class Driver;
}

namespace slang::syntax {
class SyntaxTree;
}

namespace naja::NL {

class NLDB;
class NLLibrary;
class NLObject;

class SNLSVLiveASTLink {
  public:
    using Objects = std::vector<NLObject*>;
    SNLSVLiveASTLink() = default;
    ~SNLSVLiveASTLink();

    SNLSVLiveASTLink(const SNLSVLiveASTLink&) = delete;
    SNLSVLiveASTLink& operator=(const SNLSVLiveASTLink&) = delete;

    void bind(NLObject* object, const slang::ast::Symbol& symbol);
    void unbind(NLObject* object);
    const slang::ast::Symbol* getSymbol(const NLObject* object) const;
    const Objects& getObjects(const slang::ast::Symbol* symbol) const;
    bool hasSymbol(const slang::ast::Symbol* symbol) const;
    // An assertion operand whose bits the frontend computed: the name of its
    // binding in the formal property.
    void bindOperand(const slang::ast::Expression& operand, std::string binding) {
      bindingByOperand_[&operand] = std::move(binding);
    }
    const std::string* getOperandBinding(const slang::ast::Expression& operand) const {
      const auto found = bindingByOperand_.find(&operand);
      return found == bindingByOperand_.end() ? nullptr : &found->second;
    }
    // The assertion statement behind a formal property: the statement, the
    // statement of the block that calls the function it stands in, if any,
    // and for one turn of the loops around it the values of their variables.
    struct Assertion {
      const slang::ast::Statement* statement {nullptr};
      const slang::ast::Statement* caller {nullptr};
      std::vector<std::pair<const slang::ast::Symbol*, int64_t>> loopValues {};
    };
    void bindAssertion(const NLObject* object, const Assertion& assertion) {
      assertionByObject_[object] = assertion;
    }
    const Assertion* getAssertion(const NLObject* object) const {
      const auto found = assertionByObject_.find(object);
      return found == assertionByObject_.end() ? nullptr : &found->second;
    }
    // A formal property of kind Define: the expression whose value its first
    // DATA bit has, read by the procedural block bound to it.
    void bindDefinition(const NLObject* object, const slang::ast::Expression& value) {
      definitionByObject_[object] = &value;
    }
    const slang::ast::Expression* getDefinition(const NLObject* object) const {
      const auto found = definitionByObject_.find(object);
      return found == definitionByObject_.end() ? nullptr : found->second;
    }
    // An assertion whose action blocks are in the netlist: registers hold
    // what they assign.
    void bindActions(const slang::ast::Statement& assertion) { builtActions_.insert(&assertion); }
    bool hasActions(const slang::ast::Statement& assertion) const {
      return builtActions_.contains(&assertion);
    }
    slang::ast::Compilation* getCompilation() const { return compilation_.get(); }

    std::unique_ptr<slang::driver::Driver> driver_ {};
    std::unique_ptr<slang::ast::Compilation> compilation_ {};
    std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> syntaxTrees_ {};

  private:
    NajaProgressReporter progress_;
    std::unordered_map<const NLObject*, const slang::ast::Symbol*> symbolByObject_ {};
    std::unordered_map<const slang::ast::Symbol*, Objects> objectsBySymbol_ {};
    std::unordered_map<const slang::ast::Expression*, std::string> bindingByOperand_ {};
    std::unordered_map<const NLObject*, Assertion> assertionByObject_ {};
    std::unordered_map<const NLObject*, const slang::ast::Expression*> definitionByObject_ {};
    std::unordered_set<const slang::ast::Statement*> builtActions_ {};
};

/// \brief Owns an SNLSVLiveASTLink as a private property of the NLDB it was
/// built for, instead of a process-global map keyed by NLDB*.
///
/// This ties the (heavy: slang Driver/Compilation/SyntaxTrees) AST state's
/// lifetime directly to its NLDB's own lifetime via NajaPrivateProperty's
/// existing onReleasedBy/preDestroy hooks: when the NLDB is destroyed, this
/// property is destroyed automatically as part of that same object graph,
/// with no separate bookkeeping to forget. This also makes multiple
/// concurrently-loaded SystemVerilog designs safe by construction -- each
/// NLDB carries its own link, so there's no shared global state one load
/// could clobber for another.
class SNLSVLiveASTLinkProperty: public naja::NajaPrivateProperty {
  public:
    using super = naja::NajaPrivateProperty;
    static const inline std::string Name = "SNLSVLiveASTLink";

    static SNLSVLiveASTLinkProperty* create(NLDB* db, std::unique_ptr<SNLSVLiveASTLink> link);

    std::string getName() const override { return Name; }
    std::string getString() const override { return Name; }

    SNLSVLiveASTLink* getLink() const { return link_.get(); }

  protected:
    SNLSVLiveASTLinkProperty(std::unique_ptr<SNLSVLiveASTLink> link);
    void preDestroy() override;

  private:
    NajaProgressReporter progress_;
    std::unique_ptr<SNLSVLiveASTLink> link_;
};

class SNLSVLiveASTLinkRegistry {
  public:
    static void clearAll();
    static void clear(NLDB* db);
    static void store(NLDB* db, std::unique_ptr<SNLSVLiveASTLink> link);
    static const SNLSVLiveASTLink* get(NLDB* db);
    static const SNLSVLiveASTLink* getLatest();
    static const SNLSVLiveASTLink* findForObject(const NLObject* object);
    static const SNLSVLiveASTLink* findForSymbol(const slang::ast::Symbol* symbol);
};

class SNLSVConstructor {
  public:
    using Paths = std::vector<std::filesystem::path>;
    struct ConstructOptions {
      /// If true, detect empty port-only modules as blackboxes.
      bool blackboxDetection {true};
      std::optional<std::filesystem::path> elaboratedASTJsonPath {};
      /// Incremental diagnostics report. By default it is written to this path;
      /// reset the optional or use an empty path for console-only diagnostics.
      std::optional<std::filesystem::path> diagnosticsReportPath {
        "naja_sv_diagnostics.log"};
      bool prettyPrintElaboratedASTJson {true};
      bool includeSourceInfoInElaboratedASTJson {true};
      /// Request retention of live frontend AST to SNL object links after load.
      bool keepASTLink {false};
      /// Capture concurrent assertion source and bindings in DB0 instances.
      /// False retains synthesis loading; true rejects unbindable references.
      bool preserveAssertions {false};
      /// SystemVerilog preprocessor defines (passed as -D<name>[=<value>] to the driver).
      std::vector<std::string> preprocessorDefines {};
      /// SystemVerilog frontend warning names to suppress.
      std::vector<std::string> suppressWarnings {};
      /// Treat instantiations of unresolved (unknown) modules as auto-blackboxes
      /// instead of failing the load. Slang's UnknownModule/UnknownPrimitive
      /// errors are demoted, and each unknown instance gets an AutoBlackBox model
      /// whose terms are inferred from the instantiation's port connections
      /// (direction defaults to InOut, width to the connected expression width).
      bool blackboxUnknownModules {false};
      /// Preserve only the ports of modules with unsupported overlapping or
      /// dynamic writes to a memory from multiple sequential processes.
      bool blackboxMultiWriterMemories {false};
      /// Backend-specific option tokens. Only the active frontend (currently "slang") is accepted.
      std::map<std::string, std::vector<std::string>> frontendOptions {};
    };

    void setProgressCallback(NajaProgressCallback callback) { progress_.setCallback(std::move(callback)); }

    SNLSVConstructor() = delete;
    SNLSVConstructor(const SNLSVConstructor&) = delete;
    SNLSVConstructor(NLLibrary* library);

    void construct(const Paths& paths);
    void construct(const std::filesystem::path& path);
    void construct(const Paths& paths, const ConstructOptions& options);
    void construct(const std::filesystem::path& path, const ConstructOptions& options);

  private:
    NajaProgressReporter progress_;
    NLLibrary* library_ {nullptr};
};

}  // namespace naja::NL
