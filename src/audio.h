#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace gvt {

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
    bool isVirtualCable = false;
    bool isDefault = false;
};

struct VirtualMicStatus {
    bool hasVirtualPlayback = false;
    bool hasVirtualCapture = false;
    std::wstring virtualPlaybackName;
    std::wstring virtualCaptureName;
};

std::vector<AudioDeviceInfo> EnumerateOutputDevices();
VirtualMicStatus DetectVirtualMicStatus();
std::wstring ResolveTargetDeviceId(const std::wstring& preferredId, const std::wstring& preferredName, std::wstring* resolvedNameOut = nullptr);

// Plays WAV (fast path) or MP3/AAC/M4A/FLAC/WMA (via built-in Windows Media Foundation).
bool PlayAudioBytes(
    const std::vector<uint8_t>& audioData,
    const std::wstring& targetDeviceId,
    bool localMonitor,
    const std::atomic<bool>& cancelFlag,
    std::wstring& errorOut);

}  // namespace gvt
