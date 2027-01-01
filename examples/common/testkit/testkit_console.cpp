#include "testkit_console.h"

namespace testkit {

using namespace detail;

namespace {

constexpr uint32_t UNFINISHED_MS = 30000;  // K02
constexpr uint32_t STUCK_MS = 1000;        // K14
constexpr uint32_t URGENT_MS = 100;        // longest wait of a line for room when "cancel" or "off" was typed
constexpr uint32_t SLEEP_MS = 50;          // K12 wants one sleep in 100 ms
constexpr uint32_t QUIET_MS = 90;          // K12 wants the input read in 100 ms, one tick can take 10
constexpr size_t RECORD_START = 33;        // "@R1 boot=5c1f09ae seq=4294967295 "
constexpr size_t RECORD_END = 12;          // " *54062396" CR LF
constexpr size_t TEXT_BYTES = 1000;        // of one line for people
constexpr size_t TEXT_END = 10;            // "...", CR LF and prompt

constexpr std::string_view DROPPED_WORDS = "byte|long|time|input";
constexpr std::string_view DROPPED[] = {"byte that is not allowed", "longer than 224 bytes", "not finished within 30 s", "input bytes were lost"};
constexpr std::string_view EFFECTS[] = {"none", "unknown", "changed"};

constexpr std::string_view RED = "\x1b[31m", YELLOW = "\x1b[33m", CYAN = "\x1b[36m", GREEN = "\x1b[32m", COLOUR_OFF = "\x1b[0m";

constexpr Result word(const char* name, int32_t detail, const char* text) { return {name, -1, detail, text}; }
constexpr std::string_view yesNo(bool yes) { return yes ? "yes" : "no"; }

/// Text of a number. The last digits stand behind the point.
std::string_view decimal(int64_t number, unsigned decimals, char (&buffer)[24]) {
  uint64_t rest = number < 0 ? 0 - static_cast<uint64_t>(number) : static_cast<uint64_t>(number);
  char* const end = buffer + sizeof(buffer);
  char* p = end;
  for (unsigned n = 0; rest || n <= decimals; ++n) {
    if (n && n == decimals) *--p = '.';
    *--p = static_cast<char>('0' + rest % 10);
    rest /= 10;
  }
  if (number < 0) *--p = '-';
  return {p, static_cast<size_t>(end - p)};
}
constexpr char hexDigit(unsigned value) { return "0123456789abcdef"[value & 15]; }

bool isPlain(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("_.:+-/,").find(c) != std::string_view::npos;
}
bool isPrintable(char c) { return c >= 0x20 && c <= 0x7e; }

/// Text of fixed size. What does not fit is noticed, not written.
struct Text {
  char* data;
  size_t size;
  size_t used;
  bool full = false;

  void add(char c) {
    if (used < size) data[used++] = c;
    else full = true;
  }
  void add(std::string_view text, std::string_view more = {}) {
    for (const char c : text) add(c);
    if (!more.empty()) add(more);
  }
  void escaped(std::string_view text) {
    if (text.empty()) add('-');
    for (const char c : text) {
      if (isPlain(c)) {
        add(c);
      } else {
        add('%');
        add(hexDigit(static_cast<uint8_t>(c) >> 4));
        add(hexDigit(static_cast<uint8_t>(c)));
      }
    }
  }
};

}  // namespace

// ---------------------------------------------------------------- numbers, checksum, input
bool readFloat(std::string_view text, float& value) {
  const bool negative = !text.empty() && text[0] == '-';
  if (negative) text.remove_prefix(1);
  double number = 0;
  int exponent = 0;
  size_t digits = 0;
  bool point = false;
  while (!text.empty() && text[0] != 'e' && text[0] != 'E') {
    const char c = text[0];
    text.remove_prefix(1);
    if (c == '.' && digits && !point) {
      point = true;
      digits = 0;
      continue;
    }
    if (c < '0' || c > '9') return false;
    ++digits;
    number = number * 10 + (c - '0');
    exponent -= point;
  }
  if (!digits) return false;
  if (!text.empty()) {
    text.remove_prefix(1);
    const bool minus = !text.empty() && text[0] == '-';
    if (minus || (!text.empty() && text[0] == '+')) text.remove_prefix(1);
    int64_t power = 0;
    if (text.substr(0, 2) == "0x" || text.substr(0, 2) == "0X" || !readInteger(text, 0, INT64_MAX, power)) return false;
    if (power > 9999) power = 9999;
    exponent += static_cast<int>(minus ? -power : power);
  }
  double scale = 1, base = 10;
  for (unsigned n = static_cast<unsigned>(exponent < 0 ? -exponent : exponent); n; n >>= 1, base *= base) {
    if (n & 1) scale *= base;
  }
  // 0e999 stays zero
  if (number > 0) number = exponent < 0 ? number / scale : number * scale;
  if (!(number <= 3.4028234663852886e38)) return false;
  value = static_cast<float>(negative ? -number : number);
  return true;
}

uint32_t crc32(uint32_t crc, std::string_view data) {
  crc = ~crc;
  for (const char c : data) {
    crc ^= static_cast<uint8_t>(c);
    for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320u : 0);
  }
  return ~crc;
}

void LineReader::spoil(const char* reason) {
  if (bad_) return;
  bad_ = reason;
  first_ = used_ ? data_[0] : 0;
  used_ = 0;
}

bool LineReader::feed(char c, uint32_t now) {
  if (used_ && now - last_ >= UNFINISHED_MS) spoil("time");
  last_ = now;
  const bool secondHalf = c == '\n' && afterCr_;
  afterCr_ = c == '\r';
  if (secondHalf) return false;
  if (c == '\n' || c == '\r') return true;
  if (c == 0x18) {
    clear();
  } else if (bad_) {
    // the rest of a dropped line
  } else if (c == 0x08 || c == 0x7f) {
    if (used_) --used_;
  } else if (c != '\t' && !isPrintable(c)) {
    spoil("byte");
  } else if (used_ == LINE_BYTES) {
    spoil("long");
  } else {
    data_[used_++] = c;
  }
  return false;
}

std::string_view LineReader::text() const {
  const std::string_view whole(data_, used_);
  return isRequest() ? whole : trim(whole);
}

// ---------------------------------------------------------------- rows
void Rows::openRow() {
  Console& c = *console_;
  if (c.rowOwner_ == this) return;
  c.closeRow();
  rowError_ = {};
  if (program_) {
    c.openRecord(req_, req_ ? "row" : "event", name_);
    if (req_) c.key("index", rows_);
  }
  ++rows_;
  c.rowOwner_ = this;
}

void Rows::openValue(const char* key, const Show& show) {
  Console& c = *console_;
  openRow();
  if (program_) return c.put(' ', key, '=');
  c.openText();
  c.put("  ");
  const std::string_view label = show.label ? show.label : key;
  if (label == "#") c.put(rows_, ": ");
  else if (!label.empty()) c.put(label, ": ");
}

void Rows::closeValue(const Show& show) {
  if (!program_) console_->put(show.unit[0] ? " " : "", show.unit), console_->close();
}

void Rows::putNumber(const char* key, int64_t number, const Show& show) {
  openValue(key, show);
  console_->putNumber(number, program_ ? 0 : show.decimals);
  closeValue(show);
}

void Rows::value(const char* key, std::string_view text, Show show) {
  openValue(key, show);
  console_->putEscaped(text, program_);
  closeValue(show);
}

void Rows::hexValue(const char* key, uint64_t number, unsigned digits, Show show) {
  openValue(key, show);
  console_->put("0x");
  console_->putHex(number, digits);
  closeValue(show);
}

void Rows::bytes(const char* key, const uint8_t* data, size_t size, Show show) {
  openValue(key, show);
  if (!size) console_->putChar('-');
  for (size_t i = 0; i < size; ++i) console_->putHex(data[i], 2);
  closeValue(show);
}

void Rows::notRead(const char* key, const Result& result, Show show) {
  openRow();
  if (rowError_.ok()) rowError_ = result;
  if (error_.ok()) error_ = result;
  if (program_) return;
  openValue(key, show);
  console_->put("not read");
  console_->close();
}

void Rows::row() {
  if (console_->rowOwner_ == this) console_->closeRow();
}

// ---------------------------------------------------------------- one command
void Call::begin(Console& console, uint32_t req, const Row* row, std::string_view name) {
  console_ = &console;
  name_ = name;
  error_ = rowError_ = {};
  req_ = req;
  rows_ = 0;
  program_ = req != 0;
  row_ = row;
  ok_ = failed_ = limit_ = started_ = 0;
  effect_ = Effect::None;
  told_ = verified_ = test_ = job_ = repeats_ = full_ = false;
  used_ = 0;
}

Arg Call::arg(size_t place) const {
  std::string_view args = row_->args;
  Arg arg;
  for (size_t i = 0; i <= place && !args.empty(); ++i) arg = nextArg(args);
  return arg;
}
int64_t Call::integer(size_t place) const {
  const Arg a = arg(place);
  int64_t value = 0;
  a.number(args_[place], a.low, a.high, value);
  return value;
}
size_t Call::choice(size_t place) const { return static_cast<size_t>(detail::place(arg(place).spec, '|', args_[place])); }
bool Call::isOn(size_t place) const {
  bool on = false;
  readSwitch(args_[place], on);
  return on;
}
float Call::real(size_t place) const {
  float value = 0;
  readFloat(args_[place], value);
  return value;
}

void Call::line(std::string_view text) {
  if (program_) return;
  console_->openText();
  console_->put("  ");
  console_->putEscaped(text, false);
  console_->close();
}

void Call::effect(Effect effect) {
  told_ = true;
  if (effect > effect_) effect_ = effect;
}

void Call::cleanup(const Result& result) {
  if (!result.ok()) atEnd("cleanup", result.name);
}

void Call::atEnd(const char* key, int64_t number) {
  char buffer[24];
  atEnd(key, decimal(number, 0, buffer));
}

void Call::atEnd(const char* key, std::string_view text) {
  constexpr std::string_view FULL = " cut=yes";
  Text keys{extra_, sizeof(extra_) - FULL.size(), used_};
  keys.add(' ');
  keys.add(key);
  keys.add('=');
  keys.escaped(text);
  if (keys.full && !full_) {
    keys = {extra_, sizeof(extra_), used_};
    keys.add(FULL);
    full_ = true;
  } else if (keys.full) {
    return;
  }
  used_ = static_cast<uint8_t>(keys.used);
}

/// K12: at least 1 ms, at most 24 h.
constexpr uint32_t limited(uint32_t ms) { return !ms ? 1 : ms > DAY_MS ? DAY_MS : ms; }

void Call::startJob(uint32_t limitMs) {
  Console& c = *console_;
  if (c.starting_ || c.active_ != this || job_) return;
  job_ = true;
  limit_ = limitMs = limited(limitMs);
  if (program_) {
    c.openRecord(req_, "accepted", name_);
    c.key("limit_ms", limitMs);
  } else {
    c.openText('I');
    c.put(name_, ": accepted, limit_ms=", limitMs, ", cancel stops it");
  }
  c.close();
  started_ = c.port_.now();
}

void Call::startSamples(uint32_t limitMs) {
  repeats_ = true;
  startJob(limitMs);
}

bool Call::pause(uint32_t ms) { return console_->pause(*this, ms); }

void Call::sample(const Result& result) {
  ++(result.ok() ? ok_ : failed_);
  if (error_.ok()) error_ = result;
}

void Call::sample(Samples& samples, const Result& result, int64_t value) {
  if (!samples.count_) samples.first_ = ok_ + failed_;
  sample(result);
  const bool first = samples.count_++ == samples.failed_;
  if (!result.ok()) {
    ++samples.failed_;
    if (samples.error_.ok()) samples.error_ = result;
    return;
  }
  if (first || value < samples.low_) samples.low_ = value;
  if (first || value > samples.high_) samples.high_ = value;
}

void Call::row(Samples& samples) {
  if (!samples.count_) return;
  Console& c = *console_;
  const bool good = samples.failed_ < samples.count_;
  row();
  openRow();
  rowError_ = samples.error_;
  if (program_) {
    c.put(" first=", samples.first_, " count=", samples.count_, " failed=", samples.failed_);
    if (good) c.put(" min_", samples.key_, '=', samples.low_, " max_", samples.key_, '=', samples.high_);
  } else {
    c.openText();
    c.put("  ", samples.first_ + int64_t{1}, ": ");
    if (good) {
      c.putNumber(samples.low_, samples.decimals_);
      c.put(" to ");
      c.putNumber(samples.high_, samples.decimals_);
      c.put(samples.unit_[0] ? " " : "", samples.unit_);
    } else {
      c.put("not read");
    }
    c.put(", failed ", samples.failed_, " of ", samples.count_);
    c.close();
  }
  row();
  samples = Samples(samples.key_, samples.decimals_, samples.unit_);
}

Call& Call::job() const { return *console_->active_; }

void Call::newLimit(uint32_t ms) {
  job().limit_ = ms = limited(ms);
  job().started_ = console_->port_.now();
  atEnd("limit_ms", ms);
}

// ---------------------------------------------------------------- start and loop
void Console::start(Function chipStart) {
  do boot_ = port_.random();
  while (!boot_);
  textLine('I', "library=", id_.library, " lib_version=", id_.version);
  textLine('I', "commit=", id_.commit, " clean=", id_.clean);
  textLine('I', "framework=", port_.framework, " fw_version=", port_.frameworkVersion, " target=", port_.target, " board=", port_.board,
           " start_writes=", id_.startWrites);
  const Row init("init", "", Class::Setting, "chip", "", chipStart ? chipStart : [](Call&) { return Result{}; });
  Call& call = calls_[0];
  call.begin(*this, 0, &init, init.name);
  call.told_ = std::string_view(id_.startWrites) == "none";
  starting_ = true;
  execute(call);
  starting_ = false;
}

void Console::poll() {
  closeRow();
  readInput();
  const bool moved = sendOutput();
  const bool idle = !waiting_ && !moved;
  if (waiting_) takeLine();
  if (idle || port_.now() - sleptAt_ >= SLEEP_MS) sleep();
}

void Console::sleep() {
  port_.sleep();
  sleptAt_ = port_.now();
}

bool Console::pause(Call& call, uint32_t ms) {
  closeRow();
  if (&call == active_ && !call.job_) call.startJob(DAY_MS);
  const uint32_t begin = port_.now();
  const bool stopped = stop_ != Stop::None;
  while (true) {
    readInput();
    sendOutput();
    if (&call == active_ && !starting_ && !stopped) {
      stepped_ = false;
      if (waiting_) takeLine();
      if (stop_ == Stop::None && port_.now() - call.started_ >= call.limit_) stop_ = Stop::Limit;
      if (stop_ != Stop::None) return false;
      if (stepped_) return true;  // the job looks at its new state before the next line runs
    }
    const uint32_t now = port_.now();
    if (now - begin >= ms) {
      if (now - sleptAt_ >= SLEEP_MS) sleep();
      return stop_ == Stop::None;
    }
    sleep();
  }
}

bool Console::wait(uint32_t ms, uint32_t limitMs) {
  // In the loop, at the start and in a command during a job only the time passes.
  Call* const call = nested_ || starting_ ? nullptr : active_;
  const uint32_t begin = port_.now();
  for (uint32_t passed = 0;; passed = port_.now() - begin) {
    if (call && (call->job_ || port_.now() - call->started_ >= QUIET_MS)) {
      call->startJob(limitMs);
      inDriver_ = true;
      pause(*call, ms > passed ? ms - passed : 0);
      inDriver_ = false;
    } else if (passed < ms) {
      sleep();
    }
    if (port_.now() - begin >= ms) return !call || stop_ == Stop::None;
  }
}

void Console::effect(Effect effect) {
  tracked_ = true;
  for (Call* call : {active_, nested_}) {
    if (call && call->row_->cls >= Class::Clears) call->effect(effect);  // in a read it was a start or a pointer (K11)
  }
}

Rows& Console::event(const char* name) {
  closeRow();
  event_.console_ = this;
  event_.name_ = name;
  event_.program_ = program_;
  if (!program_) textLine('I', name);
  return event_;
}

// ---------------------------------------------------------------- from the line to the command
void Console::takeLine() {
  hurry_ = hurry_ || urgent_;
  runLine();
  if (!active_ || stop_ == Stop::None) hurry_ = false;  // the job has ended too, or the line was refused
}

void Console::runLine() {
  Call& call = calls_[active_ == &calls_[0]];
  const LineReader::Kind kind = reader_.kind();
  const char* const reason = reader_.reason();
  std::string_view line = reader_.text();
  uint32_t req = 0;
  program_ = reader_.isRequest();
  for (size_t i = 0; i < line.size(); ++i) call.text_[i] = line[i];
  line = {call.text_, line.size()};
  reader_.clear();
  waiting_ = urgent_ = false;
  if (!program_ && prompt_ == Prompt::Open) prompt_ = Prompt::Entered;

  if (kind == LineReader::Kind::Dropped && program_) return error(reason);
  if (kind != LineReader::Kind::Run) {
    openText(kind == LineReader::Kind::Empty ? 0 : 'E');
    if (reason) put("line: DROPPED (-), detail=0, effect=none, ", DROPPED[place(DROPPED_WORDS, '|', reason)]);
    return close(true);
  }
  if (program_ && !request(line, req)) return;
  for (char* c = call.text_; c < call.text_ + LINE_BYTES; ++c) {
    if (*c == '\t') *c = ' ';
  }
  if (!accept(call, req, line)) return;
  if (active_ && call.row_->isOff) {
    stop_ = Stop::Off;
    next_ = &call;
    return;
  }
  execute(call);
  while (next_ && !active_) {
    Call& off = *next_;
    next_ = nullptr;
    execute(off);
  }
}

/// Takes the command out of a request. Order of the checks: format of the end, crc, format of the start, boot, order (K10).
bool Console::request(std::string_view& line, uint32_t& req) {
  const auto isHex8 = [](std::string_view text) {
    if (text.size() != 8) return false;
    for (const char c : text) {
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
  };
  const auto hex8 = [](std::string_view text) {
    uint32_t value = 0;
    for (const char c : text) value = value << 4 | static_cast<uint32_t>(c <= '9' ? c - '0' : c - 'a' + 10);
    return value;
  };
  if (line.size() < 11 || line.substr(line.size() - 10, 2) != " *" || !isHex8(line.substr(line.size() - 8))) return error("format"), false;
  const uint32_t checksum = hex8(line.substr(line.size() - 8));
  line.remove_suffix(10);
  if (crc32(0, line) != checksum) return error("crc"), false;
  line.remove_prefix(1);
  const std::string_view number = cut(line, ' ');
  const std::string_view boot = cut(line, ' ');
  int64_t value = 0;
  const bool good = !number.empty() && number.size() <= 10 && number[0] != '0' && readInteger(number, 1, UINT32_MAX, value) &&
                    (boot == "-" || isHex8(boot)) && !line.empty() && !blank(line[0]);
  if (!good) return error("format"), false;
  if (boot == "-" ? trim(line) != VERSION.name : hex8(boot) != boot_) return error("boot"), false;
  if (value <= last_) return error("order", true), false;
  last_ = req = static_cast<uint32_t>(value);
  return true;
}

const Row* Console::find(std::string_view line, std::string_view& rest) const {
  std::string_view one = line;
  const std::string_view first = detail::word(one);
  std::string_view two = one;
  const std::string_view second = detail::word(two);
  for (const Row* row = table_; !second.empty() && row < table_ + rows_; ++row) {
    std::string_view name = row->name;
    if (cut(name, ' ') == first && name == second) return rest = two, row;
  }
  for (const Row* row = table_; row < table_ + rows_; ++row) {
    if (first == row->name || place(row->aliases, ',', first) >= 0) return rest = one, row;
  }
  return nullptr;
}

/// The form of the command that takes these arguments: the off form, else the one with the strongest class (K01).
/// If there is none, wrong is the place of the first bad argument.
const Row* Console::fit(const Row& named, std::string_view rest, std::string_view* values, int& wrong) const {
  const Row* best = nullptr;
  wrong = 0;
  for (const Row* row = table_; row < table_ + rows_; ++row) {
    if (std::string_view(row->name) != named.name) continue;
    int at = 0;
    if (row->builtin == Row::Builtin::Help) {
      values[0] = rest;
      std::string_view topic = rest, after;
      const Row* command = topic.empty() ? row : find(topic, after);
      for (const Row* r = table_; !command && r < table_ + rows_; ++r) command = topic == r->group ? r : nullptr;
      if (!command || !after.empty()) at = 1;
    } else {
      at = firstWrong(*row, rest);
    }
    if (!at && (!best || (!best->isOff && (row->isOff || row->cls > best->cls)))) best = row;
    if (at > wrong) wrong = at;
  }
  if (best && best->builtin != Row::Builtin::Help) firstWrong(*best, rest, values);
  return best;
}

/// Order of the checks: name, arguments, busy, confirm (K09). False: refused, the end is written.
bool Console::accept(Call& call, uint32_t req, std::string_view line) {
  std::string_view rest = line, first = line;
  const Row* const named = find(line, rest);
  call.begin(*this, req, named, named ? named->name : req ? "-" : detail::word(first));
  if (!named) return finish(call, word("UNKNOWN_COMMAND", 0, "type help")), false;
  const bool confirmed = takeConfirm(rest);
  int wrong = 0;
  const Row* const row = fit(*named, rest, call.args_, wrong);
  if (!row) return finish(call, word("BAD_ARGUMENT", wrong, "usage: "), Why::Usage), false;
  call.row_ = row;
  const bool isStep = row->steps[0] && !inDriver_;
  if (isStep && !active_) return finish(call, word("NO_JOB", 0, "no job waits for a step")), false;
  if (active_ && row->cls != Class::Cached && !row->isOff && !(isStep && place(row->steps, ',', active_->name_) >= 0)) {
    return finish(call, word("BUSY", 0, ""), Why::Running), false;
  }
  if (needsConfirm(row->cls) && !confirmed) {
    if (!req) textLine('W', "would change: ", row->effect), textLine('W', "type: ", line, " confirm");
    return finish(call, word("CONFIRM_MISSING", 0, "nothing was sent")), false;
  }
  return true;
}

void Console::execute(Call& call) {
  const bool outer = !active_;
  if (outer) stop_ = Stop::None;
  call.started_ = port_.now();
  (outer ? active_ : nested_) = &call;
  Result result = call.row_->builtin == Row::Builtin::None ? call.row_->run(call) : builtin(call);
  closeRow();
  if (!call.told_) {
    // Without a word from the bus adapter the careful answer counts.
    const bool writes = call.row_->cls >= Class::Setting && !tracked_;
    call.effect_ = !writes ? Effect::None : result.ok() ? Effect::Changed : Effect::Unknown;
  }
  (outer ? active_ : nested_) = nullptr;
  stepped_ = call.row_->steps[0];
  if (!call.error_.ok()) result = call.error_;
  Why why = Why::Text;
  if (outer && stop_ != Stop::None) {
    result = stop_ == Stop::Limit ? word("LIMIT_REACHED", 0, "limit_ms is over") : word("CANCELLED", 0, "stopped by ");
    why = stop_ == Stop::Limit ? Why::Text : Why::StoppedBy;
  }
  finish(call, result, why, call.row_->cls != Class::Cached && !starting_);
}

// ---------------------------------------------------------------- commands of the console
Result Console::builtin(Call& call) {
  switch (call.row_->builtin) {
    case Row::Builtin::Help: help(call); break;
    case Row::Builtin::Result: return result(call);
    case Row::Builtin::Color: color_ = call.isOn(0); break;
    case Row::Builtin::Cancel:
      call.atEnd("stopped", active_ == &call ? "none" : active_->name_);
      if (active_ != &call) stop_ = Stop::Cancel;
      break;
    case Row::Builtin::Status: {
      const Result state = call.row_->run ? call.row_->run(call) : Result{};
      call.value("job", active_ == &call ? "none" : active_->name_);
      return state;
    }
    default: break;
  }
  return {};
}

Result Console::result(Call& call) {
  if (!kept_.name.data()) return word("NO_RESULT", 0, "no such command has finished since the start");
  call.value("for", kept_.req);
  call.value("name", kept_.name);
  call.value("code", kept_.result.name);
  call.value("detail", kept_.result.detail);
  call.value("effect", EFFECTS[static_cast<size_t>(kept_.effect)]);
  call.value("rows", kept_.rows);
  std::string_view keys(kept_.keys, kept_.used);
  if (call.program_) return put(keys), Result{};
  for (cut(keys, ' '); !keys.empty();) {
    std::string_view text = cut(keys, ' ');
    const std::string_view key = cut(text, '=');
    textLine(0, "  ", key, ": ", text);
  }
  return {};
}

void Console::help(Call& call) {
  std::string_view topic = call.args_[0], rest;
  const Row* const command = topic.empty() ? nullptr : find(topic, rest);
  const auto shown = [&](const Row& row) {
    return topic.empty() || (command ? std::string_view(row.name) == command->name : topic == row.group);
  };
  const std::string_view on = color_ ? COLOUR_OFF : "";
  if (!call.program_ && !command) textLine(0, color_ ? CYAN : "", "=== ", id_.library, " CLI Help ===", on);
  for (size_t i = 0; i < rows_; ++i) {
    if (!shown(table_[i])) continue;
    if (call.program_ || command) {
      helpRow(call, table_[i], true);
      continue;
    }
    // Rows of one group may stand apart in the table.
    bool seen = false;
    for (size_t k = 0; k < i; ++k) seen = seen || std::string_view(table_[k].group) == table_[i].group;
    if (seen) continue;
    textLine(0, color_ ? GREEN : "", '[', table_[i].group, ']', on);
    for (size_t k = i; k < rows_; ++k) {
      if (std::string_view(table_[k].group) == table_[i].group) helpRow(call, table_[k], false);
    }
  }
}

void Console::helpRow(Call& call, const Row& row, bool details) {
  const std::string_view cls = CLASS_NAMES[static_cast<size_t>(row.cls)];
  if (call.program_) {
    call.row();
    call.value("name", row.name);
    key("args", row.args[0] ? row.args : "-");
    key("class", cls);
    key("confirm", yesNo(needsConfirm(row.cls)));
    if (row.isOff) key("off", "yes");
    return;
  }
  openText();
  put(details ? "Usage: " : "  ");
  const size_t begin = open_;
  putUsage(row);
  if (!details) {
    while (!failed_ && open_ < begin + 32) put(' ');
    put(" - [", cls, "] ", row.text);
    return close();
  }
  close();
  textLine(0, "  Effect: ", cls, row.isOff ? ", also during a job" : "");
  textLine(0, "  Group: ", row.group);
  textLine(0, "  Aliases: ", row.aliases[0] ? row.aliases : "none");
  textLine(0, "  Text: ", row.text);
  openText();
  put("  Example: ", row.sample);
  if (!row.sample[0]) putUsage(row);
  close();
}

// ---------------------------------------------------------------- the one end of a command (K11)
void Console::finish(Call& call, const Result& result, Why why, bool keep) {
  char buffer[KEYS_BYTES];
  char digits[24];
  Text keys{buffer, sizeof(buffer), 0};
  if (call.effect_ != Effect::None && (call.test_ || call.row_->cls >= Class::Setting)) {
    keys.add(call.test_ ? " restored=" : " verified=", yesNo(call.verified_));
  }
  if (call.repeats_) {
    keys.add(" ok=", decimal(call.ok_, 0, digits));
    keys.add(" failed=", decimal(call.failed_, 0, digits));
  }
  keys.add({call.extra_, call.used_});
  const std::string_view all(buffer, keys.used);
  const std::string_view effect = EFFECTS[static_cast<size_t>(call.effect_)];
  if (keep) {
    kept_.name = call.name_;
    kept_.result = result;
    kept_.req = call.req_;
    kept_.rows = call.rows_;
    kept_.effect = call.effect_;
    kept_.used = static_cast<uint16_t>(all.size());
    for (size_t i = 0; i < all.size(); ++i) kept_.keys[i] = all[i];
  }

  const bool isVersion = call.row_ && call.row_->builtin == Row::Builtin::Version && result.ok();
  const struct {
    const char* key;
    const char* text;
  } identity[] = {{"library", id_.library}, {"lib_version", id_.version}, {"commit", id_.commit}, {"clean", id_.clean},
                  {"framework", port_.framework}, {"fw_version", port_.frameworkVersion}, {"target", port_.target}, {"board", port_.board},
                  {"chip", id_.chip}, {"start_writes", id_.startWrites}};
  if (call.program_) {
    openRecord(call.req_, "done", call.name_, End);
    key("code", result.name);
    key("detail", result.detail);
    key("effect", effect);
    key("rows", call.rows_);
    put(all);
    if (isVersion) put(" protocol=1");
    for (const auto& i : identity) {
      if (isVersion) key(i.key, i.text);
    }
    return close();
  }
  for (const auto& i : identity) {
    if (isVersion) textLine(0, "  ", i.key, ": ", i.text);
  }
  openText(result.ok() ? 'I' : 'E', End);
  put(call.name_, ": ", result.name, " (");
  result.number < 0 ? put('-') : putNumber(result.number);
  put("), detail=", result.detail, ", effect=", effect);
  for (size_t i = 0; i < all.size(); ++i) {
    char c = all[i];
    if (c == '%') {  // people see the character, if it is one
      uint8_t code = 0;
      readHex(all.substr(i + 1, 2), &code, 1);
      if (isPrintable(static_cast<char>(code))) put(static_cast<char>(code)), i += 2;
      else put(c);
    } else {
      put(c == ' ' ? ", " : std::string_view(&c, 1));
    }
  }
  if (result.ok()) return close(true);
  if (result.text[0] || why != Why::Text) put(", ", result.text);
  if (why == Why::Running) put(active_->name_, " is running, use cancel");
  if (why == Why::StoppedBy) next_ ? putUsage(*next_->row_) : put(CANCEL.name);
  bool more = false;
  for (const Row* row = table_; why == Why::Usage && row < table_ + rows_; ++row) {
    if (call.name_ != row->name) continue;
    put(more ? " | " : "");
    putUsage(*row);
    more = true;
  }
  close(true);
}

// ---------------------------------------------------------------- lines
void Console::openRecord(uint32_t req, const char* type, std::string_view name, uint8_t end) {
  open(Record | end);
  put("req=", req, " type=", type);
  key("cmd", name);
}

void Console::openText(char tag, uint8_t end) {
  open(end);
  if (!tag) return;
  put(!color_ ? "" : tag == 'E' ? RED : tag == 'W' ? YELLOW : CYAN, '[', tag, ']', color_ ? COLOUR_OFF : "", ' ');
}

void Console::error(const char* reason, bool withLast) {
  openRecord(0, "error", "-");
  key("reason", reason);
  if (withLast) key("last", last_);
  close();
}

void Console::putText(std::string_view text) {
  for (const char c : text) putChar(c);
}
void Console::putNumber(int64_t number, unsigned decimals) {
  char buffer[24];
  putText(decimal(number, decimals, buffer));
}
void Console::putHex(uint64_t number, unsigned digits) {
  while (digits--) putChar(hexDigit(static_cast<unsigned>(number >> (4 * digits))));
}
void Console::putEscaped(std::string_view text, bool forProgram) {
  if (forProgram && text.empty()) putChar('-');
  for (const char c : text) {
    if (forProgram ? isPlain(c) : isPrintable(c)) putChar(c);
    else putChar('%'), putHex(static_cast<uint8_t>(c), 2);
  }
}
void Console::key(const char* key, std::string_view text) {
  put(' ', key, '=');
  putEscaped(text, true);
}
void Console::key(const char* key, int64_t number) { put(' ', key, '=', number); }
void Console::putUsage(const Row& row) {
  put(row.name, row.args[0] ? " " : "", row.args, needsConfirm(row.cls) ? " confirm" : "");
}

void Console::closeRow() {
  Rows* const rows = rowOwner_;
  if (!rows) return;
  rowOwner_ = nullptr;
  if (!rows->program_) return;
  if (!rows->rowError_.ok()) {
    key("code", rows->rowError_.name);
    key("detail", rows->rowError_.detail);
  }
  close();
}

// ---------------------------------------------------------------- buffer (K14)
void Console::open(uint8_t item) {
  if (rowOwner_ && rowOwner_->program_) closeRow();  // a record that still grows
  item_ = item;
  start_ = tail_;
  open_ = 0;
  failed_ = cut_ = false;
  max_ = 2 + (item & Record ? RECORD_BYTES - RECORD_START - RECORD_END : item & End ? END_BYTES - TEXT_END : TEXT_BYTES);
  // Lines behind a mark would get a wrong seq if one more is lost before it is sent. Only ends stand there.
  while (markOpen_ && !(item & End) && !failed_) failed_ = !waitForRoom();
  put('\0', '\0');  // place for kind and size
}

void Console::putChar(char c) {
  if (failed_) return;
  if (open_ == max_) {
    if (item_ & Record) failed_ = true;  // too long for a record, so it is lost and counted
    else cut_ = true;
    return;
  }
  while (used_ + open_ >= (item_ & Held ? CAPACITY - MARK_BYTES : size_t{TESTKIT_OUT_BYTES})) {
    if (waitForRoom()) continue;
    if (!(item_ & End) || (item_ & Held) || held_ == MAX_HELD) {
      failed_ = true;
      return;
    }
    item_ |= Held;
  }
  ring_[tail_] = c;
  tail_ = (tail_ + 1) % CAPACITY;
  ++open_;
}

void Console::close(bool prompt) {
  if (!(item_ & Record)) {
    max_ += TEXT_END;
    if (cut_) put("...");
    if (open_ > 2) put("\r\n");
    if (prompt) put("> ");
  }
  if (!pending()) takenAt_ = port_.now();
  uint8_t kind = item_ & (Record | Held);
  if (failed_) {
    tail_ = start_;
    ++(item_ & Record ? lostRecords_ : lostLines_);
    if (markOpen_) return;
    markOpen_ = true;
    kind = Mark;
    prompt = false;
    open_ = MARK_BYTES;
    tail_ = (tail_ + MARK_BYTES) % CAPACITY;
  } else if (item_ & Held) {
    ++held_;
  }
  const size_t size = open_ - 2;
  if (prompt_ == Prompt::Open || (prompt_ == Prompt::Entered && (item_ & Record))) kind |= NewLine;
  prompt_ = prompt ? Prompt::Open : Prompt::None;
  ring_[start_] = static_cast<char>(size_t{kind} << 4 | size >> 8);
  ring_[(start_ + 1) % CAPACITY] = static_cast<char>(size);
  used_ += open_;
}

/// One turn of input and output while a line waits for room. False: it has to be dropped.
/// Nobody offers the port anything while the driver blocks, so it is asked before it counts as stuck.
bool Console::waitForRoom() {
  if ((isStuck() && !sendOutput()) || ((urgent_ || hurry_) && port_.now() - lineAt_ >= URGENT_MS)) return false;
  readInput();
  if (!sendOutput() || port_.now() - sleptAt_ >= SLEEP_MS) sleep();
  return true;
}

bool Console::isStuck() { return pending() && port_.now() - takenAt_ >= STUCK_MS; }

void Console::readInput() {
  for (int n = 0; n < 512 && !waiting_; ++n) {
    const int c = port_.read();
    if (c == Port::NONE) return;
    if (c == Port::GONE) {
      reader_.clear();
    } else if (c == Port::LOST) {
      reader_.lost();
    } else if (reader_.feed(static_cast<char>(c), port_.now())) {
      waiting_ = true;
      if (!hurry_) lineAt_ = port_.now();
      urgent_ = isUrgent();
    }
  }
}

/// "cancel" and "off" wait at most URGENT_MS for the output, before they run and while they run (K14).
bool Console::isUrgent() const {
  if (reader_.kind() != LineReader::Kind::Run) return false;
  std::string_view line = reader_.text(), rest;
  if (reader_.isRequest()) {
    if (line.size() < 10) return false;
    line.remove_suffix(10);
    detail::word(line);
    detail::word(line);
  }
  const Row* const named = find(line, rest);
  if (!named) return false;
  takeConfirm(rest);
  std::string_view values[MAX_ARGS];
  int wrong = 0;
  const Row* const row = fit(*named, rest, values, wrong);
  return row && (row->isOff || row->builtin == Row::Builtin::Cancel);
}

bool Console::sendOutput() {
  bool moved = false;
  while (chunkSent_ < chunkUsed_ || nextChunk()) {
    const size_t taken = port_.write(chunk_ + chunkSent_, static_cast<size_t>(chunkUsed_ - chunkSent_));
    if (!taken) break;
    chunkSent_ = static_cast<uint8_t>(chunkSent_ + taken);
    takenAt_ = port_.now();
    moved = true;
  }
  return moved;
}

void Console::chunk(std::string_view text) {
  if (sending_ & Record) crc_ = crc32(crc_, text);
  for (const char c : text) chunk_[chunkUsed_++] = c;
}

bool Console::nextChunk() {
  const auto pull = [this] {
    const char c = ring_[head_];
    head_ = (head_ + 1) % CAPACITY;
    --used_;
    return c;
  };
  const auto hex8 = [](uint32_t value, char (&buffer)[8]) {
    for (unsigned i = 0; i < 8; ++i) buffer[i] = hexDigit(value >> (28 - 4 * i));
    return std::string_view(buffer, 8);
  };
  const auto startRecord = [&] {
    char digits[24], hex[8];
    crc_ = 0;
    chunk("@R1 boot=");
    chunk(hex8(boot_, hex));
    chunk(" seq=");
    chunk(decimal(seq_++, 0, digits));
    chunk(" ");
  };
  const auto endRecord = [&] {
    char hex[8];
    const uint32_t checksum = crc_;
    chunk(" *");
    chunk(hex8(checksum, hex));
    chunk("\r\n");
  };
  chunkUsed_ = chunkSent_ = 0;
  if (!isSending_) {
    if (!used_) return false;
    const uint8_t high = static_cast<uint8_t>(pull()), low = static_cast<uint8_t>(pull());
    isSending_ = true;
    left_ = static_cast<size_t>((high & 15) << 8 | low);
    sending_ = 0;
    if ((high >> 4) & NewLine) chunk("\r\n");
    sending_ = high >> 4;
    if (sending_ & Record) startRecord();
  }
  if (sending_ & Mark) {
    char digits[24];
    if (lostLines_) {
      chunk(color_ ? "\x1b[31m[E]\x1b[0m" : "[E]");
      chunk(" output lost: ");
      chunk(decimal(lostLines_, 0, digits));
      chunk(" lines\r\n");
      lostLines_ = 0;
    } else if (lostRecords_) {
      sending_ |= Record;
      seq_ += lostRecords_;
      startRecord();
      chunk("req=0 type=error cmd=- reason=lost count=");
      chunk(decimal(lostRecords_, 0, digits));
      endRecord();
      sending_ = Mark;
      lostRecords_ = 0;
    }
    if (!lostLines_ && !lostRecords_) isSending_ = markOpen_ = false;
    return true;
  }
  for (size_t n = chunkUsed_; left_ && n < 64; ++n, --left_) {
    const char c = pull();
    chunk({&c, 1});
  }
  if (!left_) {
    if (sending_ & Record) endRecord();
    if (sending_ & Held) --held_;
    isSending_ = false;
  }
  return true;
}

}  // namespace testkit
