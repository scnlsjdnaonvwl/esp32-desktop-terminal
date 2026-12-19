# ESP32 桌面终端

我把自己画的 ESP32 核心板和配套底板组装成一台桌面终端。核心板围绕 ESP32-WROOM-32E 搭建，集成电源、CH343 USB 转串口和 RGB 灯。底板承载 128 × 64 I²C OLED、三个按键和三颗 LED，配合 3D 打印外壳使用。固件用 ESP-IDF 编写。

[![ESP32 桌面终端结构及应用流程](docs/architecture.png)](docs/architecture.svg)

[English diagram (SVG)](docs/architecture-en.svg)

## 项目文件

| 路径 | 用途 |
| --- | --- |
| `hardware/core-board/ESP32_study.eprj2` | 嘉立创 EDA 专业版核心板工程，配套原理图、PCB、BOM、Gerber 和贴片坐标 |
| `hardware/baseboard/ESP32_base.eprj2` | 嘉立创 EDA 专业版底板工程，配套原理图、PCB、BOM 和 Gerber |
| `firmware/` | 最终 `desktop_terminal` 工程，包含本地组件、中文字体、网页和分区配置 |
| `firmware/pc_tools/` | Windows 音频环回采集及频谱发送工具 |
| `enclosure/` | Fusion 建模脚本、清单及重新导出指南 |

## 板端交互

| 功能 | 使用方式 |
| --- | --- |
| 时钟、秒表、番茄钟 | 用三个按键进入功能页。联网后时钟进行 NTP 校时。秒表和番茄钟可离开页面继续计时。 |
| Wi-Fi 与系统状态 | OLED 上查看连接状态、地址、信号强度及运行信息。 |
| RGB 和三颗 LED | 板端可切换预设。局域网页可设置 RGB 颜色、亮度和开关，OLED 同步显示。 |
| 中文留言 | 浏览器提交短消息，板端收到后标记未读。使用按键翻页、切换历史。 |
| 频谱 | Windows 电脑采集系统播放音频，发送 16 段频谱，OLED 和灯光随数据刷新。 |
| BLE 媒体键 | 在 `BT_REMOTE` 页面配对手机或电脑。按键发出上一曲、播放/暂停、下一曲和音量命令。 |
| 小智短文本实验 | 在同一局域网的网页上输入短问题，设备连官方小智服务获取回复，OLED 显示中文分页。 |

在主菜单中，KEY1 上移、KEY2 下移、KEY3 进入。通常短按 KEY3 返回，`BT_REMOTE` 页面用长按 KEY3 返回。

| 信号 | GPIO |
| --- | --- |
| KEY1 / KEY2 / KEY3 | 32 / 33 / 4 |
| 底板 LED1 / LED2 / LED3，低电平亮 | 25 / 26 / 27 |
| 核心板 RGB | 17 |
| OLED SDA / SCL | 21 / 22 |

## 编译与烧录

用 ESP-IDF v6.1 打开 `firmware`。归档使用的 SDK 标签为 `v6.1`，提交为 `fff9895c82d744c7237be8847347bdd1b07c6643`。Windows 下将核心板 USB-C 接到电脑，选择 CH343 对应的串口。

```powershell
cd firmware
idf.py set-target esp32
idf.py menuconfig
idf.py build
idf.py -p COMx flash monitor
```

把 `COMx` 改为当前机器上的串口号。需要联网功能时在菜单中填写本机 Wi-Fi，使用留言板时也设置提交 PIN。菜单配置写入本地 `sdkconfig`。应用分区为 2 MiB，首次在这块板上安装该工程时用完整 `flash`，一起写入分区表。串口日志为 115200 baud。

频谱工具可由 `firmware/pc_tools/start_music.cmd` 启动，需要 Windows 和 Python 3.11。把 OLED 的 Wi-Fi 页面显示的地址填入启动器，选择系统音频输出后开始发送。依赖版本见 `pc_tools/requirements.txt`。BLE 媒体键由设备直接发出，可以单独使用。

## 外壳与验证

核心板、底板和 OLED 的组合已装入打印外壳，实物照片保留了上电后的菜单。Fusion 脚本及底盒、上盖的导出方法见 [外壳说明](enclosure/README.md)。

归档副本从干净配置完成了 ESP-IDF 6.1 编译。旧开发记录包含中文短文本回复、分页与重连的板端实测。此次归档验证覆盖构建和文件内容，实板沿用历史记录。

第三方组件与字体的许可文件保存在各自目录。公开展示见 [Yancheng_Wen的个人博客](https://yancheng-wen.github.io/projects/esp32-desktop-terminal.html)。

## 开源许可

Copyright © 2026 yancheng-wen

- 原创固件、工具、服务代码及配套文档采用 [MIT](LICENSE)。允许使用、修改、再发布和商用，分发代码或其重要部分时须保留版权和许可声明。
- `hardware/` 和 `enclosure/` 中的原创硬件与外壳设计采用 [CERN-OHL-P-2.0](LICENSE-HARDWARE)，包括原理图、PCB、制板资料、参数化建模脚本及其导出的模型。允许修改、制造和销售产品。分发设计源文件时请保留适用声明并附上许可证，分发修改版时还须注明修改日期和内容。交付产品时应让接收者能查阅适用声明。
- 第三方组件、字体、模型、音频资源和库文件等按各自的许可条款使用。
