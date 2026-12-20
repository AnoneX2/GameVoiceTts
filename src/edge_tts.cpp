#include "edge_tts.h"
#include "json_mini.h"

#include <wincrypt.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace gvt {

namespace {

constexpr const char* kTrustedClientToken = "6A5AA1D4EAFF4E9FB37E23D68491D6F4";
constexpr const wchar_t* kChromiumMajor = L"143";
constexpr const wchar_t* kSecMsGecVersion = L"2-143.0.3650.75";
constexpr double kWinEpochSeconds = 11644473600.0;

std::atomic<double> g_clockSkewSeconds{ 0.0 };

// Exact Sec-MS-GEC v2 implementation matching rany2/edge-tts drm.py
constexpr std::array<uint32_t, 8> kSha256Initial = {
    0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
    0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u
};
constexpr std::array<uint32_t, 8> kSha256State = {
    0xFD9FBEA2u, 0x91243CE7u, 0xBE499094u, 0xCD2E1E0Au,
    0x6C006F49u, 0x04BD35ABu, 0xFEB0A7E4u, 0x03EFFBD2u
};
constexpr std::array<uint32_t, 14> kSha256Schedule = {
    0xEB24BF9Eu, 0x1558691Fu, 0xA0C09EE2u, 0x0CFA32BAu,
    0xA622EE8Cu, 0xD1DD9491u, 0xC0DD25A0u, 0xF9E70AB6u,
    0xF0C31573u, 0x7058CE4Eu, 0x7188E606u, 0x00E5AB33u,
    0xD258B060u, 0x72766564u
};
constexpr std::array<uint32_t, 64> kSha256RoundConstants = {
    0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u, 0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u,
    0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u, 0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u,
    0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu, 0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
    0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u, 0xC6E00BF3u, 0xD5A79147u, 0x06CA6351u, 0x14292967u,
    0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u, 0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
    0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u, 0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
    0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u, 0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u,
    0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u, 0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u
};
constexpr uint32_t kSha256Adjustment = 0xC9DC06A7u;
constexpr uint32_t kSha256Sigma0Adj = 0x059C0B80u;
constexpr uint32_t kSha256Sigma1Adj = 0x000B92C0u;

struct Cs64Coeff { uint32_t coeff; uint32_t offset; };
constexpr std::array<Cs64Coeff, 14> kCs64Coeffs = {{
    {0xE82E91B1u, 0xB32700D0u}, {0x44DE24C6u, 0x88DFF51Du},
    {0x3BEB65BCu, 0x29514038u}, {0xC89C5933u, 0xB328CBDFu},
    {0x8D1EC211u, 0xD405B4D5u}, {0x314EF5D5u, 0x26E55F3Cu},
    {0xE92491B1u, 0x607801C6u}, {0xF0A5B9D5u, 0x82B2C1FBu},
    {0x06064CF3u, 0xFA51A3DAu}, {0xDA79FA60u, 0x207CC464u},
    {0xBED20560u, 0x3C3C74F3u}, {0x89F9C9F8u, 0xD2D14B61u},
    {0x35FA38C6u, 0xBB04A2C1u}, {0xCB49E3C6u, 0xC5626167u}
}};
constexpr uint32_t kCs64Factor = 0x82893933u;
constexpr uint32_t kCs64Adj0 = 0xF2F90B1Au;
constexpr uint32_t kCs64Adj1 = 0x0B1A0000u;

inline uint32_t RotR32(uint32_t v, unsigned n) { return (v >> n) | (v << (32u - n)); }
inline uint32_t Rol16(uint32_t v) { return (v << 16) | (v >> 16); }
inline uint32_t Sigma0(uint32_t v) { return RotR32(v, 7) ^ RotR32(v, 18) ^ (v >> 3); }
inline uint32_t Sigma1(uint32_t v) { return RotR32(v, 17) ^ RotR32(v, 19) ^ (v >> 10); }

void ExpandSha256Schedule(uint32_t w[64], int firstWord) {
    for (int i = firstWord; i < 64; ++i) {
        w[i] = Sigma1(w[i - 2]) + w[i - 7] + Sigma0(w[i - 15]) + w[i - 16];
    }
}

std::array<uint32_t, 8> Sha256Rounds(std::array<uint32_t, 8> st, const uint32_t w[64], int firstRound) {
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = firstRound; i < 64; ++i) {
        uint32_t k = (firstRound == 14 && i == 14) ? kSha256Adjustment : kSha256RoundConstants[i];
        uint32_t s1 = RotR32(e, 6) ^ RotR32(e, 11) ^ RotR32(e, 25);
        uint32_t ch = (g ^ (e & (f ^ g)));
        uint32_t t1 = h + s1 + ch + k + w[i];
        uint32_t s0 = RotR32(a, 2) ^ RotR32(a, 13) ^ RotR32(a, 22);
        uint32_t maj = (a & b) | (c & (a | b));
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    return { a, b, c, d, e, f, g, h };
}

std::array<uint8_t, 32> TokenSha256Digest(const std::string& data) {
    uint32_t w[64] = {};
    w[14] = ((uint32_t)(uint8_t)data[0] << 16) | ((uint32_t)(uint8_t)data[1] << 8) | (uint32_t)(uint8_t)data[2];
    w[15] = ((uint32_t)(uint8_t)data[3] << 24) | ((uint32_t)(uint8_t)data[4] << 16) |
            ((uint32_t)(uint8_t)data[5] << 8)  | (uint32_t)(uint8_t)data[6];

    for (int i = 16; i < 30; ++i) {
        uint32_t val = kSha256Schedule[i - 16];
        if (i - 2 >= 14) {
            val += (i == 16) ? (Sigma1(w[i - 2]) ^ kSha256Sigma1Adj) : Sigma1(w[i - 2]);
        }
        if (i - 7 >= 14) val += w[i - 7];
        if (i - 15 >= 14) {
            val += (i == 29) ? (Sigma0(w[i - 15]) ^ kSha256Sigma0Adj) : Sigma0(w[i - 15]);
        }
        w[i] = val;
    }
    w[30] = Sigma1(w[28]) + w[23] + Sigma0(w[15]) + w[14] + kSha256Adjustment - kSha256RoundConstants[14];
    ExpandSha256Schedule(w, 31);

    auto working = Sha256Rounds(kSha256State, w, 14);
    std::array<uint32_t, 8> state{};
    for (int i = 0; i < 8; ++i) state[i] = kSha256Initial[i] + working[i];

    // Remaining message starting at data[7:] with total logical length = 57 + data.size()
    uint64_t totalLen = 57ULL + data.size();
    std::vector<uint8_t> padded(data.begin() + 7, data.end());
    padded.push_back(0x80);
    while ((padded.size() + 8) % 64 != 0) padded.push_back(0x00);
    uint64_t bitLen = totalLen * 8ULL;
    for (int i = 7; i >= 0; --i) padded.push_back((uint8_t)((bitLen >> (i * 8)) & 0xFF));

    for (size_t off = 0; off < padded.size(); off += 64) {
        uint32_t bw[64] = {};
        for (int i = 0; i < 16; ++i) {
            size_t p = off + (size_t)i * 4;
            bw[i] = ((uint32_t)padded[p] << 24) | ((uint32_t)padded[p + 1] << 16) |
                    ((uint32_t)padded[p + 2] << 8) | (uint32_t)padded[p + 3];
        }
        ExpandSha256Schedule(bw, 16);
        auto blk = Sha256Rounds(state, bw, 0);
        for (int i = 0; i < 8; ++i) state[i] += blk[i];
    }

    std::array<uint8_t, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4 + 0] = (uint8_t)(state[i] >> 24);
        digest[i * 4 + 1] = (uint8_t)(state[i] >> 16);
        digest[i * 4 + 2] = (uint8_t)(state[i] >> 8);
        digest[i * 4 + 3] = (uint8_t)(state[i]);
    }
    return digest;
}

std::pair<uint32_t, uint32_t> TokenCs64Digest(const std::string& data, const std::array<uint8_t, 32>& digest) {
    auto rdLe32 = [](const uint8_t* p) -> uint32_t {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    };
    uint32_t keyA = rdLe32(&digest[0]) | 1u;
    uint32_t keyB = rdLe32(&digest[4]) | 1u;
    uint32_t factors[2] = { keyA * kCs64Factor, keyB * kCs64Factor };

    std::vector<uint32_t> terms;
    std::vector<uint32_t> offsets;
    for (size_t i = 0; i < kCs64Coeffs.size(); ++i) {
        terms.push_back(kCs64Coeffs[i].coeff * factors[i % 2]);
        offsets.push_back(kCs64Coeffs[i].offset);
    }

    std::vector<uint8_t> prefixed;
    prefixed.reserve(data.size() + 8);
    prefixed.push_back(0x00);
    prefixed.insert(prefixed.end(), data.begin(), data.end());
    while (prefixed.size() % 4 != 0) prefixed.push_back(0x00);

    std::vector<uint32_t> words;
    for (size_t i = 0; i < prefixed.size(); i += 4) words.push_back(rdLe32(&prefixed[i]));
    if (words.size() % 2 != 0) words.push_back(0u);

    for (size_t i = 0; i < words.size(); ++i) {
        uint32_t w = words[i];
        uint32_t term = w * ((i % 2 == 0) ? keyA : keyB);
        uint32_t off = Rol16(w) * ((i % 2 == 0) ? 0xEF0569FBu : 0xC31713DBu);
        if (i == 0) {
            term += kCs64Adj0 * factors[0];
            off += kCs64Adj1;
        }
        terms.push_back(term);
        offsets.push_back(off);
    }

    uint32_t swapAcc = 0, swapLast = 0, st = 0, acc = 0;
    for (size_t i = 0; i < terms.size(); i += 2) {
        uint32_t x = terms[i], y = terms[i + 1];
        uint32_t t = Rol16(offsets[i] + x);
        uint32_t q = t * 0x76F50F34u;
        swapAcc += Rol16(q) * 0xC3EFEA97u + q;

        t = Rol16(offsets[i + 1] + y);
        q = t * 0x1881CE3Cu;
        swapLast = Rol16(q) * 0x35BD1EC9u + q;
        swapAcc += swapLast;

        st = st * keyA + x;
        st = Rol16(st) * 0xCF98B111u;
        st = Rol16(st) * 0x87085B9Fu;
        st = Rol16(st) * 0x12CEB96Du;
        st = Rol16(st) * 0x257E1D83u;
        acc += st;

        t = st * keyB + y;
        t = Rol16(t) * 0xA27416F5u;
        t = Rol16(t) * 0xD38396FFu;
        st = Rol16(Rol16(t) * 0x7C932B89u) * 0xBFA49F69u;
        acc += st;
    }
    return { swapLast ^ st, swapAcc ^ acc };
}

std::string BytesToUpperHex(const uint8_t* p, size_t n) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(kHex[p[i] >> 4]);
        out.push_back(kHex[p[i] & 0x0F]);
    }
    return out;
}

double GetUnixTimestampUtc() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    double secsSince1601 = (double)ui.QuadPart / 10000000.0;
    return (secsSince1601 - kWinEpochSeconds) + g_clockSkewSeconds.load();
}

std::string GenerateSecMsGecV2() {
    double ticks = GetUnixTimestampUtc();
    ticks += kWinEpochSeconds;
    ticks -= std::fmod(ticks, 300.0);
    if (ticks < 0.0) ticks = 0.0;
    uint64_t ticks100ns = (uint64_t)std::llround(ticks) * 10000000ULL;

    char buf[128];
    std::snprintf(buf, sizeof(buf), "%llu%s", (unsigned long long)ticks100ns, kTrustedClientToken);
    std::string input(buf);

    auto sha = TokenSha256Digest(input);
    auto cs = TokenCs64Digest(input, sha);
    uint8_t csBytes[8] = {
        (uint8_t)(cs.first & 0xFF), (uint8_t)((cs.first >> 8) & 0xFF),
        (uint8_t)((cs.first >> 16) & 0xFF), (uint8_t)((cs.first >> 24) & 0xFF),
        (uint8_t)(cs.second & 0xFF), (uint8_t)((cs.second >> 8) & 0xFF),
        (uint8_t)((cs.second >> 16) & 0xFF), (uint8_t)((cs.second >> 24) & 0xFF),
    };
    return BytesToUpperHex(csBytes, 8) + "-" + BytesToUpperHex(sha.data(), 32);
}

std::string RandomHex32(bool upper) {
    uint8_t rnd[16]{};
    HCRYPTPROV prov = 0;
    if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        CryptGenRandom(prov, sizeof(rnd), rnd);
        CryptReleaseContext(prov, 0);
    } else {
        uint64_t t = GetTickCount64();
        std::memcpy(rnd, &t, 8);
        std::memcpy(rnd + 8, &t, 8);
    }
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string s;
    s.reserve(32);
    for (uint8_t b : rnd) {
        s.push_back(hex[b >> 4]);
        s.push_back(hex[b & 0x0F]);
    }
    return s;
}

std::string FormatJsUtcTimestamp() {
    static const char* kDays[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char* kMons[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    double u = GetUnixTimestampUtc();
    uint64_t ticks = (uint64_t)((u + kWinEpochSeconds) * 10000000.0);
    FILETIME ft{ (DWORD)(ticks & 0xFFFFFFFFULL), (DWORD)(ticks >> 32) };
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s %s %02u %04u %02u:%02u:%02u GMT+0000 (Coordinated Universal Time)",
        kDays[st.wDayOfWeek % 7], kMons[(st.wMonth - 1) % 12],
        st.wDay, st.wYear, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::string XmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') continue;
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back((char)c); break;
        }
    }
    return out;
}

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

bool TryAdjustClockSkewFromDateHeader(HINTERNET request) {
    wchar_t dateBuf[128] = {};
    DWORD dateLen = sizeof(dateBuf);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_DATE, WINHTTP_HEADER_NAME_BY_INDEX, dateBuf, &dateLen, WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    SYSTEMTIME st{};
    if (!WinHttpTimeToSystemTime(dateBuf, &st)) return false;
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    double serverUnix = ((double)ui.QuadPart / 10000000.0) - kWinEpochSeconds;
    double clientUnix = GetUnixTimestampUtc();
    g_clockSkewSeconds.store(g_clockSkewSeconds.load() + (serverUnix - clientUnix));
    return true;
}

bool RunEdgeTtsAttempt(
    const std::wstring& voiceName,
    double speed,
    int pitchHz,
    int volumePct,
    const std::wstring& text,
    std::vector<uint8_t>& mp3Out,
    bool& shouldRetryClockSkew,
    std::wstring& errorOut) {

    shouldRetryClockSkew = false;
    mp3Out.clear();

    WinHttpHandle session(WinHttpOpen(
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Safari/537.36 Edg/143.0.0.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        session.h = WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        errorOut = L"Edge TTS 初始化网络失败";
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);

    WinHttpHandle connect(WinHttpConnect(session, L"speech.platform.bing.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) {
        errorOut = L"连接微软 Edge TTS 服务器失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    std::string connId = RandomHex32(false);
    std::string secMsGec = GenerateSecMsGecV2();
    std::wstring path = L"/consumer/speech/synthesize/readaloud/edge/v1?TrustedClientToken=" +
        Utf8ToWide(kTrustedClientToken) +
        L"&ConnectionId=" + Utf8ToWide(connId) +
        L"&Sec-MS-GEC=" + Utf8ToWide(secMsGec) +
        L"&Sec-MS-GEC-Version=" + kSecMsGecVersion;

    WinHttpHandle req(WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req) {
        errorOut = L"创建 Edge TTS WebSocket 请求失败";
        return false;
    }

    if (!WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        errorOut = L"启用 WinHTTP WebSocket 升级失败";
        return false;
    }

    std::wstring muid = Utf8ToWide(RandomHex32(true));
    std::wstring headers =
        L"Pragma: no-cache\r\n"
        L"Cache-Control: no-cache\r\n"
        L"Origin: chrome-extension://jdiccldimpdaibmpdkjnbmckianbfold\r\n"
        L"Accept-Language: zh-CN,zh;q=0.9,en-US;q=0.8,en;q=0.7\r\n"
        L"Cookie: muid=" + muid + L";\r\n";

    if (!WinHttpSendRequest(req, headers.c_str(), (DWORD)headers.size(), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        errorOut = L"Edge TTS 握手失败，请检查网络或代理 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);

    if (status == 403) {
        if (TryAdjustClockSkewFromDateHeader(req)) {
            shouldRetryClockSkew = true;
        }
        errorOut = L"微软 Edge TTS 拒绝连接 (HTTP 403，系统时间偏差或令牌版本更新)";
        return false;
    }
    if (status != 101) {
        errorOut = L"微软 Edge TTS WebSocket 升级失败 (HTTP " + std::to_wstring(status) + L")";
        return false;
    }

    WinHttpHandle ws(WinHttpWebSocketCompleteUpgrade(req, 0));
    if (!ws) {
        errorOut = L"完成 Edge TTS WebSocket 升级失败 (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    // 1. Send speech.config frame
    std::string ts = FormatJsUtcTimestamp();
    std::string cfgMsg =
        "X-Timestamp:" + ts + "\r\n"
        "Content-Type:application/json; charset=utf-8\r\n"
        "Path:speech.config\r\n\r\n"
        "{\"context\":{\"synthesis\":{\"audio\":{\"metadataoptions\":{"
        "\"sentenceBoundaryEnabled\":\"false\",\"wordBoundaryEnabled\":\"false\""
        "},\"outputFormat\":\"audio-24khz-48kbitrate-mono-mp3\"}}}}\r\n";

    if (WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)cfgMsg.data(), (DWORD)cfgMsg.size()) != NO_ERROR) {
        errorOut = L"发送 Edge TTS speech.config 失败";
        return false;
    }

    // 2. Send SSML frame
    int ratePct = (int)std::llround((std::clamp(speed, 0.5, 2.0) - 1.0) * 100.0);
    int pHz = std::clamp(pitchHz, -20, 20);
    int vPct = std::clamp(volumePct, -50, 50);

    char prosodyAttrs[128];
    std::snprintf(prosodyAttrs, sizeof(prosodyAttrs), "pitch='%+dHz' rate='%+d%%' volume='%+d%%'", pHz, ratePct, vPct);

    std::string voiceUtf8 = WideToUtf8(voiceName.empty() ? L"zh-CN-XiaoxiaoNeural" : voiceName);
    std::string escapedText = XmlEscape(WideToUtf8(text));
    std::string reqId = RandomHex32(false);

    std::string ssml =
        "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' xml:lang='en-US'>"
        "<voice name='" + XmlEscape(voiceUtf8) + "'>"
        "<prosody " + prosodyAttrs + ">" + escapedText + "</prosody>"
        "</voice></speak>";

    std::string ssmlMsg =
        "X-RequestId:" + reqId + "\r\n"
        "Content-Type:application/ssml+xml\r\n"
        "X-Timestamp:" + ts + "Z\r\n"
        "Path:ssml\r\n\r\n" + ssml;

    if (WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)ssmlMsg.data(), (DWORD)ssmlMsg.size()) != NO_ERROR) {
        errorOut = L"发送 Edge TTS 文本请求失败";
        return false;
    }

    // 3. Receive audio chunks until turn.end or close
    std::vector<uint8_t> frameBuf;
    std::vector<uint8_t> chunk(16384);
    bool done = false;

    while (!done) {
        DWORD bytesRead = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE bufType = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
        DWORD err = WinHttpWebSocketReceive(ws, chunk.data(), (DWORD)chunk.size(), &bytesRead, &bufType);
        if (err != NO_ERROR) break;

        if (bufType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;

        frameBuf.insert(frameBuf.end(), chunk.begin(), chunk.begin() + bytesRead);

        if (bufType == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
            bufType == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            continue;
        }

        if (bufType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            std::string msg((const char*)frameBuf.data(), frameBuf.size());
            if (msg.find("Path:turn.end") != std::string::npos) {
                done = true;
            }
        } else if (bufType == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            if (frameBuf.size() >= 2) {
                uint16_t hdrLen = (uint16_t)(((uint16_t)frameBuf[0] << 8) | frameBuf[1]);
                if (2u + hdrLen < frameBuf.size()) {
                    std::string hdr((const char*)frameBuf.data() + 2, hdrLen);
                    if (hdr.find("Path:audio") != std::string::npos) {
                        mp3Out.insert(mp3Out.end(), frameBuf.begin() + 2 + hdrLen, frameBuf.end());
                    }
                }
            }
        }
        frameBuf.clear();
    }

    WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);

    if (mp3Out.empty()) {
        errorOut = L"微软 Edge TTS 未返回音频数据";
        return false;
    }
    return true;
}

}  // namespace

bool SynthesizeEdgeTtsMp3(
    const std::wstring& voiceName,
    double speed,
    int pitchHz,
    int volumePct,
    const std::wstring& text,
    std::vector<uint8_t>& mp3Out,
    std::wstring& errorOut) {

    bool shouldRetry = false;
    if (RunEdgeTtsAttempt(voiceName, speed, pitchHz, volumePct, text, mp3Out, shouldRetry, errorOut)) {
        return true;
    }
    if (shouldRetry) {
        bool dummy = false;
        return RunEdgeTtsAttempt(voiceName, speed, pitchHz, volumePct, text, mp3Out, dummy, errorOut);
    }
    return false;
}

}  // namespace gvt
