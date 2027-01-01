"""What a run keeps on disk: the result folder (H10), the claim of the board (H13) and the ledger of permanent steps (P05)."""
import datetime
import hashlib
import json
import os
import re
import secrets
import time
from pathlib import Path

LOG_BYTES = 32 * 1024 * 1024        # raw.log keeps two files of this size
CYCLE_BYTES = 1024 * 1024           # longest cycle that is kept for the first bad one


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc)


def stamp(moment):
    return moment.strftime("%Y-%m-%dT%H:%M:%SZ")


def write_whole(path, data):
    """Replace a JSON file in one step. After a crash or on a full disk the old one is still there."""
    temporary = path.with_name(path.name + ".new")
    try:
        with open(temporary, "w", encoding="ascii", newline="\n") as f:
            json.dump(data, f, indent=1)
            f.write("\n")
            f.flush()
            os.fsync(f.fileno())
        for attempt in range(20):
            try:
                os.replace(temporary, path)
                return
            except PermissionError:         # on Windows a virus scanner may hold the file for a moment
                if attempt == 19:
                    raise
                time.sleep(0.1)
    except OSError:
        temporary.unlink(missing_ok=True)
        raise


def write_new(path, data):
    """Create a JSON file that must not exist yet. Two runners at once: only one gets it, the other one a FileExistsError."""
    with open(path, "x", encoding="ascii", newline="\n") as f:
        json.dump(data, f, indent=1)
        f.flush()
        os.fsync(f.fileno())


def read_json(path):
    """The content, or an empty table if the file is damaged."""
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except ValueError:
        return {}


class RawLog:
    """The transcript of the run, written line by line. Keeps the newest two files and the first bad cycle, counts the rest."""

    def __init__(self, folder, limit=LOG_BYTES):
        self.folder, self.limit, self.dropped, self.failed = folder, limit, 0, False
        self.path, self.old, self.bad = folder / "raw.log", folder / "raw.old.log", folder / "raw.bad.log"
        self.file, self.size = open(self.path, "xb"), 0
        self.cycle, self.cycle_size = [], 0

    def note(self, text):
        line = text.encode("ascii", "replace") + b"\n"
        if self.cycle_size < CYCLE_BYTES:
            self.cycle.append(line)
            self.cycle_size += len(line)
        if self.failed:
            return
        try:
            if self.size + len(line) > self.limit:
                self._turn()
            self.file.write(line)
            self.file.flush()               # a killed runner leaves everything up to here
            self.size += len(line)
        except OSError:
            self.failed = True              # the run ends as not_saved, the restore still goes on

    def _turn(self):
        self.file.close()
        if self.old.exists():
            self.dropped += self.old.stat().st_size
        os.replace(self.path, self.old)
        self.file, self.size = open(self.path, "xb"), 0

    def new_cycle(self):
        self.cycle, self.cycle_size = [], 0

    def bad_cycle(self):
        try:
            if not self.bad.exists():
                self.bad.write_bytes(b"".join(self.cycle))
        except OSError:
            self.failed = True

    def close(self):
        """What the result says about the raw files."""
        try:
            self.file.close()
        except OSError:
            self.failed = True
        out = dict(file=self.path.name, bytes=0, sha256=None, dropped=self.dropped)
        try:
            for path in (self.path, self.old, self.bad):
                if path.exists():
                    shown = dict(file=path.name, bytes=path.stat().st_size, sha256=sha256(path))
                    if path == self.path:
                        out.update(shown)
                    else:
                        out.setdefault("more", []).append(shown)
        except OSError:
            self.failed = True
        return out


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        while piece := f.read(1 << 20):
            digest.update(piece)
    return digest.hexdigest()


def claims_folder():
    return Path.home() / ".hil-claims"


def claim_file(board, is_real):
    """A program on this PC has its own claim, so a simulation never takes away the one of the real board."""
    return claims_folder() / f"{board}{'' if is_real else '-program'}.json"


def ledger_folder():
    return Path.home() / ".hil-ledger"


class Folder:
    """The folder of one run. result.json says INCONCLUSIVE from the first moment and is replaced once, at the end."""

    def __init__(self, out, library, board, port, first_result):
        """first_result(run_id): content of result.json until the end. Raises OSError if something cannot be made."""
        self.board, self.library, self.port, self.replaces, self.is_replay = board, library, port, None, False
        self.is_real = True                 # False: a program or a replay. It leaves nothing in the ledger of the person
        out = Path(out)
        out.mkdir(parents=True, exist_ok=True)
        self.started = utc_now()
        name = re.sub(r"[^a-z0-9]+", "", library.lower())
        for attempt in range(5):
            self.run_id = f"{self.started:%Y%m%dT%H%M%SZ}-{name}-{secrets.token_hex(2)}"
            self.path = out / self.run_id
            try:
                self.path.mkdir()
                break
            except FileExistsError:
                if attempt == 4:
                    raise
        self.result = self.path / "result.json"
        write_new(self.result, first_result(self.run_id))
        write_new(self.path / "state.json", dict(run_id=self.run_id, board=board, library=library, open=False))
        self.log = RawLog(self.path)
        self.claimed = False
        self.new_cycle, self.bad_cycle = self.log.new_cycle, self.log.bad_cycle

    @property
    def failed(self):
        return self.log.failed

    # ---------------------------------------------------------------- the state before a case (H08)
    def save_before(self, case, before):
        """On disk before the first write of the case. Raises OSError."""
        kept = {name: value for name, value in case.items() if name in ("id", "kind", "field", "own", "free", "set", "restore", "state", "question", "answers", "answer", "off", "range", "place", "writes")}
        kept["own"] = sorted({*case.get("own", []), *(name for part in ("steps", "during", "cycle") for step in case.get(part, []) for name in step.get("after", {})), *case.get("after", {})})
        write_whole(self.path / "state.json", dict(run_id=self.run_id, board=self.board, library=self.library, open=True, saved_utc=stamp(utc_now()), case=kept, before=before))
        self._update_claim("changed")

    def save_equal(self):
        """The state is back. A lost note is only more careful than needed."""
        try:
            path = self.path / "state.json"
            write_whole(path, {**read_json(path), "open": False})
            self._update_claim("equal")
        except OSError:
            self.log.failed = True

    def save_steps(self, steps):
        """Locks and content before permanent steps (P04). Raises OSError."""
        write_whole(self.path / "state.json", dict(run_id=self.run_id, board=self.board, library=self.library, open=False, saved_utc=stamp(utc_now()), steps=steps))

    # ---------------------------------------------------------------- claim of the board (H13)
    def _claim(self, state):
        return dict(run_id=self.run_id, library=self.library, port=self.port, pid=os.getpid(), folder=str(self.path.resolve()), state=state)

    def claim_path(self):
        return claim_file(self.board, self.is_real)

    def claim(self):
        """True if the board is ours now. Only a claim that the person named may be replaced. Raises OSError."""
        if self.is_replay:              # no board is touched
            return True
        path = self.claim_path()
        path.parent.mkdir(parents=True, exist_ok=True)
        if self.replaces and path.exists() and read_json(path).get("run_id") == self.replaces:
            path.unlink()
        try:
            write_new(path, self._claim("equal"))
        except FileExistsError:
            return False
        self.claimed = True
        return True

    def _update_claim(self, state):
        if self.claimed:
            write_whole(self.claim_path(), self._claim(state))

    def end_claim(self, nothing_left):
        """The claim goes away when nothing is left changed."""
        try:
            if self.claimed and nothing_left:
                self.claim_path().unlink()
            elif self.claimed:
                self._update_claim("changed")
        except OSError:
            self.log.failed = True

    # ---------------------------------------------------------------- ledger of permanent steps (P05)
    serial = None

    def ledger_path(self):
        return (ledger_folder() if self.is_real else self.path) / f"{self.library.lower()}-{self.serial}.json"

    def in_ledger(self, step):
        path = self.ledger_path()
        if not path.exists():
            return False
        ledger = read_json(path)
        return "steps" not in ledger or any(x.get("step") == step for x in ledger["steps"])     # a damaged ledger allows nothing

    def add_to_ledger(self, step):
        """On disk before the step is sent. Raises OSError."""
        path = self.ledger_path()
        path.parent.mkdir(parents=True, exist_ok=True)
        steps = read_json(path)["steps"] if path.exists() else []
        write_whole(path, dict(library=self.library, serial=self.serial, steps=steps + [dict(step=step, run_id=self.run_id, utc=stamp(utc_now()))]))


def open_claim(board, is_real):
    """The claim that somebody holds on this board, or None."""
    path = claim_file(board, is_real)
    return {"path": str(path), **read_json(path)} if path.exists() else None
