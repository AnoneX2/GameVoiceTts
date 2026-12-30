#include "fish_api.h"
#include "json_mini.h"

#include <winhttp.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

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

bool SendHttpsRequest(
    const wchar_t* method,
    const std::wstring& pathAndQuery,
    const std::wstring& headers,
    const std::string* body,
    DWORD& statusCodeOut,
    std::vector<uint8_t>& responseOut,
    std::wstring& errorOut) {

    statusCodeOut = 0;
    responseOut.clear();

    WinHttpHandle session(WinHttpOpen(
        L"GameVoiceTts/2.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session) {
        // Fallback if automatic proxy fails on older Windows configs
        session.h = WinHttpOpen(
            L"GameVoiceTts/2.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (!session) {
        errorOut = L"初始化网络会话失败 (WinHTTP error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    WinHttpSetTimeouts(session, 10000, 10000, 15000, 45000);

    WinHttpHandle connect(WinHttpConnect(session, L"api.fish.audio", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) {
        errorOut = L"连接 api.fish.audio 失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    WinHttpHandle request(WinHttpOpenRequest(
        connect,
        method,
        pathAndQuery.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        errorOut = L"创建 HTTPS 请求失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    LPVOID bodyPtr = body && !body->empty() ? (LPVOID)body->data() : WINHTTP_NO_REQUEST_DATA;
    DWORD bodyLen = body ? (DWORD)body->size() : 0;

    if (!WinHttpSendRequest(
            request,
            headers.c_str(),
            (DWORD)headers.size(),
            bodyPtr,
            bodyLen,
            bodyLen,
            0)) {
        errorOut = L"发送请求失败，请检查网络或代理设置 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        errorOut = L"等待 Fish Audio 响应超时或断开 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    DWORD statusSize = sizeof(statusCodeOut);
    WinHttpQueryHeaders(
        request,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCodeOut,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) break;
        if (avail == 0) break;
        size_t oldSize = responseOut.size();
        responseOut.resize(oldSize + avail);
        DWORD read = 0;
        if (!WinHttpReadData(request, responseOut.data() + oldSize, avail, &read)) {
            responseOut.resize(oldSize);
            break;
        }
        responseOut.resize(oldSize + read);
    }

    return true;
}

bool IsFreeFishModel(const std::wstring& model) {
    constexpr wchar_t kSuffix[] = L"-free";
    constexpr size_t kSuffixLen = 5;
    if (model.size() < kSuffixLen) return false;
    return _wcsicmp(model.c_str() + model.size() - kSuffixLen, kSuffix) == 0;
}

}  // namespace

bool SynthesizeFishAudioWav(
    const std::wstring& apiKey,
    const AppConfig& cfg,
    const std::wstring& text,
    std::vector<uint8_t>& wavOut,
    std::wstring& errorOut) {

    if (apiKey.empty()) {
        errorOut = L"尚未设置 Fish Audio API Key，请点右上角 ⚙ 或右键托盘打开设置";
        return false;
    }

    std::string textUtf8 = WideToUtf8(text);
    std::string latencyUtf8 = WideToUtf8(cfg.latency.empty() ? L"balanced" : cfg.latency);
    std::string refIdUtf8 = WideToUtf8(ExtractVoiceId(cfg.referenceId));
    std::wstring model = TrimWide(cfg.model);
    if (model.empty()) model = L"s2.1-pro-free";

    std::string json = "{\"text\":\"" + JsonEscape(textUtf8) +
        "\",\"format\":\"wav\",\"latency\":\"" + JsonEscape(latencyUtf8) + "\"";

    // Fish Audio free models (e.g. s3-pro-free) reject custom prosody fields
    // with HTTP 400; only send non-default speed/volume on non-free models.
    if (!IsFreeFishModel(model)) {
        double speed = std::clamp(cfg.speed, 0.5, 2.0);
        double volume = std::clamp(cfg.volume, -15.0, 15.0);
        bool sendSpeed = std::abs(speed - 1.0) >= 0.005;
        bool sendVolume = std::abs(volume) >= 0.05;
        if (sendSpeed || sendVolume) {
            std::string prosody;
            if (sendSpeed) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "\"speed\":%.2f", speed);
                prosody += buf;
            }
            if (sendVolume) {
                if (!prosody.empty()) prosody += ",";
                char buf[32];
                std::snprintf(buf, sizeof(buf), "\"volume\":%.1f", volume);
                prosody += buf;
            }
            json += ",\"prosody\":{" + prosody + "}";
        }
    }
    if (!refIdUtf8.empty()) {
        json += ",\"reference_id\":\"" + JsonEscape(refIdUtf8) + "\"";
    }
    json += "}";

    std::wstring headers =
        L"Authorization: Bearer " + apiKey + L"\r\n" +
        L"Content-Type: application/json\r\n" +
        L"model: " + model + L"\r\n";

    DWORD status = 0;
    if (!SendHttpsRequest(L"POST", L"/v1/tts", headers, &json, status, wavOut, errorOut)) {
        return false;
    }

    if (status < 200 || status >= 300) {
        std::string errBody((const char*)wavOut.data(), std::min<size_t>(wavOut.size(), 260));
        wavOut.clear();
        errorOut = L"Fish Audio HTTP " + std::to_wstring(status) + L": " + Utf8ToWide(errBody);
        return false;
    }

    if (wavOut.size() < 44) {
        errorOut = L"Fish Audio 返回了空音频";
        return false;
    }
    return true;
}

bool SearchFishAudioVoices(
    const std::wstring& apiKey,
    const std::wstring& keyword,
    const std::wstring& language,
    const std::wstring& tag,
    bool selfOnly,
    std::vector<VoiceSearchItem>& itemsOut,
    std::wstring& errorOut) {

    itemsOut.clear();
    if (apiKey.empty()) {
        errorOut = L"请先输入并保存 Fish Audio API Key 再搜索音色库";
        return false;
    }

    std::string path = "/model?page_size=25&sort_by=task_count";
    if (selfOnly) {
        path += "&self=true";
    }
    if (!language.empty()) {
        path += "&language=" + UrlEncode(WideToUtf8(language));
    }
    if (!tag.empty()) {
        path += "&tag=" + UrlEncode(WideToUtf8(tag));
    }
    std::wstring trimmedKw = TrimWide(keyword);
    if (!trimmedKw.empty()) {
        path += "&title=" + UrlEncode(WideToUtf8(trimmedKw));
    }

    std::wstring headers = L"Authorization: Bearer " + apiKey + L"\r\nAccept: application/json\r\n";
    DWORD status = 0;
    std::vector<uint8_t> resp;
    if (!SendHttpsRequest(L"GET", Utf8ToWide(path), headers, nullptr, status, resp, errorOut)) {
        return false;
    }

    std::string body((const char*)resp.data(), resp.size());
    if (status < 200 || status >= 300) {
        errorOut = L"获取音色列表失败 HTTP " + std::to_wstring(status) + L": " + Utf8ToWide(body.substr(0, 200));
        return false;
    }

    JsonValue root;
    JsonParser parser(body);
    if (!parser.Parse(root)) {
        errorOut = L"解析 Fish Audio 音色列表 JSON 失败";
        return false;
    }

    const JsonValue* items = root.Get("items");
    if (!items || items->type != JsonValue::Array) {
        errorOut = L"未返回音色列表数据";
        return false;
    }

    for (const auto& item : items->arrVal) {
        if (item.type != JsonValue::Object) continue;
        std::string id = item.GetString("_id");
        if (id.empty()) id = item.GetString("id");
        std::string title = item.GetString("title");
        if (id.empty()) continue;

        std::string tagsJoined;
        const JsonValue* tags = item.Get("tags");
        if (tags && tags->type == JsonValue::Array) {
            int added = 0;
            for (const auto& t : tags->arrVal) {
                if (t.type == JsonValue::String && !t.strVal.empty()) {
                    if (added > 0) tagsJoined += ", ";
                    tagsJoined += t.strVal;
                    if (++added >= 4) break;
                }
            }
        }

        VoiceSearchItem v;
        v.id = Utf8ToWide(id);
        v.title = title.empty() ? v.id.substr(0, 8) : Utf8ToWide(title);
        v.tagsSummary = Utf8ToWide(tagsJoined);
        itemsOut.push_back(std::move(v));
    }
    return true;
}

}  // namespace gvt
