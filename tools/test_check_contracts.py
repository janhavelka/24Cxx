"""Negative controls: check_contracts.py must report each of these changes."""
import unittest
from unittest import mock

import check_contracts as contracts

DRIVER = "include/EEPROM24Cxx/EEPROM24Cxx.h"
FACADE = "include/EEPROM24Cxx/BlockingMemory.h"
TABLE = "docs/field-helpers.md"
ROWS = "test/test_datasheet/test_datasheet.cpp"
LOCK_ROW = "    CONSTANT(cmd::IDENTIFICATION_LOCK_DATA,"
COPY = "  Status copyByte(uint32_t address, uint8_t value) { return %s(address, value, 1); }\n"


def line(path, start):
    """Return the whole line that begins with the given text."""
    return next(text for text in contracts.read(path).splitlines(True) if text.startswith(start))


class ContractTests(unittest.TestCase):
    def errors(self, check, path=None, old="", new=""):
        read = contracts.read
        if path:
            self.assertIn(old, read(path))
        with mock.patch.object(contracts, "read", lambda p: read(p).replace(old, new, 1) if p == path else read(p)):
            errors = []
            check(errors)
        return errors

    def test_each_gap_is_reported(self):
        functions, constants, writers = contracts.check_chip_functions, contracts.check_constants, contracts.check_writing_calls
        for check in (functions, constants, writers):
            self.assertEqual(self.errors(check), [])
        cases = {
            "commented constant row": (constants, ROWS, LOCK_ROW, "//" + LOCK_ROW, "IDENTIFICATION_LOCK_DATA"),
            "deleted constant row": (constants, ROWS, LOCK_ROW, "    (", "IDENTIFICATION_LOCK_DATA"),
            "inline writer": (writers, DRIVER, "private:", COPY % "startFill" + "private:", "copyByte"),
            "inline writer of the facade": (writers, FACADE, " private:", COPY % "fill" + " private:", "copyByte"),
            "writer not in its table": (writers, DRIVER, ", requestVerifiedWrite |", " |", "requestVerifiedWrite"),
            "ACK polling row": (functions, TABLE, line(TABLE, "| ACK polling"), "", "ACK polling"),
            "permanent lock row": (functions, TABLE, line(TABLE, "| Permanent lock"), "", "startLockIdentificationPagePermanently"),
            "synchronous call": (functions, TABLE, "`readOnce`", "", "readOnce"),
        }
        for name, (check, path, old, new, reported) in cases.items():
            with self.subTest(name):
                errors = self.errors(check, path, old, new)
                self.assertEqual(len(errors), 1)
                self.assertIn(reported, errors[0])


if __name__ == "__main__":
    unittest.main()
