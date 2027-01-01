"""Causes and what they mean for the verdict (H09). A verdict comes from this table only."""
FAIL, INCONCLUSIVE, BLOCKED, PASS = "FAIL", "INCONCLUSIVE", "BLOCKED", "PASS"
STRONGEST_FIRST = [FAIL, INCONCLUSIVE, BLOCKED, PASS]
EXIT_CODES = {PASS: 0, FAIL: 1, BLOCKED: 2, INCONCLUSIVE: 3}
OF_A_PERSON = {"person_no", "person_open"}      # machine_verdict leaves them out

CAUSES = {
    # before the first case
    "options": (BLOCKED, "wrong option, a number that is not finite or out of its range, a plan without a case or a request over 224 bytes"),
    "files": (BLOCKED, "result folder or files cannot be made"),
    "claim": (BLOCKED, "board in use, or an older run left a changed state"),
    "bench": (BLOCKED, "bench file missing, wrong or not matching the plan, or one of its off commands has no off=yes in help"),
    "rights": (BLOCKED, "a class of the plan is not allowed by option or bench file, or an option is not allowed by the bench file"),
    "port": (BLOCKED, "port cannot be opened within 30 s"),
    "no_answer": (BLOCKED, "no valid answer to version within 30 s"),
    "identity": (BLOCKED, "a field of version differs or is missing, or clean is not yes"),
    "help": (BLOCKED, "a command of the plan is missing in help, its class or confirm differs, or the console offers a permanent command"),
    "chip": (BLOCKED, "chip absent, other chip, other address, or an old job or measurement still runs"),
    "start": (BLOCKED, "any other fault before the first case"),
    "not_new": (BLOCKED, "permanent runner: the function is not open any more"),
    "not_confirmed": (BLOCKED, "permanent runner: wrong or no sentence"),
    "used": (BLOCKED, "permanent runner: the ledger has this step for this chip"),
    # group A: put back, then the next case
    "code": (FAIL, "another code than expected"),
    "effect": (FAIL, "another effect than expected"),
    "value": (FAIL, "a value or a key of the table is missing, or a value is out of its range"),
    "rows": (FAIL, "rows or their index do not fit to done"),
    "readback": (FAIL, "read-back is not equal to the written value"),
    "count": (FAIL, "other number of samples than planned, or failed samples"),
    "person_no": (FAIL, "the person saw something else"),
    "not_proven": (FAIL, "permanent runner: state, refused write, content or presence do not prove the step"),
    "unknown": (INCONCLUSIVE, "code as expected but effect=unknown"),
    "skipped": (INCONCLUSIVE, "a planned case was left out by option or for lack of time, or it compares with an answer that was not saved"),
    "person_open": (INCONCLUSIVE, "no answer or no known answer of the person"),
    "unclean": (INCONCLUSIVE, "run with --allow-unclean"),
    # group B: new start of the conversation, put back, end
    "restart": (FAIL, "another boot number, or a refusal with reason=boot"),
    "no_done": (FAIL, "no done inside the limit for a request that arrived, or status names another job or none"),
    "request": (FAIL, "a valid record for a request that is not open or with the name of another command"),
    "typed": (INCONCLUSIVE, "BUSY without a job of the runner, or result does not show the last command of the runner"),
    "stream": (INCONCLUSIVE, "damaged record, seq not one higher, reason=lost, or the request never arrived"),
    "refused": (INCONCLUSIVE, "error record with any other reason, the console did not run the request"),
    "port_lost": (INCONCLUSIVE, "reading or writing the port failed"),
    # end
    "restore": (FAIL, "a setting is not as before, a setting changed that the case does not name, or a write-back said OK and moved nothing"),
    "interrupted": (INCONCLUSIVE, "Ctrl+C"),
    "runner_error": (INCONCLUSIVE, "an exception in the runner or in the plan, the traceback is in error of the result file"),
    "restore_open": (INCONCLUSIVE, "a changed state could not be put back or not be proven"),
    "not_saved": (INCONCLUSIVE, "raw file or result file could not be written completely"),
}


class Stop(Exception):
    """A cause of group B: this conversation cannot go on. The text is the cause."""


def stronger(one, other):
    return min(one, other, key=STRONGEST_FIRST.index)


def verdict(causes):
    result = PASS
    for name in causes:
        result = stronger(result, CAUSES[name][0])
    return result


def machine_verdict(causes):
    return verdict(name for name in causes if name not in OF_A_PERSON)
