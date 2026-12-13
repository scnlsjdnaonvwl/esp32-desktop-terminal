"""Windows playback-loopback -> 16 FFT bands -> ESP32 UDP.

Only captures/sends while the device reports an active MUSIC page.
Raw audio remains in RAM on the PC and is never saved or transmitted.
"""

import argparse
import json
import math
import queue
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

PACKET = struct.Struct("<4sII17B")
BAND_COUNT = 16
FPS = 25
FFT_SIZE = 4096


def encode_packet(token, sequence, bands, level):
    if len(bands) != BAND_COUNT:
        raise ValueError("Expected 16 frequency bands")
    return PACKET.pack(b"SPC1", token, sequence & 0xFFFFFFFF, *bands, level)


class SpectrumAnalyzer:
    def __init__(self, sample_rate):
        import numpy as np
        self.np = np
        self.rate = sample_rate
        self.window = np.hanning(FFT_SIZE).astype(np.float32)
        self.edges = np.geomspace(50, min(16000, sample_rate * 0.48), BAND_COUNT + 1)
        frequencies = np.fft.rfftfreq(FFT_SIZE, 1.0 / sample_rate)
        self.masks = [(frequencies >= lo) & (frequencies < hi)
                      for lo, hi in zip(self.edges[:-1], self.edges[1:])]

    def features(self, samples):
        np = self.np
        data = np.asarray(samples, dtype=np.float32)
        if data.ndim == 1:
            data = data[:, None]
        if data.size == 0:
            return [0] * BAND_COUNT, 0
        data = np.nan_to_num(data[-FFT_SIZE:], copy=True)
        rms = float(np.sqrt(np.mean(data * data)))
        if rms < 1e-6:
            return [0] * BAND_COUNT, 0
        if len(data) < FFT_SIZE:
            data = np.pad(data, ((FFT_SIZE - len(data), 0), (0, 0)))
        data -= np.mean(data, axis=0)
        # Analyze channels independently so anti-phase stereo does not disappear.
        fft = np.fft.rfft(data * self.window[:, None], axis=0)
        amplitude = np.sqrt(np.mean(np.abs(fft) ** 2, axis=1)) * 2 / self.window.sum()
        bands = []
        for mask in self.masks:
            peak = float(amplitude[mask].max()) if mask.any() else 0.0
            db = 20 * math.log10(max(peak, 1e-10))
            bands.append(round(max(0, min(255, (db + 70) * 255 / 55))))
        rms_db = 20 * math.log10(max(rms, 1e-10))
        level = round(max(0, min(255, (rms_db + 60) * 255 / 54)))
        return bands, level


class Board:
    def __init__(self, address):
        parsed = urllib.parse.urlsplit(address if "://" in address else "http://" + address)
        if parsed.scheme != "http" or not parsed.hostname or parsed.username or parsed.password:
            raise ValueError("Use the ESP32 HTTP address, such as 192.168.222.92")
        self.base_url = "http://" + parsed.netloc
        self.ip = socket.gethostbyname(parsed.hostname)
        # Bypass system Internet proxies for this local device.
        self.http = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def status(self):
        with self.http.open(self.base_url + "/api/music/status", timeout=1.5) as response:
            state = json.load(response)
        if not all(key in state for key in ("available", "active", "token", "port")):
            raise ValueError("ESP32 did not return the music status API")
        if not isinstance(state["token"], int) or not 0 <= state["token"] <= 0xFFFFFFFF:
            raise ValueError("Invalid session token")
        if not isinstance(state["port"], int) or not 1 <= state["port"] <= 65535:
            raise ValueError("Invalid UDP port")
        return state


class Loopback:
    def __init__(self, selected_device=None):
        import numpy as np
        import pyaudiowpatch as pa
        self.np = np
        self.pa = pa
        self.audio = pa.PyAudio()
        self.stream = None
        try:
            self.device = (self.audio.get_default_wasapi_loopback() if selected_device is None
                           else self.audio.get_device_info_by_index(selected_device))
            if not self.device.get("isLoopbackDevice"):
                raise ValueError("Select a WASAPI loopback device, not a microphone")
            self.channels = int(self.device["maxInputChannels"])
            self.rate = int(self.device["defaultSampleRate"])
            self.analyzer = SpectrumAnalyzer(self.rate)
            self.blocks = queue.Queue(maxsize=8)
            self.history = np.zeros((0, self.channels), dtype=np.float32)
            self.last_data = time.monotonic()
            self.stream = self.audio.open(format=pa.paFloat32, channels=self.channels,
                rate=self.rate, input=True, input_device_index=int(self.device["index"]),
                frames_per_buffer=1024, stream_callback=self._callback)
        except Exception:
            self.close()
            raise

    def _callback(self, data, frame_count, time_info, flags):
        try:
            self.blocks.put_nowait(data)
        except queue.Full:
            try:
                self.blocks.get_nowait()
            except queue.Empty:
                pass
            try:
                self.blocks.put_nowait(data)
            except queue.Full:
                pass
        return None, self.pa.paContinue

    def features(self):
        while True:
            try:
                block = self.blocks.get_nowait()
            except queue.Empty:
                break
            frames = self.np.frombuffer(block, dtype=self.np.float32).reshape(-1, self.channels)
            self.history = self.np.concatenate((self.history, frames), axis=0)[-FFT_SIZE:]
            self.last_data = time.monotonic()
        if time.monotonic() - self.last_data > 0.3:
            self.history = self.np.zeros((0, self.channels), dtype=self.np.float32)
        return self.analyzer.features(self.history)

    def default_changed(self):
        return self.audio.get_default_wasapi_loopback()["index"] != self.device["index"]

    def close(self):
        if self.stream is not None:
            try:
                self.stream.stop_stream()
            finally:
                self.stream.close()
                self.stream = None
        self.audio.terminate()


def list_devices():
    import pyaudiowpatch as pa
    with pa.PyAudio() as audio:
        default = audio.get_default_wasapi_loopback()
        for device in audio.get_loopback_device_info_generator():
            print(str(device["index"]) + ": " + device["name"] +
                  (" [默认输出]" if device["index"] == default["index"] else ""))


def self_test():
    import numpy as np
    analyzer = SpectrumAnalyzer(48000)
    silence, level = analyzer.features(np.zeros((FFT_SIZE, 2)))
    assert silence == [0] * BAND_COUNT and level == 0
    t = np.arange(FFT_SIZE) / 48000
    sine = 0.25 * np.sin(2 * np.pi * 1000 * t)
    same, level = analyzer.features(np.column_stack((sine, sine)))
    opposite, _ = analyzer.features(np.column_stack((sine, -sine)))
    expected = int(np.searchsorted(analyzer.edges, 1000) - 1)
    assert np.argmax(same) == expected and same[expected] > 200
    assert opposite == same, "Anti-phase stereo must not cancel"
    packet = encode_packet(123456, 7, same, level)
    assert len(packet) == 29 and PACKET.unpack(packet)[:3] == (b"SPC1", 123456, 7)
    print("通过：静音、1kHz 频段、反相立体声、UDP 数据格式。")


def run(args, stop_event=None, log=None):
    """Run the sender; optional event/logger allow a GUI to stop it cleanly."""
    emit = print if log is None else log
    pause = time.sleep if stop_event is None else stop_event.wait

    def stopped():
        return stop_event is not None and stop_event.is_set()

    if stopped():
        return
    board = Board(args.host)
    source = None
    state = None
    sequence = 0
    next_poll = 0
    next_send = 0
    last_output = ""
    device_check = 0
    started = time.monotonic()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        try:
            while not stopped():
                now = time.monotonic()
                if now >= next_poll:
                    next_poll = now + 0.8
                    try:
                        current = board.status()
                        if state is None or current["token"] != state["token"]:
                            sequence = 0
                        state = current
                        text = ("发送中：MUSIC" if state["active"] and state["available"] else
                                "等待：请在 OLED 菜单中进入 MUSIC")
                    except Exception as error:
                        state = None
                        text = "连接失败，正在重试：" + str(error)
                    if text != last_output:
                        emit(text)
                        last_output = text
                if stopped():
                    break
                active = bool(state and state["available"] and state["active"] and state["token"])
                if not active:
                    if source is not None:
                        source.close()
                        source = None
                        emit("已暂停音频采集。")
                    pause(0.05)
                    continue
                if now < next_send:
                    pause(min(0.01, next_send - now))
                    continue
                next_send = now + 1 / FPS
                if args.demo:
                    elapsed = now - started
                    bands = [round((math.sin(elapsed * 3 + i * 0.5) + 1) * 105)
                             for i in range(BAND_COUNT)]
                    level = max(bands)
                else:
                    try:
                        if source is None:
                            source = Loopback(args.device)
                            device_check = now + 2
                            if hasattr(source, "device"):
                                emit("采集设备：" + source.device["name"])
                        if args.device is None and now >= device_check:
                            device_check = now + 2
                            if source.default_changed():
                                source.close()
                                source = None
                                emit("默认输出设备改变，正在重新连接采集。")
                                continue
                        bands, level = source.features()
                    except Exception as error:
                        emit("音频采集失败：" + str(error))
                        if source is not None:
                            source.close()
                            source = None
                        pause(1)
                        continue
                if stopped():
                    break
                udp.sendto(encode_packet(state["token"], sequence, bands, level),
                           (board.ip, state["port"]))
                sequence = (sequence + 1) & 0xFFFFFFFF
        finally:
            if source is not None:
                source.close()


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    parser = argparse.ArgumentParser(description="ESP32 Wi-Fi 音乐频谱发送器")
    parser.add_argument("--host", help="ESP32 的 IP，例如 192.168.222.92")
    parser.add_argument("--device", type=int, help="指定 loopback 设备编号（默认跟随系统输出）")
    parser.add_argument("--list-devices", action="store_true", help="列出输出回环采集设备")
    parser.add_argument("--demo", action="store_true", help="发送模拟频谱，不采集声音")
    parser.add_argument("--self-test", action="store_true", help="验证 FFT 和 UDP 编码")
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test()
        elif args.list_devices:
            list_devices()
        elif not args.host:
            parser.error("请用 --host 指定 OLED 的 WIFI 页面显示的 IP")
        else:
            print("Ctrl+C 退出；进入 MUSIC 自动发送，离开该页面自动暂停。")
            run(args)
    except KeyboardInterrupt:
        print("\n已停止。")
    except ImportError as error:
        raise SystemExit("缺少依赖，请先安装 pc_tools/requirements.txt：" + str(error))
    except Exception as error:
        raise SystemExit(str(error))


if __name__ == "__main__":
    main()
