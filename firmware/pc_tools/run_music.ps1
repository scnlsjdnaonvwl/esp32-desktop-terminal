param(
    [string]$HostAddress = "",
    [switch]$Demo,
    [switch]$ListDevices,
    [int]$Device = -1
)
$ErrorActionPreference = "Stop"
$musicVenv = Join-Path $PSScriptRoot ".venv"
$musicPython = Join-Path $musicVenv "Scripts\python.exe"
if (!(Test-Path -LiteralPath $musicPython)) {
    & python -m venv $musicVenv
    if ($LASTEXITCODE -ne 0) { throw "创建 Python 环境失败" }
}
& $musicPython -c "import importlib.util, sys; sys.exit(0 if all(importlib.util.find_spec(name) is not None for name in ('numpy', 'pyaudiowpatch')) else 1)"
if ($LASTEXITCODE -ne 0) {
    $musicWheels = Join-Path $PSScriptRoot "wheels"
    if (Test-Path -LiteralPath $musicWheels) {
        & $musicPython -m pip install --no-index --find-links $musicWheels -r (Join-Path $PSScriptRoot "requirements.txt")
    } else {
        & $musicPython -m pip install -r (Join-Path $PSScriptRoot "requirements.txt")
    }
    if ($LASTEXITCODE -ne 0) { throw "安装依赖失败，请查看 pc_tools/README.md" }
}
$musicArgs = @((Join-Path $PSScriptRoot "music_sender.py"))
if ($ListDevices) {
    $musicArgs += "--list-devices"
} else {
    if (!$HostAddress) { $HostAddress = Read-Host "输入 OLED 的 WIFI 页面显示的 IP" }
    $musicArgs += @("--host", $HostAddress)
    if ($Demo) { $musicArgs += "--demo" }
    if ($Device -ge 0) { $musicArgs += @("--device", "$Device") }
}
& $musicPython @musicArgs
