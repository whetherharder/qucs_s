/***************************************************************************
                           qucs-altawr-optsetup.cpp
                              ---------------------
    begin                : Sun Dec 14 2026
    copyright            : (C) 2026 by the Qucs-S AltAWR bridge authors
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "qucs-altawr-optsetup.hpp"

#include <QDir>
#include <QFile>
#include <QtGlobal>

#include "qucs-altawr-atomic.hpp"
#include <tools/e2e_core.hpp>
#include <tools/opt_checkpoint.hpp>

#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

std::runtime_error setupError(const std::string& message)
{
  return std::runtime_error("altawr optsetup: " + message);
}

// Shortest round-trip decimal text of a finite double (std::to_chars
// general form); the byte-stable number spelling of the format, identical
// to the opt_checkpoint idiom.
std::string formatNumber(double value)
{
  if(!std::isfinite(value)) {
    throw setupError(
        "cannot serialize a non-finite number into an optimization setup");
  }
  char buffer[128];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::general);
  if(result.ec != std::errc{}) {
    throw setupError("cannot serialize an optimization setup number");
  }
  return std::string(buffer, result.ptr);
}

double parseNumberToken(const std::string& token)
{
  double value = 0.0;
  const auto result = std::from_chars(token.data(),
                                      token.data() + token.size(), value,
                                      std::chars_format::general);
  if(result.ec != std::errc{} ||
     result.ptr != token.data() + token.size()) {
    throw setupError("malformed optimization setup number '" + token + "'");
  }
  return value;
}

std::string jsonEscape(const std::string& input)
{
  static constexpr char hex[] = "0123456789abcdef";
  std::string output = "\"";
  for(const unsigned char character : input) {
    switch(character) {
    case '"': output += "\\\""; break;
    case '\\': output += "\\\\"; break;
    case '\b': output += "\\b"; break;
    case '\f': output += "\\f"; break;
    case '\n': output += "\\n"; break;
    case '\r': output += "\\r"; break;
    case '\t': output += "\\t"; break;
    default:
      if(character < 0x20U) {
        output += "\\u00";
        output.push_back(hex[(character >> 4U) & 0x0fU]);
        output.push_back(hex[character & 0x0fU]);
      } else {
        output.push_back(static_cast<char>(character));
      }
    }
  }
  output.push_back('"');
  return output;
}

// ---- strict single-pass JSON parser (the RFC 8259 subset the writer
// emits, with duplicate-key and trailing-content rejection). Self-contained
// mirror of the opt_checkpoint parser: this module stays a fork-side,
// dependency-free unit. ----

struct SetupJson {
  enum class Kind { null, boolean, number, string, array, object };

  Kind kind = Kind::null;
  bool boolean = false;
  std::string number_token; // the verbatim number spelling
  std::string text;
  std::vector<SetupJson> items;
  std::vector<std::pair<std::string, SetupJson>> members;
  std::size_t offset = 0;

  const SetupJson* find(std::string_view key) const
  {
    for(const auto& member : members) {
      if(member.first == key) return &member.second;
    }
    return nullptr;
  }
};

[[noreturn]] void parseFail(std::size_t offset, const std::string& message)
{
  throw setupError("offset " + std::to_string(offset) + ": " + message);
}

const char* kindName(SetupJson::Kind kind)
{
  switch(kind) {
  case SetupJson::Kind::null: return "null";
  case SetupJson::Kind::boolean: return "boolean";
  case SetupJson::Kind::number: return "number";
  case SetupJson::Kind::string: return "string";
  case SetupJson::Kind::array: return "array";
  case SetupJson::Kind::object: return "object";
  }
  return "unknown";
}

class SetupParser {
 public:
  explicit SetupParser(std::string_view input) : input_(input) {}

  SetupJson parseDocument()
  {
    SetupJson value = parseValue();
    skipWhitespace();
    if(position_ != input_.size()) {
      parseFail(position_, "trailing content after the JSON document");
    }
    return value;
  }

 private:
  std::string_view input_;
  std::size_t position_ = 0;
  int depth_ = 0;

  void skipWhitespace()
  {
    while(position_ < input_.size()) {
      const char character = input_[position_];
      if(character == ' ' || character == '\t' || character == '\n' ||
         character == '\r') {
        ++position_;
      } else {
        break;
      }
    }
  }

  char peek()
  {
    if(position_ >= input_.size()) {
      parseFail(position_, "unexpected end of input");
    }
    return input_[position_];
  }

  void expect(char character)
  {
    if(position_ >= input_.size() || input_[position_] != character) {
      parseFail(position_, std::string("expected '") + character + "'");
    }
    ++position_;
  }

  bool literal(std::string_view word)
  {
    if(input_.substr(position_, word.size()) == word) {
      position_ += word.size();
      return true;
    }
    return false;
  }

  SetupJson parseValue()
  {
    // Setups nest at most ~3 levels; a hard bound turns adversarial deep
    // nesting into a parse error instead of stack exhaustion.
    static constexpr int kMaxDepth = 64;
    if(depth_ == kMaxDepth) {
      parseFail(position_, "JSON nesting deeper than 64");
    }
    ++depth_;
    struct DepthGuard {
      int& depth;
      ~DepthGuard() { --depth; }
    } guard{depth_};
    skipWhitespace();
    SetupJson value;
    value.offset = position_;
    switch(peek()) {
    case '{': return parseObject();
    case '[': return parseArray();
    case '"':
      value.kind = SetupJson::Kind::string;
      value.text = parseString();
      return value;
    case 't':
      if(literal("true")) return makeBoolean(value, true);
      parseFail(position_, "malformed literal");
    case 'f':
      if(literal("false")) return makeBoolean(value, false);
      parseFail(position_, "malformed literal");
    case 'n':
      if(literal("null")) {
        value.kind = SetupJson::Kind::null;
        return value;
      }
      parseFail(position_, "malformed literal");
    default:
      return parseNumber();
    }
  }

  SetupJson makeBoolean(SetupJson value, bool state)
  {
    value.kind = SetupJson::Kind::boolean;
    value.boolean = state;
    return value;
  }

  SetupJson parseObject()
  {
    SetupJson value;
    value.kind = SetupJson::Kind::object;
    expect('{');
    skipWhitespace();
    if(peek() == '}') {
      ++position_;
      return value;
    }
    while(true) {
      skipWhitespace();
      if(peek() != '"') {
        parseFail(position_, "expected an object key string");
      }
      const std::size_t keyOffset = position_;
      const std::string key = parseString();
      skipWhitespace();
      expect(':');
      SetupJson member = parseValue();
      if(value.find(key) != nullptr) {
        parseFail(keyOffset, "duplicate object key '" + key + "'");
      }
      value.members.emplace_back(std::move(key), std::move(member));
      skipWhitespace();
      const char separator = peek();
      if(separator == ',') {
        ++position_;
        continue;
      }
      if(separator == '}') {
        ++position_;
        return value;
      }
      parseFail(position_, "expected ',' or '}' in an object");
    }
  }

  SetupJson parseArray()
  {
    SetupJson value;
    value.kind = SetupJson::Kind::array;
    expect('[');
    skipWhitespace();
    if(peek() == ']') {
      ++position_;
      return value;
    }
    while(true) {
      value.items.push_back(parseValue());
      skipWhitespace();
      const char separator = peek();
      if(separator == ',') {
        ++position_;
        continue;
      }
      if(separator == ']') {
        ++position_;
        return value;
      }
      parseFail(position_, "expected ',' or ']' in an array");
    }
  }

  std::string parseString()
  {
    expect('"');
    std::string output;
    while(true) {
      if(position_ >= input_.size()) {
        parseFail(position_, "unterminated string");
      }
      const unsigned char character =
          static_cast<unsigned char>(input_[position_++]);
      if(character == '"') return output;
      if(character < 0x20U) {
        parseFail(position_ - 1, "control character inside a string");
      }
      if(character != '\\') {
        output.push_back(static_cast<char>(character));
        continue;
      }
      if(position_ >= input_.size()) {
        parseFail(position_, "unterminated escape");
      }
      const char escape = input_[position_++];
      switch(escape) {
      case '"': output.push_back('"'); break;
      case '\\': output.push_back('\\'); break;
      case '/': output.push_back('/'); break;
      case 'b': output.push_back('\b'); break;
      case 'f': output.push_back('\f'); break;
      case 'n': output.push_back('\n'); break;
      case 'r': output.push_back('\r'); break;
      case 't': output.push_back('\t'); break;
      case 'u': output += parseUnicodeEscape(); break;
      default:
        parseFail(position_ - 1,
                  std::string("invalid escape '\\") + escape + "'");
      }
    }
  }

  std::string parseUnicodeEscape()
  {
    const std::uint32_t first = parseHexQuad();
    std::uint32_t codePoint = first;
    if(first >= 0xD800U && first <= 0xDBFFU) {
      if(input_.substr(position_, 2) != std::string_view("\\u")) {
        parseFail(position_, "unpaired UTF-16 high surrogate");
      }
      const std::size_t lowOffset = position_;
      position_ += 2;
      const std::uint32_t second = parseHexQuad();
      if(second < 0xDC00U || second > 0xDFFFU) {
        parseFail(lowOffset, "unpaired UTF-16 high surrogate");
      }
      codePoint =
          0x10000U + ((first - 0xD800U) << 10U) + (second - 0xDC00U);
    } else if(first >= 0xDC00U && first <= 0xDFFFU) {
      parseFail(position_ - 6, "unpaired UTF-16 low surrogate");
    }
    std::string encoded;
    if(codePoint < 0x80U) {
      encoded.push_back(static_cast<char>(codePoint));
    } else if(codePoint < 0x800U) {
      encoded.push_back(static_cast<char>(0xC0U | (codePoint >> 6U)));
      encoded.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
    } else if(codePoint < 0x10000U) {
      encoded.push_back(static_cast<char>(0xE0U | (codePoint >> 12U)));
      encoded.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU)));
      encoded.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
    } else {
      encoded.push_back(static_cast<char>(0xF0U | (codePoint >> 18U)));
      encoded.push_back(static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3FU)));
      encoded.push_back(
          static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU)));
      encoded.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
    }
    return encoded;
  }

  std::uint32_t parseHexQuad()
  {
    std::uint32_t value = 0;
    for(int index = 0; index < 4; ++index) {
      if(position_ >= input_.size()) {
        parseFail(position_, "truncated \\u escape");
      }
      const char character = input_[position_++];
      value <<= 4U;
      if(character >= '0' && character <= '9') {
        value |= static_cast<std::uint32_t>(character - '0');
      } else if(character >= 'a' && character <= 'f') {
        value |= static_cast<std::uint32_t>(character - 'a' + 10);
      } else if(character >= 'A' && character <= 'F') {
        value |= static_cast<std::uint32_t>(character - 'A' + 10);
      } else {
        parseFail(position_ - 1, "malformed \\u escape");
      }
    }
    return value;
  }

  SetupJson parseNumber()
  {
    const std::size_t start = position_;
    if(peek() == '-') ++position_;
    bool digits = false;
    while(position_ < input_.size() && input_[position_] >= '0' &&
          input_[position_] <= '9') {
      ++position_;
      digits = true;
    }
    if(!digits) parseFail(start, "malformed number");
    if(peek() == '.') {
      ++position_;
      bool fraction = false;
      while(position_ < input_.size() && input_[position_] >= '0' &&
            input_[position_] <= '9') {
        ++position_;
        fraction = true;
      }
      if(!fraction) parseFail(start, "malformed number fraction");
    }
    if(peek() == 'e' || peek() == 'E') {
      ++position_;
      if(peek() == '+' || peek() == '-') ++position_;
      bool exponent = false;
      while(position_ < input_.size() && input_[position_] >= '0' &&
            input_[position_] <= '9') {
        ++position_;
        exponent = true;
      }
      if(!exponent) parseFail(start, "malformed number exponent");
    }
    SetupJson value;
    value.kind = SetupJson::Kind::number;
    value.number_token =
        std::string(input_.substr(start, position_ - start));
    return value;
  }
};

// ---- typed readers over the parsed document ----

// Both validators return a pointer (never a reference bound inside a call
// expression): gcc's -Wdangling-reference heuristic cannot see through the
// borrowed-result pattern, so the setup readers stay warning-clean.
const SetupJson* requireMember(const SetupJson& object, const char* key)
{
  const SetupJson* found = object.find(key);
  if(found == nullptr) {
    throw setupError(std::string("the setup object is missing the '") + key +
                     "' member");
  }
  return found;
}

const SetupJson* requireKind(const SetupJson& value, SetupJson::Kind kind,
                             const std::string& where)
{
  if(value.kind != kind) {
    throw setupError(where + " must be a " + std::string(kindName(kind)) +
                     ", got " + kindName(value.kind));
  }
  return &value;
}

double requireNumber(const SetupJson& object, const char* key,
                     const std::string& where)
{
  const SetupJson* const member = requireMember(object, key);
  const SetupJson* const value =
      requireKind(*member, SetupJson::Kind::number, where + " '" + key + "'");
  const double number = parseNumberToken(value->number_token);
  if(!std::isfinite(number)) {
    throw setupError(where + " '" + key + "' is not a finite number");
  }
  return number;
}

std::string requireString(const SetupJson& object, const char* key,
                          const std::string& where)
{
  const SetupJson* const member = requireMember(object, key);
  const SetupJson* const value =
      requireKind(*member, SetupJson::Kind::string, where + " '" + key + "'");
  return value->text;
}

std::uint64_t requireUnsigned(const SetupJson& object, const char* key,
                              const std::string& where)
{
  const SetupJson* const member = requireMember(object, key);
  const SetupJson* const value =
      requireKind(*member, SetupJson::Kind::number, where + " '" + key + "'");
  // Unsigned fields reject fractional and negative spellings outright.
  if(!value->number_token.empty() && value->number_token.front() == '-') {
    throw setupError(where + " '" + key + "' must be a non-negative integer");
  }
  if(value->number_token.find('.') != std::string::npos ||
     value->number_token.find('e') != std::string::npos ||
     value->number_token.find('E') != std::string::npos) {
    throw setupError(where + " '" + key + "' must be a plain integer");
  }
  const double number = parseNumberToken(value->number_token);
  if(number < 0.0 || number > 1.0e18) {
    throw setupError(where + " '" + key + "' is out of range");
  }
  return static_cast<std::uint64_t>(number);
}

bool requireBoolean(const SetupJson& object, const char* key,
                    const std::string& where)
{
  const SetupJson* const member = requireMember(object, key);
  const SetupJson* const value =
      requireKind(*member, SetupJson::Kind::boolean, where + " '" + key + "'");
  return value->boolean;
}

// The optional-member readers of the additive run-monitor configuration
// slice (format 1 extension): an absent member keeps the certified default
// (pre-slice setup files load unchanged); a present member carries the same
// strictness as its required twin.
std::uint64_t optionalUnsigned(const SetupJson& object, const char* key,
                               std::uint64_t fallback, const std::string& where)
{
  const SetupJson* const member = object.find(key);
  if(member == nullptr || member->kind == SetupJson::Kind::null) {
    return fallback;
  }
  return requireUnsigned(object, key, where);
}

bool optionalBoolean(const SetupJson& object, const char* key, bool fallback,
                     const std::string& where)
{
  const SetupJson* const member = object.find(key);
  if(member == nullptr || member->kind == SetupJson::Kind::null) {
    return fallback;
  }
  return requireBoolean(object, key, where);
}

std::string optionalString(const SetupJson& object, const char* key,
                           const std::string& fallback,
                           const std::string& where)
{
  const SetupJson* const member = object.find(key);
  if(member == nullptr || member->kind == SetupJson::Kind::null) {
    return fallback;
  }
  return requireString(object, key, where);
}

// The optional-member number reader of the additive mbh block: an absent
// member keeps the certified default; a present member carries the same
// strictness as requireNumber.
double optionalNumber(const SetupJson& object, const char* key,
                      double fallback, const std::string& where)
{
  const SetupJson* const member = object.find(key);
  if(member == nullptr || member->kind == SetupJson::Kind::null) {
    return fallback;
  }
  return requireNumber(object, key, where);
}

// The object member pointer when present (and not an explicit null),
// nullptr otherwise — the shape of the optional run-monitor objects.
const SetupJson* requireMemberIfPresent(const SetupJson& object,
                                        const char* key)
{
  const SetupJson* const member = object.find(key);
  if(member == nullptr || member->kind == SetupJson::Kind::null) {
    return nullptr;
  }
  return member;
}

// The canonical goal row of an AltAWR goal row: the certified AWR spelling
// of the row's measurement (+ ports), with the row/col/db members derived
// from the spelling (the spelling is the single source of truth — the
// canonical row_port/column_port/db values it parses to are exactly what
// the writer records, so writer output round-trips byte-stably), plus the
// W-G-2 per-goal members (window, exponent, slope, normalized difference).
struct CanonicalGoal {
  std::string measurement;
  std::string rule;
  double target = 0.0;
  double weight = 1.0;
  std::uint32_t row_port = 1;
  std::uint32_t column_port = 1;
  bool db = false;
  bool has_range = false;
  double range_start_hz = 0.0;
  double range_stop_hz = 0.0;
  int norm = 2;
  bool sloped = false;
  double target_stop = 0.0;
  bool normalized_difference = false;
};

CanonicalGoal canonicalGoal(const AltawrRunoptGoal& goal)
{
  altawr::tools::E2eGoalConfig coreGoal;
  coreGoal.kind = altawrRunoptGoalCoreKind(goal);
  coreGoal.db = false; // the row's dB checkbox already picked the kind
  coreGoal.row_port = goal.rowPort;
  coreGoal.column_port = goal.columnPort;
  switch(goal.rule) {
  case AltawrRunoptRule::Equal:
    coreGoal.rule = altawr::optimizer::GoalType::equal;
    break;
  case AltawrRunoptRule::LessThan:
    coreGoal.rule = altawr::optimizer::GoalType::less_than;
    break;
  case AltawrRunoptRule::GreaterThan:
    coreGoal.rule = altawr::optimizer::GoalType::greater_than;
    break;
  }
  coreGoal.target = goal.target;
  coreGoal.weight = goal.weight;

  CanonicalGoal entry;
  entry.measurement = altawr::tools::goalSpelling(coreGoal);
  std::uint32_t row = 0;
  std::uint32_t column = 0;
  const altawr::tools::E2eGoalKind kind =
      altawr::tools::goalKindFromSpelling(entry.measurement, &row, &column);
  entry.row_port = row;
  entry.column_port = column;
  entry.db = kind == altawr::tools::E2eGoalKind::s11_db ||
             kind == altawr::tools::E2eGoalKind::s11_db_vswr;
  switch(goal.rule) {
  case AltawrRunoptRule::Equal: entry.rule = "equal"; break;
  case AltawrRunoptRule::LessThan: entry.rule = "less_than"; break;
  case AltawrRunoptRule::GreaterThan: entry.rule = "greater_than"; break;
  }
  entry.target = goal.target;
  entry.weight = goal.weight;
  // The W-G-2 per-goal members: the explicit window travels verbatim (an
  // implicit whole-grid window stays implicit — the parse-side default),
  // the exponent is always recorded (fresh files carry it like the core's
  // checkpoint encoding), the ramp stop value only matters when sloped.
  entry.has_range = goal.hasFrequencyRange;
  entry.range_start_hz = goal.rangeStartHz;
  entry.range_stop_hz = goal.rangeStopHz;
  entry.norm = goal.norm;
  entry.sloped = goal.slopedTarget;
  entry.target_stop = goal.targetStop;
  entry.normalized_difference = goal.normalizedDifference;
  return entry;
}

AltawrRunoptGoal parseGoal(const SetupJson& object)
{
  const std::string where = "goal";
  const std::string measurement = requireString(object, "measurement", where);
  const std::string rule = requireString(object, "rule", where);
  const double target = requireNumber(object, "target", where);
  const double weight = requireNumber(object, "weight", where);
  const std::uint64_t storedRowPort =
      requireUnsigned(object, "row_port", where);
  const std::uint64_t storedColumnPort =
      requireUnsigned(object, "column_port", where);
  const bool storedDb = requireBoolean(object, "db", where);

  // The measurement spelling is authoritative: parse it through the same
  // certified rules the orchestration uses (ports and dB come from the
  // spelling, the unwrapped angle normalizes onto the angle family like a
  // continued checkpoint run does).
  AltawrRunoptGoal goal;
  std::uint32_t row = 0;
  std::uint32_t column = 0;
  altawr::tools::E2eGoalKind kind = altawr::tools::E2eGoalKind::s11_linear;
  try {
    kind = altawr::tools::goalKindFromSpelling(measurement, &row, &column);
  } catch(const std::exception& e) {
    throw setupError("goal measurement: " + std::string(e.what()));
  }
  altawrGoalFromCoreKind(kind, &goal);
  goal.rowPort = row;
  goal.columnPort = column;

  if(rule != "equal" && rule != "less_than" && rule != "greater_than") {
    throw setupError(
        "goal rule '" + rule + "' is not one of equal/less_than/greater_than");
  }
  if(rule == "less_than") {
    goal.rule = AltawrRunoptRule::LessThan;
  } else if(rule == "greater_than") {
    goal.rule = AltawrRunoptRule::GreaterThan;
  } else {
    goal.rule = AltawrRunoptRule::Equal;
  }
  goal.target = target;
  goal.weight = weight;

  // The recorded row/db members must agree with the spelling (the writer
  // always writes the canonical values); the VSWR families' column port is
  // dead (the spelling reads |S_row,row| and defines the parsed column as
  // 1), so a stored column value is tolerated there like the checkpoint
  // tolerates it.
  if(storedRowPort != row) {
    throw setupError(
        "goal 'row_port' " + std::to_string(storedRowPort) +
        " does not match the measurement spelling '" + measurement + "'");
  }
  const bool vswrFamily = kind == altawr::tools::E2eGoalKind::s11_vswr ||
                          kind == altawr::tools::E2eGoalKind::s11_db_vswr;
  if(!vswrFamily && storedColumnPort != column) {
    throw setupError(
        "goal 'column_port' " + std::to_string(storedColumnPort) +
        " does not match the measurement spelling '" + measurement + "'");
  }
  if(storedDb != goal.db) {
    throw setupError("goal 'db' does not match the measurement spelling '" +
                     measurement + "'");
  }

  // The additive W-G-2 per-goal members (goal-ranges wave): every member is
  // OPTIONAL — an absent member keeps the certified default (the whole run
  // grid window, the squared exponent, the flat unnormalized goal), so
  // pre-slice setup files load unchanged. A present member carries the same
  // named strictness as the run gate: the window bounds arrive as a pair,
  // finite, in start <= stop order (the core's objective-validation
  // wording); the exponent is a plain integer of either sign (L <= 0 = the
  // minimax aggregation); the ramp stop value is required when
  // 'sloped_target' is true and must be finite.
  if(const SetupJson* norm = object.find("norm");
      norm != nullptr && norm->kind != SetupJson::Kind::null) {
    if(norm->kind != SetupJson::Kind::number) {
      throw setupError("goal 'norm' must be a number");
    }
    if(norm->number_token.find('.') != std::string::npos ||
       norm->number_token.find('e') != std::string::npos ||
       norm->number_token.find('E') != std::string::npos) {
      throw setupError("goal 'norm' must be a plain integer");
    }
    const double number = parseNumberToken(norm->number_token);
    if(!std::isfinite(number) ||
       number < static_cast<double>(std::numeric_limits<int>::min()) ||
       number > static_cast<double>(std::numeric_limits<int>::max())) {
      throw setupError("goal 'norm' is out of the integer range");
    }
    goal.norm = static_cast<int>(number);
  }
  const SetupJson* rangeStart =
      object.find("range_start_hz") != nullptr &&
          object.find("range_start_hz")->kind != SetupJson::Kind::null
          ? object.find("range_start_hz")
          : nullptr;
  const SetupJson* rangeStop =
      object.find("range_stop_hz") != nullptr &&
          object.find("range_stop_hz")->kind != SetupJson::Kind::null
          ? object.find("range_stop_hz")
          : nullptr;
  if(rangeStart != nullptr || rangeStop != nullptr) {
    if(rangeStart == nullptr || rangeStop == nullptr) {
      throw setupError(
          "goal 'range_start_hz' and 'range_stop_hz' must arrive as a pair");
    }
    if(rangeStart->kind != SetupJson::Kind::number) {
      throw setupError("goal 'range_start_hz' must be a number");
    }
    if(rangeStop->kind != SetupJson::Kind::number) {
      throw setupError("goal 'range_stop_hz' must be a number");
    }
    goal.rangeStartHz = parseNumberToken(rangeStart->number_token);
    goal.rangeStopHz = parseNumberToken(rangeStop->number_token);
    if(!std::isfinite(goal.rangeStartHz) || !std::isfinite(goal.rangeStopHz)) {
      throw setupError(
          "goal frequency range start and stop must be finite numbers");
    }
    if(goal.rangeStopHz < goal.rangeStartHz) {
      throw setupError(
          "goal frequency range requires finite start <= stop");
    }
    goal.hasFrequencyRange = true;
  }
  bool sloped = false;
  if(const SetupJson* slopedMember = object.find("sloped_target");
      slopedMember != nullptr && slopedMember->kind != SetupJson::Kind::null) {
    if(slopedMember->kind != SetupJson::Kind::boolean) {
      throw setupError("goal 'sloped_target' must be a boolean");
    }
    sloped = slopedMember->boolean;
  }
  if(sloped) {
    const SetupJson* stop = object.find("target_stop");
    if(stop == nullptr || stop->kind == SetupJson::Kind::null) {
      throw setupError(
          "goal 'sloped_target' is true but the 'target_stop' member is "
          "missing");
    }
    if(stop->kind != SetupJson::Kind::number) {
      throw setupError("goal 'target_stop' must be a number");
    }
    goal.targetStop = parseNumberToken(stop->number_token);
    if(!std::isfinite(goal.targetStop)) {
      throw setupError("goal 'target_stop' is not a finite number");
    }
  }
  goal.slopedTarget = sloped;
  if(const SetupJson* normalized = object.find("normalized_difference");
      normalized != nullptr &&
      normalized->kind != SetupJson::Kind::null) {
    if(normalized->kind != SetupJson::Kind::boolean) {
      throw setupError("goal 'normalized_difference' must be a boolean");
    }
    goal.normalizedDifference = normalized->boolean;
  }
  return goal;
}

} // namespace

QString altawrOptSetupPath(const QString& schematicPath)
{
  return schematicPath + QStringLiteral(".altawr.optsetup.json");
}

bool altawrHasOptSetup(const QString& schematicPath)
{
  if(schematicPath.isEmpty()) {
    return false;
  }
  std::error_code error;
  return std::filesystem::is_regular_file(
      std::filesystem::path(altawrOptSetupPath(schematicPath).toStdString()),
      error);
}

bool altawrSerializeOptSetup(const AltawrRunSettings& state,
                             std::string* text, QString* error)
{
  // Clean gate before any bytes are produced: the same validation the run
  // itself applies (the setup always describes a runnable configuration).
  if(!qIsFinite(state.gridStartHz) || state.gridStartHz < 0.0 ||
     !qIsFinite(state.gridStopHz) || state.gridStopHz <= state.gridStartHz) {
    *error = QStringLiteral(
        "the optimization setup grid is degenerate; it must satisfy "
        "0 <= Start < Stop");
    return false;
  }
  if(state.gridPoints < 2) {
    *error = QStringLiteral(
        "the optimization setup grid is degenerate; at least two points "
        "are required");
    return false;
  }
  if(!altawrValidateRunoptGoals(state.goals, error)) {
    return false;
  }
  // The W-G-2 goal-window gate (the setup always describes a runnable
  // configuration): every goal window must select at least one point of
  // this grid.
  for(int index = 0; index < state.goals.size(); ++index) {
    if(!altawrGoalWindowSelectsGridPoints(state.goals.at(index), index,
                                          state.gridStartHz,
                                          state.gridStopHz, error)) {
      return false;
    }
  }
  // The remote-worker section (parallel-remote slice): the setup always
  // describes a runnable configuration, so an enabled section must carry
  // at least one well-formed endpoint (the same named rules the run
  // applies; a disabled section is inert and stays unvalidated).
  if(state.remoteEnabled) {
    if(state.remoteEndpoints.isEmpty()) {
      *error = QStringLiteral(
          "remote workers are enabled but no worker endpoint is configured; "
          "add at least one host:port endpoint or switch remote workers "
          "off");
      return false;
    }
    if(!altawrValidateRemoteEndpoints(state.remoteEndpoints, error)) {
      return false;
    }
  }

  // The algorithm identity (registry-driven, the W-J UI overhaul): the
  // state carries the canonical registry name; the file records it verbatim
  // (a certified name round-trips through the core's checkpoint parser by
  // construction — the guard below is the named defense in depth).
  std::string algorithmName;
  try {
    algorithmName = altawr::tools::checkpointAlgorithmName(
        altawr::tools::checkpointAlgorithmFromName(
            state.algorithm.toStdString()));
    if(algorithmName != state.algorithm.toStdString()) {
      throw std::runtime_error("the algorithm name is not canonical");
    }
  } catch(const std::exception& e) {
    *error = QStringLiteral("cannot serialize the algorithm: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }

  try {
    std::ostringstream out;
    out << "{\n";
    out << "  \"schema\": " << jsonEscape(kAltawrOptSetupSchema) << ",\n";
    out << "  \"format_version\": " << kAltawrOptSetupFormatVersion << ",\n";
    out << "  \"grid\": {\"start_hz\": " << formatNumber(state.gridStartHz)
        << ", \"stop_hz\": " << formatNumber(state.gridStopHz)
        << ", \"points\": " << state.gridPoints << "},\n";
    out << "  \"algorithm\": " << jsonEscape(algorithmName) << ",\n";
    // The additive run-monitor configuration slice (format 1 extension):
    // the budget, the parallel-execution configuration and the live
    // monitoring configuration. The members are OPTIONAL on parse (an
    // absent member keeps the certified default), so pre-slice setup files
    // and pre-slice builds both keep working; the format_version stays 1.
    out << "  \"budget\": {\"max_evals\": " << state.maxEvals;
    // The additive Continue budget carry (acceptance 7-D2): the TOTAL of
    // the run chain when set; 0/absent keeps the legacy meaning (the fresh
    // run's max_evals IS the total). Optional on parse, so pre-wave-3
    // setup files and builds keep working; the format_version stays 1.
    if(state.budgetTotalEvaluations > 0) {
      out << ", \"budget_total_evaluations\": "
          << state.budgetTotalEvaluations;
    }
    out << "},\n";
    out << "  \"parallel\": {\"workers\": " << state.workers
        << ", \"freq_threads\": " << state.freqThreads << "},\n";
    out << "  \"multistart\": {\"k\": " << state.multistartK
        << ", \"local_algorithm\": "
        << jsonEscape(state.multistartLocalAlgorithm.toStdString())
        << ", \"seed\": " << state.multistartSeed << "},\n";
    out << "  \"archipelago\": {\"islands\": " << state.archIslands
        << ", \"gens_per_barrier\": " << state.archGensPerBarrier
        << ", \"local_algorithm\": "
        << jsonEscape(state.archLocalAlgorithm.toStdString());
    if(state.archPopSizes.isEmpty()) {
      out << ", \"pop_sizes\": []";
    } else {
      out << ", \"pop_sizes\": [";
      for(int index = 0; index < state.archPopSizes.size(); ++index) {
        out << (index == 0 ? "" : ", ")
            << state.archPopSizes.at(index);
      }
      out << "]";
    }
    out << ", \"seed\": " << state.archSeed << "},\n";
    out << "  \"pagmo_seed\": " << state.pagmoSeed << ",\n";
    // The W-P population knob (registry-driven, format 1 extension):
    // OPTIONAL on parse (an absent member keeps the certified default 20,
    // so pre-wave setup files load unchanged).
    out << "  \"pagmo_population\": " << state.pagmoPopulation << ",\n";
    // The additive §5.1 MBH-restart block (registry-driven, format 1
    // extension): OPTIONAL on parse (an absent member keeps the certified
    // defaults, so pre-overhaul setup files load unchanged).
    out << "  \"mbh\": {\"inner_algorithm\": "
        << jsonEscape(state.mbhInnerAlgorithm.toStdString())
        << ", \"inner_generations\": " << state.mbhInnerGenerations
        << ", \"stop\": " << state.mbhStop
        << ", \"perturb\": " << formatNumber(state.mbhPerturb) << "},\n";
    // The additive parallel-remote slice (format 1 extension): the remote
    // worker section. OPTIONAL on parse (an absent member keeps the
    // disabled/local defaults, so pre-slice setup files load unchanged).
    out << "  \"remote_workers\": {\"enabled\": "
        << (state.remoteEnabled ? "true" : "false") << ", \"endpoints\": [";
    for(int index = 0; index < state.remoteEndpoints.size(); ++index) {
      out << (index == 0 ? "" : ", ")
          << jsonEscape(state.remoteEndpoints.at(index).toStdString());
    }
    out << "]},\n";
    out << "  \"monitoring\": {\"enabled\": "
        << (state.monitor.enabled ? "true" : "false")
        << ", \"every_evaluations\": " << state.monitor.everyEvaluations
        << ", \"update_seconds\": " << state.monitor.updateSeconds
        << ", \"plot_best_cost\": "
        << (state.monitor.plotBestCost ? "true" : "false")
        << ", \"plot_scatter\": "
        << (state.monitor.plotScatter ? "true" : "false")
        << ", \"plot_s_curves\": "
        << (state.monitor.plotSCurves ? "true" : "false") << "},\n";
    // The .SP binding (multi-.SP extension, the AWR binding model):
    // serialized only when non-default (an explicit selection exists), so
    // every default-selection setup file keeps its pre-extension bytes;
    // OPTIONAL on parse — an absent member binds the first analysis, and
    // pre-extension builds ignore the unknown member.
    if(!state.spAnalysis.isEmpty()) {
      out << "  \"sp_analysis\": " << jsonEscape(state.spAnalysis.toStdString())
          << ",\n";
    }
    out << "  \"goals\": [";
    for(int index = 0; index < state.goals.size(); ++index) {
      const CanonicalGoal goal = canonicalGoal(state.goals.at(index));
      out << (index == 0 ? "\n" : ",\n");
      out << "    {\"measurement\": " << jsonEscape(goal.measurement)
          << ", \"rule\": " << jsonEscape(goal.rule)
          << ", \"target\": " << formatNumber(goal.target)
          << ", \"weight\": " << formatNumber(goal.weight)
          << ", \"row_port\": " << goal.row_port
          << ", \"column_port\": " << goal.column_port
          << ", \"db\": " << (goal.db ? "true" : "false");
      // The additive W-G-2 per-goal members. The exponent is always
      // recorded (fresh files carry it, like the core's checkpoint
      // encoding); the explicit window and the ramp stop value travel only
      // when set — an absent member keeps the parse-side default, so
      // pre-slice files and default goals keep their exact member set.
      out << ", \"norm\": " << goal.norm;
      if(goal.has_range) {
        out << ", \"range_start_hz\": " << formatNumber(goal.range_start_hz)
            << ", \"range_stop_hz\": " << formatNumber(goal.range_stop_hz);
      }
      if(goal.sloped) {
        out << ", \"sloped_target\": true, \"target_stop\": "
            << formatNumber(goal.target_stop);
      }
      if(goal.normalized_difference) {
        out << ", \"normalized_difference\": true";
      }
      out << "}";
    }
    out << "\n  ]\n";
    out << "}\n";
    *text = out.str();
  } catch(const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  return true;
}

bool altawrParseOptSetup(const std::string& text, AltawrRunSettings* out,
                         QString* error)
{
  AltawrRunSettings settings;
  try {
    SetupParser parser(text);
    const SetupJson root = parser.parseDocument();

    const std::string schema = requireString(root, "schema", "setup");
    if(schema != kAltawrOptSetupSchema) {
      throw setupError("schema '" + schema + "' is not '" +
                       kAltawrOptSetupSchema + "'");
    }
    const std::uint64_t formatVersion =
        requireUnsigned(root, "format_version", "setup");
    if(formatVersion !=
       static_cast<std::uint64_t>(kAltawrOptSetupFormatVersion)) {
      throw setupError(
          "format_version " + std::to_string(formatVersion) +
          " is not supported (this build reads format " +
          std::to_string(kAltawrOptSetupFormatVersion) + ")");
    }

    const SetupJson* const grid = requireKind(
        *requireMember(root, "grid"), SetupJson::Kind::object, "setup 'grid'");
    settings.gridStartHz = requireNumber(*grid, "start_hz", "grid");
    settings.gridStopHz = requireNumber(*grid, "stop_hz", "grid");
    const std::uint64_t points = requireUnsigned(*grid, "points", "grid");
    if(!std::isfinite(settings.gridStartHz) || settings.gridStartHz < 0.0 ||
       !std::isfinite(settings.gridStopHz) ||
       settings.gridStopHz <= settings.gridStartHz) {
      throw setupError(
          "the setup grid is degenerate; it must satisfy 0 <= start < stop");
    }
    if(points < 2) {
      throw setupError(
          "the setup grid is degenerate; at least two points are required");
    }
    settings.gridPoints = points;

    const std::string algorithm = requireString(root, "algorithm", "setup");
    // The algorithm identity (registry-driven, the W-J UI overhaul): every
    // certified registry name the core knows parses (the parse goes through
    // the same checkpointAlgorithmFromName rules the checkpoint resume
    // uses); an unknown spelling stays the named parse-level rejection.
    // Availability against THIS build is not a parse concern — a setup file
    // naming an algorithm another build compiles still loads (the combo
    // falls back to the build default, mirroring the solver-backend
    // precedent, and the run gate names the unavailability).
    try {
      (void)altawr::tools::checkpointAlgorithmFromName(algorithm);
      settings.algorithm = QString::fromStdString(algorithm);
    } catch(const std::exception& e) {
      throw setupError(std::string(e.what()));
    }

    // The additive run-monitor configuration slice (format 1 extension):
    // every member below is OPTIONAL — a pre-slice setup file carries none
    // of them and keeps the certified defaults.
    if(const SetupJson* const budget =
           requireMemberIfPresent(root, "budget")) {
      settings.maxEvals = optionalUnsigned(*budget, "max_evals", 200, "budget");
      if(settings.maxEvals < 1) {
        throw setupError("budget 'max_evals' must be a positive integer");
      }
      // The additive Continue budget carry: absent keeps 0 (the legacy
      // meaning).
      settings.budgetTotalEvaluations =
          optionalUnsigned(*budget, "budget_total_evaluations", 0, "budget");
    }
    if(const SetupJson* const parallel =
           requireMemberIfPresent(root, "parallel")) {
      settings.workers = optionalUnsigned(*parallel, "workers", 1, "parallel");
      settings.freqThreads =
          optionalUnsigned(*parallel, "freq_threads", 1, "parallel");
      if(settings.workers < 1 || settings.freqThreads < 1) {
        throw setupError(
            "parallel 'workers' and 'freq_threads' must be positive integers");
      }
    }
    if(const SetupJson* const multistart =
           requireMemberIfPresent(root, "multistart")) {
      settings.multistartK =
          optionalUnsigned(*multistart, "k", 4, "multistart");
      const std::string localAlgorithm = optionalString(
          *multistart, "local_algorithm", "LN_SBPLX", "multistart");
      if(localAlgorithm != "LN_SBPLX" && localAlgorithm != "LN_NELDERMEAD" &&
         localAlgorithm != "LD_SLSQP") {
        throw setupError(
            "multistart 'local_algorithm' must be LN_SBPLX, LN_NELDERMEAD, "
            "or LD_SLSQP");
      }
      settings.multistartLocalAlgorithm =
          QString::fromStdString(localAlgorithm);
      settings.multistartSeed =
          optionalUnsigned(*multistart, "seed", 0, "multistart");
      if(settings.multistartK < 1) {
        throw setupError("multistart 'k' must be a positive integer");
      }
    }
    if(const SetupJson* const archipelago =
           requireMemberIfPresent(root, "archipelago")) {
      settings.archIslands =
          optionalUnsigned(*archipelago, "islands", 4, "archipelago");
      settings.archGensPerBarrier = optionalUnsigned(
          *archipelago, "gens_per_barrier", 5, "archipelago");
      const std::string localAlgorithm = optionalString(
          *archipelago, "local_algorithm", "de", "archipelago");
      if(localAlgorithm != "de" && localAlgorithm != "pso_gen") {
        throw setupError(
            "archipelago 'local_algorithm' must be de or pso_gen");
      }
      settings.archLocalAlgorithm = QString::fromStdString(localAlgorithm);
      if(const SetupJson* const popSizes = archipelago->find("pop_sizes");
          popSizes != nullptr && popSizes->kind != SetupJson::Kind::null) {
        if(popSizes->kind != SetupJson::Kind::array) {
          throw setupError("archipelago 'pop_sizes' must be an array");
        }
        for(std::size_t index = 0; index < popSizes->items.size(); ++index) {
          const SetupJson& entry = popSizes->items.at(index);
          if(entry.kind != SetupJson::Kind::number) {
            throw setupError("archipelago 'pop_sizes' must carry integers");
          }
          const double number = parseNumberToken(entry.number_token);
          if(number < 1.0 || number > 1.0e18 ||
              entry.number_token.find('.') != std::string::npos) {
            throw setupError(
                "archipelago 'pop_sizes' must carry positive integers");
          }
          settings.archPopSizes.append(static_cast<quint64>(number));
        }
        if(static_cast<std::uint64_t>(settings.archPopSizes.size()) !=
               settings.archIslands &&
           !settings.archPopSizes.isEmpty()) {
          throw setupError(
              "archipelago 'pop_sizes' must be empty or carry exactly one "
              "size per island");
        }
      }
      settings.archSeed =
          optionalUnsigned(*archipelago, "seed", 0, "archipelago");
      if(settings.archIslands < 2 || settings.archGensPerBarrier < 1) {
        throw setupError(
            "archipelago 'islands' must be at least two and "
            "'gens_per_barrier' at least one");
      }
    }
    settings.pagmoSeed = optionalUnsigned(root, "pagmo_seed", 0, "setup");
    if(settings.pagmoSeed > quint64(0xffffffffULL)) {
      throw setupError(
          "setup 'pagmo_seed' must fit the 32-bit pagmo seed range");
    }
    // The W-P population knob (OPTIONAL, absent = the certified default 20;
    // a positive integer, the per-kernel minimums stay the core adapter's
    // run-time authority).
    settings.pagmoPopulation =
        optionalUnsigned(root, "pagmo_population", 20, "setup");
    if(settings.pagmoPopulation < 1) {
      throw setupError("setup 'pagmo_population' must be a positive integer");
    }
    // The additive §5.1 MBH-restart block (registry-driven, format 1
    // extension): every member OPTIONAL, absent = the certified default.
    // The gates mirror the core's adapter fail-fasts.
    if(const SetupJson* const mbh = requireMemberIfPresent(root, "mbh")) {
      settings.mbhInnerAlgorithm = QString::fromStdString(optionalString(
          *mbh, "inner_algorithm", "de", "mbh"));
      if(settings.mbhInnerAlgorithm != QLatin1String("de") &&
         settings.mbhInnerAlgorithm != QLatin1String("pso_gen") &&
         settings.mbhInnerAlgorithm != QLatin1String("sga") &&
         settings.mbhInnerAlgorithm != QLatin1String("sade") &&
         settings.mbhInnerAlgorithm != QLatin1String("de1220")) {
        throw setupError(
            "mbh 'inner_algorithm' must be de, pso_gen, sga, sade, or "
            "de1220");
      }
      settings.mbhInnerGenerations = optionalUnsigned(
          *mbh, "inner_generations", 1, "mbh");
      if(settings.mbhInnerGenerations < 1) {
        throw setupError(
            "mbh 'inner_generations' must be at least one");
      }
      settings.mbhStop = optionalUnsigned(*mbh, "stop", 5, "mbh");
      if(settings.mbhStop < 1) {
        throw setupError("mbh 'stop' must be at least one");
      }
      settings.mbhPerturb = optionalNumber(*mbh, "perturb", 0.01, "mbh");
      if(!std::isfinite(settings.mbhPerturb) ||
         settings.mbhPerturb <= 0.0 || settings.mbhPerturb > 1.0) {
        throw setupError("mbh 'perturb' must be in (0, 1]");
      }
    }
    // The .SP binding (multi-.SP extension, optional member — absent keeps
    // the default first analysis): the exact .SP component name. Matched
    // against the schematic at preflight time, not here.
    settings.spAnalysis = QString::fromStdString(
        optionalString(root, "sp_analysis", "", "setup"));
    // The additive parallel-remote slice (format 1 extension): absent keeps
    // the disabled/local defaults. The endpoint format is validated only
    // when the section is enabled (a disabled section is never consumed).
    if(const SetupJson* const remote =
           requireMemberIfPresent(root, "remote_workers")) {
      settings.remoteEnabled =
          optionalBoolean(*remote, "enabled", false, "remote_workers");
      if(const SetupJson* const endpoints = remote->find("endpoints");
          endpoints != nullptr && endpoints->kind != SetupJson::Kind::null) {
        if(endpoints->kind != SetupJson::Kind::array) {
          throw setupError("remote_workers 'endpoints' must be an array");
        }
        for(std::size_t index = 0; index < endpoints->items.size(); ++index) {
          const SetupJson& entry = endpoints->items.at(index);
          if(entry.kind != SetupJson::Kind::string) {
            throw setupError(
                "remote_workers 'endpoints' must carry host:port strings");
          }
          settings.remoteEndpoints.append(
              QString::fromStdString(entry.text));
        }
      }
      if(settings.remoteEnabled) {
        if(settings.remoteEndpoints.isEmpty()) {
          throw setupError(
              "remote_workers is enabled but carries no endpoint");
        }
        QString endpointError;
        if(!altawrValidateRemoteEndpoints(settings.remoteEndpoints,
                                          &endpointError)) {
          throw setupError(endpointError.toStdString());
        }
      }
    }
    if(const SetupJson* const monitoring =
           requireMemberIfPresent(root, "monitoring")) {
      settings.monitor.enabled =
          optionalBoolean(*monitoring, "enabled", false, "monitoring");
      const std::uint64_t every = optionalUnsigned(
          *monitoring, "every_evaluations", 10, "monitoring");
      if(every < 1 || every > static_cast<std::uint64_t>(
                                 std::numeric_limits<int>::max())) {
        throw setupError(
            "monitoring 'every_evaluations' must be a positive integer");
      }
      settings.monitor.everyEvaluations = static_cast<int>(every);
      const double updateSeconds =
          optionalNumber(*monitoring, "update_seconds", 1.0, "monitoring");
      if(updateSeconds > 0.0) {
        settings.monitor.updateSeconds = updateSeconds;
      }
      settings.monitor.plotBestCost = optionalBoolean(
          *monitoring, "plot_best_cost", true, "monitoring");
      settings.monitor.plotScatter =
          optionalBoolean(*monitoring, "plot_scatter", true, "monitoring");
      settings.monitor.plotSCurves = optionalBoolean(
          *monitoring, "plot_s_curves", false, "monitoring");
    }

    const SetupJson* const goals = requireKind(
        *requireMember(root, "goals"), SetupJson::Kind::array,
        "setup 'goals'");
    if(goals->items.empty()) {
      throw setupError("the setup carries no goals");
    }
    settings.goals.reserve(static_cast<int>(goals->items.size()));
    for(std::size_t index = 0; index < goals->items.size(); ++index) {
      const SetupJson& entry = goals->items.at(index);
      try {
        settings.goals.append(parseGoal(
            *requireKind(entry, SetupJson::Kind::object, "goal entry")));
      } catch(const std::exception& e) {
        throw setupError(
            "goal " + std::to_string(index + 1) + ": " + e.what());
      }
    }
    // The W-G-2 goal-window gate (the setup always describes a runnable
    // configuration): every goal window must select at least one run-grid
    // point of THIS file's grid, with the core's named message.
    for(int index = 0; index < settings.goals.size(); ++index) {
      QString windowError;
      if(!altawrGoalWindowSelectsGridPoints(settings.goals.at(index), index,
                                            settings.gridStartHz,
                                            settings.gridStopHz,
                                            &windowError)) {
        throw setupError(windowError.toStdString());
      }
    }
  } catch(const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  // The shared per-row validation (ports, finiteness, positive weights):
  // fail-fast per row, the error names the one-based row.
  if(!altawrValidateRunoptGoals(settings.goals, error)) {
    return false;
  }
  *out = settings;
  return true;
}

bool altawrLoadOptSetup(const QString& schematicPath, AltawrRunSettings* out,
                        QString* error)
{
  const QString path = altawrOptSetupPath(schematicPath);
  QFile file(path);
  if(!file.exists()) {
    *error = QStringLiteral(
                 "no AltAWR optimization setup file at %1")
                 .arg(QDir::toNativeSeparators(path));
    return false;
  }
  if(!file.open(QIODevice::ReadOnly)) {
    *error = QStringLiteral("cannot open %1: %2")
                 .arg(QDir::toNativeSeparators(path), file.errorString());
    return false;
  }
  const QByteArray bytes = file.readAll();
  if(file.error() != QFileDevice::NoError) {
    *error = QStringLiteral("cannot read %1: %2")
                 .arg(QDir::toNativeSeparators(path), file.errorString());
    return false;
  }
  AltawrRunSettings loaded;
  QString parseError;
  if(!altawrParseOptSetup(std::string(bytes.constData(),
                                      static_cast<std::size_t>(bytes.size())),
                          &loaded, &parseError)) {
    *error = QStringLiteral("%1: %2")
                 .arg(QDir::toNativeSeparators(path), parseError);
    return false;
  }
  *out = loaded;
  return true;
}

bool altawrStoreOptSetup(const QString& schematicPath,
                         const AltawrRunSettings& state, QString* error)
{
  std::string text;
  if(!altawrSerializeOptSetup(state, &text, error)) {
    return false;
  }
  const QString path = altawrOptSetupPath(schematicPath);
  const std::filesystem::path target(
      path.toStdString());
  const std::filesystem::path parent =
      target.has_parent_path() ? target.parent_path()
                               : std::filesystem::path(".");
  std::error_code ioError;
  if(!std::filesystem::is_directory(parent, ioError) || ioError) {
    *error = QStringLiteral(
                 "the optimization setup directory does not exist: %1")
                 .arg(QString::fromStdString(parent.string()));
    return false;
  }
  // Atomic publish (the opt_checkpoint idiom): write a temporary in the
  // target directory, then rename over the final path. A crash leaves
  // either the old setup or a complete new one, never a truncated file at
  // the final path. A stale temporary from a crashed writer is replaced.
  const std::filesystem::path temporary =
      parent / (target.filename().string() + ".tmp");
  if(std::filesystem::exists(temporary, ioError)) {
    std::filesystem::remove(temporary, ioError);
  }
  {
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    if(!stream) {
      *error = QStringLiteral("cannot create %1")
                   .arg(QString::fromStdString(temporary.string()));
      return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.flush();
    if(!stream) {
      *error = QStringLiteral("cannot write %1")
                   .arg(QString::fromStdString(temporary.string()));
      std::filesystem::remove(temporary, ioError);
      return false;
    }
  }
  // The replacing rename waits out the short sharing violation of a scanner
  // that is still reading the previous file (see qucs-altawr-atomic.hpp).
  if(!altawrRenameReplacing(temporary, target, ioError)) {
    std::filesystem::remove(temporary, ioError);
    *error = QStringLiteral("cannot publish the optimization setup at %1: %2")
                 .arg(QDir::toNativeSeparators(path),
                      QString::fromStdString(ioError.message()));
    return false;
  }
  return true;
}
