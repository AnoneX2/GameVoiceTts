#pragma once

#include "config.h"
#include <cstdint>
#include <string>
#include <vector>

namespace gvt {

bool SynthesizeCustomHttpAudio(
    const std::wstring& apiKey,
    const HttpProfile& profile,
    double speed,
    const std::wstring& text,
    std::vector<uint8_t>& audioOut,
    std::wstring& errorOut);

// Exposed for automated unit testing of smart response extraction (WAV/MP3/Base64/Hex/DataURI/URL).
bool ExtractAudioFromResponsePayload(
    const std::vector<uint8_t>& rawBody,
    const std::wstring& contentType,
    const std::wstring& responsePathHint,
    std::vector<uint8_t>& audioOut,
    std::wstring& detectedFormatOut,
    std::wstring& errorOut,
    bool allowUrlDownload = true);

}  // namespace gvt
