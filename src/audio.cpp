#include "audio.h"

#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <shlwapi.h>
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

struct ParsedPcm {
    WAVEFORMATEX wfx{};
    const uint8_t* pcmData = nullptr;
    size_t pcmSize = 0;
};

bool TryParsePcmWav(const std::vector<uint8_t>& bytes, ParsedPcm& out) {
    if (bytes.size() < 44) return false;
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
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
            if (chunkSize < 16 || pos + 16 > bytes.size()) return false;
            std::memset(&out.wfx, 0, sizeof(out.wfx));
            size_t copyLen = std::min<size_t>(chunkSize, sizeof(WAVEFORMATEX));
            if (pos + copyLen > bytes.size()) copyLen = bytes.size() - pos;
            std::memcpy(&out.wfx, bytes.data() + pos, copyLen);
            out.wfx.cbSize = 0;
            if (out.wfx.wFormatTag == WAVE_FORMAT_EXTENSIBLE && chunkSize >= 40 && pos + 40 <= bytes.size()) {
                uint16_t subTag = 0;
                std::memcpy(&subTag, bytes.data() + pos + 24, 2);
                out.wfx.wFormatTag = subTag;
            }
            // Only handle uncompressed PCM (1) or IEEE float (3) on the fast path
            if (out.wfx.wFormatTag != WAVE_FORMAT_PCM && out.wfx.wFormatTag != WAVE_FORMAT_IEEE_FLOAT) {
                return false;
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

    return hasFmt && hasData && out.pcmSize > 0 && out.wfx.nBlockAlign > 0;
}

void GuessMediaFoundationHint(const std::vector<uint8_t>& bytes, const wchar_t*& originName, const wchar_t*& mimeType) {
    originName = L"audio.mp3";
    mimeType = L"audio/mpeg";
    if (bytes.size() >= 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 && std::memcmp(bytes.data() + 8, "WAVE", 4) == 0) {
        originName = L"audio.wav";
        mimeType = L"audio/wav";
    } else if (bytes.size() >= 4 && std::memcmp(bytes.data(), "fLaC", 4) == 0) {
        originName = L"audio.flac";
        mimeType = L"audio/flac";
    } else if (bytes.size() >= 8 && std::memcmp(bytes.data() + 4, "ftyp", 4) == 0) {
        originName = L"audio.m4a";
        mimeType = L"audio/mp4";
    } else if (bytes.size() >= 4 && std::memcmp(bytes.data(), "OggS", 4) == 0) {
        originName = L"audio.ogg";
        mimeType = L"audio/ogg";
    } else if (bytes.size() >= 2 && bytes[0] == 0xFF && ((bytes[1] & 0xF6) == 0xF0)) {
        originName = L"audio.aac";
        mimeType = L"audio/aac";
    }
}

bool DecodeWithMediaFoundation(
    const std::vector<uint8_t>& audioData,
    std::vector<uint8_t>& pcmStorage,
    WAVEFORMATEX& wfxOut,
    std::wstring& errOut) {

    ComInit com;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        errOut = L"初始化 Windows Media Foundation 解码器失败";
        return false;
    }

    struct MfGuard {
        ~MfGuard() { MFShutdown(); }
    } mfGuard;

    IStream* memStream = SHCreateMemStream(audioData.data(), (UINT)audioData.size());
    if (!memStream) {
        errOut = L"创建内存音频流失败";
        return false;
    }

    IMFByteStream* mfStream = nullptr;
    hr = MFCreateMFByteStreamOnStream(memStream, &mfStream);
    memStream->Release();
    if (FAILED(hr) || !mfStream) {
        errOut = L"创建 Media Foundation 字节流失败";
        return false;
    }

    // Hint file extension / MIME type so MF picks the right demuxer even for headerless MP3
    IMFAttributes* bsAttr = nullptr;
    if (SUCCEEDED(mfStream->QueryInterface(IID_PPV_ARGS(&bsAttr))) && bsAttr) {
        const wchar_t* originName = nullptr;
        const wchar_t* mimeType = nullptr;
        GuessMediaFoundationHint(audioData, originName, mimeType);
        bsAttr->SetString(MF_BYTESTREAM_ORIGIN_NAME, originName);
        bsAttr->SetString(MF_BYTESTREAM_CONTENT_TYPE, mimeType);
        bsAttr->Release();
    }

    IMFSourceReader* reader = nullptr;
    hr = MFCreateSourceReaderFromByteStream(mfStream, nullptr, &reader);
    mfStream->Release();
    if (FAILED(hr) || !reader) {
        errOut = L"无法解码该音频格式（Media Foundation 不支持或数据已损坏）";
        return false;
    }

    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

    IMFMediaType* partialType = nullptr;
    hr = MFCreateMediaType(&partialType);
    if (SUCCEEDED(hr) && partialType) {
        partialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        partialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, partialType);
        partialType->Release();
    }
    if (FAILED(hr)) {
        reader->Release();
        errOut = L"配置 PCM 解码输出格式失败";
        return false;
    }

    IMFMediaType* actualType = nullptr;
    hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &actualType);
    if (FAILED(hr) || !actualType) {
        reader->Release();
        errOut = L"读取解码后音频格式失败";
        return false;
    }

    WAVEFORMATEX* mfWfx = nullptr;
    UINT32 cbWfx = 0;
    hr = MFCreateWaveFormatExFromMFMediaType(actualType, &mfWfx, &cbWfx);
    actualType->Release();
    if (FAILED(hr) || !mfWfx) {
        reader->Release();
        errOut = L"转换解码音频 WAVEFORMATEX 失败";
        return false;
    }

    std::memset(&wfxOut, 0, sizeof(wfxOut));
    std::memcpy(&wfxOut, mfWfx, std::min<size_t>(cbWfx, sizeof(WAVEFORMATEX)));
    wfxOut.cbSize = 0;
    if (wfxOut.wFormatTag == WAVE_FORMAT_EXTENSIBLE && cbWfx >= 40) {
        uint16_t subTag = 0;
        std::memcpy(&subTag, reinterpret_cast<const uint8_t*>(mfWfx) + 24, 2);
        wfxOut.wFormatTag = subTag;
    }
    CoTaskMemFree(mfWfx);

    pcmStorage.clear();
    pcmStorage.reserve(audioData.size() * 6);

    while (true) {
        DWORD streamFlags = 0;
        IMFSample* sample = nullptr;
        hr = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &streamFlags, nullptr, &sample);
        if (FAILED(hr)) {
            if (sample) sample->Release();
            break;
        }
        if (sample) {
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* pAudio = nullptr;
                DWORD cbData = 0;
                if (SUCCEEDED(buf->Lock(&pAudio, nullptr, &cbData)) && pAudio && cbData > 0) {
                    size_t oldSz = pcmStorage.size();
                    pcmStorage.resize(oldSz + cbData);
                    std::memcpy(pcmStorage.data() + oldSz, pAudio, cbData);
                    buf->Unlock();
                }
                buf->Release();
            }
            sample->Release();
        }
        if (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }

    reader->Release();

    if (pcmStorage.empty() || wfxOut.nBlockAlign == 0) {
        errOut = L"解码后的音频数据为空";
        return false;
    }
    return true;
}

bool PlayParsedPcmToDevice(
    const ParsedPcm& pcm,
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
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, hnsDuration, 0, &pcm.wfx, nullptr);
    if (FAILED(hr)) {
        client->Release();
        errOut = L"音频设备不支持该采样格式 (HRESULT 0x" + std::to_wstring((uint32_t)hr) + L")";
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

    size_t totalFrames = pcm.pcmSize / pcm.wfx.nBlockAlign;
    size_t frameOffset = 0;

    BYTE* pData = nullptr;
    if (SUCCEEDED(render->GetBuffer(bufferFrameCount, &pData))) {
        size_t framesToCopy = std::min<size_t>(bufferFrameCount, totalFrames);
        if (framesToCopy > 0) {
            std::memcpy(pData, pcm.pcmData, framesToCopy * pcm.wfx.nBlockAlign);
            frameOffset += framesToCopy;
        }
        if (framesToCopy < bufferFrameCount) {
            std::memset(pData + framesToCopy * pcm.wfx.nBlockAlign, 0, (bufferFrameCount - framesToCopy) * pcm.wfx.nBlockAlign);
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
                    std::memcpy(buf, pcm.pcmData + frameOffset * pcm.wfx.nBlockAlign, toCopy * pcm.wfx.nBlockAlign);
                    frameOffset += toCopy;
                }
                if (toCopy < avail) {
                    std::memset(buf + toCopy * pcm.wfx.nBlockAlign, 0, (avail - toCopy) * pcm.wfx.nBlockAlign);
                }
                render->ReleaseBuffer(avail, 0);
            }
            if (frameOffset >= totalFrames) {
                draining = true;
            }
        } else if (draining) {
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
    for (const auto& d : devices) {
        if (d.isVirtualCable) {
            if (resolvedNameOut) *resolvedNameOut = d.name;
            return d.id;
        }
    }
    for (const auto& d : devices) {
        if (d.isDefault) {
            if (resolvedNameOut) *resolvedNameOut = d.name;
            return d.id;
        }
    }
    if (resolvedNameOut) *resolvedNameOut = L"系统默认设备";
    return {};
}

bool PlayAudioBytes(
    const std::vector<uint8_t>& audioData,
    const std::wstring& targetDeviceId,
    bool localMonitor,
    const std::atomic<bool>& cancelFlag,
    std::wstring& errorOut) {

    ParsedPcm pcm;
    std::vector<uint8_t> decodedStorage;
    if (!TryParsePcmWav(audioData, pcm)) {
        if (!DecodeWithMediaFoundation(audioData, decodedStorage, pcm.wfx, errorOut)) {
            return false;
        }
        pcm.pcmData = decodedStorage.data();
        pcm.pcmSize = decodedStorage.size();
    }

    std::wstring defaultId;
    if (localMonitor) {
        auto devices = EnumerateOutputDevices();
        for (const auto& d : devices) {
            if (d.isDefault) { defaultId = d.id; break; }
        }
    }

    bool needSecondStream = localMonitor && !targetDeviceId.empty() && !defaultId.empty() && (targetDeviceId != defaultId);
    if (!needSecondStream) {
        return PlayParsedPcmToDevice(pcm, targetDeviceId, cancelFlag, errorOut);
    }

    std::wstring monitorErr;
    std::thread monitorThread([&]() {
        PlayParsedPcmToDevice(pcm, defaultId, cancelFlag, monitorErr);
    });
    bool mainOk = PlayParsedPcmToDevice(pcm, targetDeviceId, cancelFlag, errorOut);
    monitorThread.join();
    return mainOk;
}

}  // namespace gvt
