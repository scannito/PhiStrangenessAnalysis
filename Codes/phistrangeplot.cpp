#include "Logger.h"
#include "PlotDesigns.h"
#include "PlotSummaries.h"

#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <string_view>

// The plots command:
//   phistrangeplot summaries <file.root> [--out <dir>] [--scheme <binning_name>] [--section <section>]
//     the summaries a task draws, redrawn from a file it wrote, with no task and no configuration (which task wrote the
//     file, and what it holds, are read from it); they go to <dir>/<file stem>_<scheme>[_<section>]/
//     (PlotSummaries::Save).
// Exit codes: 0 done, 1 refused or failed, 2 wrong use, 3 not in the files (a scheme, a section, a record, an object).
namespace
{
int Usage()
{
  Logger::Error("phistrangeplot: wrong use. usage: phistrangeplot summaries <file.root> [--out <dir>] [--scheme <binning_name>] [--section <section>]");
  return 2;
}

// The options after the positional arguments, each "--name value", from those 'options' lists; false on a wrong one.
bool ReadOptions(int argc, char* argv[], int first, std::map<std::string, std::string>& options)
{
  for (int i = first; i < argc; i += 2) {
    if (i + 1 >= argc || !options.contains(argv[i]))
      return false;
    options[argv[i]] = argv[i + 1];
  }
  return true;
}

// The file of Codes/ (a header, or this one) changed after this binary was built, if any: the binary would draw with
// code the tree no longer holds and record the tree's commit and fingerprint (RunEnvironment::Facts) as if it did not.
// CMake rebuilds it when any of them changes (CMakeLists.txt), so after a build this is empty. Not checked, with a
// warning, when the binary was found through PATH and argv[0] does not say where it is, or when the Codes/ it was built
// from cannot be read (the tree moved, or __FILE__ was relative: CMake gives it absolute).
std::string Stale(const char* argv0)
{
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path self(argv0);
  const fs::file_time_type built = fs::last_write_time(self, ec);
  if (!self.has_parent_path() || ec) {
    Logger::Warn("phistrangeplot: where '{}' is cannot be told; not checked against Codes/ for a rebuild.", argv0);
    return "";
  }
  const fs::path source = fs::absolute(__FILE__, ec);
  fs::directory_iterator codesFiles(source.parent_path(), ec);
  if (ec) {
    Logger::Warn("phistrangeplot: '{}', which this binary was built from, cannot be read; not checked for a rebuild.", source.parent_path().string());
    return "";
  }
  for (const fs::directory_entry& entry : codesFiles)
    if ((entry.path().extension() == ".h" || entry.path() == source) && entry.last_write_time(ec) > built)
      return entry.path().filename().string();
  return "";
}
} // namespace

int main(int argc, char* argv[])
{
  if (argc < 2)
    return Usage();
  if (const std::string changed = Stale(argv[0]); !changed.empty()) {
    Logger::Error("[FATAL] phistrangeplot: Codes/{} changed after this binary was built; rebuild it: cmake --build build --target phistrangeplot", changed);
    return 1;
  }
  const std::string_view verb = argv[1];
  // The command line, as the recipe of what it writes
  std::string recipe = "phistrangeplot";
  for (int i = 1; i < argc; ++i)
    recipe += std::format(" {}", argv[i]);

  if (verb == "summaries" && argc >= 3) {
    std::map<std::string, std::string> options{{"--out", "summaries"}, {"--scheme", ""}, {"--section", ""}};
    if (!ReadOptions(argc, argv, 3, options))
      return Usage();
    const std::string fileName = argv[2];
    return PlotDesigns::Run([&] {
      CanvasManager canvases;
      const PlotSeries::Where where = PlotSummaries::OfFile(canvases, fileName, {options["--scheme"], options["--section"]});
      PlotSummaries::Save(canvases, fileName, where, options["--out"], recipe);
    });
  }
  return Usage();
}
