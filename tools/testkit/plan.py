"""The plan of a library: a table of commands and a table of cases. Everything here is known before a port is opened.

The keys of a plan, a case and a step are explained in README.md.
"""
import copy
import math
import re
from collections import Counter

from .bench import OPTION_CLASSES
from .records import FRAME_BYTES, REQUEST_BYTES

STRENGTH = ("cached", "read", "clears", "setting", "load", "bus", "stored", "address", "permanent")
FREE = {"cached", "read", "clears"}                 # classes that need no option
ONCE = {"stored", "address", "permanent"}           # sent once, also in a restore
NOT_IN_TABLE = "unknown"                            # class of a command without a row, only a test of a refusal sends it
REFUSALS = ("UNKNOWN_COMMAND", "BAD_ARGUMENT")
# classes that a command may have where the plan uses it. A test and a restore command may have any
MAY_BE = dict(state=("cached", "read"), free_address=("read",), off=("setting",), locks=("read",), content=("read",), write=("stored",), step=("permanent",))

COMMAND_MS, START_MS, CANCEL_MS, PERSON_MS = 5000, 30000, 10000, 300000
DAY_MS = 86400000
RUN_EXTRA_MS, JOB_EXTRA_MS = 120000, 60000
RESTORE_ROUNDS = READ_TRIES = 3

STEP_KEYS = set("command expect after limit_ms job cancel_ms until tries wait_ms save same minus free judge measured place range writes again".split())
EVERY_CASE = "id kind state own set restore free range place writes free_address"
CASE_KEYS = {name: set(f"{EVERY_CASE} {keys}".split()) for name, keys in dict(
    check=" ".join(STEP_KEYS), steps="steps", write="field test_values during limit_ms", test="command limit_ms expect",
    soak="command samples sample_ms limit_ms fields measured judge expect fresh", cycle="cycle cycles cycle_ms fresh",
    person="command question answers answer off", restart="question").items()}
PLAN_KEYS = set("library chip start_writes commands config cases cycles_of_life page not_restorable not_tested".split())
KINDS = ("check", "write", "test", "soak", "person", "restart")
STEP_OF_NO_RETURN = {"id", "kind", "locks", "content", "step", "write", "pattern", "other", "refused_code", "sentence", "power_question"}

NEVER_TESTED = [
    ("pins", "levels and edges need an instrument"),
    ("bus faults", "need a fault generator on the bus"),
    ("power loss", "needs a switched supply"),
    ("accuracy", "needs a reference instrument"),
    ("permanent functions", "own example and own runner"),
]


class PlanError(ValueError):
    """The plan or an option cannot be used. cause is a word of H09."""
    def __init__(self, text, cause="options"):
        super().__init__(text)
        self.cause = cause


def row(name, args="-", cls="cached", confirm=None):
    """One row of the command table, as help shows it. confirm follows from the class if it is not given."""
    asks = STRENGTH.index(cls) >= STRENGTH.index("load") if confirm is None else confirm
    return [name, args, cls, "yes" if asks else "no"]


# rows that every console has
BASE = [row("version"), row("help", "[group|command]"), row("status"), row("result"), row("cancel"), row("probe", cls="read")]
ARGUMENT = r"<[^>]*>|\[[^\]]*\]|\S+"            # one argument as help shows it
NUMBER = r"-?(?:0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?)"
LIMITS = rf"<(?:[^:<>]+:)?({NUMBER})\.\.({NUMBER})>"


def number_in(word):
    """The number that a word of a command is, or None."""
    return None if not re.fullmatch(NUMBER, word, re.ASCII) else int(word, 16) if "x" in word.lower() else float(word)


def takes(shown, word):
    """True if the console can take this word for this argument. {field} stands for any value."""
    limits, value, choice = re.fullmatch(LIMITS, shown, re.ASCII), number_in(word), shown.strip("<>").split(":")[-1]
    if "{" in word or shown[0] == "[":
        return True
    if limits:
        places = [len(x.partition(".")[2]) for x in (word, limits[2])]
        return value is not None and places[0] <= places[1] and number_in(limits[1]) <= value <= number_in(limits[2])
    if "|" in choice:
        return word in choice.split("|") or choice == "on|off" and word in ("1", "0")
    return shown[0] == "<" or word == shown


def fitting(rows, command):
    """The row that the console runs for this command: it takes all words, has most plain words, then the strongest class.
    If the console refuses the command: the row that is meant, only its plain words must be the same. Else None."""
    words = command.split()
    for size in (2, 1):
        name = " ".join(words[:size])
        same_name = [r for r in rows if r[0] == name]
        if len(words) >= size and same_name:
            break
    else:
        return None
    args, fits = [w for w in words[size:] if w != "confirm"], []
    for r in same_name:
        shown = re.findall(ARGUMENT, r[1]) if r[1] != "-" else []
        plain = [i for i, w in enumerate(shown) if w[0] not in "<["]
        most = len(args) if re.search(r"\btext \d+\W$", r[1]) else len(shown)         # a free text is the rest of the line
        good = sum(w[0] != "[" for w in shown) <= len(args) <= most and all(map(takes, shown, args))
        if good or (args and "<" in r[1] or "[" in r[1]) and all(args[i:i + 1] == [shown[i]] for i in plain):
            fits.append((good, len(plain), STRENGTH.index(r[2]) if r[2] in STRENGTH else len(STRENGTH), r))
    return max(fits, default=[None])[-1]


def arguments(found, command):
    """[(how the row of help shows an argument, the word of the command or "")]"""
    words = [w for w in command.split()[len(found[0].split()):] if w != "confirm"]
    shown = re.findall(ARGUMENT, found[1])
    return list(zip(shown, words + [""] * len(shown)))


def fill(text, values, keep=False):
    """'limit {limit_raw}' with the values of a state. {limit_raw:3} puts the decimal point of a whole number 3 places from the right.
    keep: a field without a value stays as it is."""
    def value(m):
        if m[1] not in values:
            if keep:
                return m[0]
            raise PlanError(f"{text!r}: the state has no field {m[1]}")
        if not m[2]:
            return values[m[1]]
        if not re.fullmatch(r"-?\d+", values[m[1]], re.ASCII):
            raise PlanError(f"{text!r}: {m[1]}={values[m[1]]} is not a whole number")
        digits = values[m[1]].lstrip("-").zfill(int(m[2]) + 1)
        return f"{'-' if values[m[1]][0] == '-' else ''}{digits[:-int(m[2])]}.{digits[-int(m[2]):]}"
    return re.sub(r"\{([\w.]+)(?::([1-9]))?\}", value, text)


class Plan:
    """A plan together with the bench it runs on."""

    def __init__(self, table, bench):
        self.table, self.bench = table, bench
        self.commands, self.cases, self.config = table["commands"], table["cases"], table.get("config", {})
        self.off = bench.get("off", [])
        self.has_probe = any(r[0] == "probe" for r in self.commands)
        self.resume = None                  # (case, state before it) of an older run, --restore-from
        self.limit = None                   # most stored writes for one place

    # ---------------------------------------------------------------- commands
    def row(self, command):
        return fitting(self.commands, command)

    def class_of(self, command):
        found = self.row(command)
        return found[2] if found else NOT_IN_TABLE

    def is_named(self, command, name):
        """True if records and status of the console call this command so: one or two words. Without a row they are its first words."""
        found = self.row(command)
        return name == found[0] if found else name.split() == command.split()[:len(name.split())]

    def sets(self, case):
        """{field: how to write it}"""
        return {**self.config.get("set", {}), **case.get("set", {})}

    def set_command(self, case, field, values, keep=False):
        """The command that writes this field with its value from values."""
        how = self.sets(case).get(field)
        if how is None or isinstance(how, dict) and values[field] not in how:
            raise PlanError(f"case {case.get('id')}: config.set or set must say how to write {field}={values[field]}")
        return fill(how[values[field]] if isinstance(how, dict) else how, values, keep)

    # ---------------------------------------------------------------- cases
    @staticmethod
    def steps(case):
        return [step for part in ("steps", "during", "cycle") for step in case.get(part, [])]

    def write_step(self, case, value, state=None):
        """The step of a case of the kind write: the field gets this value, then everything is read back. Without a state the other fields stay open."""
        field = case["field"]
        step = dict(command=self.set_command(case, field, {**(state or {}), field: value}, keep=state is None), expect=dict(effect="changed"), after={field: value})
        return {**step, "limit_ms": case["limit_ms"]} if "limit_ms" in case else step

    def every(self, case):
        """All commands that the plan names for this case, [(command, role, step)]. The only such list: rights, checks, budget and dry run use it.
        Not in it is config.read. The write-back through set stands there with each command that it can be."""
        if case["kind"] == "permanent":
            return [(case[role], role, case) for role in ("locks", "content", "write", "step")]
        out = [(command, "state", {}) for command in case.get("state", [])]
        out += [(case["free_address"]["command"], "free_address", case["free_address"])] if "free_address" in case else []
        out += [(step["command"], "test", step) for step in self.steps(case) + [case] if step.get("command")]
        out += [(step["command"], "test", step) for step in (self.write_step(case, value) for value in case.get("test_values", []))]
        out += [(command, "restore", case) for way in self.ways_back(case) for command in way]
        return out + ([(case["off"]["command"], "off", case)] if "off" in case else [])

    def ways_back(self, case):
        """For each write-back the commands that it can be: the own restore of the case, else set for each field that the case names."""
        if "restore" in case:
            return [[command] for command in case["restore"]]
        return [list(how.values()) if isinstance(how, dict) else [how] for name, how in self.sets(case).items() if not self.foreign(case, [name])]

    def back(self, case, before):
        """The commands that put back this state."""
        if "restore" in case:
            return [fill(command, before) for command in case["restore"]]
        return [self.set_command(case, name, before) for name in self.sets(case) if name in before and not self.foreign(case, [name])]

    def wrong(self, case):
        """[what is wrong with the commands of this case]"""
        lost = self.named(case) - {part for name in self.sets(case) for part in (name, re.sub(r"\d+$", "", name))}
        out = [f"changes {sorted(lost)}, but neither set nor restore says how to put it back"] if lost and "restore" not in case else []
        for command, role, step in self.every(case):
            def need(good, why):
                if not good:
                    out.append(f"{command!r} {why}")
            found, may = self.row(command), MAY_BE.get(role, STRENGTH)
            code = step.get("expect", {}).get("code", "OK") if role in ("test", "free_address") else "OK"
            need(len(command) <= REQUEST_BYTES - FRAME_BYTES, f"is longer than {REQUEST_BYTES - FRAME_BYTES} bytes")
            need(not re.search(r"\{[\w.]+:(?![1-9]\})", command), "has a wrong decimal point, {field:3} takes one digit 1 to 9")
            if not found:
                need(role == "test" and code in REFUSALS, "is not in commands of the plan")
                continue
            cls, args = found[2], arguments(found, command)
            need(cls in may, f"has the class {cls}, but as {role} only {' or '.join(may)} is allowed")
            need(found[3] == "no" or command.split()[-1] == "confirm" or code in ("CONFIRM_MISSING", "BAD_ARGUMENT"), "needs the last word confirm")
            need(role != "free_address" or code != "OK", "is free_address, so it must expect the code of a chip that does not answer")
            need(role != "test" or cls != "address" or "free_address" in case, "needs free_address, a step that asks the new address and gets no answer")
            need(role != "test" or "until" not in step or cls in FREE, "is sent again by until, so it must be of the class cached, read or clears")
            area = step.get("range", case.get("range"))
            if cls == "stored" and role in ("test", "restore"):
                need(area or step.get("place", case.get("place")), "is a stored write, so it needs range or place")
            numbers = [(shown, word) for shown, word in args if re.fullmatch(LIMITS, shown, re.ASCII)]
            inside = all(takes(*x) for x in numbers)            # False: the console has to refuse one of the numbers
            for shown, word in numbers:
                need(takes(shown, word) or code == "BAD_ARGUMENT", f"has {word or 'nothing'}, help allows {shown}")
            if cls == "stored" and role in ("test", "restore") and area:
                address = ([x for x in args if re.match("<addr(ess)?:", x[0])] or numbers or [None])[0]
                known = address in numbers and "{" not in address[1]
                need(known or step.get("place", case.get("place")), "shows no <addr:low..high> with a number, so it needs place beside range")
                need(not known or not inside or area[0] <= number_in(address[1]) < area[0] + area[1], f"writes outside of its range {list(area)}")
        return out

    def needs(self, case):
        """Classes of this case that need an option (H06). Off commands and the write-back of a setting need none."""
        asks = {(self.class_of(command), role) for command, role, _ in self.every(case) if role in ("test", "restore") and command not in self.off}
        return {cls for cls, _ in asks - {("setting", "restore")}} - FREE - {NOT_IN_TABLE}

    def writes(self, case):
        """True if something must be put back after this case."""
        return "state" in case or bool({self.class_of(command) for command, role, _ in self.every(case) if role == "test"} - FREE - {NOT_IN_TABLE})

    def named(self, case):
        """The fields that the case may change. 'data.' in own stands for data.0, data.1 and so on."""
        return {case.get("field"), *case.get("own", [])} - {None} | {name for step in self.steps(case) + [case] for name in step.get("after", {})}

    def foreign(self, case, fields):
        """Those of the fields that the case does not name."""
        own = self.named(case)
        return {name for name in fields if name not in own and re.sub(r"\d+$", "", name) not in own}

    # ---------------------------------------------------------------- limits
    def read_ms(self, case):
        """Longest time to read the state one time."""
        return COMMAND_MS * (len(self.config.get("read", [])) + len(case.get("state", [])))

    def step_ms(self, case, step):
        once = step.get("limit_ms", COMMAND_MS) if "command" in step else 0
        time = (once + step.get("wait_ms", 100)) * step.get("tries", 1) if "until" in step else once + step.get("wait_ms", 0)
        return time + (self.read_ms(case) if "after" in step else 0)

    def case_ms(self, case):
        """Longest time of a case with its restore."""
        kind = case["kind"]
        if kind == "soak" and "cycle" in case:
            cycle = sum(self.step_ms(case, step) for step in case["cycle"])
            time = min(case["cycles"] * cycle, 7 * DAY_MS)
        elif kind in ("test", "soak"):
            time = case["limit_ms"]
        elif kind == "person":
            time = COMMAND_MS + PERSON_MS
        elif kind == "restart":
            time = PERSON_MS + START_MS + COMMAND_MS
        elif kind == "permanent":
            time = 2 * PERSON_MS + START_MS + 20 * COMMAND_MS
        else:
            time = sum(self.step_ms(case, step) for step in case.get("steps", [case]) + case.get("during", []))
            time += COMMAND_MS + self.read_ms(case) if kind == "write" else 0
        if self.writes(case):
            put_back = COMMAND_MS * (len(self.off) + len(self.sets(case)) + len(case.get("restore", [])))
            time += self.read_ms(case) * 2 + RESTORE_ROUNDS * (put_back + READ_TRIES * self.read_ms(case)) + 2 * CANCEL_MS
            time += 2 * PERSON_MS if kind == "person" else 0
        return time

    def run_ms(self):
        return sum(self.case_ms(case) for case in self.cases) + RUN_EXTRA_MS

    # ---------------------------------------------------------------- stored writes (H06)
    def places(self, case, step):
        """The places that one stored command writes to."""
        area, page = step.get("range", case.get("range")), self.table.get("page")
        if area and page:
            return [f"page {n}" for n in range(area[0] // page, (area[0] + area[1] - 1) // page + 1)]
        name = f"0x{area[0]:x}" if area else step.get("place", case.get("place"))
        return [name] if name else []

    def back_writes(self, case):
        """{place: stored writes that put this case back}"""
        number = sum(any(self.class_of(command) == "stored" for command in way) for way in self.ways_back(case))
        return {place: number * case.get("writes", 1) for place in self.places(case, case) if number}

    def stored_writes(self):
        """{place: planned number of writes}"""
        count = Counter()
        for case in self.cases + ([self.resume[0]] if self.resume else []):
            tests = [(command, step) for command, role, step in self.every(case) if role == "test"]
            for command, step in tests[:len(tests) - max(len(case.get("test_values", [])) - 1, 0)]:         # one of the test values is sent
                if self.class_of(command) == "stored":
                    count.update({place: step.get("writes", case.get("writes", 1)) * case.get("cycles", 1) for place in self.places(case, step)})
            count.update(self.back_writes(case))
        return count


# -------------------------------------------------------------------- the plan of the library before the run
def check_table(table, permanent=False):
    """Refuse a plan that is wrong in itself. A typing error in a key must not switch a check off.
    permanent: a plan for the runner of permanent functions. The normal runner never takes one (P01)."""
    def need(good, where, why):
        if not good:
            raise PlanError(f"{where}: {why}")

    need(not set(table) - PLAN_KEYS, "plan", f"unknown keys {sorted(set(table) - PLAN_KEYS)}")
    need(not set(table.get("config", {})) - {"read", "set", "mask", "free"}, "config", "may have read, set, mask and free")
    need({"library", "chip", "start_writes", "commands", "cases"} <= set(table), "plan", "needs library, chip, start_writes, commands and cases")
    for r in table["commands"]:
        need(len(r) == 4 and r[2] in STRENGTH and r[3] in ("yes", "no"), f"command {r}", "must be name, args, class and confirm")
        need(permanent or r[2] != "permanent", f"command {r}", "permanent commands belong into the own runner")
    plan = Plan(table, {})
    ids = [case.get("id") for case in table["cases"]]
    need(len(set(ids)) == len(ids) and all(ids), "cases", "every case needs its own id")
    for case in table["cases"]:
        where = f"case {case['id']}"
        if permanent:
            need(case.get("kind") == "permanent" and set(case) == STEP_OF_NO_RETURN, where, f"must be of the kind permanent with the keys {sorted(STEP_OF_NO_RETURN)}")
            need("{serial}" in case["step"] and "{serial}" in case["sentence"], where, "step and sentence must hold {serial}")
            _check_commands(plan, case)
            continue
        need(case.get("kind") in KINDS, where, f"kind must be one of {KINDS}")
        for step in [case] + plan.steps(case) + [x for x in (case.get("free_address"),) if isinstance(x, dict)]:
            unread = set(step) - _keys(case, step)
            need(not unread, where, f"nobody reads the keys {sorted(unread)} here")
            wanted = [step.get(name, {}) for name in ("fields", "until", "after")] + [step.get("expect", {}).get("fields", {}), dict(enumerate(step.get("test_values", [])))]
            need(all(isinstance(value, str) or isinstance(value, list) and len(value) == 2 for part in wanted for value in part.values()), where, "a wanted value must be a text, or [lowest, highest]")
            need(not set(step.get("expect", {})) - {"code", "effect", "fields"}, where, "expect may have code, effect and fields")
            limit = step.get("limit_ms", COMMAND_MS)
            is_job = step.get("job") or case["kind"] in ("test", "soak") and step is case
            need(2000 <= limit <= (DAY_MS + JOB_EXTRA_MS if is_job else 3600000), where, "limit_ms must be 2 s to 3600 s, for a job at most 24 h and 60 s")
        _check_kind(plan, case, lambda good, why: need(good, where, why))
        _check_commands(plan, case)
        need(case["kind"] == "person" or not plan.writes(case) or plan.config.get("read") or case.get("state"), where, "changes something, so config.read or state must show it")
        need("free_address" not in case or plan.writes(case), where, "nobody asks free_address, because the case changes nothing")
    for command in table.get("config", {}).get("read", []):
        need(plan.class_of(command) == "read", f"config, {command!r}", "must be a command of the class read")


def _keys(case, step):
    """The keys that are read at this place. Any other one would be a check that never runs."""
    if step is case:
        keys = CASE_KEYS[next((name for name in ("steps", "cycle") if name in case), case["kind"])]
    elif step is case.get("free_address"):
        keys = {"command", "expect"}
    elif step.get("job") == "steps" and step.get("command"):
        keys = {"command", "job", "limit_ms", "range", "place", "writes"}
    else:
        keys = {"wait_ms", "after"} if "command" not in step else STEP_KEYS if step["command"] else STEP_KEYS - {"job"}
    others = dict(tries="until" in step, limit_ms="sample_ms" not in step, minus=step.get("expect", {}).get("fields"), cancel_ms=step.get("job") is True)
    return keys - {key for key, is_read in others.items() if not is_read}


def _check_kind(plan, case, need):
    kind = case["kind"]
    need("command" in case.get("free_address", {"command": ""}), "free_address must be a step with command and expect")
    if kind == "check":
        need(any(step.get("command") for step in [case] + plan.steps(case)), "needs a command, alone or in steps")
    elif kind == "write":
        need(len(set(case.get("test_values", []))) >= 2, "needs two different test_values, so that one differs from the start value")
    elif kind == "test":
        need("command" in case and "limit_ms" in case, "needs command and limit_ms")
        need(set(case.get("expect", {})) <= {"fields"}, "must say changed and restored=yes, so expect may have only fields")
    elif kind == "soak" and "cycle" in case:
        need(any(step.get("command") for step in case["cycle"]) and case.get("cycles", 0) >= 1, "needs a command in cycle and cycles of at least 1")
        need("cycle_ms" in case, "needs cycle_ms, the slowest allowed cycle")
    elif kind == "soak":
        need(case.get("samples", 0) >= 1 and "command" in case, "needs command and samples of at least 1")
        need("limit_ms" in case or "sample_ms" in case, "needs limit_ms or sample_ms, the slowest allowed sample")
    elif kind == "person":
        need({"command", "question", "answers", "answer", "off"} <= set(case), "needs command, question, answers, answer and off")
        need(set(case["off"]) == {"command", "answer"}, "off needs command and answer")
        need({case["answer"], case["off"]["answer"]} <= set(case["answers"]), "both right answers must be in answers")
    else:
        need("question" in case, "needs question")


def _check_commands(plan, case, where="case "):
    for why in plan.wrong(case):
        raise PlanError(f"{where}{case['id'] or ''}: {why}")


def soaked(case, seconds, cycles):
    """A soak with the length that was wished on the command line. The number of samples is fixed here, before the start (H11)."""
    if case["kind"] != "soak":
        return case
    slowest = case.get("cycle_ms", case.get("sample_ms"))
    if (seconds or cycles) and not slowest:
        raise PlanError(f"case {case['id']}: --soak-seconds and --soak-cycles need sample_ms in the plan")
    count = max(1, int(seconds * 1000 // slowest)) if seconds else cycles
    if "cycle" in case:
        return {**case, "cycles": count or case["cycles"]}
    count = count or case["samples"]
    if slowest and count * slowest > DAY_MS:
        raise PlanError(f"case {case['id']}: a job of the console lasts at most 24 h, use cycles of commands for a longer soak")
    limit = math.ceil(count * slowest) + JOB_EXTRA_MS if slowest else case["limit_ms"]
    writes = math.ceil(case.get("writes", 1) * count / case["samples"])
    return {**case, "writes": writes, "samples": count, "command": case["command"].replace("{samples}", str(count)), "limit_ms": limit}


def judged(step, ranges, where, not_tested, of_rows=False):
    """The step with the ranges of the bench file. A measured value without a range must be there, but nobody judges it.
    of_rows: the values stand in the rows of a soak job, so they belong into fields."""
    names = step.get("measured", [])
    if not names:
        return step
    known = {name: ranges[name] for name in names if name in ranges}
    open_names = [name for name in names if name not in ranges]
    not_tested += [(f"{where}: value of {name}", "no range in the bench file") for name in open_names]
    if of_rows:
        return {**step, "fields": {**step.get("fields", {}), **known}, "present": open_names}
    expect = step.get("expect", {})
    return {**step, "expect": {**expect, "fields": {**expect.get("fields", {}), **known}}, "present": open_names}


def prepare(table, bench, allow=(), skip=(), resume=None, soak_seconds=None, soak_cycles=None, max_writes=None):
    """(plan for this run, [(what is not tested, why)]). A case without its option is left out and named (H09, H16).
    resume: (case, state before it) of an older run that is put back first."""
    table = copy.copy(table)
    whole = Plan(table, bench)
    not_tested = [tuple(x) for x in table.get("not_tested", [])]
    unknown = set(skip) - {case["id"] for case in table["cases"]}
    if unknown:
        raise PlanError(f"--skip: no case {sorted(unknown)}")
    if set(allow) - set(bench["allowed_classes"]):
        raise PlanError(f"the bench file does not allow {sorted(set(allow) - set(bench['allowed_classes']))}", "rights")
    for command in whole.off + bench.get("select", []):
        if not whole.row(command):
            raise PlanError(f"off or select: {command!r} is not in commands of the plan", "bench")

    cases = []
    for case in table["cases"]:
        missing = sorted(whole.needs(case) - set(allow), key=OPTION_CLASSES.index)
        if missing:
            forbidden = [cls for cls in missing if cls not in bench["allowed_classes"]]
            why = f"the bench file does not allow {', '.join(forbidden)}" if forbidden else "needs " + " ".join("--allow-" + cls for cls in missing)
            not_tested.append((f"case {case['id']}", why))
            continue
        ranges = bench.get("ranges", {})
        case = judged(soaked(case, soak_seconds, soak_cycles), ranges, case["id"], not_tested, of_rows=case["kind"] == "soak")
        for part in ("steps", "during", "cycle"):
            if part in case:
                case = {**case, part: [judged(step, ranges, f"{part} of {case['id']}", not_tested) for step in case[part]]}
        if case["kind"] == "soak" and "fresh" not in case:
            not_tested.append((f"freshness of {case['id']}", "no flag or counter of the chip proves new data"))
        cases.append(case)
    if not cases:
        raise PlanError("no case is left, see --dry-run --full")
    table["cases"] = cases
    plan = Plan(table, bench)
    default = table["cycles_of_life"] // 100 if table.get("cycles_of_life") else 10
    plan.limit, plan.resume = default if max_writes is None else max_writes, resume
    for case in cases:                      # again, now with the length of the soak
        _check_commands(plan, case)
    _check_stored(plan, bench, cases + ([_put_back_case(plan, allow)] if resume else []))
    if bench["part_proof"] == "person":
        not_tested.append(("identity of the chip", "no ID register, a person named the part in the bench file"))
    return plan, not_tested + NEVER_TESTED


def _put_back_case(plan, allow):
    """The write-back of --restore-from needs the same rights as a case. Returns it with the commands that can go out."""
    case, before = plan.resume
    case = {**case, "restore": list(dict.fromkeys(plan.back(case, before)))}
    missing = sorted(plan.needs(case) - set(allow), key=OPTION_CLASSES.index)
    if missing:
        raise PlanError("--restore-from needs " + " ".join("--allow-" + cls for cls in missing), "rights")
    _check_commands(plan, case, "--restore-from")
    return case


def _check_stored(plan, bench, cases):
    planned = plan.stored_writes()
    place = max(planned, key=planned.get, default=None)
    if place and planned[place] > plan.limit:
        raise PlanError(f"{planned[place]} stored writes planned for {place}, --max-writes is {plan.limit}", "rights")
    first = bench.get("scratch", {}).get("address", 0)
    end = first + bench.get("scratch", {}).get("length", 0)
    for case in cases:
        steps = [step for command, role, step in plan.every(case) if role in ("test", "restore") and plan.class_of(command) == "stored"]
        for area in (step.get("range", case.get("range")) for step in steps):
            if area and not first <= area[0] <= area[0] + area[1] <= end:
                raise PlanError(f"case {case['id']}: range {list(area)} is not inside scratch of the bench file", "bench")
