#pragma once

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <exception>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A deliberately small logger: levels, one line format, and - the reason it exists -
// a count of the warnings of the run, printed once at the end.
//
// The chain has checks that throw and diagnostics that must not (see CLAUDE.md,
// "Checks versus documentation"). A diagnostic that only scrolls past in a log of a
// million bytes is as good as silent; the summary is what brings it back in front of
// whoever reads the end of the log. That is the whole feature. Nothing here is
// asynchronous, rotates files or has more than one destination, and the code is
// single-threaded, so none of it is thread-safe.
//
// INFO and DEBUG go to stdout, WARN and ERROR to stderr. runAnalysis.sh merges the
// two with `2>&1 | tee`, so the log file still holds everything, in order.
//
// The format string is a std::format_string, checked against the arguments when the code
// is compiled, by Cling as by the compiler (ROOT 6.40, 5 December 2026): a {:g} on an
// integer does not build. Text that is not a literal goes in as an argument:
// Logger::Warn("{}", message), and a string that is not a constant expression is refused
// as the format string anyway.
//
// Not a replacement for throwing: a failed check still throws, with its message.
namespace Logger
{

enum class Level { Debug = 0,
                   Info = 1,
                   Warn = 2,
                   Error = 3 };

namespace Detail
{

struct State {
  Level threshold{Level::Info};
  // Off by default: with it on every line looks different from run to run, and two logs
  // can no longer be compared as they are. Worth turning on for a long run.
  bool timestamps{false};
  // Distinct warnings in the order first seen, with how often each occurred. The same
  // warning inside a loop over bins would otherwise fill the summary with copies.
  std::vector<std::pair<std::string, std::size_t>> warnings;
  std::map<std::string, std::size_t> warningIndex;
  std::size_t totalWarnings{0};
  std::size_t totalErrors{0};
};

// Function-local static: one instance however the header is loaded.
inline State& GetState()
{
  static State state;
  return state;
}

constexpr std::size_t kMaxDistinctWarnings = 500;

inline const char* Name(Level level)
{
  switch (level) {
    case Level::Debug:
      return "DEBUG";
    case Level::Info:
      return "INFO";
    case Level::Warn:
      return "WARNING";
    case Level::Error:
      return "ERROR";
  }
  return "?";
}

inline std::string Timestamp()
{
  // strftime, for the reason at RunEnvironment::TimestampNow.
  const std::time_t now = std::time(nullptr);
  char buffer[16];
  std::strftime(buffer, sizeof(buffer), "%H:%M:%S", std::localtime(&now));
  return buffer;
}

// Adds 'count' occurrences of one distinct warning: from Emit, and from the summaries of other processes read back
// (AddSummaryFrom). The total is kept apart, since past kMaxDistinctWarnings a warning is counted but not listed.
inline void CountDistinctWarning(const std::string& message, std::size_t count)
{
  State& state = GetState();
  if (auto it = state.warningIndex.find(message); it != state.warningIndex.end()) {
    state.warnings[it->second].second += count;
  } else if (state.warnings.size() < kMaxDistinctWarnings) {
    state.warningIndex[message] = state.warnings.size();
    state.warnings.emplace_back(message, count);
  }
}

inline void Emit(Level level, const std::string& message)
{
  State& state = GetState();

  if (level == Level::Warn) {
    state.totalWarnings++;
    CountDistinctWarning(message, 1);
  } else if (level == Level::Error) {
    state.totalErrors++;
  }

  if (level < state.threshold)
    return;

  std::ostream& out = (level >= Level::Warn) ? std::cerr : std::cout;
  const std::string prefix = state.timestamps ? std::format("{} [{}] ", Timestamp(), Name(level))
                                              : std::format("[{}] ", Name(level));
  out << prefix << message << std::endl;
}

} // namespace Detail

// Messages below the threshold are not printed, but WARN and ERROR are still counted:
// silencing the output must not hide from the summary that something was said.
inline void SetLevel(Level level) { Detail::GetState().threshold = level; }
inline void SetTimestamps(bool enabled) { Detail::GetState().timestamps = enabled; }

template <class... Args>
void Debug(std::format_string<Args...> fmt, Args&&... args)
{
  Detail::Emit(Level::Debug, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
void Info(std::format_string<Args...> fmt, Args&&... args)
{
  Detail::Emit(Level::Info, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
void Warn(std::format_string<Args...> fmt, Args&&... args)
{
  Detail::Emit(Level::Warn, std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
void Error(std::format_string<Args...> fmt, Args&&... args)
{
  Detail::Emit(Level::Error, std::format(fmt, std::forward<Args>(args)...));
}

// A list in a message, "a, b, c": what a message names when it says what it expected or what it tried, whether
// the message is logged or thrown. Each item as {} formats it.
template <std::ranges::input_range R>
std::string Join(R&& items, std::string_view separator = ", ")
{
  std::string joined;
  bool first = true;
  for (auto&& item : items) {
    if (!first)
      joined += separator;
    joined += std::format("{}", item);
    first = false;
  }
  return joined;
}

inline std::size_t WarningCount() { return Detail::GetState().totalWarnings; }
inline std::size_t ErrorCount() { return Detail::GetState().totalErrors; }

// Prints what was warned about during the run, once per distinct message, with its
// count. Whatever the threshold, and only when there is something to say: a run
// without warnings prints one line saying so, so that its absence in a log cannot be
// mistaken for a summary that was never reached. To stdout for the chain, the last
// thing in its log before the verdict; a program whose standard output is a document
// (the plot command) gives std::cerr, where its warning lines already go.
inline void PrintSummary(std::ostream& out = std::cout)
{
  const Detail::State& state = Detail::GetState();
  out << "------------------------------------------------------" << std::endl;
  if (state.totalWarnings == 0 && state.totalErrors == 0) {
    out << "[SUMMARY] No warnings." << std::endl;
    out << "------------------------------------------------------" << std::endl;
    return;
  }
  std::string header = std::format("[SUMMARY] {} warning(s), {} error(s) logged", state.totalWarnings, state.totalErrors);
  if (state.totalWarnings > 0)
    header += std::format(", {} distinct warning(s):", state.warnings.size());
  out << header << std::endl;
  for (const auto& [message, count] : state.warnings) {
    const std::string marker = count > 1 ? std::format("(x{}) ", count) : std::string("      ");
    out << std::format("  {}{}", marker, message) << std::endl;
  }
  if (state.totalWarnings > 0 && state.warnings.size() == Detail::kMaxDistinctWarnings)
    out << "  ... further distinct warnings were counted but not listed." << std::endl;
  out << "------------------------------------------------------" << std::endl;
}

// The summary as data, for the run of several processes (runAnalysis.sh -j): "errors<TAB>n", "warnings<TAB>n", then
// "count<TAB>message" per distinct warning, a newline inside a message written as a space. Read back by
// AddSummaryFrom, so that this format is written and read here only.
inline void WriteSummaryTo(const std::string& path)
{
  const Detail::State& state = Detail::GetState();
  std::ofstream out(path, std::ios::trunc);
  out << "errors\t" << state.totalErrors << "\nwarnings\t" << state.totalWarnings << "\n";
  for (auto [message, count] : state.warnings) {
    std::ranges::replace(message, '\n', ' ');
    out << count << '\t' << message << '\n';
  }
  out.close();
  if (!out)
    throw std::runtime_error(std::format("[FATAL] Logger: cannot write the summary of the warnings to '{}'", path));
}

// Adds a summary written by WriteSummaryTo to this process's counts; PrintSummary then prints them together. False
// when the file cannot be read.
inline bool AddSummaryFrom(const std::string& path)
{
  std::ifstream in(path);
  if (!in)
    return false;
  Detail::State& state = Detail::GetState();
  std::string line;
  for (int lineNumber = 1; std::getline(in, line); ++lineNumber) {
    const std::size_t tab = line.find('\t');
    const std::string key = line.substr(0, tab);
    const std::string rest = tab == std::string::npos ? "" : line.substr(tab + 1);
    std::size_t number = 0;
    try {
      number = std::stoul(key == "errors" || key == "warnings" ? rest : key);
    } catch (const std::exception&) {
      throw std::runtime_error(std::format("[FATAL] Logger: '{}' line {} is not a summary line: '{}'", path, lineNumber, line));
    }
    if (key == "errors")
      state.totalErrors += number;
    else if (key == "warnings")
      state.totalWarnings += number;
    else
      Detail::CountDistinctWarning(rest, number);
  }
  return true;
}

} // namespace Logger
