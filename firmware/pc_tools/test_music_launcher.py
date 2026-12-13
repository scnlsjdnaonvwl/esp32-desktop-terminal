"""Configuration tests that don't need a board, audio capture, or GUI window."""

from pathlib import Path
import tempfile
import unittest

from music_launcher import load_settings, normalize_address, save_settings


class LauncherSettingsTest(unittest.TestCase):
    def test_ip_and_http_address(self):
        self.assertEqual(normalize_address(" 192.168.222.92 "), "192.168.222.92")
        self.assertEqual(normalize_address("http://192.168.222.92:80/music"), "192.168.222.92")
        self.assertEqual(normalize_address("127.0.0.1:8080"), "127.0.0.1:8080")

    def test_bad_address_is_rejected(self):
        for value in ("", "https://192.168.1.2", "not-an-ip", "192.168.1.999",
                      "http://user:pass@192.168.1.2", "127.0.0.1:0", "0.0.0.0", "224.0.0.1"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                normalize_address(value)

    def test_preferences_round_trip(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "settings.json"
            self.assertEqual(load_settings(path), {"host": "", "auto_connect": True})
            save_settings("192.168.222.92", False, path)
            self.assertEqual(load_settings(path), {"host": "192.168.222.92", "auto_connect": False})
            self.assertFalse(path.with_suffix(".json.tmp").exists())
            # A bad file must not prevent opening the launcher.
            save_settings("invalid", True, path)
            self.assertEqual(load_settings(path), {"host": "", "auto_connect": True})


if __name__ == "__main__":
    unittest.main()
