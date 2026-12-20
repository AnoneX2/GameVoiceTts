#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gvt {

struct EdgeVoiceOption {
    const wchar_t* shortName;
    const wchar_t* label;
};

inline constexpr EdgeVoiceOption kEdgeVoiceOptions[] = {
    { L"zh-CN-XiaoxiaoNeural",           L"晓晓（中文女声 · 温暖自然·推荐）" },
    { L"zh-CN-YunxiNeural",              L"云希（中文男声 · 阳光青年·推荐）" },
    { L"zh-CN-XiaoyiNeural",             L"晓伊（中文女声 · 活泼清晰）" },
    { L"zh-CN-YunjianNeural",            L"云健（中文男声 · 沉稳解说）" },
    { L"zh-CN-YunyangNeural",            L"云扬（中文男声 · 专业播音）" },
    { L"zh-CN-YunxiaNeural",             L"云夏（中文男声 · 少年音）" },
    { L"zh-CN-liaoning-XiaobeiNeural",   L"晓北（中文女声 · 东北话）" },
    { L"zh-CN-shaanxi-XiaoniNeural",     L"晓妮（中文女声 · 陕西话）" },
    { L"zh-HK-HiuGaaiNeural",            L"晓佳（粤语女声）" },
    { L"zh-TW-HsiaoChenNeural",          L"晓臻（台湾女声）" },
    { L"en-US-EmmaMultilingualNeural",   L"Emma（英文女声 · 多语种）" },
    { L"en-US-AndrewMultilingualNeural", L"Andrew（英文男声 · 多语种）" },
};

// Synthesizes MP3 audio using Microsoft Edge online Read Aloud WebSocket TTS (free, no API key).
bool SynthesizeEdgeTtsMp3(
    const std::wstring& voiceName,
    double speed,      // 0.5 ~ 2.0
    int pitchHz,       // -20 ~ +20 Hz
    int volumePct,     // -50 ~ +50 %
    const std::wstring& text,
    std::vector<uint8_t>& mp3Out,
    std::wstring& errorOut);

}  // namespace gvt
