"""Locks the Identification Page of a 24Cxx memory FOR EVER and proves it. The chip is used up afterwards.
The board needs the firmware of examples/permanent_lock, its README says which parts fit. Usage: python tools/run_24cxx_permanent.py --help"""
import sys

from testkit import BASE, row
from testkit.permanent import main

PLAN = dict(
    library="EEPROM24Cxx", chip="24Cxx", start_writes="none",
    commands=BASE + [row("state", cls="read"), row("content", cls="read"), row("mark", cls="stored"),
                     row("write", "<data:hex 24..24>", "stored"), row("lock", "<serial:hex 8..8>", "permanent")],
    cases=[dict(id="page lock", kind="permanent", locks="state", content="content", write="write {data} confirm", step="lock {serial} confirm",
                pattern="5aa5" * 12, other="a55a" * 12, refused_code="I2C_ERROR", sentence="LOCK PAGE OF {serial} FOREVER",
                power_question="Switch the supply of board and memory off and on, then type done.")])

if __name__ == "__main__":
    sys.exit(main(PLAN, __file__))
