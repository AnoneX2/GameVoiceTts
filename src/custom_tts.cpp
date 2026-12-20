#include "custom_tts.h"
#include "json_mini.h"

#include <wincrypt.h>
#include <winhttp.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>

namespace gvt {

namespace {

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
    explicit operator bool() const { return h != nullptr; }
};

std::string ReplaceAll(std::string str, const std::string& from, const std::string& to) {
    if (from.empty()) return str;
    size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
    }
    return str;
}

std::wstring ToLowerWide(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)std::towlower(c); });
    return s;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool LooksLikeAudioBytes(const std::vector<uint8_t>& b, std::wstring* fmtOut = nullptr) {
    if (b.size() < 16) return false;
    // WAV: RIFF....WAVE
    if (std::memcmp(b.data(), "RIFF", 4) == 0 && std::memcmp(b.data() + 8, "WAVE", 4) == 0) {
        if (fmtOut) *fmtOut = L"WAV";
        return true;
    }
    // MP3 with ID3 tag
    if (std::memcmp(b.data(), "ID3", 3) == 0) {
        if (fmtOut) *fmtOut = L"MP3(ID3)";
        return true;
    }
    // FLAC
    if (std::memcmp(b.data(), "fLaC", 4) == 0) {
        if (fmtOut) *fmtOut = L"FLAC";
        return true;
    }
    // OGG
    if (std::memcmp(b.data(), "OggS", 4) == 0) {
        if (fmtOut) *fmtOut = L"OGG";
        return true;
    }
    // M4A / MP4
    if (std::memcmp(b.data() + 4, "ftyp", 4) == 0) {
        if (fmtOut) *fmtOut = L"M4A/MP4";
        return true;
    }
    // WMA / ASF
    static const uint8_t kAsfMagic[8] = { 0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11 };
    if (std::memcmp(b.data(), kAsfMagic, 8) == 0) {
        if (fmtOut) *fmtOut = L"WMA";
        return true;
    }
    // AAC ADTS sync (FF F1 / FF F9)
    if (b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) {
        if (fmtOut) *fmtOut = L"AAC";
        return true;
    }
    // Raw MP3 MPEG frame sync (11 set bits + valid MPEG version + valid Layer)
    if (b[0] == 0xFF && (b[1] & 0xE0) == 0xE0 &&
        (b[1] & 0x18) != 0x08 && (b[1] & 0x06) != 0x00 &&
        (b[2] & 0xF0) != 0xF0 && (b[2] & 0x0C) != 0x0C) {
        if (fmtOut) *fmtOut = L"MP3";
        return true;
    }
    return false;
}

bool TryDecodeHex(const std::string& s, std::vector<uint8_t>& out) {
    // Strip whitespace
    std::string clean;
    clean.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isspace(c)) continue;
        if (!std::isxdigit(c)) return false;
        clean.push_back((char)c);
    }
    if (clean.size() < 64 || (clean.size() & 1u) != 0) return false;

    auto hexVal = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
        if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
        return (uint8_t)(c - 'A' + 10);
    };

    out.resize(clean.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = (uint8_t)((hexVal(clean[i * 2]) << 4) | hexVal(clean[i * 2 + 1]));
    }
    return true;
}

bool TryDecodeBase64(const std::string& s, std::vector<uint8_t>& out) {
    if (s.size() < 32) return false;
    // Quick character sanity check
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '+' || c == '/' || c == '=' || c == '-' || c == '_' || std::isspace(c)) continue;
        return false;
    }
    // Normalize URL-safe base64 if present
    std::string norm = s;
    for (char& c : norm) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }

    DWORD binLen = 0;
    if (!CryptStringToBinaryA(norm.c_str(), (DWORD)norm.size(), CRYPT_STRING_BASE64, nullptr, &binLen, nullptr, nullptr) || binLen == 0) {
        return false;
    }
    out.resize(binLen);
    if (!CryptStringToBinaryA(norm.c_str(), (DWORD)norm.size(), CRYPT_STRING_BASE64, out.data(), &binLen, nullptr, nullptr)) {
        out.clear();
        return false;
    }
    out.resize(binLen);
    return true;
}

bool SendGenericHttpRequest(
    const std::wstring& method,
    const std::wstring& fullUrl,
    const std::wstring& headers,
    const std::string* body,
    DWORD& statusCodeOut,
    std::wstring& contentTypeOut,
    std::vector<uint8_t>& responseOut,
    std::wstring& errorOut) {

    statusCodeOut = 0;
    contentTypeOut.clear();
    responseOut.clear();

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512] = {};
    wchar_t pathBuf[2048] = {};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = 512;
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = 2048;

    if (!WinHttpCrackUrl(fullUrl.c_str(), (DWORD)fullUrl.size(), 0, &uc)) {
        errorOut = L"无效的接口 URL：" + fullUrl;
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        errorOut = L"仅支持 http:// 或 https:// 协议的接口 URL";
        return false;
    }

    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (path.empty()) path = L"/";

    bool isLocalHost = (_wcsicmp(host.c_str(), L"127.0.0.1") == 0 ||
                        _wcsicmp(host.c_str(), L"localhost") == 0 ||
                        _wcsicmp(host.c_str(), L"::1") == 0);

    DWORD proxyType = isLocalHost ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    WinHttpHandle session(WinHttpOpen(L"GameVoiceTts/2.1", proxyType, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session && proxyType == WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY) {
        session.h = WinHttpOpen(L"GameVoiceTts/2.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        errorOut = L"初始化 WinHTTP 会话失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    WinHttpSetTimeouts(session, 10000, 10000, 15000, 60000);

    WinHttpHandle connect(WinHttpConnect(session, host.c_str(), uc.nPort, 0));
    if (!connect) {
        errorOut = L"无法连接服务器 " + host + L" (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(
        connect, method.c_str(), path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
    if (!request) {
        errorOut = L"创建 HTTP 请求失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    LPCWSTR hdrPtr = headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str();
    DWORD hdrLen = headers.empty() ? 0 : (DWORD)headers.size();
    LPVOID bodyPtr = (body && !body->empty()) ? (LPVOID)body->data() : WINHTTP_NO_REQUEST_DATA;
    DWORD bodyLen = body ? (DWORD)body->size() : 0;

    if (!WinHttpSendRequest(request, hdrPtr, hdrLen, bodyPtr, bodyLen, bodyLen, 0)) {
        errorOut = L"发送 HTTP 请求失败，请检查 URL/网络/代理 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        errorOut = L"等待 TTS 服务器响应超时或连接中断 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    DWORD statusSize = sizeof(statusCodeOut);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &statusCodeOut, &statusSize, WINHTTP_NO_HEADER_INDEX);

    wchar_t ctBuf[256] = {};
    DWORD ctSize = sizeof(ctBuf);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE,
            WINHTTP_HEADER_NAME_BY_INDEX, ctBuf, &ctSize, WINHTTP_NO_HEADER_INDEX)) {
        contentTypeOut = ctBuf;
    }

    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail) || avail == 0) break;
        size_t oldSz = responseOut.size();
        responseOut.resize(oldSz + avail);
        DWORD read = 0;
        if (!WinHttpReadData(request, responseOut.data() + oldSz, avail, &read)) {
            responseOut.resize(oldSz);
            break;
        }
        responseOut.resize(oldSz + read);
    }

    return true;
}

const JsonValue* LookupJsonDotPath(const JsonValue& root, const std::string& path) {
    const JsonValue* cur = &root;
    size_t start = 0;
    while (start < path.size()) {
        size_t dot = path.find('.', start);
        std::string seg = (dot == std::string::npos) ? path.substr(start) : path.substr(start, dot - start);
        if (cur->type == JsonValue::Object) {
            cur = cur->Get(seg);
        } else if (cur->type == JsonValue::Array) {
            char* endp = nullptr;
            unsigned long idx = std::strtoul(seg.c_str(), &endp, 10);
            if (!endp || *endp != '\0' || idx >= cur->arrVal.size()) return nullptr;
            cur = &cur->arrVal[idx];
        } else {
            return nullptr;
        }
        if (!cur) return nullptr;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return cur;
}

bool TryExtractAudioFromJsonString(
    const std::string& val,
    bool keySuggestsUrl,
    bool allowUrlDownload,
    std::vector<uint8_t>& audioOut,
    std::wstring& detectedFormatOut) {

    if (val.size() < 12) return false;

    // 1. Data URI: data:audio/...;base64,<payload>
    if (val.rfind("data:audio/", 0) == 0 || val.rfind("data:application/octet-stream", 0) == 0) {
        size_t comma = val.find(',');
        if (comma != std::string::npos && comma + 1 < val.size()) {
            std::vector<uint8_t> decoded;
            if (TryDecodeBase64(val.substr(comma + 1), decoded) && decoded.size() >= 16) {
                std::wstring fmt;
                LooksLikeAudioBytes(decoded, &fmt);
                audioOut = std::move(decoded);
                detectedFormatOut = L"JSON DataURI -> " + (fmt.empty() ? L"Audio" : fmt);
                return true;
            }
        }
    }

    // 2. HTTP(S) Audio URL
    if (allowUrlDownload && (val.rfind("http://", 0) == 0 || val.rfind("https://", 0) == 0)) {
        std::string lower = ToLowerAscii(val);
        bool looksAudioUrl = keySuggestsUrl ||
            lower.find(".wav") != std::string::npos ||
            lower.find(".mp3") != std::string::npos ||
            lower.find(".ogg") != std::string::npos ||
            lower.find(".flac") != std::string::npos ||
            lower.find(".m4a") != std::string::npos ||
            lower.find(".aac") != std::string::npos ||
            lower.find("audio") != std::string::npos;
        if (looksAudioUrl) {
            DWORD dlStatus = 0;
            std::wstring dlCt;
            std::vector<uint8_t> dlBytes;
            std::wstring dlErr;
            if (SendGenericHttpRequest(L"GET", Utf8ToWide(val), L"", nullptr, dlStatus, dlCt, dlBytes, dlErr) &&
                dlStatus >= 200 && dlStatus < 300) {
                std::wstring fmt;
                if (LooksLikeAudioBytes(dlBytes, &fmt) || ToLowerWide(dlCt).find(L"audio/") != std::wstring::npos) {
                    audioOut = std::move(dlBytes);
                    detectedFormatOut = L"JSON URL -> " + (fmt.empty() ? L"Audio" : fmt);
                    return true;
                }
            }
        }
    }

    // 3. Hex-encoded audio (must check BEFORE Base64 since hex chars are a subset of Base64!)
    {
        std::vector<uint8_t> decoded;
        std::wstring fmt;
        if (TryDecodeHex(val, decoded) && LooksLikeAudioBytes(decoded, &fmt)) {
            audioOut = std::move(decoded);
            detectedFormatOut = L"JSON Hex -> " + fmt;
            return true;
        }
    }

    // 4. Base64-encoded audio
    {
        std::vector<uint8_t> decoded;
        std::wstring fmt;
        if (TryDecodeBase64(val, decoded) && LooksLikeAudioBytes(decoded, &fmt)) {
            audioOut = std::move(decoded);
            detectedFormatOut = L"JSON Base64 -> " + fmt;
            return true;
        }
    }

    return false;
}

bool IsPriorityAudioKey(const std::string& key) {
    std::string k = ToLowerAscii(key);
    static const char* kNames[] = {
        "audio", "audio_base64", "audiocontent", "audio_content", "audio_data",
        "audio_url", "audiourl", "voice_url", "speech", "mp3", "wav", "url",
        "data", "result", "output", "file_url"
    };
    for (const auto* n : kNames) {
        if (k == n) return true;
    }
    return k.find("audio") != std::string::npos || k.find("voice") != std::string::npos;
}

bool SearchJsonForAudio(
    const JsonValue& node,
    const std::string& currentKey,
    bool priorityOnly,
    bool allowUrlDownload,
    std::vector<uint8_t>& audioOut,
    std::wstring& detectedFormatOut) {

    if (node.type == JsonValue::String) {
        if (priorityOnly && !IsPriorityAudioKey(currentKey)) return false;
        std::string lk = ToLowerAscii(currentKey);
        bool keySuggestsUrl = (lk.find("url") != std::string::npos || lk.find("link") != std::string::npos || lk.find("audio") != std::string::npos);
        return TryExtractAudioFromJsonString(node.strVal, keySuggestsUrl, allowUrlDownload, audioOut, detectedFormatOut);
    }
    if (node.type == JsonValue::Object) {
        // First visit priority keys
        for (const auto& kv : node.objVal) {
            if (IsPriorityAudioKey(kv.first)) {
                if (SearchJsonForAudio(kv.second, kv.first, priorityOnly, allowUrlDownload, audioOut, detectedFormatOut)) {
                    return true;
                }
            }
        }
        // Then recurse into nested objects/arrays (and non-priority strings if !priorityOnly)
        for (const auto& kv : node.objVal) {
            if (!IsPriorityAudioKey(kv.first)) {
                if (SearchJsonForAudio(kv.second, kv.first, priorityOnly, allowUrlDownload, audioOut, detectedFormatOut)) {
                    return true;
                }
            }
        }
    } else if (node.type == JsonValue::Array) {
        for (const auto& item : node.arrVal) {
            if (SearchJsonForAudio(item, currentKey, priorityOnly, allowUrlDownload, audioOut, detectedFormatOut)) {
                return true;
            }
        }
    }
    return false;
}

std::string ExtractJsonErrorMessage(const JsonValue& root) {
    static const char* kErrPaths[] = {
        "error.message", "message", "msg", "detail", "error", "base_resp.status_msg", "status_msg"
    };
    for (const auto* p : kErrPaths) {
        const auto* v = LookupJsonDotPath(root, p);
        if (v && v->type == JsonValue::String && !v->strVal.empty()) {
            return v->strVal.substr(0, 220);
        }
    }
    return {};
}

std::wstring NormalizeCustomHeaders(const std::wstring& rawHeaders) {
    std::wstring out;
    size_t pos = 0;
    while (pos < rawHeaders.size()) {
        size_t eol = rawHeaders.find_first_of(L"\r\n", pos);
        std::wstring line = (eol == std::wstring::npos) ? rawHeaders.substr(pos) : rawHeaders.substr(pos, eol - pos);
        line = TrimWide(line);
        if (!line.empty() && line.find(L':') != std::wstring::npos) {
            out += line + L"\r\n";
        }
        if (eol == std::wstring::npos) break;
        pos = eol + 1;
    }
    return out;
}

}  // namespace

bool ExtractAudioFromResponsePayload(
    const std::vector<uint8_t>& rawBody,
    const std::wstring& contentType,
    const std::wstring& responsePathHint,
    std::vector<uint8_t>& audioOut,
    std::wstring& detectedFormatOut,
    std::wstring& errorOut,
    bool allowUrlDownload) {

    audioOut.clear();
    detectedFormatOut.clear();

    if (rawBody.empty()) {
        errorOut = L"接口返回了空内容";
        return false;
    }

    // 1. Direct binary audio by magic bytes
    std::wstring magicFmt;
    if (LooksLikeAudioBytes(rawBody, &magicFmt)) {
        audioOut = rawBody;
        detectedFormatOut = L"Binary " + magicFmt;
        return true;
    }

    // 2. Direct binary audio by Content-Type (when not JSON/text)
    std::wstring lowerCt = ToLowerWide(contentType);
    size_t firstNonWs = 0;
    while (firstNonWs < rawBody.size() && std::isspace(rawBody[firstNonWs])) ++firstNonWs;
    bool looksJson = (firstNonWs < rawBody.size() && (rawBody[firstNonWs] == '{' || rawBody[firstNonWs] == '['));

    if (!looksJson && (lowerCt.find(L"audio/") != std::wstring::npos || lowerCt.find(L"application/octet-stream") != std::wstring::npos)) {
        audioOut = rawBody;
        detectedFormatOut = L"Binary (" + contentType + L")";
        return true;
    }

    // 3. JSON auto-detection (DataURI / URL / Hex / Base64)
    if (looksJson || lowerCt.find(L"json") != std::wstring::npos) {
        std::string jsonStr((const char*)rawBody.data(), rawBody.size());
        JsonValue root;
        JsonParser parser(jsonStr);
        if (!parser.Parse(root)) {
            errorOut = L"接口返回疑似 JSON 但解析失败：" + Utf8ToWide(jsonStr.substr(0, 180));
            return false;
        }

        // Optional explicit dot-path override
        std::wstring trimmedHint = TrimWide(responsePathHint);
        if (!trimmedHint.empty()) {
            const JsonValue* target = LookupJsonDotPath(root, WideToUtf8(trimmedHint));
            if (target && target->type == JsonValue::String) {
                if (TryExtractAudioFromJsonString(target->strVal, true, allowUrlDownload, audioOut, detectedFormatOut)) {
                    return true;
                }
            }
            errorOut = L"未能在指定字段「" + trimmedHint + L"」中提取到有效音频";
            return false;
        }

        // Pass 1: priority audio keys
        if (SearchJsonForAudio(root, "", true, allowUrlDownload, audioOut, detectedFormatOut)) {
            return true;
        }
        // Pass 2: deep fallback across all string fields
        if (SearchJsonForAudio(root, "", false, allowUrlDownload, audioOut, detectedFormatOut)) {
            return true;
        }

        std::string apiErr = ExtractJsonErrorMessage(root);
        if (!apiErr.empty()) {
            errorOut = L"接口返回错误 JSON：" + Utf8ToWide(apiErr);
        } else {
            errorOut = L"未在返回的 JSON 中检测到音频数据（Base64/Hex/URL）：" + Utf8ToWide(jsonStr.substr(0, 180));
        }
        return false;
    }

    std::string preview((const char*)rawBody.data(), std::min<size_t>(rawBody.size(), 180));
    errorOut = L"未识别的返回格式 (" + contentType + L")：" + Utf8ToWide(preview);
    return false;
}

bool SynthesizeCustomHttpAudio(
    const std::wstring& apiKey,
    const HttpProfile& profile,
    double speed,
    const std::wstring& text,
    std::vector<uint8_t>& audioOut,
    std::wstring& errorOut) {

    std::wstring urlTmpl = TrimWide(profile.url);
    if (urlTmpl.empty()) {
        errorOut = L"请先在设置中填写 TTS 接口 URL";
        return false;
    }

    char speedBuf[32];
    std::snprintf(speedBuf, sizeof(speedBuf), "%.2f", std::clamp(speed, 0.5, 2.0));
    std::string speedStr = speedBuf;

    std::string textUtf8 = WideToUtf8(text);
    std::string keyUtf8 = WideToUtf8(apiKey);
    std::string modelUtf8 = WideToUtf8(profile.model);
    std::string voiceUtf8 = WideToUtf8(profile.voice);

    // 1. Expand URL template (URL-encoded for text/voice/model)
    std::string urlUtf8 = WideToUtf8(urlTmpl);
    urlUtf8 = ReplaceAll(urlUtf8, "{{text}}", UrlEncode(textUtf8));
    urlUtf8 = ReplaceAll(urlUtf8, "{{text_raw}}", UrlEncode(textUtf8));
    urlUtf8 = ReplaceAll(urlUtf8, "{{voice}}", UrlEncode(voiceUtf8));
    urlUtf8 = ReplaceAll(urlUtf8, "{{model}}", UrlEncode(modelUtf8));
    urlUtf8 = ReplaceAll(urlUtf8, "{{speed}}", speedStr);
    urlUtf8 = ReplaceAll(urlUtf8, "{{api_key}}", UrlEncode(keyUtf8));
    std::wstring finalUrl = Utf8ToWide(urlUtf8);

    // 2. Expand Headers template
    std::string hdrUtf8 = WideToUtf8(profile.headers);
    hdrUtf8 = ReplaceAll(hdrUtf8, "{{api_key}}", keyUtf8);
    hdrUtf8 = ReplaceAll(hdrUtf8, "{{model}}", modelUtf8);
    hdrUtf8 = ReplaceAll(hdrUtf8, "{{voice}}", voiceUtf8);
    hdrUtf8 = ReplaceAll(hdrUtf8, "{{speed}}", speedStr);
    std::wstring finalHeaders = NormalizeCustomHeaders(Utf8ToWide(hdrUtf8));

    // 3. Expand Body template (JSON-escaped for {{text}}, {{voice}}, {{model}}, {{api_key}})
    std::wstring method = profile.method == L"GET" ? L"GET" : L"POST";
    std::string bodyUtf8;
    const std::string* bodyPtr = nullptr;
    if (method != L"GET") {
        bodyUtf8 = WideToUtf8(profile.bodyTemplate);
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{text}}", JsonEscape(textUtf8));
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{text_raw}}", textUtf8);
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{voice}}", JsonEscape(voiceUtf8));
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{model}}", JsonEscape(modelUtf8));
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{api_key}}", JsonEscape(keyUtf8));
        bodyUtf8 = ReplaceAll(bodyUtf8, "{{speed}}", speedStr);
        bodyPtr = &bodyUtf8;
    }

    DWORD status = 0;
    std::wstring contentType;
    std::vector<uint8_t> rawResp;
    if (!SendGenericHttpRequest(method, finalUrl, finalHeaders, bodyPtr, status, contentType, rawResp, errorOut)) {
        return false;
    }

    if (status < 200 || status >= 300) {
        std::string errBody((const char*)rawResp.data(), std::min<size_t>(rawResp.size(), 260));
        errorOut = L"TTS HTTP " + std::to_wstring(status) + L": " + Utf8ToWide(errBody);
        return false;
    }

    std::wstring detectedFmt;
    return ExtractAudioFromResponsePayload(rawResp, contentType, profile.responsePath, audioOut, detectedFmt, errorOut, true);
}

}  // namespace gvt
