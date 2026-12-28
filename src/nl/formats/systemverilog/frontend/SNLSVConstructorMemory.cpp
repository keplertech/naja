// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "SNLSVConstructorImpl.h"

namespace naja::NL::svconstructor {

size_t SNLSVConstructorImpl::getMemoryAddressWidth(size_t depth) const {
  size_t abits = 0;
  size_t limit = 1;
  while (limit < depth) {
    ++abits;
    limit <<= 1;
  }
  return std::max<size_t>(1, abits);
}

bool SNLSVConstructorImpl::getSupportedMemorySignature(
  const Type& type,
  NLDB0::MemorySignature& signature) const {
  const auto& canonical = type.getCanonicalType();
  if (!canonical.isUnpackedArray() || !canonical.hasFixedRange()) {
    return false;
  }
  const auto* elementType = canonical.getArrayElementType();
  if (!elementType) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& elementCanonical = elementType->getCanonicalType();
  if (!elementCanonical.isBitstreamType()) {
    return false; // LCOV_EXCL_LINE
  }
  const auto width = static_cast<size_t>(elementCanonical.getBitstreamWidth());
  const auto depth = static_cast<size_t>(canonical.getFixedRange().width());
  if (!width || !depth) {
    return false; // LCOV_EXCL_LINE
  }
  signature.width = width;
  signature.depth = depth;
  signature.abits = getMemoryAddressWidth(depth);
  return true;
}

bool SNLSVConstructorImpl::tryGetValueSymbolReference(
  const Expression& expr,
  const slang::ast::ValueSymbol*& symbol) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped || !slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    return false;
  }
  symbol = &stripped->as<slang::ast::ValueExpressionBase>().symbol;
  return true;
}

bool SNLSVConstructorImpl::tryGetRootValueSymbolReference(
  const Expression& expr,
  const slang::ast::ValueSymbol*& symbol) const {
  const Expression* current = stripConversions(expr);
  while (current) {
    if (slang::ast::ValueExpressionBase::isKind(current->kind)) {
      symbol = &current->as<slang::ast::ValueExpressionBase>().symbol;
      return true;
    }
    switch (current->kind) {
      case slang::ast::ExpressionKind::ElementSelect:
        current = &current->as<slang::ast::ElementSelectExpression>().value();
        continue;
      case slang::ast::ExpressionKind::RangeSelect:
        current = &current->as<slang::ast::RangeSelectExpression>().value();
        continue;
      case slang::ast::ExpressionKind::MemberAccess:
        current = &current->as<slang::ast::MemberAccessExpression>().value();
        continue;
      // LCOV_EXCL_START
      default:
        return false;
      // LCOV_EXCL_STOP
    }
  }
  return false; // LCOV_EXCL_LINE
}

const Expression* SNLSVConstructorImpl::getSelectionBaseExpression(const Expression& expr) const {
  const Expression* current = stripConversions(expr);
  while (current) {
    switch (current->kind) {
      case slang::ast::ExpressionKind::ElementSelect:
        current =
          stripConversions(current->as<slang::ast::ElementSelectExpression>().value());
        continue;
      case slang::ast::ExpressionKind::RangeSelect:
        current =
          stripConversions(current->as<slang::ast::RangeSelectExpression>().value());
        continue;
      case slang::ast::ExpressionKind::MemberAccess:
        current =
          stripConversions(current->as<slang::ast::MemberAccessExpression>().value());
        continue;
      default:
        return current;
    }
  }
  return nullptr; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::isValueSymbolReference(
  const Expression& expr,
  const slang::ast::ValueSymbol& symbol) const {
  const slang::ast::ValueSymbol* referenced = nullptr;
  return tryGetValueSymbolReference(expr, referenced) && referenced == &symbol;
}

bool SNLSVConstructorImpl::isConstantValueReferenceExpression(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped || !slang::ast::ValueExpressionBase::isKind(stripped->kind)) {
    return false;
  }
  const auto kind = stripped->as<slang::ast::ValueExpressionBase>().symbol.kind;
  return kind == SymbolKind::Parameter || kind == SymbolKind::EnumValue ||
         kind == SymbolKind::Specparam;
}

bool SNLSVConstructorImpl::shouldIgnoreTrackedLHS(
  const Expression* expr,
  const std::unordered_set<const slang::ast::ValueSymbol*>* ignoredSymbols) const {
  if (!expr || !ignoredSymbols || ignoredSymbols->empty()) {
    return false;
  }
  const slang::ast::ValueSymbol* symbol = nullptr;
  return tryGetRootValueSymbolReference(*expr, symbol) && ignoredSymbols->contains(symbol);
}

SNLBusNet* SNLSVConstructorImpl::getOrCreateNamedBusNet(
  SNLDesign* design,
  const std::string& baseName,
  size_t width,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto name = baseName.empty() ? std::string("tmp_bus") : baseName;
  int suffix = 0;
  while (true) {
    if (auto* existing = design->getNet(NLName(name))) {
      // LCOV_EXCL_START
      if (auto* bus = dynamic_cast<SNLBusNet*>(existing);
          bus && static_cast<size_t>(bus->getWidth()) == width) {
        return bus;
      }
      // LCOV_EXCL_STOP
    } else {
      auto* net = SNLBusNet::create(
        design,
        static_cast<NLID::Bit>(width - 1),
        0,
        NLName(name));
      annotateSourceInfo(net, sourceRange);
      return net;
    }
    name = baseName + "_" + std::to_string(suffix++); // LCOV_EXCL_LINE
  }
}

SNLScalarNet* SNLSVConstructorImpl::getOrCreateNamedScalarNet(
  SNLDesign* design,
  const std::string& baseName,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto name = baseName.empty() ? std::string("tmp_scalar") : baseName;
  int suffix = 0;
  while (true) {
    if (auto* existing = design->getNet(NLName(name))) {
      // LCOV_EXCL_START
      if (auto* scalar = dynamic_cast<SNLScalarNet*>(existing)) {
        return scalar;
      }
      // LCOV_EXCL_STOP
    } else {
      auto* net = SNLScalarNet::create(design, NLName(name));
      annotateSourceInfo(net, sourceRange);
      return net;
    }
    name = baseName + "_" + std::to_string(suffix++); // LCOV_EXCL_LINE
  }
}

bool SNLSVConstructorImpl::flattenConstantValueToBits(
  const slang::ConstantValue& value,
  std::vector<bool>& bits) const {
  if (!value) {
    return false; // LCOV_EXCL_LINE
  }
  if (value.isInteger()) {
    const auto& intValue = value.integer();
    if (intValue.hasUnknown()) {
      return false;
    }
    const size_t width = intValue.getBitWidth();
    bits.reserve(bits.size() + width);
    for (size_t bit = 0; bit < width; ++bit) {
      bits.push_back(static_cast<bool>(intValue[bit]));
    }
    return true;
  }
  if (value.isUnpacked()) {
    auto elements = value.elements();
    for (const auto& element : elements) {
      if (!flattenConstantValueToBits(element, bits)) {
        return false;
      }
    }
    return true;
  }
  slang::ConstantValue converted = value.convertToInt();
  if (converted && converted.isInteger()) {
    return flattenConstantValueToBits(converted, bits);
  }
  return false; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::resolveUnpackedConstantBits(
  SNLDesign* design,
  const slang::ConstantValue& constant,
  const Type& type,
  size_t targetWidth,
  std::vector<SNLBitNet*>& bits) {
  bits.clear();
  std::function<bool(const slang::ConstantValue&, const Type&)> appendValue =
    [&](const slang::ConstantValue& value, const Type& valueType) {
    const auto& canonical = valueType.getCanonicalType();
    if (value.isUnpacked()) {
      auto elements = value.elements();
      if (canonical.kind == SymbolKind::UnpackedStructType) {
        const auto& fields = canonical.as<slang::ast::UnpackedStructType>().fields;
        if (elements.size() != fields.size()) return false;
        for (size_t i = 0; i < fields.size(); ++i) {
          if (!appendValue(elements[i], fields[i]->getType())) return false;
        }
        return true;
      }
      const auto* elementType = canonical.getArrayElementType();
      if (!elementType) return false;
      for (auto it = elements.rbegin(); it != elements.rend(); ++it) {
        if (!appendValue(*it, *elementType)) return false;
      }
      return true;
    }
    if (!value.isInteger() || !canonical.isIntegral()) return false;
    const auto& integer = value.integer();
    for (slang::bitwidth_t bit = 0; bit < integer.getBitWidth(); ++bit) {
      bits.push_back(static_cast<SNLBitNet*>(getConstNet(design, integer[bit])));
    }
    return true;
  };
  if (appendValue(constant, type) && bits.size() == targetWidth) return true;
  // Callers validate the fixed width of this integral-leaf aggregate.
  // A mismatch requires an inconsistent constant/type pair from the AST.
  // LCOV_EXCL_START
  bits.clear();
  return false;
  // LCOV_EXCL_STOP
}

std::optional<size_t> SNLSVConstructorImpl::getExpressionBitstreamWidth(const Expression& expr) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  if (stripped->kind == slang::ast::ExpressionKind::Streaming) {
    const auto& stream = stripped->as<slang::ast::StreamingConcatenationExpression>();
    if (stream.isFixedSize() && stream.getBitstreamWidth() > 0) {
      return static_cast<size_t>(stream.getBitstreamWidth());
    }
    return std::nullopt;
  }
  const auto& canonical = stripped->type->getCanonicalType();
  // Storage offsets for unpacked structs are not bitstream-cast order.
  // Keep streams of these aggregates rejected until that permutation is lowered.
  if (containsUnpackedStruct(canonical) && getRepresentableTypeBitWidth(canonical)) {
    return std::nullopt;
  }
  const auto bitWidth = canonical.getBitstreamWidth();
  if (bitWidth <= 0) {
    // Non-bitstream / zero-width expression types are filtered by callers
    // before using this helper in parser-backed lowering paths.
    // LCOV_EXCL_START
    return std::nullopt;
    // LCOV_EXCL_STOP
  }
  return static_cast<size_t>(bitWidth);
}

std::optional<std::vector<bool>> SNLSVConstructorImpl::getConstantInitBits(
  const Expression& expr,
  const Symbol& evalSymbol,
  size_t totalWidth) const {
  // Evaluate the assignment conversion too: unsized literals can be wider
  // than an entry, and signed values must retain their context extension.
  const auto* stripped = &expr;
  const slang::ConstantValue* value = stripped->getConstant();
  slang::ConstantValue evaluatedValue;
  if (!value) {
    slang::ast::EvalContext evalContext(evalSymbol);
    evaluatedValue = stripped->eval(evalContext);
    if (evaluatedValue) {
      value = &evaluatedValue;
    }
  }
  if (!value) {
    return std::nullopt;
  }

  std::vector<bool> bits;
  if (!flattenConstantValueToBits(*value, bits)) {
    return std::nullopt;
  }
  if (bits.size() < totalWidth) {
    bits.resize(totalWidth, false);
  }
  if (bits.size() != totalWidth) {
    return std::nullopt;
  }
  return bits;
}

std::string SNLSVConstructorImpl::encodeInitBits(const std::vector<bool>& bits) const {
  std::string encoded;
  encoded.reserve(bits.size() + 32);
  encoded += std::to_string(bits.size());
  encoded += "'b";
  for (auto it = bits.rbegin(); it != bits.rend(); ++it) {
    encoded += *it ? '1' : '0';
  }
  return encoded;
}

std::optional<std::vector<char>> SNLSVConstructorImpl::getConstantDFFInitDigits(
  const Expression& expr,
  const Symbol& evalSymbol,
  size_t totalWidth) const {
  const auto* stripped = &expr;
  if (totalWidth == 0) {
    return std::nullopt; // LCOV_EXCL_LINE
  }

  const slang::ConstantValue* value = stripped->getConstant();
  slang::ConstantValue evaluatedValue;
  if (!value) {
    slang::ast::EvalContext evalContext(evalSymbol);
    evaluatedValue = stripped->eval(evalContext);
    if (evaluatedValue) {
      value = &evaluatedValue;
    }
  }
  if (!value) {
    return std::nullopt;
  }

  slang::ConstantValue convertedValue;
  if (!value->isInteger()) {
    // LCOV_EXCL_START
    // Parser-backed initial-register flows reject non-integral runtime
    // expressions before DFF INIT metadata is produced. Keep this fallback
    // for direct constant-evaluation callers.
    convertedValue = value->convertToInt();
    if (!convertedValue || !convertedValue.isInteger()) {
      return std::nullopt;
    }
    value = &convertedValue;
    // LCOV_EXCL_STOP
  }

  const auto resized = value->integer().resize(
    static_cast<slang::bitwidth_t>(totalWidth));
  std::vector<char> digits;
  digits.reserve(totalWidth);
  for (size_t bit = 0; bit < totalWidth; ++bit) {
    const auto bitValue = resized[static_cast<slang::bitwidth_t>(bit)];
    if (exactlyEqual(bitValue, slang::logic_t::x)) {
      digits.push_back('x');
    } else if (exactlyEqual(bitValue, slang::logic_t::z)) {
      digits.push_back('z');
    } else {
      digits.push_back(static_cast<bool>(bitValue) ? '1' : '0');
    }
  }
  return digits;
}

std::optional<std::string> SNLSVConstructorImpl::getDFFInitValueForOutputBits(
  const std::vector<SNLBitNet*>& outputBits) {
  if (outputBits.empty()) {
    return std::nullopt; // LCOV_EXCL_LINE
  }
  bool hasExplicitInit = false;
  std::string msbDigits;
  msbDigits.reserve(outputBits.size());
  for (auto it = outputBits.rbegin(); it != outputBits.rend(); ++it) {
    char digit = 'x';
    if (auto found = dffInitDigitByOutputBit_.find(*it);
        found != dffInitDigitByOutputBit_.end()) {
      digit = found->second.digit;
      hasExplicitInit = true;
    }
    msbDigits.push_back(digit);
  }
  if (!hasExplicitInit) {
    return std::nullopt;
  }
  return NLDB0::formatDFFInitValue(outputBits.size(), msbDigits);
}

void SNLSVConstructorImpl::attachDFFInitParameter(
  SNLInstance* inst,
  const std::vector<SNLBitNet*>& outputBits) {
  if (!inst) {
    return; // LCOV_EXCL_LINE
  }
  if (createdRegisters_) createdRegisters_->push_back(inst);
  auto* model = inst->getModel();
  auto* initParam = model ? model->getParameter(NLName("INIT")) : nullptr;
  if (!initParam) {
    return;
  }
  auto initValue = getDFFInitValueForOutputBits(outputBits);
  if (!initValue) {
    return;
  }
  for (auto* bit : outputBits) {
    if (auto found = dffInitDigitByOutputBit_.find(bit);
        found != dffInitDigitByOutputBit_.end()) {
      found->second.consumed = true;
    }
  }
  SNLInstParameter::create(inst, initParam, *initValue);
}

const slang::ast::CallExpression* SNLSVConstructorImpl::getReadMemoryCall(const Statement& stmt) const {
  const auto* current = unwrapStatement(stmt);
  if (!current || current->kind != slang::ast::StatementKind::ExpressionStatement) return nullptr;
  const auto* expr = stripConversions(current->as<slang::ast::ExpressionStatement>().expr);
  if (!expr || expr->kind != slang::ast::ExpressionKind::Call) return nullptr;
  const auto& call = expr->as<slang::ast::CallExpression>();
  return call.isSystemCall() &&
    (call.getSubroutineName() == "$readmemh" || call.getSubroutineName() == "$readmemb") ? &call : nullptr;
}

const SNLSVConstructorImpl::ReadMemoryImage* SNLSVConstructorImpl::readMemoryFile(const slang::ast::CallExpression& call, std::string& reason) {
  auto [it, inserted] = readMemoryImages_.try_emplace(&call);
  auto& image = it->second;
  if (!inserted) return image.valid ? &image : nullptr;
  const auto fail = [&](const std::string& message) -> const ReadMemoryImage* {
    reason = message;
    reportUnsupportedError(message, getSourceRange(call));
    return nullptr;
  };
  const auto args = call.arguments();
  const auto* target = args.size() < 2 ? nullptr : stripConnectionLValueArgConversions(*args[1], true);
  if (!target || !tryGetValueSymbolReference(*target, image.symbol) || !image.symbol) {
    return fail("readmem requires a fixed unpacked array target");
  }
  const auto& type = image.symbol->getType().getCanonicalType();
  if (!type.isUnpackedArray() || !type.hasFixedRange() ||
      !type.getArrayElementType()->isIntegral()) {
    return fail("readmem requires a one-dimensional array of integral words");
  }
  const auto width = static_cast<size_t>(type.getArrayElementType()->getBitWidth());
  const auto range = type.getFixedRange();
  const bool fourState = type.getArrayElementType()->isFourState();
  if (!fourState) {
    // Two-state variables begin at zero, including words omitted from a
    // file or left untouched when the file cannot be opened.
    for (int64_t index = std::min(range.left, range.right);
         index <= std::max(range.left, range.right); ++index) {
      image.words.emplace_back(static_cast<int32_t>(index), std::string(width, '0'));
    }
  }
  int32_t start = std::min(range.left, range.right);
  int32_t end = std::max(range.left, range.right);
  if ((args.size() > 2 && !getConstantInt32(*args[2], start)) ||
      (args.size() > 3 && !getConstantInt32(*args[3], end)) ||
      !range.containsPoint(start) || !range.containsPoint(end)) {
    return fail("readmem address bounds must be constant addresses within the array");
  }
  const auto* filenameExpr = stripConversions(*args[0]);
  std::string filename;
  if (filenameExpr->kind == slang::ast::ExpressionKind::StringLiteral) {
    filename = filenameExpr->as<slang::ast::StringLiteral>().getValue();
  } else {
    if (expressionReferencesRuntimeValueSymbol(*args[0])) {
      return fail("readmem filename must be a constant string");
    }
    const auto* symbol = getConstantEvalSymbol(*args[0]);
    slang::ast::EvalContext context(symbol ? *symbol : *image.symbol);
    auto value = args[0]->eval(context).convertToStr();
    if (!value || !value.isString()) return fail("readmem filename must be a constant string");
    filename = value.str();
  }
  if (filename.find('\0') != std::string::npos) return fail("readmem filename contains a NUL byte");
  std::vector<std::filesystem::path> candidates {filename};
  if (auto info = getSourceInfo(getSourceRange(call))) {
    candidates.push_back(std::filesystem::path(info->file).parent_path() / filename);
  }
  std::ifstream input;
  std::filesystem::path path;
  for (const auto& candidate : candidates) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(candidate, error)) continue;
    input.open(candidate);
    if (input) { path = candidate; break; }
    input.clear();
  }
  if (path.empty() && driver_ && !filename.empty()) {
    // Use the driver's resolved include search paths, including -I and
    // +incdir arguments supplied through nested file lists.
    auto& manager = driver_->sourceManager;
    if (auto buffer = manager.readHeader(filename, call.sourceRange.start(), nullptr, false, {})) {
      const auto candidate = std::filesystem::path(manager.getRawFileName(buffer->id));
      input.open(candidate);
      if (input) path = candidate;
    }
  }
  if (path.empty()) {
    reportWarning("readmem_file_not_found", "cannot open readmem file '" + filename + "'; leaving memory uninitialized",
      getSourceRange(call));
    image.valid = true;
    return &image;
  }
  const std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  size_t position = 0, line = 1;
  std::unordered_map<int32_t, size_t> wordPositions;
  for (size_t word = 0; word < image.words.size(); ++word) wordPositions.emplace(image.words[word].first, word);
  int64_t address = start;
  const int step = start <= end ? 1 : -1;
  const auto inRange = [&](int64_t index) {
    return index >= std::min(start, end) && index <= std::max(start, end);
  };
  const auto fileError = [&](size_t atLine, const std::string& message) {
    return fail(path.string() + ":" + std::to_string(atLine) + ": " + message);
  };
  while (position < contents.size()) {
    const char c = contents[position];
    if (std::isspace(static_cast<unsigned char>(c))) {
      line += c == '\n'; ++position; continue;
    }
    if (contents.compare(position, 2, "//") == 0) {
      while (position < contents.size() && contents[position] != '\n') ++position;
      continue;
    }
    if (contents.compare(position, 2, "/*") == 0) {
      const auto commentLine = line;
      position += 2;
      while (position < contents.size() && contents.compare(position, 2, "*/") != 0) {
        line += contents[position++] == '\n';
      }
      if (position == contents.size()) return fileError(commentLine, "unterminated readmem comment");
      position += 2; continue;
    }
    const auto tokenLine = line;
    const bool addressRecord = c == '@';
    if (addressRecord) ++position;
    const auto begin = position;
    while (position < contents.size() &&
           !std::isspace(static_cast<unsigned char>(contents[position])) &&
           contents.compare(position, 2, "//") != 0 && contents.compare(position, 2, "/*") != 0) ++position;
    std::string token;
    for (size_t i = begin; i < position; ++i) if (contents[i] != '_') token.push_back(contents[i]);
    if (token.empty()) return fileError(tokenLine, "empty readmem address or word");
    const unsigned radix = addressRecord || call.getSubroutineName() == "$readmemh" ? 16 : 2;
    if (addressRecord) {
      uint64_t value = 0;
      for (char digit : token) {
        const auto lower = static_cast<char>(std::tolower(static_cast<unsigned char>(digit)));
        const unsigned number = lower >= '0' && lower <= '9' ? lower - '0' :
          lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : 16;
        if (number >= 16 || value > (std::numeric_limits<uint32_t>::max() - number) / 16) {
          return fileError(tokenLine, "invalid readmem address");
        }
        value = value * 16 + number;
      }
      address = static_cast<int64_t>(value);
      if (!inRange(address)) return fileError(tokenLine, "readmem address out of range");
      continue;
    }
    if (!inRange(address)) return fileError(tokenLine, "too many readmem words for the address range");
    std::string digits;
    for (auto digit = token.rbegin(); digit != token.rend(); ++digit) {
      const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(*digit)));
      const unsigned number = lower >= '0' && lower <= '9' ? lower - '0' :
        lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : 16;
      if (lower != 'x' && lower != 'z' && number >= radix) return fileError(tokenLine, "invalid readmem digit");
      for (unsigned bit = 0; bit < (radix == 16 ? 4u : 1u); ++bit) {
        digits.push_back(lower == 'x' || lower == 'z' ? lower : ((number >> bit) & 1u) ? '1' : '0');
      }
    }
    // File words are zero-padded, even when their first digit is X/Z;
    // they do not use the extension rules for based source literals.
    digits.resize(width, '0');
    if (!fourState) {
      for (auto& digit : digits) if (digit == 'x' || digit == 'z') digit = '0';
    }
    auto [word, newAddress] = wordPositions.emplace(static_cast<int32_t>(address), image.words.size());
    if (newAddress) image.words.emplace_back(static_cast<int32_t>(address), std::move(digits));
    else image.words[word->second].second = std::move(digits);
    address += step;
  }
  image.valid = true;
  return &image;
}

bool SNLSVConstructorImpl::analyzeDFFInitialBlock(
  SNLDesign* design,
  const slang::ast::ProceduralBlockSymbol& block,
  std::string& failureReason) {
  std::vector<std::pair<SNLBitNet*, DFFInitBit>> pendingInitBits;
  // Position of each assigned bit in pendingInitBits.
  std::unordered_map<SNLBitNet*, size_t> seenLHSBits;
  bool allBlocking = true;
  auto analyzeAssignment = [&](const Expression& lhs, const AssignAction& action) -> bool {
    const slang::ast::ValueSymbol* rootSymbol = nullptr;
    if (!tryGetRootValueSymbolReference(lhs, rootSymbol) || !rootSymbol ||
        rootSymbol->kind != SymbolKind::Variable) {
      // LCOV_EXCL_START
      failureReason = "initial assignment target is not a register variable";
      return false;
      // LCOV_EXCL_STOP
    }

    if (inferredMemoryByStateSymbol_.contains(rootSymbol)) return true;
    std::vector<SNLBitNet*> lhsBits;
    if (!resolveAssignmentLHSBits(design, lhs, lhsBits, &failureReason, true) ||
        lhsBits.empty()) {
      // LCOV_EXCL_START
      if (failureReason.empty()) {
        failureReason = "unable to resolve initial register assignment target";
      }
      return false;
      // LCOV_EXCL_STOP
    }

    auto digits = getConstantDFFInitDigits(*action.rhs, *rootSymbol, lhsBits.size());
    if (!digits || digits->size() != lhsBits.size()) {
      // LCOV_EXCL_START
      failureReason = "initial register value is not a constant integral value";
      return false;
      // LCOV_EXCL_STOP
    }

    allBlocking = allBlocking &&
                  action.scheduling == ProceduralAssignmentScheduling::Blocking;
    for (size_t bit = 0; bit < lhsBits.size(); ++bit) {
      const DFFInitBit init {(*digits)[bit], &block, nullptr, false};
      const auto [seen, isNew] = seenLHSBits.emplace(lhsBits[bit], pendingInitBits.size());
      if (!isNew && allBlocking) {
        // Blocking assignments of one block run in order: the last one stays.
        pendingInitBits[seen->second].second = init;
        continue;
      }
      if (!isNew || dffInitDigitByOutputBit_.contains(lhsBits[bit])) {
        failureReason = "multiple initial register assignments target the same bit";
        return false;
      }
      pendingInitBits.emplace_back(lhsBits[bit], init);
    }
    return true;
  };
  bool sawReadMemory = false;
  const auto analyzeReadMemory = [&](const ReadMemoryImage& image) {
    sawReadMemory = true;
    auto* net = getLoweredValueSymbolNet(design, *image.symbol);
    if (!net) return false;
    const auto bits = collectBits(net);
    const auto range = image.symbol->getType().getCanonicalType().getFixedRange();
    for (const auto& [index, digits] : image.words) {
      const auto offset = static_cast<size_t>(range.translateIndex(index)) * digits.size();
      for (size_t bit = 0; bit < digits.size(); ++bit) {
        auto* target = bits[offset + bit];
        if (!seenLHSBits.emplace(target, pendingInitBits.size()).second ||
            dffInitDigitByOutputBit_.contains(target)) {
          failureReason = "multiple initial register assignments target the same bit";
          return false;
        }
        pendingInitBits.emplace_back(target, DFFInitBit{digits[bit], &block, nullptr, false});
      }
    }
    return true;
  };
  if (!visitConstantInitialAssignments(getBlockBody(block), analyzeAssignment, failureReason, true, analyzeReadMemory)) {
    return false;
  }
  if (pendingInitBits.empty() && !sawReadMemory) {
    failureReason = "initial block has no constant register assignments";
    return false;
  }
  // Commit only after every statement and target bit has been validated.
  for (const auto& [bit, init] : pendingInitBits) {
    dffInitDigitByOutputBit_.emplace(bit, init);
  }
  reportUnsupportedWarning(
    "lowered_initial_register_init",
    "lowering constant initial register assignment as DFF INIT metadata",
    getSourceRange(block));
  return true;
}

void SNLSVConstructorImpl::analyzeDFFDeclarationInitializers(SNLDesign* design, const InstanceBodySymbol& body) {
  std::vector<const slang::ast::VariableSymbol*> variables;
  // The initial value of an output of a checker is written with the port and
  // is the initial value of a variable (IEEE 1800-2017, 17.2).
  std::unordered_map<const slang::ast::VariableSymbol*, const Expression*> outputInitial;
  // A variable of a checker of a two-state type without an initial value
  // starts at 0 (IEEE 1800-2017, 6.8, Table 6-7). For property checking
  // only, and not for a free variable. A register of a module without a
  // written start value keeps any start value.
  std::vector<const slang::ast::VariableSymbol*> zeros;
  const auto startsAtZero = [&](const slang::ast::VariableSymbol& variable) {
    return options_.preserveAssertions && isInChecker(variable) &&
      variable.lifetime == slang::ast::VariableLifetime::Static &&
      !variable.flags.has(slang::ast::VariableFlags::CheckerFreeVariable) &&
      variable.getType().isIntegral() && !variable.getType().isFourState();
  };
  auto collectVariable = [&](const Symbol& sym) {
    if (sym.kind == SymbolKind::FormalArgument &&
        sym.getParentScope()->asSymbol().kind == SymbolKind::CheckerInstanceBody) {
      const auto& checker =
        sym.getParentScope()->asSymbol().as<slang::ast::CheckerInstanceBodySymbol>();
      if (!checker.parentInstance) return; // LCOV_EXCL_LINE
      for (const auto& connection : checker.parentInstance->getPortConnections()) {
        if (&connection.formal != &sym) continue;
        const auto& output = sym.as<slang::ast::VariableSymbol>();
        if (!connection.getOutputInitialExpr()) {
          if (sym.as<slang::ast::FormalArgumentSymbol>().direction ==
                slang::ast::ArgumentDirection::Out && startsAtZero(output))
            zeros.push_back(&output);
          continue;
        }
        outputInitial.emplace(&output, connection.getOutputInitialExpr());
        variables.push_back(&output);
      }
      return;
    }
    if (sym.kind != SymbolKind::Variable) {
      return;
    }
    const auto& variable = sym.as<slang::ast::VariableSymbol>();
    if (variable.flags.has(slang::ast::VariableFlags::Const)) {
      return;
    }
    if (!variable.getInitializer()) {
      if (startsAtZero(variable)) zeros.push_back(&variable);
      return;
    }
    variables.push_back(&variable);
  };
  visitElaboratedNonGenerateMembers(body, collectVariable);

  for (const auto* variable : variables) {
    if (!variable) {
      continue; // LCOV_EXCL_LINE
    }
    auto* net = getLoweredValueSymbolNet(design, *variable);
    if (!net) {
      continue; // LCOV_EXCL_LINE - declaration variables are lowered before this pass
    }
    auto bits = collectBits(net);
    if (bits.empty()) {
      continue; // LCOV_EXCL_LINE - lowered scalar/bus nets always expose bits
    }
    const auto written = outputInitial.find(variable);
    auto digits = getConstantDFFInitDigits(
      written != outputInitial.end() ? *written->second : *variable->getInitializer(),
      *variable, bits.size());
    if (!digits || digits->size() != bits.size()) {
      continue;
    }
    bool hasConflict = false;
    for (auto* bit : bits) {
      if (dffInitDigitByOutputBit_.contains(bit)) {
        // LCOV_EXCL_START - declaration variables are visited once per lowered net
        hasConflict = true;
        break;
        // LCOV_EXCL_STOP
      }
    }
    if (hasConflict) {
      continue; // LCOV_EXCL_LINE
    }
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      dffInitDigitByOutputBit_.emplace(
        bits[bit],
        DFFInitBit{(*digits)[bit], nullptr, variable, false});
    }
  }
  for (const auto* variable : zeros) {
    auto* net = getLoweredValueSymbolNet(design, *variable);
    if (!net) continue;
    for (auto* bit : collectBits(net)) dffInitDigitByOutputBit_.emplace(bit, DFFInitBit{'0'});
  }
}

slang::analysis::AnalysisManager& SNLSVConstructorImpl::getDriverAnalysis() {
  if (!driverAnalysis_) {
    driverAnalysis_ = std::make_unique<slang::analysis::AnalysisManager>();
    compilation_->freeze();
    const auto guard = slang::ScopeGuard([&]() { compilation_->unfreeze(); });
    driverAnalysis_->analyze(*compilation_);
  }
  return *driverAnalysis_;
}

bool SNLSVConstructorImpl::hasMixedInitializerDrivers(const slang::ast::VariableSymbol& variable) {
  std::vector<const slang::analysis::ValueDriver*> drivers;
  for (const auto* driver : getDriverAnalysis().getDrivers(variable)) {
    if (driver->flags.has(slang::analysis::DriverFlags::Initializer)) continue;
    const auto [low, high] = driver->getBounds();
    for (const auto* other : drivers) {
      const auto [otherLow, otherHigh] = other->getBounds();
      // Preserve the established DFF initialization path for clocked
      // writers; a combinational or structural writer cannot share it.
      const bool mixed = driver->kind != other->kind ||
        loweredCombinationalBlocks_.contains(driver->containingSymbol.get()) !=
          loweredCombinationalBlocks_.contains(other->containingSymbol.get());
      if (mixed && driver->containingSymbol != other->containingSymbol &&
          low <= otherHigh && otherLow <= high) return true;
    }
    drivers.push_back(driver);
  }
  return false;
}

bool SNLSVConstructorImpl::isAssignedIn(
  const slang::ast::ValueSymbol& variable, slang::ast::ProceduralBlockKind kind) {
  for (const auto* driver : getDriverAnalysis().getDrivers(variable)) {
    const auto* owner = driver->containingSymbol.get();
    if (owner->kind == SymbolKind::ProceduralBlock &&
        owner->as<slang::ast::ProceduralBlockSymbol>().procedureKind == kind) {
      return true;
    }
  }
  return false;
}

void SNLSVConstructorImpl::createFreeVariableAssumption(
  SNLDesign* design,
  const slang::ast::VariableSymbol& variable,
  const std::vector<SNLBitNet*>& bits,
  const std::string& what,
  const std::string& text) {
  // The name of the variable below the module that holds the checker.
  std::string prefix;
  for (const auto* scope = variable.getParentScope(); scope;
       scope = scope->asSymbol().getHierarchicalParent()) {
    if (scope->asSymbol().kind == SymbolKind::InstanceBody) {
      prefix = scope->asSymbol().getHierarchicalPath() + ".";
      break;
    }
  }
  const auto path = variable.getHierarchicalPath();
  NLDB0::FormalProperty property;
  property.kind = NLDB0::FormalProperty::Kind::Assume;
  property.sourceFormat = "systemverilog";
  property.text = text;
  property.statementText = text;
  property.originalText = text;
  property.bindings.push_back(
    {path.starts_with(prefix) ? path.substr(prefix.size()) : path,
     specializationType(variable.getType()), 0, bits.size(),
     variable.getType().isSigned(), variable.getType().isFourState()});
  auto* model = NLDB0::getOrCreateFormalProperty(bits.size());
  NLName name(sanitizeName(path + "." + what));
  if (design->getInstance(name)) name = NLName();
  auto* instance = SNLInstance::create(design, model, name);
  NLDB0::setFormalProperty(instance, property);
  connectInstanceTermBits(instance, NLDB0::getFormalPropertyData(model), bits);
  annotateSourceInfo(instance, getSourceRange(variable));
  bindLiveASTLink(instance, variable);
}

bool SNLSVConstructorImpl::lowerNonStateVariableInitializer(
  SNLDesign* design, const slang::ast::VariableSymbol& variable) {
  auto* net = getLoweredValueSymbolNet(design, variable);
  if (!net) return false;
  const auto bits = collectBits(net);
  auto digits = getConstantDFFInitDigits(*variable.getInitializer(), variable, bits.size());
  if (!digits || bits.empty()) return false;

  // Slang's whole-design driver analysis includes port connections, function
  // side effects and hierarchical writes. Connectivity alone cannot prove
  // that a declaration has no writer in another elaborated scope.
  std::vector<const Symbol*> owners(bits.size(), nullptr);
  // The bits whose register has the start value: a variable keeps the value
  // of its declaration until something assigns it (IEEE 1800-2017, 6.8 and
  // 10.5), so each bit that nothing assigns is that constant, whatever the
  // other bits are.
  std::vector<bool> held(bits.size(), false);
  bool anyHeld = false;
  for (size_t bit = 0; bit < bits.size(); ++bit) {
    const auto found = dffInitDigitByOutputBit_.find(bits[bit]);
    held[bit] = found != dffInitDigitByOutputBit_.end() && found->second.consumed &&
      found->second.variable == &variable;
    anyHeld = anyHeld || held[bit];
  }
  bool driven = false;
  for (const auto* driver : getDriverAnalysis().getDrivers(variable)) {
    using namespace slang::analysis;
    if (driver->flags.has(DriverFlags::Initializer)) continue;
    if (driver->flags.has(DriverFlags::InputPort | DriverFlags::OutputPort |
                          DriverFlags::ViaIndirectPort | DriverFlags::ClockVar)) return false;
    const auto* owner = driver->containingSymbol.get();
    const auto [low, high] = driver->getBounds();
    if (high >= bits.size()) return false;
    if (driver->kind == DriverKind::Procedural) {
      if (!loweredCombinationalBlocks_.contains(owner)) {
        // A block of registers: each bit it writes has to be one.
        for (size_t bit = low; bit <= high; ++bit) {
          if (!held[bit]) return false;
        }
        continue;
      }
      const auto& block = owner->as<slang::ast::ProceduralBlockSymbol>();
      const Statement* statement = &getBlockBody(block);
      if (block.procedureKind == slang::ast::ProceduralBlockKind::Always) {
        const auto* timed = findTimedStatement(*statement);
        if (!timed) return false;
        statement = &timed->stmt;
      }
      const auto definite = makeProceduralAssignedBitMask(
        design, *statement, *getTrackedAlwaysCombLHS(driver->path.lsp), bits, nullptr, true);
      for (size_t bit = low; bit <= high; ++bit) {
        if (!definite[bit]) return false;
      }
    } else if (owner->kind != SymbolKind::ContinuousAssign) {
      return false;
    }
    for (size_t bit = low; bit <= high; ++bit) {
      if (held[bit] || (owners[bit] && owners[bit] != owner)) return false;
      owners[bit] = owner;
      driven = true;
    }
  }
  const auto constant = [&](size_t bit) {
    const auto type = (*digits)[bit] == '0' ? SNLNet::Type::Assign0 :
      (*digits)[bit] == '1' ? SNLNet::Type::Assign1 :
      (*digits)[bit] == 'z' ? SNLNet::Type::AssignZ : SNLNet::Type::AssignX;
    createAssignInstance(design, getSingleBitNet(getConstNet(design, type)), bits[bit],
                         getSourceRange(variable));
  };
  if (driven || anyHeld) {
    if (variable.flags.has(slang::ast::VariableFlags::CheckerFreeVariable)) return false;
    bool left = false;
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      if (owners[bit] || held[bit]) continue;
      constant(bit);
      left = true;
    }
    reportUnsupportedWarning(
      left ? "lowered_variable_declaration_init_constant_bits"
           : "ignored_variable_declaration_init_combinational",
      left ? "lowering the never-written bits of a variable declaration initializer as constant "
             "drivers"
           : "ignoring constant variable declaration initializer on a fully combinational "
             "destination",
      getSourceRange(variable));
  } else if (variable.flags.has(slang::ast::VariableFlags::CheckerFreeVariable)) {
    // IEEE 1800-2017, 17.7 and F.3.4.6: a free variable of a checker that is
    // never assigned has its initial value in the first time step only and
    // any value in every later one. The variable stays without a driver, a
    // free value, and the initial value is kept as the assumption that the
    // annex gives for it, on the first step. The reader of the properties
    // finds the declaration behind it.
    if (std::any_of(bits.begin(), bits.end(),
                    [](auto* bit) { return !bit->getComponents().empty(); })) {
      createFreeVariableAssumption(design, variable, bits, "initial_value",
        std::string(variable.name) + " === " +
          (variable.getInitializer()->syntax
             ? variable.getInitializer()->syntax->toString() : std::string("its initial value")));
    }
  } else {
    for (size_t bit = 0; bit < bits.size(); ++bit) {
      constant(bit);
    }
    reportUnsupportedWarning(
      "lowered_variable_declaration_init_constant",
      "lowering never-written constant variable declaration initializer as a constant driver",
      getSourceRange(variable));
  }
  loweredVariableInitializers_.insert(&variable);
  return true;
}

void SNLSVConstructorImpl::finalizeLoweredVariableDeclarationInitializers() {
  std::unordered_map<const slang::ast::VariableSymbol*, bool> consumedByVariable;
  for (const auto& [bit, initBit] : dffInitDigitByOutputBit_) {
    (void)bit;
    if (!initBit.variable) {
      continue;
    }
    auto [it, inserted] = consumedByVariable.emplace(initBit.variable, true);
    if (!inserted && !it->second) {
      continue; // LCOV_EXCL_LINE - unordered_map iteration artifact after first unconsumed bit
    }
    it->second = it->second && initBit.consumed;
  }
  for (const auto* variable : symbolsInDeclarationOrder(consumedByVariable)) {
    const auto& consumed = consumedByVariable.at(variable);
    if (variable && consumed) {
      loweredVariableInitializers_.insert(variable);
      reportUnsupportedWarning(
        "lowered_variable_declaration_init",
        "lowering constant variable declaration initializer as DFF INIT metadata",
        getSourceRange(*variable));
    }
  }
}

void SNLSVConstructorImpl::connectBusNetBits(
  SNLDesign* design,
  SNLBusNet* busNet,
  const std::vector<SNLBitNet*>& bits,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto busBits = collectBits(busNet);
  if (busBits.size() != bits.size()) {
    // LCOV_EXCL_START
    throw SNLSVInternalError(
      "Internal error: bus width mismatch while connecting inferred memory net");
    // LCOV_EXCL_STOP
  }
  for (size_t i = 0; i < bits.size(); ++i) {
    createAssignInstance(design, bits[i], busBits[i], sourceRange);
  }
}

bool SNLSVConstructorImpl::tryGetTopLevelWholeArrayCopy(
  const slang::ast::ProceduralBlockSymbol& block,
  const slang::ast::ValueSymbol*& lhsSymbol,
  const slang::ast::ValueSymbol*& rhsSymbol) const {
  lhsSymbol = nullptr;
  rhsSymbol = nullptr;

  const Statement* stmt = unwrapStatement(getBlockBody(block));
  if (!stmt) {
    return false; // LCOV_EXCL_LINE
  }

  std::vector<const Statement*> topLevelStatements;
  if (stmt->kind == slang::ast::StatementKind::List) {
    for (const auto* item : stmt->as<slang::ast::StatementList>().list) {
      if (item) {
        topLevelStatements.push_back(item);
      }
    }
  } else {
    topLevelStatements.push_back(stmt);
  }

  for (const auto* topLevelStmt : topLevelStatements) {
    const auto* current = topLevelStmt ? unwrapStatement(*topLevelStmt) : nullptr;
    if (!current ||
        current->kind != slang::ast::StatementKind::ExpressionStatement) {
      continue;
    }
    const auto& expr = current->as<slang::ast::ExpressionStatement>().expr;
    if (expr.kind != slang::ast::ExpressionKind::Assignment) {
      continue;
    }
    const auto& assign = expr.as<slang::ast::AssignmentExpression>();
    if (assign.op) {
      continue;
    }
    if (!tryGetValueSymbolReference(assign.left(), lhsSymbol) ||
        !tryGetValueSymbolReference(assign.right(), rhsSymbol) ||
        lhsSymbol == rhsSymbol) {
      continue;
    }
    return true;
  }
  lhsSymbol = nullptr;
  rhsSymbol = nullptr;
  return false;
}

const slang::ast::ProceduralBlockSymbol* SNLSVConstructorImpl::findWholeArrayCopyBlock(
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
  const slang::ast::ValueSymbol& lhsSymbol,
  const slang::ast::ValueSymbol& rhsSymbol,
  const slang::ast::ProceduralBlockSymbol* excludeBlock) const {
  for (const auto* block : combinationalBlocks) {
    if (!block || block == excludeBlock) {
      continue;
    }
    const slang::ast::ValueSymbol* blockLhs = nullptr;
    const slang::ast::ValueSymbol* blockRhs = nullptr;
    if (!tryGetTopLevelWholeArrayCopy(*block, blockLhs, blockRhs)) {
      continue;
    }
    if (blockLhs == &lhsSymbol && blockRhs == &rhsSymbol) {
      return block;
    }
  }
  return nullptr;
}

bool SNLSVConstructorImpl::tryEvaluateConstantConditionBit(const Expression& expr, bool& value) const {
  if (getConstantBit(expr, value)) {
    return true;
  }

  const auto* stripped = stripConversions(expr);
  if (!stripped) {
    return false; // LCOV_EXCL_LINE
  }

  if (stripped->kind == slang::ast::ExpressionKind::UnaryOp) {
    const auto& unaryExpr = stripped->as<slang::ast::UnaryExpression>();
    if (unaryExpr.op == slang::ast::UnaryOperator::LogicalNot ||
        unaryExpr.op == slang::ast::UnaryOperator::BitwiseNot) {
      bool operandValue = false;
      if (!tryEvaluateConstantConditionBit(unaryExpr.operand(), operandValue)) {
        return false;
      }
      value = !operandValue;
      return true;
    }
    return false;
  }

  if (stripped->kind != slang::ast::ExpressionKind::BinaryOp) {
    return false;
  }

  const auto& binaryExpr = stripped->as<slang::ast::BinaryExpression>();
  if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd ||
      binaryExpr.op == slang::ast::BinaryOperator::LogicalOr) {
    bool leftValue = false;
    if (tryEvaluateConstantConditionBit(binaryExpr.left(), leftValue)) {
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd && !leftValue) {
        value = false;
        return true;
      }
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr && leftValue) {
        value = true;
        return true;
      }
    }

    bool rightValue = false;
    if (tryEvaluateConstantConditionBit(binaryExpr.right(), rightValue)) {
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd && !rightValue) {
        value = false;
        return true;
      }
      if (binaryExpr.op == slang::ast::BinaryOperator::LogicalOr && rightValue) {
        value = true;
        return true;
      }
      if (tryEvaluateConstantConditionBit(binaryExpr.left(), leftValue)) {
        value = binaryExpr.op == slang::ast::BinaryOperator::LogicalAnd
          ? (leftValue && rightValue)
          : (leftValue || rightValue);
        return true;
      }
    }
    return false;
  }

  int64_t leftValue = 0;
  int64_t rightValue = 0;
  if (!getConstantInt64(binaryExpr.left(), leftValue) ||
      !getConstantInt64(binaryExpr.right(), rightValue)) {
    return false;
  }

  switch (binaryExpr.op) {
    case slang::ast::BinaryOperator::LessThan:
      value = leftValue < rightValue;
      return true;
    case slang::ast::BinaryOperator::LessThanEqual:
      value = leftValue <= rightValue;
      return true;
    case slang::ast::BinaryOperator::GreaterThan:
      value = leftValue > rightValue;
      return true;
    case slang::ast::BinaryOperator::GreaterThanEqual:
      value = leftValue >= rightValue;
      return true;
    case slang::ast::BinaryOperator::Equality:
    case slang::ast::BinaryOperator::CaseEquality:
      value = leftValue == rightValue;
      return true;
    case slang::ast::BinaryOperator::Inequality:
    case slang::ast::BinaryOperator::CaseInequality:
      value = leftValue != rightValue;
      return true;
    default:
      return false;
  }
}

bool SNLSVConstructorImpl::tryExtractInferredMemoryEntryTarget(
  const Expression& lhsExpr,
  const slang::ast::ValueSymbol& entrySymbol,
  size_t entryWidth,
  const slang::ast::Expression*& selectorExpr,
  size_t& bitOffset,
  size_t& bitWidth,
  std::string& failureReason) const {
  const auto* stripped = stripConversions(lhsExpr);
  if (!stripped) {
    // LCOV_EXCL_START
    failureReason = "unsupported inferred memory null write target";
    return false;
    // LCOV_EXCL_STOP
  }

  auto widthBits = getExpressionBitstreamWidth(*stripped);
  if (!widthBits || !*widthBits) {
    // LCOV_EXCL_START
    failureReason = "unsupported inferred memory write target without bitstream width";
    return false;
    // LCOV_EXCL_STOP
  }
  bitWidth = *widthBits;

  if (stripped->kind == slang::ast::ExpressionKind::ElementSelect) {
    const auto& elementExpr = stripped->as<slang::ast::ElementSelectExpression>();
    if (isValueSymbolReference(elementExpr.value(), entrySymbol)) {
      selectorExpr = &elementExpr.selector();
      bitOffset = 0;
      return bitWidth <= entryWidth;
    }

    const auto* baseExpr = stripConversions(elementExpr.value());
    if (!baseExpr) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory packed element-select base";
      return false;
      // LCOV_EXCL_STOP
    }

    const auto& baseType = baseExpr->type->getCanonicalType();
    if (!baseType.hasFixedRange()) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory packed element-select without fixed range";
      return false;
      // LCOV_EXCL_STOP
    }

    size_t baseOffset = 0;
    size_t baseWidth = 0;
    if (!tryExtractInferredMemoryEntryTarget(
          *baseExpr,
          entrySymbol,
          entryWidth,
          selectorExpr,
          baseOffset,
          baseWidth,
          failureReason)) {
      return false;
    }

    int32_t selectedIndex = 0;
    if (!getConstantInt32(elementExpr.selector(), selectedIndex)) {
      failureReason =
        "unsupported inferred memory dynamic packed element-select in shadow write";
      return false;
    }
    const auto translated = baseType.getFixedRange().translateIndex(selectedIndex);
    if (translated < 0 ||
        translated >= static_cast<int32_t>(baseType.getFixedRange().width())) {
      failureReason = "unsupported inferred memory out-of-range packed element-select";
      return false;
    }
    bitOffset = baseOffset + static_cast<size_t>(translated) * bitWidth;
    return bitOffset + bitWidth <= entryWidth &&
           bitOffset + bitWidth <= baseOffset + baseWidth;
  }

  if (stripped->kind == slang::ast::ExpressionKind::MemberAccess) {
    const auto& memberExpr = stripped->as<slang::ast::MemberAccessExpression>();
    if (memberExpr.member.kind != SymbolKind::Field) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory non-field member write";
      return false;
      // LCOV_EXCL_STOP
    }
    size_t baseOffset = 0;
    size_t baseWidth = 0;
    if (!tryExtractInferredMemoryEntryTarget(
          memberExpr.value(),
          entrySymbol,
          entryWidth,
          selectorExpr,
          baseOffset,
          baseWidth,
          failureReason)) {
      return false;
    }
    const auto& field = memberExpr.member.as<slang::ast::FieldSymbol>();
    bitOffset = baseOffset + static_cast<size_t>(field.bitOffset);
    return bitOffset + bitWidth <= entryWidth &&
           bitOffset + bitWidth <= baseOffset + baseWidth;
  }

  if (stripped->kind == slang::ast::ExpressionKind::RangeSelect) {
    const auto& rangeExpr = stripped->as<slang::ast::RangeSelectExpression>();
    const auto* baseExpr = stripConversions(rangeExpr.value());
    if (!baseExpr) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory range-select base";
      return false;
      // LCOV_EXCL_STOP
    }
    const auto& baseType = baseExpr->type->getCanonicalType();
    if (!baseType.hasFixedRange()) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory range-select without fixed range";
      return false;
      // LCOV_EXCL_STOP
    }

    size_t baseOffset = 0;
    size_t baseWidth = 0;
    if (!tryExtractInferredMemoryEntryTarget(
          *baseExpr,
          entrySymbol,
          entryWidth,
          selectorExpr,
          baseOffset,
          baseWidth,
          failureReason)) {
      return false; // LCOV_EXCL_LINE
    }

    int64_t lsbIndex = 0;
    const auto selectionKind = rangeExpr.getSelectionKind();
    if (selectionKind == slang::ast::RangeSelectionKind::IndexedUp ||
        selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
      int32_t constantStartIndex = 0;
      int32_t constantSliceWidth = 0;
      if (!getConstantInt32(rangeExpr.left(), constantStartIndex) ||
          !getConstantInt32(rangeExpr.right(), constantSliceWidth) ||
          constantSliceWidth <= 0 ||
          static_cast<size_t>(constantSliceWidth) != bitWidth) {
        failureReason = "unsupported inferred memory dynamic indexed range-select";
        return false;
      }
      lsbIndex = static_cast<int64_t>(constantStartIndex);
      if (selectionKind == slang::ast::RangeSelectionKind::IndexedDown) {
        lsbIndex -= static_cast<int64_t>(constantSliceWidth - 1);
      }
      if (baseType.getFixedRange().left < baseType.getFixedRange().right)
        lsbIndex += static_cast<int64_t>(constantSliceWidth - 1);
    } else {
      int32_t left = 0;
      int32_t right = 0;
      if (!getConstantInt32(rangeExpr.left(), left) ||
          !getConstantInt32(rangeExpr.right(), right)) {
        // LCOV_EXCL_START
        failureReason = "unsupported inferred memory dynamic simple range-select";
        return false;
        // LCOV_EXCL_STOP
      }
      lsbIndex = right;
    }

    if (lsbIndex < std::numeric_limits<int32_t>::min() ||
        lsbIndex > std::numeric_limits<int32_t>::max()) {
      // LCOV_EXCL_START
      failureReason = "unsupported inferred memory range-select index overflow";
      return false;
      // LCOV_EXCL_STOP
    }
    const auto translated = baseType.getFixedRange().translateIndex(
      static_cast<int32_t>(lsbIndex));
    if (translated < 0 ||
        translated >= static_cast<int32_t>(entryWidth)) {
      failureReason = "unsupported inferred memory out-of-range range-select";
      return false;
    }
    bitOffset = baseOffset + static_cast<size_t>(translated);
    return bitOffset + bitWidth <= entryWidth &&
           bitOffset + bitWidth <= baseOffset + baseWidth;
  }

  failureReason = "unsupported inferred memory shadow write shape";
  return false;
}

bool SNLSVConstructorImpl::tryExpandInferredMemoryDynamicElementTarget(
  const Expression& lhsExpr,
  const slang::ast::ValueSymbol& entrySymbol,
  size_t entryWidth,
  const slang::ast::Expression*& memorySelectorExpr,
  std::vector<InferredMemoryDynamicTarget>& targets) const {
  // An inner fixed array is part of one memory word. Expand its dynamic
  // selector into guarded writes at each statically known bit offset.
  const auto* current = stripConversions(lhsExpr);
  auto selectedWidth = getExpressionBitstreamWidth(lhsExpr);
  if (!current || !selectedWidth || !*selectedWidth) {
    return false; // LCOV_EXCL_LINE
  }

  size_t commonOffset = 0;
  const slang::ast::Expression* dynamicSelectorExpr = nullptr;
  std::vector<std::pair<int32_t, size_t>> dynamicOffsets;
  while (current) {
    if (current->kind == slang::ast::ExpressionKind::MemberAccess) {
      const auto& memberExpr = current->as<slang::ast::MemberAccessExpression>();
      if (memberExpr.member.kind != SymbolKind::Field) {
        return false; // LCOV_EXCL_LINE
      }
      commonOffset += static_cast<size_t>(
        memberExpr.member.as<slang::ast::FieldSymbol>().bitOffset);
      current = stripConversions(memberExpr.value());
      continue;
    }

    if (current->kind != slang::ast::ExpressionKind::ElementSelect) {
      return false;
    }
    const auto& elementExpr = current->as<slang::ast::ElementSelectExpression>();
    if (isValueSymbolReference(elementExpr.value(), entrySymbol)) {
      memorySelectorExpr = &elementExpr.selector();
      if (!dynamicSelectorExpr || dynamicOffsets.empty()) {
        return false; // LCOV_EXCL_LINE
      }
      targets.clear();
      for (const auto& [selectorIndex, dynamicOffset] : dynamicOffsets) {
        const auto bitOffset = commonOffset + dynamicOffset;
        if (bitOffset + *selectedWidth > entryWidth) {
          return false; // LCOV_EXCL_LINE
        }
        targets.push_back({
          dynamicSelectorExpr,
          selectorIndex,
          bitOffset,
          *selectedWidth});
      }
      return true;
    }

    const auto* baseExpr = stripConversions(elementExpr.value());
    if (!baseExpr) {
      return false; // LCOV_EXCL_LINE
    }
    const auto& baseType = baseExpr->type->getCanonicalType();
    if (!baseType.hasFixedRange()) {
      return false; // LCOV_EXCL_LINE
    }
    auto elementWidth = getExpressionBitstreamWidth(elementExpr);
    if (!elementWidth || !*elementWidth) {
      return false; // LCOV_EXCL_LINE
    }

    int32_t constantIndex = 0;
    if (getConstantInt32(elementExpr.selector(), constantIndex)) {
      const auto translated = baseType.getFixedRange().translateIndex(constantIndex);
      if (translated < 0 ||
          translated >= static_cast<int32_t>(baseType.getFixedRange().width())) {
        return false; // LCOV_EXCL_LINE
      }
      commonOffset += static_cast<size_t>(translated) * *elementWidth;
    } else {
      if (dynamicSelectorExpr) {
        return false;
      }
      dynamicSelectorExpr = &elementExpr.selector();
      const auto range = baseType.getFixedRange();
      const auto first = std::min(range.left, range.right);
      const auto last = std::max(range.left, range.right);
      for (int32_t index = first; index <= last; ++index) {
        const auto translated = range.translateIndex(index);
        if (translated < 0) {
          return false; // LCOV_EXCL_LINE
        }
        dynamicOffsets.emplace_back(
          index,
          static_cast<size_t>(translated) * *elementWidth);
      }
    }
    current = baseExpr;
  }
  return false; // LCOV_EXCL_LINE
}

bool SNLSVConstructorImpl::tryExtractInferredMemoryWriteTarget(
  const Expression& lhsExpr,
  const InferredMemory& memory,
  const slang::ast::Expression*& selectorExpr,
  size_t& bitOffset,
  size_t& bitWidth,
  std::string& failureReason) const {
  return tryExtractInferredMemoryEntryTarget(
    lhsExpr,
    *memory.shadowSymbol,
    memory.signature.width,
    selectorExpr,
    bitOffset,
    bitWidth,
    failureReason);
}

bool SNLSVConstructorImpl::analyzeDirectSequentialMemoryWriteStatement(
  const Statement& stmt,
  const slang::ast::ValueSymbol& stateSymbol,
  const NLDB0::MemorySignature& signature,
  std::vector<InferredMemoryGuard>& guards,
  std::vector<InferredMemoryWriteAction>& actions,
  std::string& failureReason,
  const slang::ast::ValueSymbol* shadowSymbol,
  bool* sawShadowCommit,
  std::vector<InferredMemoryGuard>* shadowCommitGuards) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!analyzeDirectSequentialMemoryWriteStatement(
            *item,
            stateSymbol,
            signature,
            guards,
            actions,
            failureReason,
            shadowSymbol,
            sawShadowCommit,
            shadowCommitGuards)) {
        return false;
      }
    }
    return true;
  }

  if (isLoopStatement(*current)) {
    const auto& forStmt = *current;
    return unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return analyzeDirectSequentialMemoryWriteStatement(
          getStaticLoopBody(forStmt),
          stateSymbol,
          signature,
          guards,
          actions,
          failureReason,
          shadowSymbol,
          sawShadowCommit,
          shadowCommitGuards);
      },
      failureReason);
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    bool constantBit = false;
    if (getConstantBit(*condStmt.conditions[0].expr, constantBit)) {
      const Statement* selectedStmt = constantBit ? &condStmt.ifTrue : condStmt.ifFalse;
      if (!selectedStmt) {
        return true;
      }
      return analyzeDirectSequentialMemoryWriteStatement(
        *selectedStmt,
        stateSymbol,
        signature,
        guards,
        actions,
        failureReason,
        shadowSymbol,
        sawShadowCommit,
        shadowCommitGuards);
    }

    const size_t baseGuardCount = guards.size();
    guards.push_back({
      InferredMemoryGuard::Kind::Condition,
      true,
      condStmt.conditions[0].expr,
      nullptr,
      nullptr,
      nullptr,
      getSourceRange(*condStmt.conditions[0].expr)});
    if (!analyzeDirectSequentialMemoryWriteStatement(
          condStmt.ifTrue,
          stateSymbol,
          signature,
          guards,
          actions,
          failureReason,
          shadowSymbol,
          sawShadowCommit,
          shadowCommitGuards)) {
      return false;
    }
    guards.resize(baseGuardCount);

    if (condStmt.ifFalse) {
      guards.push_back({
        InferredMemoryGuard::Kind::Condition,
        false,
        condStmt.conditions[0].expr,
        nullptr,
        nullptr,
        nullptr,
        getSourceRange(*condStmt.conditions[0].expr)});
      if (!analyzeDirectSequentialMemoryWriteStatement(
            *condStmt.ifFalse,
            stateSymbol,
            signature,
            guards,
            actions,
            failureReason,
            shadowSymbol,
            sawShadowCommit,
            shadowCommitGuards)) {
        return false;
      }
      guards.resize(baseGuardCount);
    }
    return true;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    failureReason = "unsupported direct inferred memory sequential statement";
    return false;
  }

  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol)) {
    failureReason = "unsupported direct inferred memory assignment target";
    return false;
  }

  // Analyze one memory candidate at a time. Assignments to other memories
  // and scalar/vector side registers remain owned by their own candidate or
  // by generic sequential lowering and must not poison this candidate.
  if (assignedSymbol != &stateSymbol) {
    return true;
  }

  if (!action.rhs || action.stepDelta != 0 || action.compoundOp) {
    failureReason = "unsupported direct inferred memory assignment action";
    return false;
  }

  if (isValueSymbolReference(*lhsExpr, stateSymbol)) {
    if (!shadowSymbol ||
        !isValueSymbolReference(*action.rhs, *shadowSymbol) ||
        !sawShadowCommit ||
        !shadowCommitGuards) {
      failureReason = "unsupported inferred memory whole-array sequential assignment";
      return false;
    }
    if (*sawShadowCommit) {
      failureReason = "multiple inferred memory shadow commits in sequential block";
      return false;
    }
    *sawShadowCommit = true;
    *shadowCommitGuards = guards;
    return true;
  }

  const slang::ast::Expression* selectorExpr = nullptr;
  size_t bitOffset = 0;
  size_t bitWidth = 0;
  if (!tryExtractInferredMemoryEntryTarget(
        *lhsExpr,
        stateSymbol,
        signature.width,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    std::vector<InferredMemoryDynamicTarget> dynamicTargets;
    if (!tryExpandInferredMemoryDynamicElementTarget(
          *lhsExpr,
          stateSymbol,
          signature.width,
          selectorExpr,
          dynamicTargets)) {
      return false;
    }
    for (const auto& target : dynamicTargets) {
      InferredMemoryWriteAction writeAction;
      writeAction.lhsExpr = lhsExpr;
      writeAction.selectorExpr = selectorExpr;
      writeAction.rhsExpr = action.rhs;
      writeAction.stepDelta = action.stepDelta;
      writeAction.compoundOp = action.compoundOp;
      writeAction.bitOffset = target.bitOffset;
      writeAction.bitWidth = target.bitWidth;
      writeAction.guards = guards;
      InferredMemoryGuard selectorGuard;
      selectorGuard.kind = InferredMemoryGuard::Kind::SelectorEqualsConstant;
      selectorGuard.expr = target.selectorExpr;
      selectorGuard.selectorIndex = target.selectorIndex;
      selectorGuard.sourceRange = getSourceRange(*target.selectorExpr);
      writeAction.guards.push_back(std::move(selectorGuard));
      writeAction.loopConstantBindings = captureActiveForLoopConstants();
      writeAction.sourceRange = getSourceRange(*lhsExpr);
      actions.push_back(std::move(writeAction));
    }
    return true;
  }

  InferredMemoryWriteAction writeAction;
  writeAction.lhsExpr = lhsExpr;
  writeAction.selectorExpr = selectorExpr;
  writeAction.rhsExpr = action.rhs;
  writeAction.stepDelta = action.stepDelta;
  writeAction.compoundOp = action.compoundOp;
  writeAction.bitOffset = bitOffset;
  writeAction.bitWidth = bitWidth;
  writeAction.guards = guards;
  writeAction.loopConstantBindings = captureActiveForLoopConstants();
  writeAction.sourceRange = getSourceRange(*lhsExpr);
  actions.push_back(std::move(writeAction));
  return true;
}

bool SNLSVConstructorImpl::analyzeIndexedCommitStatement(
  const Statement& stmt,
  const slang::ast::ValueSymbol& commitSymbol,
  const slang::ast::ValueSymbol& shadowSymbol,
  const slang::ast::ValueSymbol& stateSymbol,
  size_t entryWidth,
  std::vector<InferredMemoryCommitGuard>& guards,
  std::map<int32_t, std::vector<InferredMemoryCommitAction>>& commitActionsByIndex,
  std::string& failureReason) const {
  (void)shadowSymbol;
  (void)stateSymbol;
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!analyzeIndexedCommitStatement(
            *item,
            commitSymbol,
            shadowSymbol,
            stateSymbol,
            entryWidth,
            guards,
            commitActionsByIndex,
            failureReason)) {
        return false;
      }
    }
    return true;
  }

  if (isLoopStatement(*current)) {
    const auto& forStmt = *current;
    return unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return analyzeIndexedCommitStatement(
          getStaticLoopBody(forStmt),
          commitSymbol,
          shadowSymbol,
          stateSymbol,
          entryWidth,
          guards,
          commitActionsByIndex,
          failureReason);
      },
      failureReason);
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    bool constantBit = false;
    if (tryEvaluateConstantConditionBit(*condStmt.conditions[0].expr, constantBit)) {
      const Statement* selectedStmt = constantBit ? &condStmt.ifTrue : condStmt.ifFalse;
      if (!selectedStmt) {
        return true;
      }
      return analyzeIndexedCommitStatement(
        *selectedStmt,
        commitSymbol,
        shadowSymbol,
        stateSymbol,
        entryWidth,
        guards,
        commitActionsByIndex,
        failureReason);
    }

    const size_t baseGuardCount = guards.size();
    guards.push_back({true, condStmt.conditions[0].expr, getSourceRange(*condStmt.conditions[0].expr)});
    if (!analyzeIndexedCommitStatement(
          condStmt.ifTrue,
          commitSymbol,
          shadowSymbol,
          stateSymbol,
          entryWidth,
          guards,
          commitActionsByIndex,
          failureReason)) {
      return false;
    }
    guards.resize(baseGuardCount);
    if (condStmt.ifFalse) {
      guards.push_back(
        {false, condStmt.conditions[0].expr, getSourceRange(*condStmt.conditions[0].expr)});
      if (!analyzeIndexedCommitStatement(
            *condStmt.ifFalse,
            commitSymbol,
            shadowSymbol,
            stateSymbol,
            entryWidth,
            guards,
            commitActionsByIndex,
            failureReason)) {
        return false;
      }
      guards.resize(baseGuardCount);
    }
    return true;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    return true; // LCOV_EXCL_LINE
  }
  if (!action.rhs || action.stepDelta != 0 || action.compoundOp) {
    failureReason = "unsupported inferred memory indexed commit action";
    return false;
  }

  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol) ||
      assignedSymbol != &commitSymbol) {
    return true;
  }

  const slang::ast::Expression* selectorExpr = nullptr;
  size_t bitOffset = 0;
  size_t bitWidth = 0;
  if (!tryExtractInferredMemoryEntryTarget(
        *lhsExpr,
        commitSymbol,
        entryWidth,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    return false;
  }

  int32_t entryIndex = 0;
  if (!selectorExpr || !getConstantInt32(*selectorExpr, entryIndex)) {
    failureReason = "unsupported inferred memory dynamic indexed commit target";
    return false;
  }

  InferredMemoryCommitAction commitAction;
  commitAction.rhsExpr = action.rhs;
  const slang::ast::ValueSymbol* selectorSymbol = nullptr;
  if (selectorExpr) {
    tryGetValueSymbolReference(*selectorExpr, selectorSymbol);
    const auto* strippedSelector = stripConversions(*selectorExpr);
    if (strippedSelector && slang::ast::ValueExpressionBase::isKind(strippedSelector->kind)) {
      commitAction.selectorName =
        std::string(strippedSelector->as<slang::ast::ValueExpressionBase>().symbol.name);
    } else {
      commitAction.selectorName = describeExpression(*selectorExpr);
    }
  }
  commitAction.selectorSymbol = selectorSymbol;
  commitAction.bitOffset = bitOffset;
  commitAction.bitWidth = bitWidth;
  commitAction.sourceRange = getSourceRange(*lhsExpr);
  commitAction.guards = guards;
  commitActionsByIndex[entryIndex].push_back(std::move(commitAction));
  return true;
}

const slang::ast::ProceduralBlockSymbol* SNLSVConstructorImpl::findIndexedCommitBlock(
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
  const slang::ast::ValueSymbol& commitSymbol,
  const slang::ast::ValueSymbol& shadowSymbol,
  const slang::ast::ValueSymbol& stateSymbol,
  size_t entryWidth,
  const slang::ast::ProceduralBlockSymbol* excludeBlock,
  std::map<int32_t, std::vector<InferredMemoryCommitAction>>& commitActionsByIndex,
  std::string& failureReason) const {
  for (const auto* block : combinationalBlocks) {
    if (!block || block == excludeBlock) {
      continue;
    }
    std::vector<InferredMemoryCommitGuard> guards;
    std::map<int32_t, std::vector<InferredMemoryCommitAction>> blockCommitActionsByIndex;
    std::string blockFailureReason;
    if (!analyzeIndexedCommitStatement(
          getBlockBody(*block),
          commitSymbol,
          shadowSymbol,
          stateSymbol,
          entryWidth,
          guards,
          blockCommitActionsByIndex,
          blockFailureReason)) {
      continue;
    }
    if (blockCommitActionsByIndex.empty()) {
      continue;
    }
    commitActionsByIndex = std::move(blockCommitActionsByIndex);
    return block;
  }
  failureReason = "unable to match indexed inferred memory commit block";
  return nullptr;
}

void SNLSVConstructorImpl::collectTopLevelStatements(
  const Statement& stmt,
  std::vector<const Statement*>& topLevelStatements) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return; // LCOV_EXCL_LINE
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item) {
        topLevelStatements.push_back(item);
      }
    }
    return;
  }
  topLevelStatements.push_back(current);
}

bool SNLSVConstructorImpl::findTopLevelTargetAssignment(
  const Statement& stmt,
  const slang::ast::ValueSymbol& targetSymbol,
  const Statement*& targetStmt,
  bool& found,
  std::string& failureReason) const {
  targetStmt = nullptr;
  found = false;

  std::vector<const Statement*> topLevelStatements;
  collectTopLevelStatements(stmt, topLevelStatements);
  for (const auto* topLevelStmt : topLevelStatements) {
    const Statement* current = topLevelStmt ? unwrapStatement(*topLevelStmt) : nullptr;
    if (!current || current->kind != slang::ast::StatementKind::ExpressionStatement) {
      continue;
    }
    const auto& expr = current->as<slang::ast::ExpressionStatement>().expr;
    if (expr.kind != slang::ast::ExpressionKind::Assignment) {
      continue;
    }
    const auto& assign = expr.as<slang::ast::AssignmentExpression>();
    const Expression* candidateLhs = &assign.left();
    const slang::ast::ValueSymbol* assignedSymbol = nullptr;
    if (!candidateLhs ||
        !tryGetValueSymbolReference(*candidateLhs, assignedSymbol) ||
        assignedSymbol != &targetSymbol) {
      continue;
    }
    if (found) {
      failureReason = "multiple inferred memory state assignments in shared sequential block";
      return false;
    }
    targetStmt = topLevelStmt;
    found = true;
  }
  return true;
}

bool SNLSVConstructorImpl::analyzeSharedSequentialResetInitStatement(
  const Statement& stmt,
  const slang::ast::ValueSymbol& stateSymbol,
  size_t entryWidth,
  size_t depth,
  std::vector<bool>& initBits,
  std::vector<bool>& assignedBits,
  bool& sawTargetAssignment,
  std::string& failureReason) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!analyzeSharedSequentialResetInitStatement(
            *item,
            stateSymbol,
            entryWidth,
            depth,
            initBits,
            assignedBits,
            sawTargetAssignment,
            failureReason)) {
        return false;
      }
    }
    return true;
  }

  if (isLoopStatement(*current)) {
    const auto& forStmt = *current;
    return unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return analyzeSharedSequentialResetInitStatement(
          getStaticLoopBody(forStmt),
          stateSymbol,
          entryWidth,
          depth,
          initBits,
          assignedBits,
          sawTargetAssignment,
          failureReason);
      },
      failureReason);
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    if (condStmt.conditions.empty()) {
      // LCOV_EXCL_START
      failureReason =
        "unsupported inferred memory reset conditional without condition";
      return false;
      // LCOV_EXCL_STOP
    }
    bool constantBit = false;
    if (!tryEvaluateConstantConditionBit(*condStmt.conditions[0].expr, constantBit)) {
      failureReason = "unsupported non-constant inferred memory reset conditional";
      return false;
    }
    const Statement* selectedStmt = constantBit ? &condStmt.ifTrue : condStmt.ifFalse;
    if (!selectedStmt) {
      return true;
    }
    return analyzeSharedSequentialResetInitStatement(
      *selectedStmt,
      stateSymbol,
      entryWidth,
      depth,
      initBits,
      assignedBits,
      sawTargetAssignment,
      failureReason);
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    return true;
  }

  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  if (!lhsExpr ||
      !tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol) ||
      assignedSymbol != &stateSymbol) {
    return true;
  }
  sawTargetAssignment = true;

  if (!action.rhs || action.stepDelta != 0 || action.compoundOp) {
    failureReason = "unsupported inferred memory reset assignment action";
    return false;
  }

  if (isValueSymbolReference(*lhsExpr, stateSymbol)) {
    auto fullBits = getConstantInitBits(*action.rhs, stateSymbol, entryWidth * depth);
    if (!fullBits) {
      failureReason = "unable to resolve inferred memory reset init bits";
      return false;
    }
    initBits = std::move(*fullBits);
    std::fill(assignedBits.begin(), assignedBits.end(), true);
    return true;
  }

  const slang::ast::Expression* selectorExpr = nullptr;
  size_t bitOffset = 0;
  size_t bitWidth = 0;
  if (!tryExtractInferredMemoryEntryTarget(
        *lhsExpr,
        stateSymbol,
        entryWidth,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    return false; // LCOV_EXCL_LINE
  }

  int32_t entryIndex = 0;
  if (!selectorExpr || !getConstantInt32(*selectorExpr, entryIndex) ||
      entryIndex < 0 ||
      entryIndex >= static_cast<int32_t>(depth)) {
    failureReason = "unsupported inferred memory dynamic reset entry index";
    return false;
  }

  auto rhsBits = getConstantInitBits(*action.rhs, stateSymbol, bitWidth);
  if (!rhsBits) {
    failureReason = "unable to resolve inferred memory reset entry bits";
    return false;
  }

  const auto start = static_cast<size_t>(entryIndex) * entryWidth + bitOffset;
  if (start + bitWidth > initBits.size()) {
    // LCOV_EXCL_START
    failureReason = "inferred memory reset entry exceeds init image width";
    return false;
    // LCOV_EXCL_STOP
  }
  for (size_t bit = 0; bit < bitWidth; ++bit) {
    initBits[start + bit] = (*rhsBits)[bit];
    assignedBits[start + bit] = true;
  }
  return true;
}

bool SNLSVConstructorImpl::tryExtractSharedSequentialResetInitBits(
  const Statement& resetStmt,
  const slang::ast::ValueSymbol& stateSymbol,
  size_t entryWidth,
  size_t depth,
  std::vector<bool>& initBits,
  std::string& failureReason) const {
  initBits.assign(entryWidth * depth, false);
  std::vector<bool> assignedBits(entryWidth * depth, false);
  bool sawTargetAssignment = false;
  if (!analyzeSharedSequentialResetInitStatement(
        resetStmt,
        stateSymbol,
        entryWidth,
        depth,
        initBits,
        assignedBits,
        sawTargetAssignment,
        failureReason)) {
    return false;
  }
  if (!sawTargetAssignment) {
    return false;
  }
  if (std::find(assignedBits.begin(), assignedBits.end(), false) != assignedBits.end()) {
    failureReason = "inferred memory reset branch does not fully initialize the state array";
    return false;
  }
  return true;
}

bool SNLSVConstructorImpl::tryResolveInferredMemoryCommitTarget(
  const slang::ast::ValueSymbol& stateSymbol,
  const slang::ast::ValueSymbol& shadowSymbol,
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
  const Expression& rhsExpr,
  InferredMemory& memory) {
  if (isValueSymbolReference(rhsExpr, shadowSymbol)) {
    return true;
  }

  const slang::ast::ValueSymbol* commitSymbol = nullptr;
  if (!tryGetValueSymbolReference(rhsExpr, commitSymbol) ||
      commitSymbol == &stateSymbol || commitSymbol == &shadowSymbol) {
    return false;
  }
  NLDB0::MemorySignature commitSignature;
  if (!getSupportedMemorySignature(commitSymbol->getType(), commitSignature) ||
      !(commitSignature == memory.signature)) {
    return false; // LCOV_EXCL_LINE
  }

  auto* commitBlock =
    findWholeArrayCopyBlock(combinationalBlocks, *commitSymbol, shadowSymbol, memory.combBlock);
  if (!commitBlock) {
    std::map<int32_t, std::vector<InferredMemoryCommitAction>> commitActionsByIndex;
    std::string indexedFailureReason;
    commitBlock = findIndexedCommitBlock(
      combinationalBlocks,
      *commitSymbol,
      shadowSymbol,
      stateSymbol,
      memory.signature.width,
      memory.combBlock,
      commitActionsByIndex,
      indexedFailureReason);
    if (commitBlock) {
      memory.commitActionsByIndex = std::move(commitActionsByIndex);
    }
  }
  if (!commitBlock) {
    return false;
  }
  memory.commitSymbol = commitSymbol;
  memory.commitBlock = commitBlock;
  return true;
}

bool SNLSVConstructorImpl::tryConfigureInferredMemoryResetMode(
  const Expression& resetCondition,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  InferredMemory& memory) const {
  if (asyncResetEventExpr && asyncResetEventEdge) {
    if (*asyncResetEventEdge == slang::ast::EdgeKind::NegEdge &&
        isActiveLowResetConditionForSignal(resetCondition, *asyncResetEventExpr)) {
      memory.signature.resetMode = NLDB0::MemoryResetMode::AsyncLow;
      memory.resetSignalExpr = asyncResetEventExpr;
      return true;
    }
    if (*asyncResetEventEdge == slang::ast::EdgeKind::PosEdge &&
        isActiveHighResetConditionForSignal(resetCondition, *asyncResetEventExpr)) {
      memory.signature.resetMode = NLDB0::MemoryResetMode::AsyncHigh;
      memory.resetSignalExpr = asyncResetEventExpr;
      return true;
    }
    return false;
  }

  const slang::ast::ValueSymbol* resetSignal = nullptr;
  if (tryGetValueSymbolReference(resetCondition, resetSignal)) {
    memory.signature.resetMode = NLDB0::MemoryResetMode::SyncHigh;
    memory.resetSignalExpr = &resetCondition;
    return true;
  }
  if (const auto* strippedReset = stripConversions(resetCondition);
      strippedReset &&
      strippedReset->kind == slang::ast::ExpressionKind::UnaryOp &&
      (strippedReset->as<slang::ast::UnaryExpression>().op ==
         slang::ast::UnaryOperator::BitwiseNot ||
       strippedReset->as<slang::ast::UnaryExpression>().op ==
         slang::ast::UnaryOperator::LogicalNot) &&
      tryGetValueSymbolReference(
        strippedReset->as<slang::ast::UnaryExpression>().operand(),
        resetSignal)) {
    memory.signature.resetMode = NLDB0::MemoryResetMode::SyncLow;
    memory.resetSignalExpr = &strippedReset->as<slang::ast::UnaryExpression>().operand();
    return true;
  }
  return false;
}

bool SNLSVConstructorImpl::tryMatchSharedSequentialMemoryBlock(
  const slang::ast::ProceduralBlockSymbol& block,
  const Statement& stmt,
  const slang::ast::ValueSymbol& stateSymbol,
  const slang::ast::ValueSymbol& shadowSymbol,
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
  const Expression* asyncResetEventExpr,
  const std::optional<slang::ast::EdgeKind>& asyncResetEventEdge,
  InferredMemory& memory) {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind != slang::ast::StatementKind::Conditional) {
    return false; // LCOV_EXCL_LINE
  }
  const auto& topCond = current->as<slang::ast::ConditionalStatement>();
  if (topCond.conditions.size() != 1 || !topCond.ifFalse) {
    return false;
  }

  const Statement* defaultStmt = nullptr;
  bool foundDefault = false;
  std::string searchFailureReason;
  if (!findTopLevelTargetAssignment(
        *topCond.ifFalse,
        stateSymbol,
        defaultStmt,
        foundDefault,
        searchFailureReason)) {
    return false;
  }
  if (foundDefault) {
    const Expression* defaultLhs = nullptr;
    AssignAction defaultAction;
    if (!defaultStmt || !extractAssignment(*defaultStmt, defaultLhs, defaultAction)) {
      return false; // LCOV_EXCL_LINE
    }
    if (!defaultAction.rhs || defaultAction.stepDelta != 0 || defaultAction.compoundOp) {
      return false; // LCOV_EXCL_LINE
    }
    if (!tryResolveInferredMemoryCommitTarget(
          stateSymbol,
          shadowSymbol,
          combinationalBlocks,
          *defaultAction.rhs,
          memory)) {
      return false;
    }
  } else {
    // A nested commit branch can override selected state entries before
    // falling through to the ordinary whole-array shadow commit.
    std::vector<InferredMemoryGuard> guards;
    std::vector<InferredMemoryWriteAction> overrideActions;
    std::vector<InferredMemoryGuard> commitGuards;
    bool sawShadowCommit = false;
    std::string overrideFailureReason;
    if (!analyzeDirectSequentialMemoryWriteStatement(
          *topCond.ifFalse,
          stateSymbol,
          memory.signature,
          guards,
          overrideActions,
          overrideFailureReason,
          &shadowSymbol,
          &sawShadowCommit,
          &commitGuards) ||
        !sawShadowCommit) {
      return false;
    }
    memory.shadowCommitGuards = std::move(commitGuards);
    memory.sequentialOverrideActions = std::move(overrideActions);
  }

  std::vector<bool> initBits;
  std::string initFailureReason;
  if (!tryExtractSharedSequentialResetInitBits(
        topCond.ifTrue,
        stateSymbol,
        memory.signature.width,
        memory.signature.depth,
        initBits,
        initFailureReason)) {
    return false;
  }
  memory.initBits = std::move(initBits);
  if (!tryConfigureInferredMemoryResetMode(
        *topCond.conditions[0].expr,
        asyncResetEventExpr,
        asyncResetEventEdge,
        memory)) {
    return false;
  }
  memory.seqBlock = &block;
  return true;
}

SNLBitNet* SNLSVConstructorImpl::combineConditionAnd(
  SNLDesign* design,
  SNLBitNet* lhs,
  SNLBitNet* rhs,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (lhs == const0 || rhs == const0) {
    return const0;
  }
  if (lhs == const1) return rhs;
  if (rhs == const1) return lhs;
  if (lhs == rhs) return lhs;
  return getSingleBitNet(createBinaryGate(
    design,
    NLDB0::GateType(NLDB0::GateType::And),
    lhs,
    rhs,
    nullptr,
    sourceRange));
}

SNLBitNet* SNLSVConstructorImpl::combineConditionOr(
  SNLDesign* design,
  SNLBitNet* lhs,
  SNLBitNet* rhs,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (lhs == const1 || rhs == const1) return const1;
  if (lhs == const0) return rhs;
  if (rhs == const0) return lhs;
  if (lhs == rhs) return lhs;
  return getSingleBitNet(createBinaryGate(
    design,
    NLDB0::GateType(NLDB0::GateType::Or),
    lhs,
    rhs,
    nullptr,
    sourceRange));
}

SNLBitNet* SNLSVConstructorImpl::negateCondition(
  SNLDesign* design,
  SNLBitNet* bit,
  const std::optional<slang::SourceRange>& sourceRange) {
  auto* const0 = static_cast<SNLBitNet*>(getConstNet(design, false));
  auto* const1 = static_cast<SNLBitNet*>(getConstNet(design, true));
  if (bit == const0) {
    return const1;
  }
  if (bit == const1) {
    return const0;
  }
  return getSingleBitNet(createUnaryGate(
    design,
    NLDB0::GateType(NLDB0::GateType::Not),
    bit,
    nullptr,
    sourceRange));
}

bool SNLSVConstructorImpl::tryMatchSequentialMemoryBlock(
  const slang::ast::ProceduralBlockSymbol& block,
  const slang::ast::ValueSymbol& stateSymbol,
  const slang::ast::ValueSymbol& shadowSymbol,
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& combinationalBlocks,
  InferredMemory& memory) {
  if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
      block.procedureKind != slang::ast::ProceduralBlockKind::Always) { // LCOV_EXCL_LINE
    return false; // LCOV_EXCL_LINE
  }

  const Statement* stmt = &getBlockBody(block);
  const TimingControl* timing = nullptr;
  if (const auto* timed = findTimedStatement(*stmt)) {
    // The write port of a memory reads the values before the edge, and such a
    // block the ones after it (IEEE 1800-2017, 14.13).
    if (waitedClockingBlocks_.contains(timed)) return false;
    timing = &timed->timing;
    stmt = &timed->stmt;
  }
  stmt = stmt ? unwrapStatement(*stmt) : nullptr;
  if (!stmt || !timing) {
    return false;
  }
  if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
      isCombinationalAlwaysTimingControl(*timing)) {
    return false;
  }
  if (isIgnorableSequentialStatementTree(*stmt)) {
    return false;
  }

  memory.signature.resetMode = NLDB0::MemoryResetMode::None;
  memory.initBits.assign(memory.signature.width * memory.signature.depth, false);
  memory.commitSymbol = nullptr;
  memory.commitBlock = nullptr;
  memory.commitActionsByIndex.clear();
  memory.resetSignalExpr = nullptr;

  const Expression* directLhs = nullptr;
  AssignAction directAction;
  if (extractAssignment(*stmt, directLhs, directAction)) {
    if (!directAction.rhs || directAction.stepDelta != 0 || directAction.compoundOp) return false;
    if (!isValueSymbolReference(*directLhs, stateSymbol)) {
      return false;
    }
    if (!tryResolveInferredMemoryCommitTarget(
          stateSymbol,
          shadowSymbol,
          combinationalBlocks,
          *directAction.rhs,
          memory)) {
      return false;
    }
    auto clockEvent = getSequentialClockEventInfo(*timing, stmt);
    if (!clockEvent || clockEvent->edge != slang::ast::EdgeKind::PosEdge) {
      return false;
    }
    const auto* clockExpr = clockEvent->expr;
    // A second edge would write the memory too.
    const auto asyncEvent =
      getSingleAsyncEventExpression(*timing, *clockExpr, clockEvent->edge);
    if (asyncEvent.expr || asyncEvent.multiple) return false;
    memory.clockExpr = clockExpr;
    memory.seqBlock = &block; // LCOV_EXCL_LINE
    return true; // LCOV_EXCL_LINE
  }

  auto clockEvent = getSequentialClockEventInfo(*timing, stmt);
  if (!clockEvent || clockEvent->edge != slang::ast::EdgeKind::PosEdge) {
    return false;
  }
  const auto* clockExpr = clockEvent->expr;

  auto asyncEvent = getSingleAsyncEventExpression(*timing, *clockExpr, clockEvent->edge);
  const Expression* asyncResetEventExpr = asyncEvent.multiple ? nullptr : asyncEvent.expr;
  std::optional<slang::ast::EdgeKind> asyncResetEventEdge =
    asyncEvent.multiple ? std::optional<slang::ast::EdgeKind>{} : asyncEvent.edge;

  memory.clockExpr = clockExpr;
  if (tryMatchSharedSequentialMemoryBlock(
        block,
        *stmt,
        stateSymbol,
        shadowSymbol,
        combinationalBlocks,
        asyncResetEventExpr,
        asyncResetEventEdge,
        memory)) {
    return true;
  }

  AlwaysFFChain chain;
  if (extractAlwaysFFChain(*stmt, chain) && !chain.enableCond) {
    if (!isValueSymbolReference(*chain.lhs, stateSymbol)) {
      return false;
    }
    if (!chain.hasDefault || !chain.defaultAction.rhs ||
        chain.defaultAction.stepDelta != 0 ||
        chain.defaultAction.compoundOp) {
      return false;
    }
    if (!tryResolveInferredMemoryCommitTarget(
          stateSymbol,
          shadowSymbol,
          combinationalBlocks,
          *chain.defaultAction.rhs,
          memory)) {
      return false;
    }
    if (!chain.resetCond || !chain.resetAction.rhs ||
        chain.resetAction.stepDelta != 0 ||
        chain.resetAction.compoundOp) {
      return false; // LCOV_EXCL_LINE
    }

    auto initBits = getConstantInitBits(
      *chain.resetAction.rhs,
      stateSymbol,
      memory.signature.width * memory.signature.depth);
    if (!initBits) {
      return false;
    }
    memory.initBits = std::move(*initBits);

    const auto* resetCondition = chain.resetCond;
    if (!tryConfigureInferredMemoryResetMode(
          *resetCondition,
          asyncResetEventExpr,
          asyncResetEventEdge,
          memory)) {
      return false;
    }
    // LCOV_EXCL_START
    memory.seqBlock = &block;
    return true;
    // LCOV_EXCL_STOP
  }

  return false;
}

SNLSVConstructorImpl::MemoryWriterCensus SNLSVConstructorImpl::collectMemoryWriters(const slang::ast::InstanceBodySymbol& body) {
  MemoryWriterCensus writers;
  auto collect = [&](const Symbol& sym) {
    if (sym.kind != SymbolKind::ProceduralBlock) {
      return;
    }
    const auto& block = sym.as<slang::ast::ProceduralBlockSymbol>();
    if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
        block.procedureKind != slang::ast::ProceduralBlockKind::Always) {
      return;
    }
    // Ownership is independent of inference eligibility: include whole-array
    // assignments and every indexed assignment, with one entry per block.
    auto visitor = slang::ast::makeVisitor(
      [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
        const slang::ast::ValueSymbol* symbol = nullptr;
        NLDB0::MemorySignature signature;
        if (tryGetRootValueSymbolReference(assignment.left(), symbol) && symbol &&
            getSupportedMemorySignature(symbol->getType(), signature)) {
          writers[symbol][&block].push_back(&assignment.left());
        }
        visitor.visitDefault(assignment);
      });
    getBlockBody(block).visit(visitor);
  };
  visitElaboratedNonGenerateMembers(body, collect);
  return writers;
}

bool SNLSVConstructorImpl::validateMemoryWriters(SNLDesign* design, const MemoryWriterCensus& writers) {
  // Generic lowering may share an array only when each block owns a
  // statically disjoint set of bits. Never return an ambiguous netlist.
  bool rejected = false;
  for (const auto* symbol : symbolsInDeclarationOrder(writers)) {
    const auto& blocks = writers.at(symbol);
    const auto inferred = inferredMemoryByStateSymbol_.find(symbol);
    if (inferred != inferredMemoryByStateSymbol_.end() &&
        inferredMemories_[inferred->second].signature.independentWriteClocks) {
      continue;
    }
    if (blocks.size() < 2) {
      continue;
    }
    std::unordered_set<SNLBitNet*> ownedBits;
    bool supported = true;
    for (const auto* block : symbolsInDeclarationOrder(blocks)) {
      std::unordered_set<SNLBitNet*> blockBits;
      // Revisit the statement tree with the same iteration constants used
      // by lowering; raw census expressions have no loop bindings.
      auto visitor = slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::ForLoopStatement& loop) {
          std::string reason;
          if (!unrollForLoopStatement(loop, [&]() {
                loop.body.visit(visitor);
                return supported;
              }, reason)) {
            supported = false;
          }
        },
        [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
          const slang::ast::ValueSymbol* root = nullptr;
          if (tryGetRootValueSymbolReference(assignment.left(), root) && root == symbol) {
            const Expression* lhs = &assignment.left();
            // An unresolved packed slice can conservatively own its entire
            // element. Distinct constant unpacked elements remain disjoint.
            if (hasDynamicSelectionInLHS(*lhs)) {
              lhs = stripConversions(*lhs);
              while (lhs && !lhs->type->isUnpackedArray()) {
                if (lhs->kind == slang::ast::ExpressionKind::RangeSelect) {
                  lhs = stripConversions(lhs->as<slang::ast::RangeSelectExpression>().value());
                } else if (lhs->kind == slang::ast::ExpressionKind::ElementSelect) {
                  const auto& select = lhs->as<slang::ast::ElementSelectExpression>();
                  if (select.value().type->isUnpackedArray()) break;
                  lhs = stripConversions(select.value());
                } else {
                  break;
                }
              }
            }
            std::vector<SNLBitNet*> bits;
            if (!lhs || hasDynamicSelectionInLHS(*lhs) ||
                !resolveAssignmentLHSBits(design, *lhs, bits, nullptr, true)) {
              supported = false;
            } else {
              blockBits.insert(bits.begin(), bits.end());
            }
          }
          visitor.visitDefault(assignment);
        });
      getBlockBody(*block).visit(visitor);
      for (auto* bit : blockBits) {
        if (!ownedBits.insert(bit).second) {
          supported = false;
        }
      }
      if (!supported) {
        break;
      }
    }
    if (!supported) {
      rejected = true;
      const auto reason = "Memory '" + std::string(symbol->name) +
        "': multiple sequential writers require disjoint constant selections; "
        "overlapping or dynamic writes are unsupported for this statement pattern";
      if (options_.blackboxMultiWriterMemories) {
        reportWarning(
          "multi_writer_memory_blackbox",
          reason + "; blackboxing entire module '" + design->getName().getString() +
            "' with ports preserved; its internal behavior is omitted",
          getSourceRange(*symbol));
      } else {
        reportUnsupportedError(reason, getSourceRange(*symbol));
      }
    }
  }
  if (rejected && !options_.blackboxMultiWriterMemories) {
    throwIfUnsupportedElements();
  }
  return !rejected;
}

void SNLSVConstructorImpl::collectDirectSequentialMemoryCandidates(
  const Statement& stmt,
  std::vector<const slang::ast::ValueSymbol*>& candidates,
  std::unordered_set<const slang::ast::ValueSymbol*>& seen) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return; // LCOV_EXCL_LINE
  }
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item) {
        collectDirectSequentialMemoryCandidates(*item, candidates, seen);
      }
    }
    return;
  }
  if (isLoopStatement(*current)) {
    collectDirectSequentialMemoryCandidates(
      getStaticLoopBody(*current),
      candidates,
      seen);
    return;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    collectDirectSequentialMemoryCandidates(conditional.ifTrue, candidates, seen);
    if (conditional.ifFalse) {
      collectDirectSequentialMemoryCandidates(*conditional.ifFalse, candidates, seen);
    }
    return;
  }
  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    for (const auto& item : caseStmt.items) {
      if (item.stmt) {
        collectDirectSequentialMemoryCandidates(*item.stmt, candidates, seen);
      }
    }
    if (caseStmt.defaultCase) {
      collectDirectSequentialMemoryCandidates(*caseStmt.defaultCase, candidates, seen);
    }
    return;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action) || !lhsExpr) {
    return;
  }
  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  NLDB0::MemorySignature signature;
  if (tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol) &&
      assignedSymbol &&
      !isValueSymbolReference(*lhsExpr, *assignedSymbol) &&
      getSupportedMemorySignature(assignedSymbol->getType(), signature) &&
      seen.insert(assignedSymbol).second) {
    candidates.push_back(assignedSymbol);
  }
}

bool SNLSVConstructorImpl::tryMatchDirectSequentialMemoryBlock(
  const slang::ast::ProceduralBlockSymbol& block,
  const slang::ast::ValueSymbol& stateSymbol,
  InferredMemory& memory,
  std::string& failureReason,
  bool allowNegativeClock) {
  // Candidate analysis is transactional: all mutable analysis products
  // live in this local object and are committed to `memory` only after the
  // complete reset and write program has matched.
  InferredMemory candidate;
  if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
      block.procedureKind != slang::ast::ProceduralBlockKind::Always) {
    return false; // LCOV_EXCL_LINE
  }

  const Statement* stmt = &getBlockBody(block);
  const TimingControl* timing = nullptr;
  if (const auto* timed = findTimedStatement(*stmt)) {
    // The write port of a memory reads the values before the edge, and such a
    // block the ones after it (IEEE 1800-2017, 14.13).
    if (waitedClockingBlocks_.contains(timed)) return false;
    timing = &timed->timing;
    stmt = &timed->stmt;
  }
  stmt = stmt ? unwrapStatement(*stmt) : nullptr;
  if (!stmt || !timing) {
    return false;
  }
  if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
      isCombinationalAlwaysTimingControl(*timing)) {
    return false;
  }
  if (isIgnorableSequentialStatementTree(*stmt)) {
    return false; // LCOV_EXCL_LINE -- indexed-write candidate collection excludes ignorable trees
  }

  auto clockEvent = getSequentialClockEventInfo(*timing, stmt);
  if (!clockEvent || (clockEvent->edge != slang::ast::EdgeKind::PosEdge &&
      !(allowNegativeClock && clockEvent->edge == slang::ast::EdgeKind::NegEdge))) {
    return false;
  }
  const auto* clockExpr = clockEvent->expr;

  auto asyncEvent = getSingleAsyncEventExpression(*timing, *clockExpr, clockEvent->edge);
  if (asyncEvent.multiple) {
    failureReason = "unsupported direct inferred memory event list with multiple async events";
    return false;
  }

  NLDB0::MemorySignature signature;
  if (!getSupportedMemorySignature(stateSymbol.getType(), signature)) {
    failureReason = "unsupported direct inferred memory state type"; // LCOV_EXCL_LINE
    return false; // LCOV_EXCL_LINE
  }
  std::vector<InferredMemoryGuard> guards;
  std::vector<InferredMemoryWriteAction> directWriteActions;

  std::vector<bool> initBits;
  const Expression* resetSignalExpr = nullptr;
  NLDB0::MemoryResetMode resetMode = NLDB0::MemoryResetMode::None;
  bool matchedResetForm = false;

  const auto* current = unwrapStatement(*stmt);
  if (current &&
      current->kind == slang::ast::StatementKind::Conditional) {
    const auto& topCond = current->as<slang::ast::ConditionalStatement>();
    if (topCond.conditions.size() == 1 && topCond.ifFalse) {
      if (analyzeDirectSequentialMemoryWriteStatement(
            *topCond.ifFalse,
            stateSymbol,
            signature,
            guards,
            directWriteActions,
            failureReason) &&
          !directWriteActions.empty()) {
        if (tryExtractSharedSequentialResetInitBits(
              topCond.ifTrue,
              stateSymbol,
              signature.width,
              signature.depth,
              initBits,
              failureReason)) {
          InferredMemory resetInfo;
          if (tryConfigureInferredMemoryResetMode(
                *topCond.conditions[0].expr,
                asyncEvent.expr,
                asyncEvent.edge,
                resetInfo)) {
            resetSignalExpr = resetInfo.resetSignalExpr;
            resetMode = resetInfo.signature.resetMode;
            matchedResetForm = true;
          }
        }
      }
    }
  }

  if (!matchedResetForm) {
    // Discard every product of the speculative reset-form analysis before
    // attempting the whole statement. This prevents a non-empty action
    // prefix from turning a failed match into a partially inferred memory.
    guards.clear();
    directWriteActions.clear();
    initBits.clear();
    resetSignalExpr = nullptr;
    resetMode = NLDB0::MemoryResetMode::None;
    failureReason.clear();
    if (!analyzeDirectSequentialMemoryWriteStatement(
          *stmt,
          stateSymbol,
          signature,
          guards,
          directWriteActions,
          failureReason) ||
        directWriteActions.empty()) {
      if (failureReason.empty()) {
        failureReason = "direct inferred memory block has no supported indexed writes";
      }
      return false;
    }
  }

  if (asyncEvent.expr && resetMode == NLDB0::MemoryResetMode::None) {
    failureReason = "unsupported asynchronous inferred memory block without matched reset";
    return false;
  }

  candidate.stateSymbol = &stateSymbol;
  candidate.shadowSymbol = nullptr;
  candidate.commitSymbol = nullptr;
  candidate.combBlock = nullptr;
  candidate.commitBlock = nullptr;
  candidate.seqBlock = &block;
  candidate.clockExpr = clockExpr;
  candidate.resetSignalExpr = resetSignalExpr;
  candidate.signature = signature;
  candidate.signature.resetMode = resetMode;
  if (!initBits.empty()) {
    candidate.initBits = std::move(initBits);
  }
  candidate.commitActionsByIndex.clear();
  for (auto& action : directWriteActions) {
    action.writerBlock = &block;
    action.clockExpr = clockExpr;
    action.negativeClock = clockEvent->edge == slang::ast::EdgeKind::NegEdge;
  }
  candidate.directWriteActions = std::move(directWriteActions);
  candidate.sourceRange = getSourceRange(block);
  memory = std::move(candidate);
  return true;
}

bool SNLSVConstructorImpl::analyzeInferredMemoryCombinationalStatement(
  const Statement& stmt,
  const InferredMemory& memory,
  bool topLevel,
  std::vector<InferredMemoryGuard>& guards,
  bool& sawBaseCopy,
  std::vector<InferredMemoryWriteAction>& actions,
  std::string& failureReason) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) {
    return true; // LCOV_EXCL_LINE
  }
  if (isIgnorableSequentialTimingStatement(*current) ||
      current->kind == slang::ast::StatementKind::Empty ||
      current->kind == slang::ast::StatementKind::VariableDeclaration) {
    return true;
  }

  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (!item) {
        continue; // LCOV_EXCL_LINE
      }
      if (!analyzeInferredMemoryCombinationalStatement(
            *item,
            memory,
            topLevel,
            guards,
            sawBaseCopy,
            actions,
            failureReason)) {
        return false;
      }
      if (isCurrentForLoopBreakRequested()) {
        break;
      }
    }
    return true;
  }

  if (isLoopStatement(*current)) {
    const auto& forStmt = *current;
    return unrollStaticLoopStatement(
      forStmt,
      [&]() {
        return analyzeInferredMemoryCombinationalStatement(
          getStaticLoopBody(forStmt),
          memory,
          false,
          guards,
          sawBaseCopy,
          actions,
          failureReason);
      },
      failureReason);
  }

  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& condStmt = current->as<slang::ast::ConditionalStatement>();
    bool constantBit = false;
    if (getConstantBit(*condStmt.conditions[0].expr, constantBit)) {
      const Statement* selectedStmt = constantBit ? &condStmt.ifTrue : condStmt.ifFalse;
      if (!selectedStmt) {
        return true;
      }
      return analyzeInferredMemoryCombinationalStatement(
        *selectedStmt,
        memory,
        false,
        guards,
        sawBaseCopy,
        actions,
        failureReason);
    }

    const bool hasLoopContext = hasActiveForLoopContext();
    const bool incomingBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;
    auto guardSourceRange = getSourceRange(*condStmt.conditions[0].expr);

    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }
    const size_t baseGuardCount = guards.size();
    guards.push_back(
      makeInferredMemoryConditionGuard(true, condStmt.conditions[0].expr, guardSourceRange));
    if (!analyzeInferredMemoryCombinationalStatement(
          condStmt.ifTrue,
          memory,
          false,
          guards,
          sawBaseCopy,
          actions,
          failureReason)) {
      return false;
    }
    guards.resize(baseGuardCount);
    const bool trueBreak = hasLoopContext ? isCurrentForLoopBreakRequested() : false;

    if (hasLoopContext) {
      setCurrentForLoopBreakRequested(false);
    }
    bool falseBreak = false;
    if (condStmt.ifFalse) {
      guards.push_back(
        makeInferredMemoryConditionGuard(false, condStmt.conditions[0].expr, guardSourceRange));
      if (!analyzeInferredMemoryCombinationalStatement(
            *condStmt.ifFalse,
            memory,
            false,
            guards,
            sawBaseCopy,
            actions,
            failureReason)) {
        return false;
      }
      guards.resize(baseGuardCount);
    }
    if (hasLoopContext) {
      falseBreak = isCurrentForLoopBreakRequested();
      setCurrentForLoopBreakRequested(incomingBreak || (trueBreak && falseBreak));
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Case) {
    const auto& caseStmt = current->as<slang::ast::CaseStatement>();
    if (caseStmt.condition != slang::ast::CaseStatementCondition::Normal) {
      std::ostringstream reason;
      reason << "unsupported inferred memory case condition kind "
             << static_cast<int>(caseStmt.condition);
      failureReason = reason.str();
      return false;
    }

    std::vector<const slang::ast::CaseStatement::ItemGroup*> previousItems;
    for (const auto& item : caseStmt.items) {
      const size_t baseGuardCount = guards.size();
      for (const auto* previous : previousItems) {
        guards.push_back({
          InferredMemoryGuard::Kind::CaseItemMatch,
          false,
          nullptr,
          &caseStmt.expr,
          &caseStmt,
          previous,
          getSourceRange(*previous->stmt)});
      }
      guards.push_back({
        InferredMemoryGuard::Kind::CaseItemMatch,
        true,
        nullptr,
        &caseStmt.expr,
        &caseStmt,
        &item,
        getSourceRange(*item.stmt)});
      if (!analyzeInferredMemoryCombinationalStatement(
            *item.stmt,
            memory,
            false,
            guards,
            sawBaseCopy,
            actions,
            failureReason)) {
        return false;
      }
      guards.resize(baseGuardCount);
      previousItems.push_back(&item);
    }

    if (caseStmt.defaultCase) {
      const size_t baseGuardCount = guards.size();
      for (const auto* previous : previousItems) {
        guards.push_back({
          InferredMemoryGuard::Kind::CaseItemMatch,
          false,
          nullptr,
          &caseStmt.expr,
          &caseStmt,
          previous,
          getSourceRange(*previous->stmt)});
      }
      if (!analyzeInferredMemoryCombinationalStatement(
            *caseStmt.defaultCase,
            memory,
            false,
            guards,
            sawBaseCopy,
            actions,
            failureReason)) {
        return false;
      }
      guards.resize(baseGuardCount);
    }
    return true;
  }

  if (current->kind == slang::ast::StatementKind::Break) {
    requestCurrentForLoopBreak();
    return true;
  }

  const Expression* lhsExpr = nullptr;
  AssignAction action;
  if (!extractAssignment(*current, lhsExpr, action)) {
    return true; // LCOV_EXCL_LINE
  }

  const slang::ast::ValueSymbol* assignedSymbol = nullptr;
  if (!lhsExpr || !tryGetRootValueSymbolReference(*lhsExpr, assignedSymbol) ||
      assignedSymbol != memory.shadowSymbol) {
    return true;
  }

  if (!action.rhs || action.stepDelta != 0 || action.compoundOp) {
    failureReason = "unsupported inferred memory shadow assignment action";
    return false;
  }

  if (isValueSymbolReference(*lhsExpr, *memory.shadowSymbol) &&
      isValueSymbolReference(*action.rhs, *memory.stateSymbol)) {
    if (!topLevel || !guards.empty()) {
      failureReason =
        "unsupported non-top-level whole-array shadow copy in inferred memory block";
      return false;
    }
    sawBaseCopy = true;
    return true;
  }

  const slang::ast::Expression* selectorExpr = nullptr;
  size_t bitOffset = 0;
  size_t bitWidth = 0;
  if (!tryExtractInferredMemoryWriteTarget(
        *lhsExpr,
        memory,
        selectorExpr,
        bitOffset,
        bitWidth,
        failureReason)) {
    std::vector<InferredMemoryDynamicTarget> dynamicTargets;
    if (!tryExpandInferredMemoryDynamicElementTarget(
          *lhsExpr,
          *memory.shadowSymbol,
          memory.signature.width,
          selectorExpr,
          dynamicTargets)) {
      return false;
    }
    for (const auto& target : dynamicTargets) {
      InferredMemoryWriteAction writeAction;
      writeAction.lhsExpr = lhsExpr;
      writeAction.selectorExpr = selectorExpr;
      writeAction.rhsExpr = action.rhs;
      writeAction.stepDelta = action.stepDelta;
      writeAction.compoundOp = action.compoundOp;
      writeAction.bitOffset = target.bitOffset;
      writeAction.bitWidth = target.bitWidth;
      writeAction.guards = guards;
      InferredMemoryGuard selectorGuard;
      selectorGuard.kind = InferredMemoryGuard::Kind::SelectorEqualsConstant;
      selectorGuard.expr = target.selectorExpr;
      selectorGuard.selectorIndex = target.selectorIndex;
      selectorGuard.sourceRange = getSourceRange(*target.selectorExpr);
      writeAction.guards.push_back(std::move(selectorGuard));
      writeAction.loopConstantBindings = captureActiveForLoopConstants();
      writeAction.sourceRange = getSourceRange(*lhsExpr);
      actions.push_back(std::move(writeAction));
    }
    return true;
  }

  InferredMemoryWriteAction writeAction;
  writeAction.lhsExpr = lhsExpr;
  writeAction.selectorExpr = selectorExpr;
  writeAction.rhsExpr = action.rhs;
  writeAction.stepDelta = action.stepDelta;
  writeAction.compoundOp = action.compoundOp;
  writeAction.bitOffset = bitOffset;
  writeAction.bitWidth = bitWidth;
  writeAction.guards = guards;
  writeAction.loopConstantBindings = captureActiveForLoopConstants();
  writeAction.sourceRange = getSourceRange(*lhsExpr);
  actions.push_back(std::move(writeAction));
  return true;
}

const Statement* SNLSVConstructorImpl::getOnlyInitialStatement(
  const Statement& stmt, const slang::ast::ValueSymbol* target) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current || current->kind != slang::ast::StatementKind::List) {
    return current;
  }
  // Slang places a for-loop's initialized loop variable declaration
  // immediately before the loop. Its initializer is consumed by the loop
  // analysis, so it is not a second independent initial statement.
  std::unordered_set<const Symbol*> loopVariables;
  for (const auto* item : current->as<slang::ast::StatementList>().list) {
    const Statement* candidate = item ? unwrapStatement(*item) : nullptr;
    if (candidate && candidate->kind == slang::ast::StatementKind::ForLoop) {
      for (const auto* variable : candidate->as<slang::ast::ForLoopStatement>().loopVars)
        loopVariables.insert(variable);
    }
  }
  const Statement* only = nullptr;
  for (const auto* item : current->as<slang::ast::StatementList>().list) {
    const Statement* candidate = item ? unwrapStatement(*item) : nullptr;
    if (!candidate || candidate->kind == slang::ast::StatementKind::Empty ||
        (candidate->kind == slang::ast::StatementKind::VariableDeclaration &&
         (candidate->as<slang::ast::VariableDeclStatement>().symbol.getInitializer() ==
            nullptr || loopVariables.contains(
              &candidate->as<slang::ast::VariableDeclStatement>().symbol)))) {
      continue;
    }
    if (target) {
      std::unordered_set<const slang::ast::ValueSymbol*> roots;
      collectInitialAssignmentRoots(*candidate, roots);
      // Preserve statements with no known target so timing and arbitrary
      // runtime behavior cannot disappear during projection.
      if (!roots.empty() && !roots.contains(target)) continue;
    }
    if (only) {
      return nullptr;
    }
    only = candidate;
  }
  return only;
}

void SNLSVConstructorImpl::collectInitialAssignmentRoots(
  const Statement& stmt,
  std::unordered_set<const slang::ast::ValueSymbol*>& roots) const {
  const Statement* current = unwrapStatement(stmt);
  if (!current) return; // LCOV_EXCL_LINE
  if (current->kind == slang::ast::StatementKind::List) {
    for (const auto* item : current->as<slang::ast::StatementList>().list) {
      if (item) collectInitialAssignmentRoots(*item, roots);
    }
    return;
  }
  if (isLoopStatement(*current)) {
    collectInitialAssignmentRoots(
      getStaticLoopBody(*current), roots);
    return;
  }
  if (current->kind == slang::ast::StatementKind::Conditional) {
    const auto& conditional = current->as<slang::ast::ConditionalStatement>();
    int64_t value = 0;
    if (conditional.conditions.size() == 1 && conditional.conditions[0].expr &&
        evaluateConfigurationConstant(*conditional.conditions[0].expr, value)) {
      const auto* selected = value ? &conditional.ifTrue : conditional.ifFalse;
      if (selected) collectInitialAssignmentRoots(*selected, roots);
      return;
    }
    collectInitialAssignmentRoots(conditional.ifTrue, roots);
    if (conditional.ifFalse) collectInitialAssignmentRoots(*conditional.ifFalse, roots);
    return;
  }
  if (const auto* call = getReadMemoryCall(*current)) {
    const auto arguments = call->arguments();
    const slang::ast::ValueSymbol* root = nullptr;
    const auto* target = arguments.size() < 2 ? nullptr : stripConnectionLValueArgConversions(*arguments[1], true);
    if (target && tryGetValueSymbolReference(*target, root) && root) roots.insert(root);
    return;
  }
  const Expression* lhs = nullptr;
  AssignAction action;
  const slang::ast::ValueSymbol* root = nullptr;
  if (extractAssignment(*current, lhs, action) && lhs &&
      tryGetRootValueSymbolReference(*lhs, root) && root) {
    roots.insert(root);
  }
}

bool SNLSVConstructorImpl::getForLoopInitializerExpression(
  const slang::ast::ForLoopStatement& loop,
  const Symbol*& loopSymbol,
  const Expression*& initializer) const {
  loopSymbol = nullptr;
  initializer = nullptr;
  if (loop.loopVars.size() == 1 && loop.initializers.size() <= 1) {
    loopSymbol = loop.loopVars.front(); // LCOV_EXCL_LINE
    initializer = loop.loopVars.front()->getInitializer(); // LCOV_EXCL_LINE
    return loopSymbol && initializer; // LCOV_EXCL_LINE
  }
  if (!loop.loopVars.empty() || loop.initializers.size() != 1) return false;
  const auto* init = stripConversions(*loop.initializers.front());
  if (!init || init->kind != slang::ast::ExpressionKind::Assignment) return false;
  const auto& assignment = init->as<slang::ast::AssignmentExpression>();
  const auto* lhs = stripConversions(assignment.left());
  if (!lhs || !slang::ast::ValueExpressionBase::isKind(lhs->kind)) return false;
  loopSymbol = &lhs->as<slang::ast::ValueExpressionBase>().symbol;
  initializer = &assignment.right();
  return true;
}

bool SNLSVConstructorImpl::getSimplePositiveForLoopStep(
  const slang::ast::ForLoopStatement& loop,
  const Symbol& loopSymbol,
  int64_t& step) const {
  if (loop.steps.size() != 1 || !loop.steps.front()) return false;
  int64_t next = 0;
  std::string failureReason;
  if (!applyForLoopStepExpression(
        *loop.steps.front(), loopSymbol, next, failureReason) || next <= 0) {
    return false;
  }
  int64_t nextFromOne = 1;
  if (!applyForLoopStepExpression(
        *loop.steps.front(), loopSymbol, nextFromOne, failureReason) ||
      nextFromOne - 1 != next) {
    return false; // LCOV_EXCL_LINE
  }
  step = next;
  return true;
}

bool SNLSVConstructorImpl::getAffineLoopExpression(
  const Expression& expr,
  const Symbol& symbol,
  int64_t& coefficient,
  int64_t& offset) const {
  const auto* stripped = stripConversions(expr);
  if (!stripped) return false; // LCOV_EXCL_LINE
  if (isForLoopControlSymbolRef(*stripped, symbol)) {
    coefficient = 1;
    offset = 0;
    return true;
  }
  if (getConstantInt64(*stripped, offset)) {
    coefficient = 0;
    return true;
  }
  if (stripped->kind != slang::ast::ExpressionKind::BinaryOp) return false;
  const auto& binary = stripped->as<slang::ast::BinaryExpression>();
  if (binary.op != slang::ast::BinaryOperator::Add &&
      binary.op != slang::ast::BinaryOperator::Subtract) {
    return false;
  }
  int64_t leftCoefficient = 0;
  int64_t leftOffset = 0;
  int64_t rightCoefficient = 0;
  int64_t rightOffset = 0;
  if (!getAffineLoopExpression(
        binary.left(), symbol, leftCoefficient, leftOffset) ||
      !getAffineLoopExpression(
        binary.right(), symbol, rightCoefficient, rightOffset)) {
    return false;
  }
  coefficient = binary.op == slang::ast::BinaryOperator::Add
    ? leftCoefficient + rightCoefficient
    : leftCoefficient - rightCoefficient;
  offset = binary.op == slang::ast::BinaryOperator::Add
    ? leftOffset + rightOffset
    : leftOffset - rightOffset;
  return true;
}

bool SNLSVConstructorImpl::getLessThanLoopBound(
  const slang::ast::ForLoopStatement& loop,
  const Symbol& loopSymbol,
  const Expression*& bound) const {
  if (!loop.stopExpr) return false;
  const auto* stop = stripConversions(*loop.stopExpr);
  if (!stop || stop->kind != slang::ast::ExpressionKind::BinaryOp) return false;
  const auto& binary = stop->as<slang::ast::BinaryExpression>();
  if (binary.op != slang::ast::BinaryOperator::LessThan ||
      !isForLoopControlSymbolRef(binary.left(), loopSymbol)) {
    return false;
  }
  bound = &binary.right();
  return true;
}

bool SNLSVConstructorImpl::extractUniformInitialMemoryAssignment(
  const Statement& stmt,
  const InferredMemory& memory,
  const Symbol& selectorSymbol,
  std::vector<bool>& entryBits,
  std::string& failureReason) const {
  const Statement* assignmentStmt = getOnlyInitialStatement(stmt, memory.stateSymbol);
  const Expression* lhs = nullptr;
  AssignAction action;
  if (!assignmentStmt || !extractAssignment(*assignmentStmt, lhs, action) ||
      !lhs || !action.rhs ||
      assignmentStmt->as<slang::ast::ExpressionStatement>().expr.as<slang::ast::AssignmentExpression>().timingControl ||
      action.stepDelta != 0 || action.compoundOp) {
    failureReason = "expected one constant indexed assignment without timing controls";
    return false;
  }
  const Expression* selector = nullptr;
  size_t bitOffset = 0;
  size_t bitWidth = 0;
  if (!tryExtractInferredMemoryEntryTarget(
        *lhs,
        *memory.stateSymbol,
        memory.signature.width,
        selector,
        bitOffset,
        bitWidth,
        failureReason) ||
      !selector || bitOffset != 0 || bitWidth != memory.signature.width ||
      !isForLoopControlSymbolRef(*selector, selectorSymbol)) {
    failureReason = "initial assignment is not a full entry indexed by the loop variable";
    return false;
  }
  auto bits = getConstantInitBits(
    *action.rhs, *memory.stateSymbol, memory.signature.width);
  if (!bits) {
    failureReason = "initial memory fill value is not a constant entry value";
    return false;
  }
  entryBits = std::move(*bits);
  return true;
}

bool SNLSVConstructorImpl::analyzeUniformInitialMemoryFill(
  const Statement& stmt,
  const InferredMemory& memory,
  std::vector<bool>& initBits,
  std::string& failureReason) const {
  const Statement* top = getOnlyInitialStatement(stmt, memory.stateSymbol);
  if (!top || top->kind != slang::ast::StatementKind::ForLoop) {
    failureReason = "expected a constant for-loop fill";
    return false;
  }
  const auto& outer = top->as<slang::ast::ForLoopStatement>();
  const Symbol* outerSymbol = nullptr;
  const Expression* outerInitializer = nullptr;
  const Expression* outerBound = nullptr;
  int64_t outerStart = 0;
  int64_t outerLimit = 0;
  int64_t outerStep = 0;
  if (!getForLoopInitializerExpression(outer, outerSymbol, outerInitializer) ||
      !outerSymbol || !getConstantInt64(*outerInitializer, outerStart) ||
      !getLessThanLoopBound(outer, *outerSymbol, outerBound) ||
      !getConstantInt64(*outerBound, outerLimit) ||
      !getSimplePositiveForLoopStep(outer, *outerSymbol, outerStep)) {
    failureReason = "unsupported symbolic outer loop domain";
    return false;
  }

  const auto depth = static_cast<int64_t>(memory.signature.depth);
  std::vector<bool> entryBits;
  const Statement* outerBody = getOnlyInitialStatement(outer.body, memory.stateSymbol);
  if (outerBody && outerBody->kind != slang::ast::StatementKind::ForLoop) {
    if (outerStart != 0 || outerLimit != depth || outerStep != 1 ||
        !extractUniformInitialMemoryAssignment(
          *outerBody, memory, *outerSymbol, entryBits, failureReason)) {
      if (failureReason.empty()) {
        failureReason = "loop range does not fully cover memory '" +
          std::string(memory.stateSymbol->name) + "'";
      }
      return false;
    }
  } else if (outerBody) {
    const auto& inner = outerBody->as<slang::ast::ForLoopStatement>();
    const Symbol* innerSymbol = nullptr;
    const Expression* innerInitializer = nullptr;
    const Expression* innerBound = nullptr;
    int64_t innerStartCoefficient = 0;
    int64_t innerStartOffset = 0;
    int64_t innerBoundCoefficient = 0;
    int64_t innerBoundOffset = 0;
    int64_t innerStep = 0;
    if (!getForLoopInitializerExpression(inner, innerSymbol, innerInitializer) ||
        !innerSymbol ||
        !getAffineLoopExpression(
          *innerInitializer,
          *outerSymbol,
          innerStartCoefficient,
          innerStartOffset) ||
        !getLessThanLoopBound(inner, *innerSymbol, innerBound) ||
        !getAffineLoopExpression(
          *innerBound,
          *outerSymbol,
          innerBoundCoefficient,
          innerBoundOffset) ||
        !getSimplePositiveForLoopStep(inner, *innerSymbol, innerStep) ||
        outerStart != 0 || outerLimit != depth || outerStep <= 0 ||
        depth % outerStep != 0 ||
        innerStartCoefficient != 1 || innerStartOffset != 0 ||
        innerBoundCoefficient != 1 || innerBoundOffset != outerStep ||
        innerStep != 1 ||
        !extractUniformInitialMemoryAssignment(
          inner.body, memory, *innerSymbol, entryBits, failureReason)) {
      if (failureReason.empty()) {
        failureReason = "nested loop ranges do not form a complete non-overlapping memory fill";
      }
      return false;
    }
  } else {
    failureReason = "initial memory loop has no assignment body";
    return false;
  }

  initBits.clear();
  initBits.reserve(memory.signature.width * memory.signature.depth);
  for (size_t entry = 0; entry < memory.signature.depth; ++entry) {
    initBits.insert(initBits.end(), entryBits.begin(), entryBits.end());
  }
  return true;
}

void SNLSVConstructorImpl::mergeInitialMemoryBlocks(
  const std::vector<const slang::ast::ProceduralBlockSymbol*>& initialBlocks) {
  for (const auto* block : initialBlocks) {
    if (!block) continue; // LCOV_EXCL_LINE
    std::unordered_set<const slang::ast::ValueSymbol*> roots;
    collectInitialAssignmentRoots(getBlockBody(*block), roots);
    std::vector<const slang::ast::ValueSymbol*> memoryRoots;
    for (const auto* root : roots) {
      NLDB0::MemorySignature signature;
      if (root && getSupportedMemorySignature(root->getType(), signature)) {
        memoryRoots.push_back(root);
      }
    }
    if (memoryRoots.empty()) continue;
    std::sort(memoryRoots.begin(), memoryRoots.end(), [](const auto* lhs, const auto* rhs) {
      return symbolDeclarationOrder(lhs) < symbolDeclarationOrder(rhs);
    });
    bool allInferred = roots.size() == memoryRoots.size();
    for (const auto* stateSymbol : memoryRoots) {
      const auto found = inferredMemoryByStateSymbol_.find(stateSymbol);
      if (found == inferredMemoryByStateSymbol_.end()) {
        allInferred = false;
        continue;
      }
      auto& memory = inferredMemories_[found->second];
      std::vector<bool> initBits;
      std::string failureReason;
      bool hasInitWrites = true;
      bool valid = analyzeUniformInitialMemoryFill(getBlockBody(*block), memory, initBits, failureReason);
      if (!valid) {
        initBits.assign(memory.signature.width * memory.signature.depth, false);
        std::vector<bool> assigned(initBits.size(), false);
        std::string digits(initBits.size(), 'x');
        bool sawReadMemory = false;
        const auto readMemory = [&](const ReadMemoryImage& image) {
          if (image.symbol != stateSymbol) return true;
          sawReadMemory = true;
          for (const auto& [index, word] : image.words) {
            const auto range = stateSymbol->getType().getCanonicalType().getFixedRange();
            const auto base = static_cast<size_t>(index - std::min(range.left, range.right)) * memory.signature.width;
            for (size_t bit = 0; bit < word.size(); ++bit) {
              if (assigned[base + bit]) {
                failureReason = "multiple initial memory assignments target the same bit";
                return false;
              }
              assigned[base + bit] = true;
              digits[base + bit] = word[bit];
            }
          }
          return true;
        };
        valid = visitConstantInitialAssignments(getBlockBody(*block),
          [&](const Expression& lhs, const AssignAction& action) {
            const slang::ast::ValueSymbol* root = nullptr;
            if (!tryGetRootValueSymbolReference(lhs, root)) return false;
            if (root != stateSymbol) return true;
            const Expression* selector = nullptr;
            size_t offset = 0, width = 0;
            int32_t index = 0;
            if (!tryExtractInferredMemoryEntryTarget(lhs, *stateSymbol, memory.signature.width,
                  selector, offset, width, failureReason) || !selector ||
                !getConstantInt32(*selector, index)) return false;
            const auto range = stateSymbol->getType().getCanonicalType().getFixedRange();
            if (!range.containsPoint(index)) return true;
            // Memory ports use numeric entry addresses, independently of
            // the declaration's ascending / descending flattening order.
            const auto entry = static_cast<size_t>(index - std::min(range.left, range.right));
            const auto base = entry * memory.signature.width + offset;
            auto bits = getConstantInitBits(*action.rhs, *stateSymbol, width);
            if (!bits) return false;
            for (size_t bit = 0; bit < width; ++bit) {
              if (assigned[base + bit]) {
                failureReason = "multiple initial memory assignments target the same bit";
                return false;
              }
              initBits[base + bit] = (*bits)[bit];
              digits[base + bit] = (*bits)[bit] ? '1' : '0';
              assigned[base + bit] = true;
            }
            return true;
          }, failureReason, false, readMemory);
        hasInitWrites = !sawReadMemory ||
          std::any_of(assigned.begin(), assigned.end(), [](bool bit) { return bit; });
        if (valid && sawReadMemory && hasInitWrites) {
          memory.initialDigits = std::move(digits);
        }
        // A word that no assignment fills starts with the default value of
        // its type (IEEE 1800-2017, 6.8): 0 for two-state bits, x for the
        // others, kept as a digit of the image as for a file read in part.
        if (valid && !sawReadMemory && !std::all_of(assigned.begin(), assigned.end(), [](bool bit) { return bit; })) {
          const bool fourState = stateSymbol->getType().isFourState();
          for (size_t bit = 0; bit < digits.size(); ++bit) {
            if (!assigned[bit]) digits[bit] = fourState ? 'x' : '0';
          }
          memory.initialDigits = std::move(digits);
        }
      }
      if (valid && hasInitWrites && memory.hasInitialValue) {
        failureReason = "multiple initial blocks initialize the same inferred memory";
        valid = false;
      }
      if (!valid) {
        reportUnsupportedError("unsupported initial memory initialization for memory '" +
          std::string(stateSymbol->name) + "': " + failureReason, getSourceRange(*block));
        continue;
      }
      if (hasInitWrites) {
        memory.initBits = std::move(initBits);
        memory.hasInitialValue = true;
        memory.sourceRange = getSourceRange(*block);
      }
    }
    if (allInferred) handledInitialBlocks_.insert(block);
  }
}

bool SNLSVConstructorImpl::writesChangingValues(const InferredMemory& memory) const {
  using Symbols = std::unordered_set<const Symbol*>;
  const auto isMemory = [&](const Symbol* symbol) {
    return symbol && (symbol == memory.stateSymbol || symbol == memory.shadowSymbol ||
      symbol == memory.commitSymbol);
  };
  const auto changes = [&](const slang::ast::ProceduralBlockSymbol& block, bool clocked) {
    bool found = false;
    // Whether the expression at hand is one that a write of the memory uses.
    bool used = false;
    // The variables written so far (clocked), or used so far (combinational),
    // on some path to the statement at hand. The paths are followed as the Java
    // Language Specification does for a variable that is not "definitely
    // unassigned" (Java SE 21 edition, chapter 16, "Definite Assignment").
    Symbols before;
    Symbols locals, indices;
    const auto writesTo = [&](const Expression& target) {
      bool writes = false;
      forEachWritten(target, [&](const Expression& variable) {
        writes = writes || isMemory(variable.getSymbolReference());
      });
      return writes;
    };
    const auto writesMemory = [&](const Statement& statement) {
      bool writes = false;
      statement.visit(slang::ast::makeVisitor(
        [&](auto&, const slang::ast::AssignmentExpression& assignment) {
          writes = writes || writesTo(assignment.left());
        }));
      return writes;
    };
    const auto read = [&](const Symbol& symbol) {
      if (indices.contains(&symbol)) return;
      if (isMemory(&symbol)) {
        found = found || (clocked && before.contains(&symbol));
      } else if (used) {
        found = found || locals.contains(&symbol) || (clocked && before.contains(&symbol));
        if (!clocked) before.insert(&symbol);
      }
    };
    const auto write = [&](const Expression& target, bool blocking) {
      forEachWritten(target, [&](const Expression& variable) {
        const auto* symbol = variable.getSymbolReference();
        if (!symbol || indices.contains(symbol)) return;
        if (!clocked) found = found || before.contains(symbol);
        else if (blocking) before.insert(symbol);
      });
    };
    const auto withUse = [&](bool use, const auto& visit) {
      const bool saved = std::exchange(used, use);
      visit();
      used = saved;
    };
    // The paths that start here, each from what holds here.
    const auto branches = [&](const std::vector<const Statement*>& paths, auto& self) {
      const auto start = before;
      auto after = start;
      for (const auto* path : paths) {
        before = start;
        if (path) path->visit(self);
        after.insert(before.begin(), before.end());
      }
      before = std::move(after);
    };
    // The body twice: a turn follows the writes and the uses of the one before.
    const auto loop = [&](const Statement& statement, const Symbols& own, auto& self) {
      const auto outer = indices;
      indices.insert(own.begin(), own.end());
      const auto& body = getStaticLoopBody(statement);
      if (const auto* tested = getLoopExpression(statement))
        withUse(writesMemory(body), [&]() { tested->visit(self); });
      body.visit(self);
      body.visit(self);
      indices = outer;
      if (clocked) before.insert(own.begin(), own.end());
    };
    auto visitor = slang::ast::makeVisitor(
      [](auto&, const slang::ast::ImmediateAssertionStatement&) {},
      [](auto&, const slang::ast::ConcurrentAssertionStatement&) {},
      [&](auto& self, const slang::ast::VariableDeclStatement& declaration) {
        if (const auto* value = declaration.symbol.getInitializer()) value->visit(self);
        locals.insert(&declaration.symbol);
      },
      [&](auto& self, const slang::ast::ConditionalStatement& statement) {
        withUse(writesMemory(statement), [&]() {
          for (const auto& condition : statement.conditions) condition.expr->visit(self);
        });
        branches({&statement.ifTrue, statement.ifFalse}, self);
      },
      [&](auto& self, const slang::ast::CaseStatement& statement) {
        std::vector<const Statement*> paths {statement.defaultCase};
        withUse(writesMemory(statement), [&]() {
          statement.expr.visit(self);
          for (const auto& item : statement.items) {
            for (const auto* match : item.expressions) match->visit(self);
            paths.push_back(item.stmt);
          }
        });
        branches(paths, self);
      },
      [&](auto& self, const slang::ast::ForLoopStatement& statement) {
        Symbols own(statement.loopVars.begin(), statement.loopVars.end());
        for (const auto* start : statement.initializers) {
          start->visit(self);
          if (start->kind != slang::ast::ExpressionKind::Assignment) continue;
          own.insert(start->as<slang::ast::AssignmentExpression>().left().getSymbolReference());
        }
        loop(statement, own, self);
      },
      [&](auto& self, const slang::ast::ForeachLoopStatement& statement) {
        Symbols own;
        for (const auto& dimension : statement.loopDims) own.insert(dimension.loopVar);
        loop(statement, own, self);
      },
      [&](auto& self, const slang::ast::RepeatLoopStatement& statement) {
        loop(statement, {}, self);
      },
      [&](auto& self, const slang::ast::WhileLoopStatement& statement) {
        loop(statement, {}, self);
      },
      [&](auto& self, const slang::ast::DoWhileLoopStatement& statement) {
        loop(statement, {}, self);
      },
      [&](auto& self, const slang::ast::ForeverLoopStatement& statement) {
        loop(statement, {}, self);
      },
      [&](auto& self, const slang::ast::AssignmentExpression& assignment) {
        withUse(used || writesTo(assignment.left()), [&]() {
          assignment.right().visit(self);
          forEachWritten(assignment.left(), [](const Expression&) {},
            [&](const Expression& index) { index.visit(self); });
        });
        write(assignment.left(), !assignment.isNonBlocking());
      },
      [&](auto& self, const slang::ast::UnaryExpression& unary) {
        self.visitDefault(unary);
        if (slang::ast::OpInfo::isLValue(unary.op)) write(unary.operand(), true);
      },
      [&](auto& self, const slang::ast::CallExpression& call) {
        self.visitDefault(call);
        forEachReadOfCall(call, read);
      },
      [&](auto&, const slang::ast::ValueExpressionBase& value) { read(value.symbol); });
    getBlockBody(block).visit(visitor);
    return found;
  };
  return (memory.seqBlock && changes(*memory.seqBlock, true)) ||
    (memory.combBlock && changes(*memory.combBlock, false)) ||
    (memory.commitBlock && changes(*memory.commitBlock, false));
}

void SNLSVConstructorImpl::inferMemories(
  SNLDesign* /*design*/, const InstanceBodySymbol& body, MemoryWriterCensus& writerCensus) {
  inferredMemories_.clear();
  inferredMemoryByStateSymbol_.clear();
  inferredMemoryCombBlocks_.clear();
  inferredMemorySequentialBlocks_.clear();

  std::vector<const slang::ast::ProceduralBlockSymbol*> sequentialBlocks;
  std::vector<const slang::ast::ProceduralBlockSymbol*> combinationalBlocks;
  std::vector<const slang::ast::ProceduralBlockSymbol*> initialBlocks;
  auto collectProceduralBlock = [&](const Symbol& sym) {
    if (sym.kind != SymbolKind::ProceduralBlock) {
      return;
    }
    const auto& block = sym.as<slang::ast::ProceduralBlockSymbol>();
    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysFF ||
        block.procedureKind == slang::ast::ProceduralBlockKind::Always) {
      sequentialBlocks.push_back(&block);
    }
    if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb) {
      combinationalBlocks.push_back(&block);
    }
    if (block.procedureKind == slang::ast::ProceduralBlockKind::Initial) {
      initialBlocks.push_back(&block);
    }
  };
  visitElaboratedNonGenerateMembers(body, collectProceduralBlock);

  writerCensus = collectMemoryWriters(body);
  for (const auto* symbol : symbolsInDeclarationOrder(writerCensus)) {
    const auto& writers = writerCensus.at(symbol);
    if (writers.size() < 2) continue;
    const auto& stateType = symbol->getType().getCanonicalType();
    if (std::min(stateType.getFixedRange().left, stateType.getFixedRange().right) != 0 ||
        stateType.getArrayElementType()->getCanonicalType().isUnpackedArray()) continue;
    InferredMemory memory;
    bool matched = true;
    bool dynamicAddress = false;
    for (const auto* block : sequentialBlocks) {
      if (!writers.contains(block)) continue;
      // Blocking state updates can affect later guards and data within the
      // process. The independent-port path accepts nonblocking writes only,
      // apart from statically unrolled loop control variables.
      std::unordered_set<const Symbol*> loopVariables;
      auto loops = slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::ForLoopStatement& loop) {
          for (const auto* variable : loop.loopVars) loopVariables.insert(variable);
          visitor.visitDefault(loop);
        });
      getBlockBody(*block).visit(loops);
      auto scheduling = slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::ForLoopStatement& loop) {
          // Loop controls are evaluated by unrolling. A blocking update in
          // the body (including to the iteration variable) is not a port.
          loop.body.visit(visitor);
        },
        [&](auto& visitor, const slang::ast::VariableDeclStatement& declaration) {
          if (!loopVariables.contains(&declaration.symbol)) matched = false;
          visitor.visitDefault(declaration);
        },
        [&](auto& visitor, const slang::ast::AssignmentExpression& assignment) {
          if (assignment.isBlocking()) matched = false;
          visitor.visitDefault(assignment);
        });
      getBlockBody(*block).visit(scheduling);
      InferredMemory candidate;
      std::string reason;
      if (!matched || !tryMatchDirectSequentialMemoryBlock(
            *block, *symbol, candidate, reason, true) ||
          candidate.signature.resetMode != NLDB0::MemoryResetMode::None) {
        matched = false;
        break;
      }
      if (!memory.stateSymbol) {
        memory.stateSymbol = symbol;
        memory.signature = candidate.signature;
        memory.signature.independentWriteClocks = true;
        memory.clockExpr = candidate.clockExpr;
        memory.sourceRange = getSourceRange(*symbol);
      }
      for (auto& action : candidate.directWriteActions) {
        withActiveForLoopConstants(action.loopConstantBindings, [&]() {
          int32_t index = 0;
          dynamicAddress |= !getConstantInt32(*action.selectorExpr, index);
          return true;
        });
        memory.directWriteActions.push_back(std::move(action));
      }
      memory.writerBlocks.push_back(block);
    }
    if (matched && dynamicAddress && memory.writerBlocks.size() == writers.size()) {
      const auto index = inferredMemories_.size();
      inferredMemories_.push_back(std::move(memory));
      inferredMemoryByStateSymbol_[symbol] = index;
      reportWarning("multi_clock_memory_collision",
        "Memory '" + std::string(symbol->name) +
          "' inferred with independent write ports; simultaneous writes from "
          "different processes to the same address and overlapping bits are "
          "unspecified (no cross-process priority); same-edge reads return old data",
        getSourceRange(*symbol));
    }
  }

  const auto hasMultipleWriters = [&](const slang::ast::ValueSymbol* symbol) {
    const auto found = writerCensus.find(symbol);
    if (found == writerCensus.end() || found->second.size() < 2) {
      return false;
    }
    if (warnedUninferredMemorySymbols_.insert(symbol).second) {
      std::ostringstream reason;
      reason << "Memory '" << std::string(symbol->name)
             << "' was not inferred as naja_mem: written from "
             << found->second.size()
             << " sequential blocks; "
             << (options_.blackboxMultiWriterMemories
                   ? "checking for disjoint constant selections before lowering"
                   : "using generic sequential lowering");
      reportWarning(
        "uninferred_memory_generic_sequential_lowering",
        reason.str(), getSourceRange(*symbol));
    }
    return true;
  };

  for (const auto* blockPtr : combinationalBlocks) {
    const auto& block = *blockPtr;
    const Statement* combStmt = unwrapStatement(getBlockBody(block));
    if (!combStmt) {
      continue; // LCOV_EXCL_LINE
    }
    std::vector<const Statement*> topLevelStatements;
    if (combStmt->kind == slang::ast::StatementKind::List) {
      for (const auto* item : combStmt->as<slang::ast::StatementList>().list) {
        if (item) {
          topLevelStatements.push_back(item);
        }
      }
    } else {
      topLevelStatements.push_back(combStmt);
    }

    std::unordered_set<const slang::ast::ValueSymbol*> localStateCandidates;
    for (const auto* topLevelStmt : topLevelStatements) {
      const Expression* copyLhs = nullptr;
      AssignAction copyAction;
      if (!topLevelStmt || !extractAssignment(*topLevelStmt, copyLhs, copyAction) ||
          !copyAction.rhs || copyAction.stepDelta != 0 || copyAction.compoundOp) {
          continue;
      }

      const slang::ast::ValueSymbol* shadowSymbol = nullptr;
      const slang::ast::ValueSymbol* stateSymbol = nullptr;
      if (!tryGetValueSymbolReference(*copyLhs, shadowSymbol) ||
          !tryGetValueSymbolReference(*copyAction.rhs, stateSymbol) ||
          shadowSymbol == stateSymbol ||
          inferredMemoryByStateSymbol_.contains(stateSymbol) ||
          localStateCandidates.contains(stateSymbol)) {
        continue;
      }

      NLDB0::MemorySignature signature;
      if (!getSupportedMemorySignature(stateSymbol->getType(), signature)) {
        continue;
      }
      NLDB0::MemorySignature shadowSignature;
      if (!getSupportedMemorySignature(shadowSymbol->getType(), shadowSignature) ||
          !(shadowSignature == signature)) {
        continue; // LCOV_EXCL_LINE
      }

      if (hasMultipleWriters(stateSymbol)) {
        continue;
      }

      InferredMemory memory;
      memory.stateSymbol = stateSymbol;
      memory.shadowSymbol = shadowSymbol;
      memory.combBlock = &block;
      memory.signature = signature;
      memory.sourceRange = getSourceRange(block);

      bool matchedSequential = false;
      for (const auto* seqBlock : sequentialBlocks) {
        InferredMemory candidate = memory;
        if (tryMatchSequentialMemoryBlock(
              *seqBlock,
              *stateSymbol,
              *shadowSymbol,
              combinationalBlocks,
              candidate)) {
          memory = std::move(candidate);
          matchedSequential = true;
          break;
        }
      }
      if (!matchedSequential) {
        continue;
      }

      const size_t memoryIndex = inferredMemories_.size();
      inferredMemories_.push_back(std::move(memory));
      inferredMemoryByStateSymbol_[stateSymbol] = memoryIndex;
      localStateCandidates.insert(stateSymbol);
    }
  }

  const auto collectDirectCandidates =
    [&](const slang::ast::ProceduralBlockSymbol& seqBlock,
        std::vector<const slang::ast::ValueSymbol*>& candidates) {
    const Statement* candidateStmt = &getBlockBody(seqBlock);
    if (const auto* timed = findTimedStatement(*candidateStmt)) {
      candidateStmt = &timed->stmt;
    }
    candidateStmt = candidateStmt ? unwrapStatement(*candidateStmt) : nullptr;
    if (!candidateStmt) {
      return; // LCOV_EXCL_LINE
    }
    std::unordered_set<const slang::ast::ValueSymbol*> seenCandidates;
    collectDirectSequentialMemoryCandidates(
      *candidateStmt,
      candidates,
      seenCandidates);
  };

  for (const auto* seqBlock : sequentialBlocks) {
    std::vector<const slang::ast::ValueSymbol*> candidates;
    collectDirectCandidates(*seqBlock, candidates);
    for (const auto* stateSymbol : candidates) {
      if (!stateSymbol || inferredMemoryByStateSymbol_.contains(stateSymbol)) {
        continue;
      }
      if (hasMultipleWriters(stateSymbol)) {
        continue;
      }
      InferredMemory memory;
      std::string failureReason;
      if (!tryMatchDirectSequentialMemoryBlock(
            *seqBlock,
            *stateSymbol,
            memory,
            failureReason) ||
          !memory.stateSymbol) {
        if (!failureReason.empty()) {
          // This is the single per-symbol diagnostic for a rejected direct
          // memory candidate. Mark it before generic lowering so the
          // size-threshold warning does not duplicate it later.
          warnedUninferredMemorySymbols_.insert(stateSymbol);
          std::ostringstream reason;
          reason << "Memory '" << std::string(stateSymbol->name)
                 << "' was not inferred as naja_mem: " << failureReason
                 << "; using generic sequential lowering";
          reportWarning(
            "uninferred_memory_generic_sequential_lowering",
            reason.str(),
            getSourceRange(*stateSymbol));
        }
        continue;
      }

      const size_t memoryIndex = inferredMemories_.size();
      inferredMemories_.push_back(std::move(memory));
      inferredMemoryByStateSymbol_[stateSymbol] = memoryIndex;
    }
  }

  // The memory primitive shares its reset image with INIT. Use ordinary
  // registers when an explicit initializer must be preserved independently
  // of a whole-array reset, including sparse and four-state file images.
  std::unordered_set<const slang::ast::ValueSymbol*> initializedSymbols;
  for (const auto* block : initialBlocks) {
    collectInitialAssignmentRoots(getBlockBody(*block), initializedSymbols);
  }
  std::erase_if(inferredMemories_, [&](const InferredMemory& memory) {
    const auto* symbol = memory.stateSymbol;
    if (writesChangingValues(memory)) {
      warnedUninferredMemorySymbols_.insert(symbol);
      reportWarning("uninferred_memory_generic_sequential_lowering",
        "Memory '" + std::string(symbol->name) +
          "' was not inferred as naja_mem: a variable that a write of it uses changes in the "
          "same block; using generic sequential lowering",
        getSourceRange(*symbol));
      return true;
    }
    const bool hasInitializer = initializedSymbols.contains(symbol) ||
      (symbol->kind == SymbolKind::Variable &&
       symbol->as<slang::ast::VariableSymbol>().getInitializer());
    if (memory.signature.resetMode == NLDB0::MemoryResetMode::None || !hasInitializer) {
      return false;
    }
    warnedUninferredMemorySymbols_.insert(symbol);
    reportWarning("uninferred_memory_generic_sequential_lowering",
      "Memory '" + std::string(symbol->name) +
        "' has initialization and whole-array reset; using registers to preserve independent values",
      getSourceRange(*symbol));
    return true;
  });
  inferredMemoryByStateSymbol_.clear();
  for (size_t i = 0; i < inferredMemories_.size(); ++i) {
    inferredMemoryByStateSymbol_[inferredMemories_[i].stateSymbol] = i;
    if (inferredMemories_[i].combBlock) {
      inferredMemoryCombBlocks_[inferredMemories_[i].combBlock] = i;
    }
    if (inferredMemories_[i].seqBlock) {
      inferredMemorySequentialBlocks_[inferredMemories_[i].seqBlock].push_back(i);
    }
  }
  mergeInitialMemoryBlocks(initialBlocks);
}
}  // namespace naja::NL::svconstructor
