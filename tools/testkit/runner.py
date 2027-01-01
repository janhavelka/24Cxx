"""The run: start, cases, restore and verdict (H02 to H12)."""
import re
import traceback
from dataclasses import dataclass, field

from . import verdict
from .plan import CANCEL_MS, COMMAND_MS, DAY_MS, FREE, NOT_IN_TABLE, ONCE, READ_TRIES, REQUEST_BYTES, RESTORE_ROUNDS, PlanError, fill, fitting
from .records import FRAME_BYTES
from .session import NEVER, POLL_MS, SecondInterrupt, Session
from .verdict import Stop

GOOD_END = dict(code="OK", effect="none", rows="0")        # of version
KEPT_NOTES = 100
NEW_STARTS = 3


@dataclass
class Options:
    """What the person allowed on the command line."""
    allow: list = field(default_factory=list)
    skip: list = field(default_factory=list)
    allow_unclean: bool = False
    fw_version: str = None
    release: bool = False       # an older run may have left a job and a claim


class NoFiles:
    """Keeps nothing. files.Folder is the real one."""
    failed = False
    def claim(self): return True
    def save_before(self, case, before): pass
    def save_equal(self): pass
    def new_cycle(self): pass
    def bad_cycle(self): pass


def matches(value, wanted):
    """wanted is a text, or [lowest, highest] for a whole number."""
    if isinstance(wanted, list):
        return re.fullmatch(r"-?\d+", value or "", re.ASCII) is not None and wanted[0] <= int(value) <= wanted[1]
    return value == wanted


class Runner:
    allows_permanent = False

    def __init__(self, plan, expected, options, port, first_number, files=None, command_ms=COMMAND_MS, tell=lambda *_: None):
        """expected: identity of the firmware without the board. tell(case, result) is called after every case."""
        self.plan, self.bench, self.options, self.port, self.files, self.tell = plan, plan.bench, options, port, files or NoFiles(), tell
        self.expected = {**expected, "board": self.bench["board"]}
        wanted = options.fw_version or self.bench.get("fw_version")
        if wanted:
            self.expected["fw_version"] = wanted
        load_s = self.bench.get("load", {}).get("max_on_s")
        self.line = Session(port, first_number, plan, load_s and load_s * 1000, command_ms, self._interrupted, self._own_answer)
        self.causes, self.case, self.notes, self.error = [], None, [], None
        self.cases = {case["id"]: dict(id=case["id"], kind=case["kind"], result="NOT_RUN", ms=0, steps=[]) for case in plan.cases}
        self.version, self.help = None, []
        # what must be put back
        self.restore = "not_needed"
        self.open = None                    # (case, state before it), until the state is proven to be back
        self.before = {}                    # the state of the last open case, also after its end
        self.base = None                    # settings of the chip before the first write of the run
        self.config_fields, self.free = set(), set()
        self.now = None                     # last state that was read and is still true
        self.last_seen = {}                 # last state that was read at all
        self.want = {}                      # state as the steps of the case should have made it
        self.put_back_once = set()          # commands that a restore already sent
        self.stored = False                 # the open case has sent a stored or address command
        self.saved = {}                     # answers that a step kept with save
        self.places, self.soak, self.lost_answer = {}, None, None
        self.end_of_run = NEVER

    # ---------------------------------------------------------------- causes and report
    def cause(self, name, case=None):
        """Note a cause. It is never removed (H09). Returns False, so a check can end with it."""
        if name not in self.causes:
            self.causes.append(name)
        if case and case.get("id"):
            book, this = self.cases[case["id"]], verdict.CAUSES[name][0]
            book["result"] = this if book["result"] == "NOT_RUN" else verdict.stronger(book["result"], this)
            book["causes"] = [*(x for x in book.get("causes", []) if x != name), name]
        return False

    def note(self, text):
        if len(self.notes) < KEPT_NOTES:
            self.notes.append(text)

    def _interrupted(self):
        self.cause("interrupted", self.case)

    def _own_answer(self, answer):
        """status, cancel and off commands that no step of the plan sent. That a load was too long on is no cause, an off command that failed is one."""
        self.now = None                     # an off command by time changes what the last look has shown
        self.check(self.case or {}, answer, effect=None)

    def broken(self, problem):
        """An exception in the runner or in the plan. It is never FAIL, the board has not done anything wrong."""
        self.error = (self.error or "") + "".join(traceback.format_exception(problem))
        self.cause("runner_error", self.case)

    def report(self):
        result = verdict.verdict(self.causes)
        return dict(verdict=result, exit_code=verdict.EXIT_CODES[result], machine_verdict=verdict.machine_verdict(self.causes),
                    causes=sorted(self.causes), restore=self.restore, cases={name: book["result"] for name, book in self.cases.items()})

    def left(self):
        """What stays changed: name, old and last value."""
        if self.restore not in ("open", "not_equal") or not self.before:
            return []
        last = {**self.last_seen, **(self.want if self.now is None else {})}
        return [dict(name=name, old=old, last=last.get(name, "not read")) for name, old in self.before.items() if self.now is None or self.now.get(name) != old]

    # ---------------------------------------------------------------- sending with a note in the result
    def send(self, command, role, step=None, **how):
        """One command with its note in the result. None: a job that later commands move on was accepted."""
        if len(command) > REQUEST_BYTES - FRAME_BYTES:
            raise PlanError(f"{command!r} is too long")
        cls = self.plan.class_of(command)
        if role != "restore" and cls not in FREE and self.line.stop_asked():
            raise KeyboardInterrupt         # nothing more is changed, run_case puts back
        self.stored = self.stored or cls in ONCE and role != "restore"
        if cls == "stored":
            self._count_writes(self.case or (self.open[0] if self.open else {}), step or {}, role)
        if cls not in ("read", "clears"):
            self.now = None                 # the last state is not true any more. A cached command can change a value in the ESP32
        answer = self.line.exchange(command, **how)
        self._book(command, role, answer)
        return answer

    def _count_writes(self, case, step, role):
        """Stored writes for each place. The last guard: a test must leave room for the write-back, which itself always goes out."""
        often, back, limit = step.get("writes", case.get("writes", 1)), self.plan.back_writes(case) if role != "restore" else {}, self.plan.limit
        for place in self.plan.places(case, step):
            planned = self.places.get(place, 0) + often
            if role != "restore" and limit is not None and planned + back.get(place, 0) > limit:
                raise PlanError(f"case {case['id']}: more than {limit} stored writes for {place}")
            self.places[place] = planned

    def _book(self, command, role, answer):
        steps = self.cases[self.case["id"]]["steps"] if self.case and self.case.get("id") else []
        shown = dict(code=answer["code"], effect=answer["effect"]) if answer else dict(code="accepted")
        steps.append(dict(command=command, req=answer.number if answer else self.line.by_hand.number, **shown, role=role))

    def _compare(self, wanted, have):
        """Add wanted and real values to the last step of the result."""
        steps = self.cases[self.case["id"]]["steps"] if self.case and self.case.get("id") else []
        if steps and wanted:
            steps[-1].update(expected=wanted, actual={name: have.get(name) for name in wanted})

    def check(self, case, answer, **wanted):
        """Note the cause of a bad answer. True if it is good."""
        wrong = self.fault(answer, **wanted)
        if wrong == "value" and answer.job_wrong:
            self.note(answer.job_wrong)
        return self.cause(wrong, case) if wrong else True

    def fault(self, answer, code="OK", effect="none", fields=None, present=(), minus=None):
        """The one judge of all answers: the cause that this answer is, None if it is good. At most one, the first that fits.
        effect None: none and changed are both good. minus: an older answer, only the difference to it is compared with fields."""
        def values(name):
            """Each row that has the key counts, and done too. data.0 is the key of one row."""
            return [part[name] for part in answer.parts if name in part] or ([answer[name]] if name in answer else [])
        if not answer.rows_ok:
            return "rows"
        if answer["code"] != code or any(part.get("code", "OK") not in ("OK", code) and "for" not in part for part in answer.parts):   # for: an older command
            return "code"
        if answer["effect"] == "unknown":
            return "unknown"
        if effect is None:
            return None
        if answer["effect"] != effect:
            return "effect"
        found = {name: values(name) for name in fields or {}}
        if minus is not None:
            found = {name: [str(int(v) - int(minus[name])) for v in seen if name in minus] for name, seen in found.items()}
        self._compare(fields, {name: ", ".join(seen) or None for name, seen in found.items()})
        good = all(seen and all(matches(v, fields[name]) for v in seen) for name, seen in found.items())
        return None if good and not answer.job_wrong and all(map(values, present)) else "value"

    # ---------------------------------------------------------------- start (H02, H03, H06)
    def start(self):
        """Steps 4 to 9 of H02. Returns the cause that stops the run, or None."""
        plan, line = self.plan, self.line
        wrong = [f"case {case['id']}: {why}" for case in plan.cases for why in plan.wrong(case)]
        if wrong:
            self.note(wrong[0])
            return "options"
        needed = set().union(*map(plan.needs, plan.cases))
        if not set(self.options.allow) <= set(self.bench["allowed_classes"]) or not needed <= set(self.options.allow):
            return "rights"
        self.version = line.attach()
        if self.version is None:
            return "no_answer"
        if any(self.version.get(name) != value for name, value in {**self.expected, **GOOD_END}.items()):
            return "identity"
        if self.version.get("clean") != "yes":
            if not self.options.allow_unclean:
                return "identity"
            self.cause("unclean")
        bad = self._check_help()
        if bad:
            return bad
        if self.options.release:
            self.stop_job()
        chip = self.probe()
        if chip == "silent" and self.options.release:
            chip = self.off_and_probe()
        if chip != "same":
            return "chip"
        if any(map(plan.writes, plan.cases)) or plan.resume or self.options.release:      # a person who names a run wants its claim gone
            try:
                return None if self.files.claim() else "claim"
            except OSError as problem:
                self.note(f"claim: {problem}")
                return "files"
        return None

    def _check_help(self):
        done = self.line.exchange("help", on_row=self.help.append)
        if self.fault(done):
            return "help"
        have = [[r.get(name, "") for name in ("name", "args", "class", "confirm")] for r in self.help]
        if not self.allows_permanent and any(r[2] == "permanent" for r in have):
            return "help"
        for wanted in self.plan.commands:
            if [r for r in have if r[:2] == wanted[:2]] != [wanted]:
                self.note(f"help does not have {wanted}")
                return "help"
        for command in (command for case in self.plan.cases for command, *_ in self.plan.every(case)):
            if not self.plan.row(command) and fitting(have, command):          # the plan wants a refusal, but the console would run it
                self.note(f"help has {fitting(have, command)} for {command!r}, the plan does not")
                return "help"
        marked = [[r.get("name"), r.get("args")] for r in self.help if r.get("off") == "yes" and r.get("class") == "setting"]
        for command in self.plan.off:
            found = self.plan.row(command)
            if not found or found[:2] not in marked:
                self.note(f"{command!r} has no off=yes in help")
                return "bench"
        return None

    def stop_job(self):
        """cancel, then wait for the end of the job."""
        end = self.port.now() + CANCEL_MS
        self.line.exchange("cancel", CANCEL_MS)
        while self.line.exchange("status").get("job") != "none":
            if self.port.now() >= end:
                raise Stop("no_done")
            self.line.wait(POLL_MS)
        self.line.job_open, self.now = False, None

    def probe(self, tries=1):
        """Choose the chip if the console can, then look. same, other or silent. A bad answer does not prove another chip."""
        for command in self.bench.get("select", []):
            if self.plan.class_of(command) != "cached":
                return "other"
            wrong = self.fault(self.line.exchange(command))
            if wrong:
                if self.open:
                    self.cause(wrong, self.case)
                return "silent"
        if not self.plan.has_probe:
            return "same"
        for _ in range(tries):
            wrong = self.fault(self.line.exchange("probe", busy_ok=tries == 1), fields=self.bench["probe"])
            if wrong in (None, "value"):
                return "other" if wrong else "same"
            if self.open:
                self.cause(wrong, self.case)
        return "silent"

    def off_and_probe(self):
        """A chip that an older or broken run left measuring can refuse probe. The off commands end that."""
        for command in self.plan.off:
            self.line.exchange(command)
        return self.probe()

    # ---------------------------------------------------------------- settings of the chip (H07, H08)
    def state(self, case, role, tries=1):
        """All settings and what the case adds, as {field: value}. None if they cannot be read."""
        config, found = self.plan.config, {}
        reads = config.get("read", [])
        for i, command in enumerate(reads + case.get("state", [])):
            for _ in range(tries):
                answer = self.send(command, role)
                if self.check(case, answer):
                    break
            else:
                return None
            new = answer.of_rows
            if not new or new.keys() & found.keys():        # every field needs its own name
                self.cause("value", case)
                return None
            found.update(new)
            if i < len(reads):
                self.config_fields |= new.keys()
        for name in config.get("free", []) + case.get("free", []):
            found.pop(name, None)
        for name, mask in config.get("mask", {}).items():
            if re.fullmatch(r"\d+|0x[0-9a-fA-F]+", found.get(name, "")):
                found[name] = str(int(found[name], 0) & int(mask, 0))
        self.last_seen = found
        return found

    def begin(self, case):
        """Read the state before a case that writes, and put it on disk. False if the case cannot run."""
        before = self.state(case, "before")
        if before is None or self.line.interrupted:
            return False
        if self.base is None:
            self.base = {name: value for name, value in before.items() if name in self.config_fields}
        self.line.may_stop_at_once = False
        self.free |= set(case.get("free", []))
        if self.moved(before):              # somebody changed a setting between two cases
            self.cause("restore")
            self.put_back()
            self.cases[case["id"]]["not_run"] = "a setting had changed before this case"
            return False
        self.cases[case["id"]]["before"] = before
        if "free_address" in case:          # nobody may answer there before the address is changed
            step = case["free_address"]
            if not self.check(case, self.send(step["command"], "new address is free"), **step["expect"]):
                return False
        try:
            for command in self.plan.back(case, before):    # before anything is written
                if len(command) > REQUEST_BYTES - FRAME_BYTES or self.plan.class_of(command) not in FREE | {"setting", *self.options.allow}:
                    raise PlanError(f"the write-back {command!r} is too long or has no right")
        except PlanError as problem:
            self.broken(problem)
            return False
        if not self.save(case, before):     # without the old state on disk nothing is written
            return False
        self.set_open(case, before)
        return True

    def save(self, case, before):
        try:
            self.files.save_before(case, before)
            return True
        except OSError as problem:
            self.note(f"state before {case['id'] or 'the run'}: {problem}")
            return self.cause("not_saved", case)

    def set_open(self, case, before):
        self.open, self.before, self.restore = (case, before), before, "open"
        self.now = self.want = before
        self.put_back_once, self.stored = set(), (case, before) == self.plan.resume     # a person wants --restore-from

    def moved(self, now):
        """True if a setting is not as before the first write. From then on the whole run is what must be put back."""
        wanted = {name: value for name, value in self.base.items() if name not in self.free}
        if all(now.get(name) == value for name, value in wanted.items()):
            return False
        self.reopen(dict(id=None, kind="check", free=sorted(self.free)), wanted)
        return True

    def reopen(self, case, before):
        """Something is changed already: put it back, also if the files cannot be written."""
        self.save(case, before)
        self.set_open(case, before)
        self.now = None

    def put_back(self):
        """Each round: read, send what is needed, read. Stored and address commands only once and never without a read."""
        case, before = self.open
        if case["kind"] == "person":
            self._light_off(case)
            return
        now = self.now or self.state(case, "restored", READ_TRIES)
        for n in range(RESTORE_ROUNDS):
            if now == before:
                break
            said_good = False
            for command in self._restore_commands(case, before, now, n):
                cls = self.plan.class_of(command)
                if cls in ONCE and (command in self.put_back_once or now is None):
                    continue
                if cls in ONCE and not self.stored:     # the content only looks different, a write could hit another place
                    self.note(f"restore: {command!r} was not sent, this case stored nothing")
                    continue
                if cls not in FREE | {"setting", *self.options.allow}:
                    self.note(f"restore: {command!r} was not sent, " + ("it has no row in the table" if cls == NOT_IN_TABLE else f"it needs --allow-{cls}"))
                    continue
                self.put_back_once.add(command)
                said_good = self.check(case, self.send(command, "restore"), effect=None) and command not in self.plan.off or said_good
            old, now = now, self.state(case, "restored", READ_TRIES)
            if said_good and now is not None and now == old:                    # OK, but nothing moved. A later round may put back all the same
                self.cause("restore", case)
            self._compare(before, now or {})
        self.now = now
        if now is not None:                 # else it stays open
            self._closed(case, now == before)

    def _restore_commands(self, case, before, now, n):
        """What this round sends. Off commands go first if something is not understood."""
        wrong = {name for name in before if now is None or now.get(name) != before[name]}
        foreign = self.plan.foreign(case, wrong)
        if now is not None and foreign and self.open != self.plan.resume:       # --restore-from is there to put it back
            self.cause("restore", case)
        commands = list(self.plan.off) if n or now is None or foreign else []
        own_way = "restore" in case
        ways = [lambda command=command: fill(command, before) for command in case.get("restore", []) if wrong - foreign]
        ways += [lambda name=name: self.plan.set_command(case, name, before) for name in self.plan.sets(case) if name in (foreign if own_way else wrong)]
        for way in ways:
            try:
                commands.append(way())
            except PlanError as problem:    # the others must still go out, the read-back shows what is missing
                self.broken(problem)
        return list(dict.fromkeys(commands))

    def _closed(self, case, equal):
        self.open, self.restore = None, "equal" if equal else "not_equal"
        if equal:
            self.line.loads = {}            # what is on now was on before
            self.files.save_equal()
        else:
            self.cause("restore", case)

    def _light_off(self, case):
        """Only a person can say if the old state is back."""
        for _ in range(READ_TRIES):
            if self.check(case, self.send(case["off"]["command"], "restore"), effect=None):
                break
        seen = self.line.ask(case["question"], case["answers"])
        if seen in case["answers"]:
            self._closed(case, seen == case["off"]["answer"])

    # ---------------------------------------------------------------- steps of a case
    def step(self, case, step, role="check"):
        """One planned step. False ends the case, then comes the restore."""
        if "command" in step:               # command null: the end of the job that the steps before moved on
            answer = self._answer(case, step, role)
            if self.line.interrupted:
                return False
            if answer is None:              # a job by hand was accepted
                return True
            if not self._judge_answer(case, step, answer):
                return False
        if "wait_ms" in step and "until" not in step:
            self.line.wait(step["wait_ms"])
        if "after" in step and not self._read_back(case, step["after"]):
            return False
        return not self.line.interrupted

    def _answer(self, case, step, role):
        """The answer to judge. With until it is asked again as long as only its values are not there."""
        expect, wanted = step.get("expect", {}), step.get("until")
        for _ in range(step.get("tries", 1)):
            how = dict(limit_ms=step.get("limit_ms"), job=step.get("job", False), cancel_ms=step.get("cancel_ms", NEVER), busy_ok=expect.get("code") == "BUSY")
            if step["command"]:
                answer = self.send(fill(step["command"], self.want), role, step, **how)
                if self._may_ask_again(step, answer):
                    answer = self.send(fill(step["command"], self.want), role, step, **how)
            else:
                answer = self.line.exchange(None, **how)
                self._book(self.line.by_hand.command, "end of the job", answer)
            if self.line.interrupted or not wanted or self.fault(answer, **{**expect, "fields": wanted}) != "value":
                break
            self.line.wait(step.get("wait_ms", 100))
        return answer

    def _may_ask_again(self, step, answer):
        """One read of a soak after a complete NACK, at most 1 of 100 cycles, counted (H05, only EE871-E2)."""
        if not answer or "again" not in step or answer["code"] != step["again"] or answer["effect"] != "none" or not self.soak:
            return False
        self.soak["asked_again"] = self.soak.get("asked_again", 0) + 1
        return self.soak["asked_again"] <= self.soak["planned"] // 100 and self.plan.class_of(step["command"]) == "read"

    def _judge_answer(self, case, step, answer):
        expect, names = dict(step.get("expect", {})), list(step.get("present", []))
        command = step["command"]
        if expect.get("effect") == "changed" and command and self.plan.class_of(command) not in FREE and "restored" not in expect.get("fields", {}):
            names.append("verified")
        if "until" in step and not self.check(case, answer, **{**expect, "fields": step["until"]}):
            return False
        missing = {step[key] for key in ("minus", "same") if key in step} - set(self.saved)
        if missing:
            expect.pop("fields", None)
        if not self.check(case, answer, present=names, minus=self.saved.get(step.get("minus")), **expect):
            return False
        if missing:
            self.note(f"{case['id']}: nothing to compare with, the step that saves {', '.join(sorted(missing))} failed or did not run")
            return self.cause("skipped", case)
        if "save" in step:
            self.saved[step["save"]] = answer
        if "same" in step:
            free = {*step.get("free", []), "code", "detail", "effect", "rows"}
            old = self.saved[step["same"]]
            if {k: v for k, v in answer.items() if k not in free} != {k: v for k, v in old.items() if k not in free}:
                return self.cause("value", case)
        return self._judge_function(case, step, answer) or self.cause("value", case)

    def _judge_function(self, case, step, values):
        """A function of the plan says None if the values are good, else what is wrong. A key that is missing or is no number is wrong too."""
        if "judge" not in step:
            return True
        try:
            wrong = step["judge"](values, self.saved)
        except (KeyError, ValueError) as problem:
            wrong = f"{type(problem).__name__}: {problem}"
        if wrong is None or wrong is True:
            return True
        self.note(f"{case['id']}: {wrong or 'refused by the judge function'}")
        return False

    def _read_back(self, case, after):
        self.want = {**self.want, **after}
        self.now = self.state(case, "readback")
        if self.now is None:
            return False
        self._compare(after, self.now)
        wrong = {name for name in self.want if self.now.get(name) != self.want[name]}
        if wrong:
            return self.cause("restore" if self.plan.foreign(case, wrong) else "readback", case)
        return True

    # ---------------------------------------------------------------- kinds of cases
    def run_check(self, case):
        for step in case.get("steps", [case]):
            if not self.step(case, step):
                return

    def run_write(self, case):
        name = case["field"]
        if name not in self.want:
            self.cause("value", case)
            return
        value = next(v for v in case["test_values"] if v != self.want[name])
        if self.step(case, self.plan.write_step(case, value, self.want), "write"):
            for step in case.get("during", []):
                if not self.step(case, step):
                    return

    def run_test(self, case):
        fields = {**case.get("expect", {}).get("fields", {}), "restored": "yes"}
        self.step(case, dict(command=case["command"], limit_ms=case["limit_ms"], job=True, expect=dict(effect="changed", fields=fields)), "test")

    def run_person(self, case):
        answer = self.send(case["command"], "write")
        if not self.check(case, answer, effect="changed", present=["verified"]) or self.line.interrupted:
            return
        seen = self.line.ask(case["question"], case["answers"])
        if seen is None:                    # Ctrl+C
            return
        if seen not in case["answers"]:
            self.cause("person_open", case)
        elif seen != case["answer"]:
            self.cause("person_no", case)

    def run_restart(self, case):
        if self.line.ask(case["question"], ("done",)) != "done":
            if not self.line.interrupted:
                self.cause("person_open", case)
            return
        before, version = self.line.boot, self.line.attach()
        if version is None:
            raise Stop("no_done")
        if self.line.boot == before or version != self.version or self.probe() != "same":
            self.cause("value", case)

    def run_soak(self, case):
        self.soak, start = dict(id=case["id"], planned=case.get("cycles", case.get("samples")), counted=0, failed=0), self.port.now()
        self.files.new_cycle()
        try:
            (self._soak_cycles if "cycle" in case else self._soak_job)(case)
        finally:
            self.soak["ms"] = round(self.port.now() - start)

    def _soak_cycles(self, case):
        """Cycles of commands, at most 7 days. The planned number must be reached (H11)."""
        steps, start = self.cases[case["id"]]["steps"], self.port.now()
        while self.soak["counted"] < case["cycles"] and self.port.now() < start + 7 * DAY_MS:
            kept = len(steps)
            for step in case["cycle"]:
                if not self.step(case, step):
                    self.soak["failed"] += not self.line.interrupted
                    self.files.bad_cycle()
                    return
            self.soak["counted"] += 1
            self.files.new_cycle()
            if self.soak["counted"] > 1:    # the first cycle stands for all good ones
                del steps[kept:]
            if self.files.failed:
                return
        if self.soak["counted"] < case["cycles"]:
            self.cause("count", case)

    def _soak_job(self, case):
        """A job of the console. Its rows are judged when they come and not kept, so a long job needs no more memory."""
        soak = self.soak

        def look(row):
            bad = self._bad_row(case, row, soak["counted"])
            soak["counted"] += int(row.get("count", "1"))
            for name in bad:                # at once, the job may never end
                self.cause(name, case)
            if bad:
                soak["failed"] += 1
                self.files.bad_cycle()
            self.files.new_cycle()

        answer = self.send(case["command"], "soak", limit_ms=case["limit_ms"], job=True, on_row=look)
        if self.line.interrupted or not self.check(case, answer, **case.get("expect", {})):
            return
        if soak["counted"] != case["samples"] or answer.get("ok") != str(case["samples"]) or answer.get("failed") != "0":
            self.cause("count", case)

    def _bad_row(self, case, row, counted):
        """Causes of one row. It stands for one sample, or for count samples with their lowest and highest value (K12)."""
        many, bad = "count" in row, []
        try:
            if int(row.get("first", "" if many else counted)) != counted or int(row.get("count", "1")) < 1 or row.get("failed", "" if many else "0") != "0":
                bad.append("count")
        except ValueError:
            row["count"] = "0"
            return ["count"]
        if row.get("code", "OK") != "OK":
            return bad + ["code"]
        for name in [*case.get("fields", {}), *case.get("present", [])]:
            wanted = case.get("fields", {}).get(name)
            for key in ("min_" + name, "max_" + name) if many else (name,):
                if key not in row or wanted is not None and not matches(row[key], wanted):
                    return bad + ["value"]
        return bad if self._judge_function(case, case, row) else bad + ["value"]

    # ---------------------------------------------------------------- the run
    def run(self):
        """All of it. Always comes back with a report."""
        try:
            try:
                bad = self.start()
            except Stop as stop:
                self.note(f"start: {stop}")
                bad = "start"
            if bad:
                self.cause(bad)
            else:
                self.run_cases()
        except SecondInterrupt:
            self.blind_off()
        except KeyboardInterrupt:           # before the first write, nothing to put back
            self.cause("interrupted")
            self.blind_off()
        except Exception as problem:
            self.broken(problem)
            self.blind_off()
        if self.open:
            self.cause("restore_open", self.open[0])
        return self.report()

    def run_cases(self):
        self.end_of_run = self.port.now() + self.plan.run_ms()
        try:
            if self.plan.resume:
                self._resume(*self.plan.resume)
            for case in self.plan.cases:
                if self.must_end():
                    break
                self.run_case(case)
            self.last_look()
        except Stop as stop:
            self.after_stop(str(stop))
        if self.files.failed:
            self.cause("not_saved")

    def _resume(self, case, before):
        """--restore-from: the state of an older run comes first."""
        self.line.may_stop_at_once = False
        self.reopen(case, before)
        self.put_back()

    def must_end(self):
        return self.line.interrupted or self.open or self.files.failed or {"restore", "not_saved", "runner_error"} & set(self.causes)

    def run_case(self, case):
        book = self.cases[case["id"]]
        if case["id"] in self.options.skip or self.port.now() + self.plan.case_ms(case) > self.end_of_run:
            self.cause("skipped")
            book["result"] = "SKIPPED"
            self.tell(case, "SKIPPED")
            return
        if verdict.verdict(self.causes) == verdict.FAIL and self.plan.needs(case) & ONCE:       # maybe another chip than the plan thinks, its content is not ours
            book["not_run"] = "nothing is stored after a FAIL"
            self.tell(case, "NOT_RUN")
            return
        self.case, start = case, self.port.now()
        writes = self.plan.writes(case)
        ran = not writes or self.begin(case)
        if ran:
            try:
                getattr(self, "run_" + case["kind"])(case)
            except ValueError as problem:   # a text instead of a number
                if isinstance(problem, PlanError):
                    self.broken(problem)
                else:
                    self.cause("value", case)
            except KeyboardInterrupt:       # send() did not send. Any other one ends the run
                if not self.line.interrupted:
                    raise
            except (Stop, SecondInterrupt):
                raise
            except Exception as problem:    # the state must be put back all the same
                self.broken(problem)
            if self.line.hand_job_open():
                self.stop_job()
            if writes and self.open:
                self.put_back()
        self.case = None
        book["ms"] = round(self.port.now() - start)
        if ran and book["result"] == "NOT_RUN":
            book["result"] = "PASS"
        self.tell(case, book["result"])

    def last_look(self):
        """Settings as before the first write, no job, nobody typed a command after the last one of the runner, and nothing wrong waits. Else look again."""
        line = self.line
        for _ in range(2):
            if self.base is not None and not self.open and "restore" not in self.causes:
                now = self.state({}, "last look")
                if now is not None and self.moved(now):
                    self.cause("restore")
                    self.put_back()
            status = line.exchange("status")
            good = self.check({}, status)
            result = line.exchange("result")
            line.settle()
            if not self.check({}, result, code="NO_RESULT" if not line.last_end and result["code"] == "NO_RESULT" else "OK") or not good:
                return
            if result.get("for") == (str(line.last_end) if line.last_end else None) and status.get("job") == "none":
                return
            self.cause("typed")
            self.stop_job()

    # ---------------------------------------------------------------- after a cause of group B
    def after_stop(self, name):
        """New start of the conversation. Then the restore, but only if board, firmware and chip are the same as before."""
        line, job = self.line, self.line.job_open
        missing = line.missing if name == "no_done" else None
        try:
            for _ in range(NEW_STARTS):
                try:
                    if self.port.lost and not self.port.reopen():
                        return
                    before, version = line.boot, line.attach()
                    if version is None:
                        self.blind_off()
                        return
                    if line.boot != before:
                        self.cause("restart")
                    if version != self.version:
                        self.notes.append("another board or firmware answers, nothing was sent to it")
                        return
                    if line.boot == before:
                        if missing:
                            name, missing = self._why_no_end(missing), None
                        if job or "typed" in [name, *self.causes]:
                            self.stop_job()
                    job = False
                    self.finish()
                    return
                except Stop as again:
                    self.cause(str(again))
            self.blind_off()
        finally:
            self.cause(name, self.case)

    def _why_no_end(self, request):
        """no_done if the request arrived, stream if it never did, typed if a person was faster (H05)."""
        self.lost_answer = dict(command=request.command, req=request.number, arrived=None)
        if self.line.arrived is False:
            self.lost_answer["arrived"] = "no"
            return "stream"
        shown = self.line.exchange("result").get("for", "1")
        self.lost_answer.update(result_for=shown, arrived="yes" if self.line.arrived or request.accepted else "unknown")
        if shown == "0":
            return "typed"
        if self.line.arrived is None and not request.accepted and shown.isdigit() and int(shown) < request.number:
            return "stream"
        return "no_done"

    def finish(self):
        """The restore after a new start. One that failed before is not tried again."""
        if not self.open and (self.restore == "not_equal" or self.base is None or not self.moved({})):
            return
        self._ask_both_addresses()
        chip, self.now = self.probe(READ_TRIES), None
        if chip == "silent":
            chip = self.off_and_probe()
        if chip == "same":
            self.put_back()

    def _ask_both_addresses(self):
        """After a lost answer to a new address nobody knows where the device is, so the old and the new address are asked (H06)."""
        case = self.open[0]
        if self.lost_answer and "free_address" in case:
            self.lost_answer["who_answers"] = {command: self.line.exchange(command)["code"] for command in ("probe", case["free_address"]["command"])}

    def blind_off(self):
        """Switch loads off without waiting. The old boot number keeps this to the same start of the board."""
        if not self.open or self.line.boot is None:
            return
        case = self.open[0]
        try:
            for command in [case["off"]["command"]] if case["kind"] == "person" else self.plan.off:
                self.port.write_hex("18")
                self.line.send(command)
        except Stop:
            pass
