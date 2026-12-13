"""Validate the actual firmware's Consumer Control descriptor without hardware."""
from pathlib import Path
import re
import unittest

MAIN = Path(__file__).resolve().parents[1] / "main"


def load_source(name):
    return re.sub(r"//[^\n]*", "", (MAIN / name).read_text(encoding="utf-8"))


def parse_descriptor():
    source = load_source("bt_media_report.hpp")
    report_id = int(re.search(r"kReportId\s*=\s*(\w+)", source)[1], 0)
    body = re.search(r"kReportMap\[\]\s*=\s*\{(.*?)\}", source, re.S)[1]
    data = bytes(report_id if token.strip() == "kReportId" else int(token.strip(), 0)
                 for token in body.split(",") if token.strip())
    globals_ = {}
    usages = []
    inputs = []
    collections = []
    depth = 0
    offset = 0
    while offset < len(data):
        prefix = data[offset]
        offset += 1
        size = (0, 1, 2, 4)[prefix & 3]
        assert offset + size <= len(data), "Truncated HID item"
        value = int.from_bytes(data[offset:offset + size], "little")
        offset += size
        kind, tag = (prefix >> 2) & 3, prefix >> 4
        if kind == 1:
            globals_[tag] = value
        elif kind == 2 and tag == 0:
            usages.append(value)
        elif kind == 0:
            if tag == 10:  # Collection
                collections.append((globals_.get(0), tuple(usages), value))
                depth += 1
            elif tag == 12:
                depth -= 1
            elif tag == 8:  # Input
                inputs.append((dict(globals_), tuple(usages), value))
            else:
                raise AssertionError(f"Unexpected main item: {tag}")
            usages.clear()
    assert depth == 0, "Unclosed HID collection"
    return source, globals_, inputs, collections


class MediaReportTests(unittest.TestCase):
    def test_media_only_application(self):
        _, _, _, collections = parse_descriptor()
        self.assertEqual(collections, [(0x0C, (0x01,), 0x01)])

    def test_input_bits_and_padding(self):
        _, globals_, inputs, _ = parse_descriptor()
        self.assertEqual(globals_[8], 3)  # Report Reference ID, not a payload byte
        self.assertEqual(len(inputs), 2)
        controls, usages, flags = inputs[0]
        self.assertEqual((controls[0], controls[1], controls[2]), (0x0C, 0, 1))
        self.assertEqual((controls[7], controls[9], flags), (1, 5, 0x02))
        self.assertEqual(usages, (0xB5, 0xB6, 0xCD, 0xE9, 0xEA))
        padding, padding_usages, flags = inputs[1]
        self.assertEqual((padding[7], padding[9], flags), (3, 1, 0x03))
        self.assertEqual(padding_usages, ())
        self.assertEqual(sum(g[7] * g[9] for g, _, _ in inputs), 8)

    def test_command_encoding_matches_descriptor(self):
        source, _, inputs, _ = parse_descriptor()
        enum_source = load_source("bt_remote.hpp")
        body = re.search(r"enum class Command[^\{]*\{(.*?)\}", enum_source, re.S)[1]
        commands = {name: int(value, 0) for name, value in
                    re.findall(r"(\w+)\s*=\s*(0x[0-9A-Fa-f]+)", body)}
        encoded = {name: int(value, 0) for name, value in
                   re.findall(r"case Command::(\w+):\s*return (0x[0-9A-Fa-f]+);", source)}
        usages = inputs[0][1]
        self.assertEqual(set(commands), set(encoded))
        for name, usage in commands.items():
            self.assertEqual(encoded[name], 1 << usages.index(usage), name)
            self.assertEqual(encoded[name] & 0xE0, 0)  # Never assert padding bits
        self.assertIn("return 0;", source)  # Invalid commands cannot press anything


if __name__ == "__main__":
    unittest.main()
