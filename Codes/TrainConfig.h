#pragma once

// The configuration a Hyperloop train ran with, as Macros/downloadHYOutput.py saves it next to each data file, and the
// facts the framework reads from it (DESIGN_NOTES.md section 12).
//
// The record of DataFile/.../X.root is DataFile/.../X.train.json: next to the file, so that it goes wherever the file
// is copied, and found by one rule in both languages (RecordPath here, config_path_for in the script). It holds the
// configuration of every wagon of the train as it was when the train was composed:
//   {"hyperloop": {train_id, wagons_timestamp, dataset, package_tag, source},
//    "data_file": {name, downloaded_with_this_record, runs},
//    "wagons": {"<wagon id>": {"<DPL device>": {"<option>": value}}}}
// A file summed from several downloads (hadd) has a record that names it and lists the records of its parts instead,
// written by downloadHYOutput.py from a 'sum' entry of a batch file:
//   {"data_file": {"name": "<the summed file>", "summed_with_this_record": <bool>},
//    "merged_from": ["<part>.train.json", ...]}   (paths relative to it)
// summed_with_this_record is false for a sum made before its record, by hand: nothing then shows that it holds these
// parts. The options read must be the same in all the parts: a sum of trains that ran differently is not one sample.
// And the parts must not share events, which hadd would add twice (Detail::RequireDisjointParts).
//
// The options are written as DPL writes them, and read with JsonConfig::Dpl. An option missing from a record that
// exists means O2Physics renamed it: it stops the run, since a guess would be the silent failure this file is for.

#include "AnalysisStructures.h"
#include "JsonConfigHelpers.h"
#include "Logger.h"
#include "RootIOHelpers.h"

#include <TFile.h>
#include <TKey.h>
#include <TProfile.h>

#include "rapidjson/document.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace TrainConfig
{
// One train's record, as read from its file.
struct Record {
  std::string jsonPath;
  std::string dataFile; // what the task reads: for the parts of a sum, the sum
  rapidjson::Document doc;
};

// The wagons of a record, {wagon id: {device: options}}. Load requires them once, so that here it cannot fail.
inline const rapidjson::Value& Wagons(const Record& record)
{
  return JsonConfig::RequireObject(record.doc, "wagons", record.jsonPath);
}

// The device that wrote a directory of the data file, in one record: which wagon of the train it belongs to, and its
// options. 'options' points into the record's document, found and checked once by Devices: the documents no longer
// change or move by then, so it is a resolved reference, not a second copy of a fact.
struct Device {
  const Record* record;
  std::string wagonId;
  std::string name;
  const rapidjson::Value* options;
  bool operator==(const Device&) const = default;
};

// The species of phiStrangeCorrelation's activeCorrelationTypes, in the framework's names, which are the task's
// (AssocParticleLabels): the order of its elements where it is a std::array, the names it lists where it is a list.
inline const auto kAssocSpecies = std::to_array<std::string>({"K0S", "Lambda", "AntiLambda", "Xi", "Omega", "Pi"});

// "<record>: wagon <id>, device '<name>'", for the messages.
inline std::string Source(const Device& device)
{
  return std::format("{}: wagon {}, device '{}'", device.record->jsonPath, device.wagonId, device.name);
}

// "Phi, Pi", or "none", for the messages.
inline std::string Names(const std::set<std::string>& names) { return names.empty() ? "none" : Logger::Join(names); }

// Where the record of a data file is: next to it, its extension replaced. The same rule as config_path_for in
// Macros/downloadHYOutput.py.
inline std::string RecordPath(const std::string& dataFile)
{
  return std::filesystem::path(dataFile).replace_extension(".train.json").string();
}

namespace Detail
{
// A directory of AnalysisResults.root, or the first component of a base path, split into the device and the wagon id
// that Hyperloop appends as _id<wagon id> when a train has the device in several wagons: "phi-strange-correlation_id66810"
// gives {"phi-strange-correlation", "66810"}; without the suffix the wagon is empty.
inline std::pair<std::string, std::optional<std::string>> SplitWagonId(const std::string& directory)
{
  static const std::regex withWagonId(R"(^(.+)_id(\d+)$)");
  std::smatch match;
  if (std::regex_match(directory, match, withWagonId))
    return {match[1].str(), match[2].str()};
  return {directory, std::nullopt};
}

// The directory of a device in its data file, the inverse of SplitWagonId: with the wagon when the train has the device in
// several.
inline std::string DirectoryIn(TFile& file, const Device& device)
{
  const std::string withWagon = std::format("{}_id{}", device.name, device.wagonId);
  return file.GetKey(withWagon.c_str()) ? withWagon : device.name;
}

// The block of one wagon in a record, or nullptr.
inline const rapidjson::Value* FindWagon(const Record& record, const std::string& wagonId)
{
  const rapidjson::Value* wagonBlock = JsonConfig::OptionalMember(Wagons(record), wagonId.c_str());
  return wagonBlock && wagonBlock->IsObject() ? wagonBlock : nullptr;
}

// Every directory of the data file named after a wagon (_id<wagon id>) must be a wagon of every record. For one train,
// a record next to a file of another train fails here, unless both ran the same wagons; the name check of Load covers
// that case. For a sum it is what makes the sum one: hadd adds directories by name, so a wagon missing from one part
// leaves its directory holding the other parts only. Skipped, and said, when the data file is not there, which the
// projection cache allows; a file that is there but cannot be opened stops the run.
inline void RequireWagonsKnown(const std::string& dataFile, const std::vector<Record>& records, std::string_view errCtx)
{
  if (!std::filesystem::exists(dataFile)) {
    Logger::Info("{}: '{}' is not here, its wagons are not compared with its train configuration.", errCtx, dataFile);
    return;
  }
  const std::unique_ptr<TFile> file = RootIO::OpenOrThrow(dataFile, "READ", errCtx);
  for (auto* object : *file->GetListOfKeys()) {
    const auto [device, wagonId] = SplitWagonId(object->GetName());
    if (!wagonId)
      continue;
    for (const auto& record : records) {
      if (!FindWagon(record, *wagonId)) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: '{}' has the directory '{}', of wagon {}, which the train configuration '{}' does not list: the "
          "record is not of this file's train{}.",
          errCtx, dataFile, object->GetName(), *wagonId, record.jsonPath,
          records.size() > 1 ? ", or the parts of the sum did not run the same wagons" : ""));
      }
    }
  }
}

// What a record says of its data file ({name, ...}), which every record has
inline const rapidjson::Value& DataFileBlock(const Record& record)
{
  return JsonConfig::RequireObject(record.doc, "data_file", record.jsonPath);
}

// A record names the data file it belongs to, a sum's and each part's alike: one copied or renamed next to another file
// would stand for a file it does not describe.
inline void RequireNamesItsFile(const Record& record, std::string_view errCtx)
{
  const std::string name = JsonConfig::RequireString(DataFileBlock(record), "name", record.jsonPath);
  if (RecordPath(name) != std::filesystem::path(record.jsonPath).filename().string()) {
    throw std::runtime_error(std::format(
      "[FATAL] {}: '{}' is the train configuration of '{}', not of the file next to it. Download that file's again "
      "(Macros/downloadHYOutput.py, overwrite), or for a sum make it again from its batch entry.",
      errCtx, record.jsonPath, name));
  }
}

// The runs a record's data file holds, or nothing when they are not known: a record made for a file already on disk
// has runs null (downloadHYOutput.py).
inline std::optional<std::set<int>> RecordedRuns(const Record& record)
{
  const rapidjson::Value& runs = JsonConfig::RequireMember(DataFileBlock(record), "runs", record.jsonPath);
  if (runs.IsNull())
    return std::nullopt;
  std::set<int> recorded;
  int index = 0;
  for (const auto& run : JsonConfig::ToArray(runs, "data_file.runs", record.jsonPath))
    recorded.insert(static_cast<int>(JsonConfig::ToNumber(run, std::format("data_file.runs[{}]", index++), record.jsonPath)));
  return recorded;
}

// The dataset a record's train ran on, or nothing when Hyperloop did not give it (recorded as null)
inline std::optional<std::string> RecordedDataset(const Record& record)
{
  const rapidjson::Value& dataset =
    JsonConfig::RequireMember(JsonConfig::RequireObject(record.doc, "hyperloop", record.jsonPath), "dataset", record.jsonPath);
  if (dataset.IsNull())
    return std::nullopt;
  return JsonConfig::ToString(dataset, "hyperloop.dataset", record.jsonPath);
}

// The parts of a sum must not hold the same events: hadd adds them, and a run in two parts is counted twice with no
// sign of it. Compared by the runs the records list. A run in two parts of one dataset is the same events: it stops
// the run. A run in two parts of different datasets (or of a dataset not recorded) may or may not be: two passes of
// one period of data share their events, two MC productions anchored to the same runs do not, and the record does not
// say which is which; that is a warning. So is a part whose record does not list its runs (downloaded before its
// record): it is not compared at all.
inline void RequireDisjointParts(const std::vector<Record>& parts, const std::string& sumRecord, std::string_view errCtx)
{
  std::vector<std::string> notListed;
  std::set<int> acrossDatasets;
  std::map<int, std::vector<const Record*>> partsOfRun;
  for (const auto& part : parts) {
    const std::optional<std::set<int>> runs = RecordedRuns(part);
    if (!runs) {
      notListed.push_back(part.jsonPath);
      continue;
    }
    const std::optional<std::string> dataset = RecordedDataset(part);
    for (int run : *runs) {
      for (const Record* other : partsOfRun[run]) {
        const std::optional<std::string> otherDataset = RecordedDataset(*other);
        if (dataset && otherDataset && *dataset == *otherDataset) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: run {} of {} is in two parts of the sum '{}', '{}' and '{}': hadd counted its events twice. "
            "Make the sum again from parts that do not share runs.",
            errCtx, run, *dataset, sumRecord, other->jsonPath, part.jsonPath));
        }
        acrossDatasets.insert(run);
      }
      partsOfRun[run].push_back(&part);
    }
  }
  if (!acrossDatasets.empty()) {
    Logger::Warn(
      "{}: parts of different datasets of the sum '{}' share runs ({}): counted twice if they are two passes "
      "of the same data, not if they are MC productions anchored to the same runs.",
      errCtx, sumRecord, Logger::Join(acrossDatasets));
  }
  if (!notListed.empty()) {
    Logger::Warn(
      "{}: that the parts of the sum '{}' do not share runs is not checked, as these do not list their "
      "runs: {}. Downloading a part again with overwrite records them.",
      errCtx, sumRecord, Logger::Join(notListed));
  }
}
} // namespace Detail

// The records of the train(s) a data file comes from: one, or one per part of a summed file. Empty when the file has
// no record, with a warning: the productions made before 12 November 2026 have none until downloadHYOutput.py is run on
// their batch again. A record that is unreadable, names another data file, or does not list a wagon the file has stops
// the run; for a sum, so does a part's record that names another file, a part that is itself a sum, or parts of one
// dataset sharing a run (Detail::RequireDisjointParts). A sum made before its record is a warning.
inline std::vector<Record> Load(const std::string& dataFile, std::string_view errCtx)
{
  const std::string path = RecordPath(dataFile);
  if (!std::filesystem::exists(path)) {
    Logger::Warn(
      "{}: no train configuration for '{}' (expected '{}'): how its train ran is not checked. "
      "Macros/downloadHYOutput.py saves it.",
      errCtx, dataFile, path);
    return {};
  }

  std::vector<Record> records(1);
  records.front().jsonPath = path;
  rapidjson::Document& own = records.front().doc;
  JsonConfig::LoadDocument(path, own, errCtx);

  Detail::RequireNamesItsFile(records.front(), errCtx);

  if (const rapidjson::Value* merged = JsonConfig::OptionalMember(own, "merged_from")) {
    if (!JsonConfig::RequireBool(Detail::DataFileBlock(records.front()), "summed_with_this_record", path)) {
      Logger::Warn(
        "{}: '{}' was summed before its record was written: that it holds the parts the record lists is not "
        "shown. Making it again from its batch entry with overwrite (Macros/downloadHYOutput.py) shows it.",
        errCtx, dataFile);
    }
    const std::filesystem::path directory = std::filesystem::path(path).parent_path();
    std::vector<Record> parts;
    int index = 0;
    for (const auto& entry : JsonConfig::ToArray(*merged, "merged_from", path)) {
      Record& part = parts.emplace_back();
      part.jsonPath = (directory / JsonConfig::ToString(entry, std::format("merged_from[{}]", index++), path)).string();
      JsonConfig::LoadDocument(part.jsonPath, part.doc, errCtx);
      if (JsonConfig::OptionalMember(part.doc, "merged_from")) {
        throw std::runtime_error(std::format("[FATAL] {}: '{}' is itself a sum: list its parts in '{}' directly.",
                                             errCtx, part.jsonPath, path));
      }
      Detail::RequireNamesItsFile(part, errCtx);
    }
    if (parts.empty())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' has an empty 'merged_from'.", errCtx, path));
    Detail::RequireDisjointParts(parts, path, errCtx);
    records = std::move(parts);
  }

  for (Record& record : records) {
    record.dataFile = dataFile;
    Wagons(record); // required once here, so that the later calls cannot fail
  }
  Detail::RequireWagonsKnown(dataFile, records, errCtx);
  return records;
}

namespace Detail
{
// The device 'name' of a record, in whichever wagon has it: a producer is in every wagon that depends on it, with the
// same options, since the train runs it once. Empty when no wagon has it.
inline std::optional<Device> TryFindInAnyWagon(const Record& record, const std::string& name, std::string_view errCtx)
{
  std::optional<Device> found;
  for (const auto& entry : Wagons(record).GetObject()) {
    const rapidjson::Value* options = entry.value.IsObject() ? JsonConfig::OptionalMember(entry.value, name.c_str()) : nullptr;
    if (!options || !options->IsObject())
      continue;
    if (found && *found->options != *options) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: '{}' has the device '{}' in wagons {} and {} with different options, while one train runs it once "
        "(a device in several wagons is a producer, and a task run twice is named with _id<wagon id>): the record is "
        "inconsistent. Download it again (Macros/downloadHYOutput.py, overwrite).",
        errCtx, record.jsonPath, name, found->wagonId, entry.name.GetString()));
    }
    if (!found) {
      found = Device{&record, entry.name.GetString(), name, options};
    }
  }
  return found;
}

// The same device, required: 'from' says in the message what asked for it.
inline Device FindInAnyWagon(const Record& record, const std::string& name, std::string_view from, std::string_view errCtx)
{
  const std::optional<Device> found = TryFindInAnyWagon(record, name, errCtx);
  if (!found) {
    throw std::runtime_error(std::format("[FATAL] {}: '{}' has no device '{}' in any wagon (from '{}').",
                                         errCtx, record.jsonPath, name, from));
  }
  return *found;
}
} // namespace Detail

// The device that wrote 'basePath' (base_path_data, base_path_me or a hist_name, as the task block writes it), in every
// record: each record holds its wagons' options at the date of its own train, and in a sum they may differ. The first
// component of the path names the device. With a _id<wagon id> suffix, the device of that wagon: Hyperloop adds it to
// an analysis task that runs in several wagons of one train. Without it, the device is in one wagon, or, a producer, in
// every wagon that depends on it: Hyperloop returns each wagon's configuration with its dependencies, and in the train
// the producer is one device (a table cannot be produced twice), so its options are the same in all of them.
inline std::vector<Device> Devices(const std::vector<Record>& records, std::string_view basePath, std::string_view errCtx)
{
  const auto [name, wagonId] = Detail::SplitWagonId(std::string(basePath.substr(0, basePath.find('/'))));

  std::vector<Device> devices;
  for (const auto& record : records) {
    if (wagonId) {
      const rapidjson::Value* wagonBlock = Detail::FindWagon(record, *wagonId);
      const rapidjson::Value* options = wagonBlock ? JsonConfig::OptionalMember(*wagonBlock, name.c_str()) : nullptr;
      if (!options || !options->IsObject()) {
        throw std::runtime_error(std::format("[FATAL] {}: '{}' has no device '{}' in wagon {} (from '{}').",
                                             errCtx, record.jsonPath, name, *wagonId, basePath));
      }
      devices.push_back({&record, *wagonId, name, options});
      continue;
    }
    devices.push_back(Detail::FindInAnyWagon(record, name, basePath, errCtx));
  }
  return devices;
}

// The particles whose efficiency phiStrangeCorrelation applied online, as a weight on the entries this device filled:
// the phi, the trigger, with applyPhiEfficiency; the associated species switched on in activeCorrelationTypes. Both
// only with applyEfficiency, without which the maps are not even loaded (phiStrangeCorrelation.cxx, init).
inline std::set<std::string> ParticlesWeightedOnline(const Device& device)
{
  const rapidjson::Value& options = *device.options;
  const std::string where = Source(device);
  std::set<std::string> weighted;
  if (!JsonConfig::Dpl::RequireBool(options, "applyEfficiency", where))
    return weighted;
  if (JsonConfig::Dpl::RequireBool(options, "applyPhiEfficiency", where)) {
    weighted.insert("Phi");
  }
  weighted.merge(JsonConfig::Dpl::RequireSelected(options, "activeCorrelationTypes", kAssocSpecies, where));
  return weighted;
}

// TEMPORARY, until every production read comes from the O2Physics task that no longer adds it (propagateEffError
// removed, O2Physics commit 15646e3d1 on the owner's branch phistrange-ccdb-ownership): whether this device added the
// uncertainty of the efficiency maps to the bin errors, entry by entry. Only where the option exists, and only with
// applyEfficiency on, since without the maps there is nothing added.
inline bool MapErrorAddedPerEntry(const Device& device)
{
  const std::string where = Source(device);
  const rapidjson::Value* option = JsonConfig::OptionalMember(*device.options, "propagateEffError");
  return option && JsonConfig::Dpl::RequireBool(*device.options, "applyEfficiency", where) &&
         JsonConfig::Dpl::ToBool(*option, "propagateEffError", where);
}

// A value read from every device, the same for all of them, with the first device as its source.
template <class T>
struct Sourced {
  T value;
  std::string source;
};

// The value 'valueOf' reads from every device, required the same for all of them: the same event and the mixed event,
// and the trains of a sum, are read as one sample only if they agree. The run stops naming two that differ, with 'what'
// and 'describe' saying what. Empty when there are no devices: not known, never a default.
// The value's type T is not written anywhere. The caller passes only the callable; the compiler deduces ValueOf from it
// and takes T as what calling it with a Device gives, T = decltype(valueOf(device)), which is what
// std::invoke_result_t<ValueOf, const Device&> says; the result is std::optional<Sourced<T>>. So one function serves a
// set of particles (WeightedOnline), a mass window (OnlineMassWindow) or any later fact, a double for a PID
// threshold included, without a line changed here. T must support != and copying, and describe(T) must give something
// std::format can write; a T that does not fails to compile, not at run time. A template and not a std::function for
// the same reason: a std::function would fix the return type in advance and hide the callable behind type erasure.
template <class ValueOf, class Describe>
auto SameOnAllDevices(const std::vector<Device>& devices, ValueOf valueOf, Describe describe, std::string_view what,
                      std::string_view errCtx) -> std::optional<Sourced<std::invoke_result_t<ValueOf, const Device&>>>
{
  if (devices.empty()) {
    return std::nullopt;
  }
  const auto common = valueOf(devices.front());
  for (const auto& device : devices | std::views::drop(1)) {
    if (const auto value = valueOf(device); value != common) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the inputs differ in {}: {} by {}, {} by {}. The same event and the mixed event, and every train "
        "of a sum, must agree.",
        errCtx, what, describe(common), Source(devices.front()), describe(value), Source(device)));
    }
  }
  return Sourced<std::invoke_result_t<ValueOf, const Device&>>{common, Source(devices.front())};
}

// The particles, among 'of', that the devices weighted online, the same for all of them. Only 'of' is compared, so
// devices that differ in a particle nobody reads pass.
inline std::optional<Sourced<std::set<std::string>>> WeightedOnline(const std::vector<Device>& devices,
                                                                    const std::set<std::string>& of, std::string_view errCtx)
{
  const auto weightedOf = [&](const Device& device) {
    std::set<std::string> weighted;
    std::ranges::set_intersection(ParticlesWeightedOnline(device), of, std::inserter(weighted, weighted.end()));
    return weighted;
  };
  return SameOnAllDevices(devices, weightedOf, Names, "the particles weighted online", errCtx);
}

// For the messages: "the events with a phi (eventSelectionType 1, WTrigger)".
inline std::string DescribePhiTriggered(bool triggered)
{
  return triggered ? "the events with a phi (eventSelectionType 1, WTrigger)" : "every selected event (eventSelectionType 0, no trigger)";
}

// Whether the correlation devices of an MC counted only the events with a phi (eventSelectionType 1, the WTrigger trains,
// for the signal and event loss) or every selected event (0, the MC of the efficiencies): the same on every device, as
// the maps of one corrections file are of one kind of MC; empty without devices. Another value stops the run: what it
// counts is not known here.
inline std::optional<Sourced<bool>> PhiTriggered(const std::vector<Device>& correlations, std::string_view errCtx)
{
  const auto triggered = [&](const Device& device) {
    const std::string where = Source(device);
    const double type = JsonConfig::Dpl::RequireNumber(*device.options, "eventSelectionType", where);
    if (type != 0.0 && type != 1.0) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: eventSelectionType is {}, where 0 (every selected event) or 1 (the events with a "
        "phi) is known.",
        where, type));
    }
    return type == 1.0;
  };
  return SameOnAllDevices(correlations, triggered, DescribePhiTriggered, "the events counted", errCtx);
}

// phiStrangeCorrelation's AnalysisMode kDeltaYvsDeltaPhi: the only mode that fills the DeltaY-DeltaPhi containers the
// correlation tasks read, and the only one that applies the mass windows below.
inline constexpr int kDeltaYvsDeltaPhiMode = 2;

// The device ran in the DeltaY vs DeltaPhi mode, or the run stops: in the other modes phiStrangeCorrelation books the
// containers the correlation tasks read but leaves them empty, and applies no window to the associated species.
inline void RequireDeltaYvsDeltaPhi(const Device& device)
{
  const std::string where = Source(device);
  const double mode = JsonConfig::Dpl::RequireNumber(*device.options, "analysisMode", where);
  if (mode != kDeltaYvsDeltaPhiMode) {
    throw std::runtime_error(std::format(
      "[FATAL] {}: analysisMode is {}, not {} (DeltaY vs DeltaPhi): the containers of the pairs are filled, and the windows of the species applied, only in that mode.",
      where, mode, kDeltaYvsDeltaPhiMode));
  }
}

// phiStrangeCorrelation's isAssocValid, per associated species in the framework's names: the switch that turns its mass
// window on, and the window. Lambda and AntiLambda share theirs. The pion is cut in n sigma (pidTPCMax, pidTOFMax), not
// in mass, so it is not here.
struct MassWindowOptions {
  std::string species;
  std::string select;
  std::string range;
};

inline const std::array<MassWindowOptions, 5> kMassWindowOptions{{
  {"K0S", "selectK0sInSigRegion", "rangeMK0sSignal"},
  {"Lambda", "selectLambdaInSigRegion", "rangeMLambdaSignal"},
  {"AntiLambda", "selectLambdaInSigRegion", "rangeMLambdaSignal"},
  {"Xi", "selectXiInSigRegion", "rangeMXiSignal"},
  {"Omega", "selectOmegaInSigRegion", "rangeMOmegaSignal"},
}};

// The mass-window options of a species, or nullptr when it is not cut in mass online (the pion).
inline const MassWindowOptions* FindMassWindowOptions(std::string_view species)
{
  const auto options = std::ranges::find(kMassWindowOptions, species, &MassWindowOptions::species);
  return options == kMassWindowOptions.end() ? nullptr : &*options;
}

// A mass window option of the device, "key.first" and "key.second" in DPL's spelling
inline AnalysisStructures::Range RequireWindow(const Device& device, std::string_view key)
{
  const auto [low, high] = JsonConfig::Dpl::RequirePair(*device.options, key, Source(device));
  return {low, high};
}

// The window the pairs of a species were counted in, in mass or in the pion's n sigma, per pT interval: one window for
// every pT where it is a fixed one, one per bin of the species' pT binning where it follows the width of the peak.
struct PtWindows {
  std::vector<double> ptEdges;
  std::vector<AnalysisStructures::Range> windows; // one per interval of ptEdges

  // One bin that holds every pT, so that a fixed window needs no case of its own
  static PtWindows Fixed(const AnalysisStructures::Range& window) { return {{0.0, std::numeric_limits<double>::max()}, {window}}; }
  static PtWindows Symmetric(double max) { return Fixed({-max, max}); } // |n sigma| < max

  // The window of the pairs of [ptLow, ptHigh], a bin of this binning or a part of one. Any other stops the run: its
  // pairs were counted in two windows, or in one these do not say.
  AnalysisStructures::Range At(double ptLow, double ptHigh, std::string_view errCtx) const
  {
    for (int ptBin : BinningUtils::BinIndices(ptEdges)) {
      if (ptEdges[ptBin] <= ptLow + BinningUtils::kEdgeTolerance && ptHigh <= ptEdges[ptBin + 1] + BinningUtils::kEdgeTolerance)
        return windows[ptBin];
    }
    throw std::runtime_error(std::format("[FATAL] {}: pT {:g}-{:g} is not inside one bin of the online mass windows, {}.", errCtx, ptLow, ptHigh,
                                         BinningUtils::BinLabels(ptEdges)));
  }

  // For the fits of the mass spectra, which go on where there are no pairs (above 6.4 GeV/c): there, the nearest window.
  AnalysisStructures::Range AtOrNearest(double ptLow, double ptHigh, std::string_view errCtx) const
  {
    if (Overlaps(ptLow, ptHigh))
      return At(ptLow, ptHigh, errCtx);
    return ptLow < ptEdges.front() ? windows.front() : windows.back();
  }

  // Whether [ptLow, ptHigh] is not wholly below or above the pT of these windows
  bool Overlaps(double ptLow, double ptHigh) const
  {
    return ptHigh > ptEdges.front() + BinningUtils::kEdgeTolerance && ptLow < ptEdges.back() - BinningUtils::kEdgeTolerance;
  }

  // Within kWindowTolerance (SameWindow): the edges O2Physics writes are averaged over the jobs (TProfile), so the same
  // edge may differ in the last digits between two files. A window from the options (one bin) and one written by
  // O2Physics (one per pT bin) are always different: trains of the two kinds cannot be summed.
  bool operator==(const PtWindows& other) const
  {
    return BinningUtils::Compare(ptEdges, other.ptEdges, "", "").empty() && std::ranges::equal(windows, other.windows, AnalysisStructures::SameWindow);
  }
};

// phiStrangeCorrelation's option of a mass window of n effective widths around the peak (DESIGN_NOTES.md section 3), 0 for
// the fixed range. A task that has it writes the edges it applied, fixed or not: they are read from its output, and the
// option's value never is.
inline constexpr const char* kNMassWidths = "nMassWidths";

// The profile (species' pT binning) of an edge of the window the device applied to a species, next to its pairs:
// 'directory' is the device's in the data file, phiStrangenessCorrelation the registry of the task. A profile and not a
// histogram: the merge of the jobs adds the contents of a histogram and averages those of a profile.
inline std::string MassWindowEdgePath(std::string_view directory, const std::string& species, IONames::WindowEdge edge)
{
  return std::format("{}/phiStrangenessCorrelation/{}/p{}MassWindow{}", directory, AnalysisStructures::AssocParticleConfig::DefaultDirName(species), species, IONames::EdgeName(edge));
}

// The edges the device applied to a species, from the output of its train: the map they come from is in the CCDB, and
// the options say only its path. Empty when the output holds none, or is not here (the projection cache allows it); a bin
// never filled stops the run.
inline std::optional<PtWindows> TryReadMassWindows(const Device& device, const std::string& species)
{
  const std::string& dataFile = device.record->dataFile;
  if (!std::filesystem::exists(dataFile))
    return std::nullopt;
  const std::string ctx = std::format("the edges of the mass window of {}, {}", species, Source(device));
  const std::unique_ptr<TFile> file = RootIO::OpenOrThrow(dataFile, "READ", ctx);
  const std::string directory = Detail::DirectoryIn(*file, device);
  if (!file->Get(MassWindowEdgePath(directory, species, IONames::WindowEdge::Low).c_str()))
    return std::nullopt;

  auto edges = [&](IONames::WindowEdge edge) {
    const std::string path = MassWindowEdgePath(directory, species, edge);
    auto profile = RootIO::GetUniqueOrThrow<TProfile>(file.get(), path, ctx);
    for (int bin = 1; bin <= profile->GetNbinsX(); ++bin) {
      if (!(profile->GetBinEntries(bin) > 0.0))
        throw std::runtime_error(std::format("[FATAL] {}: '{}' in '{}', no edge in pT bin {}: the window the pairs were counted in is not known.", ctx, path,
                                             dataFile, bin));
    }
    return profile;
  };
  const auto low = edges(IONames::WindowEdge::Low);
  const auto high = edges(IONames::WindowEdge::High);
  BinningUtils::RequireSameAxis(low->GetXaxis(), high->GetXaxis(), "lower edges", "upper edges", ctx);

  PtWindows online{BinningUtils::AxisEdges(low->GetXaxis()), {}};
  for (int ptBin : BinningUtils::BinIndices(online.ptEdges))
    online.windows.push_back({low->GetBinContent(BinningUtils::RootBin(ptBin)), high->GetBinContent(BinningUtils::RootBin(ptBin))});
  return online;
}

// The mass window this device kept a species in: empty when its select switch is off, and every mass the producer passed
// was then counted. The edges in its output, or the fixed range of the options for the trains before kNMassWidths. With
// that option the fixed range is still there and may not have been applied, so without edges the run stops: any option
// with that text in its name counts, under the prefix of a group or one per species.
inline std::optional<PtWindows> OnlineMassWindow(const Device& device, const MassWindowOptions& options)
{
  RequireDeltaYvsDeltaPhi(device); // the only mode that applies it
  if (!JsonConfig::Dpl::RequireBool(*device.options, options.select, Source(device)))
    return std::nullopt;
  if (std::optional<PtWindows> written = TryReadMassWindows(device, options.species))
    return written;
  if (std::ranges::any_of(device.options->GetObject(), [](const auto& option) { return std::string_view(option.name.GetString()).find(kNMassWidths) != std::string_view::npos; }))
    throw std::runtime_error(std::format("[FATAL] {}: it has {}, so it wrote the edges of the mass window of {}, and '{}' is not here or does not hold them.", Source(device),
                                         kNMassWidths, options.species, device.record->dataFile));
  return PtWindows::Fixed(RequireWindow(device, options.range));
}

// "[0.475, 0.515]", the windows per pT, or that none was applied, for the messages.
inline std::string DescribeOnlineWindow(const std::optional<PtWindows>& online)
{
  if (!online)
    return "none (every candidate counted)";
  if (online->windows.size() == 1)
    return AnalysisStructures::DescribeRange(online->windows.front());
  std::vector<std::string> perPt;
  for (int ptBin : BinningUtils::BinIndices(online->ptEdges))
    perPt.push_back(std::format("pT {} {}", BinningUtils::BinLabel(online->ptEdges, ptBin), AnalysisStructures::DescribeRange(online->windows[ptBin])));
  return Logger::Join(perPt);
}

// The phi mass windows of the correlation device: rangeMPhiSignal puts a pair into the signal containers, rangeMPhiSideband
// into the sideband ones (phiStrangeCorrelation, fillPhiAssocCorrelation). Always applied, with no switch: unlike the
// windows of the associated species, they cannot be off. Together, so that the devices are compared once.
struct PhiMassWindows {
  AnalysisStructures::Range signal;
  AnalysisStructures::Range sideband;
  bool operator==(const PhiMassWindows&) const = default; // exact, as Range's, for SameOnAllDevices
};
inline PhiMassWindows OnlinePhiMassWindows(const Device& device)
{
  return {RequireWindow(device, "rangeMPhiSignal"), RequireWindow(device, "rangeMPhiSideband")};
}
inline std::string DescribePhiMassWindows(const PhiMassWindows& windows)
{
  return std::format("signal {}, sideband {}", AnalysisStructures::DescribeRange(windows.signal), AnalysisStructures::DescribeRange(windows.sideband));
}

// The mass window of a species, and the phi mass windows, the same on every device (SameOnAllDevices); empty without
// devices. For the fits that integrate in them and the correlation tasks that read the pairs counted in them.
inline std::optional<Sourced<std::optional<PtWindows>>> OnlineMassWindow(const std::vector<Device>& devices,
                                                                         const MassWindowOptions& options, std::string_view errCtx)
{
  return SameOnAllDevices(devices, [&](const Device& device) { return OnlineMassWindow(device, options); }, DescribeOnlineWindow, std::format("the mass window of {}", options.species), errCtx);
}
inline std::optional<Sourced<PhiMassWindows>> OnlinePhiMassWindows(const std::vector<Device>& devices, std::string_view errCtx)
{
  return SameOnAllDevices(devices, [](const Device& device) { return OnlinePhiMassWindows(device); }, DescribePhiMassWindows, "the phi mass windows", errCtx);
}

using AnalysisStructures::PionNSigmaWindow;

// The n sigma window this device kept the pions in, empty with its switch off: every pion the producer passed was counted
inline std::optional<PionNSigmaWindow> OnlinePionWindow(const Device& correlation)
{
  RequireDeltaYvsDeltaPhi(correlation); // the only mode that applies it
  const std::string where = Source(correlation);
  if (!JsonConfig::Dpl::RequireBool(*correlation.options, "selectPionInSigRegion", where))
    return std::nullopt;
  return PionNSigmaWindow{JsonConfig::Dpl::RequireNumber(*correlation.options, "pidTPCMax", where),
                          JsonConfig::Dpl::RequireNumber(*correlation.options, "pidTOFMax", where)};
}

// The window the pairs of a species were counted in, on the variable of the histogram 'histName' its purity is fitted on:
// the mass, or the n sigma of the pion in the detector that O2Physics names in it (h3PionTPCnSigma, h3PionTOFnSigma)
inline std::optional<Sourced<std::optional<PtWindows>>> OnlineWindow(const std::vector<Device>& devices, std::string_view species,
                                                                     std::string_view histName, std::string_view errCtx)
{
  if (const MassWindowOptions* options = FindMassWindowOptions(species))
    return OnlineMassWindow(devices, *options, errCtx);

  histName.remove_prefix(histName.rfind('/') + 1); // npos + 1 is 0
  const bool tpc = histName.find("TPC") != std::string_view::npos;
  if (tpc == (histName.find("TOF") != std::string_view::npos))
    throw std::runtime_error(std::format("[FATAL] {}: the name of '{}' must say TPC or TOF, the detector whose n sigma window of the pairs it is integrated in.", errCtx, histName));
  const auto windowOf = [tpc](const Device& device) -> std::optional<PtWindows> {
    const std::optional<PionNSigmaWindow> window = OnlinePionWindow(device);
    return window ? std::optional(PtWindows::Symmetric(tpc ? window->tpcMax : window->tofMax)) : std::nullopt;
  };
  return SameOnAllDevices(devices, windowOf, DescribeOnlineWindow, "the n sigma window of the pion", errCtx);
}

using AnalysisStructures::PionProducerSelection;
using AnalysisStructures::PionRejection;
using AnalysisStructures::PionSelection;
using AnalysisStructures::PionTOFRule;
using AnalysisStructures::PionTrackCuts;
using AnalysisStructures::TOFInPID;

inline const std::string kPionProducer{"pion-track-producer"};
inline const std::string kCorrelationTask{"phi-strange-correlation"};

// Whether 'name', a device of a record, is the correlation task or one of its subwagons, which the record names
// '<task>_<subwagon>' ("phi-strange-correlation_OnlineEfficiency").
inline bool IsCorrelationDevice(std::string_view name)
{
  return name == kCorrelationTask || (name.starts_with(kCorrelationTask) && name[kCorrelationTask.size()] == '_');
}

// Every correlation device in the records, in any wagon
inline std::vector<Device> CorrelationDevices(const std::vector<Record>& records)
{
  std::vector<Device> devices;
  for (const auto& record : records) {
    for (const auto& wagon : Wagons(record).GetObject()) {
      if (!wagon.value.IsObject())
        continue;
      for (const auto& device : wagon.value.GetObject()) {
        const std::string_view name = device.name.GetString();
        if (device.value.IsObject() && IsCorrelationDevice(name))
          devices.push_back({&record, wagon.name.GetString(), std::string(name), &device.value});
      }
    }
  }
  return devices;
}

// What the options of the pion selection of 'producer' are prefixed with: "pionSelectionOpts." since they are a
// ConfigurableGroup (O2Physics #19402), nothing in the trains before. Told once for the device, by cfgIsTOFChecked, and
// never option by option: phiStrangeCorrelation has a cfgYAcceptance of its own too, that of the generated particles,
// which would be taken for the pions' if theirs were missing.
inline std::string PionCutsPrefix(const Device& producer)
{
  return JsonConfig::OptionalMember(*producer.options, "pionSelectionOpts.cfgIsTOFChecked") ? "pionSelectionOpts." : "";
}

// The options of the pion selection of 'producer', a device that selects pions (PairsPionProducer), by their names without
// the prefix.
struct PionOptions {
  const Device& producer;
  std::string where{Source(producer)};
  std::string prefix{PionCutsPrefix(producer)};

  bool Has(std::string_view name) const { return JsonConfig::OptionalMember(*producer.options, Key(name).c_str()) != nullptr; }
  bool Flag(std::string_view name) const { return JsonConfig::Dpl::RequireBool(*producer.options, Key(name), where); }
  double Number(std::string_view name) const { return JsonConfig::Dpl::RequireNumber(*producer.options, Key(name), where); }
  std::string Key(std::string_view name) const { return std::format("{}{}", prefix, name); }
};

inline PionTOFRule ProducerTOFRule(const PionOptions& options, std::string_view errCtx)
{
  PionTOFRule rule{};
  rule.tofRequired = options.Flag("cfgIsTOFChecked");
  const bool newRule = options.Has("minPtTOFInPID");
  const bool oldRule = options.Has("tofPIDThreshold");
  if (newRule == oldRule) {
    throw std::runtime_error(std::format(
      "[FATAL] {}: {} has {} of minPtTOFInPID and tofPIDThreshold, where one is "
      "expected: O2Physics changed the option again, or the record is broken.",
      errCtx, options.where, newRule ? "both" : "neither"));
  }
  rule.tofInPID = newRule ? TOFInPID::FromMinPt : TOFInPID::WhereverPresent;
  rule.minPtTOF = options.Number(newRule ? "minPtTOFInPID" : "tofPIDThreshold");
  return rule;
}

// The options the selection reads, the DCA_z ones by cfgIsDCAzParameterized. A parameterisation of other than three
// numbers stops the run: the selection reads at(0..2).
inline PionTrackCuts ProducerTrackCuts(const PionOptions& options)
{
  auto parameters = [&](const char* cut) {
    const std::vector<double> values = JsonConfig::Dpl::RequireNumbers(*options.producer.options, options.Key(cut), options.where);
    if (values.size() != 3) {
      throw std::runtime_error(std::format("[FATAL] {}: '{}' has {} values, where the producer reads p0 + p1 / pT^p2 from three.",
                                           options.where, options.Key(cut), values.size()));
    }
    // p1 = 0 is the constant p0, whatever p2 says: held as {p0, 0, 0}, as cMaxDCAzToPVcut is
    return std::array<double, 3>{values[0], values[1], values[1] == 0.0 ? 0.0 : values[2]};
  };
  const std::array<double, 3> maxDCAz = options.Flag("cfgIsDCAzParameterized") ? parameters("cMaxDCAzToPVPion")
                                                                               : std::array<double, 3>{options.Number("cMaxDCAzToPVcut"), 0.0, 0.0};
  return {parameters("cMaxDCArToPVPion"), maxDCAz, static_cast<int>(options.Number("minITSnCls")),
          static_cast<int>(options.Number("minTPCnClsFound")), options.Number("cfgYAcceptance"), options.Number("cMinPionPtcut"),
          options.prefix.empty() ? std::nullopt : std::optional(options.Number("etaMax"))}; // none before O2Physics #19402
}

inline PionRejection ProducerRejection(const PionOptions& options)
{
  PionRejection rejection{{options.Number("pidTPCMaxHadrons"), options.Number("pidTOFMaxHadrons")}, std::nullopt};
  if (options.Flag("applyElRejection"))
    rejection.electronTPC = RequireWindow(options.producer, options.Key("pidRangeTPCEl"));
  return rejection;
}

// What 'producer', a device that selects pions (PairsPionProducer), does to them.
inline PionProducerSelection ProducerSelection(const Device& producer, std::string_view errCtx)
{
  const PionOptions options{producer};
  return {ProducerTOFRule(options, errCtx), ProducerTrackCuts(options), ProducerRejection(options)};
}

// Whether 'correlation', a phiStrangeCorrelation device, selected its candidates itself: one of its processes ...InTask is
// on (O2Physics #19402). It stops at its init with one of those and one reading the producers' tables, so one is enough
// to tell; a train before has none.
inline bool SelectsInTask(const Device& correlation)
{
  return std::ranges::any_of(correlation.options->GetObject(), [&](const auto& option) {
    const std::string_view name = option.name.GetString();
    return name.starts_with("process") && name.ends_with("InTask") && JsonConfig::Dpl::ToBool(option.value, name, Source(correlation));
  });
}

// The device that selected the pions of the pairs 'correlation', a phiStrangeCorrelation device, counted: itself, where
// it selects its candidates (SelectsInTask), or the pion-track-producer of its train.
inline Device PairsPionProducer(const Device& correlation, std::string_view errCtx)
{
  if (SelectsInTask(correlation))
    return correlation;
  return Detail::FindInAnyWagon(*correlation.record, kPionProducer, Source(correlation), errCtx);
}

// The cuts the candidates of a species were selected with: the options of O2Physics by name, without the prefix of their
// group, the values as text (all are numbers). They are compared and not interpreted, so no cut is named in the code
// unless it is an exception to the rules of OnlineCuts; the pion's, which are interpreted, have their own types (PionSelection).
using CandidateCuts = std::map<std::string, std::string>;

// Where the cuts of a species are: the producer that selects it, when the correlation task does not, and the group of
// options (phiStrangeSelectionModule.h), whose prefix they have since O2Physics #19402. An option that ends with the name
// of another species of the group (cosPALambda) is not of this one; one that ends with none is of all of them, also when
// the framework has never seen it.
struct CutGroup {
  std::string species;
  std::string producer;
  std::string prefix;
  std::string suffix;
};
inline const std::array<CutGroup, 6> kCutGroups{{
  {"K0S", "v0-reduced-cand-producer", "v0SelectionOpts.", "K0S"},
  {"Lambda", "v0-reduced-cand-producer", "v0SelectionOpts.", "Lambda"},
  {"AntiLambda", "v0-reduced-cand-producer", "v0SelectionOpts.", "Lambda"},
  {"Xi", "cascade-reduced-cand-producer", "cascadeSelectionOpts.", "Xi"},
  {"Omega", "cascade-reduced-cand-producer", "cascadeSelectionOpts.", "Omega"},
  {"Phi", "phi-meson-cand-producer", "phiSelectionOpts.", "Phi"},
}};

// The options of a group that are no cut of the species, though their names do not say so: the PID of a daughter it does
// not have; of the phi, what acts on the generated one and what no selection reads.
inline const std::set<std::pair<std::string, std::string>> kNotCuts{
  {"K0S", "nSigmaCutTPCSecProton"},
  {"Xi", "nSigmaCutTPCSecKaon"},
  {"Phi", "trueGenPhi"},
  {"Phi", "cfgIsDCAzParameterized"}};

// The cut group of a species, or nullptr when its cuts are not read this way (the pion).
inline const CutGroup* FindCutGroup(std::string_view species)
{
  const auto group = std::ranges::find(kCutGroups, species, &CutGroup::species);
  return group == kCutGroups.end() ? nullptr : &*group;
}

// The cuts that a switch turns on, by the start of their names (ctauK0S, ctauXi). With the switch off they select
// nothing and are left out, and the switch, which stays, says so. A switch missing here costs a stop that was not
// needed, never a difference let through.
struct CutSwitch {
  std::string name;
  std::string cuts;
};
inline const std::array<CutSwitch, 8> kCutSwitches{{
  {"applyCtauCut", "ctau"},
  {"applyArmenterosCutK0S", "paramArmenterosCutK0S"},
  {"vetoLambdaInK0S", "rejMassK0S"},
  {"vetoK0SInLambda", "rejMassLambda"},
  {"applyDcaV0ToPVCut", "dcaV0ToPV"},
  {"applyBachBaryonCut", "dcaBachBaryon"},
  {"applyLambdaMassWindow", "massWindowLambda"},
  {"vetoXiInOmega", "rejMassXiInOmega"},
}};

// The start of the names of the cuts O2Physics applies to the data only, the TPC PID of the daughters of the V0s and of
// the cascades: they are among the options of an MC too, where they select nothing. So the efficiency lacks what they lose
// at any value, also at the same one: negligible at the 4 sigma of today (0.02% at most), not at 2 (DESIGN_NOTES.md
// section 13).
inline const std::string kDataOnlyCuts{"nSigmaCutTPCSec"};

// The cuts of the species of 'group' in the pairs 'correlation', a phiStrangeCorrelation device, counted: its own, where
// it selects its candidates (SelectsInTask), or those of the producer of its train. Empty, not known, when the train has
// no such producer (k0s-reduced-cand-producer and xi-reduced-cand-producer, in the trains before it).
inline CandidateCuts OnlineCuts(const Device& correlation, const CutGroup& group, std::string_view errCtx)
{
  const std::optional<Device> selector = SelectsInTask(correlation) ? correlation : Detail::TryFindInAnyWagon(*correlation.record, group.producer, errCtx);
  if (!selector)
    return {};
  const auto options = selector->options->GetObject();
  const bool prefixed = std::ranges::any_of(options, [&](const auto& option) { return std::string_view(option.name.GetString()).starts_with(group.prefix); });

  // A number by the value it has in O2Physics, a float: the records write the same one as 0.98 and 0.980000019
  auto text = [](double number) { return std::format("{}", static_cast<float>(number)); };
  // Named after another species of the group
  auto isOfAnother = [&](std::string_view name) {
    return std::ranges::any_of(kCutGroups, [&](const CutGroup& other) {
      return other.producer == group.producer && other.suffix != group.suffix && name.ends_with(other.suffix);
    });
  };
  CandidateCuts cuts;
  for (const auto& option : options) {
    const std::string key = option.name.GetString();
    // Without the prefix the producer's other options are next to its cuts: its processes, the bins of its histograms and
    // the mass ranges it extracted the signal in
    if (prefixed ? !key.starts_with(group.prefix) : key.starts_with("process") || key.starts_with("bins") || key.starts_with("rangeM"))
      continue;
    const std::string name = prefixed ? key.substr(group.prefix.size()) : key;
    if (isOfAnother(name) || kNotCuts.contains({group.species, name}))
      continue;
    if (option.value.IsObject()) {
      std::vector<std::string> values;
      std::ranges::transform(JsonConfig::Dpl::RequireNumbers(*selector->options, key, Source(*selector)), std::back_inserter(values), text);
      cuts[name] = Logger::Join(values);
    } else {
      cuts[name] = text(JsonConfig::ToNumber(option.value, key, Source(*selector)));
    }
  }
  // The same option, another cut: before O2Physics #19402 it was applied to the generated kaons alone
  if (!prefixed && group.species == "Phi")
    cuts["etaMax"] = "not applied to the reconstructed kaons";
  // One switch of the V0s until October 2026, for what has one switch each since: said as those, or a cut that was off
  // there and is on in the pairs would compare equal by its value
  if (const auto further = cuts.extract("furtherV0Selection")) {
    for (const std::string name : {"applyCtauCut", "applyArmenterosCutK0S", "vetoLambdaInK0S", "vetoK0SInLambda"})
      if (!isOfAnother(name))
        cuts[name] = further.mapped();
  }
  for (const CutSwitch& cutSwitch : kCutSwitches) {
    if (const auto found = cuts.find(cutSwitch.name); found != cuts.end() && found->second == "0")
      std::erase_if(cuts, [&](const auto& cut) { return cut.first.starts_with(cutSwitch.cuts); });
  }
  return cuts;
}

// The |y| 'species' was selected in, the same on all the devices (SameOnAllDevices); 'generated': that of the generated
// particles, the correlation task's own. Empty when the train does not say it.
inline std::optional<Sourced<double>> RapidityCut(const std::vector<Device>& devices, std::string_view species, bool generated,
                                                  std::string_view errCtx)
{
  auto read = [&](const Device& correlation) -> std::optional<double> {
    // The records write one cut both as 0.8 and as 0.800000012, the float of O2Physics: through its shortest text, both
    // are 0.8, as in OnlineCuts
    auto number = [](const Device& device, const std::string& key) {
      return std::stod(std::format("{}", static_cast<float>(JsonConfig::Dpl::RequireNumber(*device.options, key, Source(device)))));
    };
    if (generated)
      return number(correlation, "cfgYAcceptance");
    if (const CutGroup* group = FindCutGroup(species)) {
      const CandidateCuts cuts = OnlineCuts(correlation, *group, errCtx);
      const auto cut = cuts.find(species == "Phi" ? "cfgYAcceptance" : "yAcceptance");
      return cut == cuts.end() ? std::nullopt : std::optional(std::stod(cut->second));
    }
    const Device producer = PairsPionProducer(correlation, errCtx); // the pion
    return number(producer, PionCutsPrefix(producer) + "cfgYAcceptance");
  };
  const auto cut = SameOnAllDevices(
    devices, read, [](const std::optional<double>& value) { return value ? std::format("{:g}", *value) : "not known"; },
    std::format("the rapidity cut of {}", species), errCtx);
  if (!cut || !cut->value)
    return std::nullopt;
  return Sourced<double>{*cut->value, cut->source};
}

// For the messages: "cosPAK0S 0.98, dcaV0Dau 0.5, ...".
inline std::string DescribeCuts(const CandidateCuts& cuts)
{
  std::vector<std::string> facts;
  for (const auto& [name, value] : cuts)
    facts.push_back(std::format("{} {}", name, value));
  return facts.empty() ? "not known" : Logger::Join(facts);
}

// The cuts of 'species' in 'devices', the same on all of them (SameOnAllDevices), said in the log. Empty when not known,
// with a warning, and for a species whose cuts are not read this way (FindCutGroup).
inline CandidateCuts OnlineCuts(const std::vector<Device>& devices, std::string_view species, std::string_view errCtx)
{
  const CutGroup* group = FindCutGroup(species);
  if (!group)
    return {};
  const auto cuts = SameOnAllDevices(devices, [&](const Device& device) { return OnlineCuts(device, *group, errCtx); }, DescribeCuts, std::format("the cuts of {}", species), errCtx);
  if (!cuts || cuts->value.empty()) {
    Logger::Warn("{}: the cuts of the candidates of {} are not known: they are neither stamped nor compared.", errCtx, species);
    return {};
  }
  Logger::Info("{}: Online cuts of {}: {} ({}).", errCtx, species, DescribeCuts(cuts->value), cuts->source);
  return cuts->value;
}

// The cuts of the candidates of each key of a file, one TNamed per cut (IONames::OnlineSelectionPath); nothing for a key
// whose cuts are not known.
inline void WriteCandidateCuts(TDirectory* file, const std::string& binningName, const std::map<std::string, CandidateCuts>& cutsOfKeys)
{
  for (const auto& [key, cuts] : cutsOfKeys)
    if (!cuts.empty())
      RootIO::WriteFacts(RootIO::MakePath(file, IONames::OnlineSelectionPath(binningName, key)), cuts);
}

// The cuts of 'stamped' that are not those of the pairs, one text per cut. 'differing': another value. 'notCompared': on
// one side only, an option O2Physics renamed between the two trains, or a cut it added, which the other did not have (a
// switch that is off is the same as none);
// and, where 'stamped' is of an MC, the cuts of the data only, whose loss is in no efficiency (kDataOnlyCuts).
struct CutsComparison {
  std::vector<std::string> differing;
  std::vector<std::string> notCompared;
};
inline CutsComparison CompareCuts(const CandidateCuts& stamped, const CandidateCuts& pairs, bool ofMC)
{
  CutsComparison result;
  auto oneSide = [&](const CandidateCuts& cuts, const CandidateCuts& others, std::string_view where) {
    for (const auto& [name, value] : cuts) {
      const bool offSwitch = value == "0" && std::ranges::find(kCutSwitches, name, &CutSwitch::name) != kCutSwitches.end();
      if (!others.contains(name) && !offSwitch)
        result.notCompared.push_back(std::format("{} {} only {}", name, value, where));
    }
  };
  oneSide(stamped, pairs, "there");
  oneSide(pairs, stamped, "in the pairs");
  for (const auto& [name, value] : stamped) {
    const auto pair = pairs.find(name);
    if (pair == pairs.end() || pair->second == value)
      continue;
    if (ofMC && name.starts_with(kDataOnlyCuts))
      result.notCompared.push_back(std::format("{} {} there, {} in the pairs: it selects in the data only, so what it loses there is not in the efficiency", name, value, pair->second));
    else
      result.differing.push_back(std::format("{} {} there, {} in the pairs", name, value, pair->second));
  }
  return result;
}

// The selection of the pion counted by 'correlation', a phiStrangeCorrelation device, with the producer of its train.
// The device must have run in the DeltaY vs DeltaPhi mode, the only one in which isAssocValid applies the window: in
// another, a window switched on would be absent from what it counted, and the facts would say it is there.
inline PionSelection OnlinePionSelection(const Device& correlation, std::string_view errCtx)
{
  return {OnlinePionWindow(correlation), ProducerSelection(PairsPionProducer(correlation, errCtx), errCtx)};
}

// What a pion map read online holds, told by its CCDB path: a train record gives the path a map was read from, not what
// the map holds (DESIGN_NOTES.md section 13, "The ε_win design"). Two roots, and any other path is not known:
//  - every map uploaded before the window efficiency is under the old root (Macros/uploadToCCDB.C and the first
//    uploadToCCDB.py), and every pion map among them was counted in |nσ_TPC| < 3, |nσ_TOF| < 3 (the MC wagons had
//    selectPionInSigRegion on, with that window in every record, until 30 November 2026);
//  - under the new root writes only uploadToCCDB.py, which refuses a pion map with the window or without its stamp (a
//    second copy there, EFFICIENCY_ROOT).
// Roots and not lists of paths: a path missing from a list would be read as what it is not.
inline const std::string kCcdbRootOfMapsWithPionWindow{"Users/s/scannito/Efficiencies/"};
inline const PionNSigmaWindow kPionWindowOfMapsUnderOldRoot{3.0, 3.0};
inline const std::string kCcdbRootOfMapsWithoutPionWindow{"Users/s/scannito/EffMaps/"};

// The window the pion map 'correlation' applies online was counted in, none for a map without it: told by its CCDB path
// (above), with a leading '/' or not. A path under neither root stops the run.
inline std::optional<PionNSigmaWindow> OnlinePionMapWindow(const Device& correlation)
{
  const std::string where = Source(correlation);
  const std::string option = JsonConfig::RequireString(*correlation.options, "ccdbEfficiencyPath", where);
  std::string_view path = option;
  while (path.starts_with('/'))
    path.remove_prefix(1);
  if (path.starts_with(kCcdbRootOfMapsWithPionWindow))
    return kPionWindowOfMapsUnderOldRoot;
  if (path.starts_with(kCcdbRootOfMapsWithoutPionWindow))
    return std::nullopt;
  throw std::runtime_error(std::format(
    "[FATAL] {}: the efficiency maps are read online from '{}', under neither '{}' (maps counted with the pion's n sigma "
    "window) nor '{}' (maps uploaded by Macros/uploadToCCDB.py, without it): what the pion map holds is not known.",
    where, path, kCcdbRootOfMapsWithPionWindow, kCcdbRootOfMapsWithoutPionWindow));
}

// For the messages: "|nσ_TPC| < 3, |nσ_TOF| < 3 where the TOF is used".
inline std::string DescribeWindow(const PionNSigmaWindow& window)
{
  return std::format("|nσ_TPC| < {}, |nσ_TOF| < {} where the TOF is used", window.tpcMax, window.tofMax);
}

// For the messages: "TOF required from 0.5 GeV/c; the TOF in the PID from 0.5 GeV/c (minPtTOFInPID)".
inline std::string DescribeTOFRule(const PionTOFRule& tof)
{
  const std::string required = tof.tofRequired ? std::format("TOF required from {} GeV/c", tof.minPtTOF)
                                               : std::string("TOF not required (cfgIsTOFChecked off)");
  const std::string rule = tof.tofInPID == TOFInPID::FromMinPt
                             ? std::format("the TOF in the PID from {} GeV/c (minPtTOFInPID)", tof.minPtTOF)
                             : std::string("the TOF in the PID wherever the track has it (tofPIDThreshold, the rule before O2Physics 977ad4acc)");
  return std::format("{}; {}", required, rule);
}

// For the messages: "n sigma window |nσ_TPC| < 3, ...", or "no n sigma window (selectPionInSigRegion off)".
inline std::string DescribeWindowOrNone(const std::optional<PionNSigmaWindow>& window)
{
  return window ? std::format("n sigma window {}", DescribeWindow(*window)) : std::string("no n sigma window (selectPionInSigRegion off)");
}

// For the messages: "|DCA_xy| < 0.004000000189989805 + 0.013000000268220901 / pT^1 cm, |DCA_z| < 2 cm, at least 4 ITS
// and 70 TPC clusters, |y| < 0.5, pT > 0.2 GeV/c, |η| < 0.8 (removes no pion)": the values as the record writes them, the floats of the options at full precision,
// which is what shows two selections apart.
inline std::string DescribeTrackCuts(const PionTrackCuts& cuts)
{
  auto form = [](const std::array<double, 3>& p) { return p[1] == 0.0 ? std::format("{}", p[0]) : std::format("{} + {} / pT^{}", p[0], p[1], p[2]); };
  const std::string pt = cuts.minPt ? std::format("pT > {} GeV/c", *cuts.minPt) : "pT threshold not stamped";
  const std::string eta = cuts.maxEta ? std::format("|η| < {}{}", *cuts.maxEta, cuts.EffectiveMaxEta() ? "" : " (removes no pion)") : "no |η| cut";
  return std::format("|DCA_xy| < {} cm, |DCA_z| < {} cm, at least {} ITS and {} TPC clusters, |y| < {}, {}, {}", form(cuts.maxDCAxy),
                     form(cuts.maxDCAz), cuts.minITSnCls, cuts.minTPCnClsFound, cuts.maxRapidity, pt, eta);
}

// For the messages: "K and p rejected in |nσ_TPC| < 3, |nσ_TOF| < 3 where the TOF is used; no electron rejection".
inline std::string DescribeRejection(const PionRejection& rejection)
{
  return std::format("K and p rejected in {}; {}", DescribeWindow(rejection.hadrons),
                     rejection.electronTPC ? std::format("tracks with the electron's nσ_TPC in {} rejected, if within {} of no hadron",
                                                         AnalysisStructures::DescribeRange(*rejection.electronTPC), rejection.hadrons.tpcMax)
                                           : std::string("no electron rejection"));
}

// For the messages, the producer's part: "TOF required from 0.5 GeV/c; the TOF in the PID from 0.5 GeV/c
// (minPtTOFInPID); |DCA_xy| < ...; K and p rejected in ...".
inline std::string DescribeProducerSelection(const PionProducerSelection& producer)
{
  return std::format("{}; {}; {}", DescribeTOFRule(producer.tof),
                     producer.cuts ? DescribeTrackCuts(*producer.cuts) : std::string("track cuts not stamped"),
                     producer.rejection ? DescribeRejection(*producer.rejection) : std::string("rejection of the other species not stamped"));
}

// For the messages: "n sigma window |nσ_TPC| < 3, ...; TOF required from 0.5 GeV/c; ...".
inline std::string DescribePionSelection(const PionSelection& selection)
{
  return std::format("{}; {}", DescribeWindowOrNone(selection.window), DescribeProducerSelection(selection.producer));
}

// The devices among 'correlations' whose pairs hold the candidates of the histograms at 'histPath' (a path of the input,
// so of the device it names, Devices), in every record. A device that selects its own candidates (SelectsInTask) fills
// its own histograms, so a subwagon that varies the cuts is apart from the nominal one; the histograms of a producer are
// of the pairs of every device that reads the producers' tables. A record where there is none stops the run: the
// histograms are of other candidates than the pairs', or empty. Which producer it is, is not asked: the wrong one does
// not hold the histogram. Empty without correlation devices, which the callers warn of or stop at.
inline std::vector<Device> PairsWithCandidatesFrom(const std::vector<Record>& records, std::string_view histPath,
                                                   const std::vector<Device>& correlations, std::string_view errCtx)
{
  std::vector<Device> pairs;
  if (correlations.empty())
    return pairs;
  for (const Device& filler : Devices(records, histPath, errCtx)) {
    const auto holdsCandidates = [&filler](const Device& correlation) {
      return correlation.record == filler.record &&
             (SelectsInTask(correlation) ? correlation == filler : !IsCorrelationDevice(filler.name));
    };
    const std::size_t found = pairs.size();
    std::ranges::copy_if(correlations, std::back_inserter(pairs), holdsCandidates);
    if (pairs.size() == found) {
      std::set<std::string> selectedBy;
      for (const Device& correlation : correlations) {
        if (correlation.record == filler.record)
          selectedBy.insert(SelectsInTask(correlation) ? std::format("'{}' of wagon {}", correlation.name, correlation.wagonId) : "the producers");
      }
      if (selectedBy.empty())
        throw std::runtime_error(std::format("[FATAL] {}: '{}' has no {} device, and other parts of the sum do.", errCtx, filler.record->jsonPath, kCorrelationTask));
      throw std::runtime_error(std::format(
        "[FATAL] {}: '{}' is filled by {}, whose candidates are not those of the pairs. These were selected by: {}.",
        errCtx, histPath, Source(filler), Names(selectedBy)));
    }
  }
  return pairs;
}

// The selection of the pion counted by every device, the same for all of them (SameOnAllDevices); empty without devices
inline std::optional<Sourced<PionSelection>> OnlinePionSelection(const std::vector<Device>& devices, std::string_view errCtx)
{
  return SameOnAllDevices(devices, [&](const Device& device) { return OnlinePionSelection(device, errCtx); }, DescribePionSelection, "the selection of the pion", errCtx);
}

// A pion selection stamped next to what was counted with it: in Corrections.root (MCCorrectionTask), at
// IONames::OnlineSelectionPath the selection the pion map was counted with online, and at IONames::CorrectionStampPath
// the producer's part of it, whose histograms ε_win^MC and the primary fraction were counted from, with the window of
// ε_win^MC; in Purity.root (DataCorrectionTask, pion_window), at IONames::CorrectionStampPath, the selection of the
// pairs whose window ε_win was fitted for. The correlation tasks read them back and compare them with the selection of
// their pairs (CorrelationTaskBase::RequirePairsSelection). One TParameter per fact, named here, next to their writer
// and reader.
inline const std::string kStampPionNSigmaWindow{"NSigmaWindow"};
inline const std::string kStampPionTPCMax{"NSigmaTPCMax"};
inline const std::string kStampPionTOFMax{"NSigmaTOFMax"};
inline const std::string kStampPionTOFRequired{"TOFRequired"};
inline const std::string kStampPionMinPtTOF{"MinPtTOF"};
inline const std::string kStampPionTOFInPID{"TOFInPID"}; // until 1 December 2026 TOFInPIDFromMinPt, a bool
// The track cuts, since 10 December 2026: MaxDCAxyP0 ... MaxDCAzP2, MinITSnCls, MinTPCnClsFound, MaxRapidity
inline const std::string kStampMaxDCAxy{"MaxDCAxy"};
inline const std::string kStampMaxDCAz{"MaxDCAz"};
inline const std::string kStampMinITSnCls{"MinITSnCls"};
inline const std::string kStampMinTPCnClsFound{"MinTPCnClsFound"};
inline const std::string kStampMaxRapidity{"MaxRapidity"};
// Since 23 December 2026: MinPt, MaxEta where the train has the option, and the rejection of the other species, the
// electron's range only with it on
inline const std::string kStampMinPt{"MinPt"};
inline const std::string kStampMaxEta{"MaxEta"};
inline const std::string kStampRejectionTPCMax{"RejectionNSigmaTPCMax"};
inline const std::string kStampRejectionTOFMax{"RejectionNSigmaTOFMax"};
inline const std::string kStampElectronTPCMin{"ElectronNSigmaTPCMin"};
inline const std::string kStampElectronTPCMax{"ElectronNSigmaTPCMax"};
namespace Detail
{
inline std::string DCAStampName(const std::string& form, int i) { return std::format("{}P{}", form, i); }
} // namespace Detail

// The maxima only with the window, which they belong to.
inline void WritePionSelection(TDirectory* file, const std::vector<std::string>& path, const PionSelection& selection)
{
  TDirectory* dir = RootIO::MakePath(file, path);
  RootIO::WriteParameter(dir, kStampPionNSigmaWindow, selection.window.has_value());
  if (selection.window) {
    RootIO::WriteParameter(dir, kStampPionTPCMax, selection.window->tpcMax);
    RootIO::WriteParameter(dir, kStampPionTOFMax, selection.window->tofMax);
  }
  const PionProducerSelection& producer = selection.producer;
  RootIO::WriteParameter(dir, kStampPionTOFRequired, producer.tof.tofRequired);
  RootIO::WriteParameter(dir, kStampPionMinPtTOF, producer.tof.minPtTOF);
  RootIO::WriteParameter(dir, kStampPionTOFInPID, static_cast<int>(producer.tof.tofInPID));
  if (producer.cuts) {
    for (int i : {0, 1, 2}) {
      RootIO::WriteParameter(dir, Detail::DCAStampName(kStampMaxDCAxy, i), producer.cuts->maxDCAxy[i]);
      RootIO::WriteParameter(dir, Detail::DCAStampName(kStampMaxDCAz, i), producer.cuts->maxDCAz[i]);
    }
    RootIO::WriteParameter(dir, kStampMinITSnCls, producer.cuts->minITSnCls);
    RootIO::WriteParameter(dir, kStampMinTPCnClsFound, producer.cuts->minTPCnClsFound);
    RootIO::WriteParameter(dir, kStampMaxRapidity, producer.cuts->maxRapidity);
    if (producer.cuts->minPt)
      RootIO::WriteParameter(dir, kStampMinPt, *producer.cuts->minPt);
    if (producer.cuts->maxEta)
      RootIO::WriteParameter(dir, kStampMaxEta, *producer.cuts->maxEta);
  }
  if (producer.rejection) {
    RootIO::WriteParameter(dir, kStampRejectionTPCMax, producer.rejection->hadrons.tpcMax);
    RootIO::WriteParameter(dir, kStampRejectionTOFMax, producer.rejection->hadrons.tofMax);
    if (producer.rejection->electronTPC) {
      RootIO::WriteParameter(dir, kStampElectronTPCMin, producer.rejection->electronTPC->min);
      RootIO::WriteParameter(dir, kStampElectronTPCMax, producer.rejection->electronTPC->max);
    }
  }
}

namespace Detail
{
// A fact of a stamp already found (WritePionSelection): missing, the stamp is not one it wrote, and the run stops.
template <class T>
T RequireFact(TDirectory* dir, const std::string& name, std::string_view where, std::string_view writer, std::string_view errCtx)
{
  const std::optional<T> value = RootIO::TryReadParameter<T>(dir, name, where, errCtx);
  if (!value) {
    throw std::runtime_error(std::format("[FATAL] {}: {} has a pion selection stamped without '{}'. Re-run {}.", errCtx, where, name, writer));
  }
  return *value;
}
} // namespace Detail

// The selection WritePionSelection wrote at 'path', or nullopt when there is none: a file from before the stamps, or
// from an MC input without a train configuration. Without the track cuts, or the rejection, when written before them.
// Facts without NSigmaWindow are a stamp it did not write (the primary fraction's of 9 December 2026), and the run
// stops. 'where' names the file in the messages, 'writer' the task to re-run.
inline std::optional<PionSelection> ReadPionSelection(TDirectory* file, const std::vector<std::string>& path, std::string_view where,
                                                      std::string_view writer, std::string_view errCtx)
{
  TDirectory* dir = RootIO::FindPath(file, path);
  const std::optional<bool> hasWindow = RootIO::TryReadParameter<bool>(dir, kStampPionNSigmaWindow, where, errCtx);
  if (!hasWindow) {
    if (RootIO::TryReadParameter<bool>(dir, kStampPionTOFRequired, where, errCtx)) {
      throw std::runtime_error(std::format("[FATAL] {}: {} has a pion selection stamped without '{}', in a layout it no longer reads. Re-run {}.",
                                           errCtx, where, kStampPionNSigmaWindow, writer));
    }
    return std::nullopt;
  }
  PionSelection selection{};
  if (*hasWindow) {
    selection.window = PionNSigmaWindow{Detail::RequireFact<double>(dir, kStampPionTPCMax, where, writer, errCtx),
                                        Detail::RequireFact<double>(dir, kStampPionTOFMax, where, writer, errCtx)};
  }
  PionTOFRule& tof = selection.producer.tof;
  tof.tofRequired = Detail::RequireFact<bool>(dir, kStampPionTOFRequired, where, writer, errCtx);
  tof.minPtTOF = Detail::RequireFact<double>(dir, kStampPionMinPtTOF, where, writer, errCtx);
  tof.tofInPID = AnalysisStructures::ToTOFInPID(Detail::RequireFact<int>(dir, kStampPionTOFInPID, where, writer, errCtx),
                                                std::format("{}: '{}' in {} (re-run {})", errCtx, kStampPionTOFInPID, where, writer));
  if (RootIO::TryReadParameter<double>(dir, Detail::DCAStampName(kStampMaxDCAxy, 0), where, errCtx)) {
    PionTrackCuts& cuts = selection.producer.cuts.emplace();
    for (int i : {0, 1, 2}) {
      cuts.maxDCAxy[i] = Detail::RequireFact<double>(dir, Detail::DCAStampName(kStampMaxDCAxy, i), where, writer, errCtx);
      cuts.maxDCAz[i] = Detail::RequireFact<double>(dir, Detail::DCAStampName(kStampMaxDCAz, i), where, writer, errCtx);
    }
    cuts.minITSnCls = Detail::RequireFact<int>(dir, kStampMinITSnCls, where, writer, errCtx);
    cuts.minTPCnClsFound = Detail::RequireFact<int>(dir, kStampMinTPCnClsFound, where, writer, errCtx);
    cuts.maxRapidity = Detail::RequireFact<double>(dir, kStampMaxRapidity, where, writer, errCtx);
    cuts.maxEta = RootIO::TryReadParameter<double>(dir, kStampMaxEta, where, errCtx);
    cuts.minPt = cuts.maxEta ? Detail::RequireFact<double>(dir, kStampMinPt, where, writer, errCtx)
                             : RootIO::TryReadParameter<double>(dir, kStampMinPt, where, errCtx);
  }
  if (const std::optional<double> tpcMax = RootIO::TryReadParameter<double>(dir, kStampRejectionTPCMax, where, errCtx)) {
    PionRejection& rejection = selection.producer.rejection.emplace();
    rejection.hadrons = {*tpcMax, Detail::RequireFact<double>(dir, kStampRejectionTOFMax, where, writer, errCtx)};
    if (const std::optional<double> min = RootIO::TryReadParameter<double>(dir, kStampElectronTPCMin, where, errCtx))
      rejection.electronTPC = AnalysisStructures::Range{*min, Detail::RequireFact<double>(dir, kStampElectronTPCMax, where, writer, errCtx)};
  }
  return selection;
}

// The provenance key of an input's train configuration, for the role of the input it describes.
inline std::string ProvenanceKey(std::string_view role) { return std::format("train_config_{}", role); }

// For the provenance: per record, its train and data file as recorded, and the wagon, name and options of the device
// read, as one JSON text; "none" when the input has no train configuration. The record file is the archive of the rest.
// Documentation, so it never throws.
inline std::string Describe(const std::vector<Device>& devices)
{
  if (devices.empty()) {
    return "none";
  }
  rapidjson::Document out(rapidjson::kArrayType);
  auto& allocator = out.GetAllocator();
  for (const auto& device : devices) {
    rapidjson::Value entry(rapidjson::kObjectType);
    entry.AddMember("record", rapidjson::Value(device.record->jsonPath.c_str(), allocator), allocator);
    for (const char* key : {"hyperloop", "data_file"}) {
      if (const rapidjson::Value* member = JsonConfig::OptionalMember(device.record->doc, key))
        entry.AddMember(rapidjson::StringRef(key), rapidjson::Value(*member, allocator), allocator);
    }
    entry.AddMember("wagon", rapidjson::Value(device.wagonId.c_str(), allocator), allocator);
    entry.AddMember("device", rapidjson::Value(device.name.c_str(), allocator), allocator);
    entry.AddMember("options", rapidjson::Value(*device.options, allocator), allocator);
    out.PushBack(entry, allocator);
  }
  return JsonConfig::Serialize(out);
}
} // namespace TrainConfig
