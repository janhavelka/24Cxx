"""Command line of the normal runner: options, dry run, the run itself and its result (H02, H06, H10, H14, H16)."""
import argparse
import json
import random
import re
import subprocess
import sys
import time
import traceback
from pathlib import Path

from . import files, verdict
from .bench import OPTION_CLASSES, number, read_bench
from .plan import COMMAND_MS, Plan, PlanError, check_table, prepare
from .ports import Interrupts, Person, ProgramPort, ReplayError, ReplayPort, SerialPort
from .runner import Options, Runner


def plain_output():
    """A character of a plan that this window cannot show must not break the end of a run."""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")


class Parser(argparse.ArgumentParser):
    def error(self, message):
        self.print_usage(sys.stderr)
        sys.exit(blocked("options", message))


def blocked(cause, text):
    print(f"BLOCKED, {cause}: {text}")
    return verdict.EXIT_CODES[verdict.BLOCKED]


def _number(option):
    def read(text):
        try:
            return number(option, text)
        except ValueError as problem:
            raise argparse.ArgumentTypeError(str(problem)) from None
    return read


def common_options(parser):
    way = parser.add_mutually_exclusive_group()
    way.add_argument("--port", metavar="NAME", help="serial port of the board, for example COM7 or /dev/ttyACM0. Never guessed")
    way.add_argument("--replay", type=Path, metavar="FILE", help="play a stored transcript (raw.log of an older run)")
    way.add_argument("--dry-run", action="store_true", help="open nothing, list what would be sent")
    parser.add_argument("--program", nargs=argparse.REMAINDER, metavar="COMMAND", help="a console on stdin and stdout of this PC with its arguments. Must be the last option")
    parser.add_argument("--bench", type=Path, required=True, metavar="FILE", help="bench file (JSON)")
    parser.add_argument("--framework", metavar="NAME", help="framework of the firmware as version shows it, for example arduino or esp-idf")
    parser.add_argument("--fw-version", metavar="V", help="also compare the framework version")
    parser.add_argument("--expect-commit", metavar="SHA", help="40 digits of the firmware, instead of the commit of this checkout")
    parser.add_argument("--expect-version", metavar="X.Y.Z", help="library version of the firmware, instead of library.json")
    parser.add_argument("--allow-unclean", action="store_true", help="take firmware from changed files. The best verdict is then INCONCLUSIVE")
    parser.add_argument("--release", metavar="RUN_ID", help="remove the claim of this older run and stop its job. Look at the board first")
    parser.add_argument("--command-limit-s", type=_number("command_limit_s"), default=COMMAND_MS / 1000, metavar="S", help="limit of a command without its own one, 2 to 3600 (default 5)")
    parser.add_argument("--seed", type=int, metavar="N", help="order of the possible answers in questions")
    parser.add_argument("--out", type=Path, metavar="FOLDER", help="parent of the result folder (default hil_logs in the library)")


def _options(plans, script, argv):
    parser = Parser(prog=Path(script).name, description="Tests this library on a board. Without --allow options it only reads.")
    common_options(parser)
    parser.add_argument("--plan", choices=list(plans), default=next(iter(plans)), help="plan to run (default %(default)s)")
    for cls in OPTION_CLASSES:
        parser.add_argument(f"--allow-{cls}", action="store_true", help=f"also run cases with commands of the class {cls}")
    parser.add_argument("--full", action="store_true", help="allow all classes that the bench file allows")
    parser.add_argument("--skip", action="append", default=[], metavar="ID", help="leave out this case. Prevents PASS")
    parser.add_argument("--max-writes", type=_number("max_writes"), metavar="N", help="most stored writes for one place (default 1 %% of its life)")
    length = parser.add_mutually_exclusive_group()
    length.add_argument("--soak-seconds", type=_number("soak_seconds"), metavar="S", help="length of the soak cases, at most 7 days")
    length.add_argument("--soak-cycles", type=_number("soak_cycles"), metavar="N", help="number of cycles or samples of the soak cases")
    parser.add_argument("--restore-from", type=Path, metavar="FOLDER", help="first put back the state that this older run left changed")
    return parser.parse_args(argv)


# -------------------------------------------------------------------- before the port opens
def library_root(script):
    here = Path(script).resolve().parent
    return next((folder for folder in (here, *here.parents) if (folder / "library.json").exists() or (folder / ".git").exists()), here)


def git(root, *command):
    """Output of a git command, None if it failed."""
    try:
        done = subprocess.run(["git", "-C", str(root), *command], capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout.strip() if done.returncode == 0 else None


def bench_file(path, **rules):
    try:
        return read_bench(path.read_text(encoding="utf-8"), **rules)
    except (OSError, ValueError) as problem:        # BenchError is a ValueError
        raise PlanError(f"{path}: {problem}", "bench") from None


class Setup:
    """Everything that is checked before a result folder is made. Raises PlanError with its cause."""

    def __init__(self, args, table, script, **length):
        self.args, self.script, self.root = args, Path(script).resolve(), library_root(script)
        self.ways = [way for way in ("port", "program", "replay") if getattr(args, way)]
        self.bench = bench_file(args.bench, has_probe=Plan(table, {}).has_probe)
        self.table, self.old_run = table, args.release
        resume = self._read_old_run(args.restore_from) if getattr(args, "restore_from", None) else None
        self.plan, self.not_tested = prepare(table, self.bench, args.allow, getattr(args, "skip", []), resume, **length)
        self.commit = git(self.root, "rev-parse", "HEAD") or "unknown"
        changed = git(self.root, "status", "--porcelain")
        self.clean = "unknown" if changed is None else "no" if changed else "yes"
        self.expected = self._identity()
        if args.dry_run:
            return
        if len(self.ways) != 1:
            raise PlanError("exactly one of --port, --program and --replay is needed, or --dry-run")
        if args.replay and not args.replay.is_file():
            raise PlanError(f"--replay: there is no file {args.replay}")
        if not args.framework:
            raise PlanError("--framework is needed, it is a part of the identity")
        if not re.fullmatch("[0-9a-f]{40}", self.expected["commit"]):
            raise PlanError("the commit of this checkout is unknown, --expect-commit needs all 40 digits")
        if not self.expected["lib_version"]:
            raise PlanError("no version in library.json, --expect-version is needed")
        claim = files.open_claim(self.bench["board"], bool(args.port))
        if claim and self.old_run and claim.get("run_id") != self.old_run:
            raise PlanError(f"the board belongs to run {claim.get('run_id')}, see {claim['path']}", "claim")
        self.foreign_claim = claim if claim and not self.old_run else None

    def _identity(self):
        """What version must show (H03). The board comes from the bench file."""
        try:
            version = json.loads((self.root / "library.json").read_text(encoding="utf-8")).get("version")
        except (OSError, ValueError):
            version = None
        return dict(protocol="1", library=self.table["library"], lib_version=self.args.expect_version or version, commit=self.args.expect_commit or self.commit,
                    framework=self.args.framework, target=self.bench["target"], chip=self.table["chip"], start_writes=self.table["start_writes"])

    def _read_old_run(self, folder):
        """(case, state before it) that this run left changed"""
        try:
            old = files.read_json(folder / "state.json")
        except OSError as problem:
            raise PlanError(f"--restore-from: {problem}") from None
        if not old.get("open"):
            raise PlanError("--restore-from: this run left nothing changed, --release is enough")
        if (old["board"], old["library"]) != (self.bench["board"], self.table["library"]):
            raise PlanError(f"--restore-from: this was {old['library']} on board {old['board']}", "bench")
        if self.old_run not in (None, old["run_id"]):
            raise PlanError("--release and --restore-from name two runs")
        self.old_run = old["run_id"]
        return {**old["case"], "id": None}, old["before"]


# -------------------------------------------------------------------- dry run (H14)
def _wanted(case, role, step):
    """What is expected of a command, for people."""
    if case["kind"] == "permanent":
        return dict(locks="locked=no, afterwards locked=yes", content="the pattern", write=f"changed, afterwards {case['refused_code']}", step="changed, ONCE")[role]
    if role == "state":
        return "the state before, after every write and after the restore"
    expect, more = step.get("expect", {}), [f"then {step['after']}"] if "after" in step else []
    if step is case:
        expect = dict(effect="changed") if case["kind"] in ("test", "person") else dict(fields=case.get("fields", {})) if case["kind"] == "soak" else expect
        more += ["restored=yes"] if case["kind"] == "test" else [f"{case['samples']} samples"] if "samples" in case else []
    values = [f"{name}={value[0]}..{value[1]}" if isinstance(value, list) else f"{name}={value}" for name, value in expect.get("fields", {}).items()]
    return " ".join([f"code={expect.get('code', 'OK')} effect={expect.get('effect', 'none')}", *values, *more])


def listing(plan):
    """[(title, [(command, class, limit in s, what is expected)])] for every case"""
    out = []
    for case in plan.cases:
        reads = [(command, "state", {}) for command in plan.config.get("read", []) if plan.writes(case)]
        lines = [(command, plan.class_of(command), step.get("limit_ms", COMMAND_MS) / 1000, _wanted(case, role, step))
                 for command, role, step in reads + plan.every(case) if role not in ("restore", "off")]
        lines += [("(end of the job)", "-", COMMAND_MS / 1000, _wanted(case, "test", step)) for step in plan.steps(case) if step.get("command", "") is None]
        if "question" in case:
            lines.append(("(person)", "-", 300, case["question"]))
        if plan.writes(case):
            backs = [command for command, role, _ in plan.every(case) if role in ("restore", "off")]
            if case["kind"] != "person":
                backs += [command for how in plan.sets(case).values() for command in (how.values() if isinstance(how, dict) else [how])] + plan.off
            lines.append(("(restore)", "-", COMMAND_MS / 1000, "as far as needed: " + "; ".join(dict.fromkeys(backs))))
        count = f", {case['cycles']} cycles" if "cycles" in case else ""
        out.append((f"{case['id']} ({case['kind']}{count}), at most {plan.case_ms(case) / 1000:.0f} s", lines))
    return out


def dry_run(setup):
    plan = setup.plan
    print(f"DRY RUN, hardware NOT RUN, no verdict\n{setup.table['library']}, plan {setup.args.plan_name}, {len(plan.cases)} cases, at most {plan.run_ms() / 1000:.0f} s")
    sent = ["version", "help", "probe", "status", "result", *plan.bench.get("select", [])]
    sent += ["cancel"] * any("cancel_ms" in step for case in plan.cases for step in [case] + plan.steps(case))
    for title, lines in listing(plan):
        print(f"\ncase {title}")
        for command, cls, limit, expect in lines:
            print(f"  {command:<34} {cls:<8} {limit:>6g} s  {expect}")
            sent.append(command)
    writes = stored(setup, {})
    print(f"\nstored writes for one place: {writes['planned']} planned, limit {writes['limit']}")
    print("cannot be put back: " + ("; ".join(not_restorable(setup)) or "nothing"))
    print("not tested:")
    for name, why in _never_sent(plan, plan.commands, sent) + setup.not_tested:
        print(f"  {name}: {why}")
    return 0


def _never_sent(plan, rows, sent):
    """The rows of help without a command that was sent (H16). A new command of the console appears here alone."""
    used = {tuple((plan.row(command) or [command])[:2]) for command in sent}
    return [(f"command {name} {args}", "not sent") for name, args, *_ in rows if (name, args) not in used]


def stored(setup, places):
    return dict(limit=setup.plan.limit if "stored" in setup.args.allow else 0, planned=max(setup.plan.stored_writes().values(), default=0), sent=max(places.values(), default=0))


def not_restorable(setup):
    writes = setup.table["start_writes"]
    return [*setup.table.get("not_restorable", []), *([f"written at the start of the board: {writes}"] if writes != "none" else [])]


# -------------------------------------------------------------------- the run
def carry_out(setup, make_runner=Runner):
    """Steps 2 to 9 of H02, the cases and the result. Returns the exit code. No exception gets out: Python would end with 1, which means FAIL."""
    args, bench = setup.args, setup.bench
    seed = random.randrange(10**6) if args.seed is None else args.seed
    name = args.port or (" ".join(args.program) if args.program else str(args.replay))
    options = Options(list(args.allow), list(getattr(args, "skip", [])), args.allow_unclean, args.fw_version, release=bool(setup.old_run))
    shown_options = dict(allow=options.allow, skip=options.skip, allow_unclean=options.allow_unclean, seed=seed, release=args.release,
                         restore_from=str(args.restore_from) if getattr(args, "restore_from", None) else None, full=bool(getattr(args, "full", False)) and not options.skip)
    if hasattr(args, "ci_run"):
        shown_options["ci_run"] = args.ci_run

    def first_result(run_id):
        return dict(format="hil-result", format_version=1, run_id=run_id, plan=args.plan_name, library=setup.table["library"], hardware="RUN" if args.port else "SIMULATED",
                    verdict=verdict.INCONCLUSIVE, exit_code=verdict.EXIT_CODES[verdict.INCONCLUSIVE], causes=["not_saved"], options=shown_options, port=name, bench=bench)

    try:
        folder = files.Folder(args.out or setup.root / "hil_logs", setup.table["library"], bench["board"], name, first_result)
    except OSError as problem:
        return blocked("files", problem)
    folder.replaces, folder.is_replay, folder.is_real = setup.old_run, bool(args.replay), bool(args.port)
    print(f"run {folder.run_id}, result folder {folder.path}")
    if setup.foreign_claim:
        print(f"note: run {setup.foreign_claim.get('run_id')} has a claim on this board, its state may still be changed")

    runner = None
    try:
        with Interrupts() as interrupts:
            runner = _runner(setup, folder, Person(interrupts, seed), interrupts, options, make_runner)
            _run(runner, runner.port, args.replay)
            if interrupts.count:                    # Ctrl+C after the last wait
                runner.cause("interrupted")
            return _finish(setup, folder, runner, first_result(folder.run_id))
    except Exception as problem:
        return _broken_end(folder, runner, first_result(folder.run_id), problem)


def _runner(setup, folder, person, interrupts, options, make_runner):
    args, done = setup.args, []
    if args.replay:
        port = ReplayPort(args.replay.read_text(encoding="ascii").splitlines())
    elif args.program:
        port = ProgramPort(args.program, person, interrupts, folder.log.note)
    else:
        port = SerialPort(args.port, setup.bench, person, interrupts, folder.log.note)
    first_number = port.first_number() if args.replay else int(time.time())

    def tell(case, result):
        done.append(case["id"])
        print(f"[{len(done)}/{len(setup.plan.cases)}] {case['id']}: {result}", flush=True)

    runner = make_runner(setup.plan, setup.expected, options, port, first_number, folder, command_ms=args.command_limit_s * 1000, tell=tell)
    return runner


def _run(runner, port, is_replay):
    try:
        if is_replay or port.open():
            runner.run()
        else:
            runner.note(f"port: {port.problem}")
            runner.cause("port")
    except KeyboardInterrupt:                       # while the port was opened
        runner.cause("interrupted")
    except ReplayError as difference:
        print(f"the transcript does not fit: {difference}")
        runner.note(str(difference))
        runner.cause("stream")
    except Exception as problem:                    # while the port was opened, run() catches its own
        runner.broken(problem)
    if is_replay and port.left_over():
        runner.note(f"the transcript goes on with {port.left_over()[0]!r}")
        runner.cause("stream")
    port.close()


def _found(runner):
    """What the runner knows about the run: verdict, causes, cases and notes."""
    report = runner.report()
    return dict({name: report[name] for name in ("verdict", "exit_code", "causes", "machine_verdict")}, notes=runner.notes, error=runner.error,
                cases=[{name: value for name, value in book.items() if value != [] or name != "steps"} for book in runner.cases.values()],
                **{name: report[name] for name in ("permanent_now", "uncertain") if name in report})


def _broken_end(folder, runner, result, problem):
    """The runner broke before or after the run itself. What it found until then stays."""
    result.update(causes=["not_saved", "runner_error"], error=traceback.format_exc())
    if runner:
        runner.cause("not_saved")
        runner.broken(problem)
        result.update(_found(runner))
        if runner.restore in ("open", "not_equal"):
            print(f"STILL CHANGED: the state before is in {folder.path / 'state.json'}. Next: --restore-from {folder.path}")
    _tell_permanent(result)
    print(f"{result['error']}\n{result['verdict']} (exit code {result['exit_code']}), runner_error: {verdict.CAUSES['runner_error'][1]}")
    try:
        files.write_whole(folder.result, result)
    except OSError as problem:
        print(f"the result could not be saved: {problem}")
    return result["exit_code"]


def _finish(setup, folder, runner, result):
    """Close the raw file, replace result.json once and say how it ended (H10)."""
    folder.end_claim(nothing_left=not runner.open and runner.restore != "not_equal")
    raw = folder.log.close()
    if folder.failed:
        runner.cause("not_saved")
    line, plan = runner.line, setup.plan
    left, script = runner.left(), setup.script
    result.update(
        started_utc=files.stamp(folder.started), ended_utc=files.stamp(files.utc_now()),
        runner=dict(name=script.name, rules="hil/v1", commit=setup.commit, clean=setup.clean, sha256=files.sha256(script), testkit=_kit_version()),
        identity=dict(expected=runner.expected, reported=_reported(runner.version), image_sha256=None), boots=line.boots,
        requests=[line.first, line.last] if line.first else [], records=line.records,
        stored_writes=stored(setup, runner.places), restore=dict(result=runner.restore, left=left, not_restorable=not_restorable(setup)),
        soak=runner.soak, lost_answer=runner.lost_answer,
        not_tested=[dict(name=name, reason=why) for name, why in _never_sent(plan, [(r.get("name"), r.get("args")) for r in runner.help], line.sent) + setup.not_tested], raw=raw, **_found(runner))
    try:
        files.write_whole(folder.result, result)
    except OSError as problem:
        runner.cause("not_saved")
        result.update(_found(runner))
        print(f"the result could not be saved: {problem}")
    _tell_end(folder, runner, result)
    return result["exit_code"]


def _reported(version):
    return version and {name: value for name, value in version.items() if name not in ("code", "detail", "effect", "rows")}


def _kit_version():
    lock = Path(__file__).with_name("testkit.lock.json")
    return files.read_json(lock).get("version", "unknown") if lock.exists() else "not a copy"


def _tell_end(folder, runner, result):
    print(f"\n{result['verdict']} (exit code {result['exit_code']}), hardware {result['hardware']}")
    for name in result["causes"]:
        print(f"  {name}: {verdict.CAUSES[name][1]}")
    for note in runner.notes:
        print(f"  note: {note}")
    if runner.error:
        print(runner.error)
    print(f"restore: {result['restore']['result']}")
    for x in result["restore"]["left"]:
        print(f"  STILL CHANGED {x['name']}: was {x['old']}, last seen {x['last']}")
    if folder.claimed and (runner.open or runner.restore == "not_equal"):
        print(f"  the board stays claimed. Next: --restore-from {folder.path}, or --release {folder.run_id} after a look at the board")
    _tell_permanent(result)
    print(f"not tested: {len(result['not_tested'])} points, see {folder.result}")


def _tell_permanent(result):
    if "permanent_now" in result:
        print(f"PERMANENT NOW: {result['permanent_now'] or 'nothing'}\nUNCERTAIN: {result['uncertain'] or 'nothing'}")


# -------------------------------------------------------------------- entry point
def main(plans, script, argv=None):
    """plans: {name: plan, or a function that makes it from the bench file}. The first one is the default. Returns the exit code."""
    plain_output()
    args = _options(plans, script, argv)
    args.plan_name = args.plan
    try:
        table, bench = plans[args.plan], bench_file(args.bench, has_probe=None)
        if callable(table):
            try:
                table = table(bench)
            except KeyError as name:
                raise PlanError(f"the plan needs {name}, the bench file does not have it", "bench") from None
        check_table(table)
        args.allow = [cls for cls in OPTION_CLASSES if getattr(args, f"allow_{cls}") or args.full and cls in bench["allowed_classes"]]
        setup = Setup(args, table, script, soak_seconds=args.soak_seconds, soak_cycles=args.soak_cycles, max_writes=args.max_writes)
        if args.dry_run:
            return dry_run(setup)
    except PlanError as problem:
        return blocked(problem.cause, problem)
    except Exception as problem:            # in the plan of the library. Without this Python ends with 1, which means FAIL
        traceback.print_exc()
        return blocked("start", f"{type(problem).__name__}: {problem}")
    return carry_out(setup)
