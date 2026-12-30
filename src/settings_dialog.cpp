#include "settings_dialog.h"
#include "audio.h"
#include "custom_tts.h"
#include "edge_tts.h"
#include "fish_api.h"
#include "json_mini.h"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <memory>
#include <thread>
#include <vector>

namespace gvt {

namespace {

enum CtrlId : int {
    IDC_PROVIDER_COMBO = 2000,

    // Fish Audio controls
    IDC_FISH_LBL_KEY = 2010,
    IDC_API_KEY,
    IDC_FISH_LBL_MODEL,
    IDC_MODEL_COMBO,
    IDC_FISH_LBL_LAT,
    IDC_LATENCY_COMBO,
    IDC_FISH_LBL_VOICE,
    IDC_VOICE_NAME,
    IDC_FISH_LBL_VID,
    IDC_VOICE_ID,
    IDC_BTN_CLEAR_VOICE,
    IDC_FISH_LBL_SEARCH,
    IDC_SEARCH_KW,
    IDC_BTN_SEARCH,
    IDC_BTN_FEMALE,
    IDC_BTN_MALE,
    IDC_BTN_POPULAR,
    IDC_BTN_MY_VOICES,
    IDC_VOICE_LIST,
    IDC_SEARCH_STATUS,
    IDC_FISH_LBL_VOL,
    IDC_VOL_SLIDER,
    IDC_VOL_LABEL,

    // Microsoft Edge TTS controls
    IDC_EDGE_INTRO = 2060,
    IDC_EDGE_LBL_VOICE,
    IDC_EDGE_VOICE_COMBO,
    IDC_EDGE_LBL_PITCH,
    IDC_EDGE_PITCH_SLIDER,
    IDC_EDGE_PITCH_LABEL,
    IDC_EDGE_LBL_VOL,
    IDC_EDGE_VOL_SLIDER,
    IDC_EDGE_VOL_LABEL,
    IDC_EDGE_NOTE,

    // Direct HTTP provider controls (siliconflow / openai / minimax / elevenlabs / local / custom)
    IDC_HTTP_LBL_KEY = 2100,
    IDC_HTTP_API_KEY,
    IDC_HTTP_LBL_METHOD,
    IDC_HTTP_METHOD_COMBO,
    IDC_BTN_RESET_HTTP,
    IDC_HTTP_LBL_URL,
    IDC_HTTP_URL,
    IDC_HTTP_LBL_MODEL,
    IDC_HTTP_MODEL,
    IDC_HTTP_LBL_VOICE,
    IDC_HTTP_VOICE,
    IDC_HTTP_LBL_HDR,
    IDC_HTTP_HEADERS,
    IDC_HTTP_LBL_BODY,
    IDC_HTTP_BODY,
    IDC_HTTP_LBL_RPATH,
    IDC_HTTP_RESP_PATH,
    IDC_HTTP_HINT,

    // Shared controls
    IDC_SPEED_SLIDER = 2200,
    IDC_SPEED_LABEL,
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
    HFONT monoFont = nullptr;
    int dpi = 96;

    AppConfig cfg;
    std::wstring activeProviderId;
    std::map<std::wstring, std::wstring> pendingApiKeys; // unsaved typed API keys per provider
    bool saved = false;
    bool closed = false;

    std::vector<HWND> fishControls;
    std::vector<HWND> edgeControls;
    std::vector<HWND> httpControls;

    std::vector<AudioDeviceInfo> devices;
    std::vector<VoiceSearchItem> searchResults;
    std::vector<std::wstring> currentHttpVoiceValues;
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

std::wstring GetSelectedEdgeVoiceShortName(SettingsState* st) {
    HWND hCombo = GetDlgItem(st->hwnd, IDC_EDGE_VOICE_COMBO);
    int idx = (int)SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
    constexpr int count = (int)(sizeof(kEdgeVoiceOptions) / sizeof(kEdgeVoiceOptions[0]));
    if (idx >= 0 && idx < count) {
        return kEdgeVoiceOptions[idx].shortName;
    }
    std::wstring raw = TrimWide(GetControlText(hCombo));
    // If user didn't pick from list but text matches a label, map back
    for (int i = 0; i < count; ++i) {
        if (raw == kEdgeVoiceOptions[i].label || raw == kEdgeVoiceOptions[i].shortName) {
            return kEdgeVoiceOptions[i].shortName;
        }
    }
    return raw.empty() ? L"zh-CN-XiaoxiaoNeural" : raw;
}

void UpdateSliderLabels(SettingsState* st) {
    wchar_t buf[64];

    int sp = (int)SendDlgItemMessageW(st->hwnd, IDC_SPEED_SLIDER, TBM_GETPOS, 0, 0);
    std::swprintf(buf, 64, L"%.1fx", sp / 10.0);
    SetDlgItemTextW(st->hwnd, IDC_SPEED_LABEL, buf);

    int vl = (int)SendDlgItemMessageW(st->hwnd, IDC_VOL_SLIDER, TBM_GETPOS, 0, 0);
    std::swprintf(buf, 64, L"%+d dB", vl);
    SetDlgItemTextW(st->hwnd, IDC_VOL_LABEL, buf);

    int ep = (int)SendDlgItemMessageW(st->hwnd, IDC_EDGE_PITCH_SLIDER, TBM_GETPOS, 0, 0);
    std::swprintf(buf, 64, L"%+d Hz", ep);
    SetDlgItemTextW(st->hwnd, IDC_EDGE_PITCH_LABEL, buf);

    int ev = (int)SendDlgItemMessageW(st->hwnd, IDC_EDGE_VOL_SLIDER, TBM_GETPOS, 0, 0);
    std::swprintf(buf, 64, L"%+d%%", ev);
    SetDlgItemTextW(st->hwnd, IDC_EDGE_VOL_LABEL, buf);
}

std::wstring GetSelectedHttpVoiceValue(SettingsState* st) {
    HWND hCombo = GetDlgItem(st->hwnd, IDC_HTTP_VOICE);
    int idx = (int)SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && (size_t)idx < st->currentHttpVoiceValues.size()) {
        return st->currentHttpVoiceValues[idx];
    }
    std::wstring raw = TrimWide(GetControlText(hCombo));
    // Map back if label matches a builtin voice
    auto builtins = GetBuiltinVoicesForProvider(st->activeProviderId);
    for (const auto& b : builtins) {
        if (raw == b.label || raw == b.value) return b.value;
    }
    return raw;
}

void StashCurrentHttpFields(SettingsState* st) {
    const auto& curOpt = FindProviderOption(st->activeProviderId);
    if (!curOpt.isHttpTemplate) return;

    HttpProfile p = GetActiveHttpProfile(st->cfg, st->activeProviderId);
    p.url = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_URL)));
    int mIdx = (int)SendDlgItemMessageW(st->hwnd, IDC_HTTP_METHOD_COMBO, CB_GETCURSEL, 0, 0);
    p.method = (mIdx == 1) ? L"GET" : L"POST";
    p.model = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_MODEL)));
    p.voice = GetSelectedHttpVoiceValue(st);
    p.headers = GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_HEADERS));
    p.bodyTemplate = GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_BODY));
    p.responsePath = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_RESP_PATH)));
    if (!p.voice.empty()) AddRecentHttpVoice(p, p.voice);
    st->cfg.httpProfiles[st->activeProviderId] = std::move(p);

    std::wstring typedKey = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_API_KEY)));
    if (!typedKey.empty()) {
        st->pendingApiKeys[st->activeProviderId] = typedKey;
    }
}

void LoadHttpFieldsForProvider(SettingsState* st, const std::wstring& providerId) {
    const auto& p = GetActiveHttpProfile(st->cfg, providerId);
    const auto& opt = FindProviderOption(providerId);

    SetDlgItemTextW(st->hwnd, IDC_HTTP_URL, p.url.c_str());
    SendDlgItemMessageW(st->hwnd, IDC_HTTP_METHOD_COMBO, CB_SETCURSEL, p.method == L"GET" ? 1 : 0, 0);
    SetDlgItemTextW(st->hwnd, IDC_HTTP_MODEL, p.model.c_str());

    // Populate editable Voice ComboBox with curated + recent voices for this provider
    HWND hVoice = GetDlgItem(st->hwnd, IDC_HTTP_VOICE);
    SendMessageW(hVoice, CB_RESETCONTENT, 0, 0);
    st->currentHttpVoiceValues.clear();
    int selVoice = -1;

    auto builtins = GetBuiltinVoicesForProvider(providerId);
    for (const auto& b : builtins) {
        int idx = (int)st->currentHttpVoiceValues.size();
        st->currentHttpVoiceValues.push_back(b.value);
        SendMessageW(hVoice, CB_ADDSTRING, 0, (LPARAM)b.label);
        if (_wcsicmp(b.value, p.voice.c_str()) == 0) selVoice = idx;
    }
    for (const auto& rv : p.recentVoices) {
        bool dup = false;
        for (const auto& x : st->currentHttpVoiceValues) {
            if (_wcsicmp(x.c_str(), rv.c_str()) == 0) { dup = true; break; }
        }
        if (dup) continue;
        int idx = (int)st->currentHttpVoiceValues.size();
        st->currentHttpVoiceValues.push_back(rv);
        SendMessageW(hVoice, CB_ADDSTRING, 0, (LPARAM)rv.c_str());
        if (_wcsicmp(rv.c_str(), p.voice.c_str()) == 0) selVoice = idx;
    }
    if (selVoice >= 0) {
        SendMessageW(hVoice, CB_SETCURSEL, selVoice, 0);
    } else {
        SetWindowTextW(hVoice, p.voice.c_str());
    }

    SetDlgItemTextW(st->hwnd, IDC_HTTP_HEADERS, p.headers.c_str());
    SetDlgItemTextW(st->hwnd, IDC_HTTP_BODY, p.bodyTemplate.c_str());
    SetDlgItemTextW(st->hwnd, IDC_HTTP_RESP_PATH, p.responsePath.c_str());

    HWND hKey = GetDlgItem(st->hwnd, IDC_HTTP_API_KEY);
    auto it = st->pendingApiKeys.find(providerId);
    if (it != st->pendingApiKeys.end()) {
        SetWindowTextW(hKey, it->second.c_str());
    } else {
        SetWindowTextW(hKey, L"");
    }

    bool hasSavedKey = !ReadProviderApiKey(providerId).empty();
    std::wstring cue;
    if (providerId == L"local") {
        cue = L"本地网关通常免 Key（如已设密钥可在此填写）";
    } else if (hasSavedKey) {
        cue = std::wstring(opt.shortName) + L" Key 已加密保存（留空保持不变，输入可覆盖）";
    } else {
        cue = L"请粘贴 " + std::wstring(opt.shortName) + L" 的 API Key";
    }
    SendMessageW(hKey, EM_SETCUEBANNER, TRUE, (LPARAM)cue.c_str());
}

void SwitchProviderPanel(SettingsState* st, const std::wstring& newProviderId, bool stashPrevious) {
    if (stashPrevious) {
        StashCurrentHttpFields(st);
    }

    st->activeProviderId = FindProviderOption(newProviderId).id;
    const auto& opt = FindProviderOption(st->activeProviderId);

    bool showFish = (st->activeProviderId == L"fish");
    bool showEdge = (st->activeProviderId == L"edge");
    bool showHttp = opt.isHttpTemplate;

    for (HWND h : st->fishControls) ShowWindow(h, showFish ? SW_SHOW : SW_HIDE);
    for (HWND h : st->edgeControls) ShowWindow(h, showEdge ? SW_SHOW : SW_HIDE);
    for (HWND h : st->httpControls) ShowWindow(h, showHttp ? SW_SHOW : SW_HIDE);

    if (showHttp) {
        LoadHttpFieldsForProvider(st, st->activeProviderId);
    }
}

void PopulateDeviceDropdown(SettingsState* st, const std::wstring& selectId, const std::wstring& selectName) {
    HWND hCombo = GetDlgItem(st->hwnd, IDC_DEVICE_COMBO);
    SendMessageW(hCombo, CB_RESETCONTENT, 0, 0);
    st->devices = EnumerateOutputDevices();

    SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"自动（优先虚拟声卡 Voicemeeter Input / CABLE Input）");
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
            msg += L"\r\n请在语音软件中将麦克风设为对应的虚拟录音端（如 Voicemeeter Out B1 / CABLE Output）。";
        }
        MoveWindow(hGuide, st->S(122), st->S(470), st->S(522), st->S(46), TRUE);
        SetWindowTextW(hGuide, msg.c_str());
        ShowWindow(hVbBtn, SW_HIDE);
    } else {
        MoveWindow(hGuide, st->S(122), st->S(470), st->S(398), st->S(46), TRUE);
        SetWindowTextW(
            hGuide,
            L"提示：未检测到虚拟声卡！Windows 不允许软件直接向物理麦克风写入声音，\r\n"
            L"需安装免费虚拟声卡（如 VB-CABLE）：本软件输出选 CABLE Input，语音软件麦克风选 CABLE Output。");
        ShowWindow(hVbBtn, SW_SHOW);
    }
}

AppConfig CollectFormConfig(SettingsState* st) {
    StashCurrentHttpFields(st);
    AppConfig c = st->cfg;
    c.provider = st->activeProviderId;

    // Fish Audio fields
    c.model = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_MODEL_COMBO)));
    if (c.model.empty()) c.model = L"s2.1-pro-free";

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

    // Microsoft Edge TTS fields
    c.edgeVoice = GetSelectedEdgeVoiceShortName(st);
    c.edgePitchHz = std::clamp((int)SendDlgItemMessageW(st->hwnd, IDC_EDGE_PITCH_SLIDER, TBM_GETPOS, 0, 0), -20, 20);
    c.edgeVolumePct = std::clamp((int)SendDlgItemMessageW(st->hwnd, IDC_EDGE_VOL_SLIDER, TBM_GETPOS, 0, 0), -50, 50);

    // Audio & Hotkey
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

std::wstring GetEffectiveProviderKey(SettingsState* st, const std::wstring& providerId) {
    if (providerId == L"fish") {
        std::wstring typed = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_API_KEY)));
        if (!typed.empty()) return typed;
        return ReadApiKey();
    }
    if (providerId == st->activeProviderId && FindProviderOption(providerId).isHttpTemplate) {
        std::wstring typed = TrimWide(GetControlText(GetDlgItem(st->hwnd, IDC_HTTP_API_KEY)));
        if (!typed.empty()) return typed;
    }
    auto it = st->pendingApiKeys.find(providerId);
    if (it != st->pendingApiKeys.end() && !it->second.empty()) return it->second;
    return ReadProviderApiKey(providerId);
}

void StartVoiceSearch(SettingsState* st, const std::wstring& keyword, const std::wstring& lang, const std::wstring& tag, bool selfOnly) {
    if (st->searchBusy.exchange(true)) return;
    std::wstring key = GetEffectiveProviderKey(st, L"fish");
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
    AppConfig tmpCfg = CollectFormConfig(st);
    std::wstring key = GetEffectiveProviderKey(st, tmpCfg.provider);

    EnableWindow(GetDlgItem(st->hwnd, IDC_BTN_PREVIEW), FALSE);
    SetDlgItemTextW(st->hwnd, IDC_BTN_PREVIEW, L"试听中…");
    st->cancelPreview.store(false);
    HWND hwnd = st->hwnd;
    auto* cancelPtr = &st->cancelPreview;

    std::thread([hwnd, key, tmpCfg, cancelPtr]() {
        auto* payload = new PreviewResultPayload();
        std::vector<uint8_t> audio;
        std::wstring err;
        bool ok = false;

        if (tmpCfg.provider == L"fish") {
            ok = SynthesizeFishAudioWav(key, tmpCfg, L"你好，这是 Fish Audio 游戏语音测试，听到请回复。", audio, err);
        } else if (tmpCfg.provider == L"edge") {
            ok = SynthesizeEdgeTtsMp3(tmpCfg.edgeVoice, tmpCfg.speed, tmpCfg.edgePitchHz, tmpCfg.edgeVolumePct,
                L"你好，这是微软免费语音测试，听到请回复。", audio, err);
        } else {
            const auto& prof = GetActiveHttpProfile(tmpCfg, tmpCfg.provider);
            ok = SynthesizeCustomHttpAudio(key, prof, tmpCfg.speed, L"你好，这是游戏语音接口测试，听到请回复。", audio, err);
        }

        if (!ok) {
            payload->ok = false;
            payload->message = err;
        } else {
            std::wstring resolvedId = ResolveTargetDeviceId(tmpCfg.outputDeviceId, tmpCfg.outputDeviceName);
            if (!PlayAudioBytes(audio, resolvedId, true, *cancelPtr, err)) {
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

HWND MakeCtrl(SettingsState* st, const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int x, int y, int w, int h, int id, HFONT customFont = nullptr) {
    HWND ctrl = CreateWindowExW(exStyle, cls, text, style | WS_CHILD | WS_VISIBLE,
        st->S(x), st->S(y), st->S(w), st->S(h), st->hwnd, (HMENU)(INT_PTR)id, st->hInst, nullptr);
    SendMessageW(ctrl, WM_SETFONT, (WPARAM)(customFont ? customFont : st->font), TRUE);
    return ctrl;
}

void CreateDialogControls(SettingsState* st) {
    // Generous column layout (client width = 660):
    // Left labels: x=16, w=104 (never clips "1. TTS 引擎：" even at 150%+ DPI!)
    // Right controls: x=122, w=522 (right edge = 644)

    MakeCtrl(st, L"STATIC", L"1. TTS 引擎：", SS_LEFT, 0, 16, 15, 104, 22, 0, st->boldFont);
    HWND hProv = MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 122, 12, 522, 240, IDC_PROVIDER_COMBO);
    int selectedProv = 0;
    constexpr int provCount = (int)(sizeof(kProviderOptions) / sizeof(kProviderOptions[0]));
    for (int i = 0; i < provCount; ++i) {
        SendMessageW(hProv, CB_ADDSTRING, 0, (LPARAM)kProviderOptions[i].displayName);
        if (_wcsicmp(kProviderOptions[i].id, st->cfg.provider.c_str()) == 0) selectedProv = i;
    }
    SendMessageW(hProv, CB_SETCURSEL, selectedProv, 0);

    // =========================================================================
    // Panel 1: Fish Audio (y = 46 .. 340)
    // =========================================================================
    auto addFish = [&](HWND h) { st->fishControls.push_back(h); return h; };
    int fy = 46;

    addFish(MakeCtrl(st, L"STATIC", L"API Key：", SS_LEFT, 0, 16, fy + 3, 104, 20, IDC_FISH_LBL_KEY));
    HWND hKey = addFish(MakeCtrl(st, L"EDIT", L"", ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, fy, 522, 24, IDC_API_KEY));
    bool hasFishKey = !ReadApiKey().empty();
    SendMessageW(hKey, EM_SETCUEBANNER, TRUE,
        (LPARAM)(hasFishKey ? L"Fish Audio Key 已加密保存（留空保持不变，输入新 Key 可覆盖）" : L"请粘贴你的 Fish Audio API Key"));
    fy += 32;

    addFish(MakeCtrl(st, L"STATIC", L"TTS 模型：", SS_LEFT, 0, 16, fy + 3, 104, 20, IDC_FISH_LBL_MODEL));
    HWND hModel = addFish(MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 122, fy, 196, 160, IDC_MODEL_COMBO));
    const wchar_t* models[] = { L"s2.1-pro-free", L"s3-pro-free", L"s3-pro", L"s2.1-pro", L"s2-pro" };
    for (const auto* m : models) SendMessageW(hModel, CB_ADDSTRING, 0, (LPARAM)m);
    SetWindowTextW(hModel, st->cfg.model.c_str());

    addFish(MakeCtrl(st, L"STATIC", L"延迟模式：", SS_LEFT, 0, 332, fy + 3, 78, 20, IDC_FISH_LBL_LAT));
    HWND hLat = addFish(MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 412, fy, 232, 120, IDC_LATENCY_COMBO));
    SendMessageW(hLat, CB_ADDSTRING, 0, (LPARAM)L"balanced（低延迟·推荐）");
    SendMessageW(hLat, CB_ADDSTRING, 0, (LPARAM)L"normal（更稳音质）");
    SendMessageW(hLat, CB_SETCURSEL, st->cfg.latency == L"normal" ? 1 : 0, 0);
    fy += 32;

    addFish(MakeCtrl(st, L"STATIC", L"当前音色：", SS_LEFT, 0, 16, fy + 3, 104, 20, IDC_FISH_LBL_VOICE));
    HWND hVName = addFish(MakeCtrl(st, L"EDIT", st->cfg.voiceName.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, fy, 148, 24, IDC_VOICE_NAME));
    SendMessageW(hVName, EM_SETCUEBANNER, TRUE, (LPARAM)L"自定义备注名");

    addFish(MakeCtrl(st, L"STATIC", L"ID：", SS_LEFT, 0, 278, fy + 3, 28, 20, IDC_FISH_LBL_VID));
    HWND hVId = addFish(MakeCtrl(st, L"EDIT", st->cfg.referenceId.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 308, fy, 250, 24, IDC_VOICE_ID));
    SendMessageW(hVId, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空=默认；可粘贴 fish.audio 链接或 ID");
    addFish(MakeCtrl(st, L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP, 0, 564, fy, 80, 24, IDC_BTN_CLEAR_VOICE));
    fy += 32;

    addFish(MakeCtrl(st, L"STATIC", L"找男女声：", SS_LEFT, 0, 16, fy + 3, 104, 20, IDC_FISH_LBL_SEARCH));
    HWND hKw = addFish(MakeCtrl(st, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, fy, 174, 24, IDC_SEARCH_KW));
    SendMessageW(hKw, EM_SETCUEBANNER, TRUE, (LPARAM)L"关键词(如御姐/大叔)");
    addFish(MakeCtrl(st, L"BUTTON", L"搜索", BS_PUSHBUTTON | WS_TABSTOP, 0, 302, fy, 56, 24, IDC_BTN_SEARCH));
    addFish(MakeCtrl(st, L"BUTTON", L"中文女声", BS_PUSHBUTTON | WS_TABSTOP, 0, 364, fy, 72, 24, IDC_BTN_FEMALE));
    addFish(MakeCtrl(st, L"BUTTON", L"中文男声", BS_PUSHBUTTON | WS_TABSTOP, 0, 442, fy, 72, 24, IDC_BTN_MALE));
    addFish(MakeCtrl(st, L"BUTTON", L"热门", BS_PUSHBUTTON | WS_TABSTOP, 0, 520, fy, 58, 24, IDC_BTN_POPULAR));
    addFish(MakeCtrl(st, L"BUTTON", L"我的", BS_PUSHBUTTON | WS_TABSTOP, 0, 584, fy, 60, 24, IDC_BTN_MY_VOICES));
    fy += 30;

    addFish(MakeCtrl(st, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, fy, 522, 112, IDC_VOICE_LIST));
    fy += 116;

    addFish(MakeCtrl(st, L"STATIC", L"点击上方按钮在线浏览 Fish Audio 音色库，点击列表项即可选用。",
        SS_LEFT, 0, 122, fy, 522, 20, IDC_SEARCH_STATUS));
    fy += 22;

    addFish(MakeCtrl(st, L"STATIC", L"音量增益：", SS_LEFT, 0, 16, fy + 4, 104, 20, IDC_FISH_LBL_VOL));
    HWND hVol = addFish(MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 120, fy, 220, 26, IDC_VOL_SLIDER));
    SendMessageW(hVol, TBM_SETRANGE, TRUE, MAKELONG(-15, 15));
    SendMessageW(hVol, TBM_SETPOS, TRUE, (LPARAM)(int)(st->cfg.volume >= 0 ? st->cfg.volume + 0.5 : st->cfg.volume - 0.5));
    addFish(MakeCtrl(st, L"STATIC", L"+0 dB", SS_LEFT, 0, 346, fy + 4, 70, 20, IDC_VOL_LABEL));

    // =========================================================================
    // Panel 2: Microsoft Edge TTS (y = 46 .. 340) — Free, No API Key!
    // =========================================================================
    auto addEdge = [&](HWND h) { st->edgeControls.push_back(h); return h; };
    int ey = 50;

    addEdge(MakeCtrl(st, L"STATIC", L"微软 Edge 在线神经语音：长期免费、无需填写 API Key，内置自然中文男女声与方言。",
        SS_LEFT, 0, 122, ey, 522, 24, IDC_EDGE_INTRO));
    ey += 34;

    addEdge(MakeCtrl(st, L"STATIC", L"选择音色：", SS_LEFT, 0, 16, ey + 3, 104, 20, IDC_EDGE_LBL_VOICE));
    HWND hEdgeVoice = addEdge(MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 122, ey, 522, 240, IDC_EDGE_VOICE_COMBO));
    int selEdge = -1;
    constexpr int edgeCount = (int)(sizeof(kEdgeVoiceOptions) / sizeof(kEdgeVoiceOptions[0]));
    for (int i = 0; i < edgeCount; ++i) {
        SendMessageW(hEdgeVoice, CB_ADDSTRING, 0, (LPARAM)kEdgeVoiceOptions[i].label);
        if (_wcsicmp(kEdgeVoiceOptions[i].shortName, st->cfg.edgeVoice.c_str()) == 0) selEdge = i;
    }
    if (selEdge >= 0) {
        SendMessageW(hEdgeVoice, CB_SETCURSEL, selEdge, 0);
    } else {
        SetWindowTextW(hEdgeVoice, st->cfg.edgeVoice.c_str());
    }
    ey += 40;

    addEdge(MakeCtrl(st, L"STATIC", L"音调微调：", SS_LEFT, 0, 16, ey + 4, 104, 20, IDC_EDGE_LBL_PITCH));
    HWND hEPitch = addEdge(MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 120, ey, 220, 26, IDC_EDGE_PITCH_SLIDER));
    SendMessageW(hEPitch, TBM_SETRANGE, TRUE, MAKELONG(-20, 20));
    SendMessageW(hEPitch, TBM_SETPOS, TRUE, (LPARAM)st->cfg.edgePitchHz);
    addEdge(MakeCtrl(st, L"STATIC", L"+0 Hz", SS_LEFT, 0, 346, ey + 4, 80, 20, IDC_EDGE_PITCH_LABEL));
    ey += 40;

    addEdge(MakeCtrl(st, L"STATIC", L"音量微调：", SS_LEFT, 0, 16, ey + 4, 104, 20, IDC_EDGE_LBL_VOL));
    HWND hEVol = addEdge(MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 120, ey, 220, 26, IDC_EDGE_VOL_SLIDER));
    SendMessageW(hEVol, TBM_SETRANGE, TRUE, MAKELONG(-50, 50));
    SendMessageW(hEVol, TBM_SETPOS, TRUE, (LPARAM)st->cfg.edgeVolumePct);
    addEdge(MakeCtrl(st, L"STATIC", L"+0%", SS_LEFT, 0, 346, ey + 4, 80, 20, IDC_EDGE_VOL_LABEL));
    ey += 44;

    addEdge(MakeCtrl(st, L"STATIC",
        L"使用说明：\r\n"
        L"• 可直接从下拉列表选择常用中文男女声，也可手动输入任意微软 Neural 音色名（如 zh-CN-XiaomoNeural）。\r\n"
        L"• 语速请直接调节下方「语速调节」滑块，点击「▶ 试听当前引擎」即可立即试听效果。\r\n"
        L"• 自动跟随系统代理，无需额外配置；若偶发连接受限，可一键切换至 Fish Audio / 硅基流动等其他引擎。",
        SS_LEFT, 0, 122, ey, 522, 86, IDC_EDGE_NOTE));

    // =========================================================================
    // Panel 3: Direct HTTP Providers (y = 46 .. 340)
    // =========================================================================
    auto addHttp = [&](HWND h) { st->httpControls.push_back(h); return h; };
    int hy = 46;

    addHttp(MakeCtrl(st, L"STATIC", L"API Key：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_KEY));
    addHttp(MakeCtrl(st, L"EDIT", L"", ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, hy, 310, 24, IDC_HTTP_API_KEY));
    addHttp(MakeCtrl(st, L"STATIC", L"方式：", SS_LEFT, 0, 440, hy + 3, 44, 20, IDC_HTTP_LBL_METHOD));
    HWND hMethod = addHttp(MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 486, hy, 68, 90, IDC_HTTP_METHOD_COMBO));
    SendMessageW(hMethod, CB_ADDSTRING, 0, (LPARAM)L"POST");
    SendMessageW(hMethod, CB_ADDSTRING, 0, (LPARAM)L"GET");
    addHttp(MakeCtrl(st, L"BUTTON", L"重置默认", BS_PUSHBUTTON | WS_TABSTOP, 0, 560, hy, 84, 24, IDC_BTN_RESET_HTTP));
    hy += 32;

    addHttp(MakeCtrl(st, L"STATIC", L"接口 URL：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_URL));
    HWND hUrl = addHttp(MakeCtrl(st, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, hy, 522, 24, IDC_HTTP_URL));
    SendMessageW(hUrl, EM_SETCUEBANNER, TRUE, (LPARAM)L"例如 https://api.siliconflow.cn/v1/audio/speech");
    hy += 32;

    addHttp(MakeCtrl(st, L"STATIC", L"模型名：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_MODEL));
    HWND hCModel = addHttp(MakeCtrl(st, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, hy, 216, 24, IDC_HTTP_MODEL));
    SendMessageW(hCModel, EM_SETCUEBANNER, TRUE, (LPARAM)L"模板变量 {{model}}");

    addHttp(MakeCtrl(st, L"STATIC", L"音色名：", SS_LEFT, 0, 348, hy + 3, 64, 20, IDC_HTTP_LBL_VOICE));
    addHttp(MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 414, hy, 230, 220, IDC_HTTP_VOICE));
    hy += 32;

    addHttp(MakeCtrl(st, L"STATIC", L"请求头：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_HDR));
    addHttp(MakeCtrl(st, L"EDIT", L"",
        ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
        WS_EX_CLIENTEDGE, 122, hy, 522, 52, IDC_HTTP_HEADERS, st->monoFont));
    hy += 58;

    addHttp(MakeCtrl(st, L"STATIC", L"请求体：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_BODY));
    addHttp(MakeCtrl(st, L"EDIT", L"",
        ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
        WS_EX_CLIENTEDGE, 122, hy, 522, 76, IDC_HTTP_BODY, st->monoFont));
    hy += 82;

    addHttp(MakeCtrl(st, L"STATIC", L"音频字段：", SS_LEFT, 0, 16, hy + 3, 104, 20, IDC_HTTP_LBL_RPATH));
    HWND hRPath = addHttp(MakeCtrl(st, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 122, hy, 522, 24, IDC_HTTP_RESP_PATH));
    SendMessageW(hRPath, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空=自动检测二进制 WAV/MP3 及 JSON 中的 Base64/Hex/URL；也可填如 data.audio");
    hy += 30;

    addHttp(MakeCtrl(st, L"STATIC", L"变量：{{text}} {{voice}} {{model}} {{speed}} {{api_key}}  ·  自动解码 WAV / MP3 / AAC / FLAC",
        SS_LEFT, 0, 122, hy, 522, 20, IDC_HTTP_HINT));

    // =========================================================================
    // Shared Bottom Section (y = 350 .. 586)
    // =========================================================================
    int y = 350;
    MakeCtrl(st, L"STATIC", L"语速调节：", SS_LEFT, 0, 16, y + 4, 104, 20, 0);
    HWND hSp = MakeCtrl(st, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 0, 120, y, 220, 26, IDC_SPEED_SLIDER);
    SendMessageW(hSp, TBM_SETRANGE, TRUE, MAKELONG(5, 20));
    SendMessageW(hSp, TBM_SETPOS, TRUE, (LPARAM)(int)(st->cfg.speed * 10.0 + 0.5));
    MakeCtrl(st, L"STATIC", L"1.0x", SS_LEFT, 0, 346, y + 4, 60, 20, IDC_SPEED_LABEL);
    UpdateSliderLabels(st);

    MakeCtrl(st, L"BUTTON", L"▶ 试听当前引擎", BS_PUSHBUTTON | WS_TABSTOP, 0, 514, y, 130, 28, IDC_BTN_PREVIEW);
    y += 40;

    // --- Section 2: Audio Routing & Virtual Mic ---
    MakeCtrl(st, L"STATIC", L"2. 音频路由（如何让语音频道里的朋友听到）", SS_LEFT, 0, 16, y, 628, 22, 0, st->boldFont);
    y += 24;

    MakeCtrl(st, L"STATIC", L"输出设备：", SS_LEFT, 0, 16, y + 3, 104, 20, 0);
    MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 122, y, 450, 200, IDC_DEVICE_COMBO);
    MakeCtrl(st, L"BUTTON", L"刷新", BS_PUSHBUTTON | WS_TABSTOP, 0, 578, y, 66, 24, IDC_BTN_REFRESH_DEV);
    y += 30;

    HWND hMon = MakeCtrl(st, L"BUTTON", L"同时在系统默认耳机本地监听（发给队友时自己也能听到）",
        BS_AUTOCHECKBOX | WS_TABSTOP, 0, 122, y, 522, 22, IDC_CHK_MONITOR);
    SendMessageW(hMon, BM_SETCHECK, st->cfg.localMonitor ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 26;

    MakeCtrl(st, L"STATIC", L"", SS_LEFT, 0, 122, y, 522, 46, IDC_MIC_GUIDE);
    MakeCtrl(st, L"BUTTON", L"下载 VB-CABLE", BS_PUSHBUTTON | WS_TABSTOP, 0, 528, y + 6, 116, 28, IDC_BTN_VBCABLE);
    PopulateDeviceDropdown(st, st->cfg.outputDeviceId, st->cfg.outputDeviceName);
    y += 54;

    // --- Section 3: Hotkey & Save ---
    MakeCtrl(st, L"STATIC", L"3. 呼出快捷键", SS_LEFT, 0, 16, y, 628, 22, 0, st->boldFont);
    y += 24;

    MakeCtrl(st, L"STATIC", L"快捷键：", SS_LEFT, 0, 16, y + 3, 104, 20, 0);
    HWND hHk = MakeCtrl(st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 122, y, 236, 180, IDC_HOTKEY_COMBO);
    int selectedHk = 0;
    constexpr int hkCount = (int)(sizeof(kHotkeyOptions) / sizeof(kHotkeyOptions[0]));
    for (int i = 0; i < hkCount; ++i) {
        SendMessageW(hHk, CB_ADDSTRING, 0, (LPARAM)kHotkeyOptions[i].label);
        if (_wcsicmp(kHotkeyOptions[i].id, st->cfg.hotkeyId.c_str()) == 0) selectedHk = i;
    }
    SendMessageW(hHk, CB_SETCURSEL, selectedHk, 0);

    MakeCtrl(st, L"BUTTON", L"保存并应用", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 442, y - 2, 106, 30, IDC_BTN_SAVE);
    MakeCtrl(st, L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 0, 556, y - 2, 88, 30, IDC_BTN_CANCEL);

    SwitchProviderPanel(st, st->cfg.provider, false);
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
            st->monoFont = CreateFontW(-st->S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                FIXED_PITCH | FF_MODERN, L"Consolas");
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

            if (id == IDC_PROVIDER_COMBO && code == CBN_SELCHANGE) {
                int idx = (int)SendDlgItemMessageW(hwnd, IDC_PROVIDER_COMBO, CB_GETCURSEL, 0, 0);
                constexpr int provCount = (int)(sizeof(kProviderOptions) / sizeof(kProviderOptions[0]));
                if (idx >= 0 && idx < provCount) {
                    SwitchProviderPanel(st, kProviderOptions[idx].id, true);
                }
                return 0;
            }

            if (id == IDC_VOICE_LIST && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
                int sel = (int)SendDlgItemMessageW(hwnd, IDC_VOICE_LIST, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && (size_t)sel < st->searchResults.size()) {
                    const auto& item = st->searchResults[sel];
                    SetDlgItemTextW(hwnd, IDC_VOICE_NAME, item.title.c_str());
                    SetDlgItemTextW(hwnd, IDC_VOICE_ID, item.id.c_str());
                    SetDlgItemTextW(hwnd, IDC_SEARCH_STATUS, (L"已选中音色：" + item.title + L"（点「试听」可体验，点「保存并应用」生效）").c_str());
                }
                return 0;
            }

            if (code == BN_CLICKED) {
                switch (id) {
                    case IDC_BTN_RESET_HTTP: {
                        if (FindProviderOption(st->activeProviderId).isHttpTemplate) {
                            st->cfg.httpProfiles[st->activeProviderId] = GetDefaultHttpProfile(st->activeProviderId);
                            LoadHttpFieldsForProvider(st, st->activeProviderId);
                        }
                        return 0;
                    }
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
                        st->cfg = CollectFormConfig(st);

                        std::wstring typedFishKey = TrimWide(GetControlText(GetDlgItem(hwnd, IDC_API_KEY)));
                        if (!typedFishKey.empty()) {
                            if (!SaveApiKey(typedFishKey)) {
                                MessageBoxW(hwnd, L"保存 Fish Audio API Key 失败，请检查当前用户目录权限。", L"Game Voice TTS", MB_OK | MB_ICONERROR);
                                return 0;
                            }
                        }
                        for (const auto& kv : st->pendingApiKeys) {
                            if (!kv.second.empty()) {
                                if (!SaveProviderApiKey(kv.first, kv.second)) {
                                    MessageBoxW(hwnd, (L"保存 " + kv.first + L" API Key 失败。").c_str(), L"Game Voice TTS", MB_OK | MB_ICONERROR);
                                    return 0;
                                }
                            }
                        }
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
                SetDlgItemTextW(hwnd, IDC_BTN_PREVIEW, L"▶ 试听当前引擎");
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
                if (st->monoFont) { DeleteObject(st->monoFont); st->monoFont = nullptr; }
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
    state->activeProviderId = FindProviderOption(currentCfg.provider).id;

    UINT dpi = parentHwnd ? GetDpiForWindow(parentHwnd) : 96;
    if (dpi == 0) dpi = 96;
    state->dpi = (int)dpi;

    int cw = state->S(660);
    int ch = state->S(592);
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
        L"Game Voice TTS — 多引擎声音与音频路由设置",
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

    for (int i = 0; i < 30 && state->previewBusy.load(); ++i) Sleep(20);

    if (state->saved) {
        updatedCfgOut = state->cfg;
        return true;
    }
    return false;
}

}  // namespace gvt
