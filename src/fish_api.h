#pragma once

#include "config.h"
#include <cstdint>
#include <string>
#include <vector>

namespace gvt {

struct VoiceSearchItem {
    std::wstring id;
    std::wstring title;
    std::wstring tagsSummary;
};

bool SynthesizeFishAudioWav(
    const std::wstring& apiKey,
    const AppConfig& cfg,
    const std::wstring& text,
    std::vector<uint8_t>& wavOut,
    std::wstring& errorOut);

bool SearchFishAudioVoices(
    const std::wstring& apiKey,
    const std::wstring& keyword,
    const std::wstring& language,
    const std::wstring& tag,
    bool selfOnly,
    std::vector<VoiceSearchItem>& itemsOut,
    std::wstring& errorOut);

}  // namespace gvt
