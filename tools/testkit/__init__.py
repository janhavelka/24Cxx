"""Runner part of the shared testkit: talks to the console on a board, tests a chip library, puts back what it changed and gives a verdict. The script of a library needs only this:

    from testkit import BASE, main, row
"""
from .cli import main
from .plan import BASE, row

__all__ = ["BASE", "main", "row"]
