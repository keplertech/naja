// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "VHDLRTLBitwiseEvaluation.h"
#include "VHDLRTLConstructor.h"
#include "VHDLSourceInfo.h"

#include "NLException.h"
#include "NLDB0.h"
#include "SNLHDLLibrary.h"
#include "SNLHDLPrimitives.h"
#include "SNLHDLSpecialization.h"
#include "SNLInstParameter.h"
#include "NLLibrary.h"
#include "NajaPrivateProperty.h"
#include "NLName.h"
#include "SNLBitNet.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTerm.h"
#include "SNLDesign.h"
#include "SNLDesignModeling.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLParameter.h"
#include "SNLBusTermBit.h"
#include <functional>
#include <fstream>
#include "SNLRTLPrimitives.h"
#include "SNLHDLMuxSelection.h"
#include "SNLUtils.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"

#include <boost/multiprecision/cpp_int.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <exception>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <tuple>
#include <utility>

namespace naja::NL {
namespace {
using boost::multiprecision::int128_t;
// Boost 1.66 (Rocky Linux 8) expects allocator members removed from
// std::allocator in C++20. Keep its arbitrary-precision backend usable with
// both old and new Boost headers without changing allocation behavior.
template<typename T>
struct IntegerAllocator: std::allocator<T> {
  using pointer = T*;
  using const_pointer = const T*;
  template<typename U>
  struct rebind { using other = IntegerAllocator<U>; };
  IntegerAllocator() = default;
  template<typename U>
  IntegerAllocator(const IntegerAllocator<U>&) {}
};
using Integer = boost::multiprecision::number<boost::multiprecision::cpp_int_backend<
    0, 0, boost::multiprecision::signed_magnitude, boost::multiprecision::unchecked,
    IntegerAllocator<boost::multiprecision::limb_type>>>;
using Expr = vhdl::Expression;
using Statement = vhdl::SequentialStatement;
using Bits = std::vector<SNLBitNet*>;
constexpr size_t maximumHardwareBits = 1 << 20;
constexpr size_t maximumDeclaredSize = std::min<uint64_t>(SIZE_MAX, INT64_MAX);
constexpr auto arithUnsigned = "std_logic_arith.unsigned";
constexpr auto arithSigned = "std_logic_arith.signed";

bool arithVectorType(const std::string& name) {
  return name == arithUnsigned || name == arithSigned;
}

bool numericVectorType(const std::string& name) {
  return name == "unsigned" || name == "signed" || arithVectorType(name);
}

bool logicVectorType(const std::string& name) {
  return name == "bit_vector" || name == "std_logic_vector" || name == "std_ulogic_vector" ||
      numericVectorType(name);
}

// Nested lowering restores the enclosing location, including on exceptions.
// Thread-local storage keeps independent constructors' diagnostics isolated.
thread_local vhdl::SourceSpan diagnosticSpan;
class DiagnosticScope {
 public:
  explicit DiagnosticScope(const vhdl::SourceSpan& span): previous_(diagnosticSpan) {
    diagnosticSpan = span;
  }
  ~DiagnosticScope() { diagnosticSpan = previous_; }
 private:
  vhdl::SourceSpan previous_;
};

[[noreturn]] void fail(const std::string& message) {
  throw VHDLRTLException(message, diagnosticSpan);
}

std::string key(const vhdl::Name& name) {
  return name.canonical.empty() ? name.spelling : name.canonical;
}

std::string key(const Expr& expression) {
  return expression.canonical.empty() ? expression.text : expression.canonical;
}

const vhdl::EnumerationTypeDeclaration& standardCharacter() {
  static const auto declaration = [] {
    vhdl::EnumerationTypeDeclaration type{};
    type.name.spelling = "character";
    // std.standard declares CHARACTER in ISO 8859-1 order. Store graphic
    // literals in UTF-8 so their spelling can also be used in retained intent.
    constexpr const char* controls[] = {
        "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", "bs", "ht", "lf", "vt", "ff", "cr", "so", "si",
        "dle", "dc1", "dc2", "dc3", "dc4", "nak", "syn", "etb", "can", "em", "sub", "esc", "fsp", "gsp", "rsp", "usp"};
    type.literals.reserve(256);
    for (unsigned ordinal = 0; ordinal < 256; ++ordinal) {
      std::string spelling;
      if (ordinal < 32) spelling = controls[ordinal];
      else if (ordinal == 127) spelling = "del";
      else if (ordinal >= 128 && ordinal < 160) spelling = "c" + std::to_string(ordinal);
      else {
        spelling = "'";
        if (ordinal < 128) spelling += static_cast<char>(ordinal);
        else {
          spelling += static_cast<char>(0xc0 | (ordinal >> 6));
          spelling += static_cast<char>(0x80 | (ordinal & 0x3f));
        }
        spelling += "'";
      }
      type.literals.push_back({std::move(spelling), {}, {}});
    }
    return type;
  }();
  return declaration;
}

struct Range {
  int64_t left;
  int64_t right;
  bool ascending;
  const vhdl::EnumerationTypeDeclaration* indexEnumeration = nullptr;
  // Bounds queries and memory depth use the declared length without expanding it.
  size_t length() const {
    if (ascending ? left > right : left < right) return 0;
    const auto width = ascending ? int128_t(right) - left + 1 : int128_t(left) - right + 1;
    if (width > maximumDeclaredSize) fail("array range length is not representable");
    return static_cast<size_t>(width);
  }
  size_t size() const {
    const auto width = length();
    if (width > 65536) fail("array range exceeds static elaboration limit");
    return width;
  }
  size_t position(int64_t index) const {
    if (ascending ? index < left || index > right : index > left || index < right)
      fail("static index " + std::to_string(index) + " is outside the declared range");
    return static_cast<size_t>(ascending ? index - left : left - index);
  }
};

std::optional<Range> predefinedIntegerBounds(const std::string& name) {
  if (name == "integer") return Range{INT32_MIN, INT32_MAX, true};
  if (name == "natural") return Range{0, INT32_MAX, true};
  if (name == "positive") return Range{1, INT32_MAX, true};
  return std::nullopt;
}

struct Shape {
  // One nominal type at each dimension, followed by the scalar element type.
  std::vector<std::string> types;
  std::vector<Range> ranges;
  size_t integerWidth = 0;
  // Indirection keeps the recursive record shape complete when stored in a
  // standard-library container (std::pair cannot contain Shape by value here).
  std::vector<std::pair<std::string, std::shared_ptr<Shape>>> fields;
  const vhdl::EnumerationTypeDeclaration* enumeration = nullptr;
  // Identity of each user-defined array/record dimension, independent of spelling.
  std::vector<const void*> declarations;
  bool signedInteger = false;
  bool dynamicBounds = false;
  int32_t integerLeft = 0;
  int32_t integerRight = INT32_MAX;
  void removeOuterType() {
    types.erase(types.begin());
    if (!declarations.empty()) declarations.erase(declarations.begin());
  }
  Shape element() const {
    auto result = *this;
    result.ranges.erase(result.ranges.begin());
    result.removeOuterType();
    return result;
  }
  size_t size() const { return size(true); }
  size_t declaredSize() const { return size(false); }

 private:
  size_t size(bool expanded) const {
    if (integerWidth) return integerWidth;
    const auto limit = expanded ? maximumHardwareBits : maximumDeclaredSize;
    size_t size = 1;
    if (enumeration) while ((size_t(1) << size) < enumeration->literals.size()) ++size;
    if (!fields.empty()) {
      size = 0;
      for (const auto& field : fields) {
        const auto width = field.second->size(expanded);
        if (size > limit - width) fail("oversized hardware record");
        size += width;
      }
    }
    for (const auto& range : ranges) {
      const auto width = expanded ? range.size() : range.length();
      if (!width) return 0;
      if (size > limit / width) fail("oversized hardware array");
      size *= width;
    }
    return size;
  }
};

bool compatible(const Shape& a, const Shape& b) {
  if (a.enumeration != b.enumeration) return false;
  if (a.integerWidth && b.integerWidth) return true;
  if (a.types != b.types || a.ranges.size() != b.ranges.size()) return false;
  for (size_t i = 0; i < std::max(a.declarations.size(), b.declarations.size()); ++i)
    if ((i < a.declarations.size() ? a.declarations[i] : nullptr) !=
        (i < b.declarations.size() ? b.declarations[i] : nullptr)) return false;
  if (a.fields.size() != b.fields.size()) return false;
  for (size_t i = 0; i < a.fields.size(); ++i)
    if (a.fields[i].first != b.fields[i].first || !compatible(*a.fields[i].second, *b.fields[i].second)) return false;
  for (size_t i = 0; i < a.ranges.size(); ++i)
    if (a.ranges[i].length() != b.ranges[i].length() ||
        a.ranges[i].indexEnumeration != b.ranges[i].indexEnumeration) return false;
  return true;
}

struct Value { Shape shape; Bits bits; };
struct Object {
  Value value;
  bool input = false;
  bool output = false;
  bool variable = false;
  bool constant = false;
  vhdl::Name declaration {};
  bool bidirectional = false;
};
struct Selection { std::string name; Shape shape; size_t offset = 0; };
struct MemoryWrite {
  Bits address, data;
  SNLBitNet* enable = nullptr;
  bool assigned = false;
  Bits mask;
};
struct VariableChoice {
  SNLBitNet* bit = nullptr;
  SNLBitNet* condition = nullptr;
  std::shared_ptr<VariableChoice> yes, no;
};
// Branch merging preserves loop activity; iteration activity resets on each unroll.
struct LoopControl {
  SNLBitNet* active;
  SNLBitNet* iteration;
};
struct State {
  std::vector<LoopControl> loops;
  std::map<SNLBitNet*, bool> assumptions;
  std::map<std::string, std::vector<std::shared_ptr<VariableChoice>>> variableChoices;
  std::map<std::string, MemoryWrite> memoryWrites;
  std::map<std::string, Bits> variables;
  std::map<std::string, Bits> scheduled;
  std::map<std::string, std::vector<bool>> written;
};

class RTLSourceProperty final : public naja::NajaPrivateProperty {
 public:
  std::string signature;
  std::string unboundComponent;
  std::map<std::string, std::string> initializationFiles;
  std::string getName() const override { return "VHDLRTLSource"; }
  std::string getString() const override { return getName(); }
  static void attach(SNLDesign* design, const std::string& signature,
      const std::map<std::string, std::string>& initializationFiles, const std::string& unboundComponent = {}) {
    auto* property = new RTLSourceProperty;
    property->signature = signature;
    property->unboundComponent = unboundComponent;
    property->initializationFiles = initializationFiles;
    property->postCreate(design);
  }
};

class LibraryContext {
 public:
  NLLibrary* destination;
  const std::vector<VHDLLibrarySource>& sources;
  const vhdl::DesignFile& syntax;
  const VHDLSourceMap& sourceMap;
  const VHDLRTLWarning& warn;
  std::string_view source;
  VHDLIntent::SessionPtr intentSession;
  NajaProgressReporter* progress = nullptr;
  bool blackboxUnknownComponents;
  std::vector<SNLDesign*>& created;
  SNLHDLPrimitives primitives{destination->getDB()};
  NLLibrary* owner(size_t offset) const {
    for (const auto& source : sources)
      if (offset >= source.offset && offset < source.offset + source.size) return source.library;
    return destination;
  }
  // Concatenation order between libraries is not VHDL declaration order.
  bool precedes(size_t use, size_t declaration) const {
    // Declaration order applies within a unit, not between registered units.
    const auto unitStart = [&](size_t offset) {
      size_t start = 0;
      const auto consider = [&](size_t candidate) {
        if (candidate <= offset) start = std::max(start, candidate);
      };
      for (const auto& package : syntax.packages) consider(package.name.span.start.offset);
      for (const auto& entity : syntax.entities) consider(entity.span.start.offset);
      for (const auto& architecture : syntax.architectures) consider(architecture.span.start.offset);
      return start;
    };
    return owner(use) == owner(declaration) && use < declaration &&
        unitStart(use) == unitStart(declaration);
  }
  size_t start(NLLibrary* library) const {
    for (const auto& source : sources) if (source.library == library) return source.offset;
    return 0;
  }
  NLLibrary* resolve(NLLibrary* work, const std::string& name) const {
    if (name == "work") return work;
    NLLibrary* result = nullptr;
    try {
      result = findHDLLibrary(work->getDB(), name);
    } catch (const NLException& error) {
      fail(error.what());
    }
    if (!result) fail("missing VHDL library: " + name);
    return result;
  }
};

struct SubtypeBinding {
  vhdl::TypeMark type;
  size_t offset;
};
using SubtypeMap = std::map<std::string, SubtypeBinding>;

struct StaticScalar {
  int64_t value = 0;
  bool boolean = false;
};
struct GenericValue {
  StaticScalar scalar;
  // Logic bits in declaration order, independent of the caller's netlist.
  std::optional<std::string> bits;
  std::optional<std::string> text;
  std::optional<double> real;
  std::optional<Shape> compositeShape;
  // Top actuals need the formal's type and any preceding generic bindings.
  std::optional<std::string> external;
};
using GenericValues = std::map<std::string, GenericValue>;

class RTLConstructor {
  struct LocalBindings;
  struct StaticScope;
 public:
  RTLConstructor(SNLDesign* design, const vhdl::EntityDeclaration& entity,
                 const vhdl::ArchitectureBody& architecture,
                 const vhdl::DesignFile& syntax, const LibraryContext& libraries,
                 GenericValues generics,
                 std::function<SNLDesign*(NLLibrary*, const std::string&, const GenericValues&)> build):
      design_(design), entity_(entity), architecture_(architecture), syntax_(syntax), libraryContext_(libraries),
      work_(libraries.owner(entity.span.start.offset)),
      genericOverrides_(std::move(generics)), build_(std::move(build)) {}

  void inheritStaticScope(const RTLConstructor& scope) {
    work_ = scope.work_;
    libraries_ = scope.libraries_;
    imported_ = scope.imported_;
    selectedBuiltins_ = scope.selectedBuiltins_;
    stdLogic_ = scope.stdLogic_;
    numeric_ = scope.numeric_;
    unsigned_ = scope.unsigned_;
    arith_ = scope.arith_;
    signed_ = scope.signed_;
    textio_ = scope.textio_;
    integers_ = scope.integers_;
    booleans_ = scope.booleans_;
    strings_ = scope.strings_;
    reals_ = scope.reals_;
    locallyStaticIntegers_ = scope.locallyStaticIntegers_;
    subtypes_ = scope.subtypes_;
    functions_ = scope.functions_;
    localFunctionEnvironments_ = scope.localFunctionEnvironments_;
    records_ = scope.records_;
    recordOffsets_ = scope.recordOffsets_;
    arrays_ = scope.arrays_;
    arrayTypeOffsets_ = scope.arrayTypeOffsets_;
    arrayTypeRanges_ = scope.arrayTypeRanges_;
    arrayDeclarations_ = scope.arrayDeclarations_;
    enumerations_ = scope.enumerations_;
    objects_ = scope.objects_;
    enumLiterals_ = scope.enumLiterals_;
    integerTables_ = scope.integerTables_;
    aliases_ = scope.aliases_;
  }

  void prepareEntity() {
    DiagnosticScope location(entity_.span);
    context(entity_.context);
    interfaceBindings_ = std::make_unique<LocalBindings>(*this);
    for (const auto& generic : entity_.generics) {
      DiagnosticScope location(generic.span);
      const auto type = key(generic.type.name);
      const bool vector = type == "bit_vector" || type == "std_logic_vector" ||
          type == "std_ulogic_vector" || type == "unsigned" || type == "signed";
      const bool logic = type == "bit" || type == "std_logic" || type == "std_ulogic";
      const auto resolvedType = resolveSubtype(generic.type);
      const auto base = key(resolvedType.name);
      const bool composite = arrays_.contains(base) || records_.contains(base);
      const bool unconstrained = arrays_.contains(base) && arrayDeclarations_.at(base)->indexSubtype &&
          !resolvedType.constraint;
      const bool enumeration = enumerations_.contains(type);
      if (!composite && !vector && !logic && !enumeration && type != "real" && type != "integer" && type != "natural" && type != "positive" && type != "boolean" && type != "string")
        fail("RTL generics require an integer subtype, boolean, real, enumeration, string, bit, constrained logic vector, or supported composite type");
      std::optional<Shape> target;
      if (type == "string") {
        if (generic.type.constraint) fail("constrained string generics are unsupported");
        target = Shape{{"string"}, {}};
      } else if (type == "real") {
        if (generic.type.constraint) fail("constrained real generics are unsupported");
        target = Shape{{"real"}, {}};
      } else if (composite || vector || logic || enumeration) {
        target = shape(generic.type, unconstrained);
        if (!unconstrained) target->size();
      }
      for (const auto& name : generic.names) {
        DiagnosticScope location(name.span);
        const auto id = key(name);
        if (!generic.defaultValue && !genericOverrides_.contains(id))
          fail("missing generic value: " + id);
        if (interfaceBindings_->names.contains(id)) fail("duplicate generic");
        const auto* expected = target ? &*target : nullptr;
        const auto* openArray = unconstrained ? arrayDeclarations_.at(base) : nullptr;
        if (genericOverrides_.contains(id)) {
          auto& actual = genericOverrides_.at(id);
          if (actual.external) {
            actual = externalGenericValue(name, *actual.external, expected, openArray);
          } else if (genericActual_) {
            actual = genericActual_(id, expected, openArray);
          }
        }
        auto value = genericOverrides_.contains(id) ? genericOverrides_.at(id) :
            genericValue(*generic.defaultValue, expected, openArray);
        if (composite) {
          if (!value.compositeShape || !value.bits ||
              (openArray && value.compositeShape->ranges.empty()))
            fail("composite generic type mismatch: " + id);
          auto effective = *target;
          if (openArray) effective.ranges.front() = value.compositeShape->ranges.front();
          if (!compatible(effective, *value.compositeShape) || effective.size() != value.bits->size())
            fail("composite generic type or length mismatch: " + id);
          value.compositeShape = std::move(effective);
        }
        if (retainingIntent()) {
          auto record = intentDeclaration(name, "generic");
          record["declared_type"] = declaredTypeIntent(generic.type, unconstrained ? nullptr : expected);
          record["default_expression"] = expressionIntent(generic.defaultValue.get());
          record["overridden"] = genericOverrides_.contains(id);
          if (value.real) {
            record["effective_value"] = realLiteral(*value.real);
            record["value_format"] = "real_literal";
          } else if (value.text) record["effective_value"] = *value.text;
          else if (value.bits) {
            record["effective_value"] = *value.bits;
            record["value_format"] = "bits_in_declaration_order";
            if (value.compositeShape) record["resolved_type"] = shapeIntent(*value.compositeShape);
          } else if (value.scalar.boolean) record["effective_value"] = bool(value.scalar.value);
          else record["effective_value"] = value.scalar.value;
          if (!genericOverrides_.contains(id)) record["default_value"] = record["effective_value"];
          else if (!generic.defaultValue) record["default_value_status"] = "absent";
          else if (!composite && pureIntentScalar(*generic.defaultValue)) {
            try {
              const auto defaultValue = scalar(*generic.defaultValue);
              record["default_value"] = defaultValue.boolean ? Intent(bool(defaultValue.value)) : Intent(defaultValue.value);
            } catch (const NLException&) {
              // An overridden default need not be evaluable in this context.
              record["default_value_status"] = "unavailable";
            }
          } else if (generic.defaultValue && type == "string" && staticString(*generic.defaultValue)) {
            record["default_value"] = stringValue(*generic.defaultValue);
          } else record["default_value_status"] = "unsupported_without_additional_elaboration";
          intentDeclarations_.emplace_back(record);
        }
        resolvedGenerics_[id] = value;
        SNLHDLParameter parameter;
        parameter.name = id;
        if (value.real) {
          parameter.literal = realLiteral(*value.real);
          parameter.nameValue = SNLHDLSpecialization::integerValue(parameter.literal);
        } else if (value.text) {
          parameter.literal = "\"";
          for (const char c : *value.text) {
            parameter.literal += c;
            if (c == '"') parameter.literal += c;
          }
          parameter.literal += '"';
          const auto readableString = SNLHDLSpecialization::identifierValue(*value.text);
          if (readableString == *value.text) parameter.nameValue = readableString;
        } else if (value.compositeShape) {
          size_t offset = 0;
          parameter.literal = compositeLiteral(*value.compositeShape, *value.bits, offset);
        } else if (value.bits && enumeration) {
          size_t index = 0;
          for (const char bit : *value.bits) index = 2 * index + (bit == '1');
          if (index >= target->enumeration->literals.size()) fail("invalid enumeration generic value");
          parameter.literal = key(target->enumeration->literals[index]);
          parameter.nameValue = parameter.literal;
        } else if (value.bits) {
          parameter.nameValue = SNLHDLSpecialization::bitValue(*value.bits, logic);
          const bool binary = value.bits->find_first_not_of("01") == std::string::npos;
          parameter.literal = logic ? "'" + *value.bits + "'" :
              binary && value.bits->size() % 4 == 0 ?
              "x\"" + parameter.nameValue->substr(1) + "\"" : "\"" + *value.bits + "\"";
        } else {
          parameter.literal = value.scalar.boolean ? (value.scalar.value ? "true" : "false") :
              std::to_string(value.scalar.value);
          parameter.nameValue = SNLHDLSpecialization::integerValue(parameter.literal);
        }
        parameter.identity = type + ":" + parameter.literal;
        if (openArray) {
          const auto& bounds = value.compositeShape->ranges.front();
          parameter.identity += ":" + std::to_string(bounds.left) + (bounds.ascending ? " to " : " downto ") +
              std::to_string(bounds.right);
        }
        specializationParameters_.push_back(std::move(parameter));
        interfaceBindings_->declare(id);
        if (retainingIntent()) intentBindings_[id] = intentDeclarations_.back();
        if (type == "real") {
          if (!value.real) fail("real generic requires a static real value: " + id);
          reals_.emplace(id, *value.real);
        } else if (type == "string") {
          if (!value.text) fail("string generic requires a static string value: " + id);
          strings_.emplace(id, *value.text);
        } else if (composite || vector || logic || enumeration) {
          const auto& objectShape = composite ? *value.compositeShape : *target;
          if (!value.bits || value.bits->size() != objectShape.size()) fail("vector generic type or length mismatch: " + id);
          Value object{objectShape, {}};
          const Shape logicBit{{"std_logic"}, {}};
          for (char bit : *value.bits)
            object.bits.push_back(logicLiteral(bit, composite ? logicBit : objectShape));
          objects_.emplace(id, Object{std::move(object), false, false, false, true});
        } else {
          if (value.real || value.text || value.bits || value.scalar.boolean != (type == "boolean")) fail("generic value type mismatch: " + id);
          if (type == "boolean" && generic.type.constraint) fail("boolean generic constraints are unsupported");
          if (generic.type.constraint) {
            try {
              range(*generic.type.constraint).position(value.scalar.value);
            } catch (const NLException& error) {
              fail("generic " + id + ": " + error.what());
            }
          }
          const auto bounds = predefinedIntegerBounds(type);
          if (bounds && (value.scalar.value < bounds->left || value.scalar.value > bounds->right))
            fail("generic value violates its subtype: " + id);
          if (value.scalar.boolean) booleans_.emplace(id, value.scalar.value);
          else integers_.emplace(id, value.scalar.value);
        }
      }
    }
  }

  const auto& specializationParameters() const { return specializationParameters_; }

  bool staticString(const Expr& expr) const {
    return expr.kind == Expr::Kind::StringLiteral ||
        (expr.kind == Expr::Kind::Name && strings_.contains(key(expr))) ||
        (expr.kind == Expr::Kind::Binary && expr.text == "&" && staticString(*expr.left) && staticString(*expr.right));
  }

  std::string stringValue(const Expr& expr) const {
    if (expr.kind == Expr::Kind::Name && strings_.contains(key(expr))) return strings_.at(key(expr));
    if (expr.kind == Expr::Kind::Binary && expr.text == "&") return stringValue(*expr.left) + stringValue(*expr.right);
    if (expr.kind == Expr::Kind::StringLiteral) {
      std::string result;
      for (size_t i = 1; i + 1 < expr.text.size(); ++i) {
        result += expr.text[i];
        if (expr.text[i] == '"' && i + 2 < expr.text.size() && expr.text[i + 1] == '"') ++i;
      }
      return result;
    }
    fail("string generic actual must be a static string");
  }

  std::optional<StaticScalar> stringAttribute(const Expr& expr) const {
    if (expr.kind != Expr::Kind::Attribute || !expr.left || expr.left->kind != Expr::Kind::Name ||
        !strings_.contains(key(*expr.left))) return std::nullopt;
    const auto size = int64_t(strings_.at(key(*expr.left)).size());
    const auto name = key(expr);
    if (name == "length") return StaticScalar{size, false};
    if (name == "left" || name == "low") return StaticScalar{1, false};
    if (name == "right" || name == "high") return StaticScalar{size, false};
    if (name == "ascending") return StaticScalar{1, true};
    fail("unsupported string generic attribute: " + name);
  }

  static std::string realLiteral(double value) {
    // Floating-point to_chars requires macOS 13.3. Find the shortest
    // round-tripping precision using streams available on macOS 11 instead.
    // Use the classic locale for both directions, including under a caller's
    // custom global locale, and canonicalize negative zero.
    value = value == 0 ? 0.0 : value;
    std::ostringstream formatted;
    formatted.imbue(std::locale::classic());
    std::string scientific;
    int precision = 0;
    for (; precision < std::numeric_limits<double>::max_digits10; ++precision) {
      formatted.str({});
      formatted << std::scientific << std::setprecision(precision) << value;
      scientific = formatted.str();
      std::istringstream literal(scientific);
      literal.imbue(std::locale::classic());
      double roundTrip = 0;
      literal >> roundTrip;
      const bool representableTinyValue = roundTrip != 0 &&
          std::abs(roundTrip) <= std::numeric_limits<double>::min();
      if (roundTrip == value && (!literal.fail() || representableTinyValue)) break;
    }
    if (precision == std::numeric_limits<double>::max_digits10)
      fail("cannot format real generic");
    // Match to_chars' choice of the shorter fixed/scientific spelling, with
    // fixed winning ties. Format fixed from the value itself so large integer
    // values retain their exact digits rather than a rounded significand.
    const auto decimalExponent = std::stoi(scientific.substr(scientific.find('e') + 1));
    formatted.str({});
    formatted << std::fixed << std::setprecision(std::max(0, precision - decimalExponent)) << value;
    std::string text = formatted.str();
    if (scientific.size() < text.size()) text = scientific;
    const auto exponent = text.find_first_of("eE");
    if (text.substr(0, exponent).find('.') == std::string::npos)
      text.insert(exponent == std::string::npos ? text.size() : exponent, ".0");
    return text;
  }

  double realValue(const Expr& expr) {
    double value;
    if (expr.kind == Expr::Kind::RealLiteral) {
      std::string text;
      for (char c : expr.text) if (c != '_') text += c;
      // Floating-point from_chars is unavailable in older supported libc++.
      // The classic locale keeps source literals independent of the host locale.
      std::istringstream literal(text);
      literal.imbue(std::locale::classic());
      value = 0;
      literal >> std::noskipws >> value;
      // Some libraries set failbit for representable subnormals, including
      // values rounding to the smallest normal. Preserve those, but reject
      // overflow and nonzero literals that underflow to zero.
      const bool representableTinyValue = value != 0 &&
          std::abs(value) <= std::numeric_limits<double>::min();
      // Other libraries underflow to zero without setting failbit. Exponent
      // digits do not make an otherwise zero significand nonzero.
      const auto significandEnd = text.begin() + std::min(text.find_first_of("eE"), text.size());
      const bool nonzeroSignificand = std::any_of(text.begin(), significandEnd,
          [](char digit) { return digit >= '1' && digit <= '9'; });
      if (!literal.eof() || literal.bad() || (literal.fail() && !representableTinyValue) ||
          (value == 0 && nonzeroSignificand))
        fail("unsupported real generic literal");
    } else if (expr.kind == Expr::Kind::Name && reals_.contains(key(expr))) value = reals_.at(key(expr));
    else if (expr.kind == Expr::Kind::Unary && (expr.text == "+" || expr.text == "-"))
      value = (expr.text == "-" ? -1 : 1) * realValue(*expr.left);
    else if (expr.kind == Expr::Kind::Binary) {
      const auto left = realValue(*expr.left), right = realValue(*expr.right);
      if (expr.text == "+") value = left + right;
      else if (expr.text == "-") value = left - right;
      else if (expr.text == "*") value = left * right;
      else if (expr.text == "/") {
        if (right == 0) fail("division by zero in real generic");
        value = left / right;
      } else fail("unsupported real generic operator");
    } else fail("real generic requires a static real expression");
    if (!std::isfinite(value)) fail("non-finite real generic value");
    return value;
  }

  std::string compositeLiteral(const Shape& type, const std::string& bits, size_t& offset) {
    const auto enumLiteral = [](const vhdl::EnumerationTypeDeclaration* enumeration, int64_t ordinal) {
      // The lexer consumes single-byte graphic characters in VHDL literals.
      if (enumeration == &standardCharacter() && ordinal >= 160)
        return std::string{"'"} + static_cast<char>(ordinal) + "'";
      return key(enumeration->literals.at(ordinal));
    };
    if (!type.ranges.empty()) {
      if (type.declarations.empty() || !type.declarations.front()) {
        const auto width = type.size();
        const auto literal = "\"" + bits.substr(offset, width) + "\"";
        offset += width;
        return literal;
      }
      auto element = type;
      element.removeOuterType();
      element.ranges.erase(element.ranges.begin());
      const auto& bounds = type.ranges.front();
      std::string literal = "(";
      for (size_t i = 0; i < bounds.size(); ++i) {
        if (i) literal += ", ";
        if (bounds.size() == 1) {
          literal += bounds.indexEnumeration ? enumLiteral(bounds.indexEnumeration, bounds.left) :
              std::to_string(bounds.left);
          literal += " => ";
        }
        literal += compositeLiteral(element, bits, offset);
      }
      return literal + ")";
    }
    if (!type.fields.empty()) {
      std::string literal = "(";
      for (const auto& [name, field] : type.fields) {
        if (literal.size() > 1) literal += ", ";
        literal += name + " => " + compositeLiteral(*field, bits, offset);
      }
      return literal + ")";
    }
    if (type.integerWidth || type.enumeration) {
      const auto width = type.size();
      int64_t value = type.signedInteger && bits.at(offset) == '1' ? -1 : 0;
      for (size_t i = 0; i < width; ++i) value = value * 2 + (bits.at(offset++) == '1');
      if (type.enumeration) return enumLiteral(type.enumeration, value);
      return std::to_string(value);
    }
    const auto bit = bits.at(offset++);
    if (type.types.front() == "boolean") return bit == '1' ? "true" : "false";
    return std::string{"'"} + bit + "'";
  }

  GenericValue externalGenericValue(const vhdl::Name& name, const std::string& text,
                                    const Shape* expected, const vhdl::ArrayTypeDeclaration* openArray) {
    if (expected && expected->types == std::vector<std::string>{"string"} && !text.starts_with('"'))
      return {{}, {}, text};
    vhdl::ParseDiagnostic diagnostic;
    auto expression = vhdl::Parser::parseExpression(text, diagnostic);
    if (!expression) fail("invalid value for generic " + key(name) + ": " + diagnostic.message);
    // External expressions have no location in the compilation buffer.
    expression->span = name.span;
    try {
      return genericValue(*expression, expected, openArray);
    } catch (const NLException& error) {
      fail("invalid value for generic " + key(name) + ": " + error.what());
    }
  }

  GenericValue genericValue(const Expr& actual, const Shape* expected,
                            const vhdl::ArrayTypeDeclaration* openArray) {
    DiagnosticScope location(actual.span);
    if (expected && expected->types == std::vector<std::string>{"real"})
      return {{}, {}, {}, realValue(actual)};
    if (expected && expected->types == std::vector<std::string>{"string"})
      return {{}, {}, stringValue(actual)};
    if (!expected) return {scalar(actual), {}};
    const bool composite = !expected->declarations.empty();
    auto effective = *expected;
    const auto value = [&] {
      if (!openArray) return expression(actual, State{}, expected);
      if (actual.kind == Expr::Kind::Aggregate || actual.kind == Expr::Kind::Others) {
        const auto domain = arrayIndexDomain(*openArray, effective.ranges.front().indexEnumeration);
        effective.ranges.front() = arrayAggregateBounds(actual, domain, effective);
        return expression(actual, State{}, &effective);
      }
      auto actualValue = expression(actual, State{});
      if (actualValue.shape.ranges.empty()) fail("unconstrained array generic requires an array actual");
      effective.ranges.front() = actualValue.shape.ranges.front();
      if (!compatible(effective, actualValue.shape)) fail("composite generic type or length mismatch");
      return actualValue;
    }();
    if (composite && (!effective.size() || value.shape.dynamicBounds))
      fail("composite generic requires non-null static bounds");
    GenericValue result{{}, staticGenericBits(value, composite)};
    if (composite) result.compositeShape = std::move(effective);
    return result;
  }

  std::string staticGenericBits(const Value& value, bool composite) {
    std::string bits;
    for (auto* bit : value.bits) {
      const auto binary = constantValue(bit);
      if (binary) bits += *binary ? '1' : '0';
      else if (bit && bit->isConstantX()) bits += 'X';
      else if (bit && bit->isConstantZ()) bits += 'Z';
      else fail(composite ? "composite generic actual must be static" : "logic generic actual must be static");
    }
    return bits;
  }

  const auto& getInitializationFiles() const { return *initializationFiles_; }
  const auto& getUnboundComponent() const { return unboundComponent_; }

  void retainPackages(NLLibrary* library) {
    if (!libraryContext_.intentSession) return;
    captureIntent_ = true;
    for (const auto& package : syntax_.packages) {
      if (package.body || libraryContext_.owner(package.name.span.start.offset) != library) continue;
      intentBindings_.clear();
      for (const auto& enumeration : package.enumerationTypes) {
        auto record = intentDeclaration(enumeration.name, "type");
        record["resolved_type"] = shapeIntent(Shape{{key(enumeration.name)}, {}, 0, {}, &enumeration});
        rememberIntent(enumeration.name, std::move(record));
      }
      for (const auto& subtype : package.subtypes) {
        auto record = intentDeclaration(subtype.name, "subtype");
        record["base_type"] = declaredTypeIntent(subtype.type);
        record["resolution_status"] = "unavailable_without_elaboration";
        rememberIntent(subtype.name, std::move(record));
      }
      for (const auto& constant : package.constants) for (const auto& name : constant.object.names) {
        auto record = intentDeclaration(name, "constant");
        record["declared_type"] = declaredTypeIntent(constant.object.type);
        record["expression"] = expressionIntent(constant.value.get());
        record["value_status"] = "unavailable_without_elaboration";
        rememberIntent(name, std::move(record));
      }
      for (const auto& array : package.arrayTypes) {
        auto record = intentDeclaration(array.name, "type");
        record["element_type"] = declaredTypeIntent(array.elementType);
        record["resolution_status"] = "unavailable_without_elaboration";
        rememberIntent(array.name, std::move(record));
      }
      for (const auto& recordType : package.recordTypes) {
        auto record = intentDeclaration(recordType.name, "type");
        IntentList fields;
        for (const auto& field : recordType.fields) for (const auto& name : field.names)
          fields.emplace_back(IntentDict{{"name", name.spelling}, {"declared_type", declaredTypeIntent(field.type)}});
        record["fields"] = std::move(fields);
        record["resolution_status"] = "unavailable_without_elaboration";
        rememberIntent(recordType.name, std::move(record));
      }
    }
    VHDLIntent::attach(library, libraryContext_.intentSession,
        IntentDict{{"status", "available"}, {"language", "vhdl"}, {"analysis", "package_declarations"},
            {"declarations", intentDeclarations_}});
  }

  void run() {
    DiagnosticScope location(entity_.span);
    captureIntent_ = true;
    prepareEntity();
    std::vector<Shape> portShapes;
    for (const auto& port : entity_.ports) {
      DiagnosticScope location(port.span);
      if (port.mode == vhdl::PortMode::Linkage)
        fail("RTL port '" + port.names.front().spelling + "': linkage ports are unsupported");
      if (port.mode == vhdl::PortMode::InOut && port.defaultValue)
        fail("RTL port '" + port.names.front().spelling + "': inout port defaults are unsupported");
      portShapes.push_back(shape(port.type));
    }
    // Ports become visible after the interface clause; generic objects are
    // already visible while resolving its bounds.
    for (size_t i = 0; i < entity_.ports.size(); ++i) {
      const auto& port = entity_.ports[i];
      DiagnosticScope location(port.span);
      const bool output = port.mode != vhdl::PortMode::In;
      const auto initial = output && port.defaultValue ?
          std::optional<Value>{initializer(*port.defaultValue, portShapes[i])} : std::nullopt;
      for (const auto& name : port.names) {
        interfaceBindings_->declare(key(name));
        objectIntent(name, port.type, portShapes[i], "port");
        const auto direction = port.mode == vhdl::PortMode::In ? SNLTerm::Direction::Input :
            port.mode == vhdl::PortMode::InOut ? SNLTerm::Direction::InOut : SNLTerm::Direction::Output;
        addObject(name, portShapes[i], false, false, direction);
        if (initial) {
          const auto& bits = objects_.at(key(name)).value.bits;
          for (size_t bit = 0; bit < bits.size(); ++bit) {
            portInitialValues_.insert(bits[bit]);
            initialValues_[bits[bit]] = initial->bits[bit];
            initialDeclarations_[bits[bit]] = {name.spelling, port.span};
          }
        }
      }
    }
    context(architecture_.context);
    std::set<std::string> localComponents;
    for (const auto& component : architecture_.components) {
      const auto name = key(component.name);
      if (!localComponents.insert(name).second) fail("duplicate local component: " + name);
      components_[name] = &component;
    }
    LocalBindings architectureBindings(*this);
    architectureBindings.names = interfaceBindings_->names;
    declarations(architecture_.arrayTypes, architecture_.constants, architecture_.recordTypes,
                 architecture_.signals, architecture_.enumerationTypes, architecture_.functions, architecture_.subtypes,
                 &architectureBindings, architecture_.aliases, architecture_.sharedVariables);
    inferMemories(architecture_);
    checkLabels(architecture_);
    State empty;
    for (const auto& assignment : architecture_.assignments)
      concurrent(assignment, empty);
    lowerNestedScopes(architecture_, empty, "");
    for (const auto& instance : architecture_.instantiations) lowerInstance(instance);
    for (const auto& process : architecture_.processes)
      if (!lowerSharedMemoryPort(process)) lowerProcess(process);
    finalizeMemories();
    finalizeSharedMemories();
    // A signal with no elaborated driver retains its declaration value for
    // the entire simulation, including when a generate removes its only writer.
    const auto initializeUndriven = [&](const Object& object) {
      if (object.input || object.variable || object.constant) return;
      for (auto* bit : object.value.bits) {
        if (memoryStorageBits_.contains(bit)) continue;
        const auto initial = initialValues_.find(bit);
        if (initial != initialValues_.end() && !drivers_.contains(bit))
          drive(bit, initial->second);
      }
    };
    for (const auto& [name, object] : objects_) initializeUndriven(object);
    for (const auto& [name, object] : generatedObjects_) initializeUndriven(object);
    checkInitialValues();
    for (const auto& [name, object] : objects_)
      if (!memories_.contains(name)) warnIfUndriven(object.declaration.spelling, object);
    for (const auto& [name, object] : generatedObjects_) warnIfUndriven(name, object);
    NLDB0::registerMemoryReads(design_);
    if (retainingIntent()) VHDLIntent::attach(design_, libraryContext_.intentSession,
        IntentDict{{"status", "available"}, {"language", "vhdl"},
            {"entity", intentDeclaration(entity_.name, "entity")},
            {"architecture", intentDeclaration(architecture_.name, "architecture")},
            {"context", design_->getName().getString()}, {"declarations", intentDeclarations_}});
  }

 private:
  using Intent = VHDLIntentValue;
  using IntentDict = Intent::Dict;
  using IntentList = Intent::List;

  bool retainingIntent() const { return captureIntent_ && libraryContext_.intentSession; }

  IntentDict intentDeclaration(const vhdl::Name& name, const char* kind) const {
    const auto offset = name.span.start.offset;
    auto* owner = libraryContext_.owner(offset);
    std::string unit, unitKind;
    size_t closest = 0;
    const auto consider = [&](const vhdl::Name& candidate, const char* candidateKind) {
      const auto start = candidate.span.start.offset;
      if (start <= offset && start >= closest && libraryContext_.owner(start) == owner) {
        closest = start;
        unit = candidate.spelling;
        unitKind = candidateKind;
      }
    };
    for (const auto& package : syntax_.packages) consider(package.name, package.body ? "package_body" : "package");
    for (const auto& entity : syntax_.entities) consider(entity.name, "entity");
    for (const auto& architecture : syntax_.architectures) consider(architecture.name, "architecture");
    IntentList scopes;
    const auto addScope = [&](const vhdl::SourceSpan& span, const std::string& display, const char* kind) {
      if (span.start.offset <= offset && offset < span.end.offset)
        scopes.emplace_back(IntentDict{{"id", "scope:" + std::to_string(owner->getID()) + ":" +
            std::to_string(span.start.offset)}, {"name", display}, {"kind", kind}});
    };
    const auto visit = [&](const auto& self, const auto& scope) -> void {
      for (const auto& process : scope.processes) {
        addScope(process.span, process.label ? process.label->spelling : std::string{}, "process");
        for (const auto& function : process.functions) addScope(function.span, function.name.spelling, "subprogram");
      }
      for (const auto& function : scope.functions) addScope(function.span, function.name.spelling, "subprogram");
      for (const auto& block : scope.blocks) {
        addScope(block.span, block.label.spelling, "block");
        self(self, block);
      }
      for (const auto& generate : scope.generates) {
        self(self, generate);
        for (const auto& branch : generate.alternatives) self(self, branch);
      }
    };
    for (const auto& architecture : syntax_.architectures) visit(visit, architecture);
    const auto ref = libraryContext_.sourceMap.reference(name.span);
    return {{"id", "decl:" + std::to_string(owner->getID()) + ":" + std::to_string(offset)},
        {"name", name.spelling}, {"canonical_name", key(name)}, {"kind", kind},
        {"library", owner->getName().getString()}, {"owner", unit}, {"owner_kind", unitKind},
        {"scope", objectPrefix_}, {"lexical_scopes", std::move(scopes)},
        {"source", IntentDict{{"file", ref.range.file.getString()}, {"line", int64_t(ref.range.line)},
            {"column", int64_t(ref.range.column)}}}};
  }

  // Restrict additional default queries to the existing, side-effect-free
  // scalar evaluator. In particular, never call a user function or create bits.
  bool pureIntentScalar(const Expr& expression) const {
    if (expression.kind == Expr::Kind::IntegerLiteral) return true;
    if (expression.kind == Expr::Kind::Name)
      return integers_.contains(key(expression)) || booleans_.contains(key(expression)) ||
          key(expression) == "true" || key(expression) == "false";
    if (expression.kind == Expr::Kind::Unary)
      return expression.left && pureIntentScalar(*expression.left);
    if (expression.kind == Expr::Kind::Binary)
      return expression.left && expression.right && pureIntentScalar(*expression.left) && pureIntentScalar(*expression.right);
    return false;
  }

  Intent expressionIntent(const Expr* expression) const {
    if (!expression) return {};
    IntentList dependencies;
    const auto walk = [&](const auto& self, const Expr& expr) -> void {
      if (expr.kind == Expr::Kind::Name) {
        const auto found = intentBindings_.find(key(expr));
        IntentDict dependency{{"name", expr.text}, {"status", "unresolved"}};
        if (found != intentBindings_.end() && !(enumLiterals_.contains(key(expr)) && enumLiterals_.at(key(expr)).size() > 1)) {
          const auto& declaration = std::get<IntentDict>(found->second.value);
          dependency["declaration_id"] = declaration.at("id");
          dependency["scope"] = declaration.at("scope");
          dependency["status"] = "resolved";
        }
        dependencies.emplace_back(std::move(dependency));
      }
      const bool indexedCall = expr.kind == Expr::Kind::Indexed && expr.left &&
          expr.left->kind == Expr::Kind::Name && functions_.contains(key(*expr.left));
      if (expr.kind == Expr::Kind::Call || expr.kind == Expr::Kind::Selected || indexedCall)
        dependencies.emplace_back(IntentDict{{"name", expr.text}, {"status", "unsupported"},
            {"reason", "call or selected-name dependency resolution is not retained"}});
      if (expr.left) self(self, *expr.left);
      if (expr.right) self(self, *expr.right);
      if (expr.condition) self(self, *expr.condition);
      for (const auto& element : expr.elements) self(self, *element);
    };
    walk(walk, *expression);
    const auto start = std::min(expression->span.start.offset, libraryContext_.source.size());
    const auto end = std::min(expression->span.end.offset, libraryContext_.source.size());
    const auto ref = libraryContext_.sourceMap.reference(expression->span);
    return IntentDict{{"text", std::string(libraryContext_.source.substr(start, end >= start ? end - start : 0))},
        {"dependencies", std::move(dependencies)},
        {"source", IntentDict{{"file", ref.range.file.getString()}, {"line", int64_t(ref.range.line)},
            {"column", int64_t(ref.range.column)}}}};
  }

  Intent shapeIntent(const Shape& type) const {
    const auto enumerationIntent = [&](const vhdl::EnumerationTypeDeclaration* enumeration) -> Intent {
      if (enumeration == &standardCharacter())
        return IntentDict{{"name", "character"}, {"canonical_name", "character"}, {"kind", "type"},
            {"identity_status", "builtin"}, {"library", "std"}, {"owner", "standard"}, {"owner_kind", "package"}};
      const auto definition = intentNominalTypes_.find(enumeration);
      return definition == intentNominalTypes_.end() ?
          Intent(intentDeclaration(enumeration->name, "type")) : definition->second;
    };
    IntentDict result{{"status", "available"}, {"width", int64_t(type.declaredSize())},
        {"name", type.types.empty() ? std::string{} : type.types.front()}};
    IntentList ranges;
    for (const auto& range : type.ranges) {
      IntentDict bounds{{"left", range.left}, {"right", range.right},
          {"direction", range.ascending ? "to" : "downto"}, {"length", int64_t(range.length())},
          {"index_kind", range.indexEnumeration ? "enumeration" : "integer"}};
      if (range.indexEnumeration) bounds["index_type"] = enumerationIntent(range.indexEnumeration);
      ranges.emplace_back(std::move(bounds));
    }
    result["ranges"] = std::move(ranges);
    if (!type.ranges.empty()) {
      result["kind"] = "array";
      result["element_type"] = shapeIntent(type.element());
    } else if (type.enumeration) {
      result["kind"] = "enumeration";
      result["declaration"] = enumerationIntent(type.enumeration);
      result["encoding"] = "unsigned_binary_ordinal";
      IntentList literals;
      for (size_t i = 0; i < type.enumeration->literals.size(); ++i) {
        const auto& literal = type.enumeration->literals[i];
        literals.emplace_back(IntentDict{{"name", literal.spelling}, {"ordinal", int64_t(i)},
            {"representation", int64_t(i)}});
      }
      result["literals"] = std::move(literals);
    } else if (!type.fields.empty()) {
      result["kind"] = "record";
      IntentList fields;
      const auto declaration = type.declarations.empty() ? intentRecordFields_.end() :
          intentRecordFields_.find(type.declarations.front());
      size_t position = 0;
      for (const auto& [name, field] : type.fields) {
        IntentDict item{{"name", name}};
        if (declaration != intentRecordFields_.end() && position < declaration->second.size())
          item = std::get<IntentDict>(declaration->second[position].value);
        item["type"] = shapeIntent(*field);
        fields.emplace_back(std::move(item));
        ++position;
      }
      result["fields"] = std::move(fields);
    } else result["kind"] = type.integerWidth ? "integer" : "scalar";
    // Resolve nominal declarations using elaborator identity.
    const void* nominal = type.declarations.empty() ? nullptr : type.declarations.front();
    if (const auto found = intentNominalTypes_.find(nominal); found != intentNominalTypes_.end())
      result["declaration"] = found->second;
    return result;
  }

  Intent declaredTypeIntent(const vhdl::TypeMark& type, const Shape* resolved = nullptr) const {
    IntentDict result{{"name", type.name.spelling}, {"canonical_name", key(type.name)}};
    const auto found = intentBindings_.find(key(type.name));
    if (found != intentBindings_.end())
      result["declaration_id"] = std::get<IntentDict>(found->second.value).at("id");
    else {
      static const std::set<std::string> builtins{"bit", "bit_vector", "boolean", "integer", "natural", "positive",
          "character", "string", "std_logic", "std_ulogic", "std_logic_vector", "std_ulogic_vector", "signed", "unsigned"};
      if (builtins.contains(key(type.name))) {
        result["identity_status"] = "builtin";
        result["builtin_type"] = key(type.name);
      } else result["identity_status"] = "unavailable";
    }
    if (type.constraint) {
      result["constraint"] = IntentDict{{"direction", type.constraint->ascending ? "to" : "downto"},
          {"left_expression", expressionIntent(type.constraint->leftExpression.get())},
          {"right_expression", expressionIntent(type.constraint->rightExpression.get())}};
    }
    if (resolved) {
      result["resolved"] = shapeIntent(*resolved);
      const auto subtype = subtypes_.find(key(type.name));
      if (subtype != subtypes_.end() && subtype->second.type.constraint) {
        const auto& bounds = *subtype->second.type.constraint;
        result["subtype_constraint"] = IntentDict{{"left", bounds.left}, {"right", bounds.right},
            {"direction", bounds.ascending ? "to" : "downto"}};
      }
    } else result["resolution_status"] = "unavailable";
    return result;
  }

  void rememberIntent(const vhdl::Name& name, IntentDict record) {
    if (!retainingIntent()) return;
    intentBindings_[key(name)] = record;
    intentDeclarations_.emplace_back(std::move(record));
  }

  void constantIntent(const vhdl::ConstantDeclaration& declaration) {
    if (!retainingIntent()) return;
    for (const auto& name : declaration.object.names) {
      auto record = intentDeclaration(name, "constant");
      record["expression"] = expressionIntent(declaration.value.get());
      record["declared_type"] = declaredTypeIntent(declaration.object.type);
      const auto id = key(name);
      if (integers_.contains(id)) record["effective_value"] = integers_.at(id);
      else if (booleans_.contains(id)) record["effective_value"] = bool(booleans_.at(id));
      else if (strings_.contains(id)) record["effective_value"] = strings_.at(id);
      else if (objects_.contains(id)) {
        const auto& value = objects_.at(id).value;
        record["resolved_type"] = shapeIntent(value.shape);
        std::string bits;
        for (auto* bit : value.bits)
          bits += bit->isConstant0() ? '0' : bit->isConstant1() ? '1' : bit->isConstantX() ? 'x' : 'z';
        record["effective_value"] = bits;
        record["value_format"] = "bits_in_declaration_order";
      } else record["value_status"] = "unsupported";
      rememberIntent(name, std::move(record));
    }
  }

  void objectIntent(const vhdl::Name& name, const vhdl::TypeMark& mark, const Shape& type, const char* kind) {
    if (!retainingIntent()) return;
    auto record = intentDeclaration(name, kind);
    record["declared_type"] = declaredTypeIntent(mark, &type);
    intentObjects_[name.span.start.offset] = record;
    rememberIntent(name, std::move(record));
  }

  void attachObjectIntent(NLObject* object, const vhdl::Name& name, const Shape& type) {
    if (!retainingIntent()) return;
    auto found = intentObjects_.find(name.span.start.offset);
    Intent record = found == intentObjects_.end() ? Intent(intentDeclaration(name, "object")) : found->second;
    auto& dict = std::get<IntentDict>(record.value);
    dict["resolved_type"] = shapeIntent(type);
    dict["status"] = "available";
    dict["language"] = "vhdl";
    dict["context"] = design_->getName().getString();
    VHDLIntent::attach(object, libraryContext_.intentSession, std::move(record));
  }

  template<typename T>
  T* origin(T* object) const {
    libraryContext_.sourceMap.annotate(object, diagnosticSpan);
    // An instance built while a concurrent assignment is lowered carries its
    // statement; one shared by several statements keeps the first.
    if constexpr (std::is_base_of_v<SNLInstance, T>) {
      if (object && statement_) {
        auto* infos = object->getRTLInfos();
        if (infos && !infos->getSourceStatement()) infos->setSourceStatement(*statement_);
      }
    }
    return object;
  }
  std::vector<SNLInstance*> origin(std::vector<SNLInstance*> instances) const {
    for (auto* instance : instances) origin(instance);
    return instances;
  }
  template<typename T>
  T* declaration(T* object, const vhdl::SourceSpan& span) const {
    return libraryContext_.sourceMap.annotate(object, span, true);
  }

  SNLBitNet* reuse(SNLBitNet* net) const {
    if (auto* infos = net->getRTLInfos(); infos && infos->getSourceDeclaration()) return net;
    origin(net);
    for (auto* term : net->getInstTerms())
      if (term->getDirection() == SNLTerm::Direction::Output) origin(term->getInstance());
    return net;
  }

  struct Sensitivity {
    std::set<std::string> names;
    std::set<SNLBitNet*> bits;
    std::map<SNLBitNet*, std::string> signals;
  };

  Sensitivity processSensitivity(const vhdl::ClockedProcess& process) {
    Sensitivity result;
    for (const auto& [name, object] : objects_)
      if (!object.variable && !object.constant)
        for (auto* bit : object.value.bits) result.signals.emplace(bit, name);
    if (process.allSensitivity) return result;
    const auto add = [&](const vhdl::Name& name, const std::vector<std::unique_ptr<Expr>>& selectors) {
      DiagnosticScope location(name.span);
      auto selected = selection(name, selectors);
      const auto& object = objects_.at(selected.name);
      if (object.variable || object.constant) fail("process sensitivity requires signals");
      if (selectors.empty()) result.names.insert(key(name));
      for (size_t i = 0; i < selected.shape.size(); ++i)
        result.bits.insert(object.value.bits[selected.offset + i]);
    };
    if (process.sensitivityList.empty()) add(process.sensitivity, {});
    else for (const auto& entry : process.sensitivityList) add(entry.name, entry.selectors);
    return result;
  }

  SNLBitNet* processClock(const vhdl::ClockedProcess& process, const Sensitivity& sensitivity) {
    const auto clock = selection(process.eventSignal, process.eventSelectors);
    const auto& object = objects_.at(clock.name);
    if (object.output && !object.input) fail("clock must name an input port or an internal signal");
    if (object.variable || object.constant || !clock.shape.ranges.empty() || clock.shape.size() != 1 ||
        (clock.shape.types != std::vector<std::string>{"bit"} &&
         clock.shape.types != std::vector<std::string>{"std_logic"}) ||
        (process.level != "'1'" && process.level != "'0'"))
      fail("clock must name a scalar logic signal with a binary edge level");
    if (process.edgeForm == vhdl::ClockEdgeForm::EventAndLevel) {
      const auto level = selection(process.levelSignal, process.levelSelectors);
      if (level.name != clock.name || level.offset != clock.offset || !compatible(level.shape, clock.shape))
        fail("clock event and level must match");
    } else if (clock.shape.types.front() == "std_logic" &&
        !logicVisible(process.edgeForm == vhdl::ClockEdgeForm::RisingEdgeCall ? "rising_edge" : "falling_edge")) {
      fail("logic clock edge function is not visible");
    }
    auto* net = object.value.bits.at(clock.offset);
    if (!sensitivity.bits.contains(net)) fail("clock is absent from process sensitivity");
    return net;
  }

  void warnIfUndriven(const std::string& name, const Object& object) const {
    if (object.variable || object.input || object.constant || object.bidirectional) return;
    const auto& bits = object.value.bits;
    const auto undriven = std::count_if(bits.begin(), bits.end(), [&](auto* bit) {
      return !memoryStorageBits_.contains(bit) && (object.output || reads_.contains(bit)) &&
          !drivers_.contains(bit);
    });
    if (undriven) {
      libraryContext_.warn("undriven-signal",
          std::string(object.output ? "output port '" : "signal '") + name + "' has " +
              std::to_string(undriven) + (undriven == 1 ? " undriven bit" : " undriven bits"),
          object.declaration.span);
    }
  }

  struct InitializerScope {
    bool& active;
    bool previous;
    explicit InitializerScope(bool& flag): active(flag), previous(flag) { active = true; }
    ~InitializerScope() { active = previous; }
  };

  Value initializer(const Expr& expr, const Shape& type) {
    InitializerScope scope(initializerContext_);
    auto value = expression(expr, State{}, &type);
    for (auto* bit : value.bits)
      if (!bit || !bit->isConstant()) fail("initializer must be static");
    return value;
  }

  void addSignal(const vhdl::SignalDeclaration& signal, const Shape* declaredType = nullptr, const Value* initializer = nullptr) {
    DiagnosticScope location(signal.span);
    const auto type = declaredType ? *declaredType : shape(signal.type);
    const auto initial = signal.initializer ? std::optional<Value>{initializer ? *initializer :
        this->initializer(*signal.initializer, type)} : std::nullopt;
    const bool deferred = arrays_.contains(type.types.front()) && type.fields.empty();
    for (const auto& name : signal.names) {
      objectIntent(name, signal.type, type, "signal");
      addObject(name, type, false, deferred);
      if (deferred) pendingSignals_.emplace(key(name), PendingSignal{name, signal.span, initial ? initial->bits : Bits{}});
    }
    if (initial && !deferred) {
      const auto& value = *initial;
      for (const auto& name : signal.names) {
        const auto& bits = objects_.at(key(name)).value.bits;
        for (size_t i = 0; i < bits.size(); ++i) {
          initialValues_[bits[i]] = value.bits[i];
          initialDeclarations_[bits[i]] = {name.spelling, signal.span};
        }
      }
    }
  }

  struct PendingSignal { vhdl::Name name; vhdl::SourceSpan span; Bits initial; };

  void materializeSignal(const std::string& name) {
    const auto found = pendingSignals_.find(name);
    if (found == pendingSignals_.end() || memories_.contains(name)) return;
    const auto pending = std::move(found->second);
    DiagnosticScope location(pending.span);
    pendingSignals_.erase(found);
    const auto type = objects_.at(name).value.shape;
    objects_.erase(name);
    addObject(pending.name, type);
    const auto& bits = objects_.at(name).value.bits;
    for (size_t i = 0; i < pending.initial.size(); ++i) {
      initialValues_[bits[i]] = pending.initial[i];
      initialDeclarations_[bits[i]] = {pending.name.spelling, pending.span};
    }
  }

  static std::string compactMemoryInitial(const std::string& binary) {
    const auto first = binary.find("'b");
    if (first == std::string::npos) return binary;
    const auto size = binary.size() - first - 2;
    std::string digits;
    const auto padding = (4 - size % 4) % 4;
    for (size_t offset = 0; offset < size + padding; offset += 4) {
      char nibble[4];
      unsigned number = 0;
      bool numeric = true;
      for (size_t i = 0; i < 4; ++i) {
        nibble[i] = offset + i < padding ? '0' : binary[first + 2 + offset + i - padding];
        numeric &= nibble[i] == '0' || nibble[i] == '1';
        number = (number << 1) | (nibble[i] == '1');
      }
      if (numeric) digits += "0123456789abcdef"[number];
      else if (std::all_of(std::begin(nibble), std::end(nibble), [&](char c) { return c == nibble[0]; }))
        digits += nibble[0];
      else return binary;
    }
    return binary.substr(0, first) + "'h" + digits;
  }

  struct MemoryRead { Bits address, data; };
  struct Memory {
    const vhdl::ClockedProcess* process = nullptr;
    NLDB0::MemorySignature signature;
    std::vector<MemoryRead> reads;
    MemoryWrite write;
    SNLBitNet* clock = nullptr;
    std::string initial;
  };

  struct SharedMemoryPort {
    Bits writeAddress, writeData;
    SNLBitNet* writeEnable;
    MemoryRead read;
    SNLBitNet* clock;
    NLDB0::MemoryReadMode mode;
    bool readWhenIdle;
    std::string readInitial;
  };
  struct SharedMemory {
    vhdl::Name declaration;
    Range bounds;
    Shape word;
    std::string initial;
    std::vector<SharedMemoryPort> ports;
  };

  static std::string memoryInitial(const Range& bounds, size_t width, const Bits& data) {
    if (data.empty()) return {};
    // The primitive's least significant word is address zero.
    std::string initial = std::to_string(data.size()) + "'b";
    const auto low = std::min(bounds.left, bounds.right);
    for (size_t address = bounds.size(); address; --address) {
      const auto position = bounds.position(low + int64_t(address - 1)) * width;
      for (size_t bit = 0; bit < width; ++bit) {
        const auto* net = data[position + bit];
        if (!net || !net->isConstant()) fail("memory initializer must be static");
        initial += initialDigit(net);
      }
    }
    return compactMemoryInitial(initial);
  }

  static char initialDigit(const SNLBitNet* bit) {
    return bit->isConstant0() ? '0' : bit->isConstant1() ? '1' : bit->isConstantX() ? 'x' : 'z';
  }

  std::string sharedMemoryInitial(const Expr* expr, const Shape& type, const Shape& word) {
    if (!expr) return type.types.back() == "bit" ? "1'b0" : "";
    if (expr->kind != Expr::Kind::Others)
      return memoryInitial(type.ranges.front(), word.size(), initializer(*expr, type).bits);

    // An others aggregate supplies one word. Evaluate it once, without
    // expanding the array into a vector of net pointers.
    const auto value = initializer(*expr->left, word);
    std::string digits;
    for (auto* bit : value.bits) digits += initialDigit(bit);
    const auto size = type.declaredSize();
    if (digits.find_first_not_of('0') == std::string::npos) return "1'b0";
    auto initial = std::to_string(size) + "'b";
    if ((digits.front() == 'x' || digits.front() == 'z') &&
        digits.find_first_not_of(digits.front()) == std::string::npos) return initial + digits.front();
    initial.reserve(initial.size() + size);
    for (size_t address = 0; address < type.ranges.front().length(); ++address) initial += digits;
    return compactMemoryInitial(initial);
  }

  void addSharedMemory(const vhdl::VariableDeclaration& variable) {
    const auto type = shape(variable.type);
    if (type.ranges.empty() || !arrays_.contains(type.types.front()) || type.ranges.size() > 2 ||
        !type.fields.empty() || type.ranges.front().indexEnumeration || !type.declaredSize() ||
        (type.types.back() != "bit" && type.types.back() != "std_logic" && type.types.back() != "std_ulogic") ||
        std::min(type.ranges.front().left, type.ranges.front().right) < 0 ||
        std::max(type.ranges.front().left, type.ranges.front().right) > INT32_MAX)
      fail("architecture shared variables require a nonempty logic array for RAM inference");
    const auto bounds = type.ranges.front();
    const auto word = type.element();
    word.size(); // A word still has to fit in the elaborated netlist.
    const auto initial = sharedMemoryInitial(variable.initializer.get(), type, word);
    for (const auto& name : variable.names) {
      objectIntent(name, variable.type, type, "variable");
      sharedMemories_.emplace(key(name), SharedMemory{name, bounds, word, initial, {}});
    }
  }

  bool lowerSharedMemoryPort(const vhdl::ClockedProcess& process) {
    if (sharedMemories_.empty() || process.combinational || process.asynchronousReset ||
        !process.sampledEdges.empty() || !process.variables.empty() ||
        !process.constants.empty() || !process.arrayTypes.empty() || !process.recordTypes.empty() ||
        !process.enumerationTypes.empty() || !process.subtypes.empty() || !process.functions.empty()) return false;
    const vhdl::Assignment* read;
    const vhdl::Assignment* write;
    Expr simpleEnable;
    const Expr* enable = nullptr;
    bool readWhenIdle = false;
    auto mode = NLDB0::MemoryReadMode::ReadFirst;
    // The simple clocked parser stores a scalar equality's then branch in resetAssignments.
    const bool simple = process.sensitivityList.empty();
    if (simple) {
      if (!process.resetSignal || process.enableSignal || process.resetAssignments.size() != 1 ||
          process.assignments.size() != 1) return false;
      write = &process.resetAssignments.front();
      read = &process.assignments.front();
      const auto& signal = *process.resetSignal;
      simpleEnable.kind = Expr::Kind::Binary;
      simpleEnable.text = "=";
      simpleEnable.span = signal.span;
      simpleEnable.left = std::make_unique<Expr>();
      simpleEnable.left->kind = Expr::Kind::Name;
      simpleEnable.left->text = signal.spelling;
      simpleEnable.left->canonical = key(signal);
      simpleEnable.left->span = signal.span;
      simpleEnable.right = std::make_unique<Expr>();
      simpleEnable.right->kind = Expr::Kind::CharacterLiteral;
      simpleEnable.right->text = process.resetLevel;
      simpleEnable.right->span = signal.span;
      enable = &simpleEnable;
      readWhenIdle = true;
    } else {
      if (!process.assignments.empty() || process.statements.empty()) return false;
      const auto& first = process.statements.front();
      const Statement* readStatement;
      const Statement* writeStatement;
      if (process.statements.size() == 1 && first.kind == Statement::Kind::If &&
          first.statements.size() == 1 && first.alternative.size() == 1) {
        readWhenIdle = true;
        readStatement = &first.alternative.front();
        writeStatement = &first.statements.front();
        enable = first.condition.get();
      } else if (process.statements.size() == 2) {
        const bool writeFirst = first.kind == Statement::Kind::If ||
            (first.kind == Statement::Kind::Assignment && first.assignment.kind == vhdl::AssignmentKind::Variable);
        readStatement = &process.statements[writeFirst ? 1 : 0];
        writeStatement = &process.statements[writeFirst ? 0 : 1];
        if (writeFirst) mode = NLDB0::MemoryReadMode::WriteFirst;
        if (writeStatement->kind == Statement::Kind::If && writeStatement->statements.size() == 1 &&
            writeStatement->alternative.empty()) {
          enable = writeStatement->condition.get();
          writeStatement = &writeStatement->statements.front();
        }
      } else return false;
      if (readStatement->kind != Statement::Kind::Assignment || writeStatement->kind != Statement::Kind::Assignment)
        return false;
      read = &readStatement->assignment;
      write = &writeStatement->assignment;
    }
    const auto& result = *read;
    if (result.kind != vhdl::AssignmentKind::Signal || result.selector || !result.value ||
        result.value->kind != Expr::Kind::Indexed || result.value->left->kind != Expr::Kind::Name)
      return false;
    const auto name = key(*result.value->left);
    const auto found = sharedMemories_.find(name);
    if (found == sharedMemories_.end()) return false;
    DiagnosticScope location(process.span);
    auto& memory = found->second;
    const auto& update = *write;
    if (update.kind != vhdl::AssignmentKind::Variable ||
        key(update.target) != name || update.indices.size() != 1 || !update.value || update.selector)
      fail("shared RAM port requires one whole-word write and one read, either unconditional or in the write guard's else branch");
    if (process.level != "'1'" || (!simple && process.sensitivityList.size() != 1))
      fail("shared RAM port requires a rising-edge process with one sensitivity entry");
    auto* clock = processClock(process, processSensitivity(process));
    const State state;
    const auto address = [&](const Expr& index) {
      const auto low = std::min(memory.bounds.left, memory.bounds.right);
      const auto high = std::max(memory.bounds.left, memory.bounds.right);
      const auto width = std::max<size_t>(1, std::bit_width(memory.bounds.length() - 1));
      if (isStaticIndex(index)) {
        const auto value = arrayIndex(index, memory.bounds);
        memory.bounds.position(value);
        return number(value - low, {{"integer"}, {}, width}).bits;
      }
      auto value = expression(index, state);
      if (!value.shape.integerWidth || value.shape.signedInteger || low != 0 ||
          value.bits.size() > 31 || (uint64_t{1} << value.bits.size()) - 1 > uint64_t(high))
        fail("shared RAM address must be provably within the declared array bounds");
      return resize(std::move(value.bits), width);
    };
    auto target = selection(key(result.target));
    auto& object = objects_.at(target.name);
    if (object.input || object.constant || object.variable || memories_.contains(target.name))
      fail("shared RAM read requires a writable signal destination");
    for (const auto& indexExpression : result.indices) index(target, *indexExpression);
    if (target.shape.size() != memory.word.size() || !compatible(target.shape, memory.word))
      fail("shared RAM read destination has an incompatible word type");
    Bits data;
    std::string readInitial;
    for (size_t bit = 0; bit < target.shape.size(); ++bit) {
      auto* net = object.value.bits.at(target.offset + bit);
      if (!drivers_.insert(net).second) fail("multiple drivers for clocked signal");
      data.push_back(net);
      if (auto initial = initialValues_.find(net); initial != initialValues_.end()) {
        readInitial += initialDigit(initial->second);
        initializedFlops_.insert(net);
      } else readInitial += target.shape.types.back() == "bit" ? '0' : 'x';
    }
    memory.ports.push_back({
        address(*update.indices.front()), expression(*update.value, state, &memory.word).bits,
        enable ? conditionValue(expression(*enable, state)).bits.front() : constant(true),
        {address(*result.value->right), std::move(data)}, clock, mode, readWhenIdle, std::move(readInitial)});
    return true;
  }

  void finalizeSharedMemories() {
    for (const auto& [name, memory] : sharedMemories_) {
      DiagnosticScope location(memory.declaration.span);
      if (memory.ports.empty() || memory.ports.size() > 2)
        fail("architecture shared variable requires one or two clocked RAM ports: " + name);
      NLDB0::MemorySignature signature;
      signature.depth = memory.bounds.length();
      signature.width = memory.word.size();
      signature.abits = memory.ports.front().writeAddress.size();
      signature.readPorts = signature.writePorts = memory.ports.size();
      signature.independentWriteClocks = true;
      for (size_t port = 0; port < memory.ports.size(); ++port) {
        const auto& access = memory.ports[port];
        signature.readConfigs.push_back({.clocked = true, .enabled = access.readWhenIdle, .mode = access.mode,
            .enableActiveLow = access.readWhenIdle, .writeClockPort = port});
      }
      auto* instance = createMemoryInstance(name, signature, memory.initial);
      auto* model = instance->getModel();
      const Bits writeMask(signature.width, constant(true));
      std::string readInitial;
      for (size_t port = 0; port < memory.ports.size(); ++port) {
        const auto& access = memory.ports[port];
        connectMemory(instance, model->getBusTerm(NLName("WCLK")), {access.clock}, port);
        connectMemory(instance, NLDB0::getMemoryWriteEnable(model), {access.writeEnable}, port);
        // The VHDL else branch reads only when this port is not writing, even at a different address.
        if (access.readWhenIdle)
          connectMemory(instance, model->getBusTerm(NLName("REN")), {access.writeEnable}, port);
        connectMemory(instance, NLDB0::getMemoryWriteAddress(model), access.writeAddress, port * signature.abits);
        connectMemory(instance, NLDB0::getMemoryReadAddress(model), access.read.address, port * signature.abits);
        connectMemory(instance, NLDB0::getMemoryWriteData(model), access.writeData, port * signature.width);
        connectMemory(instance, model->getBusTerm(NLName("WMASK")), writeMask, port * signature.width);
        connectMemory(instance, NLDB0::getMemoryReadData(model), access.read.data, port * signature.width);
        readInitial = access.readInitial + readInitial;
      }
      SNLInstParameter::create(instance, model->getParameter(NLName("RD_INIT")),
          NLDB0::formatBitVectorValue(readInitial.size(), readInitial));
      if (memory.ports.size() == 2) libraryContext_.warn("multi_clock_memory_collision",
          "Shared RAM '" + memory.declaration.spelling +
          "' has unspecified results when different ports access the same address on coincident edges and either port writes.",
          memory.declaration.span);
    }
  }

  static bool isFieldSelector(const Expr& expression) {
    // A selector from ".field" has no prefix. A selected expression used
    // as an array index (for example, "(record_value.field)") has one.
    return expression.kind == Expr::Kind::Selected && !expression.left;
  }

  static std::pair<std::string, size_t> memoryTarget(const vhdl::Assignment& assignment) {
    auto name = key(assignment.target);
    size_t index = 0;
    while (index < assignment.indices.size() && isFieldSelector(*assignment.indices[index]))
      name += "." + key(*assignment.indices[index++]);
    return {name, index};
  }

  static std::string memoryObjectName(const Expr& expression) {
    if (expression.kind == Expr::Kind::Name) return key(expression);
    if (expression.kind == Expr::Kind::Selected)
      return memoryObjectName(*expression.left) + "." + key(expression);
    return {};
  }

  // Infer a single syntactic write site. Partial writes use canonical masks;
  // unrolled partial writes must share an address, checked during lowering.
  // Whole-word writes inside loops keep register lowering. Initial contents
  // belong to the inferred memory, without allocating per-word signal nets.
  void inferMemories(const auto& scope, std::set<std::string>* names = nullptr) {
    // A record field owns storage just like an ordinary array signal. Retain
    // the record's layout for other fields, but infer its array leaves using
    // the same write census and bounds contract as top-level arrays.
    std::vector<std::pair<std::string, Object>> fields;
    const auto collect = [&](const auto& self, const std::string& name, const Object& object) -> void {
      if (!object.value.shape.ranges.empty()) return;
      size_t offset = 0;
      for (const auto& [field, type] : object.value.shape.fields) {
        Object leaf = object;
        leaf.value.shape = *type;
        leaf.value.bits = Bits(object.value.bits.begin()+offset, object.value.bits.begin()+offset+type->size());
        const auto path = name + "." + field;
        if (type->fields.empty() && !type->ranges.empty()) fields.emplace_back(path, leaf);
        else self(self, path, leaf);
        offset += type->size();
      }
    };
    for (const auto& [name, object] : objects_)
      if ((!names || names->contains(name)) && !object.input && !object.output && !object.variable && !object.constant)
        collect(collect, name, object);
    std::set<std::string> createdFields;
    for (auto& [name, object] : fields) {
      if (objects_.contains(name)) continue;
      createdFields.insert(name);
      objects_.emplace(name, std::move(object));
      recordMemoryObjects_.insert(name);
      if (names) names->insert(name);
    }
    for (const auto& [name, object] : objects_) {
      if ((names && !names->contains(name)) || memories_.contains(name)) continue;
      const auto& type = object.value.shape;
      if (object.input || object.output || object.variable || object.constant ||
          !type.fields.empty() || type.ranges.empty() || !type.declaredSize() || type.ranges.front().indexEnumeration || type.ranges.size() > 2 ||
          !arrays_.contains(type.types.front()) ||
          std::min(type.ranges.front().left, type.ranges.front().right) < 0 ||
          std::max(type.ranges.front().left, type.ranges.front().right) > INT32_MAX ||
          std::any_of(aliases_.begin(), aliases_.end(), [&](const auto& alias) { return alias.second.name == name; })) continue;
      size_t writes = 0;
      bool supported = true, masked = false;
      const vhdl::ClockedProcess* owner = nullptr;
      const auto assignment = [&](const vhdl::Assignment& a,
                                  const vhdl::ClockedProcess* process, bool loop) {
        const auto [targetName, firstIndex] = memoryTarget(a);
        if (recordMemoryObjects_.contains(name)) {
          const auto root = name.substr(0, name.find('.'));
          // Whole-record updates need joint signal scheduling. Leave these
          // on the existing register path rather than inferring only a field.
          if ((key(a.target) == root && firstIndex == 0) ||
              (a.value && a.value->kind == Expr::Kind::Name && key(*a.value) == root))
            supported = false;
        }
        if (targetName != name) return;
        ++writes;
        owner = process;
        const bool partial = a.indices.size() > firstIndex + 1;
        masked |= partial;
        supported &= process && !process->combinational && !process->asynchronousReset &&
            process->sampledEdges.empty() && (!loop || partial) &&
            a.kind == vhdl::AssignmentKind::Signal && a.indices.size() > firstIndex &&
            a.indices[firstIndex]->kind != Expr::Kind::Range && !isStatic(*a.indices[firstIndex]);
      };
      std::function<void(const std::vector<Statement>&, const vhdl::ClockedProcess*, bool)> scan;
      scan = [&](const auto& statements, auto* process, bool loop) {
        for (const auto& statement : statements) {
          if (statement.kind == Statement::Kind::Assignment)
            assignment(statement.assignment, process, loop);
          scan(statement.statements, process, loop || statement.kind == Statement::Kind::For);
          scan(statement.alternative, process, loop || statement.kind == Statement::Kind::For);
          for (const auto& body : statement.caseBodies) scan(body, process, loop);
        }
      };
      for (const auto& process : scope.processes) {
        scan(process.statements, &process, false);
        scan(process.resetStatements, &process, false);
        for (const auto& a : process.assignments)
          assignment(a, process.sensitivityList.empty() ? &process : nullptr, false);
        for (const auto& a : process.resetAssignments) assignment(a, &process, false);
      }
      for (const auto& a : scope.assignments) assignment(a, nullptr, false);
      const auto instances = [&](const auto& instances) {
        for (const auto& instance : instances)
          for (const auto& actual : instance.actuals)
            if (key(actual) == name) supported = false;
      };
      instances(scope.instantiations);
      const auto scanNestedBody = [&](const std::vector<vhdl::Assignment>& assignments,
                                      const std::vector<vhdl::EntityInstantiation>& instantiations,
                                      const std::vector<vhdl::ClockedProcess>& processes) {
        for (const auto& a : assignments) assignment(a, nullptr, true);
        instances(instantiations);
        for (const auto& process : processes) {
          scan(process.statements, &process, true);
          scan(process.resetStatements, &process, true);
          for (const auto& a : process.assignments) assignment(a, &process, true);
          for (const auto& a : process.resetAssignments) assignment(a, &process, true);
        }
      };
      std::function<void(const vhdl::GenerateStatement&)> scanGenerate;
      std::function<void(const vhdl::BlockStatement&)> scanBlock;
      scanGenerate = [&](const vhdl::GenerateStatement& generate) {
        scanNestedBody(generate.assignments, generate.instantiations, generate.processes);
        for (const auto& child : generate.generates) scanGenerate(child);
        for (const auto& block : generate.blocks) scanBlock(block);
        for (const auto& branch : generate.alternatives) scanGenerate(branch);
      };
      scanBlock = [&](const vhdl::BlockStatement& block) {
        scanNestedBody(block.assignments, block.instantiations, block.processes);
        for (const auto& generate : block.generates) scanGenerate(generate);
        for (const auto& child : block.blocks) scanBlock(child);
      };
      for (const auto& generate : scope.generates) scanGenerate(generate);
      for (const auto& block : scope.blocks) scanBlock(block);
      if (!supported || writes != 1) continue;
      Memory memory;
      memory.process = owner;
      memory.signature.depth = type.ranges.front().length();
      memory.signature.width = type.element().size();
      memory.signature.abits = std::max<size_t>(1, std::bit_width(memory.signature.depth - 1));
      memory.signature.writePorts = 1;
      memory.signature.independentWriteClocks = masked;
      Bits initial;
      if (const auto pending = pendingSignals_.find(name); pending != pendingSignals_.end()) initial = pending->second.initial;
      else if (recordMemoryObjects_.contains(name) && !object.value.bits.empty() && initialValues_.contains(object.value.bits.front()))
        for (auto* bit : object.value.bits) initial.push_back(initialValues_.at(bit));
      memory.initial = memoryInitial(type.ranges.front(), memory.signature.width, initial);
      memories_.emplace(name, std::move(memory));
      if (recordMemoryObjects_.contains(name)) for (auto* bit : object.value.bits) {
        memoryStorageBits_.insert(bit);
        initialValues_.erase(bit); initialDeclarations_.erase(bit);
      }
    }
    // Candidate field views that did not infer must not acquire independent
    // register state: the owning record continues to manage those bits.
    for (const auto& [name, object] : fields) if (createdFields.contains(name) && !memories_.contains(name)) {
      objects_.erase(name); recordMemoryObjects_.erase(name);
      if (names) names->erase(name);
    }
    std::vector<std::string> pending;
    for (const auto& [name, signal] : pendingSignals_)
      if ((!names || names->contains(name)) && !memories_.contains(name)) pending.push_back(name);
    for (const auto& name : pending) materializeSignal(name);
  }

  // Full-width bounds checks prevent a wide or nonzero-based VHDL index from
  // wrapping onto a valid memory word when converted to the primitive address.
  std::pair<Bits, SNLBitNet*> memoryAddress(const std::string& name, Bits address) {
    const auto& bounds = objects_.at(name).value.shape.ranges.front();
    const auto low = std::min(bounds.left, bounds.right);
    const auto high = std::max(bounds.left, bounds.right);
    const auto width = std::max<size_t>(32, address.size());
    address = resize(std::move(address), width);
    const auto lessThan = [&](uint64_t limit) {
      auto* less = constant(false);
      for (size_t i = address.size(); i; --i) {
        const auto position = address.size() - i;
        const bool one = position < 64 && ((limit >> position) & 1);
        if (const auto bit = constantValue(address[i - 1])) {
          if (*bit != one) less = constant(one);
        } else if (const auto previous = constantValue(less)) {
          less = *previous == one ? constant(one) : gate("not", address[i - 1]);
        } else {
          less = one ? gate("or", gate("not", address[i - 1]), less)
                     : gate("and", gate("not", address[i - 1]), less);
        }
      }
      return less;
    };
    auto* valid = lessThan(uint64_t(high) + 1);
    if (low) valid = gate("and", gate("not", lessThan(low)), valid);
    if (low) address = arithmeticBits(address, number(low, {{"integer"}, {}, address.size()}).bits, ArithmeticKind::Subtract);
    return {resize(std::move(address), memories_.at(name).signature.abits), valid};
  }

  Value readMemory(const std::string& name, const Expr& index, const State& state) {
    if (sensitivity_) for (auto* bit : objects_.at(name).value.bits)
      if (!sensitivity_->bits.contains(bit))
        fail("process sensitivity omits a memory read: " + name);
    const auto& type = objects_.at(name).value.shape;
    if (isStatic(index)) type.ranges.front().position(integer(index));
    auto addressValue = expression(index, state);
    if (!addressValue.shape.integerWidth) fail("array index must have integer type");
    auto [address, valid] = memoryAddress(name, std::move(addressValue.bits));
    auto element = type.element();
    auto& memory = memories_.at(name);
    // Reuse a port for identical resolved addresses (including constant words).
    for (const auto& read : memory.reads)
      if (read.address == address)
        return {element, mux(valid, read.data, Bits(element.size(), constant(false)))};
    auto* output = origin(SNLBusNet::create(design_, element.size() - 1, 0));
    Bits data;
    for (size_t i = 0; i < element.size(); ++i) data.push_back(output->getBitAtPosition(i));
    memory.reads.push_back({std::move(address), data});
    return {element, mux(valid, data, Bits(element.size(), constant(false)))};
  }

  SNLInstance* createMemoryInstance(const std::string& name, const NLDB0::MemorySignature& signature,
                                    const std::string& initial) {
    auto* model = NLDB0::getOrCreateMemory(signature);
    auto instanceName = objectPrefix_ + name + "_mem";
    for (size_t suffix = 1; design_->getInstance(NLName(instanceName)); ++suffix)
      instanceName = objectPrefix_ + name + "_mem_" + std::to_string(suffix);
    auto* instance = origin(SNLInstance::create(design_, model, NLName(instanceName)));
    // Keep resolved dimensions explicit for snapshot and API consumers.
    for (const auto& [parameter, value] : std::vector<std::pair<std::string, size_t>>{
        {"WIDTH", signature.width}, {"DEPTH", signature.depth}, {"ABITS", signature.abits},
        {"RD_PORTS", signature.readPorts}, {"WR_PORTS", signature.writePorts}})
      SNLInstParameter::create(instance, model->getParameter(NLName(parameter)), std::to_string(value));
    if (!initial.empty()) {
      SNLInstParameter::create(instance, model->getParameter(NLName("INIT_ENABLE")), "1");
      SNLInstParameter::create(instance, model->getParameter(NLName("INIT")), initial);
    }
    return instance;
  }

  static void connectMemory(SNLInstance* instance, SNLBusTerm* term, const Bits& bits, size_t offset = 0) {
    for (size_t i = 0; i < bits.size(); ++i)
      instance->setTermNet(term->getBit(offset + bits.size() - 1 - i), bits[i]);
  }

  void finalizeMemories(const std::set<std::string>* names = nullptr) {
    for (auto& [name, memory] : memories_) {
      if (names && !names->contains(name)) continue;
      DiagnosticScope location(memory.process->span);
      if (!memory.clock) fail("inferred memory has no clocked writer: " + name);
      memory.signature.readPorts = std::max<size_t>(1, memory.reads.size());
      auto* instance = createMemoryInstance(name, memory.signature, memory.initial);
      auto* model = instance->getModel();
      instance->setTermNet(NLDB0::getMemoryClock(model), memory.clock);
      instance->setTermNet(NLDB0::getMemoryReset(model), constant(false));
      connectMemory(instance, NLDB0::getMemoryWriteAddress(model), memory.write.address);
      connectMemory(instance, NLDB0::getMemoryWriteData(model), memory.write.data);
      connectMemory(instance, NLDB0::getMemoryWriteEnable(model), {memory.write.enable});
      if (memory.signature.independentWriteClocks) {
        SNLInstParameter::create(instance, model->getParameter(NLName("MULTI_CLOCK")), "1");
        connectMemory(instance, model->getBusTerm(NLName("WCLK")), {memory.clock});
        connectMemory(instance, model->getBusTerm(NLName("WMASK")), memory.write.mask);
      }
      if (memory.reads.empty()) {
        connectMemory(instance, NLDB0::getMemoryReadAddress(model), Bits(memory.signature.abits, constant(false)));
      } else for (size_t port = 0; port < memory.reads.size(); ++port) {
        connectMemory(instance, NLDB0::getMemoryReadAddress(model), memory.reads[port].address, port * memory.signature.abits);
        connectMemory(instance, NLDB0::getMemoryReadData(model), memory.reads[port].data, port * memory.signature.width);
      }
      // The declaration's temporary word nets are replaced entirely by RAM.
      std::set<SNLNet*> nets;
      for (auto* bit : objects_.at(name).value.bits) {
        auto* busBit = dynamic_cast<SNLBusNetBit*>(bit);
        nets.insert(busBit ? static_cast<SNLNet*>(busBit->getBus()) : bit);
      }
      // A record field shares its bus with the record's other fields.
      // Retain that bus so replacing the array cannot disconnect its siblings.
      if (!recordMemoryObjects_.contains(name)) for (auto* net : nets) net->destroy();
      objects_.at(name).value.bits.clear();
      pendingSignals_.erase(name);
    }
  }

  vhdl::TypeMark resolveSubtype(const vhdl::TypeMark& type, const SubtypeMap* environment = nullptr) {
    const auto& aliases = environment ? *environment : subtypes_;
    const auto found = aliases.find(key(type.name));
    if (found == aliases.end()) return type;
    if (libraryContext_.precedes(type.name.span.start.offset, found->second.offset))
      fail("subtype used before its declaration: " + key(type.name));
    auto result = found->second.type;
    if (type.constraint) {
      if (result.constraint) {
        const auto name = key(result.name);
        if (name != "integer" && name != "natural" && name != "positive")
          fail("reconstraining a constrained array subtype is unsupported");
        const auto outer = range(*result.constraint), inner = range(*type.constraint);
        outer.position(inner.left);
        outer.position(inner.right);
      }
      result.constraint = type.constraint;
    }
    result.name.span = type.name.span;
    return result;
  }

  vhdl::DiscreteRange fixedRange(const Range& bounds, const vhdl::SourceSpan& span) {
    const auto literal = [&](int64_t value) {
      auto expression = std::make_shared<Expr>();
      expression->kind = Expr::Kind::IntegerLiteral;
      expression->text = std::to_string(value);
      expression->span = span;
      if (value < 0) {
        auto magnitude = std::make_unique<Expr>();
        magnitude->kind = Expr::Kind::IntegerLiteral;
        magnitude->text = expression->text.substr(1);
        magnitude->span = span;
        expression->kind = Expr::Kind::Unary;
        expression->text = "-";
        expression->left = std::move(magnitude);
      }
      return expression;
    };
    return {bounds.left, bounds.right, bounds.ascending, span, literal(bounds.left), literal(bounds.right)};
  }

  void addSubtype(const vhdl::SubtypeDeclaration& declaration) {
    DiagnosticScope location(declaration.span);
    const auto name = key(declaration.name);
    if (reals_.contains(name) || strings_.contains(name) || subtypes_.contains(name) || functions_.contains(name) || objects_.contains(name) ||
        integers_.contains(name) || booleans_.contains(name) || arrayDeclarations_.contains(name) ||
        records_.contains(name) || enumerations_.contains(name) || integerTables_.contains(name) ||
        name == "bit" || name == "bit_vector" || name == "boolean" || name == "integer" ||
        name == "natural" || name == "positive" || name == "std_logic" || name == "std_ulogic" ||
        name == "std_logic_vector" || name == "std_ulogic_vector" || name == "signed" || name == "unsigned")
      fail("duplicate or shadowing subtype: " + name);
    const bool alias = subtypes_.contains(key(declaration.type.name));
    auto type = resolveSubtype(declaration.type);
    auto base = key(type.name);
    if (!alias) base = resolvedNumericType(base);
    if (arithVectorType(base)) {
      type.name.canonical = base;
    }
    const bool integerType = base == "integer" || base == "natural" || base == "positive";
    const bool vectorType = base == "bit_vector" || ((base == "std_logic_vector" || base == "std_ulogic_vector") &&
        (logicVisible(base) || alias)) ||
        arithVectorType(base) || (numericVectorType(base) && (numericVisible(base) || alias));
    if (type.constraint) {
      if (!integerType && !vectorType && !arrayDeclarations_.contains(base))
        fail("unsupported subtype constraint");
      const auto bounds = range(*type.constraint);
      if (integerType && (std::min(bounds.left, bounds.right) <
          (base == "natural" ? 0 : base == "positive" ? 1 : INT32_MIN) ||
          std::max(bounds.left, bounds.right) > INT32_MAX)) fail("subtype bounds violate the base type");
      type.constraint = fixedRange(bounds, type.constraint->span);
    }
    if (!integerType && !vectorType && !arrayDeclarations_.contains(base)) shape(type);
    if (retainingIntent()) {
      auto record = intentDeclaration(declaration.name, "subtype");
      record["base_type"] = declaredTypeIntent(declaration.type);
      // Bounds here have already been resolved by addSubtype.
      if (type.constraint && type.constraint->leftExpression && type.constraint->rightExpression)
        record["resolved_constraint"] = IntentDict{{"left", type.constraint->left}, {"right", type.constraint->right},
            {"direction", type.constraint->ascending ? "to" : "downto"}};
      rememberIntent(declaration.name, std::move(record));
    }
    subtypes_.emplace(name, SubtypeBinding{std::move(type), declaration.span.start.offset});
  }

  void addArray(const vhdl::ArrayTypeDeclaration& declaration) {
    DiagnosticScope location(declaration.span);
    const auto name = key(declaration.name);
    if (reals_.contains(name) || strings_.contains(name) || subtypes_.contains(name) || functions_.contains(name) || booleans_.contains(name) || (enumerations_.contains(name) || records_.contains(name)) || arrayDeclarations_.contains(name) || integerTables_.contains(name) || integers_.contains(name) || objects_.contains(name) ||
        name == "bit" || name == "bit_vector" || name == "std_logic" ||
        name == "std_logic_vector" || name == "std_ulogic" || name == "std_ulogic_vector" ||
        name == "unsigned" || name == "signed" || name == "integer" ||
        name == "natural" || name == "positive" || name == "boolean") fail("duplicate or shadowing array type: " + name);
    if (declaration.indexSubtype) {
      const auto subtype = key(*declaration.indexSubtype);
      if (subtype != "integer" && subtype != "natural" && subtype != "positive" && !enumerationType(subtype))
        fail("unsupported unconstrained array index subtype: " + subtype);
    }
    const auto bounds = arrayBounds(declaration);
    arrayDeclarations_.emplace(name, &declaration);
    arrayTypeRanges_.emplace(name, bounds);
    if (retainingIntent()) intentNominalTypes_[&declaration] = intentDeclaration(declaration.name, "type");
    const auto elementName = key(declaration.elementType.name);
    // Integer tables are evaluated as static values, without synthesizing an
    // integer memory or losing signed values through a bit-vector conversion.
    if (elementName == "integer" || elementName == "natural" || elementName == "positive") {
      if (bounds.indexEnumeration && bounds.indexEnumeration != &standardCharacter())
        fail("enumeration-indexed integer constant tables are not yet supported");
      if (retainingIntent()) {
        auto record = intentDeclaration(declaration.name, "type");
        record["element_type"] = declaredTypeIntent(declaration.elementType);
        record["resolution_status"] = "static_integer_table";
        if (!declaration.indexSubtype) {
          const auto& bounds = arrayTypeRanges_.at(name);
          record["index_range"] = IntentDict{{"left", bounds.left}, {"right", bounds.right},
              {"direction", bounds.ascending ? "to" : "downto"}};
        }
        rememberIntent(declaration.name, std::move(record));
      }
      return;
    }
    auto element = shape(declaration.elementType);
    element.types.insert(element.types.begin(), name);
    element.declarations.insert(element.declarations.begin(), &declaration);
    element.ranges.insert(element.ranges.begin(), bounds);
    if (!declaration.indexSubtype) element.declaredSize();
    arrays_.emplace(name, std::move(element));
    arrayTypeOffsets_.emplace(name, declaration.span.start.offset);
    if (retainingIntent()) {
      auto record = intentDeclaration(declaration.name, "type");
      record["element_type"] = declaredTypeIntent(declaration.elementType);
      if (!declaration.indexSubtype) record["resolved_type"] = shapeIntent(arrays_.at(name));
      else record["resolution_status"] = "unconstrained";
      rememberIntent(declaration.name, std::move(record));
    }
  }

  void addRecord(const vhdl::RecordTypeDeclaration& declaration) {
    DiagnosticScope location(declaration.span);
    const auto name = key(declaration.name);
    if (reals_.contains(name) || strings_.contains(name) || subtypes_.contains(name) || functions_.contains(name) || booleans_.contains(name) || (enumerations_.contains(name) || records_.contains(name)) || arrayDeclarations_.contains(name) ||
        objects_.contains(name) || integers_.contains(name) || integerTables_.contains(name) ||
        name == "bit" || name == "bit_vector" || name == "std_logic" || name == "std_ulogic" ||
        name == "std_logic_vector" || name == "std_ulogic_vector" || name == "unsigned" ||
        name == "signed" || name == "integer" || name == "natural" || name == "positive" || name == "boolean")
      fail("duplicate or shadowing record type: " + name);
    if (retainingIntent()) intentNominalTypes_[&declaration] = intentDeclaration(declaration.name, "type");
    Shape record{{name}, {}};
    record.declarations.push_back(&declaration);
    std::set<std::string> names;
    for (const auto& field : declaration.fields) {
      auto type = shape(field.type);
      for (const auto& fieldName : field.names) {
        if (!names.insert(key(fieldName)).second) fail("duplicate record field: " + key(fieldName));
        record.fields.emplace_back(key(fieldName), std::make_shared<Shape>(type));
      }
    }
    record.size();
    if (retainingIntent()) {
      // Field type marks bind at the record definition, even if a later scope
      // shadows those names where the record is used.
      IntentList fields;
      for (const auto& field : declaration.fields) for (const auto& fieldName : field.names)
        fields.emplace_back(IntentDict{{"name", fieldName.spelling}, {"declared_type", declaredTypeIntent(field.type)}});
      intentRecordFields_[&declaration] = std::move(fields);
      auto intent = intentDeclaration(declaration.name, "type");
      intent["resolved_type"] = shapeIntent(record);
      rememberIntent(declaration.name, std::move(intent));
    }
    records_.emplace(name, std::move(record));
    recordOffsets_[name] = declaration.span.start.offset;
  }

  void addEnumeration(const vhdl::EnumerationTypeDeclaration& declaration) {
    DiagnosticScope location(declaration.span);
    const auto available = [&](const std::string& name, bool functionOverload = false) {
      static const std::set<std::string> builtins{"bit", "bit_vector", "std_logic", "std_ulogic",
          "std_logic_vector", "std_ulogic_vector", "integer", "natural", "positive", "boolean", "true", "false", "unsigned", "signed"};
      return !builtins.contains(name) && !objects_.contains(name) && !integers_.contains(name) &&
          !booleans_.contains(name) && (functionOverload || !functions_.contains(name)) && !records_.contains(name) &&
          !arrayDeclarations_.contains(name) && !integerTables_.contains(name) && !enumerations_.contains(name) && !subtypes_.contains(name);
    };
    const auto name = key(declaration.name);
    if (!available(name)) fail("duplicate or shadowing enumeration type: " + name);
    if (declaration.literals.empty() || declaration.literals.size() > 4096)
      fail("enumeration must contain 1 to 4096 identifier literals");
    enumerations_[name] = &declaration;
    if (retainingIntent()) {
      intentNominalTypes_[&declaration] = intentDeclaration(declaration.name, "type");
      auto record = intentDeclaration(declaration.name, "type");
      record["resolved_type"] = shapeIntent(Shape{{name}, {}, 0, {}, &declaration});
      rememberIntent(declaration.name, std::move(record));
    }
    Shape type{{name}, {}, 0, {}, &declaration};
    std::set<std::string> localLiterals;
    for (size_t i = 0; i < declaration.literals.size(); ++i) {
      const auto literal = key(declaration.literals[i]);
      if ((!available(literal, true) && !enumLiterals_.contains(literal)) || !localLiterals.insert(literal).second)
        fail("duplicate or shadowing enumeration literal: " + literal);
      const auto value = number(i, type);
      enumLiterals_[literal].push_back(value);
      objects_.emplace(literal, Object{value, false, false, false, true});
      if (retainingIntent()) {
        auto record = intentDeclaration(declaration.literals[i], "enumeration_literal");
        record["effective_value"] = int64_t(i);
        record["type_declaration"] = intentDeclaration(declaration.name, "type");
        rememberIntent(declaration.literals[i], std::move(record));
      }
    }
  }

  using DeclarationActions = std::map<size_t, std::function<void()>>;

  void orderSubprogramTypes(DeclarationActions& ordered, const auto& scope,
                            const std::function<void(const vhdl::Name&)>& declare) {
    for (const auto& array : scope.arrayTypes)
      ordered.emplace(array.span.start.offset, [this, &array, declare] {
        declare(array.name);
        addArray(array);
      });
    for (const auto& record : scope.recordTypes)
      ordered.emplace(record.span.start.offset, [this, &record, declare] {
        declare(record.name);
        addRecord(record);
      });
    for (const auto& enumeration : scope.enumerationTypes)
      ordered.emplace(enumeration.span.start.offset, [this, &enumeration, declare] {
        declare(enumeration.name);
        for (const auto& literal : enumeration.literals) declare(literal);
        addEnumeration(enumeration);
      });
    for (const auto& subtype : scope.subtypes)
      ordered.emplace(subtype.span.start.offset, [this, &subtype, declare] {
        declare(subtype.name);
        addSubtype(subtype);
      });
  }

  void declarations(const std::vector<vhdl::ArrayTypeDeclaration>& arrays,
                    const std::vector<vhdl::ConstantDeclaration>& constants,
                    const std::vector<vhdl::RecordTypeDeclaration>& records,
                    const std::vector<vhdl::SignalDeclaration>& signals = {},
                    const std::vector<vhdl::EnumerationTypeDeclaration>& enumerations = {},
                    const std::vector<vhdl::FunctionDeclaration>& functions = {},
                    const std::vector<vhdl::SubtypeDeclaration>& subtypes = {}, LocalBindings* bindings = nullptr,
                    const std::vector<vhdl::AliasDeclaration>& aliases = {},
                    const std::vector<vhdl::VariableDeclaration>& sharedVariables = {}) {
    std::map<size_t, std::function<void()>> ordered;
    for (const auto& variable : sharedVariables)
      ordered.emplace(variable.span.start.offset, [&variable, this, bindings] {
        DiagnosticScope location(variable.span);
        if (bindings) for (const auto& name : variable.names) bindings->declare(key(name));
        addSharedMemory(variable);
      });
    for (const auto& alias : aliases)
      ordered.emplace(alias.span.start.offset, [&alias, this, bindings] {
        DiagnosticScope location(alias.span);
        auto selected = selection(*alias.target);
        materializeSignal(selected.name);
        auto object = objects_.at(selected.name);
        auto value = readSelected(*alias.target, State{});
        if (alias.type) {
          const auto type = shape(*alias.type);
          if (!compatible(type, value.shape)) fail("alias subtype does not match its object");
          value.shape = type;
          selected.shape = type;
        }
        const auto name = key(alias.name);
        if (bindings) bindings->declare(name);
        if (objects_.contains(name) || aliases_.contains(name)) fail("duplicate alias: " + name);
        object.value = std::move(value);
        objects_.emplace(name, std::move(object));
        aliases_.emplace(name, std::move(selected));
      });
    for (const auto& array : arrays)
      ordered.emplace(array.span.start.offset, [&array, this, bindings] { addArray(array); if (bindings) bindings->names.insert(key(array.name)); });
    for (const auto& constant : constants)
      ordered.emplace(constant.object.span.start.offset, [&constant, this, bindings] {
        if (bindings) for (const auto& name : constant.object.names) bindings->declare(key(name));
        addConstant(constant);
      });
    for (const auto& record : records)
      ordered.emplace(record.span.start.offset, [&record, this, bindings] { addRecord(record); if (bindings) bindings->names.insert(key(record.name)); });
    for (const auto& signal : signals)
      ordered.emplace(signal.span.start.offset, [&signal, this, bindings] {
        const auto type = shape(signal.type);
        const auto initial = signal.initializer ? std::optional<Value>{this->initializer(*signal.initializer, type)} : std::nullopt;
        if (bindings) for (const auto& name : signal.names) bindings->declare(key(name));
        addSignal(signal, &type, initial ? &*initial : nullptr);
      });
    for (const auto& enumeration : enumerations)
      ordered.emplace(enumeration.span.start.offset, [&enumeration, this, bindings] {
        addEnumeration(enumeration);
        if (bindings) {
          bindings->names.insert(key(enumeration.name));
          for (const auto& literal : enumeration.literals) bindings->names.insert(key(literal));
        }
      });
    for (const auto& function : functions)
      ordered.emplace(function.span.start.offset, [&function, this, bindings] { addLocalFunction(function); if (bindings) bindings->names.insert(key(function.name)); });
    for (const auto& subtype : subtypes)
      ordered.emplace(subtype.span.start.offset, [&subtype, this, bindings] { addSubtype(subtype); if (bindings) bindings->names.insert(key(subtype.name)); });
    for (const auto& [offset, add] : ordered) add();
  }

  void checkInteger(int64_t value, const vhdl::TypeMark& original) {
    const auto type = resolveSubtype(original);
    const auto name = key(type.name);
    if (value < INT32_MIN || value > INT32_MAX || (name == "natural" && value < 0) ||
        (name == "positive" && value < 1)) fail("integer constant violates its subtype");
    if (type.constraint) range(*type.constraint).position(value);
  }

  Range positionalArrayBounds(const Expr& value, const Range& domain) {
    if (value.kind != Expr::Kind::Aggregate || value.elements.empty() ||
        std::any_of(value.elements.begin(), value.elements.end(),
            [](const auto& item) { return item->kind == Expr::Kind::Association; }))
      fail("unconstrained array requires a positional aggregate or explicit bounds");
    const auto right = domain.left + int64_t(value.elements.size()) - 1;
    if (right > domain.right) fail("array bounds violate the index subtype");
    return {domain.left, right, true, domain.indexEnumeration};
  }

  static Range arrayIndexDomain(const vhdl::ArrayTypeDeclaration& array,
                               const vhdl::EnumerationTypeDeclaration* enumeration) {
    if (enumeration)
      return {0, int64_t(enumeration->literals.size()) - 1, true, enumeration};
    return predefinedIntegerBounds(key(*array.indexSubtype)).value();
  }

  static bool othersChoice(const Expr& choice) {
    return choice.kind == Expr::Kind::Name && key(choice) == "others";
  }

  static void forEachAggregateChoice(const Expr& choice, const auto& apply) {
    if (choice.kind == Expr::Kind::Aggregate)
      for (const auto& index : choice.elements) apply(*index);
    else apply(choice);
  }

  bool arrayAggregateSlice(const Expr& rhs, const State& state, const Shape& target) {
    if (target.ranges.size() != 1 || rhs.kind == Expr::Kind::CharacterLiteral) return false;
    if (rhs.kind == Expr::Kind::Aggregate || rhs.kind == Expr::Kind::Others ||
        rhs.kind == Expr::Kind::StringLiteral || rhs.kind == Expr::Kind::BitStringLiteral) return true;
    return !expression(rhs, state, nullptr, 0).shape.ranges.empty();
  }

  Range arrayAggregateBounds(const Expr& aggregate, const Range& domain, const Shape& target) {
    if (aggregate.kind == Expr::Kind::Others) fail("others requires explicit array bounds");
    const bool named = std::any_of(aggregate.elements.begin(), aggregate.elements.end(),
        [](const auto& item) { return item->kind == Expr::Kind::Association; });
    if (!named) return positionalArrayBounds(aggregate, domain);

    int64_t low = domain.right, high = domain.left;
    std::optional<bool> rangeDirection;
    bool mixedDirections = false, hasSlice = false;
    for (const auto& item : aggregate.elements) {
      DiagnosticScope location(item->span);
      if (item->kind != Expr::Kind::Association)
        fail("named and positional associations cannot be mixed in array aggregates");
      const auto& choice = *item->left;
      forEachAggregateChoice(choice, [&](const Expr& index) {
        if (othersChoice(index)) fail("others requires explicit array bounds");
        const auto selected = sliceRange(index, domain);
        if (selected) {
          if (!selected->length()) fail("array aggregate slice choice requires non-null static bounds");
          if (rangeDirection && *rangeDirection != selected->ascending) mixedDirections = true;
          rangeDirection = selected->ascending;
          if (choice.kind != Expr::Kind::Aggregate && arrayAggregateSlice(*item->right, State{}, target))
            hasSlice = true;
        }
        const auto first = selected ? selected->left : arrayIndex(index, domain);
        const auto last = selected ? selected->right : first;
        low = std::min({low, first, last});
        high = std::max({high, first, last});
      });
    }
    if (low < domain.left || high > domain.right) fail("array bounds violate the index subtype");
    if (hasSlice && mixedDirections) fail("array aggregate slice choices must have the same direction");
    // Element associations use the index subtype's direction. A slice association uses its choice's direction.
    const bool ascending = !hasSlice || *rangeDirection;
    return {ascending ? low : high, ascending ? high : low, ascending, domain.indexEnumeration};
  }

  Range constantBounds(const vhdl::ArrayTypeDeclaration& array,
                       const vhdl::TypeMark& type, const Expr& value, StaticScope* scope = nullptr) {
    if (!array.indexSubtype) {
      if (type.constraint) fail("reconstraining an array type is not supported");
      if (scope) {
        if (array.indexType) fail("enumeration-indexed static integer tables are unsupported");
        return staticRange(array.indexRange, scope);
      }
      return arrayTypeRanges_.at(key(array.name));
    }
    Range bounds;
    const auto subtype = key(*array.indexSubtype);
    if (!scope) {
      if (const auto* enumeration = arrayTypeRanges_.at(key(array.name)).indexEnumeration) {
        if (!type.constraint) fail("unconstrained enumeration-indexed arrays require explicit bounds");
        return enumRange(*type.constraint, enumeration);
      }
    }
    if (scope && subtype != "integer" && subtype != "natural" && subtype != "positive")
      fail("unsupported static integer table index subtype: " + subtype);
    const int64_t lower = subtype == "natural" ? 0 : subtype == "positive" ? 1 : INT32_MIN;
    if (type.constraint) bounds = scope ? staticRange(*type.constraint, scope) : range(*type.constraint);
    else bounds = positionalArrayBounds(value, {lower, INT32_MAX, true});
    if (bounds.left < lower || bounds.right < lower || bounds.left > INT32_MAX || bounds.right > INT32_MAX)
      fail("array bounds violate the index subtype");
    return bounds;
  }

  std::vector<const Expr*> arrayAggregateElements(const Expr& aggregate, const Range& bounds,
                                                  StaticScope* scope = nullptr) {
    std::vector<const Expr*> actuals(bounds.size(), nullptr);
    if (aggregate.kind == Expr::Kind::Others) {
      std::fill(actuals.begin(), actuals.end(), aggregate.left.get());
      return actuals;
    }
    if (aggregate.kind != Expr::Kind::Aggregate) fail("array initializer requires an aggregate");
    size_t position = 0;
    bool named = false, others = false;
    const auto place = [&](size_t destination, const Expr* value) {
      if (destination >= actuals.size()) fail("array aggregate has too many positional elements");
      if (actuals[destination]) fail("overlapping array aggregate choices");
      actuals[destination] = value;
    };
    for (const auto& item : aggregate.elements) {
      DiagnosticScope location(item->span);
      if (others) fail("others must be the final array aggregate association");
      if (item->kind != Expr::Kind::Association) {
        if (named) fail("positional array element follows named association");
        place(position++, item.get());
        continue;
      }
      named = true;
      const auto& choice = *item->left;
      if (othersChoice(choice)) {
        others = true;
        for (auto& actual : actuals) if (!actual) actual = item->right.get();
        continue;
      }
      if (position) fail("named and positional associations cannot be mixed in array aggregates");
      const auto indexValue = [&](const Expr& index) {
        return scope ? staticInteger(index, scope) : arrayIndex(index, bounds);
      };
      const auto apply = [&](const Expr& index) {
        if (const auto selected = sliceRange(index, bounds, scope)) {
          bounds.position(selected->left);
          bounds.position(selected->right);
          for (size_t i = 0; i < selected->size(); ++i)
            place(bounds.position(selected->ascending ? selected->left + int64_t(i) : selected->left - int64_t(i)),
                item->right.get());
        } else place(bounds.position(indexValue(index)), item->right.get());
      };
      forEachAggregateChoice(choice, apply);
    }
    if (std::find(actuals.begin(), actuals.end(), nullptr) != actuals.end())
      fail("array aggregate does not cover every element");
    return actuals;
  }

  bool locallyStaticPortIndex(const Expr& expr) const {
    if (expr.kind == Expr::Kind::IntegerLiteral) return true;
    if (expr.kind == Expr::Kind::Name) {
      const auto found = objects_.find(key(expr));
      return locallyStaticIntegers_.contains(key(expr)) ||
          (found != objects_.end() && found->second.constant && found->second.value.shape.enumeration &&
           found->second.value.shape.ranges.empty());
    }
    return (expr.kind == Expr::Kind::Unary || expr.kind == Expr::Kind::Binary ||
            expr.kind == Expr::Kind::Range) && expr.left &&
        locallyStaticPortIndex(*expr.left) && (!expr.right || locallyStaticPortIndex(*expr.right));
  }

  Value unconstrainedConstantValue(const Expr& initializer, Shape target, const Range& domain) {
    if (initializer.kind == Expr::Kind::StringLiteral || initializer.kind == Expr::Kind::BitStringLiteral) {
      const auto width = int64_t(vectorLiteralWidth(initializer));
      const auto right = domain.left + width - 1;
      if (right > domain.right) fail("array bounds violate the index subtype");
      target.ranges.front() = {domain.left, right, true, domain.indexEnumeration};
      return expression(initializer, State{}, &target);
    }
    if (initializer.kind == Expr::Kind::Aggregate || initializer.kind == Expr::Kind::Others) {
      target.ranges.front() = arrayAggregateBounds(initializer, domain, target);
      return expression(initializer, State{}, &target);
    }
    auto value = expression(initializer, State{});
    if (value.shape.ranges.empty()) fail("constant initializer type mismatch: expected an array");
    if (value.shape.dynamicBounds) fail("constant initializer requires static array bounds");
    const auto& bounds = value.shape.ranges.front();
    target.ranges.front() = {bounds.left, bounds.right, bounds.ascending, domain.indexEnumeration};
    if (!compatible(target, value.shape)) fail("constant initializer type mismatch");
    if (bounds.length() && (std::min(bounds.left, bounds.right) < domain.left ||
        std::max(bounds.left, bounds.right) > domain.right))
      fail("array bounds violate the index subtype");
    return value;
  }

  void addConstant(const vhdl::ConstantDeclaration& declaration) {
    struct Capture {
      RTLConstructor& owner;
      const vhdl::ConstantDeclaration& declaration;
      int exceptions = std::uncaught_exceptions();
      ~Capture() noexcept(false) { if (std::uncaught_exceptions() == exceptions) owner.constantIntent(declaration); }
    } capture{*this, declaration};
    InitializerScope initializerScope(initializerContext_);
    const auto type = resolveSubtype(declaration.object.type);
    const auto name = key(type.name);
    std::set<std::string> names;
    for (const auto& id : declaration.object.names)
      if (reals_.contains(key(id)) || strings_.contains(key(id)) || subtypes_.contains(key(id)) || functions_.contains(key(id)) || booleans_.contains(key(id)) || !names.insert(key(id)).second || objects_.contains(key(id)) || integers_.contains(key(id)) ||
          integerTables_.contains(key(id)) || (enumerations_.contains(key(id)) || records_.contains(key(id))) || arrayDeclarations_.contains(key(id)))
        fail("duplicate constant: " + key(id));
    if (name == "string") {
      // Reuse the static string evaluator for elaboration. Other string
      // initializers may still appear in ignored report and assertion text.
      if (!type.constraint && staticString(*declaration.value)) {
        const auto value = stringValue(*declaration.value);
        for (const auto& id : declaration.object.names) strings_.emplace(key(id), value);
      }
      return;
    }
    if (name == "boolean") {
      const auto value = scalar(*declaration.value);
      checkStaticType(value, type, nullptr);
      for (const auto& id : declaration.object.names) booleans_.emplace(key(id), value.value);
      return;
    }
    if (name == "integer" || name == "natural" || name == "positive") {
      const auto value = integer(*declaration.value);
      checkInteger(value, type);
      const bool local = locallyStaticPortIndex(*declaration.value) &&
          (!type.constraint ||
           ((!type.constraint->leftExpression || locallyStaticPortIndex(*type.constraint->leftExpression)) &&
            (!type.constraint->rightExpression || locallyStaticPortIndex(*type.constraint->rightExpression))));
      for (const auto& id : declaration.object.names) {
        integers_.emplace(key(id), value);
        if (local) locallyStaticIntegers_.insert(key(id));
      }
      return;
    }
    const auto& initializer = *declaration.value;
    if (arrayDeclarations_.contains(name)) {
      const auto& array = *arrayDeclarations_.at(name);
      if (libraryContext_.precedes(type.name.span.start.offset, array.span.start.offset)) fail("array type used before declaration");
      const auto element = key(array.elementType.name);
      if (element == "integer" || element == "natural" || element == "positive") {
        const auto bounds = constantBounds(array, type, initializer);
        if (!bounds.size()) fail("null array constant is unsupported");
        IntegerTable table{bounds, {}, &array};
        for (const auto* item : arrayAggregateElements(initializer, bounds)) {
          const auto value = integer(*item);
          checkInteger(value, array.elementType);
          table.values.push_back(value);
        }
        for (const auto& id : declaration.object.names) integerTables_.emplace(key(id), table);
        return;
      }
    }
    const auto* openArray = unconstrainedArray(type);
    const bool inferBounds = openArray || (!type.constraint && logicVectorType(name));
    const auto target = shape(declaration.object.type, inferBounds);
    auto value = [&] {
      if (inferBounds) {
        const auto domain = openArray ? arrayIndexDomain(*openArray, target.ranges.front().indexEnumeration) :
            predefinedIntegerBounds("natural").value();
        return unconstrainedConstantValue(initializer, target, domain);
      }
      if (arrayDeclarations_.contains(name) && !target.size()) fail("null array constant is unsupported");
      auto result = expression(initializer, State{}, &target);
      if (!target.ranges.empty()) result.shape = target;
      return result;
    }();
    for (auto* bit : value.bits) if (!bit->isConstant()) fail("constant initializer must be static");
    for (const auto& id : declaration.object.names)
      objects_.emplace(key(id), Object{value, false, false, false, true});
  }

  void checkLabels(const auto& scope) {
    std::set<std::string> labels;
    for (const auto& instance : scope.instantiations)
      if (!labels.insert(key(instance.label)).second) fail("duplicate concurrent label");
    for (const auto& process : scope.processes)
      if (process.label && !labels.insert(key(*process.label)).second) fail("duplicate concurrent label");
    for (const auto& block : scope.blocks) {
      if (!labels.insert(key(block.label)).second) fail("duplicate concurrent label");
      checkLabels(block);
    }
    for (const auto& generate : scope.generates) {
      if (!generate.label.spelling.empty() && !labels.insert(key(generate.label)).second)
        fail("duplicate concurrent label");
      checkLabels(generate);
      for (const auto& branch : generate.alternatives)
        checkLabels(branch);
    }
  }

  void lowerNestedScopes(const auto& parent, const State& state, const std::string& prefix) {
    for (const auto& generate : parent.generates) lowerGenerate(generate, state, prefix);
    for (const auto& block : parent.blocks) {
      DiagnosticScope location(block.label.span);
      lowerScopedBody(block, state, prefix + block.label.spelling + ".", true);
    }
  }

  void lowerScopedBody(const auto& branch, const State& state, const std::string& scope,
                       bool block = false) {
    if (++steps_ > 100000)
      fail(block ? "static block elaboration limit exceeded" :
                                       "static generate elaboration limit exceeded");
    const auto outerPrefix = objectPrefix_;
    objectPrefix_ = scope;
    std::optional<LocalBindings> bindings;
    if (block) bindings.emplace(*this, true);
    declarations(branch.arrayTypes, branch.constants, branch.recordTypes, branch.signals,
                 branch.enumerationTypes, branch.functions, branch.subtypes, bindings ? &*bindings : nullptr);
    std::set<std::string> localSignals;
    for (const auto& signal : branch.signals) for (const auto& name : signal.names) localSignals.insert(key(name));
    inferMemories(branch, &localSignals);
    for (const auto& assignment : branch.assignments) concurrent(assignment, state);
    lowerNestedScopes(branch, state, scope);
    for (const auto& instance : branch.instantiations) lowerInstance(instance, scope);
    for (const auto& process : branch.processes) lowerProcess(process);
    finalizeMemories(&localSignals);
    for (const auto& name : localSignals) {
      memories_.erase(name);
      if (recordMemoryObjects_.erase(name)) objects_.erase(name);
    }
    // Bindings are local to this elaborated body; hardware and driver tracking
    // remain live after the scope ends, including reads through outer signals.
    for (const auto& signal : branch.signals) for (const auto& name : signal.names) {
      generatedObjects_.emplace_back(scope + name.spelling, objects_.at(key(name)));
      objects_.erase(key(name));
    }
    for (const auto& constant : branch.constants) for (const auto& name : constant.object.names) {
      objects_.erase(key(name));
      integers_.erase(key(name));
      locallyStaticIntegers_.erase(key(name));
      booleans_.erase(key(name));
      strings_.erase(key(name));
      integerTables_.erase(key(name));
    }
    for (const auto& array : branch.arrayTypes) {
      arrays_.erase(key(array.name));
      arrayDeclarations_.erase(key(array.name));
      arrayTypeOffsets_.erase(key(array.name));
      arrayTypeRanges_.erase(key(array.name));
    }
    for (const auto& record : branch.recordTypes) {
      records_.erase(key(record.name));
      recordOffsets_.erase(key(record.name));
    }
    for (const auto& subtype : branch.subtypes) subtypes_.erase(key(subtype.name));
    for (const auto& function : branch.functions) {
      functions_.erase(key(function.name));
      localFunctionEnvironments_.erase(&function);
    }
    for (const auto& enumeration : branch.enumerationTypes) {
      for (const auto& literal : enumeration.literals) {
        const auto id = key(literal);
        auto& values = enumLiterals_.at(id);
        std::erase_if(values, [&](const auto& value) { return value.shape.enumeration == &enumeration; });
        if (values.empty()) { enumLiterals_.erase(id); objects_.erase(id); }
        else objects_.at(id).value = values.front();
      }
      enumerations_.erase(key(enumeration.name));
    }
    objectPrefix_ = outerPrefix;
  }

  void lowerGenerate(const vhdl::GenerateStatement& statement, const State& state,
                     const std::string& prefix) {
    DiagnosticScope location(statement.conditional ? statement.label.span : statement.iterator.span);
    if (statement.conditional) {
      const auto selected = [&](const vhdl::GenerateStatement& branch) {
        if (!branch.condition) return true;
        const auto value = scalar(*branch.condition, nullptr);
        if (!value.boolean) fail("if generate condition must be a static boolean");
        return value.value != 0;
      };
      const auto scope = prefix + statement.label.spelling + ".";
      if (selected(statement)) lowerScopedBody(statement, state, scope);
      else for (const auto& branch : statement.alternatives) {
        if (selected(branch)) { lowerScopedBody(branch, state, scope); break; }
      }
      return;
    }
    auto name = key(statement.iterator);
    if (reals_.contains(name) || strings_.contains(name) || integers_.contains(name) || objects_.contains(name) || integerTables_.contains(name) ||
        (enumerations_.contains(name) || records_.contains(name)) || arrayDeclarations_.contains(name)) fail("shadowed generate parameter");
    const auto bounds = range(statement.range);
    for (size_t i = 0; i < bounds.size(); ++i) {
      integers_[name] = bounds.ascending ? bounds.left + i : bounds.left - i;
      const auto scope = prefix + (statement.label.spelling.empty() ? name : statement.label.spelling) +
          "[" + std::to_string(integers_[name]) + "].";
      lowerScopedBody(statement, state, scope);
    }
    integers_.erase(name);
  }

  static bool extendedName(const vhdl::Name& name) {
    return !name.spelling.empty() && name.spelling.front() == '\\';
  }

  static std::string primitiveName(const vhdl::Name& name) {
    if (!extendedName(name)) return name.spelling;
    std::string result;
    for (size_t i = 1; i + 1 < name.spelling.size(); ++i) {
      result += name.spelling[i];
      if (name.spelling[i] == '\\' && i + 2 < name.spelling.size() && name.spelling[i + 1] == '\\') ++i;
    }
    return result;
  }

  static SNLTerm* primitiveTerm(SNLDesign* model, const vhdl::Name& name) {
    return extendedName(name) ? model->getTerm(NLName(primitiveName(name))) :
        model->getTermCaseInsensitive(NLName(name.spelling));
  }

  static SNLParameter* primitiveParameter(SNLDesign* model, const vhdl::Name& name) {
    SNLParameter* parameter = nullptr;
    if (extendedName(name)) {
      parameter = model->getParameter(NLName(primitiveName(name)));
    } else {
      const auto folded = foldNameCase(name.spelling);
      for (auto* candidate : model->getParameters()) {
        if (foldNameCase(candidate->getName().getString()) != folded) continue;
        if (parameter) fail("ambiguous primitive parameter: " + name.spelling);
        parameter = candidate;
      }
    }
    if (!parameter) fail("unknown primitive parameter: " + name.spelling);
    return parameter;
  }

  static std::string parameterValue(SNLParameter::Type type, const GenericValue& value, const NLName& name,
                                    bool primitive = false) {
    using Type = SNLParameter::Type;
    if (value.bits && !value.bits->empty() && type == Type::Binary)
      return std::to_string(value.bits->size()) + "'b" + foldNameCase(*value.bits);
    if (value.text && type == Type::String) return *value.text;
    if (value.real && type == Type::Decimal) return realLiteral(*value.real);
    if (!value.bits && !value.text && !value.real) {
      if (value.scalar.boolean && type == Type::Boolean) {
        // The Verilog dumper expects numeric Boolean defaults on model parameters.
        if (primitive) return value.scalar.value ? "TRUE" : "FALSE";
        return value.scalar.value ? "1" : "0";
      }
      if (!value.scalar.boolean && type == Type::Decimal) return std::to_string(value.scalar.value);
    }
    fail(std::string("generic value type does not match ") + (primitive ? "primitive " : "") +
        "parameter: " + name.getString());
  }

  GenericValue undeclaredPrimitiveActual(const SNLParameter* parameter, const Expr& actual) {
    DiagnosticScope location(actual.span);
    using Type = SNLParameter::Type;
    if (parameter->getType() == Type::String) return {{}, {}, stringValue(actual)};
    if (parameter->getType() != Type::Binary) return {scalar(actual), {}};
    const auto value = expression(actual, State{});
    const auto& type = value.shape;
    if (type.types.empty() || (type.types.back() != "bit" && type.types.back() != "std_logic") ||
        !type.declarations.empty() || type.ranges.size() > 1)
      fail("binary primitive parameter requires static logic: " + parameter->getName().getString());
    return {{}, staticGenericBits(value, false)};
  }

  std::unique_ptr<RTLConstructor> componentScope(const vhdl::EntityDeclaration& component,
      const vhdl::PackageDeclaration* owner, const GenericValues& overrides) {
    auto scope = std::make_unique<RTLConstructor>(
        design_, component, architecture_, syntax_, libraryContext_, overrides, build_);
    if (owner) {
      scope->context(owner->context);
      for (const auto& function : owner->functions)
        scope->functions_.emplace(key(function.name), FunctionBinding{owner, &function});
      scope->declarations(owner->arrayTypes, owner->constants, owner->recordTypes,
          {}, owner->enumerationTypes, {}, owner->subtypes);
    } else {
      scope->inheritStaticScope(*this);
    }
    return scope;
  }

  SNLDesign* componentBlackbox(const vhdl::EntityDeclaration& component,
      const vhdl::PackageDeclaration* owner, const RTLConstructor& effective,
      const std::map<std::string, Shape>& shapes) {
    auto* library = libraryContext_.owner(component.span.start.offset);
    const NLName modelName(component.name.spelling);
    const auto signature = "component:" + (owner ? "package:" + key(owner->name) :
        "architecture:" + key(architecture_.entity) + ":" + key(architecture_.name)) + ":" +
        std::string(libraryContext_.source.substr(component.span.start.offset,
            component.span.end.offset - component.span.start.offset));
    auto* model = extendedName(component.name) ? library->getSNLDesign(modelName) :
        library->getSNLDesignCaseInsensitive(modelName);
    const bool create = !model;
    if (create) {
      model = SNLDesign::create(library, SNLDesign::Type::AutoBlackBox, modelName);
      libraryContext_.created.push_back(model);
      libraryContext_.sourceMap.annotate(model, component.span, true);
      RTLSourceProperty::attach(model, signature, {});
      // Resolve declaration defaults independently of explicit instance actuals.
      // Required generics are available to later defaults but have no model default.
      GenericValues required;
      for (const auto& generic : component.generics) if (!generic.defaultValue)
        for (const auto& name : generic.names)
          required.emplace(key(name), effective.resolvedGenerics_.at(key(name)));
      std::unique_ptr<RTLConstructor> defaults;
      if (!effective.genericOverrides_.empty()) {
        defaults = componentScope(component, owner, required);
        defaults->prepareEntity();
      }
      const auto& declared = defaults ? defaults->resolvedGenerics_ : effective.resolvedGenerics_;
      for (const auto& generic : component.generics) for (const auto& name : generic.names) {
        const auto& value = declared.at(key(name));
        const auto type = key(generic.type.name);
        if (value.bits && !logicVectorType(type) && type != "bit" && type != "std_logic" && type != "std_ulogic")
          fail("unsupported black-box generic type: " + type);
        using Type = SNLParameter::Type;
        const auto parameterType = value.bits ? Type::Binary : value.text ? Type::String :
            value.scalar.boolean ? Type::Boolean : Type::Decimal;
        const NLName parameterName(name.spelling);
        if (generic.defaultValue)
          SNLParameter::create(model, parameterName, parameterType, parameterValue(parameterType, value, parameterName));
        else
          SNLParameter::create(model, parameterName, parameterType);
      }
    } else {
      const auto* property = dynamic_cast<RTLSourceProperty*>(model->getProperty("VHDLRTLSource"));
      if (!model->isAutoBlackBox() || !property || property->signature != signature)
        fail("conflicting black-box component: " + component.name.spelling);
    }
    for (const auto& port : component.ports) for (const auto& name : port.names) {
      DiagnosticScope location(name.span);
      const auto& shape = shapes.at(key(name));
      if (port.mode == vhdl::PortMode::Linkage || shape.integerWidth || shape.enumeration ||
          !shape.fields.empty() || shape.ranges.size() > 1 || shape.dynamicBounds || !shape.size())
        fail("unsupported black-box port type or shape: " + name.spelling);
      const auto direction = port.mode == vhdl::PortMode::In ? SNLTerm::Direction::Input :
          port.mode == vhdl::PortMode::InOut ? SNLTerm::Direction::InOut : SNLTerm::Direction::Output;
      const NLName termName(name.spelling);
      if (create) {
        if (shape.ranges.empty())
          declaration(SNLScalarTerm::create(model, direction, termName), name.span);
        else {
          const auto& bounds = shape.ranges.front();
          if (!std::in_range<NLID::Bit>(bounds.left) || !std::in_range<NLID::Bit>(bounds.right))
            fail("black-box port bounds out of range: " + name.spelling);
          declaration(SNLBusTerm::create(model, direction, bounds.left, bounds.right, termName), name.span);
        }
      } else {
        auto* term = model->getTerm(termName);
        auto* bus = dynamic_cast<SNLBusTerm*>(term);
        if (!term || term->getDirection() != direction || bool(bus) != !shape.ranges.empty() ||
            (bus && (bus->getMSB() != shape.ranges.front().left || bus->getLSB() != shape.ranges.front().right)))
          fail("black-box port interface mismatch: " + name.spelling);
      }
    }
    return model;
  }

  void lowerInstance(const vhdl::EntityInstantiation& instance, const std::string& prefix = "") {
    if (libraryContext_.progress) libraryContext_.progress->checkpoint(entity_.name.spelling);
    DiagnosticScope location(instance.span);
    if (instance.architecture)
      fail("unsupported RTL entity binding");
    if (!libraries_.contains(key(instance.library))) fail("library is not visible: " + key(instance.library));
    auto* targetLibrary = libraryContext_.resolve(work_, key(instance.library));
    const vhdl::EntityDeclaration* entity = nullptr;
    for (const auto& candidate : syntax_.entities)
      if (libraryContext_.owner(candidate.span.start.offset) == targetLibrary &&
          key(candidate.name) == key(instance.entity)) entity = &candidate;
    if (instance.component && !components_.contains(key(instance.entity)))
      fail("component is not visible: " + key(instance.entity));
    SNLDesign* primitive = nullptr;
    try {
      primitive = libraryContext_.primitives.find(primitiveName(instance.entity),
          !extendedName(instance.entity), instance.component ? nullptr : targetLibrary);
    } catch (const NLException& error) { fail(error.what()); }
    bool generatedInterface = false;
    vhdl::EntityDeclaration generated;
    if (primitive) {
      try { SNLHDLPrimitives::validateInterface(primitive); }
      catch (const NLException& error) { fail(error.what()); }
      if (entity) {
        for (const auto& candidate : syntax_.architectures)
          if (libraryContext_.owner(candidate.span.start.offset) == targetLibrary &&
              key(candidate.entity) == key(instance.entity))
            fail("behavioral HDL definition conflicts with primitive: " + key(instance.entity));
      } else if (instance.component) {
        entity = components_.at(key(instance.entity));
      } else {
        generatedInterface = true;
        generated.name = instance.entity;
        generated.span = instance.span;
        for (auto* term : primitive->getTerms()) {
          vhdl::PortDeclaration port;
          // Extended formal names preserve the exact Liberty spelling. Named
          // associations below still accept basic identifiers case-insensitively.
          auto spelling = term->getName().getString();
          std::string escaped = "\\";
          for (char c : spelling) { escaped += c; if (c == '\\') escaped += c; }
          escaped += "\\";
          port.names.push_back({escaped, escaped, instance.span});
          port.mode = term->getDirection() == SNLTerm::Direction::Input ? vhdl::PortMode::In :
              term->getDirection() == SNLTerm::Direction::Output ? vhdl::PortMode::Out : vhdl::PortMode::InOut;
          const auto type = dynamic_cast<SNLBusTerm*>(term) ? "std_logic_vector" : "std_logic";
          port.type.name = {type, type, instance.span};
          if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
            vhdl::DiscreteRange range;
            range.left = bus->getMSB(); range.right = bus->getLSB();
            range.ascending = range.left < range.right;
            port.type.constraint = range;
          }
          generated.ports.push_back(std::move(port));
        }
        entity = &generated;
      }
      if (generatedInterface && (instance.formals.size() != instance.actuals.size() ||
          std::any_of(instance.formals.begin(), instance.formals.end(),
          [](const auto& formal) { return !formal.has_value(); })))
        fail("positional primitive associations require an explicit VHDL declaration");
    }
    const bool blackbox = !entity && instance.component && libraryContext_.blackboxUnknownComponents;
    if (blackbox) entity = components_.at(key(instance.entity));
    if (!entity) fail("missing entity: " + key(instance.entity));
    const auto& interface = instance.component ? *components_.at(key(instance.entity)) : *entity;
    std::vector<std::string> genericNames;
    for (const auto& generic : interface.generics)
      for (const auto& name : generic.names) genericNames.push_back(key(name));
    GenericValues overrides;
    std::map<std::string, const Expr*> actuals;
    std::vector<std::pair<SNLParameter*, std::string>> instanceParameters;
    std::set<NLName> boundParameters;
    const auto bindParameter = [&](SNLParameter* parameter, const GenericValue& value) {
      if (!boundParameters.insert(parameter->getName()).second)
        fail("duplicate primitive parameter association: " + parameter->getName().getString());
      instanceParameters.emplace_back(parameter, parameterValue(parameter->getType(), value, parameter->getName(), true));
    };
    bool named = false;
    for (size_t i = 0; i < instance.generics.size(); ++i) {
      const auto& association = instance.generics[i];
      DiagnosticScope location(association.span);
      if (primitive && interface.generics.empty() && entity->generics.empty()) {
        if (!association.formal) fail("positional primitive generic associations require an explicit VHDL generic declaration");
        auto* parameter = primitiveParameter(primitive, *association.formal);
        bindParameter(parameter, undeclaredPrimitiveActual(parameter, *association.actual));
        continue;
      }
      if (!association.formal && named) fail("positional generic follows named generic");
      if (!association.formal && i >= genericNames.size()) fail("too many generic actuals");
      named |= association.formal.has_value();
      const auto name = association.formal ? key(*association.formal) : genericNames[i];
      if (std::find(genericNames.begin(), genericNames.end(), name) == genericNames.end() ||
          !actuals.emplace(name, association.actual.get()).second) fail("invalid generic association");
      overrides.emplace(name, GenericValue{});
    }
    std::unique_ptr<RTLConstructor> componentDefaultScope;
    const vhdl::PackageDeclaration* owner = nullptr;
    if (instance.component) {
      // Resolve the component interface before default binding by name. Actuals
      // belong to the caller; defaults belong to the component declaration.
      for (const auto& package : syntax_.packages)
        for (const auto& component : package.components)
          if (&component == &interface) owner = &package;
      componentDefaultScope = componentScope(interface, owner, overrides);
      componentDefaultScope->genericActual_ = [&](const std::string& name, const Shape* expected,
                                         const vhdl::ArrayTypeDeclaration* openArray) {
        return genericValue(*actuals.at(name), expected, openArray);
      };
      componentDefaultScope->prepareEntity();
      overrides = componentDefaultScope->resolvedGenerics_;
    }
    RTLConstructor childScope(design_, *entity, architecture_, syntax_, libraryContext_, overrides, build_);
    if (!instance.component) childScope.genericActual_ = [&](const std::string& name, const Shape* expected,
                                                           const vhdl::ArrayTypeDeclaration* openArray) {
      return genericValue(*actuals.at(name), expected, openArray);
    };
    if (primitive) {
      childScope.stdLogic_ = stdLogic_ || generatedInterface;
      childScope.selectedBuiltins_ = selectedBuiltins_;
      childScope.numeric_ = numeric_;
      childScope.arith_ = arith_;
      childScope.unsigned_ = unsigned_;
      childScope.signed_ = signed_;
      childScope.work_ = work_;
    }
    auto& entityScope = instance.component && entity == &interface ?
        *componentDefaultScope : childScope;
    if (&entityScope == &childScope) childScope.prepareEntity();
    if (!primitive && !blackbox) overrides = childScope.genericOverrides_;
    std::map<std::string, Shape> formalShapes;
    for (const auto& port : entity->ports)
      for (const auto& name : port.names) formalShapes.emplace(key(name), entityScope.shape(port.type));
    if (instance.component && !blackbox) {
      const auto& component = *components_.at(key(instance.entity));
      std::map<std::string, vhdl::PortMode> modes;
      for (const auto& port : entity->ports)
        for (const auto& name : port.names) modes.emplace(key(name), port.mode);
      std::set<std::string> declaredPorts;
      for (const auto& port : component.ports) for (const auto& name : port.names) {
        const auto id = key(name);
        const auto declaredShape = componentDefaultScope->shape(port.type);
        if (!declaredPorts.insert(id).second || !modes.contains(id) || modes.at(id) != port.mode ||
            !compatible(declaredShape, formalShapes.at(id))) fail("component port interface mismatch");
        // Formal selections name the component interface; binding to the entity
        // preserves position even when their index bounds differ.
        formalShapes.at(id) = declaredShape;
      }
      if (declaredPorts.size() != modes.size())
        fail("component declaration does not match entity interface");
      std::map<std::string, std::string> entityGenerics;
      for (const auto& generic : entity->generics)
        for (const auto& name : generic.names) entityGenerics.emplace(key(name), key(generic.type.name));
      for (const auto& generic : component.generics)
        for (const auto& name : generic.names) {
          const auto id = key(name);
          if (!entityGenerics.contains(id) || entityGenerics.at(id) != key(generic.type.name))
            fail("component generic interface mismatch: " + id);
        }
    }
    if (primitive) {
      for (const auto& generic : entity->generics) for (const auto& name : generic.names) {
        DiagnosticScope location(name.span);
        auto* parameter = primitiveParameter(primitive, name);
        const auto& value = entityScope.resolvedGenerics_.at(key(name));
        const auto type = key(generic.type.name);
        if (value.bits && !logicVectorType(type) && type != "bit" && type != "std_logic" && type != "std_ulogic")
          fail("unsupported primitive generic type: " + type);
        bindParameter(parameter, value);
      }
    }
    auto* model = primitive;
    if (blackbox) {
      model = componentBlackbox(interface, owner, entityScope, formalShapes);
      unboundComponent_ = key(instance.entity);
      for (const auto& generic : interface.generics) for (const auto& name : generic.names) {
        auto* parameter = model->getParameter(NLName(name.spelling));
        const auto& value = overrides.at(key(name));
        if (!parameter) fail("missing black-box parameter: " + name.spelling);
        const auto literal = parameterValue(parameter->getType(), value, parameter->getName());
        if (actuals.contains(key(name)) || !parameter->hasDefaultValue() || literal != parameter->getValue())
          instanceParameters.emplace_back(parameter, literal);
      }
    } else if (!primitive) {
      model = build_(targetLibrary, key(instance.entity), overrides);
    }
    if (const auto* property = dynamic_cast<RTLSourceProperty*>(model->getProperty("VHDLRTLSource"))) {
      if (!property->unboundComponent.empty()) unboundComponent_ = property->unboundComponent;
      for (const auto& [path, content] : property->initializationFiles) {
        const auto [dependency, inserted] = initializationFiles_->emplace(path, content);
        if (!inserted && dependency->second != content) fail("initialization file changed during elaboration: " + path);
      }
    }
    std::vector<SNLTerm*> ports;
    std::map<SNLTerm*, std::string> portKeys;
    for (const auto& declaration : interface.ports) for (const auto& name : declaration.names) {
      SNLTerm* matching = nullptr;
      try {
        matching = primitive ? primitiveTerm(model, name) :
            (extendedName(name) ? model->getTerm(NLName(name.spelling)) :
             model->getTermCaseInsensitive(NLName(name.spelling)));
      } catch (const NLException& error) { fail(error.what()); }
      if (!matching) fail("missing bound port: " + name.spelling);
      if (primitive) {
        const auto& formalShape = formalShapes.at(key(name));
        if (formalShape.integerWidth || formalShape.enumeration || !formalShape.fields.empty() ||
            formalShape.ranges.size() > 1 || formalShape.dynamicBounds ||
            (bool(dynamic_cast<SNLBusTerm*>(matching)) != !formalShape.ranges.empty()))
          fail("unsupported primitive port type or shape: " + name.spelling);
        const auto direction = declaration.mode == vhdl::PortMode::In ? SNLTerm::Direction::Input :
            declaration.mode == vhdl::PortMode::Out || declaration.mode == vhdl::PortMode::Buffer ?
            SNLTerm::Direction::Output : SNLTerm::Direction::InOut;
        if (declaration.mode == vhdl::PortMode::Linkage || matching->getDirection() != direction ||
            matching->getWidth() != formalShapes.at(key(name)).size())
          fail("primitive port interface mismatch: " + name.spelling);
      }
      if (!portKeys.emplace(matching, key(name)).second) fail("duplicate bound primitive port");
      ports.push_back(matching);
    }
    if (primitive && ports.size() != model->getTerms().size()) fail("primitive port interface mismatch");
    const auto instanceName = prefix + instance.label.spelling;
    if (!instanceNames_.insert(prefix + key(instance.label)).second) fail("duplicate instance label");
    auto* child = declaration(SNLInstance::create(design_, model, NLName(instanceName)), instance.span);
    for (const auto& [parameter, value] : instanceParameters)
      SNLInstParameter::create(child, parameter, value);
    if (retainingIntent()) {
      if (const auto* modelIntent = VHDLIntent::get(model)) {
        auto record = std::get<IntentDict>(modelIntent->value);
        record["instance"] = intentDeclaration(instance.label, "instance");
        record["context"] = design_->getName().getString() + "/" + instanceName;
        record["model_context"] = model->getName().getString();
        IntentList actuals;
        for (const auto& association : instance.generics)
          actuals.emplace_back(IntentDict{{"formal", association.formal ? association.formal->spelling : std::string{}},
              {"expression", expressionIntent(association.actual.get())}});
        record["generic_actuals"] = std::move(actuals);
        VHDLIntent::attach(child, libraryContext_.intentSession, std::move(record));
      }
    }
    std::map<SNLTerm*, std::vector<bool>> bound;
    SNLTerm* previousPort = nullptr;
    named = false;
    for (size_t i = 0; i < instance.actuals.size(); ++i) {
      auto* port = i < ports.size() ? ports[i] : nullptr;
      if (!instance.formals.empty() && instance.formals[i]) {
        named = true;
        port = nullptr;
        if (primitive) {
          try { port = primitiveTerm(model, *instance.formals[i]); }
          catch (const NLException& error) { fail(error.what()); }
          if (port && !portKeys.contains(port)) port = nullptr;
        } else {
          for (auto* candidate : ports)
            if (portKeys.at(candidate) == key(*instance.formals[i])) port = candidate;
        }
      } else if (named) fail("positional port follows named port");
      if (!port) fail("invalid port association");
      if (bound.contains(port) && previousPort != port)
        fail("individual port associations must be consecutive");
      previousPort = port;
      const auto& literalFormal = portKeys.at(port);
      Selection formal{literalFormal, formalShapes.at(literalFormal), 0};
      if (!instance.formalIndices.empty()) {
        for (const auto& indexExpr : instance.formalIndices[i]) {
          DiagnosticScope location(indexExpr->span);
          if (!isFieldSelector(*indexExpr) && !locallyStaticPortIndex(*indexExpr))
            fail("port formal index requires a locally static integer expression; "
                 "only literals, integer constants, and predefined arithmetic are supported");
          index(formal, *indexExpr);
        }
      }
      auto& covered = bound.try_emplace(port, port->getWidth(), false).first->second;
      std::vector<SNLBitTerm*> formalBits;
      size_t position = 0;
      for (auto* term : port->getBits()) {
        if (position >= formal.offset && position < formal.offset + formal.shape.size()) {
          if (covered[position]) fail("overlapping port associations");
          covered[position] = true;
          formalBits.push_back(term);
        }
        ++position;
      }
      if (formalBits.size() != formal.shape.size()) fail("port selection exceeds flattened port width");
      if (!instance.actualOpen.empty() && instance.actualOpen[i]) {
        DiagnosticScope location(instance.actuals[i].span);
        if (!instance.formalIndices.empty() && !instance.formalIndices[i].empty())
          fail("open cannot be associated with an individual port subelement or slice");
        if (port->getDirection() == SNLTerm::Direction::Input) {
          std::fill(covered.begin(), covered.end(), false);
          continue; // Apply the declaration default in its own scope below.
        }
        // As in the SV loader, an explicit empty connection leaves inst terms unconnected.
        continue;
      }
      const auto actualName = key(instance.actuals[i]);
      const Expr* actualExpression = !instance.actualLiterals.empty() ? instance.actualLiterals[i].get() : nullptr;
      Expr namedExpression;
      if (!actualExpression && (enumLiterals_.contains(actualName) || functions_.contains(actualName) ||
          actualName == "true" || actualName == "false")) {
        namedExpression.kind = Expr::Kind::Name;
        namedExpression.text = instance.actuals[i].spelling;
        namedExpression.canonical = actualName;
        namedExpression.span = instance.actuals[i].span;
        actualExpression = &namedExpression;
      }
      if (actualExpression && port->getDirection() == SNLTerm::Direction::Input) {
        const auto& expected = formal.shape;
        const auto value = expression(*actualExpression, State{}, &expected);
        if (value.bits.size() != formalBits.size() || !compatible(value.shape, expected))
          fail("port type or width mismatch");
        size_t bit = 0;
        for (auto* term : formalBits) child->getInstTerm(term)->setNet(value.bits[bit++]);
        continue;
      }
      if (instance.actuals[i].spelling.empty()) fail("literal port actual requires an input port");
      auto selected = selection(key(instance.actuals[i]));
      if (!instance.actualIndices.empty())
        for (const auto& indexExpr : instance.actualIndices[i]) index(selected, *indexExpr);
      const auto& object = objects_.at(selected.name);
      if (selected.shape.size() != formalBits.size() || !compatible(selected.shape, formal.shape))
        fail("port type or width mismatch");
      size_t bit = selected.offset;
      for (auto* term : formalBits) {
        auto* net = object.value.bits[bit++];
        if (port->getDirection() != SNLTerm::Direction::Input) {
          if (object.input || object.constant || !drivers_.insert(net).second)
            fail(port->getDirection() == SNLTerm::Direction::Output ?
                "invalid component output driver" : "invalid component inout connection");
        }
        if (port->getDirection() != SNLTerm::Direction::Output) reads_.insert(net);
        child->getInstTerm(term)->setNet(net);
      }
    }
    size_t portIndex = 0;
    for (const auto& declaration : interface.ports) {
      for (const auto& name : declaration.names) {
        const auto id = key(name);
        auto* port = ports.at(portIndex++);
        const bool complete = bound.contains(port) &&
            std::find(bound.at(port).begin(), bound.at(port).end(), false) == bound.at(port).end();
        if (complete) continue;
        if (port->getDirection() == SNLTerm::Direction::Output && !bound.contains(port)) continue;
        const auto* defaultValue = declaration.defaultValue.get();
        if (!defaultValue) fail("incomplete port association: " + port->getName().getString());
        if (port->getDirection() != SNLTerm::Direction::Input)
          fail("incomplete output port association: " + name.spelling);
        const auto expected = formalShapes.at(id);
        auto& defaultScope = componentDefaultScope ? *componentDefaultScope : childScope;
        const auto value = defaultScope.initializer(*defaultValue, expected);
        if (value.bits.size() != port->getWidth() || !compatible(value.shape, expected))
          fail("port default type or width mismatch");
        size_t bit = 0;
        for (auto* term : port->getBits()) {
          if (!bound.contains(port) || !bound.at(port)[bit]) child->getInstTerm(term)->setNet(value.bits[bit]);
          ++bit;
        }
        bound[port].assign(port->getWidth(), true);
      }
    }
  }

  void importPackage(const vhdl::PackageDeclaration& package, const std::string& member) {
    // Only declarations owned by this package are exported. Its context and
    // sibling declarations are available while elaborating their values and types.
    std::map<size_t, std::string> exported;
    const auto select = [&](const vhdl::Name& name) {
      const auto id = key(name);
      if (member == "all" || member == id) exported.emplace(name.span.start.offset, id);
    };
    for (const auto& constant : package.constants)
      for (const auto& name : constant.object.names) select(name);
    for (const auto& array : package.arrayTypes) select(array.name);
    for (const auto& record : package.recordTypes) select(record.name);
    for (const auto& subtype : package.subtypes) select(subtype.name);
    for (const auto& enumeration : package.enumerationTypes) {
      select(enumeration.name);
      for (const auto& literal : enumeration.literals) select(literal);
    }
    for (const auto& function : package.functions) select(function.name);
    for (const auto& component : package.components) select(component.name);
    if (member != "all" && exported.empty())
      fail("no declaration in package " + key(package.name) + ": " + member);
    if (std::all_of(exported.begin(), exported.end(), [&](const auto& entry) {
          return imported_.contains({&package, entry.second});
        })) return;

    RTLConstructor scope(design_, entity_, architecture_, syntax_, libraryContext_, {}, build_);
    scope.work_ = libraryContext_.owner(package.name.span.start.offset);
    scope.captureIntent_ = captureIntent_;
    scope.initializationFiles_ = initializationFiles_;
    scope.zero_ = zero_;
    scope.one_ = one_;
    scope.unknown_ = unknown_;
    scope.highImpedance_ = highImpedance_;
    scope.context(package.context);
    for (const auto& function : package.functions) {
      const auto name = key(function.name);
      if (scope.integers_.contains(name) || scope.booleans_.contains(name) ||
          (scope.objects_.contains(name) && !scope.enumLiterals_.contains(name)) ||
          !scope.functions_.emplace(name, FunctionBinding{&package, &function}).second)
        fail("ambiguous or overloaded package function: " + name);
    }
    scope.declarations(package.arrayTypes, package.constants, package.recordTypes, {},
        package.enumerationTypes, {}, package.subtypes);
    for (const auto& component : package.components)
      if (!scope.components_.emplace(key(component.name), &component).second) fail("ambiguous component");
    zero_ = scope.zero_;
    one_ = scope.one_;
    unknown_ = scope.unknown_;
    highImpedance_ = scope.highImpedance_;
    intentNominalTypes_.insert(scope.intentNominalTypes_.begin(), scope.intentNominalTypes_.end());
    intentRecordFields_.insert(scope.intentRecordFields_.begin(), scope.intentRecordFields_.end());

    for (const auto& [offset, name] : exported) {
      if (!imported_.insert({&package, name}).second) continue;
      std::vector<Value> literals;
      if (const auto found = scope.enumLiterals_.find(name); found != scope.enumLiterals_.end())
        for (const auto& value : found->second)
          if (std::any_of(package.enumerationTypes.begin(), package.enumerationTypes.end(),
                [&](const auto& type) { return value.shape.enumeration == &type; }))
            literals.push_back(value);
      const auto function = scope.functions_.find(name);
      const bool ownFunction = function != scope.functions_.end() && function->second.first == &package;
      const auto copy = [&]<typename Map>(Map RTLConstructor::* field) {
        const auto& from = scope.*field;
        if (const auto found = from.find(name); found != from.end())
          (this->*field).insert(*found);
      };
      if (integers_.contains(name) || booleans_.contains(name) || strings_.contains(name) ||
          reals_.contains(name) || subtypes_.contains(name) || arrayDeclarations_.contains(name) ||
          integerTables_.contains(name) || records_.contains(name) || enumerations_.contains(name) ||
          (functions_.contains(name) && (literals.empty() || ownFunction)) ||
          (objects_.contains(name) && !(enumLiterals_.contains(name) && (!literals.empty() || ownFunction))))
        fail("ambiguous package declaration: " + name);
      if (!literals.empty()) {
        auto& candidates = enumLiterals_[name];
        candidates.insert(candidates.end(), literals.begin(), literals.end());
        objects_.emplace(name, Object{literals.front(), false, false, false, true});
      } else if (!ownFunction) copy(&RTLConstructor::objects_);
      copy(&RTLConstructor::integers_);
      copy(&RTLConstructor::booleans_);
      copy(&RTLConstructor::strings_);
      copy(&RTLConstructor::locallyStaticIntegers_);
      copy(&RTLConstructor::integerTables_);
      copy(&RTLConstructor::subtypes_);
      copy(&RTLConstructor::records_);
      copy(&RTLConstructor::recordOffsets_);
      copy(&RTLConstructor::arrays_);
      copy(&RTLConstructor::arrayTypeOffsets_);
      copy(&RTLConstructor::arrayTypeRanges_);
      copy(&RTLConstructor::arrayDeclarations_);
      copy(&RTLConstructor::enumerations_);
      if (ownFunction) functions_.insert(*function);
      if (const auto component = scope.components_.find(name); component != scope.components_.end())
        if (!components_.insert(*component).second) fail("ambiguous component");
      if (const auto intent = scope.intentBindings_.find(name); intent != scope.intentBindings_.end()) {
        intentBindings_[name] = intent->second;
        intentDeclarations_.push_back(intent->second);
      }
    }
  }

  bool logicVisible(const std::string& name) const {
    return stdLogic_ || selectedBuiltins_.contains({"std_logic_1164", name});
  }

  bool numericVisible(const std::string& name) const {
    return numeric_ || selectedBuiltins_.contains({"numeric_std", name});
  }

  bool arithVisible(const std::string& name) const {
    return arith_ || selectedBuiltins_.contains({"std_logic_arith", name});
  }

  std::string resolvedNumericType(const std::string& name) const {
    if ((name != "unsigned" && name != "signed") || !arithVisible(name)) return name;
    if (numericVisible(name)) fail("ambiguous RTL type: " + name);
    return name == "unsigned" ? arithUnsigned : arithSigned;
  }

  void context(const vhdl::ContextClause& clauses) {
    for (const auto& library : clauses.libraries)
      for (const auto& name : library.names) libraries_.insert(key(name));
    for (const auto& use : clauses.uses) {
      DiagnosticScope location(use.span);
      if (use.selectedName.size() != 3) fail("unsupported RTL package visibility");
      const auto library = key(use.selectedName[0]);
      const auto package = key(use.selectedName[1]);
      const auto member = key(use.selectedName[2]);
      if (!libraries_.contains(library)) {
        if (library == "ieee") fail("unsupported RTL package visibility");
        fail("library is not visible: " + library);
      }
      if (library != "ieee" && library != "std") {
        auto* target = libraryContext_.resolve(work_, library);
        const auto found = std::find_if(syntax_.packages.begin(), syntax_.packages.end(), [&](const auto& candidate) {
          return !candidate.body && key(candidate.name) == package &&
              libraryContext_.owner(candidate.name.span.start.offset) == target;
        });
        if (found == syntax_.packages.end()) fail("missing package: " + package);
        importPackage(*found, member);
        continue;
      }
      if (library == "std") {
        if (package == "textio" && member == "all") textio_ = true;
        else if (!(package == "standard" && member == "all") &&
            !(package == "env" && (member == "all" || member == "stop" || member == "finish")))
          fail("unsupported RTL package visibility");
        continue;
      }
      if (member != "all") {
        static const std::map<std::string, std::set<std::string>> supported{
          {"std_logic_1164", {"std_logic", "std_ulogic", "std_logic_vector", "std_ulogic_vector",
              "to_bit", "to_bitvector", "to_stdulogic", "to_stdlogicvector", "to_stdulogicvector", "is_x",
              "rising_edge", "falling_edge"}},
          {"numeric_std", {"signed", "unsigned", "to_signed", "to_unsigned", "to_integer", "std_match",
              "resize", "shift_left", "shift_right", "rotate_left", "rotate_right"}},
          {"std_logic_arith", {"conv_integer", "conv_std_logic_vector", "unsigned", "signed"}}
        };
        const auto provider = supported.find(package);
        if (provider == supported.end() || !provider->second.contains(member))
          fail("unsupported IEEE package declaration: " + package + "." + member);
        selectedBuiltins_.emplace(package, member);
        continue;
      }
      if (package == "std_logic_1164") stdLogic_ = true;
      else if (package == "std_logic_unsigned") unsigned_ = true;
      else if (package == "std_logic_signed") signed_ = true;
      else if (package == "std_logic_arith") arith_ = true;
      else if (package == "numeric_std") numeric_ = true;
      else if (package != "math_real") fail("unsupported IEEE package: " + package);
    }
  }

  using FunctionBinding = std::pair<const vhdl::PackageDeclaration*, const vhdl::FunctionDeclaration*>;
  struct IntegerTable {
    Range bounds;
    std::vector<int64_t> values;
    const vhdl::ArrayTypeDeclaration* type = nullptr;
  };
  struct FunctionEnvironment {
    std::map<std::string, StaticScalar> values;
    SubtypeMap subtypes;
    std::map<std::string, Shape> records, arrayShapes;
    std::map<std::string, size_t> recordOffsets, arrayOffsets;
    std::map<std::string, Range> arrayRanges;
    std::map<std::string, const vhdl::EnumerationTypeDeclaration*> enumerations;
    std::map<std::string, FunctionBinding> functions;
    std::map<std::string, Object> constants;
    std::map<std::string, std::vector<Value>> enumLiterals;
    std::map<std::string, IntegerTable> arrays;
    std::map<std::string, const vhdl::ArrayTypeDeclaration*> arrayTypes;
    bool logic = false, numeric = false, arith = false, unsignedLogic = false, signedLogic = false;
    bool textio = false;
    std::set<std::pair<std::string, std::string>> selectedBuiltins;
    std::map<std::string, std::string> strings;
  };
  struct StaticScope {
    const FunctionEnvironment* environment = nullptr;
    const vhdl::PackageDeclaration* package = nullptr;
    const vhdl::PackageDeclaration* packageBody = nullptr;
    size_t bodyStart = 0;
    std::map<std::string, StaticScalar> values;
    std::map<std::string, const vhdl::TypeMark*> variables;
    std::map<std::string, IntegerTable> arrays;
    std::map<std::string, const vhdl::ArrayTypeDeclaration*> arrayTypes;
    SubtypeMap subtypes;
    std::map<std::string, std::string> variableAliases;

    std::string objectName(const std::string& name) const {
      if (const auto alias = variableAliases.find(name); alias != variableAliases.end() && !values.contains(name))
        return alias->second;
      return name;
    }
  };

  const Expr* convIntegerArgument(const Expr& expr, const StaticScope* scope = nullptr) const {
    if ((expr.kind != Expr::Kind::Indexed && expr.kind != Expr::Kind::Call) ||
        expr.left->kind != Expr::Kind::Name || key(*expr.left) != "conv_integer") return nullptr;
    const std::string name = "conv_integer";
    if (staticFunction(name, scope).second) return nullptr;
    if (!scope) {
      if (!arithVisible(name) || objects_.contains(name) || integers_.contains(name) ||
          booleans_.contains(name) || strings_.contains(name) || subtypes_.contains(name) ||
          integerTables_.contains(name) || arrayDeclarations_.contains(name)) return nullptr;
    } else {
      if (scope->values.contains(name) || scope->subtypes.contains(name) || staticArray(name, scope)) return nullptr;
      if (scope->environment) {
        const auto& env = *scope->environment;
        if ((!env.arith && !env.selectedBuiltins.contains({"std_logic_arith", name})) ||
            env.values.contains(name) || env.constants.contains(name) || env.subtypes.contains(name))
          return nullptr;
      } else {
        const auto imports = [&](const vhdl::PackageDeclaration* package) {
          if (!package) return false;
          return std::any_of(package->context.uses.begin(), package->context.uses.end(), [&](const auto& use) {
            const auto& selected = use.selectedName;
            return selected.size() == 3 && key(selected[0]) == "ieee" &&
                key(selected[1]) == "std_logic_arith" && (key(selected[2]) == name || key(selected[2]) == "all");
          });
        };
        if (!imports(scope->package) && !imports(scope->packageBody)) return nullptr;
      }
    }
    if (expr.kind == Expr::Kind::Indexed) {
      if (expr.right->kind != Expr::Kind::Range) return expr.right.get();
    } else if (expr.elements.size() == 1) {
      const auto* actual = expr.elements.front().get();
      if (actual->kind == Expr::Kind::Association && actual->left->kind == Expr::Kind::Name &&
          key(*actual->left) == "arg") return actual->right.get();
    }
    fail("conv_integer requires a single ARG argument");
  }

  const IntegerTable* staticArray(const std::string& name, const StaticScope* scope) const {
    if (scope) {
      if (scope->values.contains(name)) return nullptr;
      if (const auto found = scope->arrays.find(name); found != scope->arrays.end()) return &found->second;
      if (scope->environment) {
        const auto found = scope->environment->arrays.find(name);
        if (found != scope->environment->arrays.end()) return &found->second;
      }
    } else {
      const auto found = integerTables_.find(name);
      if (found != integerTables_.end()) return &found->second;
    }
    return nullptr;
  }

  const vhdl::ArrayTypeDeclaration* staticArrayType(const std::string& name, const StaticScope& scope) const {
    if (const auto found = scope.arrayTypes.find(name); found != scope.arrayTypes.end()) return found->second;
    if (scope.packageBody) for (const auto& type : scope.packageBody->arrayTypes)
      if (key(type.name) == name && type.span.start.offset < scope.bodyStart) return &type;
    if (scope.environment) {
      const auto found = scope.environment->arrayTypes.find(name);
      if (found != scope.environment->arrayTypes.end()) return found->second;
    }
    if (scope.package) for (const auto& type : scope.package->arrayTypes)
      if (key(type.name) == name) return &type;
    return nullptr;
  }

  vhdl::TypeMark resolveStaticSubtype(const vhdl::TypeMark& type, const StaticScope* scope) {
    if (scope && scope->subtypes.contains(key(type.name))) return resolveSubtype(type, &scope->subtypes);
    return resolveSubtype(type, scope && scope->environment ? &scope->environment->subtypes : nullptr);
  }

  Range staticRange(const vhdl::DiscreteRange& range, StaticScope* scope) {
    if (range.subtype) {
      const auto type = resolveStaticSubtype(vhdl::TypeMark{*range.subtype, std::nullopt}, scope);
      const auto name = key(type.name);
      if (!type.constraint || (name != "integer" && name != "natural" && name != "positive"))
        fail("range requires a constrained integer subtype");
      return staticRange(*type.constraint, scope);
    }
    if (range.attribute) return attributeRange(*range.attribute, scope);
    return {staticInteger(*range.leftExpression, scope), staticInteger(*range.rightExpression, scope), range.ascending};
  }

  IntegerTable staticArrayActual(const Expr& expression, const vhdl::TypeMark& formal, StaticScope& declarationScope,
                                StaticScope* caller) {
    const auto* type = staticArrayType(key(formal.name), declarationScope);
    if (!type || !scalarFunctionType(type->elementType) || key(type->elementType.name) == "boolean")
      fail("static array parameters require a one-dimensional integer array type");
    if (libraryContext_.precedes(formal.name.span.start.offset, type->span.start.offset))
      fail("array type is used before its declaration");
    if (expression.kind != Expr::Kind::Name) fail("static array actual must name an integer array constant or parameter");
    const auto* actual = staticArray(key(expression), caller);
    if (!actual || actual->type != type) fail("static array argument type mismatch");
    if (actual->bounds.indexEnumeration) fail("enumeration-indexed integer array parameters are unsupported");
    IntegerTable value = *actual;
    if (formal.constraint || !type->indexSubtype) {
      if (formal.constraint && !type->indexSubtype) fail("reconstraining an array type is not supported");
      if (type->indexType) fail("enumeration-indexed integer array parameters are unsupported");
      const auto bounds = staticRange(formal.constraint ? *formal.constraint : type->indexRange, &declarationScope);
      if (bounds.size() != value.values.size()) fail("static array argument length mismatch");
      value.bounds = bounds;
    }
    const auto indexSubtype = type->indexSubtype ? key(*type->indexSubtype) : "integer";
    const int64_t lower = indexSubtype == "natural" ? 0 : indexSubtype == "positive" ? 1 : INT32_MIN;
    if (value.bounds.left < lower || value.bounds.right < lower ||
        value.bounds.left > INT32_MAX || value.bounds.right > INT32_MAX)
      fail("array bounds violate the index subtype");
    for (const auto element : value.values) checkStaticType({element, false}, type->elementType, &declarationScope);
    return value;
  }

  struct BooleanSelection {
    const Object* object;
    std::vector<const Expr*> indices;
  };
  std::optional<BooleanSelection> booleanSelection(const Expr& expr, const StaticScope* scope = nullptr) const {
    BooleanSelection result{nullptr, {}};
    const auto* prefix = &expr;
    while (prefix->kind == Expr::Kind::Indexed && prefix->right->kind != Expr::Kind::Range) {
      result.indices.push_back(prefix->right.get());
      prefix = prefix->left.get();
    }
    if (prefix->kind != Expr::Kind::Name) return std::nullopt;
    const auto name = key(*prefix);
    if (scope) {
      if (scope->values.contains(name) || scope->arrays.contains(name)) return std::nullopt;
      if (scope->environment) {
        const auto found = scope->environment->constants.find(name);
        if (found != scope->environment->constants.end()) result.object = &found->second;
      }
    } else {
      const auto found = objects_.find(name);
      if (found != objects_.end()) result.object = &found->second;
    }
    if (!result.object || !result.object->constant || result.object->value.shape.types.back() != "boolean" ||
        result.indices.empty() || result.indices.size() != result.object->value.shape.ranges.size()) return std::nullopt;
    std::reverse(result.indices.begin(), result.indices.end());
    return result;
  }

  static const Expr* arrayAttribute(const Expr& expression) {
    if (expression.kind == Expr::Kind::Attribute) return &expression;
    if (expression.kind == Expr::Kind::Indexed && expression.left->kind == Expr::Kind::Attribute)
      return expression.left.get();
    return nullptr;
  }

  Range attributeRange(const Expr& expression, StaticScope* scope = nullptr) {
    DiagnosticScope location(expression.span);
    const auto* attribute = arrayAttribute(expression);
    if (!attribute) fail("expected an array attribute");
    if (expression.kind == Expr::Kind::Indexed && staticInteger(*expression.right, scope) != 1)
      fail("array attribute dimension must be 1");
    const auto& prefix = *attribute->left;
    if (scope) {
      if (prefix.kind == Expr::Kind::Name)
        if (const auto* array = staticArray(key(prefix), scope)) return array->bounds;
      fail("static function array attribute requires an integer array constant or parameter");
    }
    if (prefix.kind == Expr::Kind::Name) {
      const auto name = key(prefix);
      if (const auto found = integerTables_.find(name); found != integerTables_.end())
        return found->second.bounds;
      if (subtypes_.contains(name)) {
        const auto type = shape(vhdl::TypeMark{{prefix.text, prefix.canonical, prefix.span}, std::nullopt});
        if (type.ranges.empty()) fail("array attribute subtype prefix must denote an array");
        return type.ranges.front();
      }
      if (const auto found = arrayDeclarations_.find(name); found != arrayDeclarations_.end()) {
        if (found->second->indexSubtype)
          fail("array attribute requires a constrained type or object");
        if (libraryContext_.precedes(prefix.span.start.offset, found->second->span.start.offset))
          fail("array type is used before its declaration: " + name);
        return arrayTypeRanges_.at(name);
      }
    }
    const auto selected = selection(prefix);
    if (selected.shape.ranges.empty()) fail("array attribute prefix must denote an array");
    if (selected.shape.dynamicBounds && key(*attribute) != "length")
      fail("array attribute requires static bounds");
    return selected.shape.ranges.front();
  }

  std::optional<Range> predefinedIntegerAttributeBounds(const Expr& prefix, const StaticScope* scope) const {
    if (prefix.kind != Expr::Kind::Name) return std::nullopt;
    const auto name = key(prefix);
    const auto bounds = predefinedIntegerBounds(name);
    if (!bounds) return std::nullopt;
    if (scope) {
      if (scope->values.contains(name) || scope->variableAliases.contains(name) ||
          staticArray(name, scope) || staticArrayType(name, *scope) || scope->subtypes.contains(name) ||
          (scope->environment && (scope->environment->values.contains(name) ||
              scope->environment->constants.contains(name) || scope->environment->subtypes.contains(name))))
        return std::nullopt;
      if (scope->package) {
        for (const auto& constant : scope->package->constants)
          for (const auto& declared : constant.object.names)
            if (key(declared) == name) return std::nullopt;
      }
    } else if (objects_.contains(name) || integerTables_.contains(name) || integers_.contains(name) ||
        booleans_.contains(name) || strings_.contains(name) || reals_.contains(name) || aliases_.contains(name)) {
      return std::nullopt;
    }
    if (staticFunction(name, scope).second) return std::nullopt;
    return bounds;
  }

  StaticScalar attributeScalar(const Expr& expression, StaticScope* scope = nullptr) {
    const auto* attribute = arrayAttribute(expression);
    const auto name = key(*attribute);
    if (name == "pos") {
      if (scope) fail("enumeration attributes in static function bodies are unsupported");
      const auto value = this->expression(expression, State{});
      int64_t ordinal = 0;
      for (auto* bit : value.bits) {
        const auto binary = constantValue(bit);
        if (!binary) fail("enumeration position requires a static value in this context");
        ordinal = ordinal * 2 + *binary;
      }
      return {ordinal, false};
    }
    if (name != "left" && name != "right" && name != "low" && name != "high" &&
        name != "length" && name != "ascending") fail("unsupported scalar array attribute: " + name);
    const auto scalarBounds = predefinedIntegerAttributeBounds(*attribute->left, scope);
    if (scalarBounds) {
      DiagnosticScope location(expression.span);
      if (expression.kind == Expr::Kind::Indexed) fail("scalar type attribute does not take a dimension");
      if (name == "length") fail("scalar types do not have a length attribute");
    }
    const auto bounds = scalarBounds ? *scalarBounds : attributeRange(expression, scope);
    if (name == "length") return {int64_t(bounds.length()), false};
    if (name == "ascending") return {bounds.ascending, true};
    if (bounds.indexEnumeration) fail("enumeration-valued array attributes are not supported");
    if (name == "left") return {bounds.left, false};
    if (name == "right") return {bounds.right, false};
    if (name == "low") return {bounds.ascending ? bounds.left : bounds.right, false};
    return {bounds.ascending ? bounds.right : bounds.left, false};
  }
  void addLocalFunction(const vhdl::FunctionDeclaration& function) {
    const auto name = key(function.name);
    if (!function.body) fail("architecture function forward declarations are unsupported: " + name);
    if (reals_.contains(name) || strings_.contains(name) || subtypes_.contains(name) || functions_.contains(name) || integers_.contains(name) || booleans_.contains(name) ||
        (objects_.contains(name) && !enumLiterals_.contains(name)) || integerTables_.contains(name) || records_.contains(name) ||
        enumerations_.contains(name) || arrayDeclarations_.contains(name))
      fail("duplicate or overloaded architecture function: " + name);
    functions_.emplace(name, FunctionBinding{nullptr, &function});
    auto& environment = localFunctionEnvironments_[&function];
    for (const auto& [id, value] : integers_) environment.values.emplace(id, StaticScalar{value, false});
    for (const auto& [id, value] : booleans_) environment.values.emplace(id, StaticScalar{value, true});
    environment.enumLiterals = enumLiterals_;
    environment.subtypes = subtypes_;
    environment.records = records_;
    environment.recordOffsets = recordOffsets_;
    environment.arrayShapes = arrays_;
    environment.arrayOffsets = arrayTypeOffsets_;
    environment.arrayRanges = arrayTypeRanges_;
    environment.enumerations = enumerations_;
    environment.functions = functions_;
    environment.arrays = integerTables_;
    environment.arrayTypes = arrayDeclarations_;
    for (const auto& [id, object] : objects_) if (object.constant) environment.constants.emplace(id, object);
    environment.strings = strings_;
    environment.textio = textio_;
    environment.selectedBuiltins = selectedBuiltins_;
    environment.logic = stdLogic_;
    environment.numeric = numeric_;
    environment.arith = arith_;
    environment.unsignedLogic = unsigned_;
    environment.signedLogic = signed_;
  }

  const vhdl::PackageDeclaration* packageBody(const vhdl::PackageDeclaration& declaration) const {
    for (const auto& package : syntax_.packages)
      if (package.body && key(package.name) == key(declaration.name) &&
          libraryContext_.owner(package.name.span.start.offset) == libraryContext_.owner(declaration.name.span.start.offset)) return &package;
    return nullptr;
  }

  FunctionBinding staticFunction(const std::string& name, const StaticScope* scope) const {
    if (!scope) {
      const auto found = functions_.find(name);
      if (found != functions_.end()) return found->second;
    } else if (scope->environment) {
      const auto found = scope->environment->functions.find(name);
      if (found != scope->environment->functions.end()) return found->second;
    } else if (scope->package) {
      for (const auto& function : scope->package->functions)
        if (key(function.name) == name) return {scope->package, &function};
      const vhdl::FunctionDeclaration* found = nullptr;
      if (const auto* body = packageBody(*scope->package))
        for (const auto& function : body->functions) if (key(function.name) == name) {
          if (found) fail("overloaded private package functions are unsupported: " + name);
          found = &function;
        }
      if (found) return {scope->package, found};
    }
    return {};
  }

  static std::string staticSignature(const Expr* expression) {
    if (!expression) return {};
    std::string result = std::to_string(static_cast<int>(expression->kind)) + ":" + key(*expression) + "(";
    result += staticSignature(expression->left.get()) + "," + staticSignature(expression->right.get()) + "," +
        staticSignature(expression->condition.get());
    for (const auto& element : expression->elements) result += "," + staticSignature(element.get());
    return result + ")";
  }

  static bool sameStaticType(const vhdl::TypeMark& a, const vhdl::TypeMark& b) {
    if (key(a.name) != key(b.name) || bool(a.constraint) != bool(b.constraint)) return false;
    if (!a.constraint) return true;
    return a.constraint->ascending == b.constraint->ascending &&
        staticSignature(a.constraint->leftExpression.get()) == staticSignature(b.constraint->leftExpression.get()) &&
        staticSignature(a.constraint->rightExpression.get()) == staticSignature(b.constraint->rightExpression.get()) &&
        staticSignature(a.constraint->attribute.get()) == staticSignature(b.constraint->attribute.get());
  }

  const vhdl::FunctionDeclaration& functionBody(const FunctionBinding& binding) const {
    const auto& declaration = *binding.second;
    if (declaration.body) return declaration;
    if (!binding.first) fail("missing architecture function body");
    const auto* package = packageBody(*binding.first);
    const vhdl::FunctionDeclaration* found = nullptr;
    if (package) for (const auto& candidate : package->functions) {
      if (key(candidate.name) != key(declaration.name)) continue;
      if (found) fail("overloaded or duplicate function bodies are unsupported: " + key(declaration.name));
      found = &candidate;
    }
    if (!found) fail("missing package function body: " + key(declaration.name));
    bool match = found->pure == declaration.pure && found->procedure == declaration.procedure &&
        sameStaticType(found->returnType, declaration.returnType);
    std::vector<std::pair<std::string, const vhdl::TypeMark*>> declared, defined;
    for (const auto& parameter : declaration.parameters)
      for (const auto& name : parameter.names) declared.emplace_back(key(name), &parameter.type);
    for (const auto& parameter : found->parameters)
      for (const auto& name : parameter.names) defined.emplace_back(key(name), &parameter.type);
    std::vector<std::pair<vhdl::PortMode, vhdl::InterfaceClass>> declaredInterfaces, definedInterfaces;
    for (const auto& parameter : declaration.parameters) for (const auto& name : parameter.names)
      declaredInterfaces.emplace_back(parameter.mode, parameter.objectClass);
    for (const auto& parameter : found->parameters) for (const auto& name : parameter.names)
      definedInterfaces.emplace_back(parameter.mode, parameter.objectClass);
    match &= declaredInterfaces == definedInterfaces;
    match &= declared.size() == defined.size();
    if (match) for (size_t i = 0; i < declared.size(); ++i)
      match &= declared[i].first == defined[i].first && sameStaticType(*declared[i].second, *defined[i].second);
    if (!match) fail("package function declaration/body profile mismatch: " + key(declaration.name));
    return *found;
  }

  int64_t staticInteger(const Expr& expression, StaticScope* scope) {
    const auto value = scalar(expression, scope);
    if (value.boolean) fail("static integer expression has boolean type");
    return value.value;
  }

  void checkStaticType(const StaticScalar& value, const vhdl::TypeMark& original, StaticScope* scope) {
    const auto type = resolveStaticSubtype(original, scope);
    const auto name = key(type.name);
    if (name == "boolean") {
      if (!value.boolean || type.constraint) fail("static boolean type mismatch");
      return;
    }
    if (name != "integer" && name != "natural" && name != "positive")
      fail("static package functions currently require integer or boolean values: " + name);
    if (value.boolean) fail("static integer type mismatch");
    if (value.value < INT32_MIN || value.value > INT32_MAX ||
        (name == "natural" && value.value < 0) || (name == "positive" && value.value < 1))
      fail("static function value violates its subtype");
    if (type.constraint) {
      if (type.constraint->attribute) fail("scalar subtype cannot use an array range attribute");
      Range bounds{staticInteger(*type.constraint->leftExpression, scope),
          staticInteger(*type.constraint->rightExpression, scope), type.constraint->ascending};
      bounds.position(value.value);
    }
  }

  void validateStaticStatements(const std::vector<Statement>& statements, std::set<std::string> variables, size_t loopDepth = 0) {
    for (const auto& statement : statements) {
      DiagnosticScope location(statement.span);
      if (statement.kind == Statement::Kind::Assignment) {
        if (statement.assignment.kind != vhdl::AssignmentKind::Variable ||
            !statement.assignment.indices.empty() || !variables.contains(key(statement.assignment.target)))
          fail("function assignment requires a local scalar variable");
      }
      if ((statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) && !loopDepth)
        fail("exit/next requires an enclosing function loop");
      if (statement.kind == Statement::Kind::Case)
        fail("case in static function bodies is not yet supported");
      auto nestedVariables = variables;
      if (statement.kind == Statement::Kind::For) nestedVariables.erase(key(statement.iterator));
      validateStaticStatements(statement.statements, std::move(nestedVariables),
          loopDepth + (statement.kind == Statement::Kind::For || statement.kind == Statement::Kind::While));
      validateStaticStatements(statement.alternative, variables, loopDepth);
    }
  }

  struct StaticFlow {
    std::optional<StaticScalar> returned;
    bool exited = false;
    bool continued = false;
    explicit operator bool() const { return returned.has_value() || exited || continued; }
  };

  StaticFlow staticStatements(const std::vector<Statement>& statements, StaticScope& scope) {
    for (const auto& statement : statements) {
      DiagnosticScope location(statement.span);
      if (++steps_ > 100000) fail("static function evaluation limit exceeded");
      if (statement.kind == Statement::Kind::Null) continue;
      if (statement.kind == Statement::Kind::Return) return {scalar(*statement.returnValue, &scope)};
      if (statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) {
        const bool exiting = statement.kind == Statement::Kind::Exit;
        if (!statement.condition) return {std::nullopt, exiting, !exiting};
        const auto condition = scalar(*statement.condition, &scope);
        if (!condition.boolean) fail("exit/next condition must be boolean");
        if (condition.value) return {std::nullopt, exiting, !exiting};
        continue;
      }
      if (statement.kind == Statement::Kind::If) {
        const auto condition = scalar(*statement.condition, &scope);
        if (!condition.boolean) fail("function if condition must be boolean");
        auto result = staticStatements(condition.value ? statement.statements : statement.alternative, scope);
        if (result) return result;
      } else if (statement.kind == Statement::Kind::While) {
        for (;;) {
          if (++steps_ > 100000) fail("static function evaluation limit exceeded");
          const auto condition = scalar(*statement.condition, &scope);
          if (!condition.boolean) fail("while condition must be boolean");
          if (!condition.value) break;
          auto result = staticStatements(statement.statements, scope);
          if (result.returned) return result;
          if (result.exited) break;
        }
      } else if (statement.kind == Statement::Kind::For) {
        const auto bounds = staticRange(statement.range, &scope);
        const auto name = key(statement.iterator);
        if (std::any_of(scope.variableAliases.begin(), scope.variableAliases.end(),
            [&](const auto& alias) { return alias.second == name; }))
          fail("loop parameter shadows an object already denoted by an alias: " + name);
        const auto previous = scope.values.find(name);
        const std::optional<StaticScalar> saved = previous == scope.values.end() ? std::nullopt :
            std::optional<StaticScalar>(previous->second);
        const auto variable = scope.variables.extract(name);
        const auto restore = [&] {
          if (saved) scope.values[name] = *saved;
          else scope.values.erase(name);
          if (!variable.empty()) scope.variables.emplace(name, variable.mapped());
        };
        for (size_t i = 0; i < bounds.size(); ++i) {
          if (++steps_ > 100000) fail("static function evaluation limit exceeded");
          scope.values[name] = {bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i), false};
          auto result = staticStatements(statement.statements, scope);
          if (result.returned) { restore(); return result; }
          if (result.exited) break;
        }
        restore();
      } else if (statement.kind == Statement::Kind::Assignment) {
        const auto& assignment = statement.assignment;
        const auto name = scope.objectName(key(assignment.target));
        if (assignment.kind != vhdl::AssignmentKind::Variable || !assignment.indices.empty() ||
            !scope.variables.contains(name)) fail("function assignment requires a local scalar variable");
        const auto value = scalar(*assignment.value, &scope);
        checkStaticType(value, *scope.variables.at(name), &scope);
        scope.values[name] = value;
      } else fail("unsupported static function statement");
    }
    return {};
  }

  StaticScalar callStatic(const Expr& call, StaticScope* caller) {
    const auto& prefix = call.kind == Expr::Kind::Name ? call : *call.left;
    if (prefix.kind != Expr::Kind::Name) fail("function prefix must name a visible package function");
    if ((!caller && (integers_.contains(key(prefix)) || booleans_.contains(key(prefix)) || objects_.contains(key(prefix)))) ||
        (caller && (caller->values.contains(key(prefix)) || caller->arrays.contains(key(prefix))))) fail("function name is hidden by a local object");
    const auto binding = staticFunction(key(prefix), caller);
    if (!binding.second) fail("no visible static package function: " + key(prefix));
    const auto& declaration = *binding.second;
    if (libraryContext_.precedes(call.span.start.offset, declaration.span.start.offset))
      fail("function is used before its declaration: " + key(prefix));
    if (!declaration.pure) fail("impure package functions are unsupported");
    if (staticDepth_ >= 64) fail("static function recursion limit exceeded");
    ++staticDepth_;
    struct DepthGuard { size_t& depth; ~DepthGuard() { --depth; } } depth{staticDepth_};
    const auto& body = functionBody(binding);
    StaticScope local;
    local.package = binding.first;
    if (!binding.first) local.environment = &localFunctionEnvironments_.at(&declaration);
    std::vector<const vhdl::GenericDeclaration*> formals;
    std::vector<std::string> names;
    for (const auto& parameter : declaration.parameters) for (const auto& name : parameter.names) {
      if (std::find(names.begin(), names.end(), key(name)) != names.end()) fail("duplicate function parameter");
      names.push_back(key(name));
      formals.push_back(&parameter);
    }
    std::vector<const Expr*> arguments;
    if (call.kind == Expr::Kind::Indexed) arguments.push_back(call.right.get());
    else if (call.kind == Expr::Kind::Call)
      for (const auto& argument : call.elements) arguments.push_back(argument.get());
    std::vector<std::optional<StaticScalar>> values(names.size());
    std::vector<std::optional<IntegerTable>> arrays(names.size());
    bool named = false;
    size_t position = 0;
    for (const auto* argument : arguments) {
      size_t destination = position++;
      if (argument->kind == Expr::Kind::Association) {
        named = true;
        if (argument->left->kind != Expr::Kind::Name) fail("function formal must be a name");
        const auto found = std::find(names.begin(), names.end(), key(*argument->left));
        destination = found - names.begin();
        argument = argument->right.get();
      } else if (named) fail("positional function actual follows named association");
      if (destination >= names.size() || values[destination] || arrays[destination]) fail("invalid or duplicate function actual");
      if (staticArrayType(key(formals[destination]->type.name), local))
        arrays[destination] = staticArrayActual(*argument, formals[destination]->type, local, caller);
      else values[destination] = scalar(*argument, caller);
    }
    for (size_t i = 0; i < names.size(); ++i) {
      if (!values[i] && !arrays[i]) {
        if (!formals[i]->defaultValue) fail("missing function argument: " + names[i]);
        // Defaults are evaluated in the declaration scope, never in the caller.
        StaticScope declarationScope;
        declarationScope.package = binding.first;
        declarationScope.environment = local.environment;
        if (staticArrayType(key(formals[i]->type.name), local))
          arrays[i] = staticArrayActual(*formals[i]->defaultValue, formals[i]->type, declarationScope, &declarationScope);
        else values[i] = scalar(*formals[i]->defaultValue, &declarationScope);
      }
      if (arrays[i]) { local.arrays.emplace(names[i], *arrays[i]); continue; }
      checkStaticType(*values[i], formals[i]->type, &local);
      local.values.emplace(names[i], *values[i]);
    }
    const auto returnType = resolveStaticSubtype(declaration.returnType, &local);
    if (binding.first) {
      local.packageBody = packageBody(*binding.first);
      local.bodyStart = body.span.start.offset;
    }
    if (!body.recordTypes.empty() || !body.enumerationTypes.empty() || !body.files.empty())
      fail("record, enumeration and file declarations require RTL subprogram evaluation");
    std::set<std::string> declared(names.begin(), names.end());
    const auto declare = [&](const vhdl::Name& name) {
      if (!declared.insert(key(name)).second) fail("duplicate function local declaration: " + key(name));
    };
    DeclarationActions ordered;
    for (const auto& array : body.arrayTypes)
      ordered.emplace(array.span.start.offset, [&] {
        declare(array.name);
        local.arrayTypes.emplace(key(array.name), &array);
      });
    for (const auto& subtype : body.subtypes)
      ordered.emplace(subtype.span.start.offset, [&] {
        auto type = resolveStaticSubtype(subtype.type, &local);
        if (type.constraint) type.constraint = fixedRange(staticRange(*type.constraint, &local), type.constraint->span);
        declare(subtype.name);
        local.subtypes.emplace(key(subtype.name), SubtypeBinding{std::move(type), subtype.span.start.offset});
      });
    for (const auto& alias : body.aliases)
      ordered.emplace(alias.span.start.offset, [&] {
        DiagnosticScope location(alias.span);
        if (alias.target->kind != Expr::Kind::Name)
          fail("selected object aliases require RTL subprogram evaluation");
        const auto target = local.objectName(key(*alias.target));
        if (const auto* array = staticArray(target, &local)) {
          const auto value = alias.type ? staticArrayActual(*alias.target, *alias.type, local, &local) : *array;
          declare(alias.name);
          local.arrays.emplace(key(alias.name), value);
          return;
        }
        if (!local.values.contains(target) &&
            !(local.environment && local.environment->values.contains(target)))
          fail("static alias requires a visible scalar or integer array object");
        const auto value = scalar(*alias.target, &local);
        if (alias.type) checkStaticType(value, *alias.type, &local);
        declare(alias.name);
        if (local.variables.contains(target)) {
          const auto* type = local.variables.at(target);
          if (alias.type && !sameStaticType(*type, *alias.type))
            fail("static variable alias must preserve its subtype");
          local.variableAliases.emplace(key(alias.name), target);
        } else local.values.emplace(key(alias.name), value);
      });
    const auto addScalar = [&](const vhdl::ObjectDeclaration& object, const Expr* initializer, bool variable) {
      StaticScalar value;
      const auto type = resolveStaticSubtype(object.type, &local);
      const auto name = key(type.name);
      if (type.constraint && type.constraint->attribute)
        fail("array range attributes require vector function evaluation");
      if (initializer) value = scalar(*initializer, &local);
      else {
        value.boolean = name == "boolean";
        value.value = type.constraint ? staticInteger(*type.constraint->leftExpression, &local) :
            name == "integer" ? INT32_MIN : name == "positive" ? 1 : 0;
      }
      checkStaticType(value, object.type, &local);
      for (const auto& name : object.names) {
        declare(name);
        local.values.emplace(key(name), value);
        if (variable) local.variables.emplace(key(name), &object.type);
      }
    };
    for (const auto& variable : body.variables)
      ordered.emplace(variable.span.start.offset, [&] { addScalar(variable, variable.initializer.get(), true); });
    for (const auto& constant : body.constants)
      ordered.emplace(constant.object.span.start.offset, [&] {
        const auto type = resolveStaticSubtype(constant.object.type, &local);
        const auto* array = staticArrayType(key(type.name), local);
        if (!array) {
          addScalar(constant.object, constant.value.get(), false);
          return;
        }
        const auto bounds = constantBounds(*array, type, *constant.value, &local);
        if (!bounds.size() || bounds.size() > maximumHardwareBits) fail("invalid static integer table size");
        IntegerTable table{bounds, {}, array};
        for (const auto* item : arrayAggregateElements(*constant.value, bounds, &local)) {
          const auto value = scalar(*item, &local);
          checkStaticType(value, array->elementType, &local);
          if (value.boolean) fail("static integer table cannot contain boolean values");
          table.values.push_back(value.value);
        }
        for (const auto& name : constant.object.names) {
          declare(name);
          local.arrays.emplace(key(name), table);
        }
      });
    for (const auto& [offset, add] : ordered) add();
    std::set<std::string> variables;
    for (const auto& [name, type] : local.variables) variables.insert(name);
    for (const auto& [name, target] : local.variableAliases) variables.insert(name);
    validateStaticStatements(body.statements, std::move(variables));
    const auto result = staticStatements(body.statements, local);
    if (!result.returned) fail("function completed without returning a value: " + key(prefix));
    // The return subtype is bound in the profile, before local declarations.
    local.subtypes.clear();
    checkStaticType(*result.returned, returnType, &local);
    return *result.returned;
  }

  bool scalarFunctionType(const vhdl::TypeMark& type) const {
    const auto found = subtypes_.find(key(type.name));
    const auto name = found == subtypes_.end() ? key(type.name) : key(found->second.type.name);
    return name == "integer" || name == "natural" || name == "positive" || name == "boolean";
  }

  bool scalarFunction(const vhdl::FunctionDeclaration& function) const {
    return function.pure && function.files.empty() && !function.procedure && scalarFunctionType(function.returnType) &&
        std::all_of(function.parameters.begin(), function.parameters.end(), [this](const auto& parameter) {
          return scalarFunctionType(parameter.type);
        });
  }

  const vhdl::ArrayTypeDeclaration* unconstrainedArray(const vhdl::TypeMark& type) const {
    if (type.constraint) return nullptr;
    const auto name = key(type.name);
    if (!arrays_.contains(name)) return nullptr;
    const auto* array = arrayDeclarations_.at(name);
    return array->indexSubtype ? array : nullptr;
  }

  Shape functionShape(const vhdl::TypeMark& original, const Shape* actual = nullptr, bool dynamicResult = false) {
    const auto type = resolveSubtype(original);
    const auto name = key(type.name);
    if (name == "boolean") return {{"boolean"}, {}};
    if (name == "integer" || name == "natural" || name == "positive") return shape(original);
    if (actual && unconstrainedArray(type)) {
      auto result = shape(original, true);
      if (actual->ranges.empty()) fail("unconstrained function array requires an array actual");
      if (actual->dynamicBounds && !dynamicResult) fail("runtime-dependent unconstrained function argument bounds are unsupported");
      const auto& bounds = actual->ranges.front();
      auto& formalBounds = result.ranges.front();
      formalBounds = {bounds.left, bounds.right, bounds.ascending, formalBounds.indexEnumeration};
      if (!compatible(result, *actual)) fail("function argument type mismatch");
      result.dynamicBounds = actual->dynamicBounds;
      return result;
    }
    if (records_.contains(name) || enumerations_.contains(name) || arrays_.contains(name)) return shape(original);
    const bool vector = logicVectorType(name);
    if (!vector && name != "bit" && name != "std_logic" && name != "std_ulogic")
      fail("runtime functions require binary scalar/vector or boolean values");
    if (vector && !type.constraint) {
      if (actual && actual->dynamicBounds && !dynamicResult) fail("runtime-dependent unconstrained function argument bounds are unsupported");
      if (!actual || actual->ranges.size() != 1 || actual->integerWidth || !actual->fields.empty())
        fail("unconstrained function vector requires a vector actual");
      auto result = *actual;
      // Resolve the nominal vector type and visibility using a bounded type.
      vhdl::TypeMark bounded{original.name, vhdl::DiscreteRange{0, 0, true}};
      const auto target = shape(bounded);
      if (result.types != target.types || !result.declarations.empty()) fail("function argument type mismatch");
      return result;
    }
    return shape(original);
  }

  Value mergeRuntimeResults(SNLBitNet* condition, const Value& yes, const Value& no) {
    if (!compatible(yes.shape, no.shape)) fail("function return branch type mismatch");
    if (const auto selected = constantValue(condition)) return *selected ? yes : no;
    auto shape = yes.shape;
    shape.dynamicBounds |= no.shape.dynamicBounds;
    // Both branches have the same size, so the mux can preserve array positions.
    // A consumer that needs index values must first apply a constrained subtype.
    for (size_t i = 0; i < yes.shape.ranges.size(); ++i) {
      const auto& a = yes.shape.ranges[i];
      const auto& b = no.shape.ranges[i];
      if (a.left != b.left || a.right != b.right || a.ascending != b.ascending)
        shape.dynamicBounds = true;
    }
    return {shape, mux(condition, yes.bits, no.bits)};
  }

  void validateLoopControl(std::span<const Statement> body, size_t depth = 0) {
    for (const auto& statement : body) {
      DiagnosticScope location(statement.span);
      if ((statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) && !depth)
        fail("exit/next requires an enclosing loop");
      const auto nested = depth + (statement.kind == Statement::Kind::For || statement.kind == Statement::Kind::While);
      validateLoopControl(statement.statements, nested);
      validateLoopControl(statement.alternative, depth);
      for (const auto& branch : statement.caseBodies) validateLoopControl(branch, depth);
    }
  }

  void loopTransfer(const Statement& statement, State& state) {
    if (state.loops.empty()) fail("exit/next requires an enclosing loop");
    auto* taken = statement.condition ? conditionValue(expression(*statement.condition, state)).bits.front() : constant(true);
    auto* remaining = gate("not", taken);
    auto& loop = state.loops.back();
    loop.iteration = gate("and", loop.iteration, remaining);
    if (statement.kind == Statement::Kind::Exit) loop.active = gate("and", loop.active, remaining);
  }

  using RuntimeContinuation = std::function<std::optional<Value>(State&)>;

  std::optional<Value> runtimeStatements(std::span<const Statement> statements, State& state,
      const RuntimeContinuation& continuation = {}) {
    struct ControlDepthGuard { size_t& depth; ~ControlDepthGuard() { --depth; } } depth{*runtimeControlDepth_};
    if (++*runtimeControlDepth_ > 256) fail("runtime control-flow nesting limit exceeded");
    for (size_t position = 0; position < statements.size(); ++position) {
      const auto& statement = statements[position];
      DiagnosticScope location(statement.span);
      IntegerFacts integerFacts(*this, state);
      if (++*runtimeSteps_ > 100000) fail("runtime function elaboration limit exceeded");
      if (statement.kind == Statement::Kind::Null) continue;
      const RuntimeContinuation tail = [&](State& branch) {
        // A returning branch may elaborate later loop iterations. Restore the
        // current iterator bindings before elaborating its sibling branch.
        IntegerFacts bindings(*this, branch);
        auto result = runtimeStatements(statements.subspan(position+1), branch, continuation);
        return result || !continuation ? result : continuation(branch);
      };
      if (!state.loops.empty()) {
        auto* enabled = state.loops.back().iteration;
        const auto known = knownCondition(enabled, state);
        if (known && !*known) continue;
        if (!known) {
          auto yes = state, no = state;
          assume(yes, enabled, true); assume(no, enabled, false);
          auto result = runtimeStatements(statements.subspan(position, 1), yes, tail);
          if (result) {
            auto skipped = tail(no);
            if (!skipped) fail("runtime function has a path without a return");
            return mergeRuntimeResults(enabled, *result, *skipped);
          }
          merge(state, yes, no, enabled);
          continue;
        }
      }
      if (statement.kind == Statement::Kind::Return) {
        if (!statement.returnValue) fail("function return requires a value");
        if (runtimeReturnShape_ && runtimeReturnShape_->integerWidth && isStatic(*statement.returnValue))
          checkInteger(integer(*statement.returnValue), *runtimeReturnType_);
        return expression(*statement.returnValue, state, runtimeReturnShape_ ? &*runtimeReturnShape_ : nullptr);
      }
      if (statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) {
        loopTransfer(statement, state);
      } else if (statement.kind == Statement::Kind::Call) {
        callRuntime(*statement.procedureCall, state, &state);
      } else if (statement.kind == Statement::Kind::Assignment) {
        const auto& assignment = statement.assignment;
        if (assignment.kind == vhdl::AssignmentKind::Signal &&
            !state.scheduled.contains(selection(key(assignment.target)).name))
          fail("subprogram signal assignments require a writable signal parameter");
        assign(assignment, state);
      } else if (statement.kind == Statement::Kind::Case) {
        if (auto result = caseStatement(statement, state, true, tail)) return result;
      } else if (statement.kind == Statement::Kind::For) {
        const auto bounds = range(statement.range);
        const auto name = key(statement.iterator);
        if (integers_.contains(name) || booleans_.contains(name) || objects_.contains(name))
          fail("shadowed runtime function loop parameters are unsupported");
        state.loops.push_back({constant(true), constant(true)});
        const auto loopIndex = state.loops.size()-1;
        std::function<std::optional<Value>(size_t, State&)> iterations;
        iterations = [&](size_t first, State& current) -> std::optional<Value> {
          for (size_t i = first; i < bounds.size(); ++i) {
            current.loops[loopIndex].iteration = current.loops[loopIndex].active;
            integers_[name] = bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i);
            const RuntimeContinuation next = [&, i](State& branch) {
              IntegerFacts bindings(*this, branch);
              auto result = iterations(i+1, branch);
              integers_.erase(name);
              if (result) return result;
              branch.loops.pop_back();
              return tail(branch);
            };
            if (auto result = runtimeStatements(statement.statements, current, next)) return result;
          }
          integers_.erase(name);
          return std::nullopt;
        };
        auto result = iterations(0, state);
        integers_.erase(name);
        state.loops.pop_back();
        if (result) return result;
      } else if (statement.kind == Statement::Kind::If) {
        const auto condition = conditionValue(expression(*statement.condition, state));
        if (const auto selected = knownCondition(condition.bits.front(), state)) {
          if (auto result = runtimeStatements(*selected ? statement.statements : statement.alternative, state, tail)) return result;
          continue;
        }
        auto yes = state, no = state;
        assume(yes, condition.bits.front(), true); assume(no, condition.bits.front(), false);
        auto yesResult = runtimeStatements(statement.statements, yes, tail);
        auto noResult = runtimeStatements(statement.alternative, no, tail);
        if (bool(yesResult) != bool(noResult)) {
          if (!yesResult) yesResult = tail(yes);
          else noResult = tail(no);
          if (!yesResult || !noResult) fail("runtime function has a path without a return");
        }
        if (yesResult) return mergeRuntimeResults(condition.bits.front(), *yesResult, *noResult);
        merge(state, yes, no, condition.bits.front());
      } else fail("unsupported runtime function statement");
    }
    return std::nullopt;
  }

  bool initializerProcedure(const Expr& call, State& state) {
    const auto& prefix = call.kind == Expr::Kind::Name ? call : *call.left;
    if (prefix.kind != Expr::Kind::Name || functions_.contains(key(prefix))) return false;
    const auto name = key(prefix);
    if (name != "readline" && name != "read" && name != "hread") return false;
    if (!initializerContext_ || !textio_) fail("TextIO requires a static initializer and std.textio visibility");
    std::vector<const Expr*> arguments;
    if (call.kind == Expr::Kind::Indexed) arguments.push_back(call.right.get());
    else if (call.kind == Expr::Kind::Call) for (const auto& argument : call.elements) arguments.push_back(argument.get());
    if (arguments.size() != 2 || arguments[0]->kind != Expr::Kind::Name)
      fail("initializer TextIO currently requires two positional arguments");
    const auto source = key(*arguments[0]);
    if (name == "readline") {
      if (!files_.contains(source) || arguments[1]->kind != Expr::Kind::Name || !lines_.contains(key(*arguments[1])))
        fail("readline requires a text file and a local line variable");
      std::string line;
      if (!std::getline(*files_.at(source), line)) fail("readline reached EOF or failed reading the initialization file");
      if (!line.empty() && line.back() == '\r') line.pop_back();
      lines_.at(key(*arguments[1])) = std::move(line);
      return true;
    }
    if (!lines_.contains(source) || !lines_.at(source)) fail("read requires a non-null local line variable");
    const auto target = selection(*arguments[1]);
    const auto& object = objects_.at(target.name);
    if (!object.variable || target.shape.ranges.size() != 1 || !target.shape.fields.empty() || target.shape.integerWidth ||
        (target.shape.types.back() != "bit" && target.shape.types.back() != "std_logic"))
      fail("initializer read requires a local logic vector variable");
    if (target.shape.types.back() == "std_logic" && !stdLogic_)
      fail("logic-vector TextIO requires ieee.std_logic_1164 visibility");
    auto& line = *lines_.at(source);
    size_t cursor = 0;
    const auto whitespace = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (cursor < line.size() && whitespace(line[cursor])) ++cursor;
    const size_t width = target.shape.size();
    const size_t digits = name == "hread" ? (width + 3) / 4 : width;
    std::string data;
    bool underscore = false;
    for (size_t count = 0; count < digits;) {
      if (cursor >= line.size()) fail("initialization line is too short for " + name);
      const char c = line[cursor++];
      if (name == "hread" && c == '_') {
        if (!count || underscore) fail("invalid underscore in initialization data");
        underscore = true;
        continue;
      }
      underscore = false;
      if (name == "hread") {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
            c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit >= 0) for (int bit = 3; bit >= 0; --bit) data += ((digit >> bit) & 1) ? '1' : '0';
        else if ((c == 'X' || c == 'Z') && target.shape.types.back() == "std_logic") data.append(4, c);
        else fail("invalid hexadecimal initialization data");
      } else {
        if (c != '0' && c != '1' && !(target.shape.types.back() == "std_logic" && (c == 'X' || c == 'Z')))
          fail("invalid or unsupported binary initialization data");
        data += c;
      }
      ++count;
    }
    const auto padding = data.size() - width;
    if (std::find(data.begin(), data.begin() + padding, '1') != data.begin() + padding)
      fail("hexadecimal initialization value exceeds the target width");
    auto element = target.shape;
    element.ranges.clear();
    element.removeOuterType();
    auto& bits = state.variables.at(target.name);
    for (size_t i = 0; i < width; ++i) bits[target.offset + i] = logicLiteral(data[padding + i], element);
    line.erase(0, cursor);
    return true;
  }

  struct InitializerFlow {
    std::optional<Value> returned;
    bool exited = false;
    bool continued = false;
  };

  bool initializerCondition(const Expr& condition, const State& state) {
    IntegerFacts facts(*this, state);
    const auto value = conditionValue(expression(condition, state));
    const auto known = constantValue(value.bits.front());
    if (!known) fail("initializer control flow must be static");
    return *known;
  }

  InitializerFlow initializerStatements(const std::vector<Statement>& body, State& state) {
    struct DepthGuard { size_t& depth; ~DepthGuard() { --depth; } } depth{*runtimeControlDepth_};
    if (++*runtimeControlDepth_ > 256) fail("initializer control-flow nesting limit exceeded");
    for (const auto& statement : body) {
      DiagnosticScope location(statement.span);
      IntegerFacts integerFacts(*this, state);
      if (++*runtimeSteps_ > 1000000) fail("initializer evaluation limit exceeded");
      if (statement.kind == Statement::Kind::Null) continue;
      if (statement.kind == Statement::Kind::Return) {
        auto value = expression(*statement.returnValue, state, runtimeReturnShape_ ? &*runtimeReturnShape_ : nullptr);
        for (auto* bit : value.bits) if (!bit || !bit->isConstant()) fail("initializer function must return a static value");
        return {std::move(value)};
      }
      if (statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) {
        const bool exiting = statement.kind == Statement::Kind::Exit;
        if (!statement.condition || initializerCondition(*statement.condition, state)) return {std::nullopt, exiting, !exiting};
      } else if (statement.kind == Statement::Kind::Call) {
        if (!initializerProcedure(*statement.procedureCall, state)) callRuntime(*statement.procedureCall, state, &state);
      } else if (statement.kind == Statement::Kind::Assignment) {
        const auto& assignment = statement.assignment;
        const auto found = objects_.find(key(assignment.target));
        if (assignment.kind != vhdl::AssignmentKind::Variable || found == objects_.end() || !found->second.variable)
          fail("initializer functions may assign only local variables");
        assign(assignment, state);
      } else if (statement.kind == Statement::Kind::If) {
        const auto flow = initializerStatements(initializerCondition(*statement.condition, state) ?
            statement.statements : statement.alternative, state);
        if (flow.returned || flow.exited || flow.continued) return flow;
      } else if (statement.kind == Statement::Kind::Case) {
        const auto selector = expression(*statement.condition, state);
        const auto matches = selectionMatches(selector, statement.choices);
        for (size_t i = 0; i < matches.size(); ++i) {
          const auto known = statement.choices[i].empty() ? std::optional<bool>{true} : constantValue(matches[i]);
          if (!known) fail("initializer case selector must be static");
          if (*known) {
            const auto flow = initializerStatements(statement.caseBodies[i], state);
            if (flow.returned || flow.exited || flow.continued) return flow;
            break;
          }
        }
      } else if (statement.kind == Statement::Kind::For) {
        const auto bounds = range(statement.range);
        const auto name = key(statement.iterator);
        if (integers_.contains(name) || booleans_.contains(name) || objects_.contains(name))
          fail("shadowed runtime function loop parameters are unsupported");
        LocalBindings bindings(*this);
        bindings.declare(name);
        for (size_t i = 0; i < bounds.size(); ++i) {
          if (++*runtimeSteps_ > 1000000) fail("initializer loop limit exceeded");
          integers_[name] = bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i);
          const auto flow = initializerStatements(statement.statements, state);
          if (flow.returned) return flow;
          if (flow.exited) break;
        }
      } else if (statement.kind == Statement::Kind::While) {
        while (initializerCondition(*statement.condition, state)) {
          if (++*runtimeSteps_ > 1000000) fail("initializer loop limit exceeded");
          const auto flow = initializerStatements(statement.statements, state);
          if (flow.returned) return flow;
          if (flow.exited) break;
        }
      } else fail("unsupported initializer statement");
    }
    return {};
  }

  Value callRuntime(const Expr& call, const State& callerState, State* updatedState = nullptr,
      Sensitivity* implicitSensitivity = nullptr) {
    const auto& prefix = call.kind == Expr::Kind::Name ? call : *call.left;
    const auto binding = staticFunction(key(prefix), nullptr);
    if (!binding.second) fail("no visible function: " + key(prefix));
    const auto& declaration = *binding.second;
    if (declaration.procedure != (updatedState != nullptr)) fail("function/procedure call kind mismatch");
    if (!declaration.pure && !initializerContext_) fail("impure functions require a static initializer");
    if (libraryContext_.precedes(call.span.start.offset, declaration.span.start.offset))
      fail("function is used before its declaration: " + key(prefix));
    if (runtimeDepth_ >= 64) fail("runtime function recursion limit exceeded");
    if (++*runtimeSteps_ > 100000) fail("runtime function elaboration limit exceeded");
    const auto& body = functionBody(binding);
    RTLConstructor frame(design_, entity_, architecture_, syntax_, libraryContext_, {}, build_);
    frame.initializerContext_ = initializerContext_;
    frame.initializationFiles_ = initializationFiles_;
    frame.runtimeDepth_ = runtimeDepth_ + 1;
    frame.runtimeSteps_ = runtimeSteps_;
    frame.runtimeControlDepth_ = runtimeControlDepth_;
    frame.zero_ = zero_;
    frame.one_ = one_;
    frame.callerReadContext_ = this;
    DeclarationActions privateTypes;
    if (binding.first) {
      frame.work_ = libraryContext_.owner(binding.first->name.span.start.offset);
      frame.context(binding.first->context);
      for (const auto& function : binding.first->functions)
        if (!frame.functions_.emplace(key(function.name), FunctionBinding{binding.first, &function}).second)
          fail("ambiguous package function: " + key(function.name)); // LCOV_EXCL_LINE: context() rejects duplicate package functions before calls can reach this frame.
      const auto* package = packageBody(*binding.first);
      if (package) {
        frame.context(package->context);
        std::set<std::string> defined;
        for (const auto& function : package->functions) {
          if (!defined.insert(key(function.name)).second) fail("overloaded runtime package functions are unsupported");
          if (!frame.functions_.contains(key(function.name)))
            frame.functions_.emplace(key(function.name), FunctionBinding{binding.first, &function});
        }
      }
      frame.declarations(binding.first->arrayTypes, binding.first->constants, binding.first->recordTypes,
          {}, binding.first->enumerationTypes, {}, binding.first->subtypes);
      if (package &&
          std::any_of(package->functions.begin(), package->functions.end(),
              [&](const auto& function) { return &function == &body; })) {
        frame.orderSubprogramTypes(privateTypes, *package, [](const vhdl::Name&) {});
        privateTypes.erase(privateTypes.lower_bound(body.span.start.offset), privateTypes.end());
      }
    } else {
      const auto& environment = localFunctionEnvironments_.at(&declaration);
      frame.enumLiterals_ = environment.enumLiterals;
      frame.subtypes_ = environment.subtypes;
      frame.records_ = environment.records;
      frame.recordOffsets_ = environment.recordOffsets;
      frame.arrays_ = environment.arrayShapes;
      frame.arrayTypeOffsets_ = environment.arrayOffsets;
      frame.arrayTypeRanges_ = environment.arrayRanges;
      frame.arrayDeclarations_ = environment.arrayTypes;
      frame.enumerations_ = environment.enumerations;
      frame.functions_ = environment.functions;
      frame.localFunctionEnvironments_ = localFunctionEnvironments_;
      frame.objects_ = environment.constants;
      frame.integerTables_ = environment.arrays;
      for (const auto& [name, value] : environment.values) {
        if (value.boolean) frame.booleans_[name] = value.value;
        else frame.integers_[name] = value.value;
      }
      frame.strings_ = environment.strings;
      frame.textio_ = environment.textio;
      frame.selectedBuiltins_ = environment.selectedBuiltins;
      frame.stdLogic_ = environment.logic;
      frame.numeric_ = environment.numeric;
      frame.arith_ = environment.arith;
      frame.unsigned_ = environment.unsignedLogic;
      frame.signed_ = environment.signedLogic;
    }
    // A private helper's profile is declared in the body. Public profiles
    // and their defaults are resolved before body-private types are visible.
    if (declaration.body)
      for (const auto& [offset, add] : privateTypes) add();
    std::vector<std::pair<std::string, const vhdl::GenericDeclaration*>> formals;
    for (const auto& parameter : declaration.parameters) for (const auto& name : parameter.names) {
      if (std::any_of(formals.begin(), formals.end(), [&](const auto& formal) { return formal.first == key(name); }))
        fail("duplicate function parameter");
      formals.emplace_back(key(name), &parameter);
    }
    std::vector<const Expr*> definedDefaults;
    for (const auto& parameter : body.parameters) for (const auto& name : parameter.names)
      definedDefaults.push_back(parameter.defaultValue.get());
    for (size_t i = 0; i < formals.size(); ++i)
      if (staticSignature(formals[i].second->defaultValue.get()) != staticSignature(definedDefaults[i]))
        fail("runtime function declaration/body default mismatch");
    std::vector<const Expr*> actuals(formals.size(), nullptr), arguments;
    if (call.kind == Expr::Kind::Indexed) arguments.push_back(call.right.get());
    else if (call.kind == Expr::Kind::Call) for (const auto& argument : call.elements) arguments.push_back(argument.get());
    bool named = false;
    size_t position = 0;
    for (const auto* argument : arguments) {
      size_t destination = position++;
      if (argument->kind == Expr::Kind::Association) {
        named = true;
        if (argument->left->kind != Expr::Kind::Name) fail("function formal must be a name");
        destination = 0;
        while (destination < formals.size() && formals[destination].first != key(*argument->left)) ++destination;
        argument = argument->right.get();
      } else if (named) fail("positional function actual follows named association");
      if (destination >= formals.size() || actuals[destination]) fail("invalid or duplicate function actual");
      actuals[destination] = argument;
    }
    // Evaluate every actual in the caller before introducing formal names.
    std::vector<std::optional<Value>> values(formals.size());
    std::vector<std::optional<StaticScalar>> scalars(formals.size());
    std::vector<std::optional<std::string>> texts(formals.size());
    const State empty;
    std::map<size_t, Selection> outputs;
    for (size_t i = 0; i < formals.size(); ++i) {
      const auto& formal = *formals[i].second;
      const auto* argument = actuals[i] ? actuals[i] : formal.defaultValue.get();
      if (!argument) fail("missing function argument: " + formals[i].first);
      auto& evaluator = actuals[i] ? *this : frame;
      const auto& argumentState = actuals[i] ? callerState : empty;
      if (formal.objectClass == vhdl::InterfaceClass::Signal) {
        DiagnosticScope location(argument->span);
        if (initializerContext_) fail("signal parameters require a process or concurrent procedure call");
        const auto selected = selection(*argument);
        const auto& object = objects_.at(selected.name);
        if (object.variable || object.constant) fail("signal parameter requires a signal actual");
        if (memories_.contains(selected.name)) fail("inferred memories cannot be signal actuals");
        const auto first = object.value.bits.begin() + selected.offset;
        Bits bits(first, first + selected.shape.size());
        if (std::any_of(bits.begin(), bits.end(), [&](auto* bit) { return memoryStorageBits_.contains(bit); }))
          fail("inferred memories cannot be signal actuals");
        const auto type = frame.functionShape(formal.type, &selected.shape);
        const bool scalarInteger = type.integerWidth && type.ranges.empty() && selected.shape.ranges.empty();
        if (!compatible(type, selected.shape) ||
            (!scalarInteger && (type.size() != selected.shape.size() ||
                (type.integerWidth && type.signedInteger != selected.shape.signedInteger))))
          fail("signal parameter type or length mismatch");
        if (formal.mode != vhdl::PortMode::Out && implicitSensitivity)
          implicitSensitivity->bits.insert(bits.begin(), bits.end());
        if (formal.mode != vhdl::PortMode::In) {
          if (!updatedState || !updatedState->scheduled.contains(selected.name))
            fail("procedure output requires a writable signal actual");
          outputs.emplace(i, selected);
        }
        // A scalar integer signal formal denotes the actual signal. Keep its
        // encoding for current reads and pending writes, even through nested calls.
        values[i] = Value{scalarInteger ? selected.shape : type, std::move(bits)};
      } else if (key(frame.resolveSubtype(formal.type).name) == "string") {
        if (!initializerContext_ || formal.mode != vhdl::PortMode::In || formal.type.constraint)
          fail("string function arguments require a static initializer and unconstrained mode in");
        texts[i] = evaluator.stringValue(*argument);
      } else if (formal.mode != vhdl::PortMode::In) {
        DiagnosticScope location(argument->span);
        if (!updatedState || !actuals[i]) fail("procedure output requires a variable actual");
        const auto selected = selection(*argument);
        if (!objects_.at(selected.name).variable) fail("procedure output requires a variable actual");
        outputs.emplace(i, selected);
        const auto type = frame.functionShape(formal.type, &selected.shape);
        const bool scalarInteger = type.integerWidth && type.ranges.empty() && selected.shape.ranges.empty();
        if (!compatible(type, selected.shape) || (!scalarInteger && type.size() != selected.shape.size()))
          fail("procedure argument type or length mismatch");
        if (formal.mode == vhdl::PortMode::Out) {
          values[i] = Value{type, Bits(type.size(), nullptr)};
          continue;
        }
        const auto& source = callerState.variables.at(selected.name);
        Bits bits(source.begin() + selected.offset, source.begin() + selected.offset + selected.shape.size());
        if (scalarInteger)
          bits = convertIntegerParameter({selected.shape, std::move(bits)}, type,
              "integer copy-in violates the variable parameter subtype");
        values[i] = Value{type, std::move(bits)};
      } else if (frame.scalarFunctionType(formal.type) && evaluator.isStatic(*argument))
        scalars[i] = evaluator.scalar(*argument);
      else {
        const auto formalType = frame.resolveSubtype(formal.type);
        const auto name = key(formalType.name);
        const bool vector = logicVectorType(name);
        std::optional<Shape> type;
        if (const auto* array = frame.unconstrainedArray(formalType)) {
          if (argument->kind == Expr::Kind::Aggregate || argument->kind == Expr::Kind::Others) {
            type = frame.shape(formal.type, true);
            auto& bounds = type->ranges.front();
            bounds = frame.positionalArrayBounds(*argument, arrayIndexDomain(*array, bounds.indexEnumeration));
          }
        } else if (formalType.constraint || !vector) type = frame.functionShape(formal.type);
        values[i] = evaluator.expression(*argument, argumentState, type ? &*type : nullptr);
      }
    }
    std::map<std::string, std::map<size_t, size_t>> outputRanges;
    for (const auto& [position, output] : outputs) {
      auto& ranges = outputRanges[output.name];
      const auto end = output.offset + output.shape.size();
      const auto next = ranges.lower_bound(output.offset);
      if ((next != ranges.end() && next->first < end) ||
          (next != ranges.begin() && std::prev(next)->second > output.offset))
        fail("aliased procedure outputs are unsupported");
      ranges.emplace_hint(next, output.offset, end);
    }
    if (implicitSensitivity) {
      implicitSensitivity->bits.insert(processReads_->begin(), processReads_->end());
      frame.sensitivity_ = implicitSensitivity;
      frame.combinational_ = true;
    }
    const auto returnType = frame.resolveSubtype(declaration.returnType);
    frame.runtimeReturnType_ = returnType;
    const auto resultName = key(returnType.name);
    const bool vectorResult = logicVectorType(resultName);
    if (!declaration.procedure && (!vectorResult || returnType.constraint))
      frame.runtimeReturnShape_ = frame.functionShape(declaration.returnType);
    if (!declaration.body)
      for (const auto& [offset, add] : privateTypes) add();
    State state;
    state.assumptions = callerState.assumptions;
    for (size_t i = 0; i < formals.size(); ++i) {
      const auto& [name, formal] = formals[i];
      frame.functions_.erase(name);
      frame.enumLiterals_.erase(name);
      frame.integerTables_.erase(name);
      if (!actuals[i] && !formal->defaultValue) fail("missing function argument: " + name);
      if (texts[i]) {
        frame.objects_.erase(name);
        frame.integers_.erase(name);
        frame.booleans_.erase(name);
        frame.strings_[name] = *texts[i];
      } else if (formal->mode == vhdl::PortMode::In && scalars[i]) {
        const auto value = *scalars[i];
        frame.checkStaticType(value, formal->type, nullptr);
        frame.objects_.erase(name);
        frame.integers_.erase(name);
        frame.booleans_.erase(name);
        if (value.boolean) frame.booleans_[name] = value.value;
        else frame.integers_[name] = value.value;
      } else {
        auto value = *values[i];
        const auto type = frame.functionShape(formal->type, &value.shape);
        if (!compatible(type, value.shape)) fail("function argument type or length mismatch");
        if (formal->objectClass != vhdl::InterfaceClass::Signal) value.shape = type;
        frame.integers_.erase(name);
        frame.booleans_.erase(name);
        if (formal->objectClass == vhdl::InterfaceClass::Signal) {
          // Reads use the actual's current nets. Seed the separate schedule
          // from the caller so unwritten paths retain its pending values.
          if (const auto output = outputs.find(i); output != outputs.end()) {
            const auto& [actual, shape, offset] = output->second;
            const auto& pending = callerState.scheduled.at(actual);
            const auto& written = callerState.written.at(actual);
            if (type.integerWidth && type.ranges.empty() &&
                (type.integerLeft != shape.integerLeft || type.integerRight != shape.integerRight))
              frame.integerParameterTargets_.emplace(name, Range{
                  std::max(type.integerLeft, shape.integerLeft),
                  std::min(type.integerRight, shape.integerRight), true});
            state.scheduled[name] = Bits(pending.begin() + offset, pending.begin() + offset + shape.size());
            state.written[name] = std::vector<bool>(written.begin() + offset, written.begin() + offset + shape.size());
          }
          frame.objects_.insert_or_assign(name, Object{std::move(value), formal->mode == vhdl::PortMode::In});
        } else if (formal->mode != vhdl::PortMode::In) {
          if (type.integerWidth && type.ranges.empty() &&
              (type.integerLeft != INT32_MIN || type.integerRight != INT32_MAX))
            frame.integerParameterTargets_.emplace(name, Range{type.integerLeft, type.integerRight, true});
          state.variables[name] = value.bits;
          frame.objects_.insert_or_assign(name, Object{std::move(value), false, false, true});
        } else frame.objects_.insert_or_assign(name, Object{std::move(value), true});
      }
    }
    LocalBindings localBindings(frame);
    const auto declareLocal = [&](const vhdl::Name& name) {
      const auto id = key(name);
      if (std::any_of(formals.begin(), formals.end(), [&](const auto& formal) { return formal.first == id; }))
        fail("shadowed runtime function locals are unsupported");
      if (std::any_of(frame.aliases_.begin(), frame.aliases_.end(), [&](const auto& alias) { return alias.second.name == id; }))
        fail("local declaration shadows an object already denoted by an alias: " + id);
      localBindings.declare(id);
    };
    DeclarationActions locals;
    frame.orderSubprogramTypes(locals, body, declareLocal);
    for (const auto& alias : body.aliases)
      locals.emplace(alias.span.start.offset, [&frame, &alias, &declareLocal] {
        DiagnosticScope location(alias.span);
        const auto name = key(alias.name);
        if (alias.target->kind == Expr::Kind::Name) {
          const auto target = key(*alias.target);
          if (frame.integers_.contains(target) || frame.booleans_.contains(target)) {
            const auto value = frame.scalar(*alias.target);
            if (alias.type) frame.checkStaticType(value, *alias.type, nullptr);
            declareLocal(alias.name);
            if (value.boolean) frame.booleans_.emplace(name, value.value);
            else frame.integers_.emplace(name, value.value);
            return;
          }
        }
        auto selected = frame.selection(*alias.target);
        auto object = frame.objects_.at(selected.name);
        if (alias.type) {
          const auto type = frame.shape(*alias.type);
          if (!compatible(type, selected.shape) ||
              (type.integerWidth && (type.integerWidth != selected.shape.integerWidth ||
                                     type.signedInteger != selected.shape.signedInteger)))
            fail("alias subtype does not match its object");
          selected.shape = type;
        }
        if (selected.name == name) fail("alias shadows the object it denotes: " + name);
        declareLocal(alias.name);
        object.value = {selected.shape, {}};
        frame.objects_.emplace(name, std::move(object));
        frame.aliases_.emplace(name, std::move(selected));
      });
    for (const auto& file : body.files)
      locals.emplace(file.span.start.offset, [&] {
        DiagnosticScope location(file.span);
        if (!initializerContext_ || !frame.textio_ || key(file.type) != "text" || key(file.mode) != "read_mode" || !file.path)
          fail("only read-only text files in static initializers are supported");
        if (declaration.pure) fail("file operations require an impure function");
        const auto path = frame.stringValue(*file.path);
        for (const auto& name : file.names) {
          declareLocal(name);
          auto stream = std::make_shared<std::ifstream>(path, std::ios::binary);
          if (!stream->is_open()) fail("cannot open initialization file: " + path);
          std::string content((std::istreambuf_iterator<char>(*stream)), std::istreambuf_iterator<char>());
          if (stream->bad()) fail("cannot read initialization file: " + path);
          auto [dependency, inserted] = initializationFiles_->emplace(path, content);
          if (!inserted && dependency->second != content) fail("initialization file changed during elaboration: " + path);
          stream->clear();
          stream->seekg(0);
          frame.files_.emplace(key(name), std::move(stream));
        }
      });
    for (const auto& constant : body.constants)
      locals.emplace(constant.object.span.start.offset, [&] {
        const auto& object = constant.object;
        DiagnosticScope location(object.span);
        for (const auto& name : object.names) declareLocal(name);
        const auto type = frame.resolveSubtype(object.type);
        const auto name = key(type.name);
        const bool unboundedVector = !type.constraint && logicVectorType(name);
        const bool runtimeScalar = frame.scalarFunctionType(object.type) && !frame.isStatic(*constant.value);
        if (declaration.procedure && !initializerContext_ && (unboundedVector || runtimeScalar)) {
          const auto target = unboundedVector ? std::nullopt : std::optional<Shape>{frame.functionShape(object.type)};
          auto value = frame.expression(*constant.value, state, target ? &*target : nullptr);
          if (unboundedVector) value.shape = frame.functionShape(object.type, &value.shape);
          for (const auto& id : object.names)
            frame.objects_.emplace(key(id), Object{value, false, false, false, true});
        } else frame.addConstant(constant);
      });
    for (const auto& object : body.variables)
      locals.emplace(object.span.start.offset, [&] {
        if (key(object.type.name) == "line") {
          if (!initializerContext_ || !frame.textio_ || object.initializer)
            fail("line variables require a static TextIO initializer");
          for (const auto& name : object.names) { declareLocal(name); frame.lines_.emplace(key(name), std::nullopt); }
          return;
        }
        const auto type = frame.functionShape(object.type);
        const auto initial = object.initializer ? frame.expression(*object.initializer, state, &type).bits :
            Bits(type.size(), nullptr);
        for (const auto& name : object.names) {
          declareLocal(name);
          frame.objects_.emplace(key(name), Object{{type, {}}, false, false, true});
          state.variables[key(name)] = initial;
        }
      });
    for (const auto& [offset, add] : locals) add();
    frame.validateLoopControl(body.statements);
    const auto result = initializerContext_ ? frame.initializerStatements(body.statements, state).returned :
        frame.runtimeStatements(body.statements, state);
    if (declaration.procedure) {
      if (result) fail("procedure cannot return a value");
      for (const auto& [position, output] : outputs) {
        const auto& [name, formal] = formals[position];
        if (formal->objectClass == vhdl::InterfaceClass::Signal) {
          const auto& bits = state.scheduled.at(name);
          const auto& written = state.written.at(name);
          auto& actual = updatedState->scheduled.at(output.name);
          auto& actualWritten = updatedState->written.at(output.name);
          std::copy(bits.begin(), bits.end(), actual.begin() + output.offset);
          std::copy(written.begin(), written.end(), actualWritten.begin() + output.offset);
          continue;
        }
        auto bits = std::move(state.variables.at(name));
        if (std::any_of(bits.begin(), bits.end(), [](auto* bit) { return !bit; }))
          fail("procedure output is not definitely assigned");
        // Variables use the formal subtype in the body. The actual's subtype
        // applies only to the value copied back when the procedure returns.
        const auto& type = frame.objects_.at(name).value.shape;
        if (type.integerWidth && type.ranges.empty()) {
          DiagnosticScope location(actuals[position]->span);
          bits = convertIntegerParameter({type, std::move(bits)}, output.shape,
              "integer copy-back violates the variable actual subtype");
        }
        auto& actual = updatedState->variables.at(output.name);
        std::copy(bits.begin(), bits.end(), actual.begin() + output.offset);
        if (updatedState->variableChoices.contains(output.name))
          for (size_t i = 0; i < bits.size(); ++i)
            updatedState->variableChoices.at(output.name)[output.offset+i].reset();
      }
      return {};
    }
    if (!result) fail("function completed without returning a value: " + key(prefix));
    const auto type = frame.runtimeReturnShape_ ? *frame.runtimeReturnShape_ :
        frame.functionShape(returnType, &result->shape, true);
    if (!compatible(type, result->shape)) fail("function return type or length mismatch");
    return {type, result->bits};
  }

  bool staticBooleanType(const Expr& expression, StaticScope* scope) {
    if (const auto selected = booleanSelection(expression, scope)) {
      for (size_t i = 0; i < selected->indices.size(); ++i) {
        const auto enumeration = selected->object->value.shape.ranges[i].indexEnumeration;
        const auto actualEnumeration = enumIndexType(*selected->indices[i], enumeration);
        if (enumeration) {
          if (actualEnumeration != enumeration) fail("array index enumeration type mismatch");
        } else if (actualEnumeration || staticBooleanType(*selected->indices[i], scope))
          fail("array index must have integer type");
      }
      return true;
    }
    const auto scalarType = [](const std::string& name) {
      if (name == "boolean") return true;
      if (name == "integer" || name == "natural" || name == "positive") return false;
      fail("unsupported static scalar type: " + name);
    };
    if (expression.kind == Expr::Kind::IntegerLiteral) return false;
    if (!scope) {
      if (const auto value = stringAttribute(expression)) return value->boolean;
      if (expression.kind == Expr::Kind::Binary && staticString(*expression.left) && staticString(*expression.right))
        return expression.text == "=" || expression.text == "/=" || expression.text == "<" ||
            expression.text == "<=" || expression.text == ">" || expression.text == ">=";
    }
    if (arrayAttribute(expression)) return attributeScalar(expression, scope).boolean;
    if (expression.kind == Expr::Kind::Name) {
      const auto name = scope ? scope->objectName(key(expression)) : key(expression);
      if (scope) {
        if (const auto found = scope->values.find(name); found != scope->values.end()) return found->second.boolean;
        if (scope->arrays.contains(name)) fail("static scalar expression requires an array element");
        if (scope->environment) {
          const auto found = scope->environment->values.find(name);
          if (found != scope->environment->values.end()) return found->second.boolean;
        }
        if (scope->package) for (const auto& constant : scope->package->constants)
          for (const auto& id : constant.object.names)
            if (key(id) == name) return scalarType(key(resolveSubtype(constant.object.type).name));
      } else {
        if (integers_.contains(name)) return false;
        if (booleans_.contains(name)) return true;
        if (strings_.contains(name)) fail("static scalar expression requires an integer or boolean value");
        if (const auto found = objects_.find(name); found != objects_.end() &&
            found->second.value.shape.enumeration) return false;
      }
      if (const auto function = staticFunction(name, scope); function.second)
        return scalarType(key(resolveSubtype(function.second->returnType).name));
      if (!scope && objects_.contains(name))
        return objects_.at(name).value.shape.types == std::vector<std::string>{"boolean"};
      if (name == "true" || name == "false") return true;
    } else if ((expression.kind == Expr::Kind::Call || expression.kind == Expr::Kind::Indexed) &&
               expression.left->kind == Expr::Kind::Name) {
      if (expression.kind == Expr::Kind::Indexed && key(*expression.left) == "boolean") {
        if (!staticBooleanType(*expression.right, scope)) fail("boolean conversion requires a boolean operand");
        return true;
      }
      if (expression.kind == Expr::Kind::Indexed) {
        if (const auto* table = staticArray(key(*expression.left), scope)) {
          if (table->bounds.indexEnumeration) {
            if (scope) fail("enumeration-indexed arrays in static functions are unsupported");
            if (enumIndexType(*expression.right, table->bounds.indexEnumeration) != table->bounds.indexEnumeration)
              fail("array index enumeration type mismatch");
          } else if (staticBooleanType(*expression.right, scope)) fail("array index must have integer type");
          return false;
        }
      }
      if (const auto function = staticFunction(key(*expression.left), scope); function.second)
        return scalarType(key(resolveSubtype(function.second->returnType).name));
      if (const auto* argument = convIntegerArgument(expression, scope)) {
        if (staticBooleanType(*argument, scope)) fail("unsupported conv_integer argument");
        return false;
      }
    } else if (expression.kind == Expr::Kind::Unary) {
      const bool operand = staticBooleanType(*expression.left, scope);
      if (expression.text == "not" && operand) return true;
      if ((expression.text == "+" || expression.text == "-" || expression.text == "abs") && !operand) return false;
      fail("static unary operand type mismatch");
    } else if (expression.kind == Expr::Kind::Binary) {
      const bool left = staticBooleanType(*expression.left, scope);
      const bool right = staticBooleanType(*expression.right, scope);
      if (left != right) fail("static operand type mismatch");
      const auto& op = expression.text;
      if (op == "=" || op == "/=" || op == "<" || op == "<=" || op == ">" || op == ">=") return true;
      if (op == "and" || op == "or" || op == "nand" || op == "nor" || op == "xor" || op == "xnor") {
        if (!left) fail("static logical operands must be boolean");
        return true;
      }
      if (!left && (op == "+" || op == "-" || op == "*" || op == "/" || op == "mod" || op == "rem" || op == "**"))
        return false;
    }
    fail("unsupported static scalar expression type");
  }

  StaticScalar scalar(const Expr& expression, StaticScope* scope = nullptr) {
    DiagnosticScope location(expression.span);
    if (++steps_ > 100000) fail("static expression evaluation limit exceeded");
    if (const auto selected = booleanSelection(expression, scope)) {
      size_t offset = 0, stride = selected->object->value.shape.size();
      for (size_t i = 0; i < selected->indices.size(); ++i) {
        const auto& bounds = selected->object->value.shape.ranges[i];
        if (!bounds.size()) fail("cannot index a null array");
        stride /= bounds.size();
        if (scope && bounds.indexEnumeration) fail("enumeration-indexed arrays in static functions are unsupported");
        const auto index = scope ? staticInteger(*selected->indices[i], scope) : arrayIndex(*selected->indices[i], bounds);
        offset += bounds.position(index) * stride;
      }
      const auto value = constantValue(selected->object->value.bits.at(offset));
      if (!value) fail("boolean constant element must be binary");
      return {*value, true};
    }
    if (!scope) {
      if (const auto value = stringAttribute(expression)) return *value;
      if (expression.kind == Expr::Kind::Binary && staticString(*expression.left) && staticString(*expression.right)) {
        const auto left = stringValue(*expression.left), right = stringValue(*expression.right);
        const auto& op = expression.text;
        if (op == "=") return {left == right, true};
        if (op == "/=") return {left != right, true};
        if (op == "<") return {left < right, true};
        if (op == "<=") return {left <= right, true};
        if (op == ">") return {left > right, true};
        if (op == ">=") return {left >= right, true};
      }
    }
    if (arrayAttribute(expression)) return attributeScalar(expression, scope);
    if (expression.kind == Expr::Kind::Name) {
      const auto name = scope ? scope->objectName(key(expression)) : key(expression);
      if (enumLiterals_.contains(name) && enumLiterals_.at(name).size() > 1)
        fail("ambiguous enumeration literal: " + name);
      if (scope) {
        if (const auto found = scope->values.find(name); found != scope->values.end()) return found->second;
        if (scope->arrays.contains(name)) fail("static scalar expression requires an array element");
        if (scope->environment) {
          const auto found = scope->environment->values.find(name);
          if (found != scope->environment->values.end()) return found->second;
        }
        if (scope->package) for (const auto& declaration : scope->package->constants)
          for (const auto& id : declaration.object.names) if (key(id) == name) {
            if (libraryContext_.precedes(expression.span.start.offset, declaration.object.span.start.offset))
              fail("package constant used before its declaration");
            if (!activeStaticConstants_.insert(&declaration).second) fail("cyclic static constant");
            StaticScope packageScope;
            packageScope.package = scope->package;
            const auto value = scalar(*declaration.value, &packageScope);
            checkStaticType(value, declaration.object.type, &packageScope);
            activeStaticConstants_.erase(&declaration);
            return value;
          }
      } else {
        if (const auto found = integers_.find(name); found != integers_.end()) return {found->second, false};
        if (const auto found = booleans_.find(name); found != booleans_.end()) return {found->second, true};
        if (strings_.contains(name)) fail("static scalar expression requires an integer or boolean value");
        if (const auto found = objects_.find(name); found != objects_.end() && found->second.constant &&
            found->second.value.shape.enumeration) {
          if (found->second.value.shape.enumeration == &standardCharacter())
            fail("character value requires a character context");
          int64_t value = 0;
          for (size_t i = 0; i < found->second.value.bits.size(); ++i) {
            const auto bit = constantValue(found->second.value.bits[i]);
            if (!bit) fail("enumeration literal is not static");
            if (*bit) value |= int64_t(1) << i;
          }
          return {value, false};
        }
      }
      if (staticFunction(name, scope).second) return callStatic(expression, scope);
      if (!scope && objects_.contains(name)) fail("static scalar expression refers to a runtime object");
      if (name == "true" || name == "false") return {name == "true", true};
    } else if ((expression.kind == Expr::Kind::Indexed || expression.kind == Expr::Kind::Call) &&
               expression.left->kind == Expr::Kind::Name) {
      const auto builtin = key(*expression.left);
      const auto& arguments = expression.kind == Expr::Kind::Indexed ?
          std::vector<const Expr*>{expression.right.get()} : [&] { std::vector<const Expr*> result; for (const auto& e : expression.elements) result.push_back(e.get()); return result; }();
      if ((builtin == "minimum" || builtin == "maximum") && arguments.size() == 2 &&
          !staticFunction(builtin, scope).second) {
        if ((!scope && (objects_.contains(builtin) || integers_.contains(builtin) || booleans_.contains(builtin))) ||
            (scope && scope->values.contains(builtin))) fail("shadowed scalar minimum/maximum function");
        const auto left = scalar(*arguments[0], scope), right = scalar(*arguments[1], scope);
        if (left.boolean != right.boolean) fail("minimum/maximum operand type mismatch");
        return (builtin == "minimum" ? left.value < right.value : left.value > right.value) ? left : right;
      }
      if (builtin == "index_size_f" && arguments.size() == 1) {
        const auto n = scalar(*arguments[0], scope);
        if (n.boolean || n.value < 1) fail("index_size_f requires a positive integer");
        int64_t width = 0; for (int64_t v = n.value - 1; v; v >>= 1) ++width;
        return {std::max<int64_t>(1, width), false};
      }
      if (builtin == "sel_natural_f" && arguments.size() == 3) {
        const auto condition = scalar(*arguments[0], scope);
        if (!condition.boolean) fail("sel_natural_f condition must be boolean");
        const auto selected = scalar(*(condition.value ? arguments[1] : arguments[2]), scope);
        if (selected.boolean) fail("sel_natural_f branch must be natural");
        return selected;
      }
      if (expression.kind == Expr::Kind::Indexed && key(*expression.left) == "boolean") {
        if (!staticBooleanType(*expression.right, scope)) fail("boolean conversion requires a boolean operand");
        return scalar(*expression.right, scope);
      }
      if (expression.kind == Expr::Kind::Indexed) {
        if (const auto* table = staticArray(key(*expression.left), scope)) {
          if (scope && table->bounds.indexEnumeration)
            fail("enumeration-indexed arrays in static functions are unsupported");
          const auto index = scope ? staticInteger(*expression.right, scope) : arrayIndex(*expression.right, table->bounds);
          return {table->values.at(table->bounds.position(index)), false};
        }
      }
      if (const auto* argument = convIntegerArgument(expression, scope)) {
        if (!scope && enumIndexType(*argument)) fail("unsupported conv_integer argument");
        const auto value = scalar(*argument, scope);
        if (value.boolean || value.value < INT32_MIN || value.value > INT32_MAX)
          fail("unsupported conv_integer argument");
        return value;
      }
      return callStatic(expression, scope);
    } else if (expression.kind == Expr::Kind::IntegerLiteral) {
      std::string digits;
      for (char c : expression.text) if (c != '_') digits += c;
      unsigned base = 10;
      size_t first = 0, last = digits.find_first_of("eE");
      const auto separator = digits.find('#');
      if (separator != std::string::npos) {
        const auto parsed = std::from_chars(digits.data(), digits.data() + separator, base);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + separator || base < 2 || base > 16)
          fail("invalid based integer literal base");
        first = separator + 1;
        last = digits.find('#', first);
        if (last == std::string::npos) fail("unterminated based integer literal");
      } else if (last == std::string::npos) last = digits.size();
      int128_t value = 0;
      if (first == last) fail("integer literal requires digits");
      for (size_t i = first; i < last; ++i) {
        const char c = digits[i];
        const unsigned digit = c >= '0' && c <= '9' ? c - '0' :
            c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
        if (digit >= base) fail("invalid based integer literal digit");
        value = value * base + digit;
        if (value > INT64_MAX) fail("integer literal overflow");
      }
      const size_t exponent = separator == std::string::npos ? last : last + 1;
      if (exponent < digits.size()) {
        if (digits[exponent] != 'e' && digits[exponent] != 'E') fail("invalid integer literal exponent");
        size_t start = exponent + 1;
        if (start < digits.size() && digits[start] == '+') ++start;
        unsigned power = 0;
        const auto parsed = std::from_chars(digits.data() + start, digits.data() + digits.size(), power);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() || power > 65536)
          fail("integer literal exponent must be a supported nonnegative value");
        for (unsigned i = 0; i < power && value; ++i) {
          value *= base;
          if (value > INT64_MAX) fail("integer literal overflow");
        }
      }
      return {int64_t(value), false};
    } else if (expression.kind == Expr::Kind::Unary || expression.kind == Expr::Kind::Binary) {
      const auto left = scalar(*expression.left, scope);
      const auto& op = expression.text;
      int128_t value;
      if (expression.kind == Expr::Kind::Unary) {
        if (op == "not" && left.boolean) return {!left.value, true};
        if (left.boolean || (op != "+" && op != "-" && op != "abs")) fail("unsupported static unary operand");
        value = left.value;
        if (op == "-" || (op == "abs" && value < 0)) value = -value;
      } else {
        if (left.boolean && (((op == "and" || op == "nand") && !left.value) ||
            ((op == "or" || op == "nor") && left.value))) {
          if (!staticBooleanType(*expression.right, scope)) fail("static operand type mismatch");
          return {op == "nand" || op == "or", true};
        }
        const auto right = scalar(*expression.right, scope);
        if (left.boolean != right.boolean) fail("static operand type mismatch");
        if (op == "=") return {left.value == right.value, true};
        if (op == "/=") return {left.value != right.value, true};
        if (op == "<") return {left.value < right.value, true};
        if (op == "<=") return {left.value <= right.value, true};
        if (op == ">") return {left.value > right.value, true};
        if (op == ">=") return {left.value >= right.value, true};
        if (left.boolean) {
          if (op == "and" || op == "nand") return {(left.value && right.value) != (op == "nand"), true};
          if (op == "or" || op == "nor") return {(left.value || right.value) != (op == "nor"), true};
          if (op == "xor" || op == "xnor") return {(left.value != right.value) != (op == "xnor"), true};
          fail("unsupported static boolean operator");
        }
        const int128_t a = left.value, b = right.value;
        if (op == "+") value = a + b;
        else if (op == "-") value = a - b;
        else if (op == "*") value = a * b;
        else if (op == "/" || op == "mod" || op == "rem") {
          if (!b) fail("division by zero in static expression");
          value = op == "/" ? a / b : a % b;
          if (op == "mod" && value != 0 && ((value < 0) != (b < 0))) value += b;
        } else if (op == "**") {
          if (b < 0 || b > 65536) fail("unsupported static exponent");
          value = 1;
          for (int64_t i = 0; i < right.value; ++i) {
            if (++steps_ > 100000) fail("static expression evaluation limit exceeded");
            value *= a;
            if (value < std::numeric_limits<int64_t>::min() || value > std::numeric_limits<int64_t>::max())
              fail("static integer overflow");
          }
        } else fail("unsupported static integer operator");
      }
      if (value < std::numeric_limits<int64_t>::min() || value > std::numeric_limits<int64_t>::max())
        fail("static integer overflow");
      return {static_cast<int64_t>(value), false};
    }
    fail("expression requires a supported static integer or boolean value");
  }

  int64_t integer(const Expr& expression) {
    return staticInteger(expression, nullptr);
  }

  bool shadowsStandardName(const std::string& name) const {
    return objects_.contains(name) || integers_.contains(name) || booleans_.contains(name) ||
        reals_.contains(name) || strings_.contains(name) || functions_.contains(name) ||
        records_.contains(name) || arrayDeclarations_.contains(name) || subtypes_.contains(name) ||
        enumerations_.contains(name);
  }

  const vhdl::EnumerationTypeDeclaration* enumerationType(const std::string& name) const {
    if (const auto found = enumerations_.find(name); found != enumerations_.end()) return found->second;
    return name == "character" && !shadowsStandardName(name) ? &standardCharacter() : nullptr;
  }

  std::optional<int64_t> characterOrdinal(const Expr& expr) const {
    const auto& literals = standardCharacter().literals;
    if (expr.kind == Expr::Kind::CharacterLiteral) {
      const auto ordinal = static_cast<unsigned char>(expr.text.at(1));
      if (literals[ordinal].spelling.front() == '\'') return ordinal;
    } else if (expr.kind == Expr::Kind::Name) {
      static const auto controls = [] {
        std::map<std::string, int64_t> ordinals;
        const auto& literals = standardCharacter().literals;
        for (size_t i = 0; i < literals.size(); ++i)
          if (literals[i].spelling.front() != '\'') ordinals.emplace(literals[i].spelling, i);
        return ordinals;
      }();
      const auto name = key(expr);
      if (const auto found = controls.find(name); found != controls.end() && !shadowsStandardName(name))
        return found->second;
    }
    return std::nullopt;
  }

  const vhdl::EnumerationTypeDeclaration* enumIndexType(const Expr& expr,
      const vhdl::EnumerationTypeDeclaration* expected = nullptr) const {
    if (expected == &standardCharacter() && characterOrdinal(expr)) return expected;
    if (expr.kind != Expr::Kind::Name) return nullptr;
    if (const auto found = enumLiterals_.find(key(expr)); found != enumLiterals_.end()) {
      if (expected) for (const auto& value : found->second) if (value.shape.enumeration == expected) return expected;
      if (found->second.size() > 1) fail("ambiguous enumeration literal: " + key(expr));
    }
    const auto found = objects_.find(key(expr));
    if (found == objects_.end() || !found->second.value.shape.ranges.empty()) return nullptr;
    return found->second.value.shape.enumeration;
  }

  void checkIndexType(const Value& value, const Range& bounds) {
    if (bounds.indexEnumeration) {
      if (!value.shape.ranges.empty() || value.shape.enumeration != bounds.indexEnumeration)
        fail("array index enumeration type mismatch");
    } else if (!value.shape.integerWidth) fail("array index must have integer type");
  }

  int64_t arrayIndex(const Expr& expr, const Range& bounds) {
    if (!bounds.indexEnumeration) return integer(expr);
    if (!isStaticIndex(expr)) fail("array selection requires a static enumeration index");
    const Shape expected{{key(bounds.indexEnumeration->name)}, {}, 0, {}, bounds.indexEnumeration};
    const auto value = expression(expr, State{}, &expected);
    checkIndexType(value, bounds);
    int64_t ordinal = 0;
    for (auto* bit : value.bits) {
      const auto binary = constantValue(bit);
      if (!binary) fail("array selection requires a static enumeration index");
      ordinal = ordinal * 2 + *binary;
    }
    if (ordinal >= int64_t(bounds.indexEnumeration->literals.size()))
      fail("invalid enumeration index value");
    return ordinal;
  }

  Range enumRange(const vhdl::DiscreteRange& constraint,
                  const vhdl::EnumerationTypeDeclaration* type) {
    if (constraint.attribute || !constraint.leftExpression || !constraint.rightExpression)
      fail("enumeration array bounds require explicit enumeration values");
    Range bounds{0, int64_t(type->literals.size()) - 1, true, type};
    return {arrayIndex(*constraint.leftExpression, bounds), arrayIndex(*constraint.rightExpression, bounds),
            constraint.ascending, type};
  }

  Range arrayBounds(const vhdl::ArrayTypeDeclaration& declaration) {
    if (declaration.indexType) {
      const auto type = resolveSubtype(vhdl::TypeMark{*declaration.indexType, std::nullopt});
      const auto name = key(type.name);
      if (const auto* enumeration = enumerationType(name); enumeration && !type.constraint)
        return {0, int64_t(enumeration->literals.size()) - 1, true, enumeration};
      if (!type.constraint || (name != "integer" && name != "natural" && name != "positive"))
        fail("array index type must name a visible enumeration or constrained integer subtype");
      return range(*type.constraint);
    }
    if (declaration.indexSubtype) {
      return {0, -1, true, enumerationType(key(*declaration.indexSubtype))};
    }
    if (declaration.indexRange.leftExpression) {
      if (const auto type = enumIndexType(*declaration.indexRange.leftExpression))
        return enumRange(declaration.indexRange, type);
    }
    return range(declaration.indexRange);
  }

  Range range(const vhdl::DiscreteRange& range) {
    DiagnosticScope location(range.span);
    if (range.subtype) {
      const auto type = resolveSubtype(vhdl::TypeMark{*range.subtype, std::nullopt});
      const auto name = key(type.name);
      if (!type.constraint || (name != "integer" && name != "natural" && name != "positive"))
        fail("range requires a constrained integer subtype");
      return this->range(*type.constraint);
    }
    if (range.attribute) {
      const auto* attribute = arrayAttribute(*range.attribute);
      if (!attribute || (key(*attribute) != "range" && key(*attribute) != "reverse_range"))
        fail("expected range or reverse_range array attribute"); // LCOV_EXCL_LINE: Parser::parseDiscreteRange stores only these two attributes.
      auto bounds = attributeRange(*range.attribute);
      if (bounds.indexEnumeration) fail("enumeration-valued array range attributes are not supported");
      if (key(*attribute) == "reverse_range") {
        std::swap(bounds.left, bounds.right);
        bounds.ascending = !bounds.ascending;
      }
      return bounds;
    }
    return {range.leftExpression ? integer(*range.leftExpression) : range.left,
            range.rightExpression ? integer(*range.rightExpression) : range.right,
            range.ascending};
  }

  Shape shape(const vhdl::TypeMark& original, bool allowUnconstrainedArray = false) {
    const bool alias = subtypes_.contains(key(original.name));
    const auto type = resolveSubtype(original);
    DiagnosticScope location(type.name.span);
    auto name = key(type.name);
    const bool visibleLogic = logicVisible(name) || alias;
    if (visibleLogic && name == "std_ulogic") name = "std_logic";
    if (visibleLogic && name == "std_ulogic_vector") name = "std_logic_vector";
    if (const auto* enumeration = enumerationType(name)) {
      if (type.constraint) fail("enumeration subtype constraints are not supported");
      if (enumeration != &standardCharacter() &&
          libraryContext_.precedes(type.name.span.start.offset, enumeration->span.start.offset))
        fail("enumeration used before its declaration");
      return {{name}, {}, 0, {}, enumeration};
    }
    if (const auto found = records_.find(name); found != records_.end()) {
      if (type.constraint) fail("record type cannot have an array constraint");
      if (libraryContext_.precedes(type.name.span.start.offset, recordOffsets_.at(name)))
        fail("record type is used before its declaration: " + name);
      return found->second;
    }
    if (const auto found = arrays_.find(name); found != arrays_.end()) {
      if (libraryContext_.precedes(type.name.span.start.offset, arrayTypeOffsets_.at(name)))
        fail("array type is used before its declaration: " + name);
      auto result = found->second;
      const auto& declaration = *arrayDeclarations_.at(name);
      if (declaration.indexSubtype) {
        if (!type.constraint) {
          if (!allowUnconstrainedArray) fail("unconstrained array object requires bounds");
          return result;
        }
        Expr unused;
        result.ranges.front() = constantBounds(declaration, type, unused);
      } else if (type.constraint) fail("reconstraining an array type is not supported");
      return result;
    }
    if (const auto baseBounds = predefinedIntegerBounds(name)) {
      const auto bounds = type.constraint ? range(*type.constraint) : *baseBounds;
      if (!bounds.ascending || bounds.left < INT32_MIN || bounds.right < bounds.left || bounds.right > INT32_MAX)
        fail("unsupported hardware integer range");
      size_t width = 1;
      while (bounds.left >= 0 && (uint64_t(1) << width) <= uint64_t(bounds.right)) ++width;
      Shape result{{"integer"}, {}, bounds.left < 0 ? 32 : width};
      result.signedInteger = bounds.left < 0;
      result.integerLeft = static_cast<int32_t>(bounds.left);
      result.integerRight = static_cast<int32_t>(bounds.right);
      return result;
    }
    if (name == "boolean" || name == "bit" || (visibleLogic && name == "std_logic")) {
      if (type.constraint) fail("scalar type cannot have a range");
      return {{name}, {}};
    }
    if (!alias) name = resolvedNumericType(name);
    if (name == "bit_vector" || (visibleLogic && name == "std_logic_vector") ||
        arithVectorType(name) || (numericVectorType(name) && (numericVisible(name) || alias))) {
      if (!type.constraint && !allowUnconstrainedArray) fail("vector requires a constraint");
      return {{name, name == "bit_vector" ? "bit" : "std_logic"},
              {type.constraint ? range(*type.constraint) : Range{0, -1, true}}};
    }
    fail("unsupported or invisible RTL type: " + name);
  }

  void addObject(const vhdl::Name& name, const Shape& type, bool variable = false,
                 bool deferred = false, std::optional<SNLTerm::Direction> direction = std::nullopt) {
    const auto id = key(name);
    if (direction && type.ranges.size() > 1)
      fail("RTL ports require scalar values or one-dimensional logic vectors");
    if (reals_.contains(id) || strings_.contains(id) || functions_.contains(id) || booleans_.contains(id) || objects_.contains(id) || integers_.contains(id) || (enumerations_.contains(id) || records_.contains(id)) || arrayDeclarations_.contains(id) || integerTables_.contains(id))
      fail("duplicate or shadowing object: " + id);
    Bits bits;
    const auto size = deferred ? type.declaredSize() : type.size();
    // A null internal array has a type and bounds, but no physical nets.
    if (direction && !size) fail("null RTL ports are unsupported");
    if (deferred) {} // Inference materializes only arrays that require registers.
    else if (variable) bits.resize(size, nullptr);
    else if (!type.ranges.empty() || type.integerWidth || type.enumeration || !type.fields.empty()) {
      const auto r = (type.integerWidth || type.enumeration || !type.fields.empty()) ? Range{int64_t(size - 1), 0, false} : type.ranges.back();
      if (r.left < std::numeric_limits<NLID::Bit>::min() || r.left > std::numeric_limits<NLID::Bit>::max() ||
          r.right < std::numeric_limits<NLID::Bit>::min() || r.right > std::numeric_limits<NLID::Bit>::max())
        fail("hardware vector bounds exceed net index range");
      // Keep each innermost array element as a bus, with its declared bounds.
      for (size_t offset = 0; offset < size; offset += r.size()) {
        auto busName = objectPrefix_ + name.spelling;
        auto position = offset;
        auto stride = size;
        for (size_t dimension = 0; !type.enumeration && type.fields.empty() && dimension + 1 < type.ranges.size(); ++dimension) {
          const auto& bounds = type.ranges[dimension];
          stride /= bounds.size();
          const auto index = static_cast<int64_t>(position / stride);
          busName += "(" + std::to_string(bounds.ascending ? bounds.left + index : bounds.left - index) + ")";
          position %= stride;
        }
        auto* net = SNLBusNet::create(design_, r.left, r.right, NLName(busName));
        declaration(net, name.span);
        attachObjectIntent(net, name, type);
        for (size_t i = 0; i < r.size(); ++i) bits.push_back(net->getBitAtPosition(i));
        if (direction) {
          auto* term = declaration(SNLBusTerm::create(design_, *direction,
              r.left, r.right, NLName(name.spelling)), name.span);
          term->setNet(net);
          attachObjectIntent(term, name, type);
        }
      }
    } else {
      for (size_t i = 0; i < size; ++i) {
        auto* bit = SNLScalarNet::create(design_, NLName(objectPrefix_ + name.spelling +
            (size == 1 ? "" : "_" + std::to_string(i))));
        declaration(bit, name.span);
        attachObjectIntent(bit, name, type);
        bits.push_back(bit);
      }
      if (direction) {
        auto* term = declaration(SNLScalarTerm::create(design_, *direction, NLName(name.spelling)), name.span);
        term->setNet(bits.front());
        attachObjectIntent(term, name, type);
      }
    }
    objects_.emplace(id, Object{{type, std::move(bits)}, direction == SNLTerm::Direction::Input,
        direction && *direction != SNLTerm::Direction::Input, variable, false, name,
        direction == SNLTerm::Direction::InOut});
  }

  Selection selection(const std::string& name) {
    if (const auto alias = aliases_.find(name); alias != aliases_.end()) return alias->second;
    const auto found = objects_.find(name);
    if (found == objects_.end()) fail("no declaration for object: " + name);
    return {name, found->second.value.shape, 0};
  }
  void field(Selection& selected, const std::string& name) {
    if (!selected.shape.ranges.empty() || selected.shape.fields.empty())
      fail("selected prefix is not a record");
    size_t offset = 0;
    for (const auto& [fieldName, type] : selected.shape.fields) {
      if (fieldName == name) {
        auto result = *type;
        selected.offset += offset;
        selected.shape = std::move(result);
        return;
      }
      offset += type->size();
    }
    fail("no record field: " + name);
  }
  std::optional<Range> sliceRange(const Expr& expression, const Range& original, StaticScope* scope = nullptr) {
    if (expression.kind == Expr::Kind::Range) {
      const auto index = [&](const Expr& value) {
        return scope ? staticInteger(value, scope) : arrayIndex(value, original);
      };
      return Range{index(*expression.left), index(*expression.right),
          expression.text == "to", original.indexEnumeration};
    }
    const auto* attribute = arrayAttribute(expression);
    if (!attribute || (key(*attribute) != "range" && key(*attribute) != "reverse_range")) return std::nullopt;
    auto bounds = attributeRange(expression, scope);
    if (bounds.indexEnumeration != original.indexEnumeration) fail("slice index type mismatch");
    if (key(*attribute) == "reverse_range") { std::swap(bounds.left, bounds.right); bounds.ascending = !bounds.ascending; }
    return bounds;
  }

  void index(Selection& selected, const Expr& expression) {
    if (isFieldSelector(expression)) {
      field(selected, key(expression));
      return;
    }
    if (selected.shape.ranges.empty()) fail("cannot index a scalar object");
    if (const auto bounds = sliceRange(expression, selected.shape.ranges.front())) {
      const auto& original = selected.shape.ranges.front();
      const auto slice = *bounds;
      if (slice.ascending != original.ascending || !slice.size()) fail("invalid slice direction or range");
      const auto position = original.position(slice.left);
      original.position(slice.right);
      const auto stride = selected.shape.size() / original.size();
      selected.offset += position * stride;
      selected.shape.ranges.front() = slice;
      return;
    }
    const auto position = selected.shape.ranges.front().position(arrayIndex(expression, selected.shape.ranges.front()));
    selected.shape.ranges.erase(selected.shape.ranges.begin());
    selected.shape.removeOuterType();
    selected.offset += position * selected.shape.size();
  }
  Selection selection(const Expr& expression) {
    if (expression.kind == Expr::Kind::Name) return selection(key(expression));
    if (expression.kind == Expr::Kind::Selected) {
      auto selected = selection(*expression.left);
      field(selected, key(expression));
      return selected;
    }
    if (expression.kind != Expr::Kind::Indexed) fail("indexed prefix must name an object");
    auto selected = selection(*expression.left);
    index(selected, *expression.right);
    return selected;
  }
  Selection selection(const vhdl::Assignment& assignment) {
    auto selected = selection(key(assignment.target));
    for (const auto& expression : assignment.indices) index(selected, *expression);
    return selected;
  }
  Selection selection(const vhdl::Name& name, const std::vector<std::unique_ptr<Expr>>& selectors) {
    auto selected = selection(key(name));
    for (const auto& selector : selectors) {
      DiagnosticScope location(selector->span);
      index(selected, *selector);
    }
    return selected;
  }

  SNLBitNet* constant(bool one) {
    auto*& net = one ? one_ : zero_;
    if (!net) {
      net = SNLScalarNet::create(design_);
      net->setType(one ? SNLNet::Type::Assign1 : SNLNet::Type::Assign0);
    }
    return origin(net);
  }
  SNLBitNet* logicLiteral(char value, const Shape& type) {
    if (type.types.back() == "std_logic") {
      // Synthesis uses strength-free RTL values, including in comparisons.
      value = std::toupper(static_cast<unsigned char>(value));
      if (value == 'L') value = '0';
      else if (value == 'H') value = '1';
      else if (value == 'U' || value == 'W' || value == '-') value = 'X';
    }
    if (value == '0' || value == '1') return constant(value == '1');
    if (type.types.back() != "std_logic" || (value != 'X' && value != 'Z'))
      fail("RTL literals require '0' or '1' for bit, or one of UX01ZWLH- for std_logic elements");
    auto*& net = value == 'X' ? unknown_ : highImpedance_;
    if (!net) {
      net = SNLScalarNet::create(design_);
      net->setType(value == 'X' ? SNLNet::Type::AssignX : SNLNet::Type::AssignZ);
    }
    return origin(net);
  }
  std::optional<bool> constantValue(SNLBitNet* net) {
    if (net && net->isConstant0()) return false;
    if (net && net->isConstant1()) return true;
    return std::nullopt;
  }
  using PendingMuxSelection = SNLHDLMuxSelection<vhdl::SourceSpan>;
  using PendingSelections = std::map<std::string, PendingMuxSelection>;

  Bits emitPendingMuxSelection(SNLBitNet* condition, const Bits& no,
      const Bits& yes, const PendingMuxSelection::Sources& sources) {
    DiagnosticScope location(sources.back());
    auto result = mux(condition, yes, no);
    for (const auto& source : sources) {
      DiagnosticScope folded(source);
      if (sources.size() > 1) for (size_t i = 0; i < result.size(); ++i)
        if (result[i] && result[i] != no[i] && result[i] != yes[i]) reuse(result[i]);
    }
    return result;
  }

  Bits materializeMuxSelection(PendingMuxSelection& selection) {
    return selection.materialize([&](auto* condition, const auto& no,
        const auto& yes, const auto& sources) {
      return emitPendingMuxSelection(condition, no, yes, sources);
    });
  }

  PendingMuxSelection mergeMuxSelection(SNLBitNet* condition,
      PendingMuxSelection no, PendingMuxSelection yes) {
    return PendingMuxSelection::merge(condition, std::move(no), std::move(yes), diagnosticSpan,
      [&](bool isAnd, auto* a, auto* b, const auto& sources) {
        auto* bit = gate(isAnd ? "and" : "or", a, b);
        for (const auto& source : sources) {
          DiagnosticScope folded(source);
          reuse(bit);
        }
        return bit;
      }, [&](auto* guard, const auto& a, const auto& b, const auto& sources) {
        return emitPendingMuxSelection(guard, a, b, sources);
      });
  }

  void materializeSelections(State& state, PendingSelections& pending) {
    for (auto& [name, value] : pending) state.scheduled.at(name) = materializeMuxSelection(value);
    pending.clear();
  }

  Bits mux(SNLBitNet* condition, const Bits& yes, const Bits& no, bool triStateDriver = false) {
    if (auto value = constantValue(condition)) return *value ? yes : no;
    const auto cacheKey = std::make_tuple(condition, yes, no, triStateDriver);
    if (const auto found = muxes_.find(cacheKey); found != muxes_.end()) {
      for (auto* bit : found->second) if (bit) reuse(bit);
      return found->second;
    }
    Bits result(yes.size());
    const auto triState = [&](size_t i) {
      return triStateDriver && yes[i] && no[i] && yes[i]->isConstantZ() != no[i]->isConstantZ();
    };
    for (size_t first = 0; first < yes.size();) {
      if (yes[first] == no[first] || !yes[first] || !no[first]) {
        // Preserve unavailable variables and avoid muxes for unchanged bits.
        result[first] = yes[first] == no[first] ? yes[first] : nullptr;
        ++first;
        continue;
      }
      if (triState(first)) {
        const bool activeHigh = no[first]->isConstantZ();
        auto* output = origin(SNLScalarNet::create(design_));
        origin(SNLRTLPrimitives::createTriStateBuffer(design_, activeHigh ? yes[first] : no[first],
            condition, activeHigh, output, true));
        result[first++] = output;
        continue;
      }
      size_t end = first + 1;
      while (end < yes.size() && yes[end] && no[end] && yes[end] != no[end] && !triState(end)) ++end;
      const auto width = end - first;
      SNLNet* output = width == 1 ? static_cast<SNLNet*>(origin(SNLScalarNet::create(design_)))
          : origin(SNLBusNet::create(design_, width - 1, 0));
      // RTL values follow declaration order; canonical primitive inputs are LSB first.
      Bits a(no.begin() + first, no.begin() + end), b(yes.begin() + first, yes.begin() + end);
      std::reverse(a.begin(), a.end());
      std::reverse(b.begin(), b.end());
      origin(SNLRTLPrimitives::createMux(design_, condition, a, b, output));
      for (size_t i = first; i < end; ++i)
        result[i] = width == 1 ? static_cast<SNLBitNet*>(output)
            : static_cast<SNLBusNet*>(output)->getBitAtPosition(i - first);
      first = end;
    }
    muxes_.emplace(cacheKey, result);
    return result;
  }
  SNLBitNet* cachedGate(const std::string& op, Bits inputs) {
    // All supported multi-input gates are commutative.
    std::sort(inputs.begin(), inputs.end(), [](const auto* left, const auto* right) {
      return left->getNLID() < right->getNLID();
    });
    const auto cacheKey = std::make_pair(op, inputs);
    if (const auto found = gates_.find(cacheKey); found != gates_.end()) return reuse(found->second);
    using Gate = SNLRTLPrimitives::GateKind;
    static const std::map<std::string, Gate> kinds{{"and", Gate::And}, {"or", Gate::Or},
        {"xor", Gate::Xor}, {"nand", Gate::Nand}, {"nor", Gate::Nor},
        {"xnor", Gate::Xnor}, {"not", Gate::Not}};
    auto* output = origin(SNLScalarNet::create(design_));
    origin(SNLRTLPrimitives::createWordBitwiseGate(design_, kinds.at(op),
        std::vector<SNLNet*>(inputs.begin(), inputs.end()), output));
    gates_.emplace(cacheKey, output);
    return output;
  }
  SNLBitNet* gate(const std::string& op, SNLBitNet* a, SNLBitNet* b = nullptr) {
    using Gate = SNLRTLPrimitives::GateKind;
    static const std::map<std::string, Gate> kinds{{"and", Gate::And}, {"or", Gate::Or},
        {"xor", Gate::Xor}, {"nand", Gate::Nand}, {"nor", Gate::Nor},
        {"xnor", Gate::Xnor}, {"not", Gate::Not}};
    const auto kind = kinds.find(op);
    if (kind == kinds.end()) fail("unsupported RTL operator: " + op);
    const auto av = constantValue(a), bv = constantValue(b);
    if (av && (bv || op == "not")) {
      bool value = op == "not" ? !*av : op == "and" || op == "nand" ? *av && *bv :
          op == "or" || op == "nor" ? *av || *bv : *av != *bv;
      if (op == "nand" || op == "nor" || op == "xnor") value = !value;
      return constant(value);
    }
    if (b && (av || bv)) {
      const bool value = av ? *av : *bv;
      auto* other = av ? b : a;
      if (op == "and" || op == "nand") {
        auto* result = value ? other : constant(false);
        return op == "nand" ? gate("not", result) : result;
      }
      if (op == "or" || op == "nor") {
        auto* result = value ? constant(true) : other;
        return op == "nor" ? gate("not", result) : result;
      }
      return (value == (op == "xor")) ? gate("not", other) : other;
    }
    return cachedGate(op, b ? Bits{a, b} : Bits{a});
  }

  Bits wordGate(const std::string& op, const Bits& left, const Bits& right = {}) {
    if (left.empty()) return {};
    if (left.size() == 1) return {gate(op, left.front(), right.empty() ? nullptr : right.front())};
    if (std::all_of(left.begin(), left.end(), [this](auto* bit) { return constantValue(bit).has_value(); }) &&
        std::all_of(right.begin(), right.end(), [this](auto* bit) { return constantValue(bit).has_value(); })) {
      Bits result;
      for (size_t i = 0; i < left.size(); ++i)
        result.push_back(gate(op, left[i], right.empty() ? nullptr : right[i]));
      return result;
    }
    using K = SNLRTLPrimitives::GateKind;
    static const std::map<std::string, K> kinds{{"and", K::And}, {"or", K::Or},
        {"xor", K::Xor}, {"nand", K::Nand}, {"nor", K::Nor}, {"xnor", K::Xnor}, {"not", K::Not}};
    auto* output = origin(SNLBusNet::create(design_, left.size() - 1, 0));
    Bits result;
    for (auto* bit : output->getBusBits()) result.push_back(bit);
    // VHDL values use declaration order. Convert positions explicitly to LSB first.
    std::vector<Bits> operands{Bits(left.rbegin(), left.rend())};
    if (!right.empty()) operands.emplace_back(right.rbegin(), right.rend());
    origin(SNLRTLPrimitives::createWordBitwiseGate(design_, kinds.at(op), operands,
        Bits(result.rbegin(), result.rend())));
    return result;
  }

  using ArithmeticKind = SNLRTLPrimitives::ArithmeticKind;

  Bits arithmeticBits(const Bits& left, const Bits& right, ArithmeticKind kind) {
    if (left.empty()) return {}; // Type-only evaluation or no demanded bits.
    const auto cacheKey = std::make_tuple(left, right, kind);
    if (const auto found = arithmetic_.find(cacheKey); found != arithmetic_.end()) return found->second;
    auto* output = origin(SNLBusNet::create(design_, left.size() - 1, 0));
    Bits result;
    for (auto* bit : output->getBusBits()) result.push_back(bit);
    // VHDL values follow declaration order, with the rightmost bit least significant.
    origin(SNLRTLPrimitives::createArithmetic(design_, kind,
        Bits(left.rbegin(), left.rend()), Bits(right.rbegin(), right.rend()),
        Bits(result.rbegin(), result.rend())));
    arithmetic_.emplace(cacheKey, result);
    return result;
  }

  bool isStaticIndex(const Expr& expr) const {
    return isStatic(expr) || characterOrdinal(expr) ||
        (expr.kind == Expr::Kind::Name && enumIndexType(expr) && objects_.at(key(expr)).constant);
  }

  bool isStatic(const Expr& expr) const {
    if (expr.kind == Expr::Kind::Binary && staticString(*expr.left) && staticString(*expr.right) &&
        (expr.text == "=" || expr.text == "/=" || expr.text == "<" || expr.text == "<=" || expr.text == ">" || expr.text == ">=")) return true;
    if (const auto selected = booleanSelection(expr))
      return std::all_of(selected->indices.begin(), selected->indices.end(), [&](const auto* index) { return isStaticIndex(*index); });
    if (expr.kind == Expr::Kind::IntegerLiteral) return true;
    if (const auto* attribute = arrayAttribute(expr)) {
      if (key(*attribute) == "val") return false;
      if (key(*attribute) == "pos") return expr.kind == Expr::Kind::Indexed &&
          expr.right->kind == Expr::Kind::Name && enumLiterals_.contains(key(*expr.right));
      return true;
    }
    if (expr.kind == Expr::Kind::Name) return integers_.contains(key(expr)) || booleans_.contains(key(expr)) ||
        (functions_.contains(key(expr)) && scalarFunction(*functions_.at(key(expr)).second)) ||
        ((key(expr) == "true" || key(expr) == "false") && !objects_.contains(key(expr)) && !functions_.contains(key(expr)));
    if (expr.kind == Expr::Kind::Indexed && expr.left->kind == Expr::Kind::Name &&
        key(*expr.left) == "boolean") return isStatic(*expr.right);
    if (const auto* argument = convIntegerArgument(expr)) return isStatic(*argument);
    if ((expr.kind == Expr::Kind::Indexed || expr.kind == Expr::Kind::Call) &&
        expr.left->kind == Expr::Kind::Name && functions_.contains(key(*expr.left)) &&
        scalarFunction(*functions_.at(key(*expr.left)).second)) {
      if (expr.kind == Expr::Kind::Indexed) return isStatic(*expr.right);
      return std::all_of(expr.elements.begin(), expr.elements.end(), [&](const auto& argument) {
        return isStatic(argument->kind == Expr::Kind::Association ? *argument->right : *argument);
      });
    }
    if (expr.kind == Expr::Kind::Call && expr.left->kind == Expr::Kind::Name &&
        (key(*expr.left) == "minimum" || key(*expr.left) == "maximum") &&
        !functions_.contains(key(*expr.left)) && expr.elements.size() == 2)
      return std::all_of(expr.elements.begin(), expr.elements.end(), [&](const auto& argument) { return isStatic(*argument); });
    if (expr.kind == Expr::Kind::Indexed && expr.left->kind == Expr::Kind::Name) {
      if (const auto table = integerTables_.find(key(*expr.left)); table != integerTables_.end())
        return table->second.bounds.indexEnumeration ? isStaticIndex(*expr.right) : isStatic(*expr.right);
    }
    return (expr.kind == Expr::Kind::Unary || expr.kind == Expr::Kind::Binary) &&
        (expr.text == "+" || expr.text == "-" || expr.text == "*" || expr.text == "/" ||
         expr.text == "mod" || expr.text == "rem" || expr.text == "**" || expr.text == "abs" ||
         expr.text == "=" || expr.text == "/=" || expr.text == "<" || expr.text == "<=" ||
         expr.text == ">" || expr.text == ">=" || expr.text == "not" || expr.text == "and" ||
         expr.text == "or" || expr.text == "xor" || expr.text == "nand" || expr.text == "nor" || expr.text == "xnor") &&
        isStatic(*expr.left) && (!expr.right || isStatic(*expr.right));
  }
  Value number(int64_t number, const Shape& type) {
    Value value{type, {}};
    if (number < 0 && !type.signedInteger) fail("negative value requires a signed integer target");
    for (size_t i = type.size(); i; --i)
      value.bits.push_back(constant(i <= 64 && ((uint64_t(number) >> (i - 1)) & 1)));
    return value;
  }
  Bits resize(Bits bits, size_t width) {
    if (bits.size() > width) bits.erase(bits.begin(), bits.end() - width);
    else bits.insert(bits.begin(), width - bits.size(), constant(false));
    return bits;
  }
  Bits integerBits(const Value& value, size_t width) {
    auto bits = value.bits;
    if (value.shape.signedInteger && bits.size() < width)
      bits.insert(bits.begin(), width - bits.size(), bits.front());
    return resize(std::move(bits), width);
  }
  SNLBitNet* equal(const Bits& a, const Bits& b) {
    if (a.size() != b.size()) fail("internal comparison width mismatch");
    if (a.empty() || a == b) return constant(true);
    if (a.size() == 1 && (constantValue(a.front()) || constantValue(b.front())))
      return gate("xnor", a.front(), b.front());
    const auto nonbinary = [](auto* bit) { return bit->isConstantX() || bit->isConstantZ(); };
    if (std::any_of(a.begin(), a.end(), nonbinary) || std::any_of(b.begin(), b.end(), nonbinary)) {
      Bits matches;
      for (size_t bit = 0; bit < a.size(); ++bit) {
        auto* match = gate("xnor", a[bit], b[bit]);
        if (const auto value = constantValue(match)) {
          if (!*value) return constant(false);
        } else matches.push_back(match);
      }
      if (matches.empty()) return constant(true);
      if (matches.size() == 1) return matches.front();
      return cachedGate("and", std::move(matches));
    }
    const bool known = std::all_of(a.begin(), a.end(), [this](auto* bit) { return constantValue(bit).has_value(); }) &&
        std::all_of(b.begin(), b.end(), [this](auto* bit) { return constantValue(bit).has_value(); });
    if (known) {
      for (size_t bit = 0; bit < a.size(); ++bit)
        if (constantValue(a[bit]) != constantValue(b[bit])) return constant(false);
      return constant(true);
    }
    const auto cacheKey = std::make_pair(a, b);
    if (const auto found = equalities_.find(cacheKey); found != equalities_.end()) return reuse(found->second);
    auto* model = NLDB0::getOrCreateCompare(a.size(), true);
    auto* instance = origin(SNLInstance::create(design_, model));
    for (size_t bit = 0; bit < a.size(); ++bit) {
      instance->setTermNet(NLDB0::getCompareInputA(model)->getBit(bit), a[a.size() - 1 - bit]);
      instance->setTermNet(NLDB0::getCompareInputB(model)->getBit(bit), b[b.size() - 1 - bit]);
    }
    auto* result = origin(SNLScalarNet::create(design_));
    instance->setTermNet(NLDB0::getCompareOutput(model), result);
    equalities_.emplace(cacheKey, result);
    return result;
  }
  SNLBitNet* compareBits(const Bits& left, const Bits& right, const std::string& op, bool signedOperands = false) {
    if (left.size() != right.size() || left.empty()) fail("internal comparison width mismatch");
    if (op == "=" || op == "/=") {
      auto* result = equal(left, right);
      return op == "=" ? result : gate("not", result);
    }
    const bool reverse = op == ">" || op == "<=";
    auto* model = NLDB0::getOrCreateCompare(left.size(), false, signedOperands);
    auto* instance = origin(SNLInstance::create(design_, model));
    for (size_t bit = 0; bit < left.size(); ++bit) {
      const auto position = left.size() - 1 - bit;
      instance->setTermNet(NLDB0::getCompareInputA(model)->getBit(bit),
          reverse ? right[position] : left[position]);
      instance->setTermNet(NLDB0::getCompareInputB(model)->getBit(bit),
          reverse ? left[position] : right[position]);
    }
    auto* less = origin(SNLScalarNet::create(design_));
    instance->setTermNet(NLDB0::getCompareOutput(model), less);
    return op == "<=" || op == ">=" ? gate("not", less) : less;
  }

  Value numericIntegerOperand(Value operand, const std::optional<int64_t>& literal,
      const Value& vector, bool comparison) {
    const bool signedOperand = vector.shape.types.front() == "signed";
    size_t width = vector.bits.size();
    if (literal) {
      if (*literal < INT32_MIN || *literal > INT32_MAX) fail("numeric operand exceeds the supported integer range");
      if (!signedOperand && *literal < 0) fail("unsigned numeric operators require a natural operand");
      if (comparison) {
        uint64_t magnitude = signedOperand && *literal < 0 ? uint64_t(-(*literal + 1)) : uint64_t(*literal);
        size_t needed = signedOperand ? 1 : 0;
        while (magnitude) { ++needed; magnitude >>= 1; }
        width = std::max(width, std::max<size_t>(1, needed));
      }
      operand.bits.clear();
      for (size_t i = width; i; --i)
        operand.bits.push_back(constant(i > 64 ? *literal < 0 : ((uint64_t(*literal) >> (i-1)) & 1)));
    } else {
      if (operand.shape.signedInteger) fail("dynamic signed integer numeric-vector operands are unsupported");
      if (!operand.shape.integerWidth) fail("numeric scalar operand must have integer type");
      if (comparison) width = std::max(width, operand.bits.size() + size_t(signedOperand));
      operand.bits = resize(std::move(operand.bits), width);
    }
    operand.shape = vectorShape(width);
    operand.shape.types.front() = vector.shape.types.front();
    return operand;
  }
  Shape vectorShape(size_t width, const std::string& scalar = "std_logic") {
    if (!width) fail("empty vector");
    return {{scalar == "bit" ? "bit_vector" : "std_logic_vector", scalar},
            {{int64_t(width - 1), 0, false}}};
  }
  static size_t vectorLiteralWidth(const Expr& expr) {
    if (expr.kind == Expr::Kind::StringLiteral) return expr.text.size() - 2;
    const auto digits = std::count_if(expr.text.begin() + 1, expr.text.end() - 1,
        [](char c) { return c != '_'; });
    return digits * (expr.canonical == "x" ? 4 : expr.canonical == "o" ? 3 : 1);
  }

  Value stdLogicArith(Value left, Value right, const std::optional<int64_t>& leftInteger,
      const std::optional<int64_t>& rightInteger, ArithmeticKind kind, const Shape* expected,
      size_t usedWidth) {
    if (!arith_) fail("std_logic_arith operators are not visible");
    const auto& leftType = left.shape.types.front();
    const auto& rightType = right.shape.types.front();
    const bool leftVector = arithVectorType(leftType);
    const bool rightVector = arithVectorType(rightType);
    const bool signedResult = leftType == arithSigned || rightType == arithSigned;
    const auto vectorWidth = [&](const Value& operand, bool vector) {
      if (!vector) {
        if (!operand.shape.integerWidth && operand.shape.types != std::vector<std::string>{"std_logic"})
          fail("std_logic_arith requires signed, unsigned, integer or std_ulogic operands");
        return size_t(0);
      }
      if (operand.bits.empty()) fail("null std_logic_arith vector operand");
      // A mixed-sign overload returns signed and reserves a sign bit for the unsigned value.
      return operand.bits.size() + size_t(signedResult && operand.shape.types.front() == arithUnsigned);
    };
    const auto width = std::max(vectorWidth(left, leftVector), vectorWidth(right, rightVector));
    auto result = vectorShape(width);
    if (!expected || expected->types.front() != "std_logic_vector")
      result.types.front() = signedResult ? arithSigned : arithUnsigned;
    if (expected && !compatible(result, *expected)) fail("assignment or expression type/length mismatch");
    const auto hardwareWidth = std::min(width, usedWidth);
    const auto operandBits = [&](Value& operand, const std::optional<int64_t>& literal) {
      if (literal) {
        if (*literal < INT32_MIN || *literal > INT32_MAX)
          fail("std_logic_arith operand exceeds the supported integer range");
        operand = number(*literal, Shape{{"integer"}, {}, 32, {}, nullptr, {}, true});
      }
      if (operand.shape.types.front() == arithSigned) operand.shape.signedInteger = true;
      return integerBits(operand, hardwareWidth);
    };
    const auto leftBits = operandBits(left, leftInteger);
    const auto rightBits = operandBits(right, rightInteger);
    return {std::move(result), resize(arithmeticBits(leftBits, rightBits, kind), width)};
  }
  std::shared_ptr<VariableChoice> variableChoice(const State& state, const std::string& name, size_t position) {
    if (const auto found = state.variableChoices.find(name); found != state.variableChoices.end() && found->second[position])
      return found->second[position];
    auto* bit = state.variables.at(name)[position];
    return bit ? std::make_shared<VariableChoice>(VariableChoice{bit}) : nullptr;
  }
  Value conditionValue(Value value) {
    if (!value.shape.ranges.empty() || !value.shape.fields.empty() ||
        value.shape.enumeration || value.shape.integerWidth || value.bits.size() != 1 ||
        (value.shape.types.front() != "boolean" && value.shape.types.front() != "bit" &&
         value.shape.types.front() != "std_logic"))
      fail("condition requires boolean, bit, or std_ulogic scalar type");
    if (value.bits.front()->isConstantX() || value.bits.front()->isConstantZ())
      value.bits.front() = constant(false);
    value.shape = {{"boolean"}, {}};
    return value;
  }
  std::optional<bool> knownCondition(SNLBitNet* condition, const State& state) {
    if (auto value = constantValue(condition)) return value;
    const auto found = state.assumptions.find(condition);
    return found == state.assumptions.end() ? std::nullopt : std::optional<bool>{found->second};
  }
  SNLBitNet* resolveVariableChoice(const std::shared_ptr<VariableChoice>& choice, const State& state, size_t depth = 0) {
    if (!choice) return nullptr;
    if (choice->bit) return choice->bit;
    if (depth > 256) fail("guarded variable dependency limit exceeded");
    const auto selected = knownCondition(choice->condition, state);
    return selected ? resolveVariableChoice(*selected ? choice->yes : choice->no, state, depth+1) : nullptr;
  }
  void materializeVariableChoices(State& state) {
    for (auto& [name, choices] : state.variableChoices) for (size_t i = 0; i < choices.size(); ++i)
      if (auto* bit = resolveVariableChoice(choices[i], state)) { state.variables.at(name)[i] = bit; choices[i].reset(); }
  }
  void assume(State& state, SNLBitNet* condition, bool value) {
    state.assumptions[condition] = value;
    materializeVariableChoices(state);
  }

  SNLBitNet* readVariableBit(const State& state, const std::string& name, size_t position) {
    auto* bit = state.variables.at(name)[position];
    if (!bit) bit = resolveVariableChoice(variableChoice(state, name, position), state);
    if (!bit) fail("variable read before definite assignment: " + name);
    if (sensitivity_ && !combinational_) fail("variable read outside the clock guard is not supported");
    return bit;
  }

  Value readObject(const std::string& name, const State& state) {
    if (const auto alias = aliases_.find(name); alias != aliases_.end()) {
      const auto& selected = alias->second;
      if (objects_.at(selected.name).variable) {
        Value value{selected.shape, {}};
        for (size_t i = 0; i < selected.shape.size(); ++i)
          value.bits.push_back(readVariableBit(state, selected.name, selected.offset + i));
        return value;
      }
      const auto source = readObject(selected.name, state);
      return {selected.shape, Bits(source.bits.begin() + selected.offset,
          source.bits.begin() + selected.offset + selected.shape.size())};
    }
    materializeSignal(name);
    const auto& object = objects_.at(name);
    if (memories_.contains(name)) {
      Value value{object.value.shape, {}};
      const auto& bounds = value.shape.ranges.front();
      for (size_t i = 0; i < bounds.size(); ++i) {
        Expr index;
        index.kind = Expr::Kind::IntegerLiteral;
        index.text = std::to_string(bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i));
        const auto word = readMemory(name, index, state);
        value.bits.insert(value.bits.end(), word.bits.begin(), word.bits.end());
      }
      return value;
    }
    Value value = object.value;
    const auto expandFields = [&](const auto& self, const std::string& prefix, const Shape& shape, size_t offset) -> void {
      if (memories_.contains(prefix)) {
        const auto memoryValue = readObject(prefix, state);
        std::copy(memoryValue.bits.begin(), memoryValue.bits.end(), value.bits.begin()+offset);
        return;
      }
      if (!shape.ranges.empty()) return;
      for (const auto& [field, type] : shape.fields) {
        self(self, prefix + "." + field, *type, offset);
        offset += type->size();
      }
    };
    if (!object.variable && !object.value.shape.fields.empty()) expandFields(expandFields, name, value.shape, 0);
    if (object.variable) {
      value.bits = state.variables.at(name);
      for (size_t i = 0; i < value.bits.size(); ++i) value.bits[i] = readVariableBit(state, name, i);
    }
    for (auto* bit : value.bits) {
      if (!bit) fail("variable read before definite assignment: " + name);
    }
    return value;
  }
  Value readDynamicSlice(Value source, const Expr& slice, const State& state) {
    if (source.shape.ranges.size() != 1 || source.shape.enumeration || !source.shape.fields.empty())
      fail("dynamic slices require a logic vector");
    struct Linear { std::map<std::string, Integer> terms; Integer constant = 0; };
    const auto linear = [&](const auto& self, const Expr& expression) -> Linear {
      if (isStatic(expression)) return {{}, integer(expression)};
      if (expression.kind == Expr::Kind::Binary && (expression.text == "+" || expression.text == "-")) {
        auto a = self(self, *expression.left), b = self(self, *expression.right);
        const int sign = expression.text == "+" ? 1 : -1;
        a.constant += sign * b.constant;
        for (const auto& [term, coefficient] : b.terms) a.terms[term] += sign * coefficient;
        return a;
      }
      if (expression.kind == Expr::Kind::Binary && expression.text == "*" &&
          (isStatic(*expression.left) || isStatic(*expression.right))) {
        const bool left = isStatic(*expression.left);
        const auto coefficient = integer(left ? *expression.left : *expression.right);
        auto result = self(self, left ? *expression.right : *expression.left);
        result.constant *= coefficient;
        for (auto& [term, value] : result.terms) value *= coefficient;
        return result;
      }
      return {{{staticSignature(&expression), 1}}, 0};
    };
    auto first = linear(linear, *slice.left), last = linear(linear, *slice.right);
    for (const auto& [term, coefficient] : last.terms) first.terms[term] -= coefficient;
    for (const auto& [term, coefficient] : first.terms) if (coefficient) fail("runtime-dependent slice widths are unsupported");
    const bool ascending = slice.text == "to";
    const auto length = (ascending ? last.constant-first.constant : first.constant-last.constant) + 1;
    const auto original = source.shape.ranges.front();
    if (length < 1 || length > original.size() || ascending != original.ascending)
      fail("invalid dynamic slice width or direction");
    const auto width = static_cast<size_t>(length), depth = original.size()-width+1;
    if (depth > maximumHardwareBits / width) fail("dynamic slice table exceeds hardware size limit");
    Shape table = source.shape;
    table.types.insert(table.types.begin(), "slice_table");
    table.ranges.front() = {int64_t(width-1), 0, false};
    table.ranges.insert(table.ranges.begin(), {original.left,
        original.ascending ? original.right-int64_t(width)+1 : original.right+int64_t(width)-1, original.ascending});
    Bits windows;
    windows.reserve(depth*width);
    for (size_t i = 0; i < depth; ++i) windows.insert(windows.end(), source.bits.begin()+i, source.bits.begin()+i+width);
    auto result = readIndex({table, std::move(windows)}, *slice.left, state);
    result.shape.dynamicBounds = true;
    return result;
  }

  Value readIndex(Value value, const Expr& indexExpr, const State& state) {
    if (value.shape.dynamicBounds) fail("indexing runtime-dependent slice bounds is unsupported");
    if (value.shape.ranges.empty()) fail("cannot index a scalar object");
    const auto bounds = value.shape.ranges.front();
    if (!bounds.size()) fail("cannot index a null array");
    const auto stride = value.shape.size() / bounds.size();
    if (indexExpr.kind == Expr::Kind::Range && (!isStaticIndex(*indexExpr.left) || !isStaticIndex(*indexExpr.right)))
      return readDynamicSlice(std::move(value), indexExpr, state);
    if (const auto selected = sliceRange(indexExpr, bounds)) {
      const auto slice = *selected;
      if (!slice.size() || slice.ascending != bounds.ascending) fail("invalid slice range");
      const auto offset = bounds.position(slice.left) * stride;
      bounds.position(slice.right);
      value.shape.ranges.front() = slice;
      value.bits = Bits(value.bits.begin() + offset, value.bits.begin() + offset + value.shape.size());
      return value;
    }
    value.shape.ranges.erase(value.shape.ranges.begin());
    value.shape.removeOuterType();
    if (isStaticIndex(indexExpr)) {
      const auto offset = bounds.position(arrayIndex(indexExpr, bounds)) * stride;
      value.bits = Bits(value.bits.begin() + offset, value.bits.begin() + offset + stride);
      return value;
    }
    for (auto* bit : value.bits) readBit(bit);
    auto address = expression(indexExpr, state);
    checkIndexType(address, bounds);
    const auto low = std::min(bounds.left, bounds.right);
    const auto high = std::max(bounds.left, bounds.right);
    if (low < 0) fail("dynamic indexing of negative bounds is unsupported");
    // Retain every nonconstant address bit. Truncating to ceil(log2(depth))
    // would alias out-of-range reads onto valid entries. Widen narrow indices
    // too, so unreachable entries cannot alias in the primitive model.
    while (address.bits.size() > 1 && constantValue(address.bits.front()) == false)
      address.bits.erase(address.bits.begin());
    size_t width = 1;
    for (auto bound = uint64_t(high); bound >>= 1;) ++width;
    width = std::max(width, address.bits.size());
    address.bits = resize(address.bits, width);
    // Use the common bit-window family only for a provably valid index domain;
    // VHDL runtime bounds failures must not become clipped reads.
    const bool inRange = !address.shape.signedInteger && low == 0 &&
        width < 63 && ((uint64_t{1} << width) - 1) <= uint64_t(high);
    if (stride == 1 && inRange &&
        !std::all_of(value.bits.begin(), value.bits.end(), [](auto* bit) { return bit->isConstant(); })) {
      auto offset = resize(address.bits, width + 1);
      if (bounds.ascending)
        offset = arithmeticBits(number(bounds.right, {{"integer"}, {}, width + 1}).bits, offset, ArithmeticKind::Subtract);
      Bits data(value.bits.rbegin(), value.bits.rend());
      std::reverse(offset.begin(), offset.end());
      auto* output = origin(SNLBusNet::create(design_, 0, 0));
      origin(SNLRTLPrimitives::createVectorSelect(design_, data, offset, false, output));
      value.bits = {output->getBit(0)};
      return value;
    }
    if (low) address.bits = arithmeticBits(address.bits, number(low, {{"integer"}, {}, width}).bits, ArithmeticKind::Subtract);
    Bits data;
    for (size_t entry = 0; entry < bounds.size(); ++entry) {
      const auto position = bounds.ascending ? entry : bounds.size() - 1 - entry;
      for (size_t bit = stride; bit; --bit) {
        auto* net = value.bits[position * stride + bit - 1];
        if (const auto binary = constantValue(net)) net = constant(*binary);
        data.push_back(net);
      }
    }
    const bool rom = std::all_of(data.begin(), data.end(), [](auto* bit) { return bit->isConstant(); });
    auto* model = rom ? NLDB0::getOrCreateMemory({stride, bounds.size(), width, 1, 0})
        : NLDB0::getOrCreateTableSelect({stride, bounds.size(), width});
    Bits inputs = data;
    inputs.insert(inputs.end(), address.bits.begin(), address.bits.end());
    const auto cacheKey = std::make_pair(model, inputs);
    if (const auto found = tables_.find(cacheKey); found != tables_.end()) {
      value.bits = found->second;
      return value;
    }
    if (rom) {
      auto* output = origin(SNLBusNet::create(design_, stride - 1, 0));
      auto addressBits = address.bits;
      std::reverse(addressBits.begin(), addressBits.end());
      origin(SNLRTLPrimitives::createROM(design_, data, addressBits, output));
      value.bits.clear();
      for (size_t bit = stride; bit; --bit) value.bits.push_back(output->getBit(bit - 1));
      tables_.emplace(cacheKey, value.bits);
      return value;
    }
    auto* instance = origin(SNLInstance::create(design_, model));
    // Verilog export uses the shared parameterized module, not the canonical
    // model's name or default dimensions.
    for (const auto& [parameter, size] : std::vector<std::pair<std::string, size_t>>{
        {"WIDTH", stride}, {"DEPTH", bounds.size()}, {"ABITS", width}})
      SNLInstParameter::create(instance, model->getParameter(NLName(parameter)), std::to_string(size));
    for (size_t bit = 0; bit < data.size(); ++bit)
      instance->getInstTerm(NLDB0::getTableSelectData(model)->getBit(bit))->setNet(data[bit]);
    for (size_t bit = 0; bit < width; ++bit)
      instance->getInstTerm(NLDB0::getTableSelectAddress(model)->getBit(bit))->setNet(address.bits[width - 1 - bit]);
    auto* output = origin(SNLBusNet::create(design_, stride - 1, 0));
    value.bits.clear();
    for (size_t bit = stride; bit; --bit) {
      auto* net = output->getBit(bit - 1);
      instance->getInstTerm(NLDB0::getTableSelectOutput(model)->getBit(bit - 1))->setNet(net);
      value.bits.push_back(net);
    }
    tables_.emplace(cacheKey, value.bits);
    return value;
  }

  bool isSignalSelection(const Expr& expr) const {
    const auto* root = &expr;
    while (root->kind == Expr::Kind::Selected || root->kind == Expr::Kind::Indexed)
      root = root->left.get();
    if (root->kind != Expr::Kind::Name) return false;
    auto name = key(*root);
    if (const auto alias = aliases_.find(name); alias != aliases_.end())
      name = alias->second.name;
    const auto object = objects_.find(name);
    return object != objects_.end() && !object->second.variable && !object->second.constant;
  }

  Value readSelected(const Expr& expr, const State& state) {
    if (expr.kind == Expr::Kind::Selected) {
      if (memories_.contains(memoryObjectName(expr))) return readObject(memoryObjectName(expr), state);
      std::vector<std::string> fields;
      const auto* root = &expr;
      while (root->kind == Expr::Kind::Selected) { fields.push_back(key(*root)); root = root->left.get(); }
      if (root->kind == Expr::Kind::Name && objects_.contains(key(*root)) && !objects_.at(key(*root)).variable) {
        auto selected = selection(key(*root));
        for (auto it = fields.rbegin(); it != fields.rend(); ++it) field(selected, *it);
        if (selected.shape.fields.empty()) {
          const auto& bits = objects_.at(selected.name).value.bits;
          return {selected.shape, Bits(bits.begin()+selected.offset, bits.begin()+selected.offset+selected.shape.size())};
        }
      }
    }
    if (expr.kind == Expr::Kind::Name) {
      if (!objects_.contains(key(expr))) {
        if (sharedMemories_.contains(key(expr)))
          fail("shared RAM read requires a supported clocked port: " + key(expr));
        fail("no declaration for object: " + key(expr));
      }
      return readObject(key(expr), state);
    }
    if (expr.kind == Expr::Kind::Selected) {
      auto value = readSelected(*expr.left, state);
      Selection selected{"", value.shape, 0};
      field(selected, key(expr));
      return {selected.shape, Bits(value.bits.begin() + selected.offset,
          value.bits.begin() + selected.offset + selected.shape.size())};
    }
    if (expr.kind != Expr::Kind::Indexed) fail("indexed prefix must name an object");
    const auto memoryName = memoryObjectName(*expr.left);
    if (memories_.contains(memoryName) &&
        !sliceRange(*expr.right, objects_.at(memoryName).value.shape.ranges.front()))
      return readMemory(memoryName, *expr.right, state);
    return readIndex(readSelected(*expr.left, state), *expr.right, state);
  }

  Shape concatenatedAggregateShape(const Expr& aggregate, const Shape& context) {
    if (context.types.back() != "bit" && context.types.back() != "std_logic")
      fail("concatenated aggregate requires a logic element type");
    Range bounds{0, int64_t(aggregate.elements.size()) - 1, true};
    if (aggregate.elements.empty()) fail("empty concatenated aggregate");
    if (aggregate.elements.front()->kind == Expr::Kind::Association) {
      int64_t low = INT64_MAX, high = INT64_MIN;
      const auto add = [&](const auto& self, const Expr& choice) -> void {
        if (choice.kind == Expr::Kind::Aggregate) { for (const auto& item : choice.elements) self(self, *item); return; }
        if (choice.kind == Expr::Kind::Name && key(choice) == "others")
          fail("concatenated aggregate cannot infer bounds from others");
        const auto first = choice.kind == Expr::Kind::Range ? integer(*choice.left) : integer(choice);
        const auto last = choice.kind == Expr::Kind::Range ? integer(*choice.right) : first;
        low = std::min(low, std::min(first, last)); high = std::max(high, std::max(first, last));
      };
      for (const auto& item : aggregate.elements) {
        if (item->kind != Expr::Kind::Association) fail("mixed concatenated aggregate associations");
        add(add, *item->left);
      }
      bounds = {low, high, true};
      const auto& choice = *aggregate.elements.front()->left;
      if (aggregate.elements.size() == 1 && choice.kind == Expr::Kind::Range)
        bounds = {integer(*choice.left), integer(*choice.right), choice.text == "to"};
    }
    if (std::min(bounds.left, bounds.right) < 0 || std::max(bounds.left, bounds.right) > INT32_MAX || !bounds.size())
      fail("invalid concatenated aggregate bounds");
    auto result = vectorShape(bounds.size(), context.types.back());
    if (numericVectorType(context.types.front())) result.types.front() = context.types.front();
    result.ranges.front() = bounds;
    return result;
  }

  Value concatenateVectorArray(const Expr& expr, const State& state, const Shape& array, size_t usedWidth) {
    auto element = array;
    element.removeOuterType();
    element.ranges.erase(element.ranges.begin());
    size_t elements = 0;
    const auto operand = [&](const Expr& item) {
      // A chain needs overload resolution for its intermediate results, which
      // can have either the array type or the vector element type.
      if (item.kind == Expr::Kind::Binary && item.text == "&")
        fail("nested concatenation in a vector array requires an explicitly typed operand");
      const bool contextual = item.kind == Expr::Kind::Aggregate || item.kind == Expr::Kind::StringLiteral ||
          item.kind == Expr::Kind::BitStringLiteral;
      auto value = expression(item, state, contextual ? &element : nullptr, usedWidth);
      if (compatible(value.shape, element)) {
        ++elements;
      } else {
        if (value.shape.ranges.size() != array.ranges.size()) fail("concatenation operand type/length mismatch");
        auto operandType = array;
        // An array operand may have different outer bounds and length. Its
        // nominal type and its element subtype still need to match.
        const auto& bounds = value.shape.ranges.front();
        operandType.ranges.front() = bounds;
        if (bounds.indexEnumeration != array.ranges.front().indexEnumeration ||
            !compatible(value.shape, operandType)) fail("concatenation operand type/length mismatch");
        elements += bounds.size();
      }
      return std::move(value.bits);
    };
    auto bits = operand(*expr.left);
    auto right = operand(*expr.right);
    if (elements != array.ranges.front().size()) fail("assignment or expression type/length mismatch");
    bits.insert(bits.end(), right.begin(), right.end());
    return {array, std::move(bits)};
  }

  std::optional<std::string> matchLiteral(const Expr& expression) {
    if (expression.kind != Expr::Kind::StringLiteral && expression.kind != Expr::Kind::CharacterLiteral &&
        expression.kind != Expr::Kind::BitStringLiteral) return std::nullopt;
    std::string result;
    for (size_t i = 1; i + 1 < expression.text.size(); ++i) {
      const char c = std::toupper(static_cast<unsigned char>(expression.text[i]));
      if (expression.kind == Expr::Kind::BitStringLiteral) {
        if (c == '_') continue;
        const unsigned width = expression.canonical == "x" ? 4 : expression.canonical == "o" ? 3 : 1;
        if (std::string("UXZWLH-").find(c) != std::string::npos)
          result.append(width, c == 'L' ? '0' : c == 'H' ? '1' : c);
        else {
          const int digit = c >= '0' && c <= '9' ? c-'0' : c >= 'A' && c <= 'F' ? c-'A'+10 : -1;
          if (digit < 0 || digit >= (1 << width)) fail("invalid matching bit-string digit");
          for (unsigned bit = width; bit; --bit) result += (digit >> (bit-1)) & 1 ? '1' : '0';
        }
      } else {
        if (std::string("UX01ZWLH-").find(c) == std::string::npos) fail("std_match requires logic literals");
        result += c == 'L' ? '0' : c == 'H' ? '1' : c;
      }
    }
    return result;
  }

  Value standardMatch(const Expr& call, const State& state) {
    if (!numericVisible("std_match") || objects_.contains("std_match") || integers_.contains("std_match"))
      fail("unsupported or invisible std_match function");
    if (call.elements.size() != 2) fail("std_match requires two arguments");
    const Expr* arguments[2]{};
    bool named = false;
    for (size_t i = 0; i < 2; ++i) {
      const auto* argument = call.elements[i].get();
      size_t position = i;
      if (argument->kind == Expr::Kind::Association) {
        named = true;
        if (argument->left->kind != Expr::Kind::Name ||
            (key(*argument->left) != "l" && key(*argument->left) != "r")) fail("invalid std_match formal name");
        position = key(*argument->left) == "l" ? 0 : 1;
        argument = argument->right.get();
      } else if (named) fail("positional std_match argument follows a named argument");
      if (arguments[position]) fail("duplicate std_match argument");
      arguments[position] = argument;
    }
    const auto left = matchLiteral(*arguments[0]), right = matchLiteral(*arguments[1]);
    auto* matches = constant(true);
    if (left && right) {
      if ((arguments[0]->kind == Expr::Kind::CharacterLiteral) != (arguments[1]->kind == Expr::Kind::CharacterLiteral))
        fail("std_match operand type mismatch");
      if (arguments[0]->kind != Expr::Kind::CharacterLiteral)
        fail("ambiguous std_match vector literals require a typed operand");
      if (left->empty() || left->size() != right->size()) matches = constant(false);
      else for (size_t i = 0; i < left->size(); ++i) {
        const char a = (*left)[i], b = (*right)[i];
        if (a != '-' && b != '-' && !((a == '0' || a == '1') && a == b)) matches = constant(false);
      }
    } else {
      if (!left && !right) fail("std_match currently requires a literal pattern");
      const auto& pattern = left ? *left : *right;
      const auto& literal = *arguments[left ? 0 : 1];
      const auto value = expression(*arguments[left ? 1 : 0], state);
      const auto& type = value.shape;
      const bool scalar = type.types == std::vector<std::string>{"std_logic"} && type.ranges.empty();
      const bool vector = type.ranges.size() == 1 && (type.types.front() == "std_logic_vector" ||
          type.types.front() == "unsigned" || type.types.front() == "signed");
      if ((!scalar && !vector) || scalar != (literal.kind == Expr::Kind::CharacterLiteral)) fail("std_match operand type mismatch");
      if (pattern.empty() || pattern.size() != value.bits.size()) matches = constant(false);
      else for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '-') continue;
        if (pattern[i] != '0' && pattern[i] != '1') {
          if (std::all_of(value.bits.begin(), value.bits.end(), [](auto* bit) { return bit->isConstant(); })) {
            matches = constant(false); continue;
          }
          fail("dynamic std_match requires a binary/don't-care pattern");
        }
        auto* bit = value.bits[i];
        if (bit->isConstantX() || bit->isConstantZ()) matches = constant(false);
        else matches = gate("and", matches, pattern[i] == '1' ? bit : gate("not", bit));
      }
    }
    return {{{"boolean"}, {}}, {matches}};
  }

  static bool logicConversionName(const std::string& name) {
    return name == "to_bit" || name == "to_stdulogic" || name == "to_bitvector" ||
        name == "to_stdlogicvector" || name == "to_stdulogicvector";
  }

  Value convStdLogicVector(const Expr& call, const State& state) {
    const auto name = key(*call.left);
    if (!arithVisible(name) || objects_.contains(name) || integers_.contains(name) ||
        booleans_.contains(name) || strings_.contains(name) || subtypes_.contains(name))
      fail("unsupported or invisible function: " + name);
    if (call.elements.size() != 2) fail("conv_std_logic_vector requires ARG and SIZE");
    const Expr* arguments[2]{};
    bool named = false;
    for (size_t i = 0; i < call.elements.size(); ++i) {
      const auto* actual = call.elements[i].get();
      auto position = i;
      if (actual->kind == Expr::Kind::Association) {
        named = true;
        const auto formal = key(*actual->left);
        if (formal == "arg") position = 0;
        else if (formal == "size") position = 1;
        else fail("invalid conv_std_logic_vector formal: " + formal);
        actual = actual->right.get();
      } else if (named) fail("positional conv_std_logic_vector argument follows a named argument");
      if (arguments[position]) fail("duplicate conv_std_logic_vector argument");
      arguments[position] = actual;
    }
    const auto width = integer(*arguments[1]);
    if (width < 1 || width > 65536) fail("conv_std_logic_vector requires a supported positive size");
    const auto& argument = *arguments[0];
    if (isStatic(argument)) {
      const auto value = integer(argument);
      if (value < INT32_MIN || value > INT32_MAX) fail("conv_std_logic_vector argument exceeds integer range");
    }
    const auto value = expression(argument, state);
    if (!value.shape.integerWidth) fail("conv_std_logic_vector requires an integer argument");
    return {vectorShape(width), integerBits(value, width)};
  }

  Value logicConversion(const Expr& call, const State& state) {
    const auto name = key(*call.left);
    if (!logicVisible(name) || objects_.contains(name) || integers_.contains(name) || booleans_.contains(name) ||
        strings_.contains(name) || subtypes_.contains(name)) fail("unsupported or invisible logic conversion: " + name);
    const bool toBit = name == "to_bit" || name == "to_bitvector";
    const bool vector = name != "to_bit" && name != "to_stdulogic";
    const Expr* source = nullptr;
    const Expr* xmap = nullptr;
    std::string sourceFormal;
    bool named = false;
    size_t position = 0;
    const auto argument = [&](const Expr& actual) {
      const Expr* value = &actual;
      size_t destination = position++;
      if (actual.kind == Expr::Kind::Association) {
        named = true;
        if (actual.left->kind != Expr::Kind::Name) fail("logic conversion formal must be a name");
        const auto formal = key(*actual.left);
        if (formal == "xmap" && toBit) destination = 1;
        else if (formal == (toBit ? "s" : "b") || (!toBit && vector && formal == "s")) {
          destination = 0;
          sourceFormal = formal;
        } else fail("unknown logic conversion formal: " + formal);
        value = actual.right.get();
      } else if (named) fail("positional logic conversion argument follows a named argument");
      if (!destination) {
        if (source) fail("duplicate logic conversion argument");
        source = value;
      } else if (destination == 1 && toBit) {
        if (xmap) fail("duplicate logic conversion xmap");
        xmap = value;
      } else fail("too many logic conversion arguments");
    };
    if (call.kind == Expr::Kind::Indexed) argument(*call.right);
    else for (const auto& actual : call.elements) argument(*actual);
    if (!source) fail("missing logic conversion argument");
    const Shape bitType{{"bit"}, {}};
    const Shape logicType{{"std_logic"}, {}};
    const auto fallback = xmap ? std::optional<Value>{expression(*xmap, state, &bitType)} : std::nullopt;
    const auto unknownBit = [&] { return fallback ? fallback->bits.front() : constant(false); };
    const auto conversionShape = [](size_t width, const std::string& scalar = "std_logic") {
      return Shape{{scalar == "bit" ? "bit_vector" : "std_logic_vector", scalar},
          {{int64_t(width)-1, 0, false}}};
    };
    Value operand;
    const auto literal = matchLiteral(*source);
    if (toBit && literal) {
      if (vector == (source->kind == Expr::Kind::CharacterLiteral)) fail("logic conversion scalar/vector mismatch");
      operand.shape = vector ? conversionShape(literal->size()) : logicType;
      // Fold all IEEE literal states here without inventing runtime net values.
      for (char digit : *literal) operand.bits.push_back(digit == '0' || digit == '1' ?
          constant(digit == '1') : unknownBit());
    } else {
      std::optional<Shape> context;
      if (!vector) context = toBit ? logicType : bitType;
      else if (literal) {
        if (sourceFormal.empty()) fail("ambiguous vector conversion literal requires a typed operand");
        context = conversionShape(literal->size(), sourceFormal == "b" ? "bit" : "std_logic");
      }
      operand = expression(*source, state, context ? &*context : nullptr);
      const auto& type = operand.shape;
      const auto scalar = type.types.back();
      if (type.integerWidth || type.enumeration || !type.fields.empty() || !type.declarations.empty() ||
          type.ranges.size() != size_t(vector) ||
          (toBit ? scalar != "std_logic" : scalar != "bit" && (!vector || scalar != "std_logic")) ||
          (vector && type.types.front() != "bit_vector" && type.types.front() != "std_logic_vector"))
        fail("logic conversion operand type mismatch");
      if ((!sourceFormal.empty() && !toBit) &&
          ((sourceFormal == "b") != (scalar == "bit"))) fail("logic conversion formal type mismatch");
      if (toBit) for (auto*& bit : operand.bits)
        if (bit->isConstantX() || bit->isConstantZ()) bit = unknownBit();
    }
    operand.shape = vector ? conversionShape(operand.bits.size(), toBit ? "bit" : "std_logic") :
        toBit ? bitType : logicType;
    return operand;
  }

  // usedWidth limits construction, not the VHDL result subtype. Unused high
  // positions are placeholders and must never escape the consuming operation.
  Value expression(const Expr& expr, const State& state, const Shape* expected = nullptr,
      size_t usedWidth = maximumHardwareBits, bool triStateDriver = false) {
    DiagnosticScope location(expr.span);
    if (expected && expected->ranges.empty() && expected->enumeration == &standardCharacter()) {
      if (const auto ordinal = characterOrdinal(expr)) return number(*ordinal, *expected);
    }
    Value value;
    Shape inferred;
    if ((expr.kind == Expr::Kind::Indexed || expr.kind == Expr::Kind::Call) && expr.left->kind == Expr::Kind::Name &&
        logicConversionName(key(*expr.left)) && !functions_.contains(key(*expr.left))) {
      value = logicConversion(expr, state);
    } else if (initializerContext_ && expr.kind == Expr::Kind::Indexed && expr.left->kind == Expr::Kind::Name &&
        key(*expr.left) == "endfile" && !functions_.contains("endfile")) {
      if (!textio_ || expr.right->kind != Expr::Kind::Name || !files_.contains(key(*expr.right)))
        fail("endfile requires a visible text file");
      auto& file = *files_.at(key(*expr.right));
      const bool end = file.peek() == std::char_traits<char>::eof();
      if (file.bad()) fail("failed reading initialization file");
      value = {{{"boolean"}, {}}, {constant(end)}};
    } else if (expr.kind == Expr::Kind::Indexed && expr.left->kind == Expr::Kind::Attribute &&
        (key(*expr.left) == "pos" || key(*expr.left) == "val")) {
      const auto& prefix = *expr.left->left;
      if (prefix.kind != Expr::Kind::Name || !enumerations_.contains(key(prefix)))
        fail("pos/val prefix must name a visible enumeration type");
      auto* enumeration = enumerations_.at(key(prefix));
      if (libraryContext_.precedes(prefix.span.start.offset, enumeration->span.start.offset))
        fail("enumeration attribute used before its declaration");
      const Shape type{{key(prefix)}, {}, 0, {}, enumeration};
      if (key(*expr.left) == "pos") {
        value = expression(*expr.right, state, &type);
        value.shape = {{"integer"}, {}, value.bits.size()};
      } else {
        auto ordinal = expression(*expr.right, state);
        if (!ordinal.shape.integerWidth) fail("enumeration val requires an integer argument");
        bool known = true;
        uint64_t number = 0;
        for (auto* bit : ordinal.bits) {
          const auto binary = constantValue(bit);
          if (!binary) { known = false; break; }
          number = number * 2 + *binary;
        }
        value.shape = type;
        value.bits = resize(ordinal.bits, type.size());
        if (known) {
          if (number >= enumeration->literals.size()) fail("enumeration val argument is out of range");
        } else {
          const auto width = std::max<size_t>(32, ordinal.bits.size());
          const auto bits = integerBits(ordinal, width);
          auto* valid = compareBits(bits, this->number(enumeration->literals.size(), {{"integer"}, {}, width}).bits,
              "<", ordinal.shape.signedInteger);
          if (ordinal.shape.signedInteger) valid = gate("and", valid, gate("not", bits.front()));
          value.bits = mux(valid, value.bits, Bits(type.size(), logicLiteral('X', {{"std_logic"}, {}})));
        }
      }
    } else     if (expr.kind == Expr::Kind::Name && enumLiterals_.contains(key(expr))) {
      const auto& candidates = enumLiterals_.at(key(expr));
      const Value* selected = nullptr;
      for (const auto& candidate : candidates) {
        if (expected && candidate.shape.enumeration != expected->enumeration) continue;
        if (selected) fail("ambiguous enumeration literal: " + key(expr));
        selected = &candidate;
      }
      if (!selected) fail("enumeration literal type mismatch");
      value = *selected;
    } else if ((expr.kind == Expr::Kind::Indexed || expr.kind == Expr::Kind::Call) &&
        expr.left->kind == Expr::Kind::Name && key(*expr.left) == "is_x" &&
        !functions_.contains("is_x")) {
      if (!logicVisible("is_x") || objects_.contains("is_x") || integers_.contains("is_x") || booleans_.contains("is_x"))
        fail("unsupported or invisible is_x function");
      const Expr* argument = expr.kind == Expr::Kind::Indexed ? expr.right.get() : nullptr;
      if (expr.kind == Expr::Kind::Call) {
        if (expr.elements.size() != 1) fail("is_x requires exactly one argument");
        argument = expr.elements.front().get();
        if (argument->kind == Expr::Kind::Association) {
          if (argument->left->kind != Expr::Kind::Name || key(*argument->left) != "s")
            fail("unsupported is_x formal name");
          argument = argument->right.get();
        }
      }
      auto operand = expression(*argument, state);
      if (!operand.shape.fields.empty() || operand.shape.integerWidth || operand.shape.enumeration ||
          operand.shape.ranges.size() > 1 || operand.shape.types.back() != "std_logic")
        fail("is_x requires a logic scalar or vector");
      bool unknown = false;
      const bool staticValue = std::all_of(operand.bits.begin(), operand.bits.end(), [](auto* bit) {
        return bit->isConstant();
      });
      if (staticValue) unknown = std::any_of(operand.bits.begin(), operand.bits.end(), [](auto* bit) {
        return bit->isConstantX() || bit->isConstantZ();
      });
      // Match synthesis: dynamic metavalue detection is simulation metadata.
      // Static operands still use the IEEE function's constant result.
      value = {{{"boolean"}, {}}, {constant(unknown)}};
    } else if (expr.kind == Expr::Kind::Indexed && expr.left->kind == Expr::Kind::Name &&
        !objects_.contains(key(*expr.left)) && !integers_.contains(key(*expr.left)) &&
        !booleans_.contains(key(*expr.left)) && !functions_.contains(key(*expr.left)) &&
        (subtypes_.contains(key(*expr.left)) || enumerations_.contains(key(*expr.left)) ||
         records_.contains(key(*expr.left)) || arrays_.contains(key(*expr.left)) ||
         key(*expr.left) == "std_logic" || key(*expr.left) == "std_ulogic" ||
         key(*expr.left) == "bit" || key(*expr.left) == "boolean" ||
         key(*expr.left) == "std_logic_vector" || key(*expr.left) == "std_ulogic_vector" ||
         key(*expr.left) == "bit_vector" || key(*expr.left) == "unsigned" || key(*expr.left) == "signed")) {
      const auto& prefix = *expr.left;
      vhdl::TypeMark mark{{prefix.text, prefix.canonical, prefix.span}, std::nullopt};
      const auto resolved = resolveSubtype(mark);
      const auto name = key(resolved.name);
      const bool vector = logicVectorType(name);
      if (vector) {
        // Resolve visibility and nominal identity through the same path as declarations.
        // An unconstrained conversion takes its bounds from the operand.
        if (!resolved.constraint) mark.constraint = vhdl::DiscreteRange{0, 0, true};
        auto target = shape(mark);
        value = expression(*expr.right, state, nullptr, usedWidth);
        const auto source = value.shape.types.front();
        const bool logicVector = target.types.back() == "std_logic" &&
            (source == "std_logic_vector" || numericVectorType(source));
        if (value.shape.ranges.size() != 1 || (!logicVector && value.shape.types != target.types) ||
            !value.shape.declarations.empty()) fail("unsupported vector conversion operand");
        if (!resolved.constraint) {
          target.ranges = value.shape.ranges;
          target.dynamicBounds = value.shape.dynamicBounds;
        }
        if (target.size() != value.bits.size()) fail("vector conversion length mismatch");
        value.shape = std::move(target);
      } else {
        const auto target = shape(mark);
        // Scalar enumerations and their subtypes preserve both value and nominal type.
        // Context also resolves character literals and overloaded enumeration literals.
        value = expression(*expr.right, state, &target, usedWidth);
      }
    } else if (isStatic(expr)) {
      const auto result = scalar(expr);
      const Shape type = result.boolean ? Shape{{"boolean"}, {}} :
          expected ? *expected : Shape{{"integer"}, {}, 32, {}, nullptr, {}, true};
      if (!result.boolean && !type.integerWidth && !(unsigned_ && type.types.front() == "std_logic_vector"))
        fail("integer literal is incompatible with target");
      value = number(result.value, type);
    } else if ((expr.kind == Expr::Kind::Name && functions_.contains(key(expr)) && !objects_.contains(key(expr))) ||
               ((expr.kind == Expr::Kind::Indexed || expr.kind == Expr::Kind::Call) &&
                expr.left->kind == Expr::Kind::Name && functions_.contains(key(*expr.left)) &&
                (!objects_.contains(key(*expr.left)) || enumLiterals_.contains(key(*expr.left))) && !integers_.contains(key(*expr.left)) &&
                !booleans_.contains(key(*expr.left)))) {
      value = callRuntime(expr, state);
    } else if (const auto* argument = convIntegerArgument(expr)) {
      value = expression(*argument, state, nullptr, usedWidth);
      if (!value.shape.integerWidth) {
        const auto& type = value.shape.types.front();
        const bool legacyVector = type == "std_logic_vector" && unsigned_;
        if ((!legacyVector && type != arithUnsigned) || value.shape.ranges.size() != 1 ||
            value.bits.empty() || value.bits.size() > 31)
          fail("unsupported conv_integer argument");
        if (type == arithUnsigned && std::any_of(value.bits.begin(), value.bits.end(),
            [](auto* bit) { return bit->isConstantX() || bit->isConstantZ(); }))
          fail("explicit X/Z operands in conv_integer are unsupported");
        value.shape = {{"integer"}, {}, value.bits.size()};
      }
    } else if (expr.kind == Expr::Kind::Name) {
      const auto name = key(expr);
      if (!objects_.contains(name)) fail("no declaration for object: " + name);
      value = readObject(name, state);
      for (auto* bit : value.bits) readBit(bit);
    } else if (expr.kind == Expr::Kind::Selected) {
      value = readSelected(expr, state);
      for (auto* bit : value.bits) readBit(bit);
    } else if (expected && !expected->fields.empty() && expected->ranges.empty() &&
               (expr.kind == Expr::Kind::Aggregate || expr.kind == Expr::Kind::Others)) {
      value.shape = *expected;
      std::vector<const Expr*> actuals(expected->fields.size(), nullptr);
      if (expr.kind == Expr::Kind::Others) {
        std::fill(actuals.begin(), actuals.end(), expr.left.get());
      } else {
        size_t position = 0;
        bool named = false, others = false;
        for (const auto& element : expr.elements) {
          if (others) fail("others must be the final record aggregate association");
          if (element->kind != Expr::Kind::Association) {
            if (named) fail("positional record element follows named association");
            if (position >= actuals.size()) fail("too many record aggregate fields");
            actuals[position++] = element.get();
            continue;
          }
          named = true;
          const auto& choice = *element->left;
          if (choice.kind == Expr::Kind::Name && key(choice) == "others") {
            others = true;
            for (auto& actual : actuals) if (!actual) actual = element->right.get();
            continue;
          }
          const auto place = [&](const Expr& field) {
            if (field.kind != Expr::Kind::Name) fail("record association must name a field");
            size_t destination = 0;
            while (destination < expected->fields.size() && expected->fields[destination].first != key(field)) ++destination;
            if (destination >= actuals.size() || actuals[destination]) fail("invalid or duplicate record association");
            actuals[destination] = element->right.get();
          };
          if (choice.kind == Expr::Kind::Aggregate) for (const auto& field : choice.elements) place(*field);
          else place(choice);
        }
      }
      for (size_t i = 0; i < actuals.size(); ++i) {
        if (!actuals[i]) fail("missing record aggregate field");
        auto element = expression(*actuals[i], state, expected->fields[i].second.get());
        value.bits.insert(value.bits.end(), element.bits.begin(), element.bits.end());
      }
    } else if (expr.kind == Expr::Kind::Call) {
      if (expr.left->kind == Expr::Kind::Name && key(*expr.left) == "std_match") {
        value = standardMatch(expr, state);
      } else if (expr.left->kind == Expr::Kind::Name && key(*expr.left) == "conv_std_logic_vector") {
        value = convStdLogicVector(expr, state);
      } else if (expr.left->kind == Expr::Kind::Name && key(*expr.left) == "sel_suv_f" &&
          expr.elements.size() == 3) {
        const auto condition = scalar(*expr.elements[0]);
        if (!condition.boolean) fail("sel_suv_f condition must be boolean");
        value = expression(*expr.elements[condition.value ? 1 : 2], state, expected, usedWidth);
      } else if (expr.left->kind == Expr::Kind::Name && key(*expr.left) == "resize" &&
          numericVisible(key(*expr.left)) && expr.elements.size() == 2) {
        if (objects_.contains("resize") || integers_.contains("resize") ||
            functions_.contains("resize")) fail("shadowed resize function");
        const auto width = integer(*expr.elements[1]);
        if (width < 1 || width > 65536) fail("resize requires a supported positive size");
        // Signed resize retains the original sign, including when narrowing.
        // Determine the subtype without constructing arithmetic first.
        auto operand = expression(*expr.elements[0], state, nullptr, 0);
        const auto type = operand.shape.types.front();
        if (operand.shape.ranges.size() != 1 || (type != "unsigned" && type != "signed"))
          fail("resize requires a signed or unsigned vector");
        const auto demand = !usedWidth ? size_t(0) : type == "signed" ? operand.bits.size() :
            std::min<size_t>(width, usedWidth);
        operand = expression(*expr.elements[0], state, nullptr, demand);
        value.shape = vectorShape(width);
        value.shape.types.front() = type;
        if (type == "signed") {
          auto* sign = operand.bits.front();
          value.bits = resize(std::move(operand.bits), width);
          if (size_t(width) > demand)
            std::fill(value.bits.begin(), value.bits.begin() + width - demand, sign);
          value.bits.front() = sign;
        } else value.bits = resize(std::move(operand.bits), width);
      } else if (expr.left->kind == Expr::Kind::Name && numericVisible(key(*expr.left)) && expr.elements.size() == 2 &&
          (key(*expr.left) == "shift_left" || key(*expr.left) == "shift_right" ||
           key(*expr.left) == "rotate_left" || key(*expr.left) == "rotate_right")) {
        const auto name = key(*expr.left);
        if (objects_.contains(name) || integers_.contains(name) || functions_.contains(name)) fail("shadowed numeric shift function");
        const bool staticCount = isStatic(*expr.elements[1]);
        const auto count = staticCount ? integer(*expr.elements[1]) : 0;
        if (count < 0 || count > INT32_MAX) fail("numeric shift count must be a natural value");
        value = expression(*expr.elements[0], state);
        if (value.shape.ranges.size() != 1 || (value.shape.types.front() != "unsigned" && value.shape.types.front() != "signed"))
          fail("numeric shift requires a signed or unsigned vector");
        const bool rotate = name == "rotate_left" || name == "rotate_right";
        const bool left = name == "shift_left" || name == "rotate_left";
        const size_t width = value.bits.size();
        if (!staticCount) {
          if (rotate) fail("numeric rotates currently require a static count");
          auto countValue = expression(*expr.elements[1], state);
          if (!countValue.shape.integerWidth || countValue.shape.signedInteger)
            fail("dynamic numeric shift count requires a nonnegative integer subtype");
          const NLDB0::ShiftSignature signature{width, countValue.bits.size(), !left,
              !left && value.shape.types.front() == "signed"};
          auto* model = NLDB0::getOrCreateShift(signature);
          auto* instance = origin(SNLInstance::create(design_, model));
          for (const auto& [parameter, size] : NLDB0::PrimitiveParameters{
              {"WIDTH", std::to_string(signature.width)},
              {"COUNT_WIDTH", std::to_string(signature.countWidth)},
              {"RIGHT", std::to_string(signature.right)},
              {"ARITHMETIC", std::to_string(signature.arithmetic)}})
            SNLInstParameter::create(instance, model->getParameter(NLName(parameter)), size);
          for (size_t bit = 0; bit < width; ++bit)
            instance->getInstTerm(NLDB0::getShiftData(model)->getBit(bit))->setNet(value.bits[width-1-bit]);
          for (size_t bit = 0; bit < countValue.bits.size(); ++bit)
            instance->getInstTerm(NLDB0::getShiftCount(model)->getBit(bit))->setNet(countValue.bits[countValue.bits.size()-1-bit]);
          auto* output = origin(SNLBusNet::create(design_, width-1, 0));
          value.bits.clear();
          for (size_t bit = width; bit; --bit) {
            auto* net = output->getBit(bit-1);
            instance->getInstTerm(NLDB0::getShiftOutput(model)->getBit(bit-1))->setNet(net);
            value.bits.push_back(net);
          }
        } else {
          const size_t amount = rotate ? size_t(count) % width : std::min(size_t(count), width);
          auto bits = value.bits;
          auto* fill = !rotate && !left && value.shape.types.front() == "signed" ? bits.front() : constant(false);
          for (size_t i = 0; i < width; ++i) {
            const auto source = left ? i + amount : i + width - amount;
            value.bits[i] = rotate ? bits[source % width] : left ?
                (source < width ? bits[source] : fill) : (i >= amount ? bits[i-amount] : fill);
          }
        }
        value.shape.ranges.front() = {int64_t(width-1), 0, false};
        value.shape.dynamicBounds = false;
      } else if (expr.left->kind == Expr::Kind::Name && numericVisible(key(*expr.left)) &&
          expr.elements.size() == 2 && (key(*expr.left) == "to_signed" || key(*expr.left) == "to_unsigned")) {
        const auto name = key(*expr.left);
        const bool signedResult = name == "to_signed";
        if (objects_.contains(name) || integers_.contains(name) || functions_.contains(name) ||
            arrayDeclarations_.contains(name) || integerTables_.contains(name))
          fail("shadowed " + name + " function");
        const auto width = integer(*expr.elements[1]);
        if (width < 1 || width > 65536) fail(name + " requires a supported positive size");
        value.shape = vectorShape(width);
        value.shape.types.front() = signedResult ? "signed" : "unsigned";
        if (isStatic(*expr.elements[0])) {
          const auto argument = integer(*expr.elements[0]);
          if (signedResult && (argument < INT32_MIN || argument > INT32_MAX))
            fail("to_signed argument exceeds integer range");
          if (!signedResult && (argument < 0 || argument > INT32_MAX))
            fail("to_unsigned requires a natural argument");
          for (size_t i = width; i; --i)
            value.bits.push_back(constant(i > 64 ? argument < 0 : ((uint64_t(argument) >> (i-1)) & 1)));
        } else {
          const auto argument = expression(*expr.elements[0], state);
          if (!argument.shape.integerWidth) fail(name + " requires an integer argument");
          value.bits = integerBits(argument, width);
          if (!signedResult && argument.shape.signedInteger) {
            auto* sign = argument.bits.front();
            // A negative actual violates the NATURAL formal's constraint.
            if (constantValue(sign) != false)
              value.bits = mux(sign, Bits(width, logicLiteral('X', {{"std_logic"}, {}})), value.bits);
          }
        }
      } else fail("unsupported or invisible function call");
    } else if (expr.kind == Expr::Kind::Indexed) {
      if (expr.left->kind == Expr::Kind::Name && key(*expr.left) == "to_integer") {
        if (!numericVisible("to_integer")) fail("to_integer requires numeric_std");
        value = expression(*expr.right, state);
        if (value.shape.ranges.size() != 1 ||
            value.shape.types.front() != "unsigned" || value.bits.size() > 31)
          fail("unsupported to_integer argument");
        value.shape = {{"integer"}, {}, value.bits.size()};
      } else if (sensitivity_ && isSignalSelection(*expr.left)) {
        // Check the final signal selection after applying all selectors.
        value = readSelected(expr, state);
      } else if (expr.left->kind != Expr::Kind::Name &&
          (expr.right->kind == Expr::Kind::Range || isStaticIndex(*expr.right))) {
        const auto prefix = expression(*expr.left, state, nullptr, 0);
        if (prefix.shape.dynamicBounds) fail("indexing runtime-dependent array bounds is unsupported");
        if (prefix.shape.ranges.empty()) fail("expression selection requires an array");
        const auto bounds = prefix.shape.ranges.front();
        if (!bounds.size()) fail("cannot index a null array");
        if (expr.right->kind == Expr::Kind::Range && (!isStaticIndex(*expr.right->left) || !isStaticIndex(*expr.right->right)))
          value = readDynamicSlice(expression(*expr.left, state), *expr.right, state);
        else {
          const auto slice = sliceRange(*expr.right, bounds);
          const auto last = slice ? slice->right : arrayIndex(*expr.right, bounds);
          const auto first = slice ? slice->left : last;
          const auto stride = prefix.shape.size() / bounds.size();
          const auto demand = prefix.bits.size() - std::min(bounds.position(first), bounds.position(last)) * stride;
          value = readIndex(expression(*expr.left, state, nullptr, usedWidth ? demand : 0), *expr.right, state);
        }
      } else value = readSelected(expr, state);
      for (auto* bit : value.bits) readBit(bit);
    } else if (expr.kind == Expr::Kind::Conditional) {
      const auto condition = conditionValue(expression(*expr.condition, state, nullptr, usedWidth ? maximumHardwareBits : 0));
      auto yes = expression(*expr.left, state, expected, usedWidth, triStateDriver);
      auto no = expression(*expr.right, state, &yes.shape, usedWidth, triStateDriver);
      if (!compatible(yes.shape, no.shape)) fail("conditional type mismatch");
      value.shape = yes.shape;
      const auto width = std::min(usedWidth, yes.bits.size());
      value.bits = resize(mux(condition.bits.front(), resize(yes.bits, width), resize(no.bits, width),
          triStateDriver), yes.bits.size());
    } else if (expr.kind == Expr::Kind::Aggregate) {
      if (!expected || expected->ranges.empty()) fail("array aggregate requires a constrained target");
      if (expected->dynamicBounds && std::any_of(expr.elements.begin(), expr.elements.end(),
          [](const auto& item) { return item->kind == Expr::Kind::Association; }))
        fail("named aggregate context has runtime-dependent bounds");
      value.shape = *expected;
      auto element = *expected;
      element.removeOuterType();
      element.ranges.erase(element.ranges.begin());
      std::map<const Expr*, std::pair<Range, Bits>> slices;
      if (expected->ranges.size() == 1) for (const auto& item : expr.elements) {
        if (item->kind != Expr::Kind::Association) continue;
        const auto& choice = *item->left;
        const auto selected = sliceRange(choice, expected->ranges.front());
        if (!selected) continue;
        const auto& rhs = *item->right;
        if (!arrayAggregateSlice(rhs, state, *expected)) continue;
        auto context = *expected;
        context.ranges.front() = *selected;
        slices.emplace(&rhs, std::make_pair(*selected, expression(rhs, state, &context).bits));
      }
      std::map<const Expr*, Bits> parts;
      const auto actuals = arrayAggregateElements(expr, expected->ranges.front());
      for (size_t i = 0; i < actuals.size(); ++i) {
        const auto* item = actuals[i];
        if (const auto found = slices.find(item); found != slices.end()) {
          const auto& bounds = expected->ranges.front();
          const auto index = bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i);
          const auto first = found->second.first.position(index) * element.size();
          value.bits.insert(value.bits.end(), found->second.second.begin() + first,
              found->second.second.begin() + first + element.size());
        } else {
          auto [part, inserted] = parts.try_emplace(item);
          if (inserted) part->second = expression(*item, state, &element).bits;
          value.bits.insert(value.bits.end(), part->second.begin(), part->second.end());
        }
      }
    } else if (expr.kind == Expr::Kind::CharacterLiteral || expr.kind == Expr::Kind::StringLiteral ||
               expr.kind == Expr::Kind::Others || expr.kind == Expr::Kind::BitStringLiteral) {
      if (!expected && expr.kind != Expr::Kind::Others) {
        inferred = expr.kind == Expr::Kind::CharacterLiteral ? Shape{{"std_logic"}, {}} :
            Shape{{"std_logic_vector", "std_logic"}, {{0, int64_t(vectorLiteralWidth(expr)) - 1, true}}};
        expected = &inferred;
      }
      if (!expected) fail("literal requires a constrained target type");
      value.shape = *expected;
      if (expr.kind == Expr::Kind::Others) {
        if (expected->ranges.empty()) fail("others aggregate requires an array target");
        auto element = *expected;
        element.ranges.erase(element.ranges.begin());
        element.removeOuterType();
        const auto bits = expression(*expr.left, state, &element).bits;
        for (size_t i = 0; i < expected->ranges.front().size(); ++i)
          value.bits.insert(value.bits.end(), bits.begin(), bits.end());
      } else {
        const bool scalar = expr.kind == Expr::Kind::CharacterLiteral;
        if ((scalar && !expected->ranges.empty()) || (!scalar && expected->ranges.size() != 1) ||
            (expected->types.back() != "bit" && expected->types.back() != "std_logic"))
          fail("literal type does not match target");
        for (size_t i = 1; i + 1 < expr.text.size(); ++i) {
          const auto c = expr.text[i];
          if (expr.kind == Expr::Kind::BitStringLiteral) {
            if (c == '_') continue;
            const int width = expr.canonical == "x" ? 4 : expr.canonical == "o" ? 3 : 1;
            if (std::string("UXZWLH-uxzwlh").find(c) != std::string::npos) {
              value.bits.insert(value.bits.end(), width, logicLiteral(c, *expected));
              continue;
            }
            const int digit = c >= '0' && c <= '9' ? c - '0' :
                std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
            if (digit < 0 || digit >= (1 << width)) fail("invalid bit string digit");
            for (int bit = width - 1; bit >= 0; --bit) value.bits.push_back(constant((digit >> bit) & 1));
          } else {
            value.bits.push_back(logicLiteral(c, *expected));
          }
        }
      }
    } else if (expr.kind == Expr::Kind::Unary && expr.text == "??") {
      auto operand = expression(*expr.left, state);
      if (operand.shape.types == std::vector<std::string>{"boolean"})
        fail("explicit condition conversion requires bit or std_ulogic");
      value = conditionValue(std::move(operand));
    } else if (expr.kind == Expr::Kind::Unary &&
        (expr.text == "and" || expr.text == "or" || expr.text == "nand" ||
         expr.text == "nor" || expr.text == "xor" || expr.text == "xnor")) {
      const auto operand = expression(*expr.left, state);
      if (operand.shape.ranges.size() != 1 || !operand.shape.fields.empty() ||
          operand.shape.enumeration || (operand.shape.types.back() != "bit" &&
          operand.shape.types.back() != "std_logic")) fail("reduction requires a logic vector");
      auto* result = operand.bits.size() == 1 ? operand.bits.front() :
          cachedGate(expr.text == "nand" ? "and" : expr.text == "nor" ? "or" :
              expr.text == "xnor" ? "xor" : expr.text, operand.bits);
      if (expr.text == "nand" || expr.text == "nor" || expr.text == "xnor") result = gate("not", result);
      value = {{{operand.shape.types.back()}, {}}, {result}};
    } else if (expr.kind == Expr::Kind::Unary) {
      value = expression(*expr.left, state, expr.text == "not" ? expected : nullptr, usedWidth);
      if (value.shape.integerWidth && expr.text != "not") {
        value.bits = integerBits(value, 32);
        value.shape.integerWidth = 32;
        value.shape.signedInteger = true;
      }
      if ((expr.text == "+" || expr.text == "-" || expr.text == "abs") &&
          (value.shape.integerWidth || value.shape.types.front() == "signed")) {
        for (auto* bit : value.bits) if (bit->isConstantX() || bit->isConstantZ())
          fail("explicit X/Z operands in arithmetic are unsupported");
        if (expr.text != "+" && usedWidth) {
          const auto negated = arithmeticBits(Bits(value.bits.size(), constant(false)), value.bits, ArithmeticKind::Subtract);
          value.bits = expr.text == "abs" ? mux(value.bits.front(), negated, value.bits) : negated;
        }
      } else {
        if (expr.text != "not" || value.shape.integerWidth || value.shape.enumeration || !value.shape.fields.empty())
          fail("unsupported hardware unary operator");
        const auto first = value.bits.size() - std::min(usedWidth, value.bits.size());
        const auto result = wordGate("not", Bits(value.bits.begin() + first, value.bits.end()));
        std::copy(result.begin(), result.end(), value.bits.begin() + first);
      }
      if (value.shape.ranges.size() == 1) {
        const auto& type = value.shape.types.front();
        const auto width = int64_t(value.bits.size());
        if (type == "std_logic_vector") value.shape.ranges.front() = {1, width, true};
        else if (numericVectorType(type)) value.shape.ranges.front() = {width - 1, 0, false};
      }
    } else if (expr.kind == Expr::Kind::Binary) {
      const bool ordering = expr.text == "<" || expr.text == "<=" || expr.text == ">" || expr.text == ">=";
      const bool comparison = expr.text == "=" || expr.text == "/=" || ordering;
      const bool arithmetic = expr.text == "+" || expr.text == "-";
      if (expr.text == "mod") {
        if (!isStatic(*expr.right)) fail("hardware mod currently requires a static positive power-of-two divisor");
        const auto divisor = integer(*expr.right);
        if (divisor < 1 || divisor > INT32_MAX || (uint64_t(divisor) & (uint64_t(divisor)-1)))
          fail("hardware mod currently requires a static positive power-of-two divisor");
        size_t width = 0;
        for (auto n = divisor; n > 1; n >>= 1) ++width;
        auto operand = expression(*expr.left, state, nullptr, std::min(width, usedWidth));
        if (!operand.shape.integerWidth) fail("hardware mod requires an integer dividend");
        for (auto* bit : operand.bits) if (bit->isConstantX() || bit->isConstantZ())
          fail("explicit X/Z operands in arithmetic are unsupported");
        value.shape = {{"integer"}, {}, 32};
        value.bits = resize(resize(std::move(operand.bits), width), 32);
      } else if (expr.text == "&" && expected && expected->ranges.size() == 2 &&
          expected->declarations.size() == 1 && expected->fields.empty() && !expected->enumeration &&
          (expected->types.back() == "std_logic" || expected->types.back() == "bit")) {
        value = concatenateVectorArray(expr, state, *expected, usedWidth);
      } else if (expr.text == "&") {
        const auto literal = [](const Expr& operand) {
          return operand.kind == Expr::Kind::Aggregate || operand.kind == Expr::Kind::CharacterLiteral ||
              operand.kind == Expr::Kind::StringLiteral || operand.kind == Expr::Kind::BitStringLiteral;
        };
        const auto* context = expected;
        std::optional<Shape> inferredContext, leftType, rightType;
        if (literal(*expr.left) && !literal(*expr.right)) inferredContext = expression(*expr.right, state, nullptr, 0).shape;
        else if (literal(*expr.right) && !literal(*expr.left)) inferredContext = expression(*expr.left, state, nullptr, 0).shape;
        if (inferredContext) context = &*inferredContext;
        const auto operandType = [&](const Expr& operand) -> std::optional<Shape> {
          if (!literal(operand) || !context) return std::nullopt;
          if (operand.kind == Expr::Kind::Aggregate) return concatenatedAggregateShape(operand, *context);
          auto type = expression(operand, state, nullptr, 0).shape;
          if (type.ranges.empty()) type.types = {context->types.back()};
          else {
            type.types.back() = context->types.back();
            type.types.front() = numericVectorType(context->types.front()) ?
                context->types.front() : context->types.back() == "bit" ? "bit_vector" : "std_logic_vector";
          }
          return type;
        };
        leftType = operandType(*expr.left); rightType = operandType(*expr.right);
        const auto rightShape = expression(*expr.right, state, rightType ? &*rightType : nullptr, 0).shape;
        auto left = expression(*expr.left, state, leftType ? &*leftType : nullptr,
            usedWidth > rightShape.size() ? usedWidth - rightShape.size() : 0);
        auto right = expression(*expr.right, state, rightType ? &*rightType : nullptr, usedWidth);
        if (left.shape.enumeration || right.shape.enumeration || !left.shape.fields.empty() || !right.shape.fields.empty() || left.shape.integerWidth || right.shape.integerWidth || left.shape.ranges.size() > 1 ||
            right.shape.ranges.size() > 1 || left.shape.types.back() != right.shape.types.back())
          fail("unsupported concatenation operands");
        value.bits = left.bits;
        value.bits.insert(value.bits.end(), right.bits.begin(), right.bits.end());
        const auto& scalar = left.shape.types.back();
        value.shape = {{scalar == "bit" ? "bit_vector" : "std_logic_vector", scalar},
            {{0, int64_t(value.bits.size()) - 1, true}}};
        const auto& leftName = left.shape.types.front();
        const auto& rightName = right.shape.types.front();
        if (numericVectorType(leftName) || numericVectorType(rightName)) {
          if (!left.shape.ranges.empty() && !right.shape.ranges.empty() && leftName != rightName)
            fail("concatenation operand type mismatch");
          value.shape.types.front() = numericVectorType(leftName) ? leftName : rightName;
        }
      } else {
        const bool numericOperation = (numeric_ || signed_) && (arithmetic || expr.text == "*" || comparison);
        const bool legacyArithmetic = arith_ && arithmetic;
        const auto operandDemand = comparison && usedWidth ? maximumHardwareBits : usedWidth;
        const auto staticIntegerOperand = [&](const Expr& operand) -> std::optional<int64_t> {
          if (!(legacyArithmetic || (numeric_ && numericOperation)) || !isStatic(operand)) return std::nullopt;
          const auto value = scalar(operand);
          return value.boolean ? std::nullopt : std::optional<int64_t>{value.value};
        };
        const auto leftInteger = staticIntegerOperand(*expr.left);
        const auto rightInteger = staticIntegerOperand(*expr.right);
        // Defer static scalar bits until the numeric vector's width/sign is known.
        // In particular, negative integers are valid signed overload operands.
        std::optional<Shape> leftContext;
        if ((expr.left->kind == Expr::Kind::Name && enumLiterals_.contains(key(*expr.left)) &&
            enumLiterals_.at(key(*expr.left)).size() > 1) || expr.left->kind == Expr::Kind::Aggregate ||
            expr.left->kind == Expr::Kind::Others || (comparison &&
            (expr.left->kind == Expr::Kind::StringLiteral || expr.left->kind == Expr::Kind::BitStringLiteral)))
          leftContext = expression(*expr.right, state, nullptr, 0).shape;
        const auto aggregateContext = [&](const Expr& operand, const Shape& type) -> Shape {
          if (type.ranges.size() == 1 && type.declarations.empty() && !type.enumeration && type.fields.empty()) {
            if (operand.kind == Expr::Kind::Others) fail("comparison aggregate others has no constrained context");
            if (operand.kind == Expr::Kind::Aggregate) return concatenatedAggregateShape(operand, type);
          }
          return type;
        };
        if (leftContext) *leftContext = aggregateContext(*expr.left, *leftContext);
        auto left = leftInteger ? Value{Shape{{"integer"}, {}, 32}, {}} :
            expression(*expr.left, state, leftContext ? &*leftContext :
                numericOperation || comparison || legacyArithmetic ? nullptr : expected, operandDemand);
        const bool leftArith = arithmetic && arithVectorType(left.shape.types.front());
        const bool leftNumeric = numeric_ &&
            (left.shape.types.front() == "unsigned" || left.shape.types.front() == "signed");
        const bool leftSigned = left.shape.types.front() == "signed" ||
            (signed_ && left.shape.types.front() == "std_logic_vector");
        const bool rightLiteral = expr.right->kind == Expr::Kind::StringLiteral ||
            expr.right->kind == Expr::Kind::BitStringLiteral || expr.right->kind == Expr::Kind::Others;
        std::optional<Shape> rightContext;
        if (comparison && (expr.right->kind == Expr::Kind::Aggregate || expr.right->kind == Expr::Kind::Others))
          rightContext = aggregateContext(*expr.right, left.shape);
        if (leftArith && (expr.left->kind == Expr::Kind::Aggregate ||
            rightLiteral || expr.right->kind == Expr::Kind::Aggregate))
          fail("std_logic_arith vector literals require an explicit type");
        auto right = rightInteger ? Value{Shape{{"integer"}, {}, 32}, {}} : expression(*expr.right, state,
            rightContext ? &*rightContext : ((leftNumeric || leftSigned || leftArith) && !rightLiteral) ||
            ((arithmetic || numericOperation || comparison) && (left.shape.integerWidth ||
                ((numeric_ || legacyArithmetic) && left.shape.types == std::vector<std::string>{"std_logic"}))) ?
                nullptr : &left.shape, operandDemand);
        const auto checkBinaryOperands = [&] {
          const auto nonbinary = [](SNLBitNet* bit) { return bit->isConstantX() || bit->isConstantZ(); };
          if (std::any_of(left.bits.begin(), left.bits.end(), nonbinary) ||
              std::any_of(right.bits.begin(), right.bits.end(), nonbinary))
            fail("explicit X/Z operands in arithmetic and comparisons are unsupported");
        };
        if (leftArith || (arithmetic && arithVectorType(right.shape.types.front()))) {
          checkBinaryOperands();
          return stdLogicArith(std::move(left), std::move(right), leftInteger, rightInteger,
              expr.text == "-" ? ArithmeticKind::Subtract : ArithmeticKind::Add, expected, usedWidth);
        }
        const bool rightNumeric = numeric_ &&
            (right.shape.types.front() == "unsigned" || right.shape.types.front() == "signed");
        if (leftNumeric && right.shape.integerWidth)
          right = numericIntegerOperand(std::move(right), rightInteger, left, comparison);
        else if (rightNumeric && left.shape.integerWidth)
          left = numericIntegerOperand(std::move(left), leftInteger, right, comparison);
        else {
          if (leftInteger) left = expression(*expr.left, state, numericOperation || comparison ? nullptr : expected, operandDemand);
          if (rightInteger) right = expression(*expr.right, state,
              ((leftNumeric || leftSigned) && !rightLiteral) ||
              ((arithmetic || comparison || expr.text == "*") && left.shape.integerWidth) ? nullptr : &left.shape, operandDemand);
        }
        if (arithmetic && numeric_) {
          const auto scalarOperand = [&](Value& scalar, const Value& vector) {
            if (scalar.shape.types != std::vector<std::string>{"std_logic"} || !scalar.shape.ranges.empty()) return;
            auto* bit = scalar.bits.front();
            scalar.shape = vector.shape;
            scalar.bits.assign(vector.bits.size(), constant(false));
            scalar.bits.back() = bit;
          };
          if (leftNumeric) scalarOperand(right, left);
          else if (rightNumeric) scalarOperand(left, right);
        }
        const bool logicEquality = comparison && !ordering && !left.shape.integerWidth &&
            left.shape.types.back() == "std_logic" &&
            (left.shape.types.front() == "std_logic" || left.shape.types.front() == "std_logic_vector");
        if (arithmetic || (comparison && !logicEquality) || expr.text == "*") checkBinaryOperands();
        const auto arithmeticKind = expr.text == "*" ? ArithmeticKind::Multiply :
            expr.text == "-" ? ArithmeticKind::Subtract : ArithmeticKind::Add;
        const bool unsignedOperands = numeric_ && left.shape.types.front() == "unsigned";
        const bool numericSigned = numeric_ && left.shape.types.front() == "signed";
        const bool signedOperands = numericSigned || (signed_ && left.shape.types.front() == "std_logic_vector");
        if (signedOperands && !numericSigned && unsigned_ && (arithmetic || comparison || expr.text == "*"))
          fail("ambiguous signed/unsigned vector operators");
        if (signedOperands && (arithmetic || comparison || expr.text == "*")) {
          if (right.shape.types.front() != left.shape.types.front()) fail("signed vector operand type mismatch");
          const auto width = expr.text == "*" ? left.bits.size() + right.bits.size() :
              std::max(left.bits.size(), right.bits.size());
          left.bits.insert(left.bits.begin(), width - left.bits.size(), left.bits.front());
          right.bits.insert(right.bits.begin(), width - right.bits.size(), right.bits.front());
          value.shape = vectorShape(width);
          value.shape.types.front() = left.shape.types.front();
          const auto hardwareWidth = comparison ? width : std::min(width, usedWidth);
          if (!comparison) {
            left.bits = resize(std::move(left.bits), hardwareWidth);
            right.bits = resize(std::move(right.bits), hardwareWidth);
          }
          if (comparison) {
            auto* result = usedWidth ? compareBits(left.bits, right.bits, expr.text, true) : constant(false);
            value = {{{"boolean"}, {}}, {result}};
          } else value.bits = arithmeticBits(left.bits, right.bits, arithmeticKind);
          if (!comparison) value.bits = resize(std::move(value.bits), width);
          if (expected && !compatible(value.shape, *expected)) fail("assignment or expression type/length mismatch");
          return value;
        }
        if (unsignedOperands && (arithmetic || comparison || expr.text == "*")) {
          if (right.shape.types.front() != "unsigned") fail("unsigned operand type mismatch");
          const auto width = expr.text == "*" ? left.bits.size() + right.bits.size() :
              std::max(left.bits.size(), right.bits.size());
          left.bits = resize(left.bits, width);
          right.bits = resize(right.bits, width);
          value.shape = vectorShape(width);
          value.shape.types.front() = "unsigned";
          const auto hardwareWidth = comparison ? width : std::min(width, usedWidth);
          if (!comparison) {
            left.bits = resize(std::move(left.bits), hardwareWidth);
            right.bits = resize(std::move(right.bits), hardwareWidth);
          }
          if (comparison) {
            auto* result = usedWidth ? compareBits(left.bits, right.bits, expr.text) : constant(false);
            value = {{{"boolean"}, {}}, {result}};
          } else value.bits = arithmeticBits(left.bits, right.bits, arithmeticKind);
          if (!comparison) value.bits = resize(std::move(value.bits), width);
          if (expected && !compatible(value.shape, *expected))
            fail("assignment or expression type/length mismatch");
          return value;
        }
        if (comparison && left.shape.integerWidth && right.shape.integerWidth) {
          const auto width = std::max(left.bits.size() + size_t(!left.shape.signedInteger),
              right.bits.size() + size_t(!right.shape.signedInteger));
          left.bits = integerBits(left, width);
          right.bits = integerBits(right, width);
        }
        if (!compatible(left.shape, right.shape)) fail("binary operand type mismatch");
        if ((left.shape.enumeration || right.shape.enumeration) && !comparison)
          fail("enumeration operators currently support only equality and inequality");
        if (comparison) {
          // For equal-length binary std_logic_vectors, predefined
          // lexicographic ordering is equivalent to an unsigned comparison.
          const bool logicVector = left.shape.types.front() == "std_logic_vector" &&
              left.shape.ranges.size() == 1;
          if (ordering && !left.shape.integerWidth && !left.shape.enumeration && !logicVector)
            fail("ordering requires numeric vectors or hardware integers");
          auto* result = usedWidth ? compareBits(left.bits, right.bits, expr.text, left.shape.integerWidth != 0) : constant(false);
          value = {{{"boolean"}, {}}, {result}};
        } else if (arithmetic || (expr.text == "*" && left.shape.integerWidth)) {
          if (!left.shape.integerWidth && !(unsigned_ && left.shape.types.front() == "std_logic_vector"))
            fail("arithmetic requires integer or std_logic_unsigned operands");
          value.shape = left.shape;
          const auto resultWidth = left.shape.integerWidth ?
              (expected && expected->integerWidth ? expected->integerWidth : size_t(32)) : left.bits.size();
          if (left.shape.integerWidth) { value.shape.integerWidth = resultWidth; value.shape.signedInteger = true; }
          const auto width = std::min(usedWidth, resultWidth);
          value.bits = resize(arithmeticBits(integerBits(left, width),
              integerBits(right, width), arithmeticKind), resultWidth);
        } else {
          if (left.shape.ranges.size() > 1 || left.shape.integerWidth || !left.shape.fields.empty())
            fail("bitwise operators require scalar logic, boolean or logic vectors");
          value.shape = left.shape;
          value.bits = Bits(left.bits.size(), constant(false));
          const auto first = left.bits.size() - std::min(usedWidth, left.bits.size());
          const auto result = wordGate(expr.text, Bits(left.bits.begin() + first, left.bits.end()),
              Bits(right.bits.begin() + first, right.bits.end()));
          std::copy(result.begin(), result.end(), value.bits.begin() + first);
          if (!value.shape.ranges.empty()) {
            const auto& type = value.shape.types.front();
            const auto width = int64_t(value.bits.size());
            if (type == "std_logic_vector") value.shape.ranges.front() = {1, width, true};
            else if (numericVectorType(type)) value.shape.ranges.front() = {width - 1, 0, false};
          }
        }
      }
    } else fail("unsupported RTL expression");
    if (expected && expected->integerWidth && value.shape.integerWidth) {
      value.bits = integerBits(value, expected->integerWidth);
      value.shape = *expected;
    }
    if (value.bits.size() != value.shape.size() || (expected && !compatible(value.shape, *expected)))
      fail("assignment or expression type/length mismatch");
    return value;
  }

  void checkInitialValues() {
    std::map<SNLBitNet*, std::optional<bool>> values;
    std::set<SNLBitNet*> visiting;
    std::function<std::optional<bool>(SNLBitNet*)> evaluate = [&](SNLBitNet* net) -> std::optional<bool> {
      if (!net) return std::nullopt;
      if (auto value = constantValue(net)) return value;
      if (const auto found = values.find(net); found != values.end()) return found->second;
      if (initializedFlops_.contains(net)) return constantValue(initialValues_.at(net));
      if (!visiting.insert(net).second) return std::nullopt;
      SNLInstTerm* output = nullptr;
      for (auto* term : net->getInstTerms()) if (term->getDirection() == SNLTerm::Direction::Output) {
        if (output) { visiting.erase(net); return std::nullopt; }
        output = term;
      }
      std::optional<bool> result;
      if (output) {
        auto* instance = output->getInstance();
        auto* model = instance->getModel();
        const auto read = [&](SNLBitTerm* term) { return evaluate(instance->getInstTerm(term)->getNet()); };
        if (NLDB0::isAssign(model)) result = read(NLDB0::getAssignInput());
        else if (NLDB0::isMux2(model)) {
          const auto bit = static_cast<SNLBusTermBit*>(output->getBitTerm())->getBit();
          const auto select = read(NLDB0::getMux2Select(model));
          if (select) result = read((*select ? NLDB0::getMux2InputB(model) : NLDB0::getMux2InputA(model))->getBit(bit));
          else {
            const auto a = read(NLDB0::getMux2InputA(model)->getBit(bit));
            const auto b = read(NLDB0::getMux2InputB(model)->getBit(bit));
            if (a && b && *a == *b) result = a;
          }
        } else if (NLDB0::isFA(model)) {
          const auto a = read(NLDB0::getFAInputA()), b = read(NLDB0::getFAInputB()), c = read(NLDB0::getFAInputCI());
          if (output->getBitTerm() == NLDB0::getFAOutputS()) {
            if (a && b && c) result = *a ^ *b ^ *c;
          } else if (a && b && *a == *b) result = a;
          else if (a && c && *a == *c) result = a;
          else if (b && c && *b == *c) result = b;
        } else if (NLDB0::isCompare(model)) {
          bool equal = true, less = false, known = true;
          const auto width = NLDB0::getCompareWidth(model);
          for (size_t bit = 0; bit < width; ++bit) {
            auto a = read(NLDB0::getCompareInputA(model)->getBit(bit));
            auto b = read(NLDB0::getCompareInputB(model)->getBit(bit));
            if (!a || !b) { known = false; break; }
            if (NLDB0::isSignedCompare(model) && bit + 1 == width) { a = !*a; b = !*b; }
            if (*a != *b) less = !*a;
            equal &= *a == *b;
          }
          if (known) result = NLDB0::isEquality(model) ? equal : less;
        } else if (NLDB0::isWordBitwiseGate(model)) {
          result = naja::NL::vhdl_detail::evaluateBitwiseGate(output, read);
        } else if (NLDB0::isScalarGate(model)) {
          const auto op = NLDB0::getScalarGateName(model);
          const bool conjunction = op == "and" || op == "nand";
          const bool disjunction = op == "or" || op == "nor";
          bool accumulator = conjunction, unknown = false, decisive = false;
          for (auto* term : model->getBitTerms()) if (term->getDirection() == SNLTerm::Direction::Input) {
            const auto input = read(term);
            if (!input) { unknown = true; continue; }
            if (conjunction) { accumulator &= *input; decisive |= !*input; }
            else if (disjunction) { accumulator |= *input; decisive |= *input; }
            else if (op == "xor" || op == "xnor") accumulator ^= *input;
            else accumulator = *input;
          }
          if ((!unknown || decisive) && (conjunction || disjunction || op == "xor" || op == "xnor" || op == "not" || op == "buf")) {
            if (op == "nand" || op == "nor" || op == "xnor" || op == "not") accumulator = !accumulator;
            result = accumulator;
          }
        }
      }
      visiting.erase(net);
      values.emplace(net, result);
      return result;
    };
    std::map<SNLBitNet*, bool> contained;
    std::set<SNLBitNet*> active;
    const auto behindRegister = [&](const auto& self, SNLBitNet* net) -> bool {
      if (const auto found = contained.find(net); found != contained.end()) return found->second;
      if (!active.insert(net).second) return false;
      bool safe = true;
      for (auto* term : net->getBitTerms()) if (term->getDirection() != SNLTerm::Direction::Input) safe = false;
      for (auto* term : net->getInstTerms()) if (safe && term->getDirection() == SNLTerm::Direction::Input) {
        auto* model = term->getInstance()->getModel();
        if (SNLDesignModeling::isSequential(model)) {
          const auto role = SNLDesignModeling::getTermRole(term);
          safe = role == SNLDesignModeling::SNLTermRole::DataInput || role == SNLDesignModeling::SNLTermRole::Enable;
        } else if (NLDB0::isAssign(model) || NLDB0::isScalarGate(model) || NLDB0::isWordBitwiseGate(model) || NLDB0::isFA(model) ||
            NLDB0::isMux2(model) || NLDB0::isTableSelect(model) || NLDB0::isShift(model) || NLDB0::isCompare(model)) {
          for (auto* output : term->getInstance()->getInstTerms()) if (output->getDirection() == SNLTerm::Direction::Output)
            if (output->getNet() && !self(self, output->getNet())) { safe = false; break; }
        } else safe = false;
      }
      active.erase(net);
      contained.emplace(net, safe);
      return safe;
    };
    std::map<std::pair<size_t, std::string>, vhdl::SourceSpan> ignoredInitializers;
    for (const auto& [bit, value] : initialValues_) if (!initializedFlops_.contains(bit)) {
      // Output defaults initialize local drivers; combinational drivers replace
      // them without the startup-value proof required for internal signals.
      if (portInitialValues_.contains(bit)) continue;
      // A connected child's output supplies the driver and its initial value.
      // The actual signal's declaration default does not initialize that child.
      // Each RTL child has already checked its own drivers and initializers.
      const auto terms = bit->getInstTerms();
      const bool childDriven = std::any_of(terms.begin(), terms.end(), [](auto* term) {
        return term->getDirection() == SNLTerm::Direction::Output &&
            !term->getInstance()->getModel()->isPrimitive();
      });
      if (childDriven) continue;
      const auto actual = evaluate(bit);
      const bool sameConstant = bit->isConstant() && bit->getType() == value->getType();
      if (!sameConstant && (!actual || actual != constantValue(value)) && !behindRegister(behindRegister, bit)) {
        const auto found = initialDeclarations_.find(bit);
        if (found != initialDeclarations_.end()) {
          const auto& [name, span] = found->second;
          // Combinational assignments use Assign instances or fold directly
          // into constants. Stateful drivers must preserve their startup value.
          const bool combinationalDriver = bit->isConstant() ||
              std::any_of(terms.begin(), terms.end(), [](auto* term) {
                return term->getDirection() == SNLTerm::Direction::Output &&
                    NLDB0::isAssign(term->getInstance()->getModel());
              });
          if (combinationalDriver) {
            ignoredInitializers.try_emplace({span.start.offset, name}, span);
            continue;
          }
          DiagnosticScope location(span);
          fail("signal initializer is neither registered nor provably redundant: " + name);
        }
        fail("signal initializer is neither registered nor provably redundant: " + bit->getName().getString()); // LCOV_EXCL_LINE: signal initial values carry declaration locations; retained-variable initial values belong to initialized flops.
      }
    }
    for (const auto& [declaration, span] : ignoredInitializers)
      libraryContext_.warn("ignored-combinational-initializer",
          "ignoring initial value on combinationally driven signal '" + declaration.second +
              "' during synthesis. Startup behavior may differ.", span);
  }

  void drive(SNLBitNet* target, SNLBitNet* source) {
    if (!drivers_.insert(target).second) fail("multiple drivers for one signal bit");
    origin(target);
    const auto terms = target->getBitTerms();
    const bool drivesPort = std::any_of(terms.begin(), terms.end(), [](auto* term) {
      return term->getDirection() != SNLTerm::Direction::Input;
    });
    if (source->isConstant() && !drivesPort)
      target->setType(source->getType());
    else origin(SNLRTLPrimitives::createAssign(design_, source, target));
  }
  void concurrent(const vhdl::Assignment& assignment, const State& state) {
    if (libraryContext_.progress) libraryContext_.progress->checkpoint(entity_.name.spelling);
    DiagnosticScope location(assignment.span);
    // A concurrent signal assignment is a statement; one in a process isn't.
    struct StatementScope {
      std::optional<SNLSourceStatement>& slot;
      ~StatementScope() { slot.reset(); }
    } statementScope{statement_};
    if (!sensitivity_)
      statement_ = SNLSourceStatement{NLName("continuous_assignment"),
          libraryContext_.sourceMap.reference(assignment.span)};
    auto target = selection(assignment);
    const auto& object = objects_.at(target.name);
    if (object.input || object.constant || object.variable || assignment.kind != vhdl::AssignmentKind::Signal)
      fail("concurrent assignment must drive a writable signal");
    Value value;
    if (assignment.selector) {
      const auto selector = expression(*assignment.selector, state);
      const auto matches = selectionMatches(selector, assignment.choices);
      value = expression(*assignment.alternatives.back(), state, &target.shape);
      for (size_t i = assignment.alternatives.size() - 1; i-- > 0;) {
        const auto branch = expression(*assignment.alternatives[i], state, &target.shape);
        value.bits = mux(matches[i], branch.bits, value.bits, object.bidirectional);
      }
    } else value = expression(*assignment.value, state, &target.shape, maximumHardwareBits, object.bidirectional);
    for (size_t i = 0; i < value.bits.size(); ++i) drive(object.value.bits[target.offset + i], value.bits[i]);
  }

  Value integerParameterAssignment(const Expr& expr, const State& state, const Shape& target, const Range& bounds,
      const char* diagnostic) {
    if (isStatic(expr)) {
      const auto value = scalar(expr);
      if (value.boolean) fail("integer parameter assignment requires an integer value");
      if (value.value < bounds.left || value.value > bounds.right) fail(diagnostic);
      return number(value.value, target);
    }
    // Keep the entire integer value through expression lowering, including
    // both branches of a conditional, until the subtype check is applied.
    return {target, checkedIntegerParameterBits(expression(expr, state, &parameterIntegerType()).bits,
        target, bounds, diagnostic)};
  }

  static const Shape& parameterIntegerType() {
    static const Shape type{{"integer"}, {}, 32, {}, nullptr, {}, true, false, INT32_MIN};
    return type;
  }

  Bits convertIntegerParameter(const Value& value, const Shape& target, const char* diagnostic) {
    if (value.shape.integerLeft >= target.integerLeft && value.shape.integerRight <= target.integerRight)
      return integerBits(value, target.integerWidth);
    if (std::any_of(value.bits.begin(), value.bits.end(), [](auto* bit) { return !bit; }))
      fail("integer copy-in requires an initialized variable actual");
    const Range bounds{target.integerLeft, target.integerRight, true};
    return checkedIntegerParameterBits(integerBits(value, parameterIntegerType().integerWidth),
        target, bounds, diagnostic);
  }

  Bits checkedIntegerParameterBits(const Bits& value, const Shape& target, const Range& bounds,
      const char* diagnostic) {
    const auto& integerType = parameterIntegerType();
    const auto width = value.size();
    int64_t minimum = 0, maximum = 0;
    for (size_t i = 0; i < width; ++i) {
      const int64_t weight = (i == 0 ? -1 : 1) * (int64_t{1} << (width - 1 - i));
      const auto bit = constantValue(value[i]);
      minimum += bit.value_or(weight < 0) ? weight : 0;
      maximum += bit.value_or(weight > 0) ? weight : 0;
    }
    if (minimum == maximum && (minimum < bounds.left || maximum > bounds.right)) fail(diagnostic);
    auto bits = resize(value, target.integerWidth);
    if (minimum >= bounds.left && maximum <= bounds.right) return bits;
    // A runtime subtype failure has no integer result. Preserve that as
    // unknown in the netlist instead of wrapping to an in-range value.
    auto* valid = constant(bounds.left <= bounds.right);
    if (minimum < bounds.left)
      valid = gate("and", valid, compareBits(value, number(bounds.left, integerType).bits, ">=", true));
    if (maximum > bounds.right)
      valid = gate("and", valid, compareBits(value, number(bounds.right, integerType).bits, "<=", true));
    return mux(valid, bits, Bits(bits.size(), logicLiteral('X', {{"std_logic"}, {}})));
  }

  void assign(const vhdl::Assignment& assignment, State& state) {
    if (libraryContext_.progress) libraryContext_.progress->checkpoint(entity_.name.spelling);
    DiagnosticScope location(assignment.span);
    const auto [memoryName, firstIndex] = memoryTarget(assignment);
    if (sharedMemories_.contains(memoryName) && !objects_.contains(memoryName))
      fail("shared RAM write requires a supported clocked port: " + memoryName);
    if (memories_.contains(memoryName)) {
      const auto& name = memoryName;
      auto& write = state.memoryWrites.at(name);
      auto element = objects_.at(name).value.shape.element();
      auto address = expression(*assignment.indices[firstIndex], state);
      if (!address.shape.integerWidth) fail("array index must be integer");
      auto [bits, valid] = memoryAddress(name, std::move(address.bits));
      Selection target{name, element, 0};
      for (size_t i = firstIndex + 1; i < assignment.indices.size(); ++i) index(target, *assignment.indices[i]);
      const auto data = expression(*assignment.value, state, &target.shape).bits;
      const bool masked = memories_.at(name).signature.independentWriteClocks;
      if (write.assigned && write.address != bits)
        fail("multiple memory writes must use the same address after loop unrolling");
      write.address = std::move(bits);
      if (masked) {
        for (size_t i = 0; i < data.size(); ++i) {
          write.data[target.offset+i] = data[i];
          write.mask[target.offset+i] = constant(true);
        }
      } else {
        if (target.offset || data.size() != element.size()) fail("partial memory write requires a mask");
        write.data = data;
      }
      write.enable = valid;
      write.assigned = true;
      return;
    }
    const bool dynamic = std::any_of(assignment.indices.begin(), assignment.indices.end(), [&](const auto& index) {
      return index->kind != Expr::Kind::Range && !isFieldSelector(*index) && !isStaticIndex(*index);
    });
    if (dynamic) {
      const auto root = selection(key(assignment.target));
      const auto& name = root.name;
      const auto& object = objects_.at(name);
      if (object.input || object.constant || object.variable != (assignment.kind == vhdl::AssignmentKind::Variable))
        fail("dynamic assignment requires a writable object of the matching kind");
      // Simple combinational array-element writes use the same language-neutral
      // update family as SV. Nested targets retain the established replay path.
      auto& destination = object.variable ? state.variables.at(name) : state.scheduled.at(name);
      if (combinational_ && assignment.indices.size() == 1 && root.shape.ranges.size() == 1 &&
          root.shape.fields.empty() && !root.shape.enumeration &&
          !state.variableChoices.contains(name) &&
          std::all_of(destination.begin(), destination.end(), [](auto* bit) { return bit; })) {
        const auto bounds = root.shape.ranges.front();
        if (std::min(bounds.left, bounds.right) < 0) fail("dynamic negative-bound writes are unsupported");
        auto element = root.shape;
        element.ranges.erase(element.ranges.begin());
        element.removeOuterType();
        const auto address = expression(*assignment.indices.front(), state);
        checkIndexType(address, bounds);
        // Only use clipping when the binary index domain is provably in range;
        // VHDL runtime bounds failures must not silently become clipped writes.
        const bool inRange = !address.shape.signedInteger && address.bits.size() < 63 &&
            std::min(bounds.left, bounds.right) == 0 &&
            ((uint64_t{1} << address.bits.size()) - 1) <= uint64_t(std::max(bounds.left, bounds.right));
        if (inRange) {
          const auto value = expression(*assignment.value, state, &element);
          if (!compatible(element, value.shape)) fail("dynamic assignment target type mismatch");
          size_t extra = 0;
          for (size_t n = element.size(); n > 1; n >>= 1) ++extra;
          const size_t width = std::max<size_t>(33, address.bits.size() + 1) + extra + 1;
          auto offset = integerBits(address, width);
          const auto connect = [](SNLInstance* instance, SNLBusTerm* port, const Bits& bits) {
            for (size_t bit = 0; bit < bits.size(); ++bit)
              instance->setTermNet(port->getBit(bits.size() - 1 - bit), bits[bit]);
          };
          if (bounds.ascending || bounds.right) {
            const auto bound = number(bounds.right, {{"integer"}, {}, width}).bits;
            auto* model = NLDB0::getOrCreateAddSub(width, true);
            auto* instance = origin(SNLInstance::create(design_, model));
            connect(instance, NLDB0::getAddSubInputA(model), bounds.ascending ? bound : offset);
            connect(instance, NLDB0::getAddSubInputB(model), bounds.ascending ? offset : bound);
            auto* output = origin(SNLBusNet::create(design_, width - 1, 0));
            instance->setTermNet(NLDB0::getAddSubOutput(model), output);
            offset.clear();
            for (auto* bit : output->getBits()) offset.push_back(bit);
          }
          if (element.size() != 1) {
            // The supported fast-path shapes above are one-dimensional logic
            // arrays. Vector elements add a range; records and enumerations
            // are excluded. Retain scaling for future multi-bit scalar shapes.
            // LCOV_EXCL_START
            auto* model = NLDB0::getOrCreateMultiply(width);
            auto* instance = origin(SNLInstance::create(design_, model));
            connect(instance, NLDB0::getMultiplyInputA(model), offset);
            connect(instance, NLDB0::getMultiplyInputB(model),
                number(element.size(), {{"integer"}, {}, width}).bits);
            auto* output = origin(SNLBusNet::create(design_, width - 1, 0));
            instance->setTermNet(NLDB0::getMultiplyOutput(model), output);
            offset.clear();
            for (auto* bit : output->getBits()) offset.push_back(bit);
            // LCOV_EXCL_STOP
          }
          Bits base(destination.rbegin(), destination.rend());
          Bits data(value.bits.rbegin(), value.bits.rend());
          std::reverse(offset.begin(), offset.end());
          auto* output = origin(SNLBusNet::create(design_, destination.size() - 1, 0));
          origin(SNLRTLPrimitives::createVectorUpdate(design_, base, data, offset, true, constant(true), output));
          destination.clear();
          for (auto* bit : output->getBits()) destination.push_back(bit);
          if (!object.variable) std::fill(state.written.at(name).begin(), state.written.at(name).end(), true);
          return;
        }
      }
      std::vector<std::pair<Selection, SNLBitNet*>> targets{{root, constant(true)}};
      for (const auto& indexExpression : assignment.indices) {
        if (isFieldSelector(*indexExpression) || indexExpression->kind == Expr::Kind::Range ||
            isStaticIndex(*indexExpression)) {
          for (auto& [selected, guard] : targets) index(selected, *indexExpression);
          continue;
        }
        std::vector<std::pair<Selection, SNLBitNet*>> expanded;
        const auto address = expression(*indexExpression, state);
        const auto width = std::max<size_t>(32, address.bits.size());
        for (const auto& [base, guard] : targets) {
          if (base.shape.ranges.empty()) fail("dynamic assignment target is not an array");
          const auto bounds = base.shape.ranges.front();
          checkIndexType(address, bounds);
          auto element = base.shape;
          element.ranges.erase(element.ranges.begin());
          element.removeOuterType();
          const auto stride = element.size();
          if (expanded.size() + bounds.size() > 65536) fail("dynamic assignment expansion limit exceeded");
          for (size_t i = 0; i < bounds.size(); ++i) {
            const auto value = bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i);
            if (value < 0) fail("dynamic negative-bound writes are unsupported");
            auto* matches = equal(integerBits(address, width), number(value, {{"integer"}, {}, width}).bits);
            expanded.push_back({{name, element, base.offset+i*stride}, gate("and", guard, matches)});
          }
        }
        targets = std::move(expanded);
      }
      if (targets.empty()) fail("dynamic assignment has no target elements");
      const auto value = expression(*assignment.value, state, &targets.front().first.shape);
      auto& bits = object.variable ? state.variables.at(name) : state.scheduled.at(name);
      for (const auto& [target, guard] : targets) {
        if ((object.variable || combinational_) && constantValue(guard) == false) continue;
        if (!compatible(target.shape, value.shape)) fail("dynamic assignment target type mismatch");
        const auto merged = mux(guard, value.bits, Bits(bits.begin()+target.offset, bits.begin()+target.offset+value.bits.size()));
        for (size_t i = 0; i < value.bits.size(); ++i) {
          if (object.variable) {
            auto old = variableChoice(state, name, target.offset+i);
            auto& choices = state.variableChoices[name];
            choices.resize(bits.size());
            choices[target.offset+i] = merged[i] ? nullptr : std::make_shared<VariableChoice>(VariableChoice{
                nullptr, guard, std::make_shared<VariableChoice>(VariableChoice{value.bits[i]}), old});
          }
          bits[target.offset+i] = merged[i];
          if (!object.variable) state.written.at(name)[target.offset+i] = true;
        }
      }
      return;
    }
    auto target = selection(assignment);
    const auto& object = objects_.at(target.name);
    if (object.input || object.constant || object.variable != (assignment.kind == vhdl::AssignmentKind::Variable))
      fail("assignment operator does not match a writable object");
    const auto bounds = integerParameterTargets_.find(target.name);
    const auto value = bounds == integerParameterTargets_.end() ? expression(*assignment.value, state, &target.shape) :
        integerParameterAssignment(*assignment.value, state, target.shape, bounds->second, object.variable ?
            "integer assignment violates the variable parameter subtype" :
            "integer assignment violates the signal parameter or actual subtype");
    auto& bits = object.variable ? state.variables.at(target.name) : state.scheduled.at(target.name);
    for (size_t i = 0; i < value.bits.size(); ++i) {
      bits[target.offset + i] = value.bits[i];
      if (object.variable && state.variableChoices.contains(target.name))
        state.variableChoices.at(target.name)[target.offset+i].reset();
      if (!object.variable) state.written.at(target.name)[target.offset + i] = true;
    }
  }

  void merge(State& state, const State& yes, const State& no, SNLBitNet* condition,
      const std::set<std::string>& overwritten = {},
      PendingSelections* pending = nullptr, PendingSelections* yesPending = nullptr,
      PendingSelections* noPending = nullptr) {
    for (size_t i = 0; i < state.loops.size(); ++i) {
      state.loops[i].active = mux(condition, {yes.loops.at(i).active}, {no.loops.at(i).active}).front();
      state.loops[i].iteration = mux(condition, {yes.loops.at(i).iteration}, {no.loops.at(i).iteration}).front();
    }
    for (auto& [name, write] : state.memoryWrites) {
      const auto& a = yes.memoryWrites.at(name);
      const auto& b = no.memoryWrites.at(name);
      // Address and data are don't-care on branches with no write.
      write.address = !a.assigned ? b.address : !b.assigned ? a.address : mux(condition, a.address, b.address);
      write.data = !a.assigned ? b.data : !b.assigned ? a.data : mux(condition, a.data, b.data);
      write.enable = mux(condition, {a.enable}, {b.enable}).front();
      if (!write.mask.empty()) write.mask = mux(condition, a.mask, b.mask);
      write.assigned = a.assigned || b.assigned;
    }
    for (auto& [name, bits] : state.variables) {
      bits = mux(condition, yes.variables.at(name), no.variables.at(name));
      auto& choices = state.variableChoices[name];
      choices.resize(bits.size());
      for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i]) { choices[i].reset(); continue; }
        auto a = variableChoice(yes, name, i), b = variableChoice(no, name, i);
        choices[i] = a == b ? a : std::make_shared<VariableChoice>(VariableChoice{nullptr, condition, a, b});
      }
    }
    for (auto& [name, bits] : state.scheduled) {
      // Signal reads use the current value, never the pending scheduled value.
      // Keep definite-write tracking even when a later whole write kills this merge.
      if (!overwritten.contains(name)) {
        if (pending) {
          auto a = yesPending && yesPending->contains(name) ? std::move(yesPending->at(name))
              : PendingMuxSelection(yes.scheduled.at(name));
          auto b = noPending && noPending->contains(name) ? std::move(noPending->at(name))
              : PendingMuxSelection(no.scheduled.at(name));
          pending->insert_or_assign(name, mergeMuxSelection(condition, std::move(b), std::move(a)));
        } else bits = mux(condition, yes.scheduled.at(name), no.scheduled.at(name));
      }
      for (size_t i = 0; i < bits.size(); ++i) {
        state.written.at(name)[i] = yes.written.at(name)[i] || no.written.at(name)[i];
      }
    }
  }

  std::vector<SNLBitNet*> selectionMatches(const Value& selector,
      const std::vector<std::vector<std::unique_ptr<Expr>>>& alternatives) {
    const auto& type = selector.shape;
    if (!type.fields.empty() || type.ranges.size() > 1 || (type.enumeration && !type.ranges.empty()) ||
        (!type.enumeration && !type.integerWidth && type.types.back() != "bit" && type.types.back() != "std_logic" &&
         type.types.back() != "boolean")) fail("unsupported case selector type");
    std::set<std::string> seen;
    size_t binaryChoices = 0;
    std::vector<SNLBitNet*> matches;
    const bool otherwise = alternatives.back().empty();
    for (const auto& choices : alternatives) {
      auto* match = constant(false);
      const auto add = [&](const Value& choice) {
        if (seen.size() >= 4096) fail("case choice expansion limit exceeded");
        std::string bits;
        for (auto* bit : choice.bits) {
          const auto value = constantValue(bit);
          if (value) bits += *value ? '1' : '0';
          else if (bit && bit->isConstantX()) bits += 'X';
          else if (bit && bit->isConstantZ()) bits += 'Z';
          else fail("case choices must be static logic values");
        }
        if (!seen.insert(bits).second) fail("duplicate or overlapping case choices");
        if (bits.find_first_of("XZ") == std::string::npos) ++binaryChoices;
        match = gate("or", match, equal(selector.bits, choice.bits));
      };
      for (const auto& choice : choices) {
        const auto requireStatic = [&](const auto& self, const Expr& value) -> void {
          if (value.kind == Expr::Kind::Name && objects_.contains(key(value)) &&
              !objects_.at(key(value)).constant) fail("case choices must be static");
          if (value.left) self(self, *value.left);
          if (value.right && value.kind != Expr::Kind::Selected) self(self, *value.right);
          if (value.condition) self(self, *value.condition);
          for (const auto& element : value.elements) self(self, *element);
        };
        requireStatic(requireStatic, *choice);
        if (choice->kind == Expr::Kind::Range) {
          if (!type.integerWidth) fail("case ranges require an integer selector");
          const Range bounds{integer(*choice->left), integer(*choice->right), choice->text == "to"};
          if (bounds.size() > 4096) fail("case choice expansion limit exceeded");
          for (size_t i = 0; i < bounds.size(); ++i) {
            const auto value = bounds.ascending ? bounds.left + int64_t(i) : bounds.left - int64_t(i);
            if (value < 0 || (type.integerWidth < 63 && uint64_t(value) >= (uint64_t(1) << type.integerWidth)))
              fail("case integer choice is outside the supported selector range");
            add(number(value, type));
          }
        } else {
          if (type.integerWidth) {
            const auto value = integer(*choice);
            if (value < 0 || (type.integerWidth < 63 && uint64_t(value) >= (uint64_t(1) << type.integerWidth)))
              fail("case integer choice is outside the supported selector range");
          }
          add(expression(*choice, State{}, &type));
        }
      }
      matches.push_back(match);
    }
    if (!otherwise && (type.integerWidth || selector.bits.size() > 12 ||
        binaryChoices != (type.enumeration ? type.enumeration->literals.size() : (size_t(1) << selector.bits.size()))))
      fail("case alternatives must cover every selector value; add others");
    return matches;
  }

  std::optional<Value> caseStatement(const Statement& statement, State& state, bool runtime = false,
      const RuntimeContinuation& completion = {}) {
    const auto lower = [&](const auto& body, State& branch) -> std::optional<Value> {
      if (runtime) return runtimeStatements(body, branch, completion);
      this->statements(body, branch);
      return std::nullopt;
    };
    const auto selector = expression(*statement.condition, state);
    const auto matches = selectionMatches(selector, statement.choices);
    const auto branch = [&](size_t selected, State& value) {
      for (size_t i = 0; i < matches.size(); ++i) if (!statement.choices[i].empty())
        value.assumptions[matches[i]] = i == selected;
      materializeVariableChoices(value);
      return lower(statement.caseBodies[selected], value);
    };
    bool allKnown = true;
    for (size_t i = 0; i < matches.size(); ++i) if (!statement.choices[i].empty()) {
      const auto selected = knownCondition(matches[i], state);
      if (selected && *selected) return branch(i, state);
      allKnown &= selected.has_value();
    }
    if (allKnown && statement.choices.back().empty()) return branch(matches.size()-1, state);
    if (std::all_of(selector.bits.begin(), selector.bits.end(),
        [&](auto* bit) { return constantValue(bit).has_value(); })) {
      for (size_t i = 0; i < matches.size(); ++i) {
        if ((statement.choices[i].empty()) || constantValue(matches[i]).value_or(false)) {
          return branch(i, state);
        }
      }
    }
    // A proven exhaustive last alternative is a valid default, avoiding a
    // fictitious unassigned path in combinational definite-assignment checks.
    const bool privateBranches = !runtime && std::all_of(statement.caseBodies.begin(),
        statement.caseBodies.end(), [&](const auto& body) { return simpleScheduledStatements(body); });
    PendingSelections pending;
    auto result = state;
    auto returned = branch(statement.caseBodies.size()-1, result);
    for (size_t i = statement.caseBodies.size() - 1; i-- > 0;) {
      auto alternative = state;
      auto branchReturn = branch(i, alternative);
      if (bool(branchReturn) != bool(returned)) {
        if (!completion) fail("runtime function case has a path without a return");
        if (!branchReturn) branchReturn = completion(alternative);
        else returned = completion(result);
        if (!branchReturn || !returned) fail("runtime function case has a path without a return");
      }
      if (returned) {
        // Returning continuations may already have left the enclosing loops.
        // Only the value escapes, as in runtime if branches; their states must
        // not be merged back into the still-active caller's loop stack.
        *returned = mergeRuntimeResults(matches[i], *branchReturn, *returned);
        continue;
      }
      auto merged = state;
      PendingSelections next;
      merge(merged, alternative, result, matches[i], {},
          privateBranches ? &next : nullptr, nullptr, &pending);
      pending = std::move(next);
      result = std::move(merged);
    }
    if (!returned) {
      materializeSelections(result, pending);
      state = std::move(result);
    }
    return returned;
  }

  struct IntegerFacts {
    RTLConstructor& owner;
    std::map<std::string, int64_t> saved;
    IntegerFacts(RTLConstructor& owner, const State& state): owner(owner), saved(owner.integers_) {
      for (const auto& [name, bits] : state.variables) {
        const auto& type = owner.objects_.at(name).value.shape;
        if (!type.integerWidth || bits.empty() || bits.size() > 32) continue;
        owner.integers_.erase(name);
        uint32_t value = 0;
        bool known = true;
        for (auto* bit : bits) {
          const auto digit = owner.constantValue(bit);
          if (!digit) { known = false; break; }
          value = (value << 1) | *digit;
        }
        if (known) owner.integers_[name] = type.signedInteger && (value & (uint32_t(1) << (bits.size()-1))) ?
            int64_t(value) - (int64_t(1) << bits.size()) : int64_t(value);
      }
    }
    ~IntegerFacts() { owner.integers_ = std::move(saved); }
  };

  // Keep the first construction-time dead-value proof local to simple signal
  // writes and ifs. Variables, calls, loops, selections and memory use the old path.
  bool simpleScheduledStatements(std::span<const Statement> statements) const {
    for (const auto& statement : statements) {
      if (statement.kind == Statement::Kind::Null) continue;
      if (statement.kind == Statement::Kind::If) {
        if (!simpleScheduledStatements(statement.statements) ||
            !simpleScheduledStatements(statement.alternative)) return false;
      } else if (statement.kind == Statement::Kind::Assignment) {
        const auto& a = statement.assignment;
        const auto found = objects_.find(key(a.target));
        if (a.kind != vhdl::AssignmentKind::Signal || !a.indices.empty() || a.selector ||
            !a.alternatives.empty() || found == objects_.end() || found->second.variable ||
            memories_.contains(key(a.target))) return false;
      } else return false;
    }
    return true;
  }

  void statements(std::span<const Statement> statements, State& state,
      const std::set<std::string>& overwritten = {}, PendingSelections* pendingResult = nullptr) {
    PendingSelections pending;
    std::map<std::string, size_t> lastWrites;
    auto discarded = overwritten;
    if (simpleScheduledStatements(statements)) {
      for (size_t i = 0; i < statements.size(); ++i) {
        if (statements[i].kind == Statement::Kind::Assignment)
          lastWrites[key(statements[i].assignment.target)] = i;
      }
      for (const auto& [name, index] : lastWrites) discarded.insert(name);
    }
    size_t index = 0;
    for (const auto& statement : statements) {
      // A subsequent statement may read, slice, share or replay this result.
      materializeSelections(state, pending);
      if (statement.kind == Statement::Kind::Assignment) {
        const auto name = key(statement.assignment.target);
        if (const auto found = lastWrites.find(name);
            found != lastWrites.end() && found->second == index && !overwritten.contains(name))
          discarded.erase(name);
      }
      ++index;
      DiagnosticScope location(statement.span);
      IntegerFacts integerFacts(*this, state);
      if (++steps_ > 100000) fail("static process elaboration limit exceeded");
      if (statement.kind == Statement::Kind::Null) continue;
      if (!state.loops.empty()) {
        auto* enabled = state.loops.back().iteration;
        const auto known = knownCondition(enabled, state);
        if (known && !*known) continue;
        if (!known) {
          auto yes = state, no = state;
          assume(yes, enabled, true); assume(no, enabled, false);
          this->statements(std::span<const Statement>(&statement, 1), yes);
          merge(state, yes, no, enabled);
          continue;
        }
      }
      if (statement.kind == Statement::Kind::Exit || statement.kind == Statement::Kind::Next) loopTransfer(statement, state);
      else if (statement.kind == Statement::Kind::Call) callRuntime(*statement.procedureCall, state, &state);
      else if (statement.kind == Statement::Kind::Case) caseStatement(statement, state);
      else if (statement.kind == Statement::Kind::Assignment) assign(statement.assignment, state);
      else if (statement.kind == Statement::Kind::If) {
        const auto condition = conditionValue(expression(*statement.condition, state));
        if (auto selected = knownCondition(condition.bits.front(), state)) {
          this->statements(*selected ? statement.statements : statement.alternative, state, discarded);
          continue;
        }
        auto yes = state, no = state;
        assume(yes, condition.bits.front(), true); assume(no, condition.bits.front(), false);
        const bool privateBranches = simpleScheduledStatements(statement.statements) &&
            simpleScheduledStatements(statement.alternative);
        PendingSelections yesPending, noPending;
        this->statements(statement.statements, yes, discarded, privateBranches ? &yesPending : nullptr);
        this->statements(statement.alternative, no, discarded, privateBranches ? &noPending : nullptr);
        merge(state, yes, no, condition.bits.front(), discarded,
            privateBranches ? &pending : nullptr, &yesPending, &noPending);
      } else if (statement.kind == Statement::Kind::For) {
        const auto bounds = range(statement.range);
        const auto name = key(statement.iterator);
        if (integers_.contains(name) || objects_.contains(name))
          fail("shadowed loop parameters are not supported");
        state.loops.push_back({constant(true), constant(true)});
        for (size_t i = 0; i < bounds.size(); ++i) {
          state.loops.back().iteration = state.loops.back().active;
          integers_[name] = bounds.ascending ? bounds.left + static_cast<int64_t>(i)
                                            : bounds.left - static_cast<int64_t>(i);
          this->statements(statement.statements, state);
        }
        state.loops.pop_back();
        integers_.erase(name);
      } else fail("return is only supported inside functions");
    }
    if (pendingResult) *pendingResult = std::move(pending);
    else materializeSelections(state, pending);
  }

  void readBit(SNLBitNet* bit) {
    if (sensitivity_ && sensitivity_->signals.contains(bit) && !sensitivity_->bits.contains(bit))
      fail("process sensitivity omits a signal bit read outside the clock guard: " + sensitivity_->signals.at(bit));
    reads_.insert(bit);
    if (processReads_) processReads_->insert(bit);
    if (callerReadContext_) callerReadContext_->readBit(bit);
  }

  struct LocalBindings {
    RTLConstructor& owner;
    bool block = false;
    std::set<std::string> names;
    std::vector<std::function<void()>> restore;
    explicit LocalBindings(RTLConstructor& constructor, bool block = false): owner(constructor), block(block) {}
    ~LocalBindings() { for (auto it = restore.rbegin(); it != restore.rend(); ++it) (*it)(); }
    template<typename Map> void hide(Map& map, const std::string& name) {
      auto saved = std::make_shared<typename Map::node_type>(map.extract(name));
      restore.push_back([&map, name, saved] {
        map.erase(name);
        if (!saved->empty()) map.insert(std::move(*saved));
      });
    }
    void declare(const std::string& name) {
      if (!names.insert(name).second) fail("duplicate local declaration: " + name);
      if (block) {
        if (std::any_of(owner.aliases_.begin(), owner.aliases_.end(),
                [&](const auto& alias) { return alias.second.name == name; }))
          fail("block declaration shadows the target of an outer alias: " + name);
        const auto fieldPrefix = name + ".";
        const auto field = owner.recordMemoryObjects_.lower_bound(fieldPrefix);
        if (field != owner.recordMemoryObjects_.end() && field->starts_with(fieldPrefix))
          fail("block declaration shadows an outer record with inferred memory: " + name);
        hide(owner.pendingSignals_, name);
      }
      hide(owner.intentBindings_, name);
      hide(owner.objects_, name);
      hide(owner.aliases_, name);
      hide(owner.integers_, name);
      hide(owner.strings_, name);
      hide(owner.reals_, name);
      hide(owner.booleans_, name);
      hide(owner.functions_, name);
      hide(owner.enumLiterals_, name);
      hide(owner.subtypes_, name);
      hide(owner.arrays_, name);
      hide(owner.arrayTypeOffsets_, name);
      hide(owner.arrayTypeRanges_, name);
      hide(owner.recordOffsets_, name);
      hide(owner.records_, name);
      hide(owner.enumerations_, name);
      hide(owner.integerTables_, name);
      hide(owner.arrayDeclarations_, name);
      hide(owner.memories_, name);
      const bool wasLocal = owner.locallyStaticIntegers_.erase(name);
      restore.push_back([this, name, wasLocal] {
        owner.locallyStaticIntegers_.erase(name);
        if (wasLocal) owner.locallyStaticIntegers_.insert(name);
      });
    }
  };

  void addProcessDeclarations(const vhdl::ClockedProcess& process, LocalBindings& bindings) {
    std::map<size_t, std::function<void()>> ordered;
    for (const auto& array : process.arrayTypes)
      ordered.emplace(array.span.start.offset, [&array, &bindings, this] {
        bindings.declare(key(array.name)); addArray(array);
      });
    for (const auto& record : process.recordTypes)
      ordered.emplace(record.span.start.offset, [&record, &bindings, this] {
        bindings.declare(key(record.name)); addRecord(record);
      });
    for (const auto& enumeration : process.enumerationTypes)
      ordered.emplace(enumeration.span.start.offset, [&enumeration, &bindings, this] {
        bindings.declare(key(enumeration.name));
        for (const auto& literal : enumeration.literals) bindings.declare(key(literal));
        addEnumeration(enumeration);
      });
    for (const auto& subtype : process.subtypes)
      ordered.emplace(subtype.span.start.offset, [&subtype, &bindings, this] {
        bindings.declare(key(subtype.name)); addSubtype(subtype);
      });
    for (const auto& function : process.functions)
      ordered.emplace(function.span.start.offset, [&function, &bindings, this] {
        bindings.declare(key(function.name)); addLocalFunction(function);
      });
    for (const auto& constant : process.constants)
      ordered.emplace(constant.object.span.start.offset, [&constant, &bindings, this] {
        for (const auto& name : constant.object.names) bindings.declare(key(name));
        addConstant(constant);
      });
    for (const auto& variable : process.variables)
      ordered.emplace(variable.span.start.offset, [&variable, &bindings, &process, this] {
        const auto type = shape(variable.type);
        if (variable.initializer) {
          const auto initial = expression(*variable.initializer, State{}, &type);
          for (auto* bit : initial.bits) if (!bit->isConstant()) fail("variable initializer must be static");
        }
        // Definite assignment remains mandatory. An initializer can be ignored
        // only for a temporary whose initial value is never observed.
        for (const auto& name : variable.names) {
          if (!process.combinational && (key(name) == key(process.eventSignal) ||
              (process.resetSignal && key(name) == key(*process.resetSignal)))) fail("local variable shadows a clock/reset signal");
          bindings.declare(key(name));
          addObject(name, type, true);
        }
      });
    for (const auto& [offset, add] : ordered) add();
  }

  void removeProcessDeclarations(const vhdl::ClockedProcess& process) {
    for (const auto& variable : process.variables)
      for (const auto& name : variable.names) objects_.erase(key(name));
    for (const auto& constant : process.constants) for (const auto& name : constant.object.names) {
      const auto id = key(name);
      objects_.erase(id);
      integers_.erase(id);
      booleans_.erase(id);
      strings_.erase(id);
      integerTables_.erase(id);
      locallyStaticIntegers_.erase(id);
    }
  }

  void checkCombinationalSelfReads(const State& state, const std::set<SNLBitNet*>& reads) {
    std::map<SNLBitNet*, SNLBitNet*> pending;
    for (const auto& [name, written] : state.written) {
      const auto& targets = objects_.at(name).value.bits;
      const auto& values = state.scheduled.at(name);
      for (size_t i = 0; i < written.size(); ++i) if (written[i]) pending.emplace(targets[i], values[i]);
    }
    std::map<SNLBitTerm*, std::set<SNLBitTerm*>> dependencies;
    std::set<SNLBitTerm*> activeOutputs;
    std::function<const std::set<SNLBitTerm*>&(SNLBitTerm*)> inputs = [&](SNLBitTerm* output) -> const std::set<SNLBitTerm*>& {
      if (const auto found = dependencies.find(output); found != dependencies.end()) return found->second;
      if (!activeOutputs.insert(output).second) fail("combinational cycle in child instance");
      auto* model = output->getDesign();
      std::set<SNLBitTerm*> result;
      if (NLDB0::isAssign(model) || NLDB0::isScalarGate(model) || NLDB0::isMux2(model) ||
          NLDB0::isFA(model) || NLDB0::isTableSelect(model) || NLDB0::isShift(model) || NLDB0::isCompare(model)) {
        for (auto* term : model->getBitTerms()) if (term->getDirection() == SNLTerm::Direction::Input) result.insert(term);
      } else if (NLDB0::isMemory(model) || NLDB0::isWordBitwiseGate(model) ||
                 NLDB0::isAddSub(model) || NLDB0::isMultiply(model)) {
        for (auto* term : SNLDesignModeling::getCombinatorialInputs(output)) result.insert(term);
      } else if (!SNLDesignModeling::isSequential(model)) {
        if (model->isLeaf()) fail("cannot prove an acyclic combinational self-read through instance model: " + model->getName().getString());
        std::set<SNLBitNet*> visited, active;
        const auto trace = [&](const auto& self, SNLBitNet* net) -> void {
          if (!net || net->isConstant() || visited.contains(net)) return;
          if (!active.insert(net).second) fail("combinational cycle in child instance");
          for (auto* term : net->getBitTerms()) if (term->getDirection() == SNLTerm::Direction::Input) result.insert(term);
          for (auto* term : net->getInstTerms()) if (term->getDirection() == SNLTerm::Direction::Output)
            for (auto* input : inputs(term->getBitTerm())) self(self, term->getInstance()->getInstTerm(input)->getNet());
          active.erase(net);
          visited.insert(net);
        };
        trace(trace, output->getNet());
      }
      activeOutputs.erase(output);
      return dependencies.emplace(output, std::move(result)).first->second;
    };
    std::set<SNLBitNet*> visiting, complete;
    const auto visit = [&](const auto& self, SNLBitNet* bit) -> void {
      if (!bit || bit->isConstant() || complete.contains(bit)) return;
      if (!visiting.insert(bit).second) fail("combinational signal read creates a feedback cycle");
      if (const auto found = pending.find(bit); found != pending.end()) self(self, found->second);
      else for (auto* term : bit->getInstTerms()) if (term->getDirection() == SNLTerm::Direction::Output) {
        for (auto* input : inputs(term->getBitTerm()))
          self(self, term->getInstance()->getInstTerm(input)->getNet());
      }
      visiting.erase(bit);
      complete.insert(bit);
    };
    // VHDL reads the signal's previous delta value. An acyclic dependency
    // settles to the same wiring; a cycle would require state or oscillate.
    for (const auto& [target, source] : pending) if (reads.contains(target)) visit(visit, target);
  }

  void lowerCombinationalProcess(const vhdl::ClockedProcess& process) {
    if (!process.allSensitivity && process.sensitivityList.empty())
      fail("process without sensitivity is not synthesizable");
    auto sensitivity = processSensitivity(process);
    LocalBindings bindings(*this);
    addProcessDeclarations(process, bindings);
    State state;
    for (const auto& [name, object] : objects_) {
      if (object.variable) state.variables[name] = object.value.bits;
      else if (!object.input && !object.constant && !memories_.contains(name)) {
        state.scheduled[name] = Bits(object.value.bits.size(), nullptr);
        state.written[name].resize(object.value.bits.size(), false);
      }
    }
    std::set<SNLBitNet*> processReads;
    processReads_ = &processReads;
    combinational_ = true;
    sensitivity_ = process.allSensitivity ? nullptr : &sensitivity;
    // A single guarded signal-assignment group expresses a transparent latch.
    // Start with the unknown-initialized scalar std_logic subset; bit defaults,
    // explicit initialization and persistent local variables need other models.
    const vhdl::SequentialStatement* latchGuard = nullptr;
    if (process.statements.size() == 1 && process.variables.empty()) {
      const auto& guard = process.statements.front();
      if (guard.kind == vhdl::SequentialStatement::Kind::If && guard.alternative.empty() &&
          !guard.statements.empty() && std::all_of(guard.statements.begin(), guard.statements.end(),
            [&](const auto& statement) {
              if (statement.kind != vhdl::SequentialStatement::Kind::Assignment ||
                  statement.assignment.kind != vhdl::AssignmentKind::Signal ||
                  !statement.assignment.indices.empty() || statement.assignment.selector) return false;
              const auto name = key(statement.assignment.target);
              const auto found = objects_.find(name);
              if (found == objects_.end()) return false;
              const auto& type = found->second.value.shape;
              return type.ranges.empty() && type.size() == 1 &&
                (type.types == std::vector<std::string>{"std_logic"} ||
                 type.types == std::vector<std::string>{"std_ulogic"}) &&
                !initialValues_.contains(found->second.value.bits.front());
            })) latchGuard = &guard;
    }
    SNLBitNet* latchEnable = nullptr;
    validateLoopControl(process.statements);
    if (latchGuard) {
      latchEnable = conditionValue(expression(*latchGuard->condition, state)).bits.front();
      statements(latchGuard->statements, state);
    } else if (process.concurrentCall) {
      const auto& call = *process.statements.front().procedureCall;
      DiagnosticScope location(call.span);
      callRuntime(call, state, &state, &sensitivity);
    } else statements(process.statements, state);
    sensitivity_ = nullptr;
    combinational_ = false;
    processReads_ = nullptr;
    if (!latchGuard) checkCombinationalSelfReads(state, processReads);
    for (const auto& [name, written] : state.written) {
      const auto& values = state.scheduled.at(name);
      const auto& targets = objects_.at(name).value.bits;
      for (size_t i = 0; i < written.size(); ++i) if (written[i]) {
        if (!values[i]) fail("incomplete combinational assignment would infer a latch: " + name);
        if (latchGuard) {
          if (!drivers_.insert(targets[i]).second) fail("multiple drivers for latched signal");
          auto* latch = origin(SNLInstance::create(design_, NLDB0::getDLatch()));
          latch->setTermNet(NLDB0::getDLatchEnable(), latchEnable);
          latch->setTermNet(NLDB0::getDLatchData(), values[i]);
          latch->setTermNet(NLDB0::getDLatchOutput(), targets[i]);
        } else drive(targets[i], values[i]);
      }
    }
    removeProcessDeclarations(process);
  }

  void lowerSampledSetReset(const vhdl::ClockedProcess& process) {
    if (!process.variables.empty() || !process.assignments.empty() ||
        process.statements.size() != 1 || process.statements.front().kind != Statement::Kind::If)
      fail("sampled set/reset requires one priority chain inside the edge guard");
    const auto& first = process.statements.front();
    if (first.alternative.size() != 1 || first.alternative.front().kind != Statement::Kind::If)
      fail("sampled set/reset requires two priority branches");
    const auto& second = first.alternative.front();
    const auto directWrite = [&](const std::vector<Statement>& branch) -> const vhdl::Assignment& {
      if (branch.size() != 1 || branch.front().kind != Statement::Kind::Assignment ||
          branch.front().assignment.kind != vhdl::AssignmentKind::Signal ||
          !branch.front().assignment.indices.empty() ||
          branch.front().assignment.selector || !branch.front().assignment.value)
        fail("each sampled set/reset branch must assign one whole signal");
      return branch.front().assignment;
    };
    const auto& firstWrite = directWrite(first.statements);
    const auto& secondWrite = directWrite(second.statements);
    const auto& dataWrite = directWrite(second.alternative);
    if (key(firstWrite.target) != key(dataWrite.target) || key(secondWrite.target) != key(dataWrite.target))
      fail("sampled set/reset branches must assign the same signal");

    const auto matchingEdge = [&](const Expr& condition) -> const vhdl::ProcessEdge* {
      if (condition.kind != Expr::Kind::Binary || condition.text != "=") return nullptr;
      const auto* signal = condition.left.get();
      const auto* level = condition.right.get();
      if (signal->kind == Expr::Kind::CharacterLiteral) std::swap(signal, level);
      if (signal->kind != Expr::Kind::Name || level->kind != Expr::Kind::CharacterLiteral) return nullptr;
      for (const auto& edge : process.sampledEdges)
        if (key(edge.signal) == key(*signal) && edge.level == level->text) return &edge;
      return nullptr;
    };
    const auto* firstEdge = matchingEdge(*first.condition);
    const auto* secondEdge = matchingEdge(*second.condition);
    if (!firstEdge || !secondEdge || firstEdge == secondEdge)
      fail("sampled set/reset priority conditions must match two assertion edges");
    const auto sensitivity = processSensitivity(process);
    const vhdl::ProcessEdge* clock = nullptr;
    std::set<SNLBitNet*> edgeNets;
    for (const auto& edge : process.sampledEdges) {
      const auto name = key(edge.signal);
      const auto selected = selection(name);
      const auto& object = objects_.at(selected.name);
      if (!sensitivity.names.contains(name) || selected.shape.types != std::vector<std::string>{"bit"} ||
          selected.shape.size() != 1 || !selected.shape.ranges.empty() ||
          !edgeNets.insert(object.value.bits[selected.offset]).second)
        fail("sampled set/reset edges must name distinct scalar bit signals in the sensitivity list");
      if (&edge != firstEdge && &edge != secondEdge) {
        clock = &edge;
        if (!object.input) fail("sampled set/reset clock must be an input");
      }
    }

    LocalBindings bindings(*this);
    addProcessDeclarations(process, bindings);
    const auto target = selection(dataWrite);
    const auto& object = objects_.at(target.name);
    if (object.input || object.constant || object.variable || !target.shape.size() ||
        target.shape.types.empty() || target.shape.types.back() != "bit" || !target.shape.fields.empty())
      fail("sampled set/reset requires a writable bit signal or packed bit array");
    const auto read = [&](const vhdl::Assignment& assignment) {
      const auto value = expression(*assignment.value, State{}, &target.shape);
      if (!compatible(target.shape, value.shape)) fail("sampled set/reset assignment target type mismatch");
      return value.bits;
    };
    const auto controlValue = [&](const vhdl::Assignment& assignment) {
      const auto bits = read(assignment);
      const auto value = constantValue(bits.front());
      if (!value || !std::all_of(bits.begin(), bits.end(), [&](auto* bit) {
            return constantValue(bit) == value;
          })) fail("sampled set/reset requires uniform binary control values");
      return *value;
    };
    const bool setFirst = controlValue(firstWrite);
    if (setFirst == controlValue(secondWrite)) fail("sampled set/reset requires opposite control values");
    const auto data = read(dataWrite);
    const auto* set = setFirst ? firstEdge : secondEdge;
    const auto* reset = setFirst ? secondEdge : firstEdge;
    auto* model = NLDB0::getOrCreateAsyncSetResetDFF(data.size(),
        {clock->level == "'0'", set->level == "'0'", reset->level == "'0'", setFirst, true});
    auto* flop = origin(SNLInstance::create(design_, model));
    const auto connect = [&](const char* pin, const vhdl::ProcessEdge& edge) {
      const auto selected = selection(key(edge.signal));
      flop->setTermNet(model->getScalarTerm(NLName(pin)), objects_.at(selected.name).value.bits[selected.offset]);
    };
    connect("C", *clock);
    connect("S", *set);
    connect("R", *reset);
    auto* d = model->getBusTerm(NLName("D"));
    auto* q = model->getBusTerm(NLName("Q"));
    std::string init;
    for (size_t i = 0; i < data.size(); ++i) {
      auto* bit = object.value.bits[target.offset + i];
      if (!drivers_.insert(bit).second) fail("multiple drivers for clocked signal");
      flop->setTermNet(d->getBitAtPosition(i), data[i]);
      flop->setTermNet(q->getBitAtPosition(i), bit);
      const auto initial = initialValues_.try_emplace(bit, constant(false)).first;
      init += initial->second->isConstant1() ? '1' : '0';
      initializedFlops_.insert(bit);
    }
    SNLInstParameter::create(flop, model->getParameter(NLName("INIT")),
        NLDB0::formatDFFInitValue(data.size(), init));
    removeProcessDeclarations(process);
  }

  void lowerProcess(const vhdl::ClockedProcess& process) {
    DiagnosticScope location(process.span);
    if (process.combinational) { lowerCombinationalProcess(process); return; }
    if (!process.sampledEdges.empty()) { lowerSampledSetReset(process); return; }
    const auto clockName = key(process.eventSignal);
    const bool falling = process.level == "'0'";
    if (falling && process.asynchronousReset)
      fail("falling-edge registers with asynchronous reset require an unsupported primitive capability");
    const auto sensitivity = processSensitivity(process);
    if (process.asynchronousReset) {
      const auto name = key(*process.resetSignal);
      auto reset = selection(name);
      if (name == clockName || !sensitivity.names.contains(name))
        fail("asynchronous reset must be distinct from the clock and present in sensitivity");
      if (!reset.shape.ranges.empty() || reset.shape.size() != 1 ||
          (reset.shape.types != std::vector<std::string>{"bit"} &&
           reset.shape.types != std::vector<std::string>{"std_logic"}))
        fail("asynchronous reset must name a scalar logic signal");
      if (!process.assignments.empty())
        fail("assignments outside an asynchronous clock/reset guard are unsupported");
    }
    LocalBindings bindings(*this);
    addProcessDeclarations(process, bindings);
    auto* clock = processClock(process, sensitivity);
    std::map<std::string, Bits> variableStorage;
    std::map<SNLBitNet*, std::optional<bool>> variableInitials;
    std::set<SNLBitNet*> unsupportedVariableInitials;
    const auto defaults = [&](const auto& self, const Shape& type) -> std::vector<int> {
      if (!type.ranges.empty()) {
        auto element = type;
        element.ranges.erase(element.ranges.begin());
        element.removeOuterType();
        const auto bits = self(self, element);
        std::vector<int> result;
        for (size_t i = 0; i < type.ranges.front().size(); ++i)
          result.insert(result.end(), bits.begin(), bits.end());
        return result;
      }
      if (!type.fields.empty()) {
        std::vector<int> result;
        for (const auto& [name, field] : type.fields) {
          const auto bits = self(self, *field);
          result.insert(result.end(), bits.begin(), bits.end());
        }
        return result;
      }
      if (type.integerWidth) {
        std::vector<int> bits;
        const auto value = static_cast<uint32_t>(type.integerLeft);
        for (size_t i = type.integerWidth; i > 0; --i)
          bits.push_back((value >> (i - 1)) & 1);
        return bits;
      }
      const bool binary = type.enumeration || type.types.back() == "bit" || type.types.back() == "boolean";
      return std::vector<int>(type.size(), binary ? 0 : -1);
    };
    for (const auto& declaration : process.variables) for (const auto& name : declaration.names) {
      auto& object = objects_.at(key(name));
      if (!object.value.shape.size()) {
        object.value.bits.clear();
        variableStorage.emplace(key(name), Bits{});
        continue;
      }
      auto* storage = this->declaration(
          SNLBusNet::create(design_, object.value.shape.size()-1, 0), name.span);
      Bits bits;
      auto initial = defaults(defaults, object.value.shape);
      if (declaration.initializer) {
        const auto value = expression(*declaration.initializer, State{}, &object.value.shape);
        for (size_t i = 0; i < initial.size(); ++i) {
          const auto bit = constantValue(value.bits[i]);
          initial[i] = bit ? int(*bit) : value.bits[i]->isConstantZ() ? -2 : -1;
        }
      }
      for (size_t i = 0; i < object.value.shape.size(); ++i) {
        auto* bit = storage->getBitAtPosition(i);
        bits.push_back(bit);
        variableInitials.emplace(bit, initial[i] >= 0 ? std::optional<bool>{initial[i] != 0} : std::nullopt);
        if (initial[i] == -2) unsupportedVariableInitials.insert(bit);
      }
      object.value.bits = bits;
      variableStorage.emplace(key(name), std::move(bits));
    }
    State state;
    for (const auto& [name, object] : objects_) {
      if (const auto memory = memories_.find(name); memory != memories_.end()) {
        if (memory->second.process == &process) {
          const auto& signature = memory->second.signature;
          state.memoryWrites[name] = {Bits(signature.abits, constant(false)),
              Bits(signature.width, constant(false)), constant(false), false,
              signature.independentWriteClocks ? Bits(signature.width, constant(false)) : Bits{}};
        }
      } else if (object.variable) state.variables[name] = object.value.bits;
      else if (!object.input && !object.constant) {
        state.scheduled[name] = object.value.bits;
        state.written[name].resize(object.value.bits.size(), false);
      }
    }
    auto resetState = state;
    SNLBitNet* resetActive = nullptr;
    validateLoopControl(process.statements);
    validateLoopControl(process.resetStatements);
    if (process.asynchronousReset) {
      resetActive = control(*process.resetSignal, process.resetLevel, state);
      statements(process.resetStatements, resetState);
    }
    if (!process.sensitivityList.empty()) statements(process.statements, state);
    else {
      auto data = state;
      for (const auto& assignment : process.assignments) assign(assignment, data);
      if (process.enableSignal) {
        auto enable = control(*process.enableSignal, process.enableLevel, state);
        merge(state, data, state, enable);
      } else state = data;
      if (process.resetSignal) {
        auto reset = state;
        for (const auto& assignment : process.resetAssignments) assign(assignment, reset);
        auto select = control(*process.resetSignal, process.resetLevel, state);
        merge(state, reset, state, select);
      }
    }
    std::set<SNLBitNet*> live;
    const auto traceVariableInputs = [&](const auto& self, SNLBitNet* net) -> void {
      if (!net || net->isConstant() || !live.insert(net).second) return;
      for (auto* term : net->getInstTerms()) if (term->getDirection() == SNLTerm::Direction::Output)
        for (auto* input : SNLDesignModeling::getCombinatorialInputs(term->getBitTerm()))
          self(self, term->getInstance()->getInstTerm(input)->getNet());
    };
    for (const auto& [name, bits] : state.scheduled)
      for (size_t i = 0; i < bits.size(); ++i) if (state.written.at(name)[i])
        traceVariableInputs(traceVariableInputs, bits[i]);
    for (const auto& [name, bits] : resetState.scheduled)
      for (size_t i = 0; i < bits.size(); ++i) if (resetState.written.at(name)[i])
        traceVariableInputs(traceVariableInputs, bits[i]);
    for (const auto& [name, write] : state.memoryWrites) if (write.assigned) {
      for (auto* bit : write.address) traceVariableInputs(traceVariableInputs, bit);
      for (auto* bit : write.data) traceVariableInputs(traceVariableInputs, bit);
      for (auto* bit : write.mask) traceVariableInputs(traceVariableInputs, bit);
      traceVariableInputs(traceVariableInputs, write.enable);
    }
    // Storage data may itself depend on another variable's incoming value.
    for (size_t previous = 0; previous != live.size();) {
      previous = live.size();
      for (const auto& [name, targets] : variableStorage)
        for (size_t i = 0; i < targets.size(); ++i) if (live.contains(targets[i])) {
          traceVariableInputs(traceVariableInputs, state.variables.at(name)[i]);
          traceVariableInputs(traceVariableInputs, resetState.variables.at(name)[i]);
        }
    }
    // A clocked process variable persists between activations. Only incoming
    // values used by the lowered graph require storage; immediate temporaries
    // whose incoming values are overwritten remain combinational.
    for (const auto& [name, targets] : variableStorage) {
      auto& written = state.written[name];
      written.resize(targets.size(), false);
      auto& resetWritten = resetState.written[name];
      resetWritten.resize(targets.size(), false);
      state.scheduled[name] = state.variables.at(name);
      resetState.scheduled[name] = resetState.variables.at(name);
      for (size_t i = 0; i < targets.size(); ++i) {
        const bool retained = live.contains(targets[i]);
        if (!retained) {
          // Dead conditional temporary merges may still mention the incoming
          // value; tie these unused cones rather than leaving dangling inputs.
          if (!targets[i]->getInstTerms().empty())
            drive(targets[i], variableInitials.at(targets[i]) ?
                constant(*variableInitials.at(targets[i])) : logicLiteral('X', {{"std_logic"}, {}}));
          continue;
        }
        if (unsupportedVariableInitials.contains(targets[i]))
          fail("retained variables do not support Z initializers");
        written[i] = true;
        if (const auto initial = variableInitials.at(targets[i])) initialValues_[targets[i]] = constant(*initial);
        resetWritten[i] = resetState.variables.at(name)[i] != targets[i];
      }
    }
    std::map<SNLBitNet*, bool> asynchronousValues;
    if (process.asynchronousReset) {
      for (auto& [name, bits] : state.scheduled) {
        const auto& targets = objects_.at(name).value.bits;
        for (size_t i = 0; i < bits.size(); ++i) {
          if (resetState.written.at(name)[i]) {
            const auto resetValue = constantValue(resetState.scheduled.at(name)[i]);
            if (!resetValue) fail("asynchronous reset assignments must produce constant binary values");
            asynchronousValues.emplace(targets[i], *resetValue);
            state.written.at(name)[i] = true;
          } else if (state.written.at(name)[i]) {
            // Bits omitted from the reset branch hold even on a clock edge
            // while reset is asserted. They do not acquire an invented reset.
            bits[i] = mux(resetActive, {targets[i]}, {bits[i]}).front();
          }
        }
      }
    }
    const auto resetKind = [&](SNLBitNet* net) {
      const auto found = asynchronousValues.find(net);
      return found == asynchronousValues.end() ? -1 : int(found->second);
    };
    for (const auto& [name, write] : state.memoryWrites) {
      if (falling) fail("falling-edge memory writes require an unsupported primitive capability");
      auto& memory = memories_.at(name);
      memory.write = write;
      memory.clock = clock;
    }
    for (const auto& [name, bits] : state.scheduled) {
      const auto& targets = objects_.at(name).value.bits;
      const auto& written = state.written.at(name);
      for (size_t first = 0; first < bits.size();) {
        if (!written[first]) { ++first; continue; }
        const bool initialized = initialValues_.contains(targets[first]);
        const auto asynchronousKind = resetKind(targets[first]);
        auto* busBit = dynamic_cast<SNLBusNetBit*>(targets[first]);
        size_t end = first + 1;
        while (busBit && end < bits.size() && written[end] &&
               initialValues_.contains(targets[end]) == initialized &&
               resetKind(targets[end]) == asynchronousKind) {
          auto* next = dynamic_cast<SNLBusNetBit*>(targets[end]);
          if (!next || next->getBus() != busBit->getBus()) break;
          ++end;
        }
        const auto width = end - first;
        auto* model = asynchronousKind < 0 ? (falling ? NLDB0::getOrCreateDFFN(width) : NLDB0::getOrCreateDFF(width)) :
            asynchronousKind == 1 ? NLDB0::getOrCreateDFFS(width) :
            process.resetLevel == "'0'" ? NLDB0::getOrCreateDFFRN(width) : NLDB0::getOrCreateDFFR(width);
        auto* flop = origin(SNLInstance::create(design_, model));
        flop->setTermNet(model->getScalarTerm(NLName("C")), clock);
        if (asynchronousKind >= 0) {
          const auto* pin = asynchronousKind == 1 ? "S" : process.resetLevel == "'0'" ? "RN" : "R";
          auto* reset = asynchronousKind == 0 && process.resetLevel == "'0'" ?
              objects_.at(key(*process.resetSignal)).value.bits.front() : resetActive;
          flop->setTermNet(model->getScalarTerm(NLName(pin)), reset);
        }
        std::string initialBits;
        for (size_t i = first; i < end; ++i) {
          auto* target = targets[i];
          if (!drivers_.insert(target).second) fail("multiple drivers for clocked signal");
          const auto position = end - 1 - i;
          SNLBitTerm* dataTerm = width == 1 ? static_cast<SNLBitTerm*>(model->getScalarTerm(NLName("D")))
              : model->getBusTerm(NLName("D"))->getBit(position);
          SNLBitTerm* outputTerm = width == 1 ? static_cast<SNLBitTerm*>(model->getScalarTerm(NLName("Q")))
              : model->getBusTerm(NLName("Q"))->getBit(position);
          flop->setTermNet(dataTerm, bits[i]);
          flop->setTermNet(outputTerm, target);
          if (initialized) {
            auto* initial = initialValues_.at(target);
            initialBits += initial->isConstant0() ? '0' : initial->isConstant1() ? '1' : initial->isConstantX() ? 'x' : 'z';
            initializedFlops_.insert(target);
          }
        }
        if (initialized)
          SNLInstParameter::create(flop, model->getParameter(NLName("INIT")),
              NLDB0::formatDFFInitValue(width, initialBits));
        first = end;
      }
    }
    if (!process.sensitivityList.empty()) {
      sensitivity_ = &sensitivity;
      for (const auto& assignment : process.assignments) concurrent(assignment, state);
      sensitivity_ = nullptr;
    }
    removeProcessDeclarations(process);
  }
  SNLBitNet* control(const vhdl::Name& name, const std::string& level, const State& state) {
    Expr expr;
    expr.kind = Expr::Kind::Name;
    expr.span = name.span;
    expr.canonical = key(name);
    auto value = expression(expr, state);
    if (!value.shape.ranges.empty() || (level != "'0'" && level != "'1'"))
      fail("control must compare a scalar signal to '0' or '1'");
    return level == "'1'" ? value.bits.front() : gate("not", value.bits.front());
  }

  bool captureIntent_ = false;
  VHDLIntentValue::List intentDeclarations_;
  std::map<std::string, VHDLIntentValue> intentBindings_;
  std::map<size_t, VHDLIntentValue> intentObjects_;
  std::map<const void*, VHDLIntentValue> intentNominalTypes_;
  std::map<const void*, VHDLIntentValue::List> intentRecordFields_;
  SNLDesign* design_;
  const vhdl::EntityDeclaration& entity_;
  const vhdl::ArchitectureBody& architecture_;
  const vhdl::DesignFile& syntax_;
  const LibraryContext& libraryContext_;
  NLLibrary* work_;
  GenericValues genericOverrides_;
  GenericValues resolvedGenerics_;
  std::string unboundComponent_;
  std::vector<SNLHDLParameter> specializationParameters_;
  std::function<GenericValue(const std::string&, const Shape*, const vhdl::ArrayTypeDeclaration*)> genericActual_;
  std::function<SNLDesign*(NLLibrary*, const std::string&, const GenericValues&)> build_;
  std::set<std::pair<const vhdl::PackageDeclaration*, std::string>> imported_;
  std::set<std::pair<std::string, std::string>> selectedBuiltins_;
  std::map<std::string, const vhdl::EntityDeclaration*> components_;
  bool unsigned_ = false, arith_ = false, numeric_ = false, signed_ = false;
  std::map<std::string, IntegerTable> integerTables_;
  std::map<std::string, const vhdl::ArrayTypeDeclaration*> arrayDeclarations_;
  std::set<std::string> instanceNames_;
  std::map<std::string, int64_t> integers_;
  std::map<std::string, std::string> strings_;
  std::map<std::string, double> reals_;
  std::set<std::string> locallyStaticIntegers_;
  SubtypeMap subtypes_;
  std::map<std::string, FunctionBinding> functions_;
  std::map<const vhdl::FunctionDeclaration*, FunctionEnvironment> localFunctionEnvironments_;
  std::map<std::string, bool> booleans_;
  std::set<const vhdl::ConstantDeclaration*> activeStaticConstants_;
  size_t staticDepth_ = 0;
  size_t runtimeDepth_ = 0;
  std::shared_ptr<size_t> runtimeSteps_ = std::make_shared<size_t>(0);
  std::shared_ptr<size_t> runtimeControlDepth_ = std::make_shared<size_t>(0);
  std::optional<vhdl::TypeMark> runtimeReturnType_;
  std::optional<Shape> runtimeReturnShape_;
  std::map<std::string, Shape> arrays_, records_;
  std::map<std::string, const vhdl::EnumerationTypeDeclaration*> enumerations_;
  std::map<std::string, size_t> recordOffsets_;
  std::map<std::string, size_t> arrayTypeOffsets_;
  std::map<std::string, Range> arrayTypeRanges_;
  std::map<std::string, Object> objects_;
  std::map<std::string, Range> integerParameterTargets_;
  std::map<std::string, std::vector<Value>> enumLiterals_;
  std::string objectPrefix_;
  std::vector<std::pair<std::string, Object>> generatedObjects_;
  std::map<std::string, Memory> memories_;
  std::map<std::string, SharedMemory> sharedMemories_;
  std::set<std::string> recordMemoryObjects_;
  std::set<SNLBitNet*> memoryStorageBits_;
  std::map<std::string, PendingSignal> pendingSignals_;
  bool initializerContext_ = false;
  std::shared_ptr<std::map<std::string, std::string>> initializationFiles_ =
      std::make_shared<std::map<std::string, std::string>>();
  bool textio_ = false;
  std::map<std::string, std::shared_ptr<std::ifstream>> files_;
  std::map<std::string, std::optional<std::string>> lines_;
  std::map<std::string, Selection> aliases_;
  std::map<std::pair<std::string, Bits>, SNLBitNet*> gates_;
  std::map<std::tuple<Bits, Bits, ArithmeticKind>, Bits> arithmetic_;
  std::map<std::pair<Bits, Bits>, SNLBitNet*> equalities_;
  std::map<std::tuple<SNLBitNet*, Bits, Bits, bool>, Bits> muxes_;
  std::map<std::pair<SNLDesign*, Bits>, Bits> tables_;
  std::set<SNLBitNet*> drivers_, reads_;
  std::map<SNLBitNet*, SNLBitNet*> initialValues_;
  std::set<SNLBitNet*> portInitialValues_;
  std::map<SNLBitNet*, std::pair<std::string, vhdl::SourceSpan>> initialDeclarations_;
  std::set<SNLBitNet*> initializedFlops_;
  std::set<std::string> libraries_{"std", "work"};
  const Sensitivity* sensitivity_ = nullptr;
  std::optional<SNLSourceStatement> statement_;
  std::set<SNLBitNet*>* processReads_ = nullptr;
  RTLConstructor* callerReadContext_ = nullptr;
  bool combinational_ = false;
  bool stdLogic_ = false;
  size_t steps_ = 0;
  SNLBitNet* zero_ = nullptr;
  SNLBitNet* one_ = nullptr;
  SNLBitNet* unknown_ = nullptr;
  SNLBitNet* highImpedance_ = nullptr;
  // Destroy first, while the symbol maps referenced by restoration remain live.
  std::unique_ptr<LocalBindings> interfaceBindings_;
};
}

bool requiresVHDLRTL(const vhdl::DesignFile& syntax) {
  if (!syntax.packages.empty()) return true;
  const auto rtlContext = [](const vhdl::ContextClause& context) {
    return std::any_of(context.uses.begin(), context.uses.end(), [](const auto& use) {
      return use.selectedName.size() == 3 && (key(use.selectedName[2]) != "all" ||
          key(use.selectedName[0]) != "ieee" ||
          key(use.selectedName[1]) == "std_logic_signed" ||
          key(use.selectedName[1]) == "std_logic_unsigned" ||
          key(use.selectedName[1]) == "std_logic_arith");
    }); // LCOV_EXCL_LINE: compiler-generated exception cleanup for the context predicate.
  };
  const auto extendedExpression = [](const auto& self, const Expr* expression) -> bool {
    return expression && ((expression->kind == Expr::Kind::IntegerLiteral && expression->text.find_first_of("#eE") != std::string::npos) ||
        expression->kind == Expr::Kind::Selected || expression->kind == Expr::Kind::Indexed || expression->kind == Expr::Kind::Call ||
        expression->kind == Expr::Kind::Others || expression->kind == Expr::Kind::Aggregate ||
        expression->kind == Expr::Kind::BitStringLiteral || expression->kind == Expr::Kind::Attribute ||
        ((expression->kind == Expr::Kind::CharacterLiteral || expression->kind == Expr::Kind::StringLiteral) &&
         expression->text.find_first_of("UXZWLH-uxzwlh") != std::string::npos) ||
        self(self, expression->left.get()) ||
        self(self, expression->right.get()) || self(self, expression->condition.get()));
  };
  for (const auto& entity : syntax.entities) {
    // All generic specialization uses the same resolver and naming policy.
    if (!entity.generics.empty()) return true;
    if (rtlContext(entity.context)) return true;
    for (const auto& generic : entity.generics)
      if (generic.type.constraint || !generic.defaultValue || extendedExpression(extendedExpression, generic.defaultValue.get()) ||
          key(generic.type.name) == "boolean" ||
          key(generic.type.name) == "bit_vector" || key(generic.type.name) == "std_logic_vector" ||
          key(generic.type.name) == "std_ulogic_vector" || key(generic.type.name) == "unsigned" ||
          key(generic.type.name) == "signed") return true;
    for (const auto& port : entity.ports) if (port.mode == vhdl::PortMode::Buffer ||
        port.mode == vhdl::PortMode::InOut ||
        key(port.type.name) == "boolean" || (port.type.constraint &&
        (port.type.constraint->attribute ||
         extendedExpression(extendedExpression, port.type.constraint->leftExpression.get()) ||
         extendedExpression(extendedExpression, port.type.constraint->rightExpression.get()))) || port.defaultValue || key(port.type.name) == "std_ulogic" || key(port.type.name) == "std_ulogic_vector" || key(port.type.name) == "unsigned" || key(port.type.name) == "signed") return true;
  }
  const auto extendedAssignment = [&](const vhdl::Assignment& assignment) {
    return assignment.selector || !assignment.indices.empty() || extendedExpression(extendedExpression, assignment.value.get());
  };
  for (const auto& architecture : syntax.architectures) {
    std::set<std::string> outputs;
    for (const auto& entity : syntax.entities) if (key(entity.name) == key(architecture.entity))
      for (const auto& port : entity.ports) if (port.mode == vhdl::PortMode::Out)
        for (const auto& name : port.names) outputs.insert(key(name));
    const auto readsOutput = [&](const auto& self, const Expr* expression) -> bool {
      if (!expression) return false;
      if (expression->kind == Expr::Kind::Name && outputs.contains(key(*expression))) return true;
      if (self(self, expression->left.get()) || self(self, expression->right.get()) || self(self, expression->condition.get())) return true;
      return std::any_of(expression->elements.begin(), expression->elements.end(),
          [&](const auto& element) { return self(self, element.get()); });
    };
    for (const auto& assignment : architecture.assignments)
      if (readsOutput(readsOutput, assignment.value.get())) return true;
    for (const auto& process : architecture.processes) for (const auto& assignment : process.assignments)
      if (readsOutput(readsOutput, assignment.value.get())) return true;
    if (!architecture.functions.empty() || !architecture.subtypes.empty() || !architecture.sharedVariables.empty()) return true;
    if (!architecture.arrayTypes.empty() || !architecture.recordTypes.empty() || !architecture.enumerationTypes.empty()) return true;
    if (rtlContext(architecture.context)) return true;
    if (!architecture.generates.empty() || !architecture.blocks.empty() || !architecture.components.empty() || !architecture.constants.empty()) return true;
    for (const auto& signal : architecture.signals) if (signal.initializer || key(signal.type.name) == "boolean" || key(signal.type.name) == "std_ulogic" || key(signal.type.name) == "std_ulogic_vector" || key(signal.type.name) == "unsigned" || key(signal.type.name) == "signed") return true;
    for (const auto& instance : architecture.instantiations) {
      if (key(instance.library) != "work" || std::any_of(instance.actualOpen.begin(), instance.actualOpen.end(),
          [](bool open) { return open; }) || std::any_of(instance.actualLiterals.begin(), instance.actualLiterals.end(),
          [](const auto& literal) { return bool(literal); }) || std::any_of(instance.actualIndices.begin(), instance.actualIndices.end(),
          [](const auto& indices) { return !indices.empty(); }) || instance.component || std::any_of(instance.formals.begin(), instance.formals.end(),
          [](const auto& formal) { return formal.has_value(); })) return true;
      // The structural loader requires every actual. Omitted trailing outputs
      // need the RTL loader's direction-aware association handling.
      for (const auto& entity : syntax.entities) if (key(entity.name) == key(instance.entity)) {
        size_t portCount = 0;
        for (const auto& port : entity.ports) portCount += port.names.size();
        if (instance.actuals.size() < portCount) return true;
      }
    }
    for (const auto& assignment : architecture.assignments)
      if (extendedAssignment(assignment)) return true;
    for (const auto& process : architecture.processes) {
      if (!process.constants.empty() || std::any_of(process.variables.begin(), process.variables.end(),
          [](const auto& variable) { return bool(variable.initializer); })) return true;
      if (process.combinational || !process.sensitivityList.empty()) return true;
      for (const auto& signal : architecture.signals)
        for (const auto& name : signal.names)
          if (key(name) == key(process.eventSignal)) return true;
      for (const auto& assignment : process.assignments)
        if (extendedAssignment(assignment)) return true;
      for (const auto& assignment : process.resetAssignments)
        if (extendedAssignment(assignment)) return true;
    }
  }
  return false;
}

SNLDesign* constructVHDLRTL(NLLibrary* library, const vhdl::DesignFile& syntax,
                          std::string_view top, std::string_view source,
                          const std::vector<VHDLLibrarySource>& libraries,
                          const VHDLSourceMap& sourceMap, const VHDLRTLWarning& warn,
                          const VHDLIntent::SessionPtr& intentSession,
                          NajaProgressReporter* progress, bool blackboxUnknownComponents,
                          const std::map<std::string, std::string>& generics) {
  std::vector<SNLDesign*> created;
  const LibraryContext context{library, libraries, syntax, sourceMap, warn, source, intentSession, progress,
      blackboxUnknownComponents, created};
  std::set<std::pair<NLLibrary*, std::string>> packages, bodies;
  for (const auto& package : syntax.packages) {
    DiagnosticScope location(package.name.span);
    const auto name = std::make_pair(context.owner(package.name.span.start.offset), key(package.name));
    if (!package.body && !packages.insert(name).second) fail("duplicate package");
    if (package.body && !bodies.insert(name).second)
      fail("duplicate package body or body without declaration");
  }
  for (const auto& package : syntax.packages) {
    DiagnosticScope location(package.name.span);
    if (package.body && !packages.contains(
        {context.owner(package.name.span.start.offset), key(package.name)}))
      fail("package body without declaration");
  }
  // Resolve package dependencies from the complete index before importing them.
  std::set<const vhdl::PackageDeclaration*> visiting, visited;
  std::function<void(const vhdl::PackageDeclaration&)> visitPackage;
  visitPackage = [&](const auto& package) {
    if (visited.contains(&package)) return;
    visiting.insert(&package);
    auto* owner = context.owner(package.name.span.start.offset);
    for (const auto& use : package.context.uses) {
      DiagnosticScope location(use.span);
      if (use.selectedName.size() != 3) continue;
      const auto libraryName = key(use.selectedName[0]);
      if (libraryName == "std" || libraryName == "ieee") continue;
      auto* target = context.resolve(owner, libraryName);
      const auto name = key(use.selectedName[1]);
      const vhdl::PackageDeclaration* dependency = nullptr;
      for (const auto& candidate : syntax.packages)
        if (!candidate.body && key(candidate.name) == name &&
            context.owner(candidate.name.span.start.offset) == target) dependency = &candidate;
      if (!dependency) fail("missing package: " + name);
      if (visiting.contains(dependency)) fail("package dependency cycle: " + name);
      visitPackage(*dependency);
    }
    visiting.erase(&package);
    visited.insert(&package);
  };
  for (const auto& package : syntax.packages) visitPackage(package);
  if (syntax.entities.empty() && syntax.architectures.empty()) {
    if (!generics.empty()) fail("no top entity for generic: " + generics.begin()->first);
    if (!top.empty()) fail("package source does not define a top entity");
    if (intentSession) {
      // Package-only loads have no SNL design or effective generic environment.
      const vhdl::EntityDeclaration entity;
      const vhdl::ArchitectureBody architecture;
      RTLConstructor catalogue(nullptr, entity, architecture, syntax, context, {}, {});
      catalogue.retainPackages(library);
    }
    return nullptr;
  }
  bool noRoot = false;
  std::string selected(top);
  for (char& c : selected) c = std::tolower(static_cast<unsigned char>(c));
  if (selected.empty()) {
    std::set<std::string> candidates;
    for (const auto& entity : syntax.entities)
      if (context.owner(entity.span.start.offset) == library) candidates.insert(key(entity.name));
    const auto removeChildren = [&](const auto& self, const auto& scope) -> void {
      for (const auto& instance : scope.instantiations)
        if (key(instance.library) == "work" ||
            context.resolve(library, key(instance.library)) == library) candidates.erase(key(instance.entity));
      for (const auto& generate : scope.generates) self(self, generate);
      for (const auto& block : scope.blocks) self(self, block);
      if constexpr (requires { scope.alternatives; })
        for (const auto& branch : scope.alternatives) self(self, branch);
    };
    for (const auto& architecture : syntax.architectures)
      if (context.owner(architecture.span.start.offset) == library) removeChildren(removeChildren, architecture);
    // With no root, follow a member of the cycle so elaboration reports the
    // offending reference, including its source location.
    if (candidates.empty()) {
      noRoot = true;
      for (const auto& entity : syntax.entities)
        if (context.owner(entity.span.start.offset) == library) {
          candidates.insert(key(entity.name));
          break;
        }
    }
    if (candidates.size() != 1)
      fail("cannot infer a unique RTL top entity; specify an explicit top");
    selected = *candidates.begin();
  }
  std::vector<NLLibrary*> namingLibraries;
  std::set<std::pair<NLLibrary*, std::string>> active;
  std::function<SNLDesign*(NLLibrary*, const std::string&, const GenericValues&)> build;
  build = [&](NLLibrary* owner, const std::string& name, const GenericValues& overrides) -> SNLDesign* {
    if (!active.insert({owner, name}).second) fail("entity dependency cycle (recursive RTL hierarchy): " + name);
    const vhdl::EntityDeclaration* entity = nullptr;
    const vhdl::ArchitectureBody* architecture = nullptr;
    for (const auto& candidate : syntax.entities) if (context.owner(candidate.span.start.offset) == owner && key(candidate.name) == name) {
      DiagnosticScope location(candidate.span);
      if (entity) fail("duplicate RTL entity");
      entity = &candidate;
    }
    for (const auto& candidate : syntax.architectures) if (context.owner(candidate.span.start.offset) == owner && key(candidate.entity) == name) {
      DiagnosticScope location(candidate.span);
      if (architecture) fail("multiple RTL architectures are unsupported");
      architecture = &candidate;
    }
    if (!entity || !architecture) fail("missing RTL entity or architecture: " + name);
    if (owner == library && name == selected && !overrides.empty()) {
      DiagnosticScope location(entity->name.span);
      std::set<std::string> declared;
      for (const auto& generic : entity->generics)
        for (const auto& formal : generic.names) declared.insert(key(formal));
      for (const auto& [id, value] : overrides)
        if (!declared.contains(id)) fail("unknown generic on top entity " + name + ": " + id);
    }
    // Resolve the full environment before looking up a specialization. Actuals
    // have already been evaluated in the parent; defaults use the entity scope.
    auto scratchDeleter = [](SNLDesign* design) { design->destroy(); };
    std::unique_ptr<SNLDesign, decltype(scratchDeleter)> scratch(
        SNLDesign::create(owner), scratchDeleter);
    RTLConstructor resolved(scratch.get(), *entity, *architecture, syntax, context, overrides, build);
    resolved.prepareEntity();
    auto parameters = resolved.specializationParameters();

    const bool hasDefaults = std::all_of(entity->generics.begin(), entity->generics.end(),
        [](const auto& generic) { return bool(generic.defaultValue); });
    if (hasDefaults) {
      try {
        RTLConstructor defaults(scratch.get(), *entity, *architecture, syntax, context, {}, build);
        defaults.prepareEntity();
        const auto& declared = defaults.specializationParameters();
        for (size_t i = 0; i < parameters.size(); ++i)
          parameters[i].isDefault = parameters[i].identity == declared[i].identity;
      } catch (const NLException&) {
        // The resolved environment above is valid. Unused defaults need not
        // elaborate; retain every resolved value in the specialization name.
      }
    }
    scratch.reset();
    std::set<std::string> sourceNames;
    for (const auto& candidate : syntax.entities)
      if (context.owner(candidate.span.start.offset) == owner) sourceNames.insert(key(candidate.name));
    if (std::find(namingLibraries.begin(), namingLibraries.end(), owner) == namingLibraries.end())
      namingLibraries.push_back(owner);
    const auto modelName = SNLHDLSpecialization::name(
        owner, key(entity->name), parameters, sourceNames, {}, owner == library && name == selected);
    const auto signature = std::string(source.substr(context.start(owner),
        std::max(entity->span.end.offset, architecture->span.end.offset) - context.start(owner))) + SNLHDLSpecialization::signature(parameters);
    if (auto* existing = owner->getSNLDesign(NLName(modelName))) {
      auto* property = dynamic_cast<RTLSourceProperty*>(existing->getProperty("VHDLRTLSource"));
      if (!property || property->signature != signature) fail("conflicting RTL design: " + modelName);
      if (!blackboxUnknownComponents && !property->unboundComponent.empty())
        fail("missing entity: " + property->unboundComponent);
      for (const auto& [path, previous] : property->initializationFiles) {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open()) fail("cannot open initialization file for cached design: " + path);
        const std::string current((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (file.bad() || current != previous)
          fail("initialization file changed for existing design; use a fresh library: " + path);
      }
      active.erase({owner, name});
      return existing;
    }
    auto* design = SNLDesign::create(owner, NLName(modelName));
    created.push_back(design);
    SNLHDLSpecialization::annotate(design, key(entity->name), parameters);
    sourceMap.annotate(design, entity->span, true);
    sourceMap.annotate(design, architecture->span);
    RTLConstructor constructor(design, *entity, *architecture, syntax, context, overrides, build);
    constructor.run();
    if (progress) progress->advance(name);
    SNLUtils::mergeRepeatedMuxSelections(design);
    RTLSourceProperty::attach(design, signature, constructor.getInitializationFiles(), constructor.getUnboundComponent());
    active.erase({owner, name});
    return design;
  };
  try {
    GenericValues overrides;
    for (const auto& [name, value] : generics) {
      auto id = name;
      for (char& c : id) c = std::tolower(static_cast<unsigned char>(c));
      if (overrides.contains(id)) fail("duplicate top generic: " + name);
      overrides[id].external = value;
    }
    auto* design = build(library, selected, overrides);
    if (noRoot) fail("cannot infer a unique RTL top entity; specify an explicit top");
    for (auto* owner : namingLibraries) SNLHDLSpecialization::finalizeNames(owner);
    return design;
  } catch (...) {
    for (auto* design : created) design->destroy();
    for (auto* owner : namingLibraries) SNLHDLSpecialization::finalizeNames(owner);
    throw;
  }
}
}
