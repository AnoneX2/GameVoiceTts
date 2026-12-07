#include "settings_dialog.h"
#include "audio.h"
#include "fish_api.h"
#include "json_mini.h"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

namespace gvt {

namespace {

enum CtrlId : int {
    IDC_API_KEY = 2001,
    IDC_MODEL_COMBO,
    IDC_LATENCY_COMBO,
    IDC_VOICE_NAME,
    IDC_VOICE_ID,
    IDC_BTN_CLEAR_VOICE,
    IDC_SEARCH_KW,
    IDC_BTN_SEARCH,
    IDC_BTN_FEMALE,
    IDC_BTN_MALE,
    IDC_BTN_POPULAR,
    IDC_BTN_MY_VOICES,
    IDC_VOICE_LIST,
    IDC_SEARCH_STATUS,
    IDC_SPEED_SLIDER,
    IDC_SPEED_LABEL,
    IDC_VOL_SLIDER,
    IDC_VOL_LABEL,
    IDC_BTN_PREVIEW,
    IDC_DEVICE_COMBO,
    IDC_BTN_REFRESH_DEV,
    IDC_CHK_MONITOR,
    IDC_MIC_GUIDE,
    IDC_BTN_VBCABLE,
    IDC_HOTKEY_COMBO,
    IDC_BTN_SAVE,
    IDC_BTN_CANCEL
};

constexpr UINT WM_APP_SEARCH_DONE = WM_APP + 101;
constexpr UINT WM_APP_PREVIEW_DONE = WM_APP + 102;

struct SearchResultPayload {
    bool ok = false;
    std::vector<VoiceSearchItem> items;
    std::wstring error;
};

struct PreviewResultPayload {
    bool ok = false;
    std::wstring message;
};

struct SettingsState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    int dpi = 96;

    AppConfig cfg;
    bool saved = false;
    bool closed = false;
    bool hasExistingKey = false;

    std::vector<AudioDeviceInfo> devices;
    std::vector<VoiceSearchItem> searchResults;
    std::atomic<bool> cancelPreview{ false };
    std::atomic<bool> previewBusy{ false };
    std::atomic<bool> searchBusy{ false };

    int S(int px) const { return MulDiv(px, dpi, 96); }
};

std::wstring GetControlText(HWND hCtrl) {
    int len = GetWindowTextLengthW(hCtrl);
    if (len <= 0) return {};
    std::wstring buf((size_t)len + 1, L'\0');
    GetWindowTextW(hCtrl, buf.data(), len + 1);
    buf.resize((size_t)len);
    return buf;
}

void UpdateSliderLabels(SettingsState* st) {
    int sp = (int)SendDlgItemMessageW(st->hwnd, IDC_SPEED_SLIDER, TBM_GETPOS, 0, 0);
    int vl = (int)SendDlgItemMessageW(st->hwnd, IDC_VOL_SLIDER, TBM_GETPOS, 0, 0);
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%.1fx", sp / 10.0);
    SetDlgItemTextW(st->hwnd, IDC_SPEED_LABEL, buf);
    std::swprintf(buf, 64, L"%+d dB", vl);
    SetDlgItemTextW(st->hwnd, IDC_VOL_LABEL, buf);
}

void PopulateDeviceDropdown(SettingsState* st, const std::wstring& selectId, const std::wstring& selectName) {
    HWND hCombo = GetDlgItem(st->hwnd, IDC_DEVICE_COMBO);
    SendMessageW(hCombo, CB_RESETCONTENT, 0, 0);
    st->devices = EnumerateOutputDevices();

    SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"自动（优先虚拟声卡 CABLE Input / VoiceMeeter）");
    int selIndex = 0;

    for (size_t i = 0; i < st->devices.size(); ++i) {
        const auto& d = st->devices[i];
        std::wstring label;
        if (d.isVirtualCable) label += L"[虚拟声卡·推荐] ";
        else if (d.isDefault) label += L"[系统默认] ";
        label += d.name;

        SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)label.c_str());
        if (!selectId.empty() && d.id == selectId) {
            selIndex = (int)i + 1;
        } else if (selIndex == 0 && !selectName.empty() && _wcsicmp(d.name.c_str(), selectName.c_str()) == 0) {
            selIndex = (int)i + 1;
        }
    }
    SendMessageW(hCombo, CB_SETCURSEL, selIndex, 0);

    auto vm = DetectVirtualMicStatus();
    HWND hGuide = GetDlgItem(st->hwnd, IDC_MIC_GUIDE);
    HWND hVbBtn = GetDlgItem(st->hwnd, IDC_BTN_VBCABLE);
    if (vm.hasVirtualPlayback) {
        std::wstring msg = L"已检测到虚拟声卡：" + vm.virtualPlaybackName + L"。";
        if (vm.hasVirtualCapture) {
            msg += L"\r\n请在语音频道/游戏设置中将「麦克风输入设备」选为：" + vm.virtualCaptureName;
        } else {
            msg += L"\r\n请在语音软件中将麦克风设为对应的虚拟录音端（如 CABLE Output / VoiceMeeter Output）。";
        }
        SetWindowTextW(hGuide, msg.c_str());
        ShowWindow(hVbBtn, SW_HIDE);
    } else {
        SetWindowTextW(
            hGuide,
            L"提示：未检测到虚拟声卡！Windows 不允许软件直接向物理麦克风写入声音，\r\n"
            L"需安装免费虚拟声卡（如 VB-CABLE）：本软件输出选 CABLE Input，语音软件麦克风选 CABLE Output。");
        ShowWindow(hVbBtn, SW_SHOW);
    }
}

AppConfig CollectFormConfig(SettingsState* st) {
    AppConfig c = st->cfg;
    c.model = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_MODEL_COMBO)));
    if (c.model.empty()) c.model = L"s3-pro-free";

    int latIdx = (int)SendDlgItemMessageW(st->hwnd, IDC_LATENCY_COMBO, CB_GETCURSEL, 0, 0);
    c.latency = (latIdx == 1) ? L"normal" : L"balanced";

    std::wstring rawId = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_VOICE_ID)));
    c.referenceId = ExtractVoiceId(rawId);
    c.voiceName = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_VOICE_NAME)));
    if (c.referenceId.empty()) {
        c.voiceName = L"默认音色";
    } else if (c.voiceName.empty() || c.voiceName == L"默认音色") {
        c.voiceName = c.referenceId.substr(0, std::min<size_t>(c.referenceId.size(), 10));
    }

    int sp = (int)SendDlgItemMessageW(st->hwnd, IDC_SPEED_SLIDER, TBM_GETPOS, 0, 0);
    int vl = (int)SendDlgItemMessageW(st->hwnd, IDC_VOL_SLIDER, TBM_GETPOS, 0, 0);
    c.speed = std::clamp(sp / 10.0, 0.5, 2.0);
    c.volume = std::clamp((double)vl, -15.0, 15.0);

    int devIdx = (int)SendDlgItemMessageW(st->hwnd, IDC_DEVICE_COMBO, CB_GETCURSEL, 0, 0);
    if (devIdx > 0 && (size_t)(devIdx - 1) < st->devices.size()) {
        c.outputDeviceId = st->devices[devIdx - 1].id;
        c.outputDeviceName = st->devices[devIdx - 1].name;
    } else {
        c.outputDeviceId.clear();
        c.outputDeviceName.clear();
    }

    c.localMonitor = (SendDlgItemMessageW(st->hwnd, IDC_CHK_MONITOR, BM_GETCHECK, 0, 0) == BST_CHECKED);

    int hkIdx = (int)SendDlgItemMessageW(st->hwnd, IDC_HOTKEY_COMBO, CB_GETCURSEL, 0, 0);
    constexpr int hkCount = (int)(sizeof(kHotkeyOptions) / sizeof(kHotkeyOptions[0]));
    if (hkIdx >= 0 && hkIdx < hkCount) {
        c.hotkeyId = kHotkeyOptions[hkIdx].id;
    }

    return c;
}

std::wstring GetEffectiveApiKey(SettingsState* st) {
    std::wstring typed = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_API_KEY)));
    if (!typed.empty()) return typed;
    return ReadApiKey();
}

void StartVoiceSearch(SettingsState* st, const std::wstring& keyword, const std::wstring& lang, const std::wstring& tag, bool selfOnly) {
    if (st->searchBusy.exchange(true)) return;
    std::wstring key = GetEffectiveApiKey(st);
    SetDlgItemTextW(st->hwnd, IDC_SEARCH_STATUS, L"正在从 Fish Audio 拉取音色列表…");
    HWND hwnd = st->hwnd;

    std::thread([hwnd, key, keyword, lang, tag, selfOnly]() {
        auto* payload = new SearchResultPayload();
        payload->ok = SearchFishAudioVoices(key, keyword, lang, tag, selfOnly, payload->items, payload->error);
        if (!PostMessageW(hwnd, WM_APP_SEARCH_DONE, 0, (LPARAM)payload)) {
            delete payload;
        }
    }).detach();
}

void StartPreview(SettingsState* st) {
    if (st->previewBusy.exchange(true)) return;
    std::wstring key = GetEffectiveApiKey(st);
    AppConfig tmpCfg = CollectFormConfig(st);
    EnableWindow(GetDlgItem(st->hwnd, IDC_BTN_PREVIEW), FALSE);
    SetDlgItemTextW(st->hwnd, IDC_BTN_PREVIEW, L"试听中…");
    st->cancelPreview.store(false);
    HWND hwnd = st->hwnd;
    auto* cancelPtr = &st->cancelPreview;

    std::thread([hwnd, key, tmpCfg, cancelPtr]() {
        auto* payload = new PreviewResultPayload();
        std::vector<uint8_t> wav;
        std::wstring err;
        if (!SynthesizeFishAudioWav(key, tmpCfg, L"你好，这是游戏语音测试，听到请回复。", wav, err)) {
            payload->ok = false;
            payload->message = err;
        } else {
            std::wstring resolvedId = ResolveTargetDeviceId(tmpCfg.outputDeviceId, tmpCfg.outputDeviceName);
            // During preview, always let the user hear it locally too if they selected a virtual cable
            bool monitorForPreview = true;
            if (!PlayWavBytes(wav, resolvedId, monitorForPreview, *cancelPtr, err)) {
                payload->ok = false;
                payload->message = err;
            } else {
                payload->ok = true;
                payload->message = L"试听完成";
            }
        }
        if (!PostMessageW(hwnd, WM_APP_PREVIEW_DONE, 0, (LPARAM)payload)) {
            delete payload;
        }
    }).detach();
}

HWND MakeCtrl(SettingsState* st, const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int x, int y, int w, int h, int id, bool bold = false) {
    HWND ctrl = CreateWindowExW(exStyle, cls, text, style | WS_CHILD | WS_VISIBLE,
        st->S(x), st->S(y), st->S(w), st->S(h), st->hwnd, (HMENU)(INT_PTR)id, st->hInst, nullptr);
    SendMessageW(ctrl, WM_SETFONT, (WPARAM)(bold ? st->boldFont : st->font), TRUE);
    return ctrl;
}

void CreateDialogControls(SettingsState* st) {
    int y = 12;

    // --- Section 1: Fish Audio API & Voice ---
    MakeCtrl(st, L"STATIC", L"1. Fish Audio 接口与音色设置", SS_LEFT, 0, 16, y, 540, 20, 0, true);
    y += 24;

    MakeCtrl(st, L"STATIC", L"API Key：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    HWND hKey = MakeCtrl(st, L"EDIT", L"", ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 90, y, 470, 24, IDC_API_KEY);
    st->hasExistingKey = !ReadApiKey().empty();
    SendMessageW(hKey, EM_SETCUEBANNER, TRUE,
        (LPARAM)(st->hasExistingKey ? L"已加密保存（留空保持不变，输入新 Key 可覆盖）" : L"请粘贴你的 Fish Audio API Key"));
    y += 32;

    MakeCtrl(st, L"STATIC", L"TTS 模型：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    HWND hModel = MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 90, y, 185, 160, IDC_MODEL_COMBO);
    const wchar_t* models[] = { L"s3-pro-free", L"s3-pro", L"s2.1-pro-free", L"s2.1-pro", L"s2-pro" };
    for (const auto* m : models) SendMessageW(hModel, CB_ADDSTRING, 0, (LPARAM)m);
    SetWindowTextW(hModel, st->cfg.model.c_str());

    MakeCtrl(st, L"STATIC", L"延迟模式：", SS_LEFT, 0, 290, y + 3, 72, 20, 0);
    HWND hLat = MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 362, y, 198, 120, IDC_LATENCY_COMBO);
    SendMessageW(hLat, CB_ADDSTRING, 0, (LPARAM)L"balanced（低延迟·推荐）");
    SendMessageW(hLat, CB_ADDSTRING, 0, (LPARAM)L"normal（更稳音质）");
    SendMessageW(hLat, CB_SETCURSEL, st->cfg.latency == L"normal" ? 1 : 0, 0);
    y += 32;

    MakeCtrl(st, L"STATIC", L"当前音色：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    HWND hVName = MakeCtrl(st, L"EDIT", st->cfg.voiceName.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 90, y, 140, 24, IDC_VOICE_NAME);
    SendMessageW(hVName, EM_SETCUEBANNER, TRUE, (LPARAM)L"自定义备注名");

    MakeCtrl(st, L"STATIC", L"ID：", SS_LEFT, 0, 236, y + 3, 24, 20, 0);
    HWND hVId = MakeCtrl(st, L"EDIT", st->cfg.referenceId.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 260, y, 224, 24, IDC_VOICE_ID);
    SendMessageW(hVId, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空=默认；可粘贴 fish.audio 链接或 ID");
    MakeCtrl(st, L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP, 0, 490, y, 70, 24, IDC_BTN_CLEAR_VOICE);
    y += 32;

    // Online Voice Search Bar
    MakeCtrl(st, L"STATIC", L"找男女声：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    HWND hKw = MakeCtrl(st, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 90, y, 146, 24, IDC_SEARCH_KW);
    SendMessageW(hKw, EM_SETCUEBANNER, TRUE, (LPARAM)L"关键词(如御姐/大叔)");
    MakeCtrl(st, L"BUTTON", L"搜索", BS_PUSHBUTTON | WS_TABSTOP, 0, 242, y, 52, 24, IDC_BTN_SEARCH);
    MakeCtrl(st, L"BUTTON", L"中文女声", BS_PUSHBUTTON | WS_TABSTOP, 0, 300, y, 68, 24, IDC_BTN_FEMALE);
    MakeCtrl(st, L"BUTTON", L"中文男声", BS_PUSHBUTTON | WS_TABSTOP, 0, 372, y, 68, 24, IDC_BTN_MALE);
    MakeCtrl(st, L"BUTTON", L"热门", BS_PUSHBUTTON | WS_TABSTOP, 0, 444, y, 54, 24, IDC_BTN_POPULAR);
    MakeCtrl(st, L"BUTTON", L"我的", BS_PUSHBUTTON | WS_TABSTOP, 0, 502, y, 58, 24, IDC_BTN_MY_VOICES);
    y += 30;

    MakeCtrl(st, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 90, y, 470, 112, IDC_VOICE_LIST);
    y += 116;

    MakeCtrl(st, L"STATIC", L"点击上方按钮在线浏览 Fish Audio 音色库，点击列表项即可选用（支持男女声及各类风格）。",
        SS_LEFT, 0, 90, y, 470, 18, IDC_SEARCH_STATUS);
    y += 24;

    // Speed & Volume Sliders + Preview Button
    MakeCtrl(st, L"STATIC", L"语速调节：", SS_LEFT, 0, 16, y + 4, 72, 20, 0);
    HWND hSp = MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 88, y, 150, 26, IDC_SPEED_SLIDER);
    SendMessageW(hSp, TBM_SETRANGE, TRUE, MAKELONG(5, 20));
    SendMessageW(hSp, TBM_SETPOS, TRUE, (LPARAM)(int)(st->cfg.speed * 10.0 + 0.5));
    MakeCtrl(st, L"STATIC", L"1.0x", SS_LEFT, 0, 242, y + 4, 42, 20, IDC_SPEED_LABEL);

    MakeCtrl(st, L"STATIC", L"音量：", SS_LEFT, 0, 286, y + 4, 42, 20, 0);
    HWND hVol = MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 326, y, 120, 26, IDC_VOL_SLIDER);
    SendMessageW(hVol, TBM_SETRANGE, TRUE, MAKELONG(-15, 15));
    SendMessageW(hVol, TBM_SETPOS, TRUE, (LPARAM)(int)(st->cfg.volume >= 0 ? st->cfg.volume + 0.5 : st->cfg.volume - 0.5));
    MakeCtrl(st, L"STATIC", L"+0 dB", SS_LEFT, 0, 448, y + 4, 48, 20, IDC_VOL_LABEL);
    UpdateSliderLabels(st);

    MakeCtrl(st, L"BUTTON", L"▶ 试听", BS_PUSHBUTTON | WS_TABSTOP, 0, 498, y, 62, 26, IDC_BTN_PREVIEW);
    y += 38;

    // --- Section 2: Audio Routing & Virtual Mic ---
    MakeCtrl(st, L"STATIC", L"2. 音频路由（如何让语音频道里的朋友听到）", SS_LEFT, 0, 16, y, 540, 20, 0, true);
    y += 24;

    MakeCtrl(st, L"STATIC", L"输出设备：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 90, y, 404, 200, IDC_DEVICE_COMBO);
    MakeCtrl(st, L"BUTTON", L"刷新", BS_PUSHBUTTON | WS_TABSTOP, 0, 500, y, 60, 24, IDC_BTN_REFRESH_DEV);
    y += 30;

    HWND hMon = MakeCtrl(st, L"BUTTON", L"同时在系统默认耳机本地监听（发给队友时自己也能听到）",
        BS_AUTOCHECKBOX | WS_TABSTOP, 0, 90, y, 470, 22, IDC_CHK_MONITOR);
    SendMessageW(hMon, BM_SETCHECK, st->cfg.localMonitor ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 26;

    MakeCtrl(st, L"STATIC", L"", SS_LEFT, 0, 90, y, 355, 36, IDC_MIC_GUIDE);
    MakeCtrl(st, L"BUTTON", L"下载 VB-CABLE", BS_PUSHBUTTON | WS_TABSTOP, 0, 452, y + 4, 108, 26, IDC_BTN_VBCABLE);
    PopulateDeviceDropdown(st, st->cfg.outputDeviceId, st->cfg.outputDeviceName);
    y += 46;

    // --- Section 3: Hotkey & Save ---
    MakeCtrl(st, L"STATIC", L"3. 呼出快捷键", SS_LEFT, 0, 16, y, 540, 20, 0, true);
    y += 24;

    MakeCtrl(st, L"STATIC", L"快捷键：", SS_LEFT, 0, 16, y + 3, 72, 20, 0);
    HWND hHk = MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 90, y, 220, 180, IDC_HOTKEY_COMBO);
    int selectedHk = 0;
    constexpr int hkCount = (int)(sizeof(kHotkeyOptions) / sizeof(kHotkeyOptions[0]));
    for (int i = 0; i < hkCount; ++i) {
        SendMessageW(hHk, CB_ADDSTRING, 0, (LPARAM)kHotkeyOptions[i].label);
        if (_wcsicmp(kHotkeyOptions[i].id, st->cfg.hotkeyId.c_str()) == 0) selectedHk = i;
    }
    SendMessageW(hHk, CB_SETCURSEL, selectedHk, 0);

    MakeCtrl(st, L"BUTTON", L"保存并应用", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 364, y - 2, 102, 28, IDC_BTN_SAVE);
    MakeCtrl(st, L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 0, 474, y - 2, 86, 28, IDC_BTN_CANCEL);
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<SettingsState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            return TRUE;
        }
        case WM_CREATE: {
            st->dpi = (int)GetDpiForWindow(hwnd);
            if (st->dpi <= 0) st->dpi = 96;
            st->font = CreateFontW(-st->S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
            st->boldFont = CreateFontW(-st->S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
            CreateDialogControls(st);
            return 0;
        }
        case WM_HSCROLL:
            if (st) UpdateSliderLabels(st);
            return 0;

        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);

            if (id == IDC_VOICE_LIST && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
                int sel = (int)SendDlgItemMessageW(hwnd, IDC_VOICE_LIST, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && (size_t)sel < st->searchResults.size()) {
                    const auto& item = st->searchResults[sel];
                    SetDlgItemTextW(hwnd, IDC_VOICE_NAME, item.title.c_str());
                    SetDlgItemTextW(hwnd, IDC_VOICE_ID, item.id.c_str());
                    SetDlgItemTextW(hwnd, IDC_SEARCH_STATUS, (L"已选中音色：" + item.title + L"（点击「试听」可体验，点击「保存并应用」生效）").c_str());
                }
                return 0;
            }

            if (code == BN_CLICKED) {
                switch (id) {
                    case IDC_BTN_CLEAR_VOICE:
                        SetDlgItemTextW(hwnd, IDC_VOICE_NAME, L"默认音色");
                        SetDlgItemTextW(hwnd, IDC_VOICE_ID, L"");
                        return 0;
                    case IDC_BTN_SEARCH:
                        StartVoiceSearch(st, GetControlText(GetDlgItem(hwnd, IDC_SEARCH_KW)), L"", L"", false);
                        return 0;
                    case IDC_BTN_FEMALE:
                        StartVoiceSearch(st, L"女", L"zh", L"", false);
                        return 0;
                    case IDC_BTN_MALE:
                        StartVoiceSearch(st, L"男", L"zh", L"", false);
                        return 0;
                    case IDC_BTN_POPULAR:
                        StartVoiceSearch(st, L"", L"zh", L"", false);
                        return 0;
                    case IDC_BTN_MY_VOICES:
                        StartVoiceSearch(st, L"", L"", L"", true);
                        return 0;
                    case IDC_BTN_PREVIEW:
                        StartPreview(st);
                        return 0;
                    case IDC_BTN_REFRESH_DEV: {
                        auto tmp = CollectFormConfig(st);
                        PopulateDeviceDropdown(st, tmp.outputDeviceId, tmp.outputDeviceName);
                        return 0;
                    }
                    case IDC_BTN_VBCABLE:
                        ShellExecuteW(hwnd, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
                        return 0;
                    case IDC_BTN_SAVE: {
                        std::wstring typedKey = TrimWide(GetControlText(GetDlgItem(hwnd, IDC_API_KEY)));
                        if (!typedKey.empty()) {
                            if (!SaveApiKey(typedKey)) {
                                MessageBoxW(hwnd, L"保存 API Key 失败，请检查当前用户目录权限。", L"Game Voice TTS", MB_OK | MB_ICONERROR);
                                return 0;
                            }
                        }
                        st->cfg = CollectFormConfig(st);
                        if (!st->cfg.referenceId.empty()) {
                            AddRecentVoice(st->cfg, st->cfg.referenceId, st->cfg.voiceName);
                        }
                        st->saved = true;
                        DestroyWindow(hwnd);
                        return 0;
                    }
                    case IDC_BTN_CANCEL:
                        DestroyWindow(hwnd);
                        return 0;
                }
            }
            break;
        }
        case WM_APP_SEARCH_DONE: {
            auto* payload = reinterpret_cast<SearchResultPayload*>(lParam);
            if (st && payload) {
                st->searchBusy.store(false);
                HWND hList = GetDlgItem(hwnd, IDC_VOICE_LIST);
                SendMessageW(hList, LB_RESETCONTENT, 0, 0);
                if (payload->ok) {
                    st->searchResults = std::move(payload->items);
                    for (const auto& it : st->searchResults) {
                        std::wstring row = it.title;
                        if (!it.tagsSummary.empty()) row += L"  [" + it.tagsSummary + L"]";
                        row += L"  (" + it.id.substr(0, std::min<size_t>(it.id.size(), 8)) + L")";
                        SendMessageW(hList, LB_ADDSTRING, 0, (LPARAM)row.c_str());
                    }
                    SetDlgItemTextW(hwnd, IDC_SEARCH_STATUS,
                        st->searchResults.empty()
                            ? L"未找到匹配的音色，请尝试其他关键词或去 fish.audio 复制音色链接。"
                            : (L"找到 " + std::to_wstring(st->searchResults.size()) + L" 个音色，点击即可选用。").c_str());
                } else {
                    SetDlgItemTextW(hwnd, IDC_SEARCH_STATUS, payload->error.c_str());
                }
            }
            delete payload;
            return 0;
        }
        case WM_APP_PREVIEW_DONE: {
            auto* payload = reinterpret_cast<PreviewResultPayload*>(lParam);
            if (st && payload) {
                st->previewBusy.store(false);
                EnableWindow(GetDlgItem(hwnd, IDC_BTN_PREVIEW), TRUE);
                SetDlgItemTextW(hwnd, IDC_BTN_PREVIEW, L"▶ 试听");
                if (!payload->ok) {
                    MessageBoxW(hwnd, payload->message.c_str(), L"试听失败", MB_OK | MB_ICONWARNING);
                }
            }
            delete payload;
            return 0;
        }
        case WM_CLOSE:
            if (st) st->cancelPreview.store(true);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                st->cancelPreview.store(true);
                if (st->font) { DeleteObject(st->font); st->font = nullptr; }
                if (st->boldFont) { DeleteObject(st->boldFont); st->boldFont = nullptr; }
                st->closed = true;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

bool ShowSettingsDialog(HWND parentHwnd, HINSTANCE hInst, const AppConfig& currentCfg, AppConfig& updatedCfgOut) {
    static bool registered = false;
    const wchar_t* clsName = L"GameVoiceTtsSettingsWnd";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = clsName;
        RegisterClassExW(&wc);
        registered = true;
    }

    auto state = std::make_unique<SettingsState>();
    state->hInst = hInst;
    state->cfg = currentCfg;

    UINT dpi = parentHwnd ? GetDpiForWindow(parentHwnd) : 96;
    if (dpi == 0) dpi = 96;
    state->dpi = (int)dpi;

    int cw = state->S(578);
    int ch = state->S(548);
    RECT rc{ 0, 0, cw, ch };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);
    int ww = rc.right - rc.left;
    int wh = rc.bottom - rc.top;

    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        clsName,
        L"Game Voice TTS — 声音与音频路由设置",
        style,
        sx, sy, ww, wh,
        parentHwnd,
        nullptr,
        hInst,
        state.get());
    if (!dlg) return false;

    ShowWindow(dlg, SW_SHOW);
    SetForegroundWindow(dlg);

    MSG msg;
    while (!state->closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_CLOSE, 0, 0);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    // Wait briefly if preview thread is winding down
    for (int i = 0; i < 30 && state->previewBusy.load(); ++i) Sleep(20);

    if (state->saved) {
        updatedCfgOut = state->cfg;
        return true;
    }
    return false;
}

}  // namespace gvt
