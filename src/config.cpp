#include "config.h"
#include "json_mini.h"

#include <shlobj.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

namespace gvt {

std::wstring GetConfigDir() {
    PWSTR path = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)) && path) {
        dir = path;
        CoTaskMemFree(path);
    } else {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        dir = buf;
    }
    dir += L"\\GameVoiceTts";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

const ProviderOption& FindProviderOption(const std::wstring& id) {
    for (const auto& p : kProviderOptions) {
        if (_wcsicmp(p.id, id.c_str()) == 0) return p;
    }
    return kProviderOptions[0];
}

HttpProfile GetDefaultHttpProfile(const std::wstring& providerId) {
    HttpProfile p;
    if (_wcsicmp(providerId.c_str(), L"siliconflow") == 0) {
        p.url = L"https://api.siliconflow.cn/v1/audio/speech";
        p.method = L"POST";
        p.model = L"FunAudioLLM/CosyVoice2-0.5B";
        p.voice = L"FunAudioLLM/CosyVoice2-0.5B:alex";
        p.headers = L"Authorization: Bearer {{api_key}}\r\nContent-Type: application/json";
        p.bodyTemplate = L"{\"model\":\"{{model}}\",\"input\":\"{{text}}\",\"voice\":\"{{voice}}\",\"response_format\":\"wav\",\"speed\":{{speed}}}";
    } else if (_wcsicmp(providerId.c_str(), L"openai") == 0) {
        p.url = L"https://api.openai.com/v1/audio/speech";
        p.method = L"POST";
        p.model = L"tts-1";
        p.voice = L"alloy";
        p.headers = L"Authorization: Bearer {{api_key}}\r\nContent-Type: application/json";
        p.bodyTemplate = L"{\"model\":\"{{model}}\",\"input\":\"{{text}}\",\"voice\":\"{{voice}}\",\"response_format\":\"mp3\",\"speed\":{{speed}}}";
    } else if (_wcsicmp(providerId.c_str(), L"minimax") == 0) {
        p.url = L"https://api.minimaxi.com/v1/t2a_v2";
        p.method = L"POST";
        p.model = L"speech-02-turbo";
        p.voice = L"male-qn-qingse";
        p.headers = L"Authorization: Bearer {{api_key}}\r\nContent-Type: application/json";
        p.bodyTemplate = L"{\"model\":\"{{model}}\",\"text\":\"{{text}}\",\"stream\":false,\"voice_setting\":{\"voice_id\":\"{{voice}}\",\"speed\":{{speed}}},\"audio_setting\":{\"format\":\"mp3\"}}";
    } else if (_wcsicmp(providerId.c_str(), L"elevenlabs") == 0) {
        p.url = L"https://api.elevenlabs.io/v1/text-to-speech/{{voice}}";
        p.method = L"POST";
        p.model = L"eleven_multilingual_v2";
        p.voice = L"21m00Tcm4TlvDq8ikWAM";
        p.headers = L"xi-api-key: {{api_key}}\r\nContent-Type: application/json";
        p.bodyTemplate = L"{\"text\":\"{{text}}\",\"model_id\":\"{{model}}\"}";
    } else if (_wcsicmp(providerId.c_str(), L"local") == 0) {
        p.url = L"http://127.0.0.1:8880/v1/audio/speech";
        p.method = L"POST";
        p.model = L"kokoro";
        p.voice = L"zf_xiaobei";
        p.headers = L"Content-Type: application/json";
        p.bodyTemplate = L"{\"model\":\"{{model}}\",\"input\":\"{{text}}\",\"voice\":\"{{voice}}\",\"response_format\":\"wav\",\"speed\":{{speed}}}";
    } else {
        p.url = L"https://api.openai.com/v1/audio/speech";
        p.method = L"POST";
        p.model = L"tts-1";
        p.voice = L"alloy";
        p.headers = L"Authorization: Bearer {{api_key}}\r\nContent-Type: application/json";
        p.bodyTemplate = L"{\"model\":\"{{model}}\",\"input\":\"{{text}}\",\"voice\":\"{{voice}}\",\"response_format\":\"mp3\",\"speed\":{{speed}}}";
    }
    return p;
}

const HttpProfile& GetActiveHttpProfile(const AppConfig& cfg, const std::wstring& providerId) {
    auto it = cfg.httpProfiles.find(providerId);
    if (it != cfg.httpProfiles.end()) return it->second;
    static thread_local HttpProfile fallback;
    fallback = GetDefaultHttpProfile(providerId);
    return fallback;
}

std::vector<PresetVoiceItem> GetBuiltinVoicesForProvider(const std::wstring& providerId) {
    if (_wcsicmp(providerId.c_str(), L"siliconflow") == 0) {
        return {
            { L"FunAudioLLM/CosyVoice2-0.5B:alex",     L"Alex（男声 · 沉稳）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:benjamin", L"Benjamin（男声 · 低沉）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:charles",  L"Charles（男声 · 磁性）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:david",    L"David（男声 · 欢快）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:anna",     L"Anna（女声 · 沉稳）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:bella",    L"Bella（女声 · 活力）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:claire",   L"Claire（女声 · 温柔）" },
            { L"FunAudioLLM/CosyVoice2-0.5B:diana",    L"Diana（女声 · 欢快）" },
        };
    }
    if (_wcsicmp(providerId.c_str(), L"openai") == 0) {
        return {
            { L"alloy",   L"alloy（中性均衡）" },
            { L"nova",    L"nova（女声 · 自然）" },
            { L"shimmer", L"shimmer（女声 · 温柔）" },
            { L"coral",   L"coral（女声 · 清晰）" },
            { L"echo",    L"echo（男声 · 沉稳）" },
            { L"onyx",    L"onyx（男声 · 低沉）" },
            { L"ash",     L"ash（男声 · 清晰）" },
            { L"fable",   L"fable（叙述风格）" },
            { L"sage",    L"sage（温和中性）" },
        };
    }
    if (_wcsicmp(providerId.c_str(), L"minimax") == 0) {
        return {
            { L"male-qn-qingse",   L"青涩青年（男声）" },
            { L"male-qn-jingying", L"精英青年（男声）" },
            { L"male-qn-badao",    L"霸道青年（男声）" },
            { L"presenter_male",   L"男性主持人（男声）" },
            { L"female-shaonv",    L"少女音色（女声）" },
            { L"female-yujie",     L"御姐音色（女声）" },
            { L"female-tianmei",   L"甜美女性（女声）" },
            { L"presenter_female", L"女性主持人（女声）" },
        };
    }
    if (_wcsicmp(providerId.c_str(), L"local") == 0) {
        return {
            { L"zf_xiaobei",  L"小北（中文女声）" },
            { L"zf_xiaoni",   L"小妮（中文女声）" },
            { L"zf_xiaoxiao", L"晓晓（中文女声）" },
            { L"zm_yunjian",  L"云健（中文男声）" },
            { L"zm_yunxi",    L"云希（中文男声）" },
            { L"zm_yunyang",  L"云扬（中文男声）" },
        };
    }
    return {};
}

void AddRecentHttpVoice(HttpProfile& prof, const std::wstring& voice) {
    std::wstring clean = TrimWide(voice);
    if (clean.empty()) return;
    prof.recentVoices.erase(
        std::remove_if(prof.recentVoices.begin(), prof.recentVoices.end(),
            [&](const std::wstring& s) { return _wcsicmp(s.c_str(), clean.c_str()) == 0; }),
        prof.recentVoices.end());
    prof.recentVoices.insert(prof.recentVoices.begin(), clean);
    if (prof.recentVoices.size() > 8) prof.recentVoices.resize(8);
}

static std::wstring GetIniPath() { return GetConfigDir() + L"\\config.ini"; }

static std::wstring GetProviderKeyPath(const std::wstring& providerId) {
    if (_wcsicmp(providerId.c_str(), L"fish") == 0) {
        return GetConfigDir() + L"\\api.key";
    }
    if (_wcsicmp(providerId.c_str(), L"custom") == 0) {
        return GetConfigDir() + L"\\custom_api.key";
    }
    return GetConfigDir() + L"\\key_" + providerId + L".key";
}

static std::wstring ReadProtectedKeyFile(const std::wstring& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return {};
    std::vector<BYTE> enc((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (enc.empty()) return {};

    DATA_BLOB inBlob{ (DWORD)enc.size(), enc.data() };
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
        return {};
    }
    std::string utf8((const char*)outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return TrimWide(Utf8ToWide(utf8));
}

static bool SaveProtectedKeyFile(const std::wstring& path, const wchar_t* desc, const std::wstring& apiKey) {
    std::string utf8 = WideToUtf8(TrimWide(apiKey));
    if (utf8.empty()) return false;

    DATA_BLOB inBlob{ (DWORD)utf8.size(), reinterpret_cast<BYTE*>(utf8.data()) };
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, desc, nullptr, nullptr, nullptr, 0, &outBlob)) {
        return false;
    }

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    bool ok = false;
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
        ok = ofs.good();
    }
    LocalFree(outBlob.pbData);
    return ok;
}

std::wstring ReadApiKey() { return ReadProviderApiKey(L"fish"); }
bool SaveApiKey(const std::wstring& apiKey) { return SaveProviderApiKey(L"fish", apiKey); }

std::wstring ReadProviderApiKey(const std::wstring& providerId) {
    return ReadProtectedKeyFile(GetProviderKeyPath(providerId));
}

bool SaveProviderApiKey(const std::wstring& providerId, const std::wstring& apiKey) {
    std::wstring desc = L"GameVoiceTtsKey_" + providerId;
    return SaveProtectedKeyFile(GetProviderKeyPath(providerId), desc.c_str(), apiKey);
}

static std::wstring ReadUtf8File(const std::wstring& path, const std::wstring& fallback) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return fallback;
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return Utf8ToWide(raw);
}

static void WriteUtf8File(const std::wstring& path, const std::wstring& text) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    std::string utf8 = WideToUtf8(text);
    ofs.write(utf8.data(), (std::streamsize)utf8.size());
}

static std::wstring ReadIniStr(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[2048] = {};
    GetPrivateProfileStringW(sec, key, def, buf, 2048, ini.c_str());
    return buf;
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::wstring ini = GetIniPath();

    std::wstring prov = TrimWide(ReadIniStr(ini, L"General", L"Provider", L"fish"));
    cfg.provider = FindProviderOption(prov).id;

    // Fish Audio
    cfg.model = TrimWide(ReadIniStr(ini, L"FishAudio", L"Model", L"s2.1-pro-free"));
    if (cfg.model.empty()) cfg.model = L"s2.1-pro-free";

    cfg.referenceId = TrimWide(ReadIniStr(ini, L"FishAudio", L"ReferenceId", L""));
    cfg.voiceName = TrimWide(ReadIniStr(ini, L"FishAudio", L"VoiceName", L"默认音色"));
    if (cfg.voiceName.empty()) cfg.voiceName = cfg.referenceId.empty() ? L"默认音色" : cfg.referenceId.substr(0, 8);

    std::wstring speedStr = ReadIniStr(ini, L"FishAudio", L"Speed", L"1.0");
    cfg.speed = std::clamp(_wtof(speedStr.c_str()), 0.5, 2.0);
    if (cfg.speed == 0.0) cfg.speed = 1.0;

    std::wstring volStr = ReadIniStr(ini, L"FishAudio", L"Volume", L"0.0");
    cfg.volume = std::clamp(_wtof(volStr.c_str()), -15.0, 15.0);

    cfg.latency = TrimWide(ReadIniStr(ini, L"FishAudio", L"Latency", L"balanced"));
    if (cfg.latency != L"normal" && cfg.latency != L"balanced") cfg.latency = L"balanced";

    // Microsoft Edge TTS
    cfg.edgeVoice = TrimWide(ReadIniStr(ini, L"EdgeTts", L"Voice", L"zh-CN-XiaoxiaoNeural"));
    if (cfg.edgeVoice.empty()) cfg.edgeVoice = L"zh-CN-XiaoxiaoNeural";
    cfg.edgePitchHz = std::clamp((int)GetPrivateProfileIntW(L"EdgeTts", L"PitchHz", 0, ini.c_str()), -20, 20);
    cfg.edgeVolumePct = std::clamp((int)GetPrivateProfileIntW(L"EdgeTts", L"VolumePct", 0, ini.c_str()), -50, 50);

    // Per-provider HTTP profiles
    for (const auto& opt : kProviderOptions) {
        if (!opt.isHttpTemplate) continue;
        std::wstring pid = opt.id;
        HttpProfile defP = GetDefaultHttpProfile(pid);
        std::wstring sec = (pid == L"custom") ? L"CustomHttp" : (L"HttpProfile_" + pid);

        HttpProfile loaded;
        loaded.url = TrimWide(ReadIniStr(ini, sec.c_str(), L"Url", defP.url.c_str()));
        loaded.method = TrimWide(ReadIniStr(ini, sec.c_str(), L"Method", defP.method.c_str()));
        if (loaded.method != L"GET" && loaded.method != L"POST") loaded.method = L"POST";
        loaded.model = TrimWide(ReadIniStr(ini, sec.c_str(), L"Model", defP.model.c_str()));
        loaded.voice = TrimWide(ReadIniStr(ini, sec.c_str(), L"Voice", defP.voice.c_str()));
        loaded.responsePath = TrimWide(ReadIniStr(ini, sec.c_str(), L"ResponsePath", defP.responsePath.c_str()));

        std::wstring hdrFile = (pid == L"custom") ? (GetConfigDir() + L"\\custom_headers.txt") : (GetConfigDir() + L"\\headers_" + pid + L".txt");
        std::wstring bodyFile = (pid == L"custom") ? (GetConfigDir() + L"\\custom_body.txt") : (GetConfigDir() + L"\\body_" + pid + L".txt");
        loaded.headers = ReadUtf8File(hdrFile, defP.headers);
        loaded.bodyTemplate = ReadUtf8File(bodyFile, defP.bodyTemplate);

        int rvCount = std::clamp((int)GetPrivateProfileIntW(sec.c_str(), L"RecentVoiceCount", 0, ini.c_str()), 0, 8);
        for (int i = 0; i < rvCount; ++i) {
            wchar_t k[32];
            std::swprintf(k, 32, L"RecentVoice%d", i);
            std::wstring rv = TrimWide(ReadIniStr(ini, sec.c_str(), k, L""));
            if (!rv.empty()) loaded.recentVoices.push_back(rv);
        }
        cfg.httpProfiles[pid] = std::move(loaded);
    }

    // Audio & General
    cfg.outputDeviceId = TrimWide(ReadIniStr(ini, L"Audio", L"DeviceId", L""));
    cfg.outputDeviceName = TrimWide(ReadIniStr(ini, L"Audio", L"DeviceName", L""));
    cfg.localMonitor = GetPrivateProfileIntW(L"Audio", L"LocalMonitor", 0, ini.c_str()) != 0;

    cfg.hotkeyId = TrimWide(ReadIniStr(ini, L"General", L"Hotkey", L"alt_t"));
    cfg.winX = (int)GetPrivateProfileIntW(L"Window", L"X", -1, ini.c_str());
    cfg.winY = (int)GetPrivateProfileIntW(L"Window", L"Y", -1, ini.c_str());

    int count = (int)GetPrivateProfileIntW(L"RecentVoices", L"Count", 0, ini.c_str());
    count = std::clamp(count, 0, 10);
    for (int i = 0; i < count; ++i) {
        wchar_t kId[32], kName[32];
        std::swprintf(kId, 32, L"Id%d", i);
        std::swprintf(kName, 32, L"Name%d", i);
        std::wstring vid = TrimWide(ReadIniStr(ini, L"RecentVoices", kId, L""));
        std::wstring vname = TrimWide(ReadIniStr(ini, L"RecentVoices", kName, L""));
        if (!vid.empty()) {
            cfg.recentVoices.push_back({ vid, vname.empty() ? vid.substr(0, 8) : vname });
        }
    }
    return cfg;
}

void SaveConfig(const AppConfig& cfg) {
    std::wstring ini = GetIniPath();
    WritePrivateProfileStringW(L"General", L"Provider", cfg.provider.c_str(), ini.c_str());

    WritePrivateProfileStringW(L"FishAudio", L"Model", cfg.model.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"ReferenceId", cfg.referenceId.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"VoiceName", cfg.voiceName.c_str(), ini.c_str());

    wchar_t numBuf[64];
    std::swprintf(numBuf, 64, L"%.2f", std::clamp(cfg.speed, 0.5, 2.0));
    WritePrivateProfileStringW(L"FishAudio", L"Speed", numBuf, ini.c_str());
    std::swprintf(numBuf, 64, L"%.1f", std::clamp(cfg.volume, -15.0, 15.0));
    WritePrivateProfileStringW(L"FishAudio", L"Volume", numBuf, ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"Latency", cfg.latency.c_str(), ini.c_str());

    WritePrivateProfileStringW(L"EdgeTts", L"Voice", cfg.edgeVoice.c_str(), ini.c_str());
    std::swprintf(numBuf, 64, L"%d", std::clamp(cfg.edgePitchHz, -20, 20));
    WritePrivateProfileStringW(L"EdgeTts", L"PitchHz", numBuf, ini.c_str());
    std::swprintf(numBuf, 64, L"%d", std::clamp(cfg.edgeVolumePct, -50, 50));
    WritePrivateProfileStringW(L"EdgeTts", L"VolumePct", numBuf, ini.c_str());

    for (const auto& kv : cfg.httpProfiles) {
        const std::wstring& pid = kv.first;
        const HttpProfile& p = kv.second;
        std::wstring sec = (pid == L"custom") ? L"CustomHttp" : (L"HttpProfile_" + pid);
        WritePrivateProfileStringW(sec.c_str(), L"Url", p.url.c_str(), ini.c_str());
        WritePrivateProfileStringW(sec.c_str(), L"Method", p.method.c_str(), ini.c_str());
        WritePrivateProfileStringW(sec.c_str(), L"Model", p.model.c_str(), ini.c_str());
        WritePrivateProfileStringW(sec.c_str(), L"Voice", p.voice.c_str(), ini.c_str());
        WritePrivateProfileStringW(sec.c_str(), L"ResponsePath", p.responsePath.c_str(), ini.c_str());

        std::wstring hdrFile = (pid == L"custom") ? (GetConfigDir() + L"\\custom_headers.txt") : (GetConfigDir() + L"\\headers_" + pid + L".txt");
        std::wstring bodyFile = (pid == L"custom") ? (GetConfigDir() + L"\\custom_body.txt") : (GetConfigDir() + L"\\body_" + pid + L".txt");
        WriteUtf8File(hdrFile, p.headers);
        WriteUtf8File(bodyFile, p.bodyTemplate);

        int rvCount = (int)std::min<size_t>(p.recentVoices.size(), 8);
        std::swprintf(numBuf, 64, L"%d", rvCount);
        WritePrivateProfileStringW(sec.c_str(), L"RecentVoiceCount", numBuf, ini.c_str());
        for (int i = 0; i < rvCount; ++i) {
            wchar_t k[32];
            std::swprintf(k, 32, L"RecentVoice%d", i);
            WritePrivateProfileStringW(sec.c_str(), k, p.recentVoices[i].c_str(), ini.c_str());
        }
    }

    WritePrivateProfileStringW(L"Audio", L"DeviceId", cfg.outputDeviceId.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Audio", L"DeviceName", cfg.outputDeviceName.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Audio", L"LocalMonitor", cfg.localMonitor ? L"1" : L"0", ini.c_str());

    WritePrivateProfileStringW(L"General", L"Hotkey", cfg.hotkeyId.c_str(), ini.c_str());

    std::swprintf(numBuf, 64, L"%d", cfg.winX);
    WritePrivateProfileStringW(L"Window", L"X", numBuf, ini.c_str());
    std::swprintf(numBuf, 64, L"%d", cfg.winY);
    WritePrivateProfileStringW(L"Window", L"Y", numBuf, ini.c_str());

    int count = (int)std::min<size_t>(cfg.recentVoices.size(), 10);
    std::swprintf(numBuf, 64, L"%d", count);
    WritePrivateProfileStringW(L"RecentVoices", L"Count", numBuf, ini.c_str());
    for (int i = 0; i < count; ++i) {
        wchar_t kId[32], kName[32];
        std::swprintf(kId, 32, L"Id%d", i);
        std::swprintf(kName, 32, L"Name%d", i);
        WritePrivateProfileStringW(L"RecentVoices", kId, cfg.recentVoices[i].id.c_str(), ini.c_str());
        WritePrivateProfileStringW(L"RecentVoices", kName, cfg.recentVoices[i].name.c_str(), ini.c_str());
    }
}

void AddRecentVoice(AppConfig& cfg, const std::wstring& id, const std::wstring& name) {
    std::wstring cleanId = ExtractVoiceId(id);
    if (cleanId.empty()) return;
    std::wstring cleanName = TrimWide(name);
    if (cleanName.empty()) cleanName = cleanId.substr(0, std::min<size_t>(cleanId.size(), 10));

    cfg.recentVoices.erase(
        std::remove_if(cfg.recentVoices.begin(), cfg.recentVoices.end(),
            [&](const SavedVoice& v) { return _wcsicmp(v.id.c_str(), cleanId.c_str()) == 0; }),
        cfg.recentVoices.end());
    cfg.recentVoices.insert(cfg.recentVoices.begin(), { cleanId, cleanName });
    if (cfg.recentVoices.size() > 8) cfg.recentVoices.resize(8);
}

const HotkeyOption& FindHotkeyOption(const std::wstring& id) {
    for (const auto& opt : kHotkeyOptions) {
        if (_wcsicmp(opt.id, id.c_str()) == 0) return opt;
    }
    return kHotkeyOptions[0];
}

std::wstring ExtractVoiceId(const std::wstring& input) {
    std::wstring s = TrimWide(input);
    if (s.empty()) return {};

    auto isHex = [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    };
    for (size_t i = 0; i + 32 <= s.size(); ++i) {
        bool ok = true;
        for (size_t j = 0; j < 32; ++j) {
            if (!isHex(s[i + j])) { ok = false; break; }
        }
        if (ok) {
            bool leftBound = (i == 0) || !isHex(s[i - 1]);
            bool rightBound = (i + 32 == s.size()) || !isHex(s[i + 32]);
            if (leftBound && rightBound) {
                return s.substr(i, 32);
            }
        }
    }
    return s;
}

void LogError(const std::wstring& message) {
    try {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t ts[64];
        std::swprintf(ts, 64, L"[%04d-%02d-%02d %02d:%02d:%02d] ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::ofstream ofs(GetConfigDir() + L"\\error.log", std::ios::binary | std::ios::app);
        if (ofs) {
            std::string line = WideToUtf8(std::wstring(ts) + message + L"\r\n");
            ofs.write(line.data(), (std::streamsize)line.size());
        }
    } catch (...) {}
}

}  // namespace gvt
