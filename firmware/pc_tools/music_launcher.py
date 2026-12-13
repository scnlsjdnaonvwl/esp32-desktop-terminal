"""Double-click GUI for the existing Windows music sender (no firmware changes)."""

import argparse
import importlib.util
import ipaddress
import json
from pathlib import Path
import queue
import threading
import tkinter as tk
from tkinter import messagebox, scrolledtext, ttk
import urllib.parse
import webbrowser

import music_sender


SETTINGS_PATH = Path(__file__).with_name("music_launcher_settings.json")


def normalize_address(value):
    """Keep the GUI local and predictable: use the OLED's IPv4, optionally HTTP."""
    value = value.strip()
    if not value:
        raise ValueError("请填写 OLED 的 WIFI 页面显示的 IP 地址。")
    parsed = urllib.parse.urlsplit(value if "://" in value else "http://" + value)
    if parsed.scheme != "http" or parsed.username or parsed.password:
        raise ValueError("请填写 IP 地址，例如 192.168.222.92，不要使用 HTTPS。")
    try:
        address = ipaddress.IPv4Address(parsed.hostname or "")
        port = parsed.port
    except ValueError as error:
        raise ValueError("IP 或端口格式不正确，例如 192.168.222.92。") from error
    if address.is_multicast or address.is_unspecified or int(address) == 0xFFFFFFFF:
        raise ValueError("请使用板子的 IPv4 地址，不要使用广播或组播地址。")
    if port is not None and not 1 <= port <= 65535:
        raise ValueError("端口应在 1–65535 之间。")
    return str(address) + (":" + str(port) if port and port != 80 else "")


def load_settings(path=SETTINGS_PATH):
    defaults = {"host": "", "auto_connect": True}
    try:
        values = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(values, dict):
            return defaults
        host = normalize_address(values.get("host", "")) if values.get("host") else ""
        return {"host": host, "auto_connect": values.get("auto_connect", True) is True}
    except (OSError, ValueError, TypeError, AttributeError):
        return defaults


def save_settings(host, auto_connect, path=SETTINGS_PATH):
    # This file stores only the board address/preferences, never audio or Wi-Fi credentials.
    values = {"host": host, "auto_connect": bool(auto_connect)}
    temporary = path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(values, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


class MusicLauncher:
    def __init__(self, root):
        self.root = root
        self.events = queue.Queue(maxsize=256)
        self.thread = None
        self.stop_event = None
        self.closing = False
        self.active_host = ""
        settings = load_settings()
        self.saved_host = settings["host"]
        self.host = tk.StringVar(value=self.saved_host)
        self.auto_connect = tk.BooleanVar(value=settings["auto_connect"])
        self.demo = tk.BooleanVar(value=False)
        self.status = tk.StringVar(value="未启动：输入板子 IP 后点击“开始”。")

        root.title("ESP32 音乐频谱")
        root.geometry("620x450")
        root.minsize(560, 420)
        root.protocol("WM_DELETE_WINDOW", self.close)
        panel = ttk.Frame(root, padding=18)
        panel.pack(fill="both", expand=True)
        panel.columnconfigure(0, weight=1)
        panel.rowconfigure(7, weight=1)
        ttk.Label(panel, text="电脑音乐频谱 → ESP32", font=("Microsoft YaHei UI", 16, "bold")).grid(
            row=0, column=0, sticky="w", pady=(0, 12))
        ttk.Label(panel, text="ESP32 地址（在 OLED 的 WIFI 页面查看）").grid(row=1, column=0, sticky="w")
        self.entry = ttk.Entry(panel, textvariable=self.host, font=("Segoe UI", 12))
        self.entry.grid(row=2, column=0, sticky="ew", pady=(5, 10))
        self.entry.bind("<Return>", lambda event: self.start())
        options = ttk.Frame(panel)
        options.grid(row=3, column=0, sticky="w")
        ttk.Checkbutton(options, text="下次打开自动连接", variable=self.auto_connect,
                        command=self.remember_preference).pack(side="left")
        self.demo_check = ttk.Checkbutton(options, text="模拟频谱（不采集声音）", variable=self.demo)
        self.demo_check.pack(side="left", padx=(12, 0))
        controls = ttk.Frame(panel)
        controls.grid(row=4, column=0, sticky="w", pady=12)
        self.start_button = ttk.Button(controls, text="开始", command=self.start)
        self.start_button.pack(side="left")
        self.stop_button = ttk.Button(controls, text="停止", command=self.stop, state="disabled")
        self.stop_button.pack(side="left", padx=8)
        ttk.Button(controls, text="打开音乐网页", command=self.open_web).pack(side="left")
        ttk.Label(panel, textvariable=self.status, wraplength=560).grid(row=5, column=0, sticky="w")
        ttk.Label(panel, text="进入 OLED 的 MUSIC 页面才采集和发送，离开该页面自动暂停。\n"
                  "可以最小化此窗口；关闭窗口会停止程序。", wraplength=560).grid(
                      row=6, column=0, sticky="w", pady=(10, 8))
        self.output = scrolledtext.ScrolledText(panel, height=8, state="disabled",
                                               font=("Microsoft YaHei UI", 9), wrap="word")
        self.output.grid(row=7, column=0, sticky="nsew")
        self.entry.focus_set()
        root.after(100, self.poll)
        if self.saved_host and self.auto_connect.get():
            root.after(250, self.start)

    def record(self, text):
        self.status.set(text)
        self.output.configure(state="normal")
        self.output.insert("end", text + "\n")
        lines = int(self.output.index("end-1c").split(".")[0])
        if lines > 200:
            self.output.delete("1.0", str(lines - 200) + ".0")
        self.output.see("end")
        self.output.configure(state="disabled")

    def post(self, kind, value):
        try:
            self.events.put_nowait((kind, value))
        except queue.Full:
            # Bound memory if many different network errors arrive while minimized.
            try:
                self.events.get_nowait()
            except queue.Empty:
                pass
            self.events.put_nowait((kind, value))

    def remember_preference(self):
        try:
            save_settings(self.saved_host, self.auto_connect.get())
        except OSError as error:
            self.record("无法保存设置：" + str(error))

    def set_running(self, running):
        self.start_button.configure(state="disabled" if running else "normal")
        self.stop_button.configure(state="normal" if running else "disabled")
        self.entry.configure(state="disabled" if running else "normal")
        self.demo_check.configure(state="disabled" if running else "normal")

    def start(self):
        if self.closing or self.thread is not None:
            return
        try:
            host = normalize_address(self.host.get())
        except ValueError as error:
            messagebox.showwarning("检查 ESP32 地址", str(error), parent=self.root)
            return
        if not self.demo.get():
            missing = [name for name in ("numpy", "pyaudiowpatch")
                       if importlib.util.find_spec(name) is None]
            if missing:
                messagebox.showerror("缺少电脑端依赖", "缺少：" + ", ".join(missing) +
                    "\n请按 pc_tools/README.md 的离线安装步骤修复环境。", parent=self.root)
                return
        self.host.set(host)
        self.saved_host = host
        self.active_host = host
        self.remember_preference()
        self.stop_event = threading.Event()
        args = argparse.Namespace(host=host, demo=self.demo.get(), device=None)
        self.record("正在连接 " + host + "；未进入 MUSIC 时不会采集声音。")
        self.set_running(True)
        self.thread = threading.Thread(target=self.worker, args=(args, self.stop_event),
                                       name="music-sender", daemon=False)
        self.thread.start()

    def worker(self, args, stop_event):
        error = None
        try:
            music_sender.run(args, stop_event=stop_event, log=lambda text: self.post("log", text))
        except Exception as failure:
            error = str(failure)
            self.post("log", "程序错误：" + error)
        finally:
            self.post("done", error)

    def stop(self):
        if self.stop_event is not None:
            self.stop_event.set()
        if self.thread is not None and self.thread.is_alive():
            self.record("正在停止，释放音频采集…")
            self.stop_button.configure(state="disabled")

    def close(self):
        self.closing = True
        self.stop()
        if self.thread is None or not self.thread.is_alive():
            self.root.destroy()
        # poll keeps the UI responsive until the in-flight HTTP request/capture closes.

    def poll(self):
        while True:
            try:
                kind, value = self.events.get_nowait()
            except queue.Empty:
                break
            if kind == "log":
                self.record(value)
            else:
                self.thread = None
                self.set_running(False)
                self.stop_event = None
                if value is None:
                    self.record("已停止，音频采集已关闭。")
        if self.closing and (self.thread is None or not self.thread.is_alive()):
            self.root.destroy()
            return
        self.root.after(100, self.poll)

    def open_web(self):
        try:
            host = self.active_host if self.thread and self.thread.is_alive() else normalize_address(self.host.get())
        except ValueError as error:
            messagebox.showwarning("检查 ESP32 地址", str(error), parent=self.root)
            return
        webbrowser.open("http://" + host + "/music")


def main():
    root = tk.Tk()
    MusicLauncher(root)
    root.mainloop()


if __name__ == "__main__":
    main()
