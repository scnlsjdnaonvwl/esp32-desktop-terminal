"""Exercise the actual firmware header via a host DLL, not a Python reimplementation.

Build with an existing MinGW g++ into build/lights_model_test.dll, then run this.
No ESP hardware, Python packages or compiler installation is needed.
"""
import ctypes
import itertools
import json
from pathlib import Path
import random
import unittest

ROOT = Path(__file__).resolve().parents[1]
FIELDS = ("on", "r", "g", "b", "brightness")
LIB = ctypes.CDLL(str(ROOT / "build" / "lights_model_test.dll"))
ARRAY = ctypes.c_ubyte * 5
LIB.lights_test_parse.argtypes = (ctypes.c_char_p, ctypes.POINTER(ctypes.c_ubyte))
LIB.lights_test_parse.restype = ctypes.c_int
LIB.lights_test_scale.argtypes = (ctypes.c_ubyte, ctypes.c_ubyte)
LIB.lights_test_scale.restype = ctypes.c_uint
LIB.lights_test_output.argtypes = (ctypes.POINTER(ctypes.c_ubyte), ctypes.POINTER(ctypes.c_ubyte))
LIB.lights_test_next.argtypes = (ctypes.POINTER(ctypes.c_ubyte),)


def reference(body):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("duplicate")
            result[key] = value
        return result
    try:
        result = json.loads(body, object_pairs_hook=unique)
        if type(result) is not dict or set(result) != set(FIELDS):
            return None
        if type(result["on"]) is not bool:
            return None
        for key in FIELDS[1:]:
            if type(result[key]) is not int or not 0 <= result[key] <= (100 if key == "brightness" else 255):
                return None
        return tuple(int(result[key]) for key in FIELDS)
    except (ValueError, UnicodeError):
        return None


class LightsTests(unittest.TestCase):
    def check_body(self, body, must_accept=False):
        if isinstance(body, str):
            body = body.encode()
        values = ARRAY()
        accepted = bool(LIB.lights_test_parse(body, values))
        expected = reference(body)
        if must_accept:
            self.assertTrue(accepted, body)
        if accepted:
            self.assertIsNotNone(expected, body)
            self.assertEqual(tuple(values), expected, body)
        else:
            self.assertEqual(tuple(values), (1, 11, 22, 33, 44), body)

    def test_all_orders_and_truncated_requests(self):
        values = dict(zip(FIELDS, (True, 255, 128, 0, 100)))
        for order in itertools.permutations(FIELDS):
            body = json.dumps({k: values[k] for k in order}, separators=(",", ":"))
            self.check_body(body, True)
            for end in range(len(body)):
                self.check_body(body[:end])

    def test_schema_and_bounds(self):
        valid = dict(zip(FIELDS, (True, 255, 128, 0, 50)))
        for key in FIELDS:
            missing = dict(valid)
            del missing[key]
            self.check_body(json.dumps(missing))
            for bad in (None, [], {}, "true", "0", -1, 256, 101, 1.5, True, False):
                self.check_body(json.dumps(dict(valid, **{key: bad})))
            self.check_body(json.dumps(valid)[:-1] + ',"' + key + '":0}')
        for body in ("", "{}", "[]", "null", "{", " " * 50, json.dumps(valid) + "x",
                     '{"on":true,"r":00,"g":0,"b":0,"brightness":0}',
                     '{"on":true,"r":1e0,"g":0,"b":0,"brightness":0}',
                     '{"on":true,"r":'+"9"*200):
            self.check_body(body)

    def test_random_requests_against_json_oracle(self):
        rng = random.Random(0x32)
        for _ in range(3000):
            values = (bool(rng.getrandbits(1)), *(rng.randrange(256) for _ in range(3)), rng.randrange(101))
            body = json.dumps(dict(zip(FIELDS, values)))
            self.check_body(body, True)
            cut = rng.randrange(len(body))
            self.check_body(body[:cut])
            self.check_body(body[:cut] + rng.choice(("x", "-", ",", "{", '"')) + body[cut:])

    def test_brightness_rounding_and_off(self):
        for channel in range(256):
            previous = -1
            for brightness in range(101):
                actual = LIB.lights_test_scale(channel, brightness)
                self.assertEqual(actual, (channel * brightness + 50) // 100)
                self.assertGreaterEqual(actual, previous)
                self.assertLessEqual(actual, channel)
                previous = actual
        out = (ctypes.c_ubyte * 3)()
        LIB.lights_test_output(ARRAY(0, 255, 128, 77, 100), out)
        self.assertEqual(tuple(out), (0, 0, 0))
        LIB.lights_test_output(ARRAY(1, 255, 128, 77, 0), out)
        self.assertEqual(tuple(out), (0, 0, 0))
        LIB.lights_test_output(ARRAY(1, 255, 128, 77, 100), out)
        self.assertEqual(tuple(out), (255, 128, 77))

    def test_palette_and_retained_brightness(self):
        values = ARRAY(0, 255, 255, 255, 37)
        palette = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0),
                   (0, 255, 255), (255, 0, 255), (255, 255, 255))
        for rgb in palette:
            LIB.lights_test_next(values)
            self.assertEqual(tuple(values), (1, *rgb, 37))
        LIB.lights_test_next(values)
        self.assertEqual(tuple(values), (0, 255, 255, 255, 37))
        LIB.lights_test_next(values)
        self.assertEqual(tuple(values), (1, 255, 0, 0, 37))
        custom = ARRAY(1, 25, 70, 145, 0)
        LIB.lights_test_next(custom)
        self.assertEqual(tuple(custom), (1, 255, 0, 0, 0))


if __name__ == "__main__":
    unittest.main()
