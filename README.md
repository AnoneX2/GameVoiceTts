# Game Voice TTS (Windows 原生极简版)

纯原生 **C++17 + Win32 API + WASAPI + WinHTTP** 编写的游戏语音 TTS 工具：

- **极致轻量**：单文件 `GameVoiceTts.exe` 仅 **~367 KB**，无 .NET/Electron/WPF 依赖，后台私有内存仅 **~2.2 MB**、空闲 CPU 0%、零 DirectX/GPU 占用。
- **专为全屏/无边框 FPS 游戏设计**：默认 `Alt+T` 全局呼出（可切换 `Ctrl+Alt+T` / `F8` / `F9` / `Alt+S` / `Ctrl+Shift+Space`），输入回车后立即隐藏并自动将焦点还给游戏窗口。
- **完整 Fish Audio 控制**：支持在线搜索 Fish Audio 音色库（中文女声 / 中文男声 / 热门 / 我的音色）、粘贴任意 `fish.audio` 链接或 `reference_id`、常用音色一键切换、语速（`0.5x–2.0x`）、音量增益（`-15 dB ~ +15 dB`）、延迟模式（`balanced` / `normal`）、模型选择（默认免费 `s3-pro-free`）与一键试听。
- **虚拟麦克风路由 + 本地监听**：基于 WASAPI 完整设备名枚举，自动识别虚拟声卡（`CABLE Input` / `VoiceMeeter`），并支持「同时在默认耳机本地监听」。

---

## 如何让语音频道里的朋友听到？（虚拟麦克风原理）

Windows 系统出于硬件与安全架构限制，**不允许任何普通软件直接向物理麦克风写入声音**，因此程序“输出设备”里看到的都是播放端（Playback）。

要把 TTS 语音送进 Discord / KOOK / YY / Steam / 游戏语音频道，需要一条**虚拟音频线缆**（免费且广泛使用的驱动，如 **VB-CABLE** 或 **VoiceMeeter**）：

1. 安装免费虚拟声卡 [VB-CABLE](https://vb-audio.com/Cable/)（安装后重启或重新打开本程序设置）。
2. 在本软件「设置 → 输出设备」中选择 **`[虚拟声卡·推荐] CABLE Input (VB-Audio Virtual Cable)`**（默认“自动”模式也会优先选择它）。
3. 在语音软件或游戏内，把 **麦克风（输入设备）** 选择为 **`CABLE Output (VB-Audio Virtual Cable)`**。
4. 如需自己也听到播报声，勾选「同时在系统默认耳机本地监听」即可。
5. 若想**同时保留真麦克风说话 + TTS 说话**，推荐使用同厂免费的 **VoiceMeeter** 将物理麦克风和虚拟输入混音到同一个虚拟麦克风输出。

---

## 构建

需要 Visual Studio 2022（MSVC x64 + Windows 10/11 SDK），直接双击或运行：

```cmd
build.bat
```

编译产物为根目录下的独立单文件 `GameVoiceTts.exe`（静态链接 CRT `/MT`，内置 ComCtl32 v6 清单，无需任何外部 DLL）。

---

## 隐私与安全

- API Key 使用 Windows DPAPI（`CryptProtectData`）按当前 Windows 用户加密存储于 `%LOCALAPPDATA%\GameVoiceTts\api.key`。
- 仅调用标准 Windows 用户态 API（`RegisterHotKey`、`WinHTTP`、`WASAPI`、`Shell_NotifyIconW`），不读写任何游戏内存、不注入 DLL、不 Hook 图形接口、不模拟键鼠输入。
