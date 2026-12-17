// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "NLName.h"

namespace naja::NL {

class NLObject;
class SNLDesign;
class SNLDesignObject;

struct SNLSourceLoc {
  NLName file;
  std::uint32_t line {0};
  std::uint32_t endLine {0};
  std::uint32_t column {0};
  std::uint32_t endColumn {0};
};

/** A source reference independent of retained text or AST ownership.
 * Empty qualifiers mean unknown. Ranges use one-based, inclusive coordinates.
 */
struct SNLSourceReference {
  SNLSourceLoc range;
  NLName provider {};
  NLName language {};
  NLName representation {};

  bool operator==(const SNLSourceReference& other) const;
};

/** The source statement an object was built from, such as a continuous
 * assignment: its kind (an empty name means unknown) and a reference spanning
 * the whole statement. Every object a frontend builds from one statement
 * carries the same statement, so a design's objects from one statement are
 * those with equal statements.
 */
struct SNLSourceStatement {
  NLName kind {};
  SNLSourceReference reference;

  bool operator==(const SNLSourceStatement& other) const;
};

/**
 * Shared per-object RTL and language-neutral source metadata storage.
 *
 * This class stores common source metadata in typed slots and keeps rare
 * key/value string pairs keyed by NLName in an optional map.
 * It is intentionally independent from NLObject ownership mechanics.
 */
class SNLRTLInfos {
  public:
    using InfoName = NLName;
    using InfoValue = std::string;
    using Infos = std::map<InfoName, InfoValue>;

    static SNLRTLInfos* create(SNLDesignObject* designObject);
    static SNLRTLInfos* create(SNLDesign* design);
    void destroy();

    SNLDesignObject* getDesignObject() const { return designObject_; }
    SNLDesign* getDesign() const { return design_; }

    void setSourceLoc(const SNLSourceLoc& sourceLoc);
    void clearSourceLoc() { sourceLoc_.reset(); }
    bool hasSourceLoc() const { return sourceLoc_.has_value(); }
    const std::optional<SNLSourceLoc>& getSourceLoc() const { return sourceLoc_; }

    // Explicit source roles are independent of the legacy sourceLoc slot.
    // Returned references remain valid until the metadata is mutated/destroyed.
    void setSourceDeclaration(const SNLSourceReference& reference);
    const std::optional<SNLSourceReference>& getSourceDeclaration() const;
    void clearSourceDeclaration();
    void addSourceOrigin(const SNLSourceReference& reference);
    const std::vector<SNLSourceReference>& getSourceOrigins() const;
    void clearSourceOrigins();
    // The statement the object was built from, if a frontend recorded one.
    void setSourceStatement(const SNLSourceStatement& statement);
    const std::optional<SNLSourceStatement>& getSourceStatement() const;
    void clearSourceStatement();
    // Check for an explicit declaration, origins or statement without allocating.
    bool hasSourceReferences() const;

    void setInfo(const InfoName& name, const InfoValue& value);
    bool hasInfo(const InfoName& name) const;
    InfoValue getInfo(const InfoName& name) const;
    const Infos& getInfos() const;
    std::vector<std::pair<std::string, std::string>> getDumpAttributes() const;
    std::optional<std::pair<std::string, std::string>> getCompactSourceLocAttribute() const;
    void cloneInfos(const SNLRTLInfos& from);

  private:
    static constexpr std::uint32_t kInvalid =
      std::numeric_limits<std::uint32_t>::max();

    explicit SNLRTLInfos(SNLDesignObject* designObject):
      designObject_(designObject) {}
    explicit SNLRTLInfos(SNLDesign* design):
      design_(design) {}
    static void preCreate(SNLDesignObject* designObject);
    static void preCreate(SNLDesign* design);
    void postCreate();
    void preDestroy();

    SNLDesignObject* designObject_ {nullptr};
    SNLDesign* design_ {nullptr};
    struct SourceReferences {
      std::optional<SNLSourceReference> declaration;
      std::vector<SNLSourceReference> origins;
      std::optional<SNLSourceStatement> statement;
      bool empty() const { return !declaration && origins.empty() && !statement; }
    };
    std::unique_ptr<SourceReferences> sourceReferences_ {};
    std::optional<SNLSourceLoc> sourceLoc_ {};
    std::uint32_t symbolPathId_ {kInvalid};
    std::unique_ptr<Infos> extra_ {};
};

}  // namespace naja::NL
