"""Offline checks for page-controlled capture and transmission."""

import argparse
import threading
import unittest
from unittest.mock import patch

import music_sender as sender


class PageGatingTest(unittest.TestCase):
    def test_pre_stopped_does_not_connect_or_capture(self):
        stop = threading.Event()
        stop.set()
        with patch.object(sender, "Board") as board, patch.object(sender.socket, "socket") as udp, \
             patch.object(sender, "Loopback") as audio:
            sender.run(argparse.Namespace(host="127.0.0.1", demo=False, device=None), stop_event=stop)
        board.assert_not_called()
        udp.assert_not_called()
        audio.assert_not_called()

    def test_stop_releases_capture_and_udp_with_gui_logging(self):
        stop = threading.Event()
        events = []
        source_closed = []
        udp_closed = []

        class Board:
            ip = "127.0.0.1"

            def __init__(self, host):
                pass

            def status(self):
                return dict(available=True, active=True, token=42, port=4210)

        class Source:
            device = {"name": "Fake speaker"}

            def __init__(self, device):
                pass

            def features(self):
                return [12] * 16, 30

            def close(self):
                source_closed.append(True)

        class Datagram:
            def __enter__(self):
                return self

            def __exit__(self, *args):
                udp_closed.append(True)

            def sendto(self, data, address):
                self.packet = sender.PACKET.unpack(data)
                stop.set()

        udp = Datagram()
        with patch.object(sender, "Board", Board), patch.object(sender, "Loopback", Source), \
             patch.object(sender.socket, "socket", return_value=udp), patch("builtins.print") as output:
            sender.run(argparse.Namespace(host="127.0.0.1", demo=False, device=None),
                       stop_event=stop, log=events.append)
        self.assertEqual(source_closed, [True])
        self.assertEqual(udp_closed, [True])
        self.assertEqual(udp.packet[:3], (b"SPC1", 42, 0))
        self.assertTrue(any("MUSIC" in text for text in events))
        self.assertTrue(any("Fake speaker" in text for text in events))
        output.assert_not_called()

    def test_capture_and_udp_follow_music_page(self):
        clock = [0.0]
        active = [False]
        packets = []
        sources = []
        states = iter([(False, 0), (True, 101), (False, 0), (True, 202), (False, 0)])

        class Board:
            ip = "127.0.0.1"

            def __init__(self, address):
                pass

            def status(self):
                try:
                    is_active, token = next(states)
                except StopIteration:
                    raise KeyboardInterrupt
                active[0] = is_active
                return dict(available=True, active=is_active, token=token, port=4210)

        class Source:
            def __init__(self, device):
                self.assert_active()
                self.closed = False
                sources.append(self)

            def assert_active(self):
                if not active[0]:
                    raise AssertionError("Capture must only run on MUSIC")

            def features(self):
                self.assert_active()
                return [80] * 16, 100

            def default_changed(self):
                return False

            def close(self):
                self.closed = True

        class Datagram:
            def __enter__(self):
                return self

            def __exit__(self, *args):
                pass

            def sendto(self, data, address):
                if not active[0]:
                    raise AssertionError("UDP must pause outside MUSIC")
                packets.append(sender.PACKET.unpack(data))

        def sleep(seconds):
            clock[0] += seconds

        args = argparse.Namespace(host="127.0.0.1", demo=False, device=None)
        with patch.object(sender, "Board", Board), patch.object(sender, "Loopback", Source), \
             patch.object(sender.socket, "socket", return_value=Datagram()), \
             patch.object(sender.time, "monotonic", side_effect=lambda: clock[0]), \
             patch.object(sender.time, "sleep", side_effect=sleep), patch("builtins.print"):
            with self.assertRaises(KeyboardInterrupt):
                sender.run(args)

        self.assertEqual(len(sources), 2)
        self.assertTrue(all(source.closed for source in sources))
        self.assertEqual({packet[1] for packet in packets}, {101, 202})
        for token in (101, 202):
            sequences = [packet[2] for packet in packets if packet[1] == token]
            self.assertGreater(len(sequences), 1)
            self.assertEqual(sequences, list(range(len(sequences))))


if __name__ == "__main__":
    unittest.main()
