#include "audio.h"
#include "config.h"
#include "custom_tts.h"
#include "edge_tts.h"
#include "fish_api.h"
#include "json_mini.h"
#include "settings_dialog.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

namespace {

using namespace gvt;

constexpr int kHotkeyId = 0x4711;
constexpr UINT kTrayIconId = 1;
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_STATUS = WM_APP + 2;
constexpr UINT WM_APP_BALLOON = WM_APP + 3;

constexpr int IDC_INPUT_EDIT = 1001;

// Tray menu command IDs
constexpr UINT IDM_SHOW = 3001;
constexpr UINT IDM_SETTINGS = 3002;
constexpr UINT IDM_TOGGLE_MONITOR = 3003;
constexpr UINT IDM_EXIT = 3004;
constexpr UINT IDM_PROVIDER_BASE = 3050;
constexpr UINT IDM_VOICE_DEFAULT = 3100;
constexpr UINT IDM_VOICE_BASE = 3101;
constexpr UINT IDM_DEVICE_AUTO = 3200;
constexpr UINT IDM_DEVICE_BASE = 3201;
constexpr UINT IDM_HOTKEY_BASE = 3300;

// Dark Palette
constexpr COLORREF kBgWindow     = RGB(24, 26, 32);
constexpr COLORREF kBgInput      = RGB(37, 40, 50);
constexpr COLORREF kBorderWindow = RGB(65, 70, 84);
constexpr COLORREF kBorderInput  = RGB(69, 75, 89);
constexpr COLORREF kBorderFocus  = RGB(99, 102, 241);
constexpr COLORREF kTextPrimary  = RGB(245, 247, 250);
constexpr COLORREF kTextMuted    = RGB(156, 163, 175);
constexpr COLORREF kTextDim      = RGB(120, 128, 144);
constexpr COLORREF kAccent       = RGB(79, 70, 229);
constexpr COLORREF kAccentHover  = RGB(99, 102, 241);
constexpr COLORREF kBtnHover     = RGB(45, 50, 64);
constexpr COLORREF kCloseHover   = RGB(196, 43, 28);

enum class HoverZone { None, Settings, Close, Send };

struct BalloonMsg {
    std::wstring title;
    std::wstring body;
    DWORD flags = NIIF_INFO;
};

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HWND hEdit = nullptr;
    int dpi = 96;

    HFONT fontTitle = nullptr;
    HFONT fontBadge = nullptr;
    HFONT fontInput = nullptr;
    HFONT fontStatus = nullptr;
    HFONT fontBtn = nullptr;
    HFONT fontIcon = nullptr;
    HBRUSH brInput = nullptr;

    RECT rcSettingsBtn{};
    RECT rcCloseBtn{};
    RECT rcSendBtn{};
    RECT rcInputBox{};
    HoverZone hover = HoverZone::None;
    bool trackingMouse = false;

    NOTIFYICONDATAW nid{};
    bool trayAdded = false;
    HWND prevForeground = nullptr;
    bool settingsOpen = false;

    AppConfig cfg;
    std::wstring statusText;
    std::vector<AudioDeviceInfo> cachedMenuDevices;
    std::vector<SavedVoice> cachedMenuVoices; // active provider's tray voice switcher list

    // Async TTS Worker Queue
    std::mutex cfgMtx;
    std::mutex queueMtx;
    std::condition_variable queueCv;
    std::queue<std::wstring> queue;
    std::atomic<bool> shuttingDown{ false };
    std::thread worker;

    int S(int px) const { return MulDiv(px, dpi, 96); }
};

AppState* g_app = nullptr;

void PostStatus(const std::wstring& s) {
    if (!g_app || !g_app->hwnd) return;
    auto* copy = new std::wstring(s);
    if (!PostMessageW(g_app->hwnd, WM_APP_STATUS, 0, (LPARAM)copy)) delete copy;
}

void PostBalloon(const std::wstring& title, const std::wstring& body, DWORD flags = NIIF_INFO) {
    if (!g_app || !g_app->hwnd) return;
    auto* msg = new BalloonMsg{ title, body, flags };
    if (!PostMessageW(g_app->hwnd, WM_APP_BALLOON, 0, (LPARAM)msg)) delete msg;
}

void ShowTrayBalloonNow(AppState* app, const std::wstring& title, const std::wstring& body, DWORD flags) {
    if (!app->trayAdded) return;
    app->nid.uFlags = NIF_INFO;
    wcsncpy_s(app->nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(app->nid.szInfo, body.c_str(), _TRUNCATE);
    app->nid.dwInfoFlags = flags;
    Shell_NotifyIconW(NIM_MODIFY, &app->nid);
    app->nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
}

std::wstring BuildDefaultStatus(const AppState* app) {
    const auto& hk = FindHotkeyOption(app->cfg.hotkeyId);
    std::wstring hkLabel = hk.label;
    size_t paren = hkLabel.find(L" (");
    if (paren != std::wstring::npos) hkLabel = hkLabel.substr(0, paren);
    return L"Enter 发送  ·  Esc 隐藏  ·  " + hkLabel + L" 呼出";
}

std::wstring BuildVoiceBadge(const AppState* app) {
    wchar_t buf[160];
    const auto& pOpt = FindProviderOption(app->cfg.provider);
    if (app->cfg.provider == L"fish") {
        std::wstring name = app->cfg.voiceName.empty() ? L"默认音色" : app->cfg.voiceName;
        if (name.size() > 14) name = name.substr(0, 14) + L"…";
        std::swprintf(buf, 160, L"Fish · %s · %.1fx", name.c_str(), app->cfg.speed);
        return buf;
    }
    if (app->cfg.provider == L"edge") {
        std::wstring label = app->cfg.edgeVoice;
        for (const auto& ev : kEdgeVoiceOptions) {
            if (_wcsicmp(ev.shortName, app->cfg.edgeVoice.c_str()) == 0) {
                std::wstring full = ev.label;
                size_t paren = full.find(L'（');
                label = (paren != std::wstring::npos) ? full.substr(0, paren) : full;
                break;
            }
        }
        if (label.size() > 12) label = label.substr(0, 12) + L"…";
        std::swprintf(buf, 160, L"微软Edge · %s · %.1fx", label.c_str(), app->cfg.speed);
        return buf;
    }
    const auto& prof = GetActiveHttpProfile(app->cfg, app->cfg.provider);
    std::wstring v = prof.voice.empty() ? pOpt.shortName : prof.voice;
    size_t colon = v.rfind(L':');
    if (colon != std::wstring::npos && colon + 1 < v.size()) v = v.substr(colon + 1);
    if (v.size() > 12) v = v.substr(0, 12) + L"…";
    std::swprintf(buf, 160, L"%s · %s · %.1fx", pOpt.shortName, v.c_str(), app->cfg.speed);
    return buf;
}

bool RegisterConfiguredHotkey(AppState* app, bool notifyOnFail) {
    UnregisterHotKey(app->hwnd, kHotkeyId);
    const auto& hk = FindHotkeyOption(app->cfg.hotkeyId);
    bool ok = RegisterHotKey(app->hwnd, kHotkeyId, hk.modifiers | MOD_NOREPEAT, hk.vk) != FALSE;
    if (!ok && notifyOnFail) {
        ShowTrayBalloonNow(app, L"Game Voice TTS",
            std::wstring(L"快捷键 ") + hk.label + L" 已被占用，请右键托盘切换其他快捷键。",
            NIIF_WARNING);
    }
    return ok;
}

void UpdateLayout(AppState* app) {
    RECT rc{};
    GetClientRect(app->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    int pad = app->S(14);
    int btnW = app->S(28);
    int btnH = app->S(24);
    int topY = app->S(8);

    // Compact 28x24 top-right icon buttons (never stretched!)
    app->rcCloseBtn = { w - pad - btnW, topY, w - pad, topY + btnH };
    app->rcSettingsBtn = { app->rcCloseBtn.left - app->S(4) - btnW, topY, app->rcCloseBtn.left - app->S(4), topY + btnH };

    // Middle input frame
    app->rcInputBox = { pad, app->S(40), w - pad, app->S(94) };
    if (app->hEdit) {
        int editH = app->S(26);
        int editY = app->rcInputBox.top + ((app->rcInputBox.bottom - app->rcInputBox.top) - editH) / 2;
        MoveWindow(app->hEdit,
            app->rcInputBox.left + app->S(10),
            editY,
            (app->rcInputBox.right - app->rcInputBox.left) - app->S(20),
            editH,
            TRUE);
    }

    // Bottom right compact Send button
    int sendW = app->S(72);
    int sendH = app->S(28);
    app->rcSendBtn = { w - pad - sendW, h - app->S(12) - sendH, w - pad, h - app->S(12) };
}

void ShowComposer(AppState* app) {
    if (!IsWindowVisible(app->hwnd)) {
        HWND fg = GetForegroundWindow();
        if (fg && fg != app->hwnd) {
            app->prevForeground = fg;
        }
    }

    ShowWindow(app->hwnd, SW_SHOW);
    SetWindowPos(app->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(app->hwnd);
    if (app->hEdit) {
        SetFocus(app->hEdit);
        int len = GetWindowTextLengthW(app->hEdit);
        SendMessageW(app->hEdit, EM_SETSEL, len, len);
    }
    InvalidateRect(app->hwnd, nullptr, FALSE);
}

void HideComposer(AppState* app) {
    HWND target = app->prevForeground;
    app->prevForeground = nullptr;

    ShowWindow(app->hwnd, SW_HIDE);
    app->hover = HoverZone::None;

    if (target && target != app->hwnd && IsWindow(target)) {
        SetForegroundWindow(target);
    }
}

void EnqueueCurrentText(AppState* app) {
    int len = GetWindowTextLengthW(app->hEdit);
    std::wstring text((size_t)std::max(len, 0) + 1, L'\0');
    if (len > 0) {
        GetWindowTextW(app->hEdit, text.data(), len + 1);
        text.resize((size_t)len);
    } else {
        text.clear();
    }
    text = TrimWide(text);

    SetWindowTextW(app->hEdit, L"");
    HideComposer(app);

    if (text.empty()) return;

    const auto& pOpt = FindProviderOption(app->cfg.provider);
    if (app->cfg.provider == L"fish") {
        if (ReadApiKey().empty()) {
            app->statusText = L"请先点击右上角 ⚙ 或右键托盘设置 Fish Audio API Key";
            ShowTrayBalloonNow(app, L"Game Voice TTS", app->statusText, NIIF_WARNING);
            return;
        }
    } else if (pOpt.isHttpTemplate) {
        const auto& prof = GetActiveHttpProfile(app->cfg, app->cfg.provider);
        if (TrimWide(prof.url).empty()) {
            app->statusText = L"请先点击右上角 ⚙ 填写接口 URL";
            ShowTrayBalloonNow(app, L"Game Voice TTS", app->statusText, NIIF_WARNING);
            return;
        }
    }

    {
        std::lock_guard<std::mutex> lk(app->queueMtx);
        app->queue.push(std::move(text));
    }
    app->queueCv.notify_one();
}

void OpenSettings(AppState* app) {
    if (app->settingsOpen) return;
    app->settingsOpen = true;
    HideComposer(app);

    AppConfig newCfg;
    if (ShowSettingsDialog(app->hwnd, app->hInst, app->cfg, newCfg)) {
        bool hotkeyChanged = (_wcsicmp(app->cfg.hotkeyId.c_str(), newCfg.hotkeyId.c_str()) != 0);
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg = newCfg;
        }
        SaveConfig(newCfg);
        if (hotkeyChanged) {
            RegisterConfiguredHotkey(app, true);
        }
        app->statusText = BuildDefaultStatus(app);
        InvalidateRect(app->hwnd, nullptr, FALSE);
    }
    app->settingsOpen = false;
}

void WorkerLoop(AppState* app) {
    while (!app->shuttingDown.load()) {
        std::wstring text;
        {
            std::unique_lock<std::mutex> lk(app->queueMtx);
            app->queueCv.wait(lk, [&]() { return app->shuttingDown.load() || !app->queue.empty(); });
            if (app->shuttingDown.load()) break;
            text = std::move(app->queue.front());
            app->queue.pop();
        }

        AppConfig cfgCopy;
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            cfgCopy = app->cfg;
        }

        PostStatus(L"正在生成语音…");
        std::vector<uint8_t> audioBytes;
        std::wstring err;
        bool synthOk = false;
        if (cfgCopy.provider == L"fish") {
            synthOk = SynthesizeFishAudioWav(ReadApiKey(), cfgCopy, text, audioBytes, err);
        } else if (cfgCopy.provider == L"edge") {
            synthOk = SynthesizeEdgeTtsMp3(cfgCopy.edgeVoice, cfgCopy.speed, cfgCopy.edgePitchHz, cfgCopy.edgeVolumePct, text, audioBytes, err);
        } else {
            const auto& prof = GetActiveHttpProfile(cfgCopy, cfgCopy.provider);
            synthOk = SynthesizeCustomHttpAudio(ReadProviderApiKey(cfgCopy.provider), prof, cfgCopy.speed, text, audioBytes, err);
        }
        if (!synthOk) {
            LogError(L"TTS 合成失败: " + err);
            PostStatus(L"失败：" + err);
            PostBalloon(L"Game Voice TTS", L"合成失败：" + err, NIIF_ERROR);
            continue;
        }

        std::wstring resolvedName;
        std::wstring deviceId = ResolveTargetDeviceId(cfgCopy.outputDeviceId, cfgCopy.outputDeviceName, &resolvedName);
        PostStatus(L"正在播放 → " + resolvedName);

        if (!PlayAudioBytes(audioBytes, deviceId, cfgCopy.localMonitor, app->shuttingDown, err)) {
            if (!app->shuttingDown.load()) {
                LogError(L"音频播放失败: " + err);
                PostStatus(L"播放失败：" + err);
                PostBalloon(L"Game Voice TTS", L"播放失败：" + err, NIIF_ERROR);
            }
            continue;
        }

        PostStatus(BuildDefaultStatus(app));
    }
}

void FillRoundRect(HDC hdc, const RECT& rc, int radius, COLORREF fill, COLORREF border, bool drawBorder = true) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = drawBorder ? CreatePen(PS_SOLID, 1, border) : (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ oldBr = SelectObject(hdc, br);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(br);
    if (drawBorder) DeleteObject(pen);
}

void PaintComposer(AppState* app, HDC hdc) {
    RECT rc{};
    GetClientRect(app->hwnd, &rc);

    // Double buffer to prevent flicker
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    // Window background & outer border
    HBRUSH bgBr = CreateSolidBrush(kBgWindow);
    FillRect(mem, &rc, bgBr);
    DeleteObject(bgBr);

    HPEN borderPen = CreatePen(PS_SOLID, 1, kBorderWindow);
    HGDIOBJ oldPen = SelectObject(mem, borderPen);
    HGDIOBJ oldBr = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Rectangle(mem, 0, 0, rc.right, rc.bottom);
    SelectObject(mem, oldPen);
    SelectObject(mem, oldBr);
    DeleteObject(borderPen);

    SetBkMode(mem, TRANSPARENT);

    // Title left: GAME VOICE + voice badge
    int pad = app->S(14);
    RECT rcTitle{ pad, app->S(10), app->rcSettingsBtn.left - app->S(8), app->S(32) };
    SelectObject(mem, app->fontTitle);
    SetTextColor(mem, kTextMuted);
    DrawTextW(mem, L"GAME VOICE", -1, &rcTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SIZE titleSz{};
    GetTextExtentPoint32W(mem, L"GAME VOICE", 10, &titleSz);
    RECT rcBadge{ pad + titleSz.cx + app->S(10), app->S(10), app->rcSettingsBtn.left - app->S(8), app->S(32) };
    SelectObject(mem, app->fontBadge);
    SetTextColor(mem, kTextDim);
    std::wstring badge = BuildVoiceBadge(app);
    DrawTextW(mem, badge.c_str(), -1, &rcBadge, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Settings icon button (compact 28x24)
    if (app->hover == HoverZone::Settings) {
        FillRoundRect(mem, app->rcSettingsBtn, app->S(6), kBtnHover, kBtnHover, false);
    }
    SelectObject(mem, app->fontIcon);
    SetTextColor(mem, app->hover == HoverZone::Settings ? kTextPrimary : kTextMuted);
    RECT rcGear = app->rcSettingsBtn;
    DrawTextW(mem, L"⚙", -1, &rcGear, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Close icon button (compact 28x24)
    if (app->hover == HoverZone::Close) {
        FillRoundRect(mem, app->rcCloseBtn, app->S(6), kCloseHover, kCloseHover, false);
    }
    SelectObject(mem, app->fontIcon);
    SetTextColor(mem, app->hover == HoverZone::Close ? RGB(255, 255, 255) : kTextMuted);
    RECT rcX = app->rcCloseBtn;
    DrawTextW(mem, L"×", -1, &rcX, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Input box rounded frame
    bool focused = (GetFocus() == app->hEdit);
    FillRoundRect(mem, app->rcInputBox, app->S(8), kBgInput, focused ? kBorderFocus : kBorderInput, true);

    // Status text bottom-left
    RECT rcStatus{ pad, app->rcSendBtn.top, app->rcSendBtn.left - app->S(10), app->rcSendBtn.bottom };
    SelectObject(mem, app->fontStatus);
    SetTextColor(mem, kTextMuted);
    DrawTextW(mem, app->statusText.c_str(), -1, &rcStatus, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Compact Send button bottom-right
    COLORREF sendBg = (app->hover == HoverZone::Send) ? kAccentHover : kAccent;
    FillRoundRect(mem, app->rcSendBtn, app->S(7), sendBg, sendBg, false);
    SelectObject(mem, app->fontBtn);
    SetTextColor(mem, RGB(255, 255, 255));
    RECT rcSend = app->rcSendBtn;
    DrawTextW(mem, L"发送", -1, &rcSend, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void ShowTrayContextMenu(AppState* app) {
    HMENU menu = CreatePopupMenu();

    const auto& curHk = FindHotkeyOption(app->cfg.hotkeyId);
    std::wstring showLabel = std::wstring(L"显示输入框 (") + curHk.label + L")";
    AppendMenuW(menu, MF_STRING, IDM_SHOW, showLabel.c_str());
    SetMenuDefaultItem(menu, IDM_SHOW, FALSE);
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"声音与音频路由设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // Quick TTS provider switcher submenu (all 8 providers directly!)
    HMENU provSub = CreatePopupMenu();
    constexpr size_t provCount = sizeof(kProviderOptions) / sizeof(kProviderOptions[0]);
    for (size_t i = 0; i < provCount; ++i) {
        UINT flags = MF_STRING | (_wcsicmp(kProviderOptions[i].id, app->cfg.provider.c_str()) == 0 ? MF_CHECKED : 0);
        AppendMenuW(provSub, flags, IDM_PROVIDER_BASE + (UINT)i, kProviderOptions[i].displayName);
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)provSub, L"TTS 引擎切换");

    // Quick voice switcher submenu (adapts automatically to the active TTS engine!)
    app->cachedMenuVoices.clear();
    HMENU voiceSub = CreatePopupMenu();
    if (app->cfg.provider == L"fish") {
        AppendMenuW(voiceSub, MF_STRING | (app->cfg.referenceId.empty() ? MF_CHECKED : 0), IDM_VOICE_DEFAULT, L"默认音色");
        for (size_t i = 0; i < app->cfg.recentVoices.size(); ++i) {
            const auto& v = app->cfg.recentVoices[i];
            app->cachedMenuVoices.push_back(v);
            UINT flags = MF_STRING | (_wcsicmp(v.id.c_str(), app->cfg.referenceId.c_str()) == 0 ? MF_CHECKED : 0);
            AppendMenuW(voiceSub, flags, IDM_VOICE_BASE + (UINT)i, v.name.c_str());
        }
    } else if (app->cfg.provider == L"edge") {
        bool matchedCurrent = false;
        for (const auto& ev : kEdgeVoiceOptions) {
            bool cur = (_wcsicmp(ev.shortName, app->cfg.edgeVoice.c_str()) == 0);
            if (cur) matchedCurrent = true;
            UINT idx = (UINT)app->cachedMenuVoices.size();
            app->cachedMenuVoices.push_back({ ev.shortName, ev.label });
            AppendMenuW(voiceSub, MF_STRING | (cur ? MF_CHECKED : 0), IDM_VOICE_BASE + idx, ev.label);
        }
        if (!matchedCurrent && !app->cfg.edgeVoice.empty()) {
            UINT idx = (UINT)app->cachedMenuVoices.size();
            app->cachedMenuVoices.push_back({ app->cfg.edgeVoice, app->cfg.edgeVoice });
            AppendMenuW(voiceSub, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(voiceSub, MF_STRING | MF_CHECKED, IDM_VOICE_BASE + idx, app->cfg.edgeVoice.c_str());
        }
    } else {
        const auto& prof = GetActiveHttpProfile(app->cfg, app->cfg.provider);
        auto builtins = GetBuiltinVoicesForProvider(app->cfg.provider);
        auto alreadyAdded = [&](const std::wstring& val) {
            for (const auto& x : app->cachedMenuVoices) {
                if (_wcsicmp(x.id.c_str(), val.c_str()) == 0) return true;
            }
            return false;
        };
        for (const auto& b : builtins) {
            UINT idx = (UINT)app->cachedMenuVoices.size();
            app->cachedMenuVoices.push_back({ b.value, b.label });
            bool cur = (_wcsicmp(b.value, prof.voice.c_str()) == 0);
            AppendMenuW(voiceSub, MF_STRING | (cur ? MF_CHECKED : 0), IDM_VOICE_BASE + idx, b.label);
        }
        bool addedCustomSep = false;
        for (const auto& rv : prof.recentVoices) {
            if (alreadyAdded(rv)) continue;
            if (!builtins.empty() && !addedCustomSep) {
                AppendMenuW(voiceSub, MF_SEPARATOR, 0, nullptr);
                addedCustomSep = true;
            }
            UINT idx = (UINT)app->cachedMenuVoices.size();
            app->cachedMenuVoices.push_back({ rv, rv });
            bool cur = (_wcsicmp(rv.c_str(), prof.voice.c_str()) == 0);
            AppendMenuW(voiceSub, MF_STRING | (cur ? MF_CHECKED : 0), IDM_VOICE_BASE + idx, rv.c_str());
        }
        if (!prof.voice.empty() && !alreadyAdded(prof.voice)) {
            if (!app->cachedMenuVoices.empty() && !addedCustomSep) {
                AppendMenuW(voiceSub, MF_SEPARATOR, 0, nullptr);
            }
            UINT idx = (UINT)app->cachedMenuVoices.size();
            app->cachedMenuVoices.push_back({ prof.voice, prof.voice });
            AppendMenuW(voiceSub, MF_STRING | MF_CHECKED, IDM_VOICE_BASE + idx, prof.voice.c_str());
        }
        if (app->cachedMenuVoices.empty()) {
            AppendMenuW(voiceSub, MF_STRING | MF_GRAYED, 0, L"（请在设置中填写音色名）");
        }
    }
    const auto& curProv = FindProviderOption(app->cfg.provider);
    std::wstring voiceMenuTitle = std::wstring(L"常用音色切换（") + curProv.shortName + L"）";
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)voiceSub, voiceMenuTitle.c_str());

    // Output device submenu
    app->cachedMenuDevices = EnumerateOutputDevices();
    HMENU devSub = CreatePopupMenu();
    AppendMenuW(devSub, MF_STRING | (app->cfg.outputDeviceId.empty() ? MF_CHECKED : 0),
        IDM_DEVICE_AUTO, L"自动（优先虚拟声卡）");
    AppendMenuW(devSub, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < app->cachedMenuDevices.size(); ++i) {
        const auto& d = app->cachedMenuDevices[i];
        std::wstring label = d.isVirtualCable ? (L"[虚拟声卡] " + d.name) : d.name;
        UINT flags = MF_STRING | (d.id == app->cfg.outputDeviceId ? MF_CHECKED : 0);
        AppendMenuW(devSub, flags, IDM_DEVICE_BASE + (UINT)i, label.c_str());
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)devSub, L"输出设备");

    AppendMenuW(menu, MF_STRING | (app->cfg.localMonitor ? MF_CHECKED : 0),
        IDM_TOGGLE_MONITOR, L"同时耳机本地监听");

    // Hotkey submenu
    HMENU hkSub = CreatePopupMenu();
    constexpr size_t hkCount = sizeof(kHotkeyOptions) / sizeof(kHotkeyOptions[0]);
    for (size_t i = 0; i < hkCount; ++i) {
        UINT flags = MF_STRING | (_wcsicmp(kHotkeyOptions[i].id, app->cfg.hotkeyId.c_str()) == 0 ? MF_CHECKED : 0);
        AppendMenuW(hkSub, flags, IDM_HOTKEY_BASE + (UINT)i, kHotkeyOptions[i].label);
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)hkSub, L"呼出快捷键");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(app->hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, app->hwnd, nullptr);
    DestroyMenu(menu);

    if (cmd == IDM_SHOW) {
        ShowComposer(app);
    } else if (cmd == IDM_SETTINGS) {
        OpenSettings(app);
    } else if (cmd == IDM_TOGGLE_MONITOR) {
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg.localMonitor = !app->cfg.localMonitor;
        }
        SaveConfig(app->cfg);
        ShowTrayBalloonNow(app, L"Game Voice TTS",
            app->cfg.localMonitor ? L"已开启：同时在默认耳机本地监听" : L"已关闭：仅输出到目标设备",
            NIIF_INFO);
    } else if (cmd == IDM_EXIT) {
        DestroyWindow(app->hwnd);
    } else if (cmd >= IDM_PROVIDER_BASE && cmd < IDM_PROVIDER_BASE + provCount) {
        const auto& chosen = kProviderOptions[cmd - IDM_PROVIDER_BASE];
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg.provider = chosen.id;
        }
        SaveConfig(app->cfg);
        InvalidateRect(app->hwnd, nullptr, FALSE);
        ShowTrayBalloonNow(app, L"Game Voice TTS",
            std::wstring(L"已切换 TTS 引擎：") + chosen.shortName,
            NIIF_INFO);
    } else if (cmd == IDM_VOICE_DEFAULT) {
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg.referenceId.clear();
            app->cfg.voiceName = L"默认音色";
        }
        SaveConfig(app->cfg);
        InvalidateRect(app->hwnd, nullptr, FALSE);
    } else if (cmd >= IDM_VOICE_BASE && cmd < IDM_VOICE_BASE + app->cachedMenuVoices.size()) {
        const auto& v = app->cachedMenuVoices[cmd - IDM_VOICE_BASE];
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            if (app->cfg.provider == L"fish") {
                app->cfg.referenceId = v.id;
                app->cfg.voiceName = v.name;
            } else if (app->cfg.provider == L"edge") {
                app->cfg.edgeVoice = v.id;
            } else {
                auto& prof = app->cfg.httpProfiles[app->cfg.provider];
                if (prof.url.empty()) prof = GetDefaultHttpProfile(app->cfg.provider);
                prof.voice = v.id;
                AddRecentHttpVoice(prof, v.id);
            }
        }
        SaveConfig(app->cfg);
        InvalidateRect(app->hwnd, nullptr, FALSE);
        ShowTrayBalloonNow(app, L"Game Voice TTS", L"已切换音色：" + v.name, NIIF_INFO);
    } else if (cmd == IDM_DEVICE_AUTO) {
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg.outputDeviceId.clear();
            app->cfg.outputDeviceName.clear();
        }
        SaveConfig(app->cfg);
    } else if (cmd >= IDM_DEVICE_BASE && cmd < IDM_DEVICE_BASE + app->cachedMenuDevices.size()) {
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            const auto& d = app->cachedMenuDevices[cmd - IDM_DEVICE_BASE];
            app->cfg.outputDeviceId = d.id;
            app->cfg.outputDeviceName = d.name;
        }
        SaveConfig(app->cfg);
    } else if (cmd >= IDM_HOTKEY_BASE && cmd < IDM_HOTKEY_BASE + hkCount) {
        {
            std::lock_guard<std::mutex> lk(app->cfgMtx);
            app->cfg.hotkeyId = kHotkeyOptions[cmd - IDM_HOTKEY_BASE].id;
        }
        SaveConfig(app->cfg);
        if (RegisterConfiguredHotkey(app, true)) {
            app->statusText = BuildDefaultStatus(app);
            InvalidateRect(app->hwnd, nullptr, FALSE);
            ShowTrayBalloonNow(app, L"Game Voice TTS",
                std::wstring(L"快捷键已切换为：") + kHotkeyOptions[cmd - IDM_HOTKEY_BASE].label,
                NIIF_INFO);
        }
    }
}

LRESULT CALLBACK InputEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR dwRefData) {
    auto* app = reinterpret_cast<AppState*>(dwRefData);
    switch (msg) {
        case WM_KEYDOWN:
            if (wParam == VK_RETURN) {
                EnqueueCurrentText(app);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                HideComposer(app);
                return 0;
            }
            if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                SendMessageW(hwnd, EM_SETSEL, 0, -1);
                return 0;
            }
            break;
        case WM_CHAR:
            // Suppress system beep on Enter / Esc / Ctrl+A
            if (wParam == VK_RETURN || wParam == VK_ESCAPE || wParam == 1) {
                return 0;
            }
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(app->hwnd, &app->rcInputBox, FALSE);
            break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void CreateFontsAndBrushes(AppState* app) {
    auto mk = [&](int px, int weight) {
        return CreateFontW(-app->S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    app->fontTitle  = mk(12, FW_BOLD);
    app->fontBadge  = mk(12, FW_NORMAL);
    app->fontInput  = mk(18, FW_NORMAL);
    app->fontStatus = mk(12, FW_NORMAL);
    app->fontBtn    = mk(13, FW_SEMIBOLD);
    app->fontIcon   = mk(15, FW_NORMAL);
    app->brInput    = CreateSolidBrush(kBgInput);
}

void DestroyFontsAndBrushes(AppState* app) {
    HFONT* fonts[] = { &app->fontTitle, &app->fontBadge, &app->fontInput, &app->fontStatus, &app->fontBtn, &app->fontIcon };
    for (auto* f : fonts) {
        if (*f) { DeleteObject(*f); *f = nullptr; }
    }
    if (app->brInput) { DeleteObject(app->brInput); app->brInput = nullptr; }
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* app = g_app;

    switch (msg) {
        case WM_CREATE: {
            app->hwnd = hwnd;
            app->dpi = (int)GetDpiForWindow(hwnd);
            if (app->dpi <= 0) app->dpi = 96;

            // Native Win11 rounded corners + dark border
            DWORD cornerPref = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
            COLORREF borderCol = kBorderWindow;
            DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderCol, sizeof(borderCol));

            CreateFontsAndBrushes(app);

            app->hEdit = CreateWindowExW(0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                0, 0, 100, 28, hwnd, (HMENU)(INT_PTR)IDC_INPUT_EDIT, app->hInst, nullptr);
            SendMessageW(app->hEdit, WM_SETFONT, (WPARAM)app->fontInput, TRUE);
            SendMessageW(app->hEdit, EM_SETLIMITTEXT, 1000, 0);
            SetWindowSubclass(app->hEdit, InputEditSubclassProc, 1, (DWORD_PTR)app);

            UpdateLayout(app);

            // System tray icon
            app->nid.cbSize = sizeof(app->nid);
            app->nid.hWnd = hwnd;
            app->nid.uID = kTrayIconId;
            app->nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
            app->nid.uCallbackMessage = WM_APP_TRAY;
            app->nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            wcsncpy_s(app->nid.szTip, L"Game Voice TTS", _TRUNCATE);
            app->trayAdded = Shell_NotifyIconW(NIM_ADD, &app->nid) != FALSE;

            bool hkOk = RegisterConfiguredHotkey(app, false);
            app->statusText = BuildDefaultStatus(app);

            const auto& hk = FindHotkeyOption(app->cfg.hotkeyId);
            if (!hkOk) {
                ShowTrayBalloonNow(app, L"Game Voice TTS",
                    std::wstring(L"快捷键 ") + hk.label + L" 注册失败，请右键右下角托盘图标更换快捷键。",
                    NIIF_WARNING);
            } else if (ReadApiKey().empty()) {
                ShowTrayBalloonNow(app, L"Game Voice TTS 已启动",
                    std::wstring(L"按 ") + hk.label + L" 呼出；首次使用请右键托盘或点右上角 ⚙ 设置 API Key。",
                    NIIF_INFO);
            } else {
                ShowTrayBalloonNow(app, L"Game Voice TTS 已就绪",
                    std::wstring(L"按 ") + hk.label + L" 呼出输入框。",
                    NIIF_INFO);
            }
            return 0;
        }
        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            SetTextColor(hdcEdit, kTextPrimary);
            SetBkColor(hdcEdit, kBgInput);
            return (LRESULT)app->brInput;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            PaintComposer(app, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!app->trackingMouse) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                app->trackingMouse = true;
            }
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            HoverZone next = HoverZone::None;
            if (PtInRect(&app->rcSettingsBtn, pt)) next = HoverZone::Settings;
            else if (PtInRect(&app->rcCloseBtn, pt)) next = HoverZone::Close;
            else if (PtInRect(&app->rcSendBtn, pt)) next = HoverZone::Send;

            if (next != app->hover) {
                app->hover = next;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            SetCursor(LoadCursorW(nullptr, next == HoverZone::None ? IDC_ARROW : IDC_HAND));
            return 0;
        }
        case WM_MOUSELEAVE:
            app->trackingMouse = false;
            if (app->hover != HoverZone::None) {
                app->hover = HoverZone::None;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (PtInRect(&app->rcCloseBtn, pt)) {
                HideComposer(app);
                return 0;
            }
            if (PtInRect(&app->rcSettingsBtn, pt)) {
                OpenSettings(app);
                return 0;
            }
            if (PtInRect(&app->rcSendBtn, pt)) {
                EnqueueCurrentText(app);
                return 0;
            }
            if (PtInRect(&app->rcInputBox, pt)) {
                SetFocus(app->hEdit);
                return 0;
            }
            // Drag window from title bar / empty background
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        case WM_EXITSIZEMOVE: {
            RECT wr{};
            if (GetWindowRect(hwnd, &wr)) {
                app->cfg.winX = wr.left;
                app->cfg.winY = wr.top;
                SaveConfig(app->cfg);
            }
            return 0;
        }
        case WM_HOTKEY:
            if (wParam == kHotkeyId) {
                if (IsWindowVisible(hwnd)) HideComposer(app);
                else ShowComposer(app);
                return 0;
            }
            break;
        case WM_APP_TRAY:
            if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
                ShowTrayContextMenu(app);
            } else if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
                ShowComposer(app);
            }
            return 0;
        case WM_APP_STATUS: {
            auto* s = reinterpret_cast<std::wstring*>(lParam);
            if (s) {
                app->statusText = std::move(*s);
                delete s;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_BALLOON: {
            auto* b = reinterpret_cast<BalloonMsg*>(lParam);
            if (b) {
                ShowTrayBalloonNow(app, b->title, b->body, b->flags);
                delete b;
            }
            return 0;
        }
        case WM_CLOSE:
            // Alt+F4 hides to tray instead of killing background app
            HideComposer(app);
            return 0;
        case WM_DESTROY:
            UnregisterHotKey(hwnd, kHotkeyId);
            if (app->trayAdded) {
                Shell_NotifyIconW(NIM_DELETE, &app->nid);
                app->trayAdded = false;
            }
            DestroyFontsAndBrushes(app);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\GameVoiceTts_SingleInstance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        MessageBoxW(nullptr, L"Game Voice TTS 已在后台运行，请检查右下角系统托盘图标或直接按快捷键呼出。",
            L"Game Voice TTS", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    AppState app;
    app.hInst = hInst;
    app.cfg = LoadConfig();
    g_app = &app;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"GameVoiceTtsMainWnd";
    RegisterClassExW(&wc);

    // Compute DPI-scaled window size and position
    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);

    HDC screenDc = GetDC(nullptr);
    int initDpi = screenDc ? GetDeviceCaps(screenDc, LOGPIXELSX) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);
    if (initDpi <= 0) initDpi = 96;
    app.dpi = initDpi;

    int winW = app.S(460);
    int winH = app.S(146);
    int winX = app.cfg.winX;
    int winY = app.cfg.winY;
    if (winX < mi.rcWork.left || winX > mi.rcWork.right - app.S(80) ||
        winY < mi.rcWork.top || winY > mi.rcWork.bottom - app.S(40)) {
        winX = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
        winY = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"Game Voice TTS",
        WS_POPUP,
        winX, winY, winW, winH,
        nullptr,
        nullptr,
        hInst,
        nullptr);

    if (!hwnd) {
        MessageBoxW(nullptr, L"创建主窗口失败。", L"Game Voice TTS", MB_OK | MB_ICONERROR);
        CoUninitialize();
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return 1;
    }

    app.worker = std::thread(WorkerLoop, &app);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.shuttingDown.store(true);
    app.queueCv.notify_all();
    if (app.worker.joinable()) app.worker.join();

    g_app = nullptr;
    CoUninitialize();
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
