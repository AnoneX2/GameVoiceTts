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

static std::wstring GetKeyPath() { return GetConfigDir() + L"\\api.key"; }
static std::wstring GetIniPath() { return GetConfigDir() + L"\\config.ini"; }

std::wstring ReadApiKey() {
    std::ifstream ifs(GetKeyPath(), std::ios::binary);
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

bool SaveApiKey(const std::wstring& apiKey) {
    std::string utf8 = WideToUtf8(TrimWide(apiKey));
    if (utf8.empty()) return false;

    DATA_BLOB inBlob{ (DWORD)utf8.size(), reinterpret_cast<BYTE*>(utf8.data()) };
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"GameVoiceTtsApiKey", nullptr, nullptr, nullptr, 0, &outBlob)) {
        return false;
    }

    std::ofstream ofs(GetKeyPath(), std::ios::binary | std::ios::trunc);
    bool ok = false;
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
        ok = ofs.good();
    }
    LocalFree(outBlob.pbData);
    return ok;
}

static std::wstring ReadIniStr(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(sec, key, def, buf, 1024, ini.c_str());
    return buf;
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::wstring ini = GetIniPath();

    cfg.model = TrimWide(ReadIniStr(ini, L"FishAudio", L"Model", L"s3-pro-free"));
    if (cfg.model.empty()) cfg.model = L"s3-pro-free";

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
    WritePrivateProfileStringW(L"FishAudio", L"Model", cfg.model.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"ReferenceId", cfg.referenceId.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"VoiceName", cfg.voiceName.c_str(), ini.c_str());

    wchar_t numBuf[64];
    std::swprintf(numBuf, 64, L"%.2f", std::clamp(cfg.speed, 0.5, 2.0));
    WritePrivateProfileStringW(L"FishAudio", L"Speed", numBuf, ini.c_str());
    std::swprintf(numBuf, 64, L"%.1f", std::clamp(cfg.volume, -15.0, 15.0));
    WritePrivateProfileStringW(L"FishAudio", L"Volume", numBuf, ini.c_str());
    WritePrivateProfileStringW(L"FishAudio", L"Latency", cfg.latency.c_str(), ini.c_str());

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

    // Look for a 32-char hex substring (handles full fish.audio URLs like https://fish.audio/m/<32-hex>)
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
