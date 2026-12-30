# Game Voice TTS (Windows 原生极简版)

纯原生 **C++17 + Win32 API + WASAPI + Media Foundation + WinHTTP** 编写的游戏语音 TTS 工具：

- **极致轻量**：单文件 `GameVoiceTts.exe` 仅 **~425 KB**，零 .NET / VC++ 运行库依赖，后台私有内存仅 **~2–3 MB**、空闲 CPU 0%、零 DirectX/GPU 占用。
- **专为全屏/无边框 FPS 游戏设计**：默认 `Alt+T` 全局呼出（可切换 `Ctrl+Alt+T` / `F8` / `F9` / `Alt+S` / `Ctrl+Shift+Space`），输入回车后立即隐藏并自动将焦点还给游戏窗口。
- **多引擎一级直选（托盘 / 设置一键切换，各引擎独立保存配置与加密 API Key）**：
  1. **Fish Audio**：完整保留内置音色库搜索（中文女声 / 中文男声 / 热门 / 我的音色）、常用音色一键切换、语速、音量增益、延迟模式与 `s2.1-pro-free` / `s3-pro-free` 等模型。
  2. **微软 Edge TTS（免费免 Key）**：原生 WinHTTP WebSocket 实现（内置 v2 `Sec-MS-GEC` 校验与自动时钟校准），开箱即用晓晓/云希/晓伊/云健/东北话/陕西话/粤语/英文等自然男女声，支持语速、音调、音量微调。
  3. **硅基流动 SiliconFlow（CosyVoice2）** / **OpenAI & One-API 兼容中转** / **MiniMax T2A v2** / **ElevenLabs** / **本地 TTS 网关（Kokoro/CosyVoice，免 Key）** / **自定义 HTTP 接口**：
     - 顶部下拉框直接选择即可自动加载对应配置，无需二次选模板；支持自定义 URL（`http://` / `https://`）、请求方式（`POST` / `GET`）、请求头与请求体模板（变量 `{{text}}`、`{{voice}}`、`{{model}}`、`{{speed}}`、`{{api_key}}`）。
     - **智能响应音频自动检测**：既支持直接返回二进制音频（WAV / MP3 / AAC / FLAC / M4A，基于 Windows 自带 Media Foundation 原生解码），也支持自动检测 JSON 中的 **Base64 音频**、**Hex 编码音频（如 MiniMax）**、**Data URI** 及 **音频下载 URL**，并支持手动指定 JSON 点路径（如 `data.audio`）。
- **虚拟麦克风路由 + 本地监听**：基于 WASAPI 完整设备名枚举，自动优先识别虚拟声卡（`Voicemeeter Input` / `CABLE Input`），并支持「同时在默认耳机本地监听」。

---

## 如何让语音频道里的朋友听到？（虚拟麦克风原理）

Windows 系统不允许普通软件直接向物理麦克风写入声音，需通过免费虚拟声卡将 TTS 输出桥接到虚拟麦克风：

- **方案 A（纯打字，最简单）**：安装 [VB-CABLE](https://vb-audio.com/Cable/) → 本软件输出选 `CABLE Input` → 语音软件/游戏麦克风选 `CABLE Output`。
- **方案 B（真麦克风 + TTS 混音，推荐）**：安装 **VoiceMeeter** → Hardware Input 1 选物理麦克风（开 `B`、关 `A`）、Virtual Input 保持开 `B`、Hardware Out A1 选 MME 耳机 → 本软件输出选 `Voicemeeter Input` → 语音软件麦克风选 `Voicemeeter Out B1`。

---

## 构建

需要 Visual Studio 2022（MSVC x64 + Windows 10/11 SDK），直接运行：

```cmd
build.bat
```

编译产物为独立单文件 `GameVoiceTts.exe`（静态链接 CRT `/MT`，内置 ComCtl32 v6 清单，仅依赖 Windows 系统自带 DLL）。

---

## 隐私与安全

- Fish Audio Key 与自定义接口 Key 分别通过 Windows DPAPI（`CryptProtectData`）按当前 Windows 用户加密存储于 `%LOCALAPPDATA%\GameVoiceTts\`。
- 仅调用标准 Windows 用户态 API（`RegisterHotKey`、`WinHTTP`、`WASAPI`、`Media Foundation`、`Shell_NotifyIconW`），不读写游戏内存、不注入 DLL、不 Hook 图形接口、不模拟键鼠输入。
