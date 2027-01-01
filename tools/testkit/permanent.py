"""Runner of permanent functions (P01 to P10). The chip is used up afterwards.

It is an own entry point. Nothing in the normal runner imports this file, and the normal runner refuses a console with permanent commands."""
import json
import re
import traceback
from pathlib import Path

from . import cli
from .plan import READ_TRIES, PlanError, check_table
from .runner import Runner

# P10: what the chip model must have done to the runner in CI, for exactly this commit
MODEL_FAULTS = ("lost answer", "wrong answer", "chip gone", "lock without effect", "power loss after the step")


class PermanentRunner(Runner):
    """Every step is sent at most once. The next one waits until the last one is proven."""
    allows_permanent = True

    def __init__(self, *args, serial, **more):
        super().__init__(*args, **more)
        self.serial, self.permanent_now, self.uncertain, self.current = serial, [], [], None

    # ---------------------------------------------------------------- before the first step
    def start(self):
        steps = self.plan.cases
        if any(self.files.in_ledger(case["id"]) for case in steps):         # P05
            return "used"
        bad = super().start()
        if bad:
            return bad
        before = {}
        for case in steps:
            if not self.alive():                                            # P02
                return "chip"
            locks = self.line.exchange(case["locks"])
            if self.fault(locks):                                           # only a good answer says something about the chip
                return "start"
            if locks.get("locked") != "no":                                 # P04
                return "not_new"
            content = self.line.exchange(case["content"])
            if self.fault(content):
                return "start"
            before[case["id"]] = dict(locks=locks.of_rows, content=content.of_rows)
        try:
            self.files.save_steps(before)
            if not self.files.claim():
                return "claim"
        except OSError as problem:
            self.note(f"state before the steps: {problem}")
            return "files"
        for name, values in before.items():
            print(f"{name}: now {_shown(values['locks'])}, content {_shown(values['content'])}")
        return None if self.confirmed(steps[0]) else "not_confirmed"

    def confirmed(self, case):
        """P03: function and serial number are typed once per step."""
        sentence = case["sentence"].format(serial=self.serial)
        return self.line.ask("Type the sentence: " + sentence, ()) == sentence

    def alive(self):
        answer = self.line.exchange("probe")
        return not self.fault(answer) and answer.get("serial") == self.serial

    # ---------------------------------------------------------------- one step
    def must_end(self):
        return super().must_end() or self.causes                            # P09

    def run_permanent(self, case):
        self.current = case
        if case is not self.plan.cases[0] and not self.confirmed(case):
            self.cause("person_open", case)                                 # not BLOCKED: an earlier step is already in the chip
            return
        answer = self.send(case["write"].format(data=case["pattern"]), "write")     # P04: the area is really open
        if not self.check(case, answer, effect="changed", present=["verified"]):
            return
        if not self.has(case["pattern"], case, "readback"):
            self.cause("readback", case)
            return
        if self.line.stop_asked():
            return
        try:
            self.files.add_to_ledger(case["id"])
        except OSError as problem:
            self.note(f"ledger: {problem}")
            self.cause("not_saved", case)
            return
        self.uncertain = [case["id"]]
        try:
            answer = self.send(case["step"].format(serial=self.serial), "permanent step")
        except KeyboardInterrupt:           # it came while the ledger was written, so send() did not send
            self.uncertain = []
            self.note(f"{case['id']} was not sent, but the ledger has it now")
            return
        good = self.check(case, answer, effect="changed", present=["verified"])
        if self.read_locks(case) and good and not self.line.interrupted and self.prove(case) and not self.line.interrupted:
            self.power_cycle(case)

    def has(self, data, case, role):
        """True if the area has this content for sure."""
        answer = self.send(case["content"], role)
        return not self.fault(answer) and answer.get("data") == data

    def read_locks(self, case):
        """What the chip says about the step, only if it is really this chip. Open again after it was locked: nobody knows (P08)."""
        answer, step = self.send(case["locks"], "state"), case["id"]
        locked, was = not self.fault(answer) and answer.get("locked"), step in self.permanent_now
        if self.alive() and locked in ("yes", "no"):
            self.permanent_now = [x for x in self.permanent_now if x != step] + [step] * (locked == "yes")
            self.uncertain = [step] * (locked == "no" and was)
            if locked == "yes":
                return True
        return self.cause("not_proven", case)

    def prove(self, case):
        """P06: a write is refused, the content is the same and the chip still answers."""
        refused = not self.fault(self.send(case["write"].format(data=case["other"]), "must be refused"), code=case["refused_code"])
        same = self.has(case["pattern"], case, "content")
        if self.alive() and refused and same:
            return True
        return self.cause("not_proven", case)

    def power_cycle(self, case):
        """P07: the state must also be there after board and chip were off."""
        if self.line.ask(case["power_question"], ("done",)) != "done":
            self.cause("person_open", case)
            return
        before, version = self.line.boot, self.line.attach()
        if version is None or version != self.version or self.line.boot == before:
            self.cause("not_proven", case)
        elif self.read_locks(case):
            self.prove(case)

    # ---------------------------------------------------------------- end
    def finish(self):
        """After a lost or bad answer the runner only reads (D-047)."""
        if self.uncertain and self.probe(READ_TRIES) == "same":
            self.read_locks(self.current)

    def report(self):
        out = super().report()
        del out["restore"]
        return dict(out, permanent_now=self.permanent_now, uncertain=self.uncertain)


def _shown(values):
    return " ".join(f"{name}={value}" for name, value in values.items())


def write_model_proof(path, commit, seen, ci_run=None):
    """For the CI of a library. seen: {fault: verdict of this runner against the chip model with this fault}, and "none" for the good run.
    ci_run: id of the CI run, so that a person can compare it."""
    with open(path, "w", encoding="ascii", newline="\n") as f:
        json.dump(dict(format="hil-model-proof", format_version=1, commit=commit, seen=seen, **({"ci_run": str(ci_run)} if ci_run else {})), f, indent=1)


def model_proof(path, commit):
    """P10: the good run was PASS and every fault was noticed, with exactly this commit. Returns the id of the CI run, "not named" without one."""
    try:
        proof = json.loads(path.read_text(encoding="utf-8"))
        seen = proof["seen"]
        good = (proof["format"] == "hil-model-proof" and re.fullmatch("[0-9a-f]{40}", commit) is not None and proof["commit"] == commit
                and seen["none"] == "PASS" and all(seen[fault] in ("FAIL", "INCONCLUSIVE") for fault in MODEL_FAULTS))
        run = proof.get("ci_run", "not named")
    except (AttributeError, OSError, ValueError, KeyError, TypeError):
        good = False
    if not good:
        raise PlanError("a real run needs --model-proof of a green CI run of exactly this commit")
    return run


# -------------------------------------------------------------------- command line
def main(table, script, argv=None):
    """Entry point for the script of a library that uses up a chip. table: a plan with cases of the kind permanent."""
    cli.plain_output()
    parser = cli.Parser(prog=Path(script).name, description=f"Permanent functions of {table['library']}. The chip is used up afterwards.")
    cli.common_options(parser)
    parser.add_argument("--chip-serial", required=True, help="serial number of the chip that is used up, as probe shows it")
    parser.add_argument("--step", action="append", required=True, metavar="ID", help="permanent step to do, can be repeated. There is no default")
    parser.add_argument("--model-proof", type=Path, metavar="FILE", help="file of the CI run with the chip model for exactly this commit, needed for a real port")
    args = parser.parse_args(argv)
    args.allow, args.plan_name = ["stored"], "permanent"
    try:
        ids = [case["id"] for case in table["cases"]]
        if set(args.step) - set(ids) or len(set(args.step)) != len(args.step):
            raise PlanError(f"--step must be of {ids}, each once")
        table = {**table, "cases": [case for case in table["cases"] if case["id"] in args.step]}
        check_table(table, permanent=True)
        setup = cli.Setup(args, table, script)
        if setup.bench.get("chip_serial", args.chip_serial) != args.chip_serial:
            raise PlanError("--chip-serial is not the chip_serial of the bench file", "bench")
        if args.dry_run:
            return cli.dry_run(setup)
        if args.port:
            args.ci_run = model_proof(args.model_proof, setup.expected["commit"])
            print(f"chip model: commit {setup.expected['commit']}, CI run {args.ci_run}\n"
                  "The runner cannot check who wrote this file. Compare the CI run with the one of the library before you type the sentence.")
    except PlanError as problem:
        return cli.blocked(problem.cause, problem)
    except Exception as problem:            # without this Python ends with 1, which means FAIL
        traceback.print_exc()
        return cli.blocked("start", f"{type(problem).__name__}: {problem}")

    def runner(plan, expected, options, port, first_number, files, **more):
        files.serial = args.chip_serial
        return PermanentRunner(plan, expected, options, port, first_number, files, serial=args.chip_serial, **more)
    return cli.carry_out(setup, runner)
