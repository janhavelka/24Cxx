"""Three ways to a console: a serial port, a program on this PC and a stored transcript.

All of them have the same calls. Time is in milliseconds of a monotonic clock.
  now()                 the time
  write(line)           send one request, a line end is added
  write_hex("18")       send single bytes
  ready()               a line that already waits, or None
  check()               raises KeyboardInterrupt if Ctrl+C came after the last wait
  read(wait_ms)         the next line, or None after this time. A line that is not printable ASCII comes as "" (it is only recorded)
  ask(question, answers, limit_ms)   the answer of the person, "" if there is none
  reopen()              open a lost port again, for up to 30 s. True if it worked
  lost                  True after the port was lost
A port that is gone raises PortLost, Ctrl+C raises KeyboardInterrupt, both only out of these calls.
"""
import math
import os
import queue
import random
import signal
import subprocess
import sys
import threading
import time

from .plan import PERSON_MS
from .verdict import Stop

OPEN_MS = 30000
SLICE_S = 0.05                  # how long a wait may overlook Ctrl+C
RECEIVE_BUFFER = 256 * 1024     # for Windows, its default of 4 KiB is full after 0.4 s at 115200 baud
LONGEST_LINE = 4096             # the rest of a longer line is dropped, it is no record anyway
WAITING_CHUNKS = 65536          # received pieces that may wait while the runner is busy


class PortLost(Stop):
    """Reading or writing the port failed."""
    def __init__(self):
        super().__init__("port_lost")


class LineCutter:
    """Makes lines out of received pieces of any size."""

    def __init__(self):
        self.rest = bytearray()

    def feed(self, data):
        *ends, rest = data.split(b"\n")
        lines = []
        for end in ends:
            lines.append((bytes(self.rest) + end).rstrip(b"\r")[:LONGEST_LINE])
            self.rest.clear()
        self.rest += rest[:max(0, LONGEST_LINE - len(self.rest))]
        return lines


def is_text(line):
    return all(0x20 <= c <= 0x7e for c in line)


def as_text(line):
    """What the runner gets for a received line. A damaged record must stay one, other damaged bytes are only recorded."""
    if is_text(line):
        return line.decode("ascii")
    return line.decode("ascii", "replace") if line[:1] == b"@" else ""


def as_note(line):
    """The received line in the form of the transcripts."""
    return "< " + line.decode("ascii") if is_text(line) else "<x " + line.hex()


# -------------------------------------------------------------------- Ctrl+C and the person
class Interrupts:
    """Counts Ctrl+C, so that it is never noticed in the middle of a file write, only while the runner waits."""

    def __init__(self):
        self.count = 0

    def __enter__(self):
        self.old = signal.signal(signal.SIGINT, self.hit)
        return self

    def __exit__(self, *_):
        signal.signal(signal.SIGINT, self.old)

    def hit(self, *_):
        self.count += 1

    def check(self):
        if self.count:
            self.count -= 1
            raise KeyboardInterrupt


class Person:
    """Asks on the terminal. An own thread reads the keyboard, so that a question can have a time limit."""

    def __init__(self, interrupts, seed=None, source=None):
        self.interrupts, self.dice, self.source = interrupts, random.Random(seed), source or sys.stdin
        self.typed, self.thread = queue.Queue(), None

    def _read(self):
        while True:
            line = self.source.readline()
            if line:
                self.typed.put(line.strip())
            elif self.source.isatty():              # Ctrl+C on Windows looks like an end of the input
                time.sleep(SLICE_S)
            else:
                self.typed.put(None)
                return

    def ask(self, question, answers, limit_ms):
        if not self.thread:
            self.thread = threading.Thread(target=self._read, daemon=True)
            self.thread.start()
        elif self.source.isatty():
            while not self.typed.empty():           # typed before the question was there
                self.typed.get()
        answers = self.dice.sample(answers, len(answers))
        print("\n" + question + (f"\n  possible answers: {', '.join(answers)}" if len(answers) > 1 else ""), flush=True)
        end = time.monotonic() + limit_ms / 1000
        while time.monotonic() < end:
            self.interrupts.check()
            try:
                answer = self.typed.get(timeout=SLICE_S)
            except queue.Empty:
                continue
            if answer is not None:
                return answer
            self.typed.put(None)                    # nobody is there, also not for the next question
            break
        print("  no answer")
        return ""


# -------------------------------------------------------------------- real console
class LivePort:
    """What a serial port and a program have in common. A thread reads all the time, so a slow PC loses nothing."""
    open_ms = OPEN_MS

    def __init__(self, person, interrupts, note):
        """note(text) records one line of the transcript."""
        self.person, self.interrupts, self.note = person, interrupts, note
        self.lost, self.line_queue, self.noted_at = False, [], self.now()
        self.chunks, self.cutter, self.link = queue.Queue(WAITING_CHUNKS), LineCutter(), None

    # what a kind of port must have
    def connect(self):
        """Open it and return an object with read(), write(data) and close(). Raises OSError."""
        raise NotImplementedError

    def now(self):
        return time.perf_counter() * 1000         # monotonic has steps of 16 ms on Windows

    # opening and closing
    def open(self):
        """Try for up to open_ms. True if it worked."""
        end = self.now() + self.open_ms
        while True:
            if not self.lost:               # a lost port is opened again all the same, for the restore. The next wait sees the Ctrl+C
                self.interrupts.check()
            try:
                self.link = self.connect()
                break
            except OSError as problem:
                self.problem = str(problem)
            if self.now() >= end:
                return False
            time.sleep(0.25)
        self.lost, self.cutter, self.chunks, self.line_queue = False, LineCutter(), queue.Queue(WAITING_CHUNKS), []
        threading.Thread(target=self._receive, args=(self.link, self.chunks), daemon=True).start()
        return True

    def reopen(self):
        self.close()
        worked = self.open()
        self._note("! port_open" if worked else "! port_gone")
        return worked

    def close(self):
        link, self.link = self.link, None
        if link:
            link.close()
            while self._collect(0):
                pass
            for line in self.line_queue + ([bytes(self.cutter.rest)] if self.cutter.rest else []):
                self._note(as_note(line))
            self.line_queue = []

    @staticmethod
    def _receive(link, chunks):
        """The reading thread. None in the queue says that the port is gone."""
        try:
            while True:
                data = link.read()
                if data is None:
                    break
                if data:
                    chunks.put(data, timeout=60)        # full: the runner hangs. The lost bytes show as a gap in seq
        except (OSError, queue.Full, TypeError, AttributeError):    # pyserial raises the last two if it is closed while it reads
            pass
        chunks.put(None)

    # transcript
    def _note(self, text):
        self.note(text)
        self.noted_at = self.now()

    def _pause(self, extra=0):
        """Time since the last line of the transcript. The runner has waited so long."""
        ms = math.floor(self.now() - self.noted_at) + extra
        if ms > 0:
            self._note(f"~ {ms}")

    # sending
    def write(self, line):
        self._send(line.encode("ascii") + b"\n", "> " + line)

    def write_hex(self, text):
        self._send(bytes.fromhex(text), ">x " + text)

    def _send(self, data, note):
        self._note(note)
        try:
            if self.link is None:
                raise OSError("port is closed")
            self.link.write(data)
        except OSError:
            self._gone()

    def _gone(self):
        self.lost = True
        self._note("! port_lost")
        raise PortLost()

    # receiving
    def _collect(self, wait_s):
        """Move received bytes to the lines. False if nothing came."""
        try:
            data = self.chunks.get(timeout=wait_s) if wait_s > 0 else self.chunks.get_nowait()
        except queue.Empty:
            return False
        if data is None:
            self.lost = True
            return False
        self.line_queue += self.cutter.feed(data)
        return True

    def _next(self):
        line = self.line_queue.pop(0)
        self._note(as_note(line))
        return as_text(line)

    def check(self):
        try:
            self.interrupts.check()
        except KeyboardInterrupt:
            self._note("! ctrl_c")
            raise

    def ready(self):
        while not self.line_queue and self._collect(0):
            pass
        return self._next() if self.line_queue else None

    def read(self, wait_ms):
        end = self.now() + wait_ms
        while True:
            self.check()
            left = end - self.now()
            late = not self.line_queue and self._collect(min(left / 1000, SLICE_S)) and left > 0 and self.now() > end
            if self.line_queue and not late:
                self._pause()
                return self._next()
            if self.lost:
                self._gone()
            if left <= 0 or late:               # what came after the end is for the next read
                self._pause(extra=2)            # surely past the limit, also after rounding
                return None

    def ask(self, question, answers=(), limit_ms=PERSON_MS):
        self._note("? " + question)
        try:
            answer = self.person.ask(question, answers, limit_ms)
        except KeyboardInterrupt:
            self._note("! ctrl_c")
            raise
        self._note("= " + answer.encode("ascii", "replace").decode())
        return answer


class SerialPort(LivePort):
    """A real port through pyserial, which is imported only here."""

    def __init__(self, name, bench, person, interrupts, note):
        super().__init__(person, interrupts, note)
        self.name, self.bench = name, bench

    def open(self):
        try:
            import serial  # noqa: F401
        except ImportError:
            self.problem = "a real port needs pyserial: pip install pyserial"
            return False
        return super().open()

    def connect(self):
        import serial
        port = serial.Serial()                      # without a name it stays closed, so the lines are set before it opens
        port.port, port.baudrate = self.name, self.bench["baud"]
        port.dtr, port.rts = self.bench["dtr"], False
        port.timeout, port.write_timeout = SLICE_S, 2
        if os.name == "posix":
            port.exclusive = True                   # on Windows a port is always exclusive
        port.open()                                 # its errors are OSError
        if hasattr(port, "set_buffer_size"):
            port.set_buffer_size(rx_size=RECEIVE_BUFFER)
        return SerialLink(port)


class SerialLink:
    def __init__(self, port):
        self.port = port

    def read(self):
        return self.port.read(max(1, self.port.in_waiting))

    def write(self, data):
        self.port.write(data)

    def close(self):
        self.port.close()


class ProgramPort(LivePort):
    """A program that is a console on stdin and stdout: the shipped console of a library on this PC (H01)."""
    open_ms = 0             # a program that does not start now will not start later

    def __init__(self, command, person, interrupts, note):
        super().__init__(person, interrupts, note)
        self.command = command

    def connect(self):
        return ProgramLink(self.command)

    def ask(self, question, answers=(), limit_ms=PERSON_MS):
        """A program has no reset button. The wanted restart is done here, nobody has to type."""
        if tuple(answers) != ("done",):
            return super().ask(question, answers, limit_ms)
        self._note("? " + question)
        self.close()
        restarted = self.open()
        self._note("= done" if restarted else "= ")
        return "done" if restarted else ""


class ProgramLink:
    def __init__(self, command):
        # an own group: Ctrl+C is for the runner, which still needs the program for the restore
        own_group = dict(creationflags=subprocess.CREATE_NEW_PROCESS_GROUP) if os.name == "nt" else dict(start_new_session=True)
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0, **own_group)

    def read(self):
        return self.process.stdout.read(65536) or None

    def write(self, data):
        while data:
            data = data[self.process.stdin.write(data):]

    def close(self):
        self.process.kill()
        self.process.wait()                         # the reading thread sees the end of stdout and stops
        try:
            self.process.stdin.close()
        except OSError:
            pass


# -------------------------------------------------------------------- stored transcript
class ReplayError(BaseException):
    """The runner did something else than the transcript. Not an Exception, so the runner does not take it for a fault that it must clean up after."""


class ReplayPort:
    """Plays a transcript (transcript_format in vectors.json). Its time is simulated. pieces: sizes of the received pieces, for tests."""

    def __init__(self, lines, pieces=None):
        self.lines, self.pieces, self.place, self.time, self.pause, self.lost = lines, pieces, 0, 0, 0, False
        self.cutter = LineCutter()

    def first_number(self):
        """Number of the first request of the transcript."""
        return next((int(line.split()[1][1:]) for line in self.lines if line.startswith("> @")), 1)

    def left_over(self):
        """Lines that only the runner could have caused and that it did not reach."""
        return [line for line in self.lines[self.place:] if line[0] not in "<~"]

    def now(self):
        return self.time

    def _next(self):
        return self.lines[self.place] if self.place < len(self.lines) else ""

    def _expect(self, text):
        self.pause = 0
        while self._next()[:1] == "~":
            self.place += 1
        if self._next() == "! port_lost" and text[0] == ">":
            self._lose()
        if self._next() != text:
            raise ReplayError(f"line {self.place + 1}: the runner did {text!r}, the transcript has {self._next()!r}")
        self.place += 1

    def _lose(self):
        self.place += 1
        self.lost = True
        raise PortLost()

    def write(self, line):
        self._expect("> " + line)

    def write_hex(self, text):
        self._expect(">x " + text)

    def check(self):
        if self._next() == "! ctrl_c":
            self.place += 1
            raise KeyboardInterrupt

    def ready(self):
        return self.read(0) if not self.pause and self._next()[:1] == "<" else None

    def read(self, wait_ms):
        end = self.time + max(wait_ms, 0)
        while True:
            if self.pause:
                step = min(self.pause, end - self.time)
                self.time, self.pause = self.time + step, self.pause - step
                if self.pause:
                    return None
            self.check()
            event = self._next()
            if not event:
                self.time = end
                return None
            if event == "! port_lost":
                self._lose()
            if event[0] not in "~<":
                raise ReplayError(f"line {self.place + 1}: the runner waits, the transcript has {event!r}")
            self.place += 1
            if event[0] == "~":
                self.pause = int(event[2:])
            else:
                return self._receive(bytes.fromhex(event[3:]) if event[1] == "x" else event[2:].encode("ascii"))

    def _receive(self, line):
        data, got = line + b"\r\n", []
        while data:
            size = self.pieces() if self.pieces else len(data)
            got += self.cutter.feed(data[:size])
            data = data[size:]
        return as_text(got[0])

    def reopen(self):
        event = self._next()
        if event not in ("! port_open", "! port_gone"):
            raise ReplayError(f"line {self.place + 1}: the runner opens the port again, the transcript has {event!r}")
        self.place += 1
        self.lost = event == "! port_gone"
        return not self.lost

    def ask(self, question, answers=(), limit_ms=PERSON_MS):
        self._expect("? " + question)
        event = self._next()
        self.place += 1
        if event == "! ctrl_c":
            raise KeyboardInterrupt
        return event[2:]

    def close(self):
        pass
