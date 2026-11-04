#pragma once

#include "BinningUtils.h"
#include "IONames.h"
#include "Logger.h"
#include "OpenRecord.h"
#include "RunEnvironment.h"

#include "TDirectory.h"
#include "TKey.h"
#include "TNamed.h"
#include "TParameter.h"
#include "TFile.h"
#include "TH1.h"
#include "TTree.h"

#include <concepts>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <span>
#include <string_view>
#include <vector>
#include <type_traits>
#include <utility>

namespace RootIO
{
// Anything these helpers can read out of a TDirectory: histograms, THnSparse,
// canvases. Not narrowed to TH1 on purpose - THnSparse is not one.
template <typename T>
concept RootObject = std::derived_from<T, TObject>;

// A directory on disk and its parents, created if missing: TFile::Open and SaveAs do not create them.
inline void CreateDirectoriesOrThrow(const std::filesystem::path& dir, std::string_view errCtx)
{
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec)
    throw std::runtime_error(std::format("[FATAL] {}: cannot create the directory '{}': {}", errCtx, dir.string(), ec.message()));
}

namespace Detail
{
inline std::unique_ptr<TFile> OpenChecked(const std::string& path, const char* mode, std::string_view errCtx)
{
  std::unique_ptr<TFile> f(TFile::Open(path.c_str(), mode));
  if (!f || f->IsZombie())
    throw std::runtime_error(std::format("[FATAL] {}: Cannot open '{}'", errCtx, path));
  // A file a run did not close, because it was interrupted while writing it, is opened by ROOT in recovery: the keys
  // it can find are rebuilt, with a Warning and nothing else, and what was written last may be missing. On
  // 2 November 2026 a phi fit written into such a file lost h2TriggerSignal, and the run stopped one task later, on
  // the missing object. Stopped here instead, on the file that is damaged.
  if (f->TestBit(TFile::kRecovered))
    throw std::runtime_error(std::format("[FATAL] {}: '{}' was not closed properly (a run was interrupted while writing it): "
                                         "ROOT recovered what it could, and objects may be missing. Delete it and re-run the "
                                         "task that writes it, or restore it from a copy.",
                                         errCtx, path));
  return f;
}
} // namespace Detail

inline std::unique_ptr<TFile> OpenOrThrow(const std::string& path, const char* mode, std::string_view errCtx)
{
  // Every caller spells its mode in capitals; "" is TFile's default, a read.
  const std::string_view modeName(mode);
  OpenRecord::Note(path, !(modeName.empty() || modeName == "READ"), errCtx);
  // A file to be updated is checked on a read-only handle first. The UPDATE handle, closed by the throw above, would
  // write back what ROOT recovered, and the next run would find a file that looks sound. Measured on 19 November 2026
  // (ROOT 6.36.10), on a file created and never closed: kRecovered 1 on every READ open, also repeated; one UPDATE
  // open and close, and the next READ has kRecovered 0. A purity file killed mid-write stopped one run and went
  // through the next.
  // A path that cannot be checked is left to the UPDATE open below, which then fails with its own message.
  std::error_code ec;
  if (modeName == "UPDATE" && std::filesystem::exists(path, ec))
    Detail::OpenChecked(path, "READ", errCtx);
  return Detail::OpenChecked(path, mode, errCtx);
}

// Which file a directory belongs to. Without it a "missing object" message names
// the path but not the file, and a task that reads three files - data, mixed
// events, corrections - sends you to look in the wrong one.
inline std::string FileNameOf(const TDirectory* dir)
{
  if (!dir)
    return "<no directory>";
  const TFile* file = dir->GetFile();
  return file ? file->GetName() : dir->GetName();
}

template <RootObject T>
inline std::unique_ptr<T> GetUniqueOrThrow(TDirectory* dir, const std::string& objPath, std::string_view errCtx, bool detachFromFile = true)
{
  // dynamic_cast and not static_cast: Get() returns whatever is under that name, and
  // a static_cast to the wrong class yields a pointer that is not caught by the null
  // check below and blows up on first use. The name being right does not make the
  // class right - a foreign file may hold a TGraphErrors where a TH1 was expected -
  // and this turns that into the message already written here.
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] {}: no directory to read '{}' from (a null TDirectory was passed).",
                                         errCtx, objPath));
  T* obj = dynamic_cast<T*>(dir->Get(objPath.c_str()));
  if (!obj)
    throw std::runtime_error(std::format("[FATAL] {}: Missing object '{}' in '{}', or it is not a {}",
                                         errCtx, objPath, FileNameOf(dir), T::Class_Name()));

  if constexpr (std::is_base_of_v<TH1, T>) {
    if (detachFromFile)
      obj->SetDirectory(0);
  }

  return std::unique_ptr<T>(obj);
}

template <RootObject T>
inline std::unique_ptr<T> GetUniqueOrWarn(TDirectory* dir, const std::string& objPath, std::string_view warnCtx, bool detachFromFile = true)
{
  // dynamic_cast, for the reason spelled out in GetUniqueOrThrow above.
  // A null directory is not a missing object, which is what this function forgives: it is a
  // caller with nothing to read from, so it stops here as in GetUniqueOrThrow instead of
  // dereferencing it.
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] {}: no directory to read '{}' from (a null TDirectory was passed).",
                                         warnCtx, objPath));
  T* obj = dynamic_cast<T*>(dir->Get(objPath.c_str()));
  if (!obj) {
    Logger::Warn("{}: Missing object '{}' in '{}', or it is not a {}",
                 warnCtx, objPath, FileNameOf(dir), T::Class_Name());
    return nullptr;
  }

  if constexpr (std::is_base_of_v<TH1, T>) {
    if (detachFromFile)
      obj->SetDirectory(0);
  }

  return std::unique_ptr<T>(obj);
}

// ---------------------------------------------------------------------------
// Navigation inside a TFile
// ---------------------------------------------------------------------------

// The ROOT directory prefix "node1/node2/", trailing slash included: a directory as a message names it. The path
// of an object below it, as Get() takes it, is ObjectPath.
inline std::string MakeDirPath(const std::vector<std::string>& path)
{
  std::string fullPath = "";
  for (const auto& dir : path) {
    fullPath += dir;
    fullPath += '/';
  }
  return fullPath;
}

// The path of an object below those directories, "node1/node2/name", as Get() takes it.
inline std::string ObjectPath(const std::vector<std::string>& path, std::string_view name)
{
  std::string objectPath = MakeDirPath(path);
  objectPath += name;
  return objectPath;
}

// The directory at baseDir/pathNodes if it exists, or nullptr: read-only, so a missing directory is an
// answer and the caller decides what it means (a cache miss, an optional section).
inline TDirectory* FindPath(TDirectory* baseDir, const std::vector<std::string>& pathNodes)
{
  TDirectory* dir = baseDir;
  for (const auto& node : pathNodes) {
    if (!dir)
      return nullptr;
    if (!node.empty())
      dir = dir->GetDirectory(node.c_str());
  }
  return dir;
}

// The directory at baseDir/pathNodes, created where missing; never nullptr. A directory that cannot be created
// would lose whatever was to be written there, so it stops the run: the function that did both, with a flag,
// used to log and return nullptr, and each caller then threw, skipped the write or wrote into the current
// directory instead.
inline TDirectory* MakePath(TDirectory* baseDir, const std::vector<std::string>& pathNodes)
{
  if (!baseDir)
    throw std::runtime_error(std::format("[FATAL] RootIO::MakePath: no directory to create '{}' in.", MakeDirPath(pathNodes)));

  TDirectory* dir = baseDir;
  for (const auto& node : pathNodes) {
    if (node.empty())
      continue;
    // The existing directory if there is one, a new one otherwise. returnExistingDirectory finds one made earlier
    // in the same run too: ROOT 6.36 appends a new directory's key to its mother at once (InitDirectoryFile), and
    // GetKey searches that list. nullptr when the disk is full, the file is closed or read-only, or the name is
    // taken by an object that is not a directory.
    TDirectory* next = dir->mkdir(node.c_str(), "", true);
    if (!next)
      throw std::runtime_error(std::format("[FATAL] RootIO::MakePath: cannot create '{}' in '{}' of {}.",
                                           node, dir->GetPath(), FileNameOf(baseDir)));
    dir = next;
  }
  return dir;
}

// Removes a subtree, so that a task about to rewrite it does not leave the previous
// run's objects beside the new ones.
//
// A task OWNS the directory it writes. When what it produces changes - a different
// layout, an object that used to be flat and is now nested - opening the file in
// UPDATE keeps both generations and nothing says which is current. This is why the
// pair UPDATE + ClearPath is not a roundabout way of writing RECREATE: it clears
// only the owned path, so a sibling scheme or the other Extract1D/2D in the same
// file survive. That coexistence is what 'binningName' and the Extract split are
// for, and it is not currently exercised - which is a reason to keep it working, not
// evidence that it is unwanted.
//
// Delete("name;*") on the parent removes every cycle of the key, the directory and
// its contents included - the ROOT documentation is explicit about the namecycle
// form.
//
// What it does NOT do is shrink the file: the freed bytes become free segments that
// ROOT reuses for later keys, so an output rewritten on every run does not grow
// without bound, but it will not be as small as the same content written with
// RECREATE either. If one of these files ever looks disproportionate, that is why,
// and TFile::Purge or one RECREATE pass is the answer - not a change here.
inline void ClearPath(TDirectory* baseDir, const std::vector<std::string>& pathNodes)
{
  if (!baseDir || pathNodes.empty())
    return;

  // Read-only navigation is the existence test used throughout this header: if the
  // path is not there, there is nothing to clear and nothing to report.
  if (!FindPath(baseDir, pathNodes))
    return;

  // The parent must resolve, since the full path just did.
  const std::vector<std::string> parentPath(pathNodes.begin(), pathNodes.end() - 1);
  TDirectory* parent = parentPath.empty() ? baseDir : FindPath(baseDir, parentPath);

  parent->Delete(std::format("{};*", pathNodes.back()).c_str());
}

// -----------------------------------------------------------------------------
// Binning stamps: provenance for cached projections
// -----------------------------------------------------------------------------

// The names of the stamps, the same in every file that carries them (the spectra, the
// corrections, the purities, the projection caches): one spelling, here, for every writer and
// reader.
inline const std::string kStampMult{"binning_mult"};
inline const std::string kStampPtPhi{"binning_ptPhi"};
inline const std::string kStampPtAssoc{"binning_ptAssoc"};
// A binning scheme of a file: a directory that carries the multiplicity stamp.
inline bool IsSchemeDir(TDirectory* dir) { return dir && dir->Get(kStampMult.c_str()) != nullptr; }

// Records a binning inside a file as an empty TH1D whose axis IS the binning.
// Storing it as a histogram rather than as a bare array means it reads back
// through AxisEdges like any other axis, and is inspectable in a TBrowser.
inline void WriteBinningStamp(TDirectory* dir, const std::string& name, std::span<const double> edges)
{
  // A stamp not written reads back as empty, "nothing to compare": the check would be off with no word.
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] RootIO::WriteBinningStamp: no directory to write '{}' into: the "
                                         "output file is not open for writing.",
                                         name));
  if (edges.size() < 2)
    throw std::runtime_error(std::format("[FATAL] RootIO::WriteBinningStamp: '{}' into {} has {} edges: the binning was "
                                         "never resolved from the input (Resolve*Binning).",
                                         name, dir->GetPath(), edges.size()));

  TH1D stamp(name.c_str(), "binning stamp (bin edges only, contents unused)",
             BinningUtils::NBins(edges), edges.data());
  stamp.SetDirectory(0);

  dir->cd();
  stamp.Write(name.c_str(), TObject::kOverwrite);
}

namespace Detail
{
// The histogram 'name' of 'dir', detached, or null when there is none or it is not a TH1. dynamic_cast for the reason
// given at GetUniqueOrThrow: an object of the wrong class reads as absent instead of a bad pointer.
inline std::unique_ptr<TH1> GetDetachedTH1(TDirectory* dir, const std::string& name)
{
  auto* raw = dynamic_cast<TH1*>(dir->Get(name.c_str()));
  if (raw)
    raw->SetDirectory(0);
  return std::unique_ptr<TH1>(raw);
}
} // namespace Detail

// Empty vector when no stamp is present, e.g. a cache produced before stamps
// existed. That case is a warning, not an error: see RequireMatchingBinningStamp.
// Empty when the directory holds no stamp of that name (a file produced before stamps existed). A directory that
// is not there is not that case: the file holds nothing of this scheme, and that stops the run.
inline std::vector<double> ReadBinningStamp(TDirectory* dir, const std::string& name, std::string_view errCtx)
{
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] {}: no directory to read the '{}' stamp from: the file holds nothing "
                                         "of this binning scheme or section. Check 'binning_name', or re-run the task "
                                         "that produces it under this scheme.",
                                         errCtx, name));

  // A stamp that is not a histogram reads as no stamp, which RequireMatchingBinningStamp reports.
  std::unique_ptr<TH1> stamp = Detail::GetDetachedTH1(dir, name);
  return stamp ? BinningUtils::AxisEdges(stamp->GetXaxis()) : std::vector<double>{};
}

// The one comparison of a stamp: Same, Differs (with the edge that differs and both values), or NotChecked when a side
// lacks the stamp because it was produced before the stamp existed - said in 'detail', never passed over in silence.
// The Require* functions below stop on a difference and warn on a stamp missing; a plot that only draws two series
// together reports both (PlotSeries).
struct StampComparison {
  enum class Outcome { Same,
                       Differs,
                       NotChecked };
  Outcome outcome{Outcome::Same};
  std::string detail;
};

// The stamp of 'dir' against a binning in hand, called 'currentLabel' in the message.
inline StampComparison CompareBinningStamp(TDirectory* dir, const std::string& name, std::span<const double> current,
                                           std::string_view errCtx, std::string_view currentLabel = "current run")
{
  using Outcome = StampComparison::Outcome;
  const std::vector<double> stamped = ReadBinningStamp(dir, name, errCtx);
  if (stamped.empty())
    return {Outcome::NotChecked, std::format("{}: no '{}' stamp, so the binning it was produced with cannot be verified. "
                                             "Re-produce it if the input production has changed since.",
                                             errCtx, name)};
  const std::string diff = BinningUtils::Compare(stamped, current, "that file", currentLabel);
  if (!diff.empty())
    return {Outcome::Differs, std::format("{}: it was produced with a different '{}':\n{}", errCtx, name, diff)};
  return {};
}

// The same stamp of two directories produced apart (two files compared, two series drawn together): the reference's is
// the binning in hand, and a reference without it is NotChecked.
inline StampComparison CompareBinningStamps(TDirectory* reference, TDirectory* other, const std::string& name,
                                            std::string_view referenceCtx, std::string_view otherCtx)
{
  const std::vector<double> stamped = ReadBinningStamp(reference, name, referenceCtx);
  if (stamped.empty())
    return {StampComparison::Outcome::NotChecked,
            std::format("{}: no '{}' stamp, so the two binnings cannot be compared on it.", referenceCtx, name)};
  return CompareBinningStamp(other, name, stamped, otherCtx, referenceCtx);
}

namespace Detail
{
inline void Enforce(const StampComparison& c)
{
  if (c.outcome == StampComparison::Outcome::NotChecked)
    Logger::Warn("{}", c.detail);
  else if (c.outcome == StampComparison::Outcome::Differs)
    throw std::runtime_error(std::format("[FATAL] {}The two do not describe the same intervals: re-run the task that "
                                         "produced it with this binning.",
                                         c.detail));
}
} // namespace Detail

// Was the file this directory belongs to produced with the binning of the run reading it? Used for the
// corrections, the purities and the files ComparisonTask divides, so the messages name none of them and
// errCtx says which. The objects are named by interval, so a mismatch would also show up as a missing object; the
// stamp stops the run earlier and better, before anything is read, with the edge that differs and both
// values, where a missing object says only what was expected.
inline void RequireMatchingBinningStamp(TDirectory* dir, const std::string& name, std::span<const double> current,
                                        std::string_view errCtx)
{
  Detail::Enforce(CompareBinningStamp(dir, name, current, errCtx));
}

// The same stamp of two directories produced apart, as ComparisonTask needs it: a difference stops, a stamp missing
// on either side is warned.
inline void RequireSameOptionalStamp(TDirectory* reference, TDirectory* other, const std::string& name,
                                     std::string_view referenceCtx, std::string_view otherCtx)
{
  Detail::Enforce(CompareBinningStamps(reference, other, name, referenceCtx, otherCtx));
}

// A list of values that is not a binning: they need not be ordered, and one value is a list, so it cannot be a stamp
// with real edges. One bin per value, its content the value, on a counter axis that nothing divides by. A TH1D and not a
// TVectorD so that Macros/CompareRootFiles compares it. Read back by ReadValueList: absent (a file written before the
// list existed) is nullopt, not an empty list, which the writer never produces.
inline void WriteValueList(TDirectory* dir, const std::string& name, std::span<const double> values)
{
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] RootIO::WriteValueList: no directory to write '{}' into.", name));
  TH1D list(name.c_str(), "value list: the bin contents are the values, the axis is unused", static_cast<int>(values.size()), 0.,
            static_cast<double>(values.size()));
  list.SetDirectory(0);
  for (std::size_t i = 0; i < values.size(); ++i)
    list.SetBinContent(static_cast<int>(i) + 1, values[i]);
  dir->WriteTObject(&list, name.c_str(), "Overwrite");
}

inline std::optional<std::vector<double>> ReadValueList(TDirectory* dir, const std::string& name, std::string_view errCtx)
{
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] {}: no directory to read the '{}' list from: the file holds nothing of "
                                         "this binning scheme or section.",
                                         errCtx, name));
  std::unique_ptr<TH1> list = Detail::GetDetachedTH1(dir, name);
  if (!list)
    return std::nullopt;
  std::vector<double> values;
  for (int bin = 1; bin <= list->GetNbinsX(); ++bin)
    values.push_back(list->GetBinContent(bin));
  return values;
}

// What a file holds that a reader must find without parsing names (IONames::kCorrectionParticles...): a table of
// strings, given and returned column by column, all of one length. A detached TTree filled in memory and written like
// a histogram, the shape of FitQualityRecorder's table, which Macros/CompareRootFiles compares branch by branch. An
// empty table is written as such: it says "none", where an absent one says "written before the table existed". Read
// back by ReadStringTable: absent is nullopt; another class, or other columns, stop.
inline void WriteStringTable(TDirectory* dir, const IONames::StringTable& table, const std::vector<std::vector<std::string>>& columns)
{
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] RootIO::WriteStringTable: no directory to write '{}' into.", table.name));
  if (columns.size() != table.columns.size() || std::ranges::any_of(columns, [&](const auto& c) { return c.size() != columns.front().size(); }))
    throw std::runtime_error(std::format("[FATAL] RootIO::WriteStringTable: '{}' takes {} columns of one length ({}).", table.name,
                                         table.columns.size(), Logger::Join(table.columns, ", ")));
  TTree tree(table.name.c_str(), std::format("{}: one row per entry", table.name).c_str());
  tree.SetDirectory(0);
  std::vector<std::string> row(columns.size());
  for (std::size_t c = 0; c < columns.size(); ++c)
    tree.Branch(table.columns[c].c_str(), &row[c]);
  for (std::size_t entry = 0; entry < columns.front().size(); ++entry) {
    for (std::size_t c = 0; c < columns.size(); ++c)
      row[c] = columns[c][entry];
    tree.Fill();
  }
  dir->WriteTObject(&tree, table.name.c_str(), "Overwrite");
}

inline std::optional<std::vector<std::vector<std::string>>> ReadStringTable(TDirectory* dir, const IONames::StringTable& table)
{
  if (!dir)
    throw std::runtime_error(std::format("[FATAL] RootIO::ReadStringTable: no directory to read '{}' from.", table.name));
  std::unique_ptr<TObject> object(dir->Get(table.name.c_str()));
  if (!object)
    return std::nullopt;
  auto* tree = dynamic_cast<TTree*>(object.get());
  if (!tree)
    throw std::runtime_error(std::format("[FATAL] RootIO::ReadStringTable: '{}' in '{}' is a {}, not the table it should be.", table.name,
                                         FileNameOf(dir), object->ClassName()));
  if (tree->GetListOfBranches()->GetEntries() != static_cast<int>(table.columns.size()))
    throw std::runtime_error(std::format("[FATAL] RootIO::ReadStringTable: '{}' in '{}' has {} columns, {} expected ({}).", table.name,
                                         FileNameOf(dir), tree->GetListOfBranches()->GetEntries(), table.columns.size(),
                                         Logger::Join(table.columns, ", ")));
  std::vector<std::string*> values(table.columns.size(), nullptr);
  for (std::size_t c = 0; c < table.columns.size(); ++c) {
    if (!tree->GetBranch(table.columns[c].c_str()))
      throw std::runtime_error(std::format("[FATAL] RootIO::ReadStringTable: '{}' in '{}' has no column '{}'.", table.name, FileNameOf(dir),
                                           table.columns[c]));
    tree->SetBranchAddress(table.columns[c].c_str(), &values[c]);
  }
  std::vector<std::vector<std::string>> columns(table.columns.size());
  for (Long64_t entry = 0; entry < tree->GetEntries(); ++entry) {
    tree->GetEntry(entry);
    for (std::size_t c = 0; c < values.size(); ++c)
      columns[c].push_back(*values[c]);
  }
  tree->ResetBranchAddresses();
  for (std::string* value : values)
    delete value;
  return columns;
}


// ---------------------------------------------------------------------------
// Provenance: what produced this file
// ---------------------------------------------------------------------------
// Unlike the binning stamps above, this is documentation and never a check. A
// path that moved is not a reason to stop a run, and the stamps already refuse
// the mismatches that would actually corrupt a result.
//
// What goes in is the merged configuration block, serialised: not a hand-picked
// list of facts, which would silently stop covering the keys added after it was
// written. The configuration on disk describes the NEXT run; this describes THIS
// file, and travels with it - to a colleague, to CCDB - where the JSON does not.
//
// One TNamed per entry so that it reads in a TBrowser, or with "rootls -l",
// without any code, and so that adding an entry breaks nobody.

// Where the provenance is: a directory below 'owner' - usually the file's binning_name; ""
// for the top of the file - named the same in every file the framework writes. These functions
// find it themselves, and decide whether it is created (writing) or only looked up (reading),
// so that no caller spells either. A file that keeps several records side by side
// (comparison_task: one per input, next to its own) qualifies them with 'record'.
// A typed fact one task writes for another to read (CLAUDE.md, Conventions): TParameter<bool> for a yes/no fact,
// TParameter<double> for a number that is one per production, not per cell, TParameter<int> for an enum with fixed
// values (AnalysisStructures::TOFInPID). In 'dir', under 'name'.
template <class T>
void WriteParameter(TDirectory* dir, const std::string& name, T value)
{
  dir->cd();
  TParameter<T>(name.c_str(), value).Write(nullptr, TObject::kOverwrite);
}

// The value of the TParameter<T> 'name' in 'dir'; nullopt when 'dir' is null or holds nothing of that name (a file
// written before the fact existed, or without what it is read from). An object of another class under the name stops
// the run. 'where' names the file in the message.
template <class T>
std::optional<T> TryReadParameter(TDirectory* dir, const std::string& name, std::string_view where, std::string_view errCtx)
{
  if (!dir)
    return std::nullopt;
  std::unique_ptr<TObject> object(dir->Get(name.c_str()));
  if (!object)
    return std::nullopt;
  const auto* fact = dynamic_cast<const TParameter<T>*>(object.get());
  if (!fact) {
    throw std::runtime_error(std::format("[FATAL] {}: '{}' in {} is a {}, not a {}.", errCtx, name, where,
                                         object->ClassName(), TParameter<T>::Class_Name()));
  }
  return fact->GetVal();
}

namespace Detail
{
inline const std::string kProvenanceDir{"Provenance"};

inline std::string ProvenanceDirName(std::string_view record)
{
  return record.empty() ? kProvenanceDir : std::format("{}_{}", kProvenanceDir, record);
}
} // namespace Detail

// What every task records before anything of its own: when, its whole merged configuration block (so a key
// added to the JSON tomorrow is recorded without touching the task), and the facts about the run itself.
// 'configBlock' is that block already serialised (JsonConfig::Serialize), so that RootIO, which writes files,
// does not depend on the format of the configuration. Documentation, not a check: see WriteProvenance.
inline const std::string kProvenanceProducedAt{"produced_at"};
inline std::map<std::string, std::string> StartProvenance(std::string configBlock)
{
  std::map<std::string, std::string> facts = RunEnvironment::Facts();
  facts[kProvenanceProducedAt] = RunEnvironment::TimestampNow();
  facts["config_block"] = std::move(configBlock);
  return facts;
}

inline void WriteProvenance(TDirectory* base, const std::string& owner, const std::map<std::string, std::string>& facts,
                            std::string_view record = {})
{
  // MakePath throws if the directory cannot be created: that is the output file failing, and the results
  // written beside the provenance are lost with it. "Provenance never throws" is about the facts recorded.
  MakePath(base, {owner, Detail::ProvenanceDirName(record)})->cd();
  for (const auto& [key, value] : facts) {
    TNamed entry(key.c_str(), value.c_str());
    entry.Write(key.c_str(), TObject::kOverwrite);
  }
}

inline std::map<std::string, std::string> ReadProvenance(TDirectory* base, const std::string& owner)
{
  std::map<std::string, std::string> facts;
  TDirectory* dir = FindPath(base, {owner, Detail::kProvenanceDir});
  if (!dir || !dir->GetListOfKeys())
    return facts;

  for (TObject* keyObj : *dir->GetListOfKeys()) {
    auto* key = static_cast<TKey*>(keyObj);
    // Entries are TNamed exactly. A subdirectory is a TNamed too, and reading it here would
    // record it as a fact and delete a directory its file still owns.
    if (std::string(key->GetClassName()) != "TNamed")
      continue;
    std::unique_ptr<TNamed> entry(dynamic_cast<TNamed*>(key->ReadObj()));
    if (entry)
      facts[entry->GetName()] = entry->GetTitle();
  }
  return facts;
}

// The provenance of an input, copied next to a result made from it (ComparisonTask, the plots). An input may
// legitimately carry none - a file this framework did not write, or one produced before the records existed - and
// then the reason is written instead of an empty directory, which would read as "something failed while writing
// this"; the file name goes in because it is the only thing that identifies such an input. Never throws on the facts.
inline void CopyProvenance(TDirectory* src, const std::string& srcOwner, TDirectory* dest, const std::string& destOwner,
                           std::string_view record, const std::string& fileLabel)
{
  std::map<std::string, std::string> facts = src ? ReadProvenance(src, srcOwner) : std::map<std::string, std::string>{};
  if (facts.empty())
    facts["no_provenance"] = std::format("'{}' carries no provenance for '{}': either it was not produced by this framework, "
                                         "or it predates the provenance records.",
                                         fileLabel, srcOwner);
  WriteProvenance(dest, destOwner, facts, record);
}

// For the task consuming the file. The serialised configuration is one long line,
// so it is announced rather than printed: it is there to be diffed, not read in a
// log.
inline void PrintProvenance(TDirectory* base, const std::string& owner, std::string_view fileLabel)
{
  const std::map<std::string, std::string> facts = ReadProvenance(base, owner);
  if (facts.empty()) {
    Logger::Info("{}: no provenance recorded (written before it existed).", fileLabel);
    return;
  }

  Logger::Info("{} was produced by:", fileLabel);
  for (const auto& [key, value] : facts) {
    // The serialised blocks are one long line each: announced, not printed. They
    // are there to be diffed against another file, not read in a log.
    if (value.size() > 120)
      Logger::Info("         {} = <{} chars, read it from the file>", key, value.size());
    else
      Logger::Info("         {} = {}", key, value);
  }
}

// -----------------------------------------------------------------------------
// Files for the CCDB
// -----------------------------------------------------------------------------

// A file for the CCDB holds its object at the top, named "ccdb_object": the name the uploader passes to o2-ccdb-upload
// (-k) and the one CCDB itself gives every object (CcdbApi::CCDBOBJECT_ENTRY), which the O2Physics task reads. Given
// here, where the file is written, so no writer spells it. Next to it, in Provenance/, the provenance of the task
// that made it: the uploader takes the object's CCDB metadata from there, so they describe this very object, written
// at the same moment, and not whatever the task's main file holds by then. o2-ccdb-upload sends only the key it is
// given, so the provenance stays on disk.
inline void WriteCcdbFile(const std::string& path, TNamed* object, const std::map<std::string, std::string>& provenance,
                          std::string_view errCtx)
{
  std::unique_ptr<TFile> file = OpenOrThrow(path, "RECREATE", errCtx);
  object->SetName("ccdb_object");
  file->WriteTObject(object, nullptr, "Overwrite");
  WriteProvenance(file.get(), "", provenance);
  file->Close();
}

} // namespace RootIO
