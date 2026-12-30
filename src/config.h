#pragma once

#include <windows.h>
#include <map>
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

struct ProviderOption {
    const wchar_t* id;
    const wchar_t* displayName;
    const wchar_t* shortName;
    bool isHttpTemplate; // true for siliconflow/openai/minimax/elevenlabs/local/custom
};

inline constexpr ProviderOption kProviderOptions[] = {
    { L"fish",        L"Fish Audio（内置男女声音色库）",                 L"Fish",       false },
    { L"edge",        L"微软 Edge TTS（免费免 Key · 自然中文男女声）",    L"微软Edge",    false },
    { L"siliconflow", L"硅基流动 SiliconFlow（CosyVoice2）",             L"硅基流动",    true  },
    { L"openai",      L"OpenAI / One-API 兼容中转",                     L"OpenAI",     true  },
    { L"minimax",     L"MiniMax T2A v2（JSON 自动解析）",               L"MiniMax",    true  },
    { L"elevenlabs",  L"ElevenLabs",                                    L"ElevenLabs", true  },
    { L"local",       L"本地 TTS 网关（Kokoro / CosyVoice，免 Key）",    L"本地TTS",     true  },
    { L"custom",      L"自定义 HTTP 接口（任意 JSON / 二进制）",         L"自定义HTTP",  true  },
};

struct HttpProfile {
    std::wstring url;
    std::wstring method = L"POST";
    std::wstring model;
    std::wstring voice;
    std::wstring headers;
    std::wstring bodyTemplate;
    std::wstring responsePath;
    std::vector<std::wstring> recentVoices;
};

struct PresetVoiceItem {
    const wchar_t* value;
    const wchar_t* label;
};

std::vector<PresetVoiceItem> GetBuiltinVoicesForProvider(const std::wstring& providerId);
void AddRecentHttpVoice(HttpProfile& prof, const std::wstring& voice);

struct AppConfig {
    std::wstring provider = L"fish"; // one of kProviderOptions[].id

    // Fish Audio settings (preserved intact)
    std::wstring model = L"s2.1-pro-free";
    std::wstring referenceId;
    std::wstring voiceName = L"默认音色";
    double speed = 1.0;                 // 0.5 ~ 2.0 (shared across all providers)
    double volume = 0.0;                // -15.0 ~ +15.0 dB (Fish Audio)
    std::wstring latency = L"balanced"; // "balanced" or "normal"
    std::vector<SavedVoice> recentVoices;

    // Microsoft Edge TTS settings (free, no API key)
    std::wstring edgeVoice = L"zh-CN-XiaoxiaoNeural";
    int edgePitchHz = 0;                // -20 ~ +20 Hz
    int edgeVolumePct = 0;              // -50 ~ +50 %

    // Per-provider HTTP profiles (siliconflow, openai, minimax, elevenlabs, local, custom)
    std::map<std::wstring, HttpProfile> httpProfiles;

    // Audio & General settings
    std::wstring outputDeviceId;
    std::wstring outputDeviceName;
    bool localMonitor = false;
    std::wstring hotkeyId = L"alt_t";
    int winX = -1;
    int winY = -1;
};

std::wstring GetConfigDir();
const ProviderOption& FindProviderOption(const std::wstring& id);
HttpProfile GetDefaultHttpProfile(const std::wstring& providerId);
const HttpProfile& GetActiveHttpProfile(const AppConfig& cfg, const std::wstring& providerId);

// Per-provider DPAPI-encrypted API keys (fish uses legacy api.key for full backward compatibility)
std::wstring ReadApiKey();
bool SaveApiKey(const std::wstring& apiKey);
std::wstring ReadProviderApiKey(const std::wstring& providerId);
bool SaveProviderApiKey(const std::wstring& providerId, const std::wstring& apiKey);

AppConfig LoadConfig();
void SaveConfig(const AppConfig& cfg);
void AddRecentVoice(AppConfig& cfg, const std::wstring& id, const std::wstring& name);
const HotkeyOption& FindHotkeyOption(const std::wstring& id);
std::wstring ExtractVoiceId(const std::wstring& input);
void LogError(const std::wstring& message);

}  // namespace gvt
