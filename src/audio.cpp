#include "audio.h"

#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <thread>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

namespace gvt {

namespace {

struct ComInit {
    bool shouldUninit = false;
    ComInit() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) shouldUninit = true;
    }
    ~ComInit() {
        if (shouldUninit) CoUninitialize();
    }
};

bool ContainsCaseInsensitive(const std::wstring& haystack, const wchar_t* needle) {
    if (!needle || !*needle) return false;
    std::wstring h = haystack;
    std::wstring n = needle;
    std::transform(h.begin(), h.end(), h.begin(), [](wchar_t c) { return (wchar_t)std::towlower(c); });
    std::transform(n.begin(), n.end(), n.begin(), [](wchar_t c) { return (wchar_t)std::towlower(c); });
    return h.find(n) != std::wstring::npos;
}

int VirtualRenderPriority(const std::wstring& name) {
    if (ContainsCaseInsensitive(name, L"voicemeeter input")) return 3;
    if (ContainsCaseInsensitive(name, L"cable input")) return 3;
    if (ContainsCaseInsensitive(name, L"voicemeeter aux") || ContainsCaseInsensitive(name, L"virtual audio cable")) return 2;
    if (ContainsCaseInsensitive(name, L"vb-audio") || ContainsCaseInsensitive(name, L"virtual cable") || ContainsCaseInsensitive(name, L"blackhole")) return 1;
    return 0;
}

bool IsVirtualRenderName(const std::wstring& name) {
    return VirtualRenderPriority(name) > 0;
}

bool IsVirtualCaptureName(const std::wstring& name) {
    static const wchar_t* kHints[] = {
        L"voicemeeter out b1",
        L"cable output",
        L"voicemeeter out",
        L"vb-audio",
        L"virtual audio cable",
        L"line 1 (virtual",
        L"virtual cable",
        L"hi-fi cable output"
    };
    for (const auto* h : kHints) {
        if (ContainsCaseInsensitive(name, h)) return true;
    }
    return false;
}

std::wstring GetDeviceFriendlyName(IMMDevice* dev) {
    IPropertyStore* store = nullptr;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &store)) || !store) return {};
    PROPVARIANT var;
    PropVariantInit(&var);
    std::wstring name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal) {
        name = var.pwszVal;
    }
    PropVariantClear(&var);
    store->Release();
    return name;
}

std::wstring GetDeviceIdString(IMMDevice* dev) {
    LPWSTR id = nullptr;
    if (FAILED(dev->GetId(&id)) || !id) return {};
    std::wstring out = id;
    CoTaskMemFree(id);
    return out;
}

struct ParsedWav {
    WAVEFORMATEX wfx{};
    const uint8_t* pcmData = nullptr;
    size_t pcmSize = 0;
};

bool ParseWav(const std::vector<uint8_t>& bytes, ParsedWav& out, std::wstring& errOut) {
    if (bytes.size() < 44) {
        errOut = L"音频数据过短，不是有效的 WAV 文件";
        return false;
    }
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        errOut = L"返回的音频不是 WAV 格式";
        return false;
    }

    bool hasFmt = false;
    bool hasData = false;
    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        char id[4];
        std::memcpy(id, bytes.data() + pos, 4);
        uint32_t chunkSize = 0;
        std::memcpy(&chunkSize, bytes.data() + pos + 4, 4);
        pos += 8;

        if (std::memcmp(id, "fmt ", 4) == 0) {
            if (chunkSize < 16 || pos + 16 > bytes.size()) {
                errOut = L"WAV fmt 头损坏";
                return false;
            }
            std::memset(&out.wfx, 0, sizeof(out.wfx));
            size_t copyLen = std::min<size_t>(chunkSize, sizeof(WAVEFORMATEX));
            if (pos + copyLen > bytes.size()) copyLen = bytes.size() - pos;
            std::memcpy(&out.wfx, bytes.data() + pos, copyLen);
            out.wfx.cbSize = 0;
            if (out.wfx.wFormatTag == WAVE_FORMAT_EXTENSIBLE && chunkSize >= 40 && pos + 40 <= bytes.size()) {
                // SubFormat GUID first 2 bytes give the real format tag (1 = PCM, 3 = IEEE float)
                uint16_t subTag = 0;
                std::memcpy(&subTag, bytes.data() + pos + 24, 2);
                out.wfx.wFormatTag = subTag;
            }
            if (out.wfx.nBlockAlign == 0 && out.wfx.nChannels > 0 && out.wfx.wBitsPerSample > 0) {
                out.wfx.nBlockAlign = (WORD)(out.wfx.nChannels * (out.wfx.wBitsPerSample / 8));
            }
            if (out.wfx.nAvgBytesPerSec == 0) {
                out.wfx.nAvgBytesPerSec = out.wfx.nSamplesPerSec * out.wfx.nBlockAlign;
            }
            hasFmt = true;
        } else if (std::memcmp(id, "data", 4) == 0) {
            out.pcmData = bytes.data() + pos;
            size_t avail = bytes.size() - pos;
            if (chunkSize == 0 || chunkSize == 0xFFFFFFFFu || chunkSize > avail) {
                out.pcmSize = avail;
            } else {
                out.pcmSize = chunkSize;
            }
            hasData = true;
            break;
        }

        if (chunkSize == 0xFFFFFFFFu || pos + chunkSize > bytes.size()) break;
        pos += chunkSize + (chunkSize & 1u);
    }

    if (!hasFmt || !hasData || out.pcmSize == 0 || out.wfx.nBlockAlign == 0) {
        errOut = L"WAV 数据段缺失或格式不支持";
        return false;
    }
    return true;
}

bool PlayParsedWavToDevice(
    const ParsedWav& wav,
    const std::wstring& deviceId,
    const std::atomic<bool>& cancelFlag,
    std::wstring& errOut) {

    ComInit com;
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr) || !enumerator) {
        errOut = L"初始化音频设备枚举器失败";
        return false;
    }

    IMMDevice* device = nullptr;
    if (!deviceId.empty()) {
        hr = enumerator->GetDevice(deviceId.c_str(), &device);
    } else {
        hr = E_FAIL;
    }
    if (FAILED(hr) || !device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    }
    enumerator->Release();
    if (FAILED(hr) || !device) {
        errOut = L"无法打开指定的音频输出设备";
        return false;
    }

    IAudioClient* client = nullptr;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
    device->Release();
    if (FAILED(hr) || !client) {
        errOut = L"激活 WASAPI 音频客户端失败";
        return false;
    }

    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    REFERENCE_TIME hnsDuration = 1000000; // 100ms buffer
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, hnsDuration, 0, &wav.wfx, nullptr);
    if (FAILED(hr)) {
        client->Release();
        errOut = L"音频设备不支持该 WAV 采样格式 (HRESULT 0x" + std::to_wstring((uint32_t)hr) + L")";
        return false;
    }

    HANDLE eventHandle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!eventHandle || FAILED(client->SetEventHandle(eventHandle))) {
        if (eventHandle) CloseHandle(eventHandle);
        client->Release();
        errOut = L"创建音频播放事件失败";
        return false;
    }

    UINT32 bufferFrameCount = 0;
    client->GetBufferSize(&bufferFrameCount);

    IAudioRenderClient* render = nullptr;
    hr = client->GetService(IID_PPV_ARGS(&render));
    if (FAILED(hr) || !render) {
        CloseHandle(eventHandle);
        client->Release();
        errOut = L"获取 WASAPI 渲染接口失败";
        return false;
    }

    size_t totalFrames = wav.pcmSize / wav.wfx.nBlockAlign;
    size_t frameOffset = 0;

    // Pre-fill buffer
    BYTE* pData = nullptr;
    if (SUCCEEDED(render->GetBuffer(bufferFrameCount, &pData))) {
        size_t framesToCopy = std::min<size_t>(bufferFrameCount, totalFrames);
        if (framesToCopy > 0) {
            std::memcpy(pData, wav.pcmData, framesToCopy * wav.wfx.nBlockAlign);
            frameOffset += framesToCopy;
        }
        if (framesToCopy < bufferFrameCount) {
            std::memset(pData + framesToCopy * wav.wfx.nBlockAlign, 0, (bufferFrameCount - framesToCopy) * wav.wfx.nBlockAlign);
        }
        render->ReleaseBuffer(bufferFrameCount, 0);
    }

    hr = client->Start();
    if (FAILED(hr)) {
        render->Release();
        CloseHandle(eventHandle);
        client->Release();
        errOut = L"启动音频播放失败";
        return false;
    }

    bool draining = (frameOffset >= totalFrames);
    int drainTicks = 0;

    while (!cancelFlag.load()) {
        DWORD wait = WaitForSingleObject(eventHandle, 200);
        if (cancelFlag.load()) break;
        if (wait != WAIT_OBJECT_0 && wait != WAIT_TIMEOUT) break;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) break;
        UINT32 avail = (bufferFrameCount > padding) ? (bufferFrameCount - padding) : 0;

        if (!draining && avail > 0) {
            BYTE* buf = nullptr;
            if (SUCCEEDED(render->GetBuffer(avail, &buf))) {
                size_t remaining = totalFrames - frameOffset;
                size_t toCopy = std::min<size_t>(avail, remaining);
                if (toCopy > 0) {
                    std::memcpy(buf, wav.pcmData + frameOffset * wav.wfx.nBlockAlign, toCopy * wav.wfx.nBlockAlign);
                    frameOffset += toCopy;
                }
                if (toCopy < avail) {
                    std::memset(buf + toCopy * wav.wfx.nBlockAlign, 0, (avail - toCopy) * wav.wfx.nBlockAlign);
                }
                render->ReleaseBuffer(avail, 0);
            }
            if (frameOffset >= totalFrames) {
                draining = true;
            }
        } else if (draining) {
            // Feed silence until remaining real audio frames have finished playing
            if (avail > 0) {
                BYTE* buf = nullptr;
                if (SUCCEEDED(render->GetBuffer(avail, &buf))) {
                    render->ReleaseBuffer(avail, AUDCLNT_BUFFERFLAGS_SILENT);
                }
            }
            ++drainTicks;
            if (padding == 0 || drainTicks >= 8) {
                break;
            }
        }
    }

    client->Stop();
    render->Release();
    CloseHandle(eventHandle);
    client->Release();
    return true;
}

}  // namespace

std::vector<AudioDeviceInfo> EnumerateOutputDevices() {
    ComInit com;
    std::vector<AudioDeviceInfo> list;

    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return list;
    }

    std::wstring defaultId;
    IMMDevice* defDev = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &defDev)) && defDev) {
        defaultId = GetDeviceIdString(defDev);
        defDev->Release();
    }

    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
        UINT count = 0;
        col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* dev = nullptr;
            if (SUCCEEDED(col->Item(i, &dev)) && dev) {
                AudioDeviceInfo info;
                info.id = GetDeviceIdString(dev);
                info.name = GetDeviceFriendlyName(dev);
                info.isVirtualCable = IsVirtualRenderName(info.name);
                info.isDefault = (!defaultId.empty() && info.id == defaultId);
                if (!info.id.empty() && !info.name.empty()) {
                    list.push_back(std::move(info));
                }
                dev->Release();
            }
        }
        col->Release();
    }
    enumerator->Release();

    std::stable_sort(list.begin(), list.end(), [](const AudioDeviceInfo& a, const AudioDeviceInfo& b) {
        int pa = VirtualRenderPriority(a.name);
        int pb = VirtualRenderPriority(b.name);
        if (pa != pb) return pa > pb;
        if (a.isDefault != b.isDefault) return a.isDefault > b.isDefault;
        return false;
    });
    return list;
}

VirtualMicStatus DetectVirtualMicStatus() {
    ComInit com;
    VirtualMicStatus status;

    auto outputs = EnumerateOutputDevices();
    for (const auto& d : outputs) {
        if (d.isVirtualCable) {
            status.hasVirtualPlayback = true;
            status.virtualPlaybackName = d.name;
            break;
        }
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) && enumerator) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            col->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(col->Item(i, &dev)) && dev) {
                    std::wstring name = GetDeviceFriendlyName(dev);
                    dev->Release();
                    if (IsVirtualCaptureName(name)) {
                        if (!status.hasVirtualCapture || ContainsCaseInsensitive(name, L"voicemeeter out b1") || ContainsCaseInsensitive(name, L"cable output")) {
                            status.hasVirtualCapture = true;
                            status.virtualCaptureName = name;
                        }
                    }
                }
            }
            col->Release();
        }
        enumerator->Release();
    }
    return status;
}

std::wstring ResolveTargetDeviceId(const std::wstring& preferredId, const std::wstring& preferredName, std::wstring* resolvedNameOut) {
    auto devices = EnumerateOutputDevices();
    if (!preferredId.empty()) {
        for (const auto& d : devices) {
            if (d.id == preferredId) {
                if (resolvedNameOut) *resolvedNameOut = d.name;
                return d.id;
            }
        }
    }
    if (!preferredName.empty()) {
        for (const auto& d : devices) {
            if (_wcsicmp(d.name.c_str(), preferredName.c_str()) == 0 ||
                ContainsCaseInsensitive(d.name, preferredName.c_str())) {
                if (resolvedNameOut) *resolvedNameOut = d.name;
                return d.id;
            }
        }
    }
    // Auto mode: prefer virtual audio cable first
    for (const auto& d : devices) {
        if (d.isVirtualCable) {
            if (resolvedNameOut) *resolvedNameOut = d.name;
            return d.id;
        }
    }
    // Fallback to default device
    for (const auto& d : devices) {
        if (d.isDefault) {
            if (resolvedNameOut) *resolvedNameOut = d.name;
            return d.id;
        }
    }
    if (resolvedNameOut) *resolvedNameOut = L"系统默认设备";
    return {};
}

bool PlayWavBytes(
    const std::vector<uint8_t>& wavData,
    const std::wstring& targetDeviceId,
    bool localMonitor,
    const std::atomic<bool>& cancelFlag,
    std::wstring& errorOut) {

    ParsedWav wav;
    if (!ParseWav(wavData, wav, errorOut)) return false;

    std::wstring defaultId;
    if (localMonitor) {
        auto devices = EnumerateOutputDevices();
        for (const auto& d : devices) {
            if (d.isDefault) { defaultId = d.id; break; }
        }
    }

    bool needSecondStream = localMonitor && !targetDeviceId.empty() && !defaultId.empty() && (targetDeviceId != defaultId);
    if (!needSecondStream) {
        return PlayParsedWavToDevice(wav, targetDeviceId, cancelFlag, errorOut);
    }

    std::wstring monitorErr;
    std::thread monitorThread([&]() {
        PlayParsedWavToDevice(wav, defaultId, cancelFlag, monitorErr);
    });
    bool mainOk = PlayParsedWavToDevice(wav, targetDeviceId, cancelFlag, errorOut);
    monitorThread.join();
    return mainOk;
}

}  // namespace gvt
