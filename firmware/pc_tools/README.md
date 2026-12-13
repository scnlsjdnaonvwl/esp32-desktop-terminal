# Windows 音乐频谱发送器

本程序采集当前电脑输出设备的声音，计算 16 段频谱，通过局域网发送到 ESP32。音频只在电脑内存中分析；不保存录音，也不上传原始声音。原理和设备支持见 [微软 WASAPI 回环说明](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording) 和 [PyAudioWPatch 项目](https://github.com/s0d3s/PyAudioWPatch)。

## 开始使用

先把最新 desktop_terminal 固件烧录到 ESP32。电脑和 ESP32 必须在能互访的同一局域网，USB 只需供电；可以用路由器 Wi-Fi，也可以用手机热点。OLED 的 WIFI 页面查看当前 IP。

### 推荐：双击打开，不用输入命令

在资源管理器中双击本目录的 **start_music.cmd**，打开“ESP32 音乐频谱”窗口：

1. 第一次填写 OLED 的 WIFI 页面显示的 IP，点击“开始”。
2. “下次打开自动连接”默认勾选；程序记住地址，下次双击就自动连接，无需再次输入命令。
3. 窗口可以最小化；在板上进入 MUSIC 才采集和发送，离开页面自动暂停。
4. 点“停止”或关闭窗口会结束发送并释放音频采集。点“打开音乐网页”可进入 /music 调节效果。
5. IP 变化时先点“停止”，修改地址，再点“开始”。“模拟频谱”用于不采集声音的联机测试，下次启动默认不勾选。

地址和自动连接偏好保存在本目录的 music_launcher_settings.json，不保存音频或网络密码。原有命令行启动方式仍可用。这次只修改电脑端，不需要重新编译或烧录 ESP32。

若希望入口放在桌面，可以右键 start_music.cmd → 发送到 → 桌面快捷方式；不要只把这个 cmd 文件移走，因为它需要同目录中的脚本和 .venv。默认没有设置 Windows 开机自启。

### 命令行启动（保留）

在 PowerShell 中进入工程目录：

    cd E:\EDAfiles\ESP32-Open-main\ESP32-DevKitC\study\idf_test\desktop_terminal
    powershell -ExecutionPolicy Bypass -File .\pc_tools\run_music.ps1 -HostAddress 192.168.222.92

请将示例 IP 换成当前 OLED 显示的 IP。启动脚本使用工程内独立的 pc_tools/.venv，不修改原有 Python 或 ESP-IDF 的 Python 环境。若依赖已安装，也可以直接运行：

    .\pc_tools\.venv\Scripts\python.exe .\pc_tools\music_sender.py --host 192.168.222.92

1. 在 OLED 菜单中进入 MUSIC。
2. 在电脑上播放音乐、视频或游戏音频。
3. OLED 出现频谱，RGB 随频段强度混色，LED1/2/3 对应低/中/高频。
4. K1 切换柱状图、镜像、三频段显示，K2 调整灵敏度，K3 返回菜单。
5. 返回后电脑提示暂停采集；再次进入 MUSIC 自动恢复。Ctrl+C 退出电脑程序。

普通网页仍是 http://<ESP32 的 IP>/ ，音乐控制网页是 http://<ESP32 的 IP>/music 。网页调节使用留言 PIN；在板上按键调节和电脑发送无需输入 PIN。

## 安装依赖

程序要求 Windows 和 Python 3。此电脑使用 Python 3.11 64 位，安装了 NumPy、PyAudioWPatch。项目 wheels 文件夹提供这两个官方安装包，可供 Python 3.11 64 位离线安装：

    python -m venv .\pc_tools\.venv
    .\pc_tools\.venv\Scripts\python.exe -m pip install --no-index --find-links .\pc_tools\wheels -r .\pc_tools\requirements.txt

若使用其他 Python 版本，则通过 PyPI 安装对应 wheel：

    .\pc_tools\.venv\Scripts\python.exe -m pip install -r .\pc_tools\requirements.txt

不要使用 ESP-IDF 的 Python 环境安装这些音频依赖。pip 下载时若出现 SSL 错误，当前电脑可优先使用已准备好的离线安装包。

## 排查与测试

先验证网络和灯光，不采集声音：

    .\pc_tools\.venv\Scripts\python.exe .\pc_tools\music_sender.py --host 192.168.222.92 --demo

进入 MUSIC 后会显示模拟频谱。若模拟频谱正常而音乐无反应，应检查 Windows 当前输出设备和音频采集；若模拟频谱也无反应，查看音乐网页的 active、数据包计数和接收状态。

列出可采集的扬声器/耳机回环设备：

    .\pc_tools\.venv\Scripts\python.exe .\pc_tools\music_sender.py --list-devices

明确指定某个回环设备，例如列表中的编号 14：

    .\pc_tools\.venv\Scripts\python.exe .\pc_tools\music_sender.py --host 192.168.222.92 --device 14

默认跟随系统默认输出设备；切换耳机后若未恢复，重启电脑发送程序以刷新设备列表。仅在麦克风讲话、只在手机播放、应用把音频路由到其他输出设备，都不会出现在当前回环设备的频谱中。部分独占模式或受保护音频可能无法采集。

FFT 与编码自检：

    .\pc_tools\.venv\Scripts\python.exe .\pc_tools\music_sender.py --self-test

自检覆盖静音、1 kHz 信号所在频段、反相立体声不被抵消，以及与固件一致的 29 字节 UDP 编码。

页面切换的离线模拟测试（无需连接板子）：

    .\pc_tools\.venv\Scripts\python.exe -m unittest discover -s .\pc_tools -p "test_music_*.py" -v

验证进入 MUSIC 才打开采集和发送、离开后关闭采集、重新进入时采用新会话并重置数据包序号；还检查停止时关闭音频/UDP、GUI 日志回调、IP 校验和地址记忆。实际 OLED、灯光效果仍需使用板子验证。

## 数据协议

ESP32 的 HTTP GET /api/music/status 提供 active、available、token、port 等字段。电脑只在 active 和 available 为真时发送。每次进入 MUSIC 都更换会话 token，离开后 token 失效；这用于丢弃上一会话残留数据。

UDP 数据包：4 字节 ASCII SPC1、4 字节小端 token、4 字节小端 sequence、16 字节频段强度、1 字节音量，共 29 字节。强度范围 0–255，发送目标为状态接口返回的端口（当前 4210）。固件忽略错格式、旧会话或乱序包；只保留最新频谱，不积压播放。
