#pragma once

#include "Logger.h"

#include "rapidjson/document.h"
#include "rapidjson/filereadstream.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace JsonConfig
{
// ---------------------------------------------------------------------------
// Serialisation
// ---------------------------------------------------------------------------

// The node back as JSON text, on one line. Used to record inside an output file
// the configuration that produced it: the merged block, so what the task actually
// received rather than what the file on disk says today. Compact rather than
// pretty because it is stored, not read directly - pipe it through a formatter
// when you need to look at it.
inline std::string Serialize(const rapidjson::Value& node)
{
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  node.Accept(writer);
  return buffer.GetString();
}

// The file as it is on disk, bytes and formatting included. Used to snapshot a
// referenced configuration - the fit or the extrapolation one - inside an output
// file: the path alone would say which file it was, not what was in it, and those
// are exactly the files that get edited while tuning.
//
// Never throws: this feeds documentation, and a missing file is not a reason to
// stop a run that is otherwise fine.
inline std::string ReadFileText(const std::string& path)
{
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    Logger::Warn("JsonConfig::ReadFileText: cannot read '{}', it will not be recorded.", path);
    return "";
  }
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Parses a configuration file into 'doc', whose root must be an object. Every manager and the workflow load
// their files through it, so a syntax error is reported in one form: where it is, by byte offset.
inline void LoadDocument(const std::string& path, rapidjson::Document& doc, std::string_view errCtx)
{
  std::unique_ptr<FILE, int (*)(FILE*)> fp(std::fopen(path.c_str(), "rb"), &std::fclose);
  if (!fp)
    throw std::runtime_error(std::format("[FATAL] {}: cannot open configuration file at: {}", errCtx, path));

  // 64KB read buffer for fast chunked I/O
  char readBuffer[65536];
  rapidjson::FileReadStream is(fp.get(), readBuffer, sizeof(readBuffer));
  doc.ParseStream(is);

  if (doc.HasParseError())
    throw std::runtime_error(std::format("[FATAL] {}: JSON syntax error in file '{}' at byte offset {}",
                                         errCtx, path, doc.GetErrorOffset()));
  if (!doc.IsObject())
    throw std::runtime_error(std::format("[FATAL] {}: invalid structure in {}. The root must be a JSON object.", errCtx, path));

  // rapidjson keeps a key written twice in one object, and every lookup then finds the first copy and ignores the
  // other: a block pasted and edited without renaming it, or a group of active_tasks repeated, would run something
  // else than the file shows. No configuration had one on 19 November 2026.
  std::vector<std::pair<const rapidjson::Value*, std::string>> pending{{&doc, "the root"}};
  while (!pending.empty()) {
    const auto [node, where] = pending.back();
    pending.pop_back();
    if (node->IsArray()) {
      for (const auto& item : node->GetArray())
        pending.emplace_back(&item, where);
      continue;
    }
    if (!node->IsObject())
      continue;
    std::set<std::string_view> keys;
    for (const auto& member : node->GetObject()) {
      const std::string_view key(member.name.GetString(), member.name.GetStringLength());
      if (!keys.insert(key).second)
        throw std::runtime_error(std::format("[FATAL] {}: the key '{}' is written twice in {} of '{}': only the first "
                                             "would be read.", errCtx, key, where, path));
      pending.emplace_back(&member.value, std::format("'{}'", key));
    }
  }
}

// Numbers appear in the configurations both as numbers and as strings - 6.4 and
// "6.4" - so a value copied from one key to another must not change meaning. This
// accepts either, and names what it could not read: rapidjson's GetDouble() on a
// string does not throw, it asserts, and the process dies without a message.
//
// std::exception and not std::invalid_argument: stod also throws out_of_range, and
// "1e400" would otherwise escape as an unhandled exception rather than a diagnostic.
inline double ToNumber(const rapidjson::Value& value, std::string_view what, std::string_view errCtx)
{
  if (value.IsNumber())
    return value.GetDouble();

  if (value.IsString()) {
    // The whole string, not a prefix of it: stod reads "1.05abc" as 1.05 and stops there, and a malformed value would
    // pass for a number. Found on 12 November 2026 for the Hyperloop records (TrainConfig.h), whose numbers are all
    // strings; no configuration had a number followed by anything else.
    const std::string text = value.GetString();
    try {
      std::size_t parsed = 0;
      const double number = std::stod(text, &parsed);
      if (parsed == text.size())
        return number;
    } catch (const std::exception&) {
    }
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is the string \"{}\", which is not a number.", errCtx, what, text));
  }

  throw std::runtime_error(std::format("[FATAL] {}: '{}' is neither a number nor a string.", errCtx, what));
}

// The array that a value already in hand must be. Separate from RequireArray for
// the case of a loop over an object's members: there each value is already held,
// and looking it up again by name would search for something that was not lost.
inline rapidjson::Value::ConstArray ToArray(const rapidjson::Value& value, std::string_view what, std::string_view errCtx)
{
  if (!value.IsArray())
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is not an array.", errCtx, what));
  return value.GetArray();
}

// The same for a string, which GetString() on anything else asserts on. The key-based readers below go
// through it, so the test and its message exist once.
inline std::string ToString(const rapidjson::Value& value, std::string_view what, std::string_view errCtx)
{
  if (!value.IsString())
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is not a string.", errCtx, what));
  return value.GetString();
}

// Takes the array and not the node: whether the key exists and whether it is an
// array is what RequireArray and TryArray answer, and answering it twice would
// mean two error messages for one mistake.
inline std::vector<double> ReadNumberArray(rapidjson::Value::ConstArray array, std::string_view what, std::string_view errCtx)
{
  std::vector<double> values;
  values.reserve(array.Size());
  for (const auto& v : array)
    values.push_back(ToNumber(v, what, errCtx));
  return values;
}

// ---------------------------------------------------------------------------
// Member lookup
// ---------------------------------------------------------------------------
// The two entry points below differ in what "absent" means, and everything
// else in this header is built on top of them.
//
//   RequireMember  - absent is a fatal error, so it can return a reference.
//   OptionalMember - absent is legitimate, so it must return a pointer, with
//                    nullptr standing for "not there, use your default".
//
// Neither takes a decision about the TYPE of the value: that belongs to the
// typed wrappers, which is where the error message can say what was expected.

inline const rapidjson::Value& RequireMember(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  auto it = node.FindMember(key);
  if (it == node.MemberEnd())
    throw std::runtime_error(std::format("[FATAL] {}: '{}' missing in JSON!", errCtx, key));
  return it->value;
}

// No context argument: an absent key is not an error, so there is nothing to report.
inline const rapidjson::Value* OptionalMember(const rapidjson::Value& node, const char* key)
{
  auto it = node.FindMember(key);
  return it != node.MemberEnd() ? &it->value : nullptr;
}

// ---------------------------------------------------------------------------
// Required keys
// ---------------------------------------------------------------------------

inline std::string RequireString(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  return ToString(RequireMember(node, key, errCtx), key, errCtx);
}

inline bool RequireBool(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const auto& val = RequireMember(node, key, errCtx);
  if (!val.IsBool())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' exists but is NOT a boolean!", errCtx, key));
  return val.GetBool();
}

inline int RequireInt(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const auto& val = RequireMember(node, key, errCtx);
  if (!val.IsInt())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' exists but is NOT an integer!", errCtx, key));
  return val.GetInt();
}

// The counterpart of OptionalDouble for a key that has to be there, with the same rule for
// what counts as a number: IsNumber, not IsDouble (rapidjson stores "2" as an int), and
// not a string - the JSON number accepted by the Optional form and nothing looser, so that
// a key does not change meaning when it moves from one form to the other. ToNumber, which
// also reads "6.4", is for a value already in hand.
inline double RequireDouble(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const auto& val = RequireMember(node, key, errCtx);
  if (!val.IsNumber())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' exists but is NOT a number!", errCtx, key));
  return val.GetDouble();
}

inline auto RequireArray(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  return ToArray(RequireMember(node, key, errCtx), key, errCtx);
}

// The node and not a ConstObject, as TryObject returns, and for the same reason: the
// accessors in this header take a Value. An empty object is a value like any other:
// "absent" and "empty" are different statements, and only absent is an error here.
inline const rapidjson::Value& RequireObject(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const auto& val = RequireMember(node, key, errCtx);
  if (!val.IsObject())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' exists but is NOT an object!", errCtx, key));
  return val;
}

// ---------------------------------------------------------------------------
// Optional keys
// ---------------------------------------------------------------------------
// An absent key means "use the default" and is not an error. A key that IS
// present but carries the wrong type is: the old "HasMember(k) && k.IsBool()"
// idiom skipped it silently, so a JSON asking for one thing quietly got
// another. These throw instead.

inline std::string OptionalString(const rapidjson::Value& node, const char* key, std::string fallback, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  return val ? ToString(*val, key, errCtx) : fallback;
}

inline bool OptionalBool(const rapidjson::Value& node, const char* key, bool fallback, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return fallback;
  if (!val->IsBool())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' is present but is NOT a boolean, so it would be silently ignored.", errCtx, key));
  return val->GetBool();
}

inline std::optional<int> TryInt(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return std::nullopt;
  if (!val->IsInt())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' is present but is NOT an integer, so it would be silently ignored.", errCtx, key));
  return val->GetInt();
}

inline int OptionalInt(const rapidjson::Value& node, const char* key, int fallback, std::string_view errCtx)
{
  return TryInt(node, key, errCtx).value_or(fallback);
}

inline double OptionalDouble(const rapidjson::Value& node, const char* key, double fallback, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return fallback;
  // IsNumber, not IsDouble: rapidjson stores "2" as an int, and refusing it
  // would make the JSON depend on whether a decimal point was typed.
  if (!val->IsNumber())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' is present but is NOT a number, so it would be silently ignored.", errCtx, key));
  return val->GetDouble();
}

// ---------------------------------------------------------------------------
// Optional enumerations
// ---------------------------------------------------------------------------
// Maps one of a fixed, small set of names onto an enum. The list of accepted
// spellings is the SAME object that builds the error message, so a new entry
// cannot leave a stale "Available: ..." text behind. Aliases are just two entries
// pointing at the same enumerator.
//
// Split from the reading below so that a caller who needs the name as well - to
// record it, to log it - gets it from the read and does not have to ask twice.

// 'options' is any range of (name, value) pairs: an initializer list, a table.
template <typename Options>
inline auto ResolveEnum(std::string_view requested, const Options& options, std::string_view key, std::string_view errCtx)
{
  for (const auto& [name, value] : options)
    if (name == requested)
      return value;

  throw std::runtime_error(std::format("[FATAL] {}: key '{}' has unknown value '{}'. Available: {}",
                                       errCtx, key, requested, Logger::Join(options | std::views::keys)));
}

// The usual case: read the name, then resolve it. The default is looked up in the
// table like any other value, so a typo in the default given at the call site
// fails here rather than silently resolving to it.
template <typename E>
inline E OptionalEnum(const rapidjson::Value& node, const char* key, std::string_view defaultName,
                      std::initializer_list<std::pair<std::string_view, E>> options, std::string_view errCtx)
{
  return ResolveEnum(OptionalString(node, key, std::string(defaultName), errCtx), options, key, errCtx);
}

// The same with no default: for a choice that changes the numbers (CLAUDE.md, Configuration).
template <typename E>
inline E RequireEnum(const rapidjson::Value& node, const char* key,
                     std::initializer_list<std::pair<std::string_view, E>> options, std::string_view errCtx)
{
  return ResolveEnum(RequireString(node, key, errCtx), options, key, errCtx);
}

// A choice read from a table of its spellings, which the caller keeps to name the choice back (EnumName)
template <typename E, std::size_t N>
inline E RequireEnum(const rapidjson::Value& node, const char* key, const std::array<std::pair<std::string_view, E>, N>& options,
                     std::string_view errCtx)
{
  return ResolveEnum(RequireString(node, key, errCtx), options, key, errCtx);
}
template <typename E, std::size_t N>
inline std::string_view EnumName(const std::array<std::pair<std::string_view, E>, N>& options, E value)
{
  const auto option = std::ranges::find(options, value, &std::pair<std::string_view, E>::second);
  if (option == options.end())
    throw std::runtime_error("[FATAL] JsonConfig::EnumName: a value that is not in its table.");
  return option->first;
}

// ---------------------------------------------------------------------------
// Present-or-not, with the type still checked
// ---------------------------------------------------------------------------
// The third case, between Require and Optional:
//
//   Require*  absent is fatal, returns the value
//   Optional*  absent means the fallback you pass, returns the value
//   Try*       absent means an empty optional, and you decide
//
// Try is what a caller needs when its default is not a constant but follows from
// something else - AssocParticleConfig deriving dirName from the species name.
//
// Arrays and objects have no Optional form and cannot have one: ConstArray and
// ConstObject are views into the document, not values, so there is no fallback to
// hand over. They are Try by construction.
//
// Unlike OptionalMember these still refuse a value of the wrong type: absent and
// misspelled must not look the same.

// Empty when the key is absent; throws when it is there but is not an array.
// The alias is needed because a deduced return type has to agree across every
// return statement, and a bare std::nullopt would not match the array branch.
inline auto TryArray(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  using Result = std::optional<rapidjson::Value::ConstArray>;

  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return Result{};
  return Result{ToArray(*val, key, errCtx)};
}

// The same for an object, and for the same reason: a "params" or "observable"
// block that is present but written as an array or a string would otherwise be
// skipped by the HasMember + IsObject idiom without a word.
//
// Returns the node and not a ConstObject, unlike TryArray. Not because rapidjson
// gets in the way - GenericObject has operator[], HasMember and FindMember, and is
// as capable as GenericValue - but because the accessors in this header take a
// Value. Handing back the view would leave the caller unable to pass it to
// OptionalString and forced to look the key up again.
//
// Arrays escape this only because their one consumer here, ReadNumberArray, is
// ours and takes the view. The rule is pragmatic, not principled: each Try returns
// whatever its callers in this codebase can actually use.
inline const rapidjson::Value* TryObject(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return nullptr;
  if (!val->IsObject())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' is present but is NOT an object, so it would be silently ignored.", errCtx, key));
  return val;
}

// A range written as [lo, hi]. Present but not a pair of numbers is an error and
// not something to skip: "fit_range": 6.4 means someone meant something, and the
// old "HasMember && IsArray && Size()==2" idiom would have ignored it in silence.
// The caller names the type it fills ({low, high}, AnalysisStructures::Range), so that this header, which reads
// configurations, does not depend on the analysis types and on ROOT through them.
// ToRange is the value in hand (an entry of an array of ranges), TryRange and RequireRange the key.
template <typename RangeType>
RangeType ToRange(const rapidjson::Value& value, std::string_view what, std::string_view errCtx)
{
  const std::vector<double> values = ReadNumberArray(ToArray(value, what, errCtx), what, errCtx);
  if (values.size() != 2)
    throw std::runtime_error(std::format("[FATAL] {}: '{}' must have exactly two entries, [low, high], but has {}.",
                                         errCtx, what, values.size()));

  // A reversed or empty range would integrate nothing, which reads as a range with nothing in it.
  if (!(values[0] < values[1]))
    throw std::runtime_error(std::format("[FATAL] {}: '{}' must be [low, high] with low < high, but is [{}, {}].",
                                         errCtx, what, values[0], values[1]));
  return RangeType{values[0], values[1]};
}

template <typename RangeType>
std::optional<RangeType> TryRange(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const rapidjson::Value* value = OptionalMember(node, key);
  if (!value)
    return std::nullopt;
  return ToRange<RangeType>(*value, key, errCtx);
}

template <typename RangeType>
RangeType RequireRange(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  return ToRange<RangeType>(RequireMember(node, key, errCtx), key, errCtx);
}

inline std::optional<double> TryDouble(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return std::nullopt;
  if (!val->IsNumber())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' is present but is NOT a number, so it would be silently ignored.", errCtx, key));
  return val->GetDouble();
}

inline std::optional<std::string> TryString(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const rapidjson::Value* val = OptionalMember(node, key);
  if (!val)
    return std::nullopt;
  return ToString(*val, key, errCtx);
}

// Bin edges, as numbers or strings (ReadNumberArray): at least two, or there is no bin.
inline std::optional<std::vector<double>> TryEdges(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  const auto array = TryArray(node, key, errCtx);
  if (!array)
    return std::nullopt;
  std::vector<double> edges = ReadNumberArray(*array, key, errCtx);
  if (edges.size() < 2)
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is a set of bin edges and needs at least 2, it has {}.", errCtx, key, edges.size()));
  return edges;
}

// ---------------------------------------------------------------------------
// "Off" as a value
// ---------------------------------------------------------------------------
// `inherits` lets a child replace a key of its parent but never remove it, so a feature
// that a child must be able to switch off cannot be switched off by leaving the key out:
// the parent's value would come through. The key is therefore required, and null is
// the spelling of "none". Returns nullptr for null, the node for an object, and throws
// for anything else - including absent, since a block that says nothing about it leaves
// no trace in the provenance of which state was in force. ToObjectOrNull is the same test on
// a value already in hand, for a key whose absence has a meaning of its own (a bin override
// that keeps what it overrides): found with OptionalMember, read with this.
inline const rapidjson::Value* ToObjectOrNull(const rapidjson::Value& val, std::string_view what, std::string_view errCtx)
{
  if (val.IsNull())
    return nullptr;
  if (!val.IsObject())
    throw std::runtime_error(std::format("[FATAL] {}: key '{}' must be an object, or null for none.", errCtx, what));
  return &val;
}

inline const rapidjson::Value* RequireObjectOrNull(const rapidjson::Value& node, const char* key, std::string_view errCtx)
{
  return ToObjectOrNull(RequireMember(node, key, errCtx), key, errCtx);
}

// ---------------------------------------------------------------------------
// Unknown keys in a closed block
// ---------------------------------------------------------------------------
// Unknown keys are not rejected in general (DESIGN_NOTES.md section 5). Where a block's whole
// set of keys is known and some are optional, a misspelled optional key would read as "not
// written": this refuses it.

// The list that is matched against is the one the message prints, so they cannot drift.
inline void RequireKnownKeys(const rapidjson::Value& node, std::initializer_list<std::string_view> known, std::string_view errCtx)
{
  for (const auto& member : node.GetObject()) {
    const std::string_view name(member.name.GetString(), member.name.GetStringLength());
    bool found = false;
    for (std::string_view k : known)
      found = found || (k == name);
    if (found)
      continue;

    throw std::runtime_error(std::format("[FATAL] {}: unknown key '{}', it would be silently ignored. Known: {}",
                                         errCtx, name, Logger::Join(known)));
  }
}

// The same, for a set of keys built at run time, the cells of a binning: the message gives the count and
// one example, since the set can be hundreds of keys long.
inline void RequireKnownKeys(const rapidjson::Value& node, const std::set<std::string>& known, std::string_view errCtx)
{
  for (const auto& member : node.GetObject()) {
    const std::string name(member.name.GetString(), member.name.GetStringLength());
    if (!known.contains(name))
      throw std::runtime_error(std::format("[FATAL] {}: unknown key '{}', it would be silently ignored. Known: {} keys, e.g. '{}'.",
                                           errCtx, name, known.size(), known.empty() ? std::string{} : *known.begin()));
  }
}

// ---------------------------------------------------------------------------
// Values as DPL writes the options of a task, which is how they come in the train records of TrainConfig.h: a boolean
// as "0" or "1", a std::array as key._M_elems[i], a std::vector as {"values": [...]}. In a namespace of their own
// because they accept what the readers above refuse: a key of the framework's configuration, where a boolean is true or
// false, must never be read with them.
// ---------------------------------------------------------------------------
namespace Dpl
{
// "0" or "1"; a JSON boolean is the same fact. Anything else ("1.0", 2, "yes") stops the run: a form never seen is
// either an O2Physics change or a broken record, and taken as a boolean it would be a guess.
inline bool ToBool(const rapidjson::Value& value, std::string_view what, std::string_view errCtx)
{
  if (value.IsBool())
    return value.GetBool();
  if (value.IsString()) {
    const std::string_view text(value.GetString(), value.GetStringLength());
    if (text == "0")
      return false;
    if (text == "1")
      return true;
  }
  throw std::runtime_error(std::format("[FATAL] {}: '{}' is not a boolean as DPL writes it (\"0\" or \"1\").", errCtx, what));
}

inline bool RequireBool(const rapidjson::Value& node, std::string_view key, std::string_view errCtx)
{
  const std::string name(key);
  return ToBool(RequireMember(node, name.c_str(), errCtx), key, errCtx);
}

namespace Detail
{
// A std::array<bool, N>, key._M_elems[0] ... [N-1], where element i stands for names[i], an order known only from the
// O2Physics source. Exactly N elements, contiguous: one missing or one more means the array is not the one the names
// describe.
inline std::set<std::string> SelectedFromElements(const rapidjson::Value& node, std::string_view key,
                                                  std::span<const std::string> names, std::string_view errCtx)
{
  std::set<std::string> selected;
  for (std::size_t i = 0; i <= names.size(); ++i) {
    const std::string element = std::format("{}._M_elems[{}]", key, i);
    const rapidjson::Value* value = OptionalMember(node, element.c_str());
    if (i == names.size()) {
      if (value)
        throw std::runtime_error(std::format("[FATAL] {}: '{}' has more than the {} elements of {}.", errCtx, key, names.size(), Logger::Join(names)));
      break;
    }
    if (!value)
      throw std::runtime_error(std::format("[FATAL] {}: '{}' has no element {} ({}), {} expected.", errCtx, key, i, names[i], names.size()));
    if (ToBool(*value, element, errCtx))
      selected.insert(names[i]);
  }
  return selected;
}

// A std::vector<std::string>, {"values": [...]}: the names listed, in any order, each one of the names.
inline std::set<std::string> SelectedFromList(const rapidjson::Value& list, std::string_view key,
                                              std::span<const std::string> names, std::string_view errCtx)
{
  std::set<std::string> selected;
  for (const rapidjson::Value& value : RequireArray(list, "values", errCtx)) {
    std::string species = ToString(value, std::format("{}.values", key), errCtx);
    if (std::ranges::find(names, species) == names.end())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' lists '{}', which is none of {}.", errCtx, key, species, Logger::Join(names)));
    selected.insert(std::move(species));
  }
  return selected;
}
} // namespace Detail

// The names switched on, as DPL writes them, in either form, told apart by the keys: a list of the names switched on
// (key itself) or a std::array of switches (key._M_elems[i]).
inline std::set<std::string> RequireSelected(const rapidjson::Value& node, std::string_view key,
                                             std::span<const std::string> names, std::string_view errCtx)
{
  const std::string name(key);
  if (const rapidjson::Value* list = TryObject(node, name.c_str(), errCtx))
    return Detail::SelectedFromList(*list, key, names, errCtx);
  const std::string firstElement = std::format("{}._M_elems[0]", key);
  if (OptionalMember(node, firstElement.c_str()))
    return Detail::SelectedFromElements(node, key, names, errCtx);
  throw std::runtime_error(std::format("[FATAL] {}: '{}' missing, in either form (a list of names, or {}._M_elems[i]).", errCtx, key, key));
}

// A number as DPL writes it, or a string holding one.
inline double RequireNumber(const rapidjson::Value& node, std::string_view key, std::string_view errCtx)
{
  const std::string name(key);
  return ToNumber(RequireMember(node, name.c_str(), errCtx), key, errCtx);
}

// A std::pair of numbers as DPL writes it: key.first and key.second, each a number or a string holding one.
inline std::pair<double, double> RequirePair(const rapidjson::Value& node, std::string_view key, std::string_view errCtx)
{
  return {RequireNumber(node, std::format("{}.first", key), errCtx), RequireNumber(node, std::format("{}.second", key), errCtx)};
}

// A std::vector of numbers as DPL writes it, {"values": [...]}, each a number or a string holding one.
inline std::vector<double> RequireNumbers(const rapidjson::Value& node, std::string_view key, std::string_view errCtx)
{
  const std::string name(key);
  return ReadNumberArray(RequireArray(RequireObject(node, name.c_str(), errCtx), "values", errCtx), std::format("{}.values", key), errCtx);
}
} // namespace Dpl

} // namespace JsonConfig
