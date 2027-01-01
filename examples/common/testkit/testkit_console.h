// Shared console of the device libraries, rules console/v1 (K01 to K19). README.md of this folder says how to use it.
// No framework header, no heap, no exceptions. One task owns the console and the bus.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string_view>
#include <type_traits>

// Sizes that a library can raise in its build flags.
#ifndef TESTKIT_OUT_BYTES
#define TESTKIT_OUT_BYTES 2048  // output that waits for the port
#endif
#ifndef TESTKIT_END_KEYS
#define TESTKIT_END_KEYS 128  // own keys of one end, as they stand in the record
#endif

namespace testkit {

class Call;
class Console;

constexpr size_t LINE_BYTES = 224;
constexpr size_t RECORD_BYTES = 512;
constexpr size_t MAX_ARGS = 8;
constexpr uint32_t DAY_MS = 86400000;
constexpr size_t END_BYTES = TESTKIT_END_KEYS + 200;  // longest end line in the buffer
static_assert(TESTKIT_OUT_BYTES >= 2048, "K14 asks for 2048 bytes");
static_assert(TESTKIT_END_KEYS >= 64 && TESTKIT_END_KEYS <= 216, "an end has at most 460 bytes (K11)");

// ---------------------------------------------------------------- numbers (K03)
constexpr bool readInteger(std::string_view text, int64_t low, int64_t high, int64_t& value) {
  const bool negative = !text.empty() && text[0] == '-';
  if (negative && low >= 0) return false;
  if (negative) text.remove_prefix(1);
  const bool hex = !negative && text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
  if (hex) text.remove_prefix(2);
  if (text.empty()) return false;
  const int base = hex ? 16 : 10;
  int64_t sum = 0;
  for (const char c : text) {
    const int digit = c >= '0' && c <= '9'          ? c - '0'
                      : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                    : -1;
    if (digit < 0 || sum > (INT64_MAX - digit) / base) return false;
    sum = sum * base + digit;
  }
  if (negative) sum = -sum;
  if (sum < low || sum > high) return false;
  value = sum;
  return true;
}
/// The value counts steps of the last place: 25.5 with 3 decimals is 25500.
constexpr bool readFraction(std::string_view text, int64_t low, int64_t high, unsigned decimals, int64_t& value) {
  const bool negative = !text.empty() && text[0] == '-';
  if (negative && low >= 0) return false;
  if (negative) text.remove_prefix(1);
  const size_t point = text.find('.');
  const std::string_view whole = text.substr(0, point);
  const std::string_view part = point == std::string_view::npos ? std::string_view() : text.substr(point + 1);
  if (whole.empty() || part.size() > decimals || (part.empty() && point != std::string_view::npos)) return false;
  int64_t sum = 0;
  for (size_t i = 0; i < whole.size() + decimals; ++i) {
    const char c = i < whole.size() ? whole[i] : i - whole.size() < part.size() ? part[i - whole.size()] : '0';
    if (c < '0' || c > '9' || sum > (INT64_MAX - 9) / 10) return false;
    sum = sum * 10 + (c - '0');
  }
  if (negative) sum = -sum;
  if (sum < low || sum > high) return false;
  value = sum;
  return true;
}
/// Number of bytes. 0 if the text is not pairs of hex digits or has more bytes than size. out may be nullptr.
constexpr size_t readHex(std::string_view text, uint8_t* out, size_t size) {
  if (text.empty() || text.size() % 2 || text.size() / 2 > size) return 0;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (digit < 0) return 0;
    if (out) out[i / 2] = static_cast<uint8_t>(i % 2 ? out[i / 2] | digit : digit << 4);
  }
  return text.size() / 2;
}
constexpr bool readSwitch(std::string_view text, bool& value) {
  value = text == "on" || text == "1";
  return value || text == "off" || text == "0";
}
/// The only reader that takes an exponent, for coefficients.
bool readFloat(std::string_view text, float& value);
/// As zlib.crc32, start with 0.
uint32_t crc32(uint32_t crc, std::string_view data);

// ---------------------------------------------------------------- what a command says
/// Answer of the driver. The pointers must stay valid, so use constant texts.
struct Result {
  const char* name = "OK";
  int32_t number = 0;  // below 0: a word of the console, people see "-"
  int32_t detail = 0;
  const char* text = "";
  bool ok() const { return std::string_view(name) == "OK"; }
};
enum class Effect : uint8_t { None, Unknown, Changed };
enum class Class : uint8_t { Cached, Read, Clears, Setting, Load, Bus, Stored, Address, Permanent };
constexpr bool needsConfirm(Class c) { return c >= Class::Load; }

/// How people see a value: "  temp: 21.500 C".
struct Show {
  const char* label = nullptr;  // nullptr: the key
  uint8_t decimals = 0;
  const char* unit = "";
};
constexpr Show named(const char* label, uint8_t decimals = 0, const char* unit = "") { return {label, decimals, unit}; }
/// "  1: 21.500 C", the number of the row.
constexpr Show numbered(uint8_t decimals = 0, const char* unit = "") { return {"#", decimals, unit}; }
/// "  21.500 C"
constexpr Show plain(uint8_t decimals = 0, const char* unit = "") { return {"", decimals, unit}; }

// ---------------------------------------------------------------- table (K01)
using Function = Result (*)(Call&);

/// One form of a command. args is the help text and the check in one, see README.md.
struct Row {
  enum class Builtin : uint8_t { None, Help, Version, Status, Result, Cancel, Color };

  const char* name;
  const char* args;
  const char* group;
  const char* text;
  Function run;
  const char* aliases = "";
  const char* sample = "";
  const char* effect = "";
  const char* steps = "";
  Class cls;
  Builtin builtin = Builtin::None;
  bool isOff = false;

  constexpr Row(const char* name_, const char* args_, Class cls_, const char* group_, const char* text_, Function run_)
      : name(name_), args(args_), group(group_), text(text_), run(run_), cls(cls_) {}
  /// A row needs a function. The table check cannot ask for it: with -fsanitize=undefined GCC compares no function with nullptr.
  Row(const char*, const char*, Class, const char*, const char*, decltype(nullptr)) = delete;
  constexpr Row(Builtin builtin_, const char* name_, const char* args_, const char* text_, Function run_ = nullptr)
      : name(name_), args(args_), group("console"), text(text_), run(run_), cls(Class::Cached), builtin(builtin_) {}

  /// Other names, with commas.
  constexpr Row alias(const char* names) const { return with(&Row::aliases, names); }
  /// A whole line that works.
  constexpr Row example(const char* line) const { return with(&Row::sample, line); }
  /// What "confirm" lets happen. Needed for load, bus, stored, address.
  constexpr Row change(const char* what) const { return with(&Row::effect, what); }
  /// Moves these running jobs on by hand (names, with commas).
  constexpr Row step(const char* jobs) const { return with(&Row::steps, jobs); }
  /// Only takes a load away: never asks, and ends a running job first.
  constexpr Row off() const {
    Row row = *this;
    row.isOff = true;
    return row;
  }

 private:
  constexpr Row with(const char* Row::* field, const char* value) const {
    Row row = *this;
    row.*field = value;
    return row;
  }
};

// Rows that every console has.
constexpr Row HELP(Row::Builtin::Help, "help", "[group|command]", "List commands or explain one");
constexpr Row VERSION(Row::Builtin::Version, "version", "", "Library, commit, framework, board");
constexpr Row RESULT(Row::Builtin::Result, "result", "", "End of the last command that was not cached");
constexpr Row CANCEL(Row::Builtin::Cancel, "cancel", "", "Stop the running job");
constexpr Row COLOR(Row::Builtin::Color, "color", "<on|off>", "Colour of the text for people");
/// show writes the last known state of the driver, the console adds the running job.
constexpr Row STATUS(Function show) { return {Row::Builtin::Status, "status", "", "Last known state of driver and job", show}; }

/// Reading of rows and typed lines, also at compile time.
namespace detail {

constexpr bool blank(char c) { return c == ' ' || c == '\t'; }
constexpr std::string_view trim(std::string_view text) {
  while (!text.empty() && blank(text.front())) text.remove_prefix(1);
  while (!text.empty() && blank(text.back())) text.remove_suffix(1);
  return text;
}
/// Takes the first word off the text.
constexpr std::string_view word(std::string_view& text) {
  text = trim(text);
  size_t end = 0;
  while (end < text.size() && !blank(text[end])) ++end;
  const std::string_view found = text.substr(0, end);
  text.remove_prefix(end);
  return found;
}
/// Takes the text up to the separator off the text.
constexpr std::string_view cut(std::string_view& text, char separator) {
  const size_t end = text.find(separator);
  const std::string_view piece = text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  return piece;
}
/// Place of the name in the list, or -1.
constexpr int place(std::string_view list, char separator, std::string_view name) {
  for (int i = 0; !list.empty(); ++i) {
    if (cut(list, separator) == name) return i;
  }
  return -1;
}
constexpr bool isLower(std::string_view text) {
  for (const char c : text) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  }
  return !text.empty();
}

/// One argument of a row.
struct Arg {
  enum Kind : uint8_t { Bad, Literal, Number, Switch, Words, Hex, Text, Float };
  Kind kind = Bad;
  uint8_t decimals = 0;
  std::string_view spec;
  int64_t low = 0, high = 0;

  constexpr bool number(std::string_view text, int64_t from, int64_t to, int64_t& value) const {
    return decimals ? readFraction(text, from, to, decimals, value) : readInteger(text, from, to, value);
  }
  constexpr bool range(std::string_view text) {
    const size_t dots = text.find("..");
    if (dots == std::string_view::npos) return false;
    const std::string_view to = text.substr(dots + 2);
    const size_t point = to.find('.');
    if (point != std::string_view::npos) decimals = static_cast<uint8_t>(to.size() - point - 1);
    return number(text.substr(0, dots), -INT64_MAX, INT64_MAX, low) && number(to, -INT64_MAX, INT64_MAX, high) && low <= high;
  }
};

/// Takes the first argument off the text of a row.
constexpr Arg nextArg(std::string_view& args) {
  Arg arg;
  if (args[0] != '<') {
    arg.spec = cut(args, ' ');
    if (isLower(arg.spec)) arg.kind = Arg::Literal;
    return arg;
  }
  args.remove_prefix(1);
  std::string_view spec = cut(args, '>');
  if (!args.empty() && !cut(args, ' ').empty()) return arg;  // no space behind it
  const size_t colon = spec.find(':');
  if (colon != std::string_view::npos) spec.remove_prefix(colon + 1);
  arg.spec = spec;
  std::string_view rest = spec;
  const std::string_view first = cut(rest, ' ');
  if (first == "text") {
    if (readInteger(rest, 1, LINE_BYTES, arg.high)) arg.kind = Arg::Text;
  } else if (first == "hex") {
    if (arg.range(rest) && arg.low >= 1 && arg.high <= 100) arg.kind = Arg::Hex;
  } else if (spec == "float") {
    arg.kind = Arg::Float;
  } else if (spec == "on|off") {
    arg.kind = Arg::Switch;
  } else if (spec.find('|') != std::string_view::npos && place(spec, '|', {}) < 0) {  // an empty word would take a missing argument
    arg.kind = Arg::Words;
  } else if (arg.range(spec)) {
    arg.kind = Arg::Number;
  }
  return arg;
}
constexpr bool fits(const Arg& arg, std::string_view text) {
  int64_t value = 0;
  bool on = false;
  float real = 0;
  switch (arg.kind) {
    case Arg::Literal: return text == arg.spec;
    case Arg::Number: return arg.number(text, arg.low, arg.high, value);
    case Arg::Switch: return readSwitch(text, on);
    case Arg::Words: return place(arg.spec, '|', text) >= 0;
    case Arg::Hex: return static_cast<int64_t>(readHex(text, nullptr, static_cast<size_t>(arg.high))) >= arg.low;
    case Arg::Text: return !text.empty() && static_cast<int64_t>(text.size()) <= arg.high;
    case Arg::Float: return !text.empty() && text[0] <= '9' && readFloat(text, real);  // the table check asks only for plain words, readFloat() is not constexpr
    default: return false;
  }
}

/// Takes a last word "confirm" off what stands behind the name (K09).
constexpr bool takeConfirm(std::string_view& rest) {
  constexpr std::string_view CONFIRM = "confirm";
  rest = trim(rest);
  if (rest.size() < CONFIRM.size() || rest.substr(rest.size() - CONFIRM.size()) != CONFIRM) return false;
  if (rest.size() > CONFIRM.size() && !blank(rest[rest.size() - CONFIRM.size() - 1])) return false;
  rest = trim(rest.substr(0, rest.size() - CONFIRM.size()));
  return true;
}
/// 0, or the place of the first wrong, missing or extra argument. values may be nullptr.
constexpr int firstWrong(const Row& row, std::string_view rest, std::string_view* values = nullptr) {
  std::string_view args = row.args;
  int n = 0;
  for (; !args.empty(); ++n) {
    const Arg arg = nextArg(args);
    const std::string_view text = arg.kind == Arg::Text ? trim(rest) : word(rest);
    if (arg.kind == Arg::Text) rest = {};
    if (!fits(arg, text)) return n + 1;
    if (values) values[n] = text;
  }
  return trim(rest).empty() ? 0 : n + 1;
}

inline constexpr std::string_view CLASS_NAMES[] = {"cached", "read", "clears", "setting", "load", "bus", "stored", "address", "permanent"};

constexpr bool goodArgs(std::string_view args) {
  if (args.size() > 100) return false;
  for (size_t n = 1; !args.empty(); ++n) {
    const Arg arg = nextArg(args);
    if (arg.kind == Arg::Bad || n > MAX_ARGS || (arg.kind == Arg::Text && !args.empty())) return false;
  }
  return true;
}
constexpr bool goodExample(const Row& row) {
  const std::string_view name = row.name;
  std::string_view line = row.sample;
  if (line.empty() || row.builtin != Row::Builtin::None || std::string_view(row.args).find("float") != std::string_view::npos) return true;
  if (line.substr(0, name.size()) != name) return false;
  line.remove_prefix(name.size());
  return takeConfirm(line) == needsConfirm(row.cls) && !firstWrong(row, line);
}
constexpr bool goodRow(const Row* rows, size_t count, const Row& row) {
  std::string_view second = row.name;
  const std::string_view name = row.name, args = row.args, first = cut(second, ' '), group = row.group;
  if (!isLower(first) || !(second.empty() || isLower(second)) || name.size() > 32 || !isLower(group)) return false;
  if (row.builtin != Row::Builtin::Help && !goodArgs(args)) return false;
  const size_t used = name.size() + (args.empty() ? 0 : 1) + args.size() + (needsConfirm(row.cls) ? 8 : 0);  // "  ", " - [" and "] " are 8 more
  if ((used < 32 ? 32 : used) + CLASS_NAMES[static_cast<size_t>(row.cls)].size() + std::string_view(row.text).size() + 8 > 120) return false;
  if ((needsConfirm(row.cls) && !row.effect[0]) || (row.isOff && row.cls != Class::Setting) || !goodExample(row)) return false;
  for (std::string_view names = row.aliases; !names.empty();) {
    const std::string_view alias = cut(names, ',');
    if (!isLower(alias)) return false;
    for (size_t i = 0; i < count; ++i) {
      if (name != rows[i].name && place(rows[i].aliases, ',', alias) >= 0) return false;
    }
  }
  for (std::string_view jobs = row.steps; !jobs.empty();) {
    const std::string_view job = cut(jobs, ',');
    bool known = false;
    for (size_t i = 0; i < count; ++i) known = known || job == rows[i].name;
    if (!known) return false;
  }
  for (size_t i = 0; i < count; ++i) {
    if (group == rows[i].name || place(rows[i].aliases, ',', group) >= 0 || place(rows[i].aliases, ',', name) >= 0) return false;
    if (&rows[i] == &row || name != rows[i].name) continue;
    if (args == rows[i].args) return false;
    // Fixed words that a stronger row takes too would never run (K01).
    if (!row.isOff && rows[i].cls > row.cls && args.find('<') == std::string_view::npos && !firstWrong(rows[i], args)) return false;
  }
  return true;
}

}  // namespace detail

/// Place of the first row that breaks a rule, the size of the table if a needed row is missing, or -1.
/// static_assert(testkit::firstBadRow(TABLE) == -1);
template <size_t N>
constexpr int firstBadRow(const Row (&rows)[N]) {
  unsigned builtins = 0;
  for (size_t i = 0; i < N; ++i) {
    if (!detail::goodRow(rows, N, rows[i])) return static_cast<int>(i);
    builtins |= 1u << static_cast<unsigned>(rows[i].builtin);
  }
  return (builtins & 0x3e) == 0x3e ? -1 : static_cast<int>(N);  // all but None and Color
}

// ---------------------------------------------------------------- input and port (K02)
class LineReader {
 public:
  enum class Kind : uint8_t { Empty, Run, Dropped };

  /// True when a line is finished. Then clear() must come before the next byte.
  bool feed(char c, uint32_t now);
  void lost() { spoil("input"); }
  void clear() { bad_ = nullptr, used_ = 0, first_ = 0; }
  Kind kind() const { return bad_ ? Kind::Dropped : text().empty() ? Kind::Empty : Kind::Run; }
  /// A request keeps its end, because a blank behind the checksum is an error.
  std::string_view text() const;
  const char* reason() const { return bad_; }
  bool isRequest() const { return (bad_ ? first_ : used_ ? data_[0] : 0) == '@'; }

 private:
  void spoil(const char* reason);

  const char* bad_ = nullptr;
  uint32_t last_ = 0;
  uint8_t used_ = 0;
  char first_ = 0;
  bool afterCr_ = false;
  char data_[LINE_BYTES] = {};
};

/// The port of a board. No call may wait. testkit_port.h has it for Arduino and ESP-IDF.
class Port {
 public:
  enum : int { NONE = -1, LOST = -2, GONE = -3 };
  /// Next byte, NONE, LOST (input was lost at this place) or GONE (the host closed the port).
  virtual int read() = 0;
  /// Takes what fits now and gives its number.
  virtual size_t write(const char* data, size_t size) = 0;
  virtual uint32_t now() = 0;  // ms
  virtual void sleep() = 0;    // at least one tick
  virtual uint32_t random() = 0;

  const char* framework = "";
  const char* frameworkVersion = "";
  const char* target = "";
  char board[7] = "";  // last 6 hex digits of the factory MAC

 protected:
  ~Port() = default;
};

/// Who runs here. commit: 40 digits or "unknown". clean: yes, no or unknown. startWrites: "none" or names with commas.
struct Identity {
  const char* library;
  const char* version;
  const char* commit;
  const char* clean;
  const char* chip;
  const char* startWrites;
};

// ---------------------------------------------------------------- what a function can call
/// Many samples in one row (K12).
class Samples {
 public:
  explicit constexpr Samples(const char* key, uint8_t decimals = 0, const char* unit = "") : key_(key), unit_(unit), decimals_(decimals) {}
  uint32_t count() const { return count_; }

 private:
  friend class Call;
  const char* key_;
  const char* unit_;
  Result error_;
  int64_t low_ = 0, high_ = 0;
  uint32_t first_ = 0, count_ = 0, failed_ = 0;
  uint8_t decimals_;
};

/// Values make rows: a record for a program, lines for people. They stand in one row until row(), keepGoing(), pause()
/// or the end. Key: lower case with the unit at its end, temp_mc.
class Rows {
 public:
  template <class T, class = std::enable_if_t<std::is_integral_v<T>>>
  void value(const char* key, T number, Show show = {}) {
    putNumber(key, static_cast<int64_t>(number), show);
  }
  void value(const char* key, std::string_view text, Show show = {});
  /// Shows the value only if it was read. The first error is the code of the row and of the end.
  template <class T>
  void value(const char* key, const Result& result, const T& read, Show show = {}) {
    result.ok() ? value(key, read, show) : notRead(key, result, show);
  }
  void notRead(const char* key, const Result& result, Show show = {});
  /// 0x and that many digits, at most 16.
  void hexValue(const char* key, uint64_t number, unsigned digits, Show show = {});
  /// Pairs of digits.
  void bytes(const char* key, const uint8_t* data, size_t size, Show show = {});
  /// Ends the row.
  void row();

 protected:
  friend class Console;
  Rows() = default;
  void putNumber(const char* key, int64_t number, const Show& show);
  void openRow();
  void openValue(const char* key, const Show& show);
  void closeValue(const Show& show);

  Console* console_ = nullptr;
  std::string_view name_;
  Result error_;     // first one of the command
  Result rowError_;  // first one of the row
  uint32_t req_ = 0, rows_ = 0;
  bool program_ = false;
};

/// One command that runs. Its values make rows, its return value makes the one end.
class Call : public Rows {
 public:
  // Arguments, the first one has the place 0. Fixed words of the row like "on" count too.
  int64_t integer(size_t place) const;  // <1..16>, <-40.000..125.000> in steps of the last place
  size_t choice(size_t place) const;    // <a|b|c> is 0, 1, 2
  bool isOn(size_t place) const;        // <on|off>
  float real(size_t place) const;       // <a:float>
  size_t hex(size_t place, uint8_t* out, size_t size) const { return readHex(args_[place], out, size); }
  std::string_view word(size_t place) const { return args_[place]; }

  /// One line only for people. What a program needs too must be a value.
  void line(std::string_view text);

  // End.
  /// For a change that the bus adapter does not report. The strongest one counts.
  void effect(Effect effect);
  /// The read back was equal.
  void verified(bool equal) { verified_ = equal; }
  /// For a test that changes settings: all of them were read back as before.
  void restored(bool equal) { verified_ = equal, test_ = true; }
  /// End of the clean-up after an error or a stop.
  void cleanup(const Result& result);
  void atEnd(const char* key, int64_t number);
  void atEnd(const char* key, std::string_view text);

  // Jobs. After false put the changes back and return.
  /// Before the first call that waits. In a job it does nothing, because a job has one "accepted" with one limit (K12).
  void startJob(uint32_t limitMs);
  /// A job that repeats: its end has ok and failed.
  void startSamples(uint32_t limitMs);
  bool keepGoing() { return pause(0); }
  /// Waits, but not longer than until a step() command has run. After a stop it waits too, so that a clean-up can use it,
  /// and gives false.
  bool pause(uint32_t ms);
  void sample(const Result& result);
  void sample(Samples& samples, const Result& result, int64_t value);
  using Rows::row;
  /// Shows the samples and starts new ones.
  void row(Samples& samples);

  /// In a command with step(): the running job.
  Call& job() const;
  /// In a command with step() that holds the job or lets it go on: the limit of the job from now.
  void newLimit(uint32_t ms);

 private:
  friend class Console;
  void begin(Console& console, uint32_t req, const Row* row, std::string_view name);
  detail::Arg arg(size_t place) const;

  const Row* row_ = nullptr;
  uint32_t ok_ = 0, failed_ = 0, limit_ = 0, started_ = 0;
  Effect effect_ = Effect::None;
  bool told_ = false, verified_ = false, test_ = false, job_ = false, repeats_ = false, full_ = false;
  uint8_t used_ = 0;
  std::string_view args_[MAX_ARGS];
  char extra_[TESTKIT_END_KEYS] = {};
  char text_[LINE_BYTES] = {};
};

// ---------------------------------------------------------------- console
class Console {
 public:
  template <size_t N>
  Console(Port& itsPort, const Identity& itsIdentity, const Row (&itsRows)[N]) : port_(itsPort), id_(itsIdentity), table_(itsRows), rows_(N) {}  // GCC 13 warns if a global of the example has the name of a parameter here
  Console(const Console&) = delete;
  Console& operator=(const Console&) = delete;

  /// Shows who runs here, starts the chip and shows its end as "init".
  void start(Function chipStart);
  /// One turn of the loop. Sleeps when there is nothing to do.
  void poll();
  /// For the wait function of a driver that waits inside its calls. All of ms pass, also after a stop. A command that
  /// needs longer than 90 ms becomes a job with this limit, and then the console reads its input here. Only cached rows
  /// run meanwhile. False after a stop: the driver may end its call, else the stop counts after it.
  bool wait(uint32_t ms, uint32_t limitMs);
  /// For the bus adapter, after every transfer. None: nothing was changed, or the device did not answer to its address.
  void effect(Effect effect);
  /// What nobody asked for, like an interrupt: event("alert").value("pin", 4). Only from the task of the console.
  Rows& event(const char* name);

 private:
  friend class Rows;
  friend class Call;
  enum class Stop : uint8_t { None, Cancel, Off, Limit };
  enum class Why : uint8_t { Text, Usage, Running, StoppedBy };
  enum Item : uint8_t { TextLine = 0, Record = 1, Mark = 2, NewLine = 4, Held = 8, End = 16 };  // End is not stored
  static constexpr uint8_t MAX_HELD = 4;
  static constexpr size_t MARK_BYTES = 2;
  static constexpr size_t CAPACITY = TESTKIT_OUT_BYTES + MAX_HELD * (END_BYTES + 2) + MARK_BYTES;
  static constexpr size_t KEYS_BYTES = TESTKIT_END_KEYS + 48;

  // Commands.
  void takeLine();
  void runLine();
  bool request(std::string_view& line, uint32_t& req);
  bool accept(Call& call, uint32_t req, std::string_view line);
  const Row* find(std::string_view line, std::string_view& rest) const;
  const Row* fit(const Row& named, std::string_view rest, std::string_view* values, int& wrong) const;
  void execute(Call& call);
  Result builtin(Call& call);
  void help(Call& call);
  void helpRow(Call& call, const Row& row, bool details);
  Result result(Call& call);
  bool pause(Call& call, uint32_t ms);
  bool isUrgent() const;
  void finish(Call& call, const Result& result, Why why = Why::Text, bool keep = false);

  // Lines.
  void open(uint8_t item);
  void close(bool prompt = false);
  void closeRow();
  /// Characters, numbers and texts, one behind the other.
  template <class... T>
  void put(const T&... parts) {
    (putOne(parts), ...);
  }
  template <class T>
  void putOne(const T& part) {
    if constexpr (std::is_same_v<T, char>) putChar(part);
    else if constexpr (std::is_integral_v<T>) putNumber(part);
    else putText(part);
  }
  template <class... T>
  void textLine(char tag, const T&... parts) {
    openText(tag);
    put(parts...);
    close();
  }
  void putChar(char c);
  void putText(std::string_view text);
  void putNumber(int64_t number, unsigned decimals = 0);
  void putHex(uint64_t number, unsigned digits);
  /// Other bytes than those of a record value, or than printable ones, become %hh.
  void putEscaped(std::string_view text, bool forProgram);
  void key(const char* key, std::string_view text);
  void key(const char* key, int64_t number);
  void putUsage(const Row& row);
  void openRecord(uint32_t req, const char* type, std::string_view name, uint8_t end = 0);
  void openText(char tag = 0, uint8_t end = 0);
  void error(const char* reason, bool withLast = false);

  // Buffer and port.
  bool waitForRoom();
  bool pending() const { return used_ || chunkSent_ < chunkUsed_; }
  bool isStuck();
  void readInput();
  bool sendOutput();
  bool nextChunk();
  void chunk(std::string_view text);
  void sleep();

  Port& port_;
  const Identity& id_;
  const Row* const table_;
  const size_t rows_;

  LineReader reader_;
  Call calls_[2];  // a job, and a command during the job
  Rows event_;
  Call* active_ = nullptr;
  Call* nested_ = nullptr;
  Call* next_ = nullptr;  // an "off" command that waits until the job has put its changes back
  Rows* rowOwner_ = nullptr;
  uint32_t boot_ = 0, last_ = 0, sleptAt_ = 0, lineAt_ = 0;
  Stop stop_ = Stop::None;
  bool waiting_ = false, inDriver_ = false, urgent_ = false, hurry_ = false, starting_ = false, stepped_ = false, tracked_ = false, color_ = true, program_ = false;

  struct {
    std::string_view name;
    Result result;
    uint32_t req = 0, rows = 0;
    Effect effect = Effect::None;
    uint16_t used = 0;
    char keys[KEYS_BYTES] = {};
  } kept_;

  // Items in the ring: 2 bytes with kind and size, then the text. seq and checksum are added when a record is sent.
  size_t head_ = 0, tail_ = 0, used_ = 0;       // finished items
  size_t start_ = 0, open_ = 0, max_ = 0;       // the item that is written now
  uint32_t seq_ = 1, takenAt_ = 0, lostRecords_ = 0, lostLines_ = 0, crc_ = 0;
  size_t left_ = 0;                             // of the item that is sent now
  uint8_t item_ = 0, sending_ = 0, held_ = 0, chunkUsed_ = 0, chunkSent_ = 0;
  bool isSending_ = false, failed_ = false, cut_ = false, markOpen_ = false;
  // Entered: a person has ended the line of the prompt, but only in the terminal. A record needs a line end of its own (K10).
  enum class Prompt : uint8_t { None, Open, Entered } prompt_ = Prompt::None;
  char chunk_[104] = {};
  char ring_[CAPACITY] = {};
};

}  // namespace testkit
