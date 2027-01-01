"""One conversation with the console: requests, their answers and their limits (H02, H04, H05)."""
from . import records
from .plan import CANCEL_MS, COMMAND_MS, PERSON_MS, START_MS
from .ports import PortLost
from .verdict import Stop

VERSION_MS, QUIET_MS, POLL_MS, OFF_AGAIN_MS = 2000, 30000, 500, 1000
NEVER = float("inf")
NOT_IN_RESULT = {"BUSY", "BAD_ARGUMENT", "CONFIRM_MISSING", "UNKNOWN_COMMAND"}      # refused before it ran, result does not show it


class SecondInterrupt(Exception):
    """Ctrl+C again: off commands without waiting, then the end."""


class Request:
    """One request that was sent and what came back for it."""

    def __init__(self, number, command, cls, on_row=None):
        self.number, self.command, self.cls, self.on_row = number, command, cls, on_row
        self.rows, self.count, self.in_order = [], 0, True
        self.accepted, self.end = [], None                  # limit_ms of each accepted

    def add_row(self, keys):
        self.in_order = self.in_order and int(keys["index"]) == self.count
        self.count += 1
        if self.on_row:                     # a long job: judged now, not kept
            self.on_row(keys)
        else:
            self.rows.append(keys)


class Answer(dict):
    """All values of an answer: the keys of its rows (also alone in of_rows) and of its done. parts: each row and done alone."""

    def __init__(self, request, job_ms=None):
        """job_ms: own limit of a job. It says accepted once with a limit that is not longer. Only an error can be its end without that."""
        self.of_rows = records.merge(request.rows)
        super().__init__({**self.of_rows, **request.end})
        self.number, self.parts, limits = request.number, [*request.rows, request.end], request.accepted
        self.rows_ok = request.in_order and int(request.end["rows"]) == request.count
        good = job_ms is None or len(limits) == 1 and 0 < limits[0] <= job_ms or not limits and request.end["code"] not in ("OK", "CANCELLED")
        self.job_wrong = "" if good else f"{request.command}: accepted with limit_ms {limits}, one of at most {job_ms} is wanted"


class Session:
    """plan: gives the class and the name of a command and the off commands. load_ms: how long a load may stay on.
    on_interrupt(): called at the first Ctrl+C. on_own(answer): judges the answers to what the session sends itself: status, cancel and off commands."""

    def __init__(self, port, first_number, plan, load_ms=None, command_ms=COMMAND_MS, on_interrupt=lambda: None, on_own=lambda answer: None):
        self.port, self.last, self.plan, self.off = port, first_number - 1, plan, list(plan.off)
        self.load_ms, self.command_ms, self.on_interrupt, self.on_own = load_ms, command_ms, on_interrupt, on_own
        self.boot, self.seq, self.floor = None, 0, 0        # records for a number below floor belong to an older start
        self.open = {}                      # {number: Request}
        self.by_hand = None                 # the job that later commands move on
        self.job_open = False
        self.last_end = None                # number of the last own end that result must show
        self.stopper = 0                    # number of the last cancel or off command: it explains CANCELLED
        self.missing = None                 # the request without an end
        self.arrived = None                 # did it arrive? None if nobody knows
        self.loads, self.next_off = {}, 0   # loads: {command: (since when it is on, off commands that are still missing)}. next_off: not before this time, also if the last try failed
        self.interrupted = False
        self.may_stop_at_once = True        # nothing was written yet, so Ctrl+C needs no restore
        self.boots, self.records, self.first, self.sent = [], 0, None, set()

    # ---------------------------------------------------------------- sending and receiving
    def send(self, command, boot=None, on_row=None):
        self.last += 1
        request = Request(self.last, command, self.plan.class_of(command), on_row)
        self.first = self.first or self.last
        self.port.write(records.request(self.last, boot or self.boot, command))
        self.sent.add(command)
        self.open[self.last] = request
        if command == "cancel" or command in self.off:
            self.stopper = self.last
        if request.cls == "load":           # its off commands are those with its name, or all
            ways = {off for off in self.off if self.plan.is_named(off, self.plan.row(command)[0])} or set(self.off)
            self.loads[command] = self.loads.get(command, [self.port.now()])[0], ways
        return request

    def take(self, line):
        """Judge one received line. True if it said something about an open request."""
        if not line.startswith("@"):
            return False                    # text for people never ends or fails anything
        record = records.decode(line)
        if record is None:
            raise Stop("stream")
        self.records += 1
        if record.boot != self.boot:
            raise Stop("restart")
        if record.seq != self.seq + 1:
            raise Stop("stream")
        self.seq += 1
        if record.type == "error":
            raise Stop({"lost": "stream", "boot": "restart"}.get(record.keys["reason"], "refused"))
        if record.type == "event" or record.req < self.floor:
            return False
        request = self.open.get(record.req)
        if request is None or not self.plan.is_named(request.command, record.cmd) and (record.cmd, record.keys.get("code")) != ("-", "UNKNOWN_COMMAND"):
            raise Stop("request")
        if record.type == "accepted":
            request.accepted.append(int(record.keys["limit_ms"]))
        elif record.type == "row":
            request.add_row(record.keys)
        else:
            self._finish(request, record.keys)
        return True

    def _finish(self, request, keys):
        if keys["code"] == "CANCELLED" and self.stopper < request.number:
            raise Stop("typed")             # the runner did not ask for it
        request.end = keys
        del self.open[request.number]
        if request.cls != "cached" and keys["code"] not in NOT_IN_RESULT:
            self.last_end = request.number
        if request.command in self.off and keys["code"] == "OK":
            self.loads = {command: (since, ways - {request.command}) for command, (since, ways) in self.loads.items() if ways - {request.command}}

    def interrupt(self):
        if self.interrupted:
            raise SecondInterrupt()
        self.interrupted = True
        self.on_interrupt()

    def stop_asked(self):
        """True after Ctrl+C, also if it came after the last wait."""
        try:
            self.port.check()
        except KeyboardInterrupt:
            self.interrupt()
        return self.interrupted

    def settle(self):
        """Judge what already waits."""
        while (line := self.port.ready()) is not None:
            self.take(line)

    # ---------------------------------------------------------------- one command
    def exchange(self, command, limit_ms=None, job=False, cancel_ms=NEVER, busy_ok=False, on_row=None):
        """Send one command, once, and wait for its end.

        job        True: a job of the console, a silent one is asked for status, Ctrl+C cancels it.
                   "steps": a job that later commands move on. Returns when it is accepted.
        command    None: wait for the end of this job.
        cancel_ms  cancel the job after this time, because the plan wants it
        busy_ok    BUSY is an answer that can be expected"""
        self.settle()
        self._switch_off_in_time()
        request = self.send(command, on_row=on_row) if command else self.by_hand
        beside = None                       # status, cancel or an off command next to the job
        self.job_open = bool(job) or self.hand_job_open()
        now, limit_ms = self.port.now(), limit_ms or self.command_ms
        job_ms = limit_ms if job is True else None
        limit, beside_limit = now + limit_ms, 0
        ask_status, stop_job = now + QUIET_MS, now + cancel_ms

        while not request.end or beside and not beside.end:
            if job == "steps" and request.accepted:
                self.by_hand = request
                return None
            now = self.port.now()
            waits_for_beside = beside and not beside.end
            if job and not waits_for_beside and now >= min(stop_job, self._load_limit()):
                beside, self.next_off = self.send("cancel" if now >= stop_job else self.off[0]), now + OFF_AGAIN_MS
                limit = beside_limit = now + CANCEL_MS
                job, waits_for_beside = False, True
            until = min(limit, beside_limit) if waits_for_beside else min(limit, ask_status, stop_job, self._load_limit()) if job else limit
            try:
                line = self.port.read(until - now)
            except KeyboardInterrupt:
                self.interrupt()
                stop_job = 0
                continue
            now = self.port.now()
            if line is None:
                if not job or waits_for_beside or now >= limit:
                    self.missing = beside if waits_for_beside and (request.end or request.accepted) else request
                    raise Stop("no_done")
                if now < min(stop_job, self._load_limit()):
                    beside, beside_limit = self.send("status"), now + COMMAND_MS
            elif self.take(line):
                ask_status = now + QUIET_MS
                if beside and beside.end:
                    answer, beside = Answer(beside), None
                    self.on_own(answer)
                    if job and not request.end and not self.plan.is_named(command, answer.get("job", "-")):
                        self.missing = request
                        raise Stop("no_done")
        self.job_open = self.hand_job_open()
        if request.end["code"] == "BUSY" and not busy_ok:
            raise Stop("typed")             # no job of this runner is open
        return Answer(request, job_ms)

    def hand_job_open(self):
        return self.by_hand is not None and self.by_hand.number in self.open

    def wait(self, ms):
        end = self.port.now() + ms
        while self.port.now() < end:
            self._switch_off_in_time()
            try:
                line = self.port.read(min(end, self._load_limit()) - self.port.now())
            except KeyboardInterrupt:
                self.interrupt()
                return
            if line is not None:
                self.take(line)

    def ask(self, question, answers):
        """The answer of the person, None after Ctrl+C. A load is not left on for a person who went away (H17)."""
        limit = max(0, min(PERSON_MS, self._load_limit() - self.port.now()))
        try:
            seen = self.port.ask(question, answers, limit)
        except KeyboardInterrupt:
            self.interrupt()
            return None
        self._switch_off_in_time()
        return seen

    # ---------------------------------------------------------------- a load has a time limit (H17)
    def _load_limit(self):
        return NEVER if not self.loads or self.load_ms is None or not self.off else max(min(since for since, _ in self.loads.values()) + self.load_ms, self.next_off)

    def _switch_off_in_time(self):
        if self.port.now() >= self._load_limit():
            self.next_off = NEVER           # not from inside
            try:
                for command in self.off:
                    self.on_own(self.exchange(command))
            finally:
                self.next_off = self.port.now() + OFF_AGAIN_MS

    # ---------------------------------------------------------------- start of a conversation
    def attach(self):
        """Clear the line and ask for version until it answers. Returns its values, None after 30 s.

        Only the answer to the last number counts. After a missing end the first number is the one without an end:
        an answer to it proves that the old request never arrived."""
        end = self.port.now() + START_MS
        again = self.missing.number if self.missing else None
        if again:
            self.last = again - 1
        self.open, self.arrived = {}, None
        while self.port.now() < end and self.last < records.LAST_NUMBER:
            try:
                self.port.write_hex("18")
                request = self.send("version", "-")
                version = self._version_answer(request, min(end, self.port.now() + VERSION_MS), again)
                if version:
                    if request.number == again:
                        self.arrived = False
                    self.open, self.floor, self.missing, self.by_hand = {}, request.number, None, None
                    return version
            except PortLost:
                if not self.port.reopen():
                    return None
            except KeyboardInterrupt:
                if self.may_stop_at_once:
                    raise
                self.interrupt()
        return None

    def _version_answer(self, request, until, again):
        while (line := self.port.read(until - self.port.now())) is not None:
            record = records.decode(line)
            if not record:
                continue                    # old lines and the start of the board
            self.records += 1
            if record.type == "error" and record.keys["reason"] == "order":
                last = int(record.keys["last"])
                self.arrived = True if last == again else None
                self.last = max(self.last, last)
                return None
            if record.type == "done" and record.req == request.number and record.cmd == "version":
                if record.boot != self.boot:
                    self.last_end = None
                    self.boots.append(record.boot)
                self.boot, self.seq = record.boot, record.seq
                return record.keys
        return None
