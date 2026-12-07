#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace gvt {

struct SavedVoice {
    std::wstring id;
    std::wstring name;
};

struct HotkeyOption {
    const wchar_t* id;
    const wchar_t* label;
    UINT modifiers;
    UINT vk;
};

inline constexpr HotkeyOption kHotkeyOptions[] = {
    { L"alt_t",            L"Alt+T (推荐)",      MOD_ALT,                 'T'       },
    { L"ctrl_alt_t",       L"Ctrl+Alt+T",       MOD_CONTROL | MOD_ALT,   'T'       },
    { L"f8",               L"F8",               0,                       VK_F8     },
    { L"f9",               L"F9",               0,                       VK_F9     },
    { L"alt_s",            L"Alt+S",            MOD_ALT,                 'S'       },
    { L"ctrl_shift_space", L"Ctrl+Shift+Space", MOD_CONTROL | MOD_SHIFT, VK_SPACE  },
};

struct AppConfig {
    std::wstring model = L"s3-pro-free";
    std::wstring referenceId;
    std::wstring voiceName = L"默认音色";
    double speed = 1.0;       // 0.5 ~ 2.0
    double volume = 0.0;      // -15.0 ~ +15.0 dB
    std::wstring latency = L"balanced"; // "balanced" or "normal"
    std::wstring outputDeviceId;
    std::wstring outputDeviceName;
    bool localMonitor = false;
    std::wstring hotkeyId = L"alt_t";
    int winX = -1;
    int winY = -1;
    std::vector<SavedVoice> recentVoices;
};

std::wstring GetConfigDir();
std::wstring ReadApiKey();
bool SaveApiKey(const std::wstring& apiKey);
AppConfig LoadConfig();
void SaveConfig(const AppConfig& cfg);
void AddRecentVoice(AppConfig& cfg, const std::wstring& id, const std::wstring& name);
const HotkeyOption& FindHotkeyOption(const std::wstring& id);
std::wstring ExtractVoiceId(const std::wstring& input);
void LogError(const std::wstring& message);

}  // namespace gvt
