// Official Spotify Web API (OAuth 2.0 + PKCE) read-only Liked Songs sync. See SpotifyApi.h.
#include "app/SpotifyApi.h"

#include "app/AppContext.h"
#include "app/JamCrypto.h"
#include "app/SettingsWidgets.h"
#include "app/SystemOpen.h"
#include "core/Async.h"
#include "core/Dispatcher.h"
#include "core/Http.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/SafeFile.h"
#include "core/Settings.h"
#include "core/Secret.h"
#include "core/Utf.h"
#include "ui/TextBox.h"

#include <YoutubeExplode/Common/Cancellation.hpp>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using SockLen = int;
#else
#include "app/SocketCompat_linux.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace st::app {

using json = nlohmann::json;
using ui::Button;
using ui::ButtonKind;
using CT = YoutubeExplode::CancellationToken;
using CTS = YoutubeExplode::CancellationTokenSource;

namespace {

constexpr const char* kTag = "spotify-api";
constexpr const char* kScope = "user-library-read";
constexpr const char* kAuthEndpoint = "https://accounts.spotify.com/authorize";
constexpr const char* kTokenEndpoint = "https://accounts.spotify.com/api/token";
constexpr const char* kApiBase = "https://api.spotify.com/v1";
constexpr int64_t kAutoRefreshTtl = 30 * 60;   // auto-refresh every 30 minutes while Spotify source is active
constexpr int kStartDelayMs = 15'000;          // brief delay after startup
constexpr int kConnectTimeoutSec = 180;
constexpr int kMaxPages = 200;                 // up to 10,000 liked tracks (50/page)

std::filesystem::path tokenFile() { return paths::appData() / L"spotify-api.dat"; }
std::filesystem::path cacheFile() { return paths::appData() / L"spotify-api-liked.json"; }

struct TokenData {
    std::string accessToken;
    std::string refreshToken;
    std::string clientId;
    int64_t expiresAt = 0;
    std::string accountId;
    std::string accountName;
    bool refused = false;
};

struct State {
    TokenData tokens;
    bool connecting = false;
    bool loading = false;
    int64_t updatedAt = 0;
    int64_t lastCheckAt = 0;
    Lifetime life;
    std::shared_ptr<CTS> connectCts;
    std::shared_ptr<CTS> fetchCts = std::make_shared<CTS>();
    std::function<void()> uiChanged;
};

State& g() {
    static State s;
    return s;
}

void wipeString(std::string& s) {
    if (!s.empty()) std::fill(s.begin(), s.end(), '\0');
    s.clear();
}

void notifyUi() {
    if (g().uiChanged) g().uiChanged();
}

std::string trimAscii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return std::string(s);
}

bool validClientId(const std::string& id) {
    if (id.size() != 32) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

int64_t parseIsoUtc(const std::string& iso) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) < 6) return 0;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
#ifdef _WIN32
    const time_t t = _mkgmtime(&tm);
#else
    const time_t t = timegm(&tm);
#endif
    return t > 0 ? static_cast<int64_t>(t) : 0;
}

std::string urlDecode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
            out.push_back(s[i]);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string queryParam(std::string_view query, std::string_view key) {
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string_view pair = query.substr(pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
        if (const size_t eq = pair.find('='); eq != std::string_view::npos && pair.substr(0, eq) == key)
            return urlDecode(pair.substr(eq + 1));
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return {};
}

// ---- Encrypted token persistence ------------------------------------------------------------------

void saveTokens(const TokenData& t) {
    if (t.refreshToken.empty() && t.accessToken.empty()) return;
    json j{
        {"v", 1},
        {"accessToken", t.accessToken},
        {"refreshToken", t.refreshToken},
        {"clientId", t.clientId},
        {"expiresAt", t.expiresAt},
        {"accountId", t.accountId},
        {"accountName", t.accountName},
    };
    const std::string plain = j.dump();
    auto sealed = secret::protect(plain, L"ShadeTube Spotify Web API session");
    if (!sealed) {
        ST_LOG_WARN(kTag, "could not seal Spotify tokens");
        return;
    }
    const uint64_t ticket = safefile::ticket();
    background(Priority::Low, [blob = std::move(*sealed), ticket] { safefile::write(tokenFile(), blob, {.ticket = ticket}); });
}

void loadTokens() {
    std::ifstream f(tokenFile(), std::ios::binary);
    if (!f) return;
    const std::string blob((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto plain = secret::unprotect(blob);
    if (!plain) {
        ST_LOG_WARN(kTag, "could not decrypt spotify-api.dat");
        return;
    }
    const json j = json::parse(*plain, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    TokenData t;
    t.accessToken = j.value("accessToken", std::string{});
    t.refreshToken = j.value("refreshToken", std::string{});
    t.clientId = j.value("clientId", std::string{});
    t.expiresAt = j.value("expiresAt", int64_t{0});
    t.accountId = j.value("accountId", std::string{});
    t.accountName = j.value("accountName", std::string{});
    if (!t.refreshToken.empty() || !t.accessToken.empty()) g().tokens = std::move(t);
}

void deleteTokensFile() {
    std::error_code ec;
    std::filesystem::remove(tokenFile(), ec);
    std::filesystem::remove(cacheFile(), ec);
}

// ---- Liked tracks disk cache ----------------------------------------------------------------------

void loadCache() {
    const auto loaded = safefile::readJson(cacheFile());
    if (!loaded || !loaded->is_object()) return;
    const auto& j = *loaded;
    g().updatedAt = j.value("updatedAt", int64_t{0});
    std::vector<catalog::Track> tracks;
    if (auto it = j.find("tracks"); it != j.end() && it->is_array()) {
        tracks.reserve(it->size());
        for (const auto& entry : *it) {
            auto tr = trackFromJson(entry);
            if (!tr.id.empty()) tracks.push_back(std::move(tr));
        }
    }
    if (!tracks.empty()) ctx().library.setSpotifyLiked(std::move(tracks));
}

void saveCache(std::string accountId, int64_t updatedAt, std::vector<catalog::Track> tracks) {
    const uint64_t ticket = safefile::ticket();
    background(Priority::Low, [accountId = std::move(accountId), updatedAt, tracks = std::move(tracks), ticket] {
        json arr = json::array();
        for (const auto& t : tracks) arr.push_back(toJson(t));
        json j{
            {"v", 1},
            {"accountId", accountId},
            {"updatedAt", updatedAt},
            {"tracks", std::move(arr)},
        };
        safefile::write(cacheFile(), j.dump(-1, ' ', false, json::error_handler_t::replace), {.ticket = ticket});
    });
}

// ---- Loopback HTTP callback server ----------------------------------------------------------------

struct CallbackResult {
    bool ok = false;
    std::string code;
    std::string error;
};

void sendHttpResponse(SOCKET client, int status, std::string_view message) {
    const std::string body =
        "<!doctype html><html><head><meta charset='utf-8'><title>ShadeTube</title>"
        "<style>body{font-family:system-ui,sans-serif;background:#111;color:#eee;display:flex;"
        "align-items:center;justify-content:center;height:100vh;margin:0;text-align:center}"
        ".card{padding:32px 40px;border-radius:12px;background:#1c1c1e;border:1px solid #333;max-width:420px}"
        "h2{margin:0 0 8px;font-size:20px}p{margin:0;color:#aaa;font-size:14px}</style></head>"
        "<body><div class='card'><h2>ShadeTube</h2><p>" +
        std::string(message) + "</p></div></body></html>";
    const char* reason = status == 200 ? "OK" : "Bad Request";
    const std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + reason +
                             "\r\nContent-Type: text/html; charset=utf-8\r\n"
                             "Connection: close\r\nContent-Length: " +
                             std::to_string(body.size()) + "\r\n\r\n" + body;
#ifdef _WIN32
    ::send(client, resp.data(), static_cast<int>(resp.size()), 0);
#else
    ::send(client, resp.data(), resp.size(), MSG_NOSIGNAL);
#endif
}

CallbackResult waitForOAuthCallback(const std::string& expectedState, const std::string& authUrl, const CT& ct) {
    CallbackResult res;
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        res.error = "WSAStartup failed";
        return res;
    }
    struct WsaGuard {
        ~WsaGuard() { WSACleanup(); }
    } wsaGuard;
#endif
    SOCKET srv = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) {
        res.error = "Could not create loopback socket";
        return res;
    }
    struct SockGuard {
        SOCKET s;
        ~SockGuard() {
            if (s != INVALID_SOCKET) closesocket(s);
        }
    } srvGuard{srv};

    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(spotify_api::kRedirectPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR || ::listen(srv, 4) == SOCKET_ERROR) {
        res.error = "Port 43821 is busy — close the other login window and try again.";
        return res;
    }

    // Open the authorization page in the user's browser once the listener is bound.
    Dispatcher::post([authUrl] { sysopen::url(authUrl); });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kConnectTimeoutSec);
    while (std::chrono::steady_clock::now() < deadline && !ct.isCancellationRequested()) {
        WSAPOLLFD pfd{};
        pfd.fd = srv;
        pfd.events = POLLIN;
        const int pr = WSAPoll(&pfd, 1, 250);
        if (pr <= 0 || !(pfd.revents & POLLIN)) continue;

        sockaddr_in cliAddr{};
        SockLen cliLen = sizeof(cliAddr);
        SOCKET cli = ::accept(srv, reinterpret_cast<sockaddr*>(&cliAddr), &cliLen);
        if (cli == INVALID_SOCKET) continue;
        SockGuard cliGuard{cli};

#ifdef _WIN32
        DWORD tv = 2000;
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        setTimeouts(cli, 2000, 2000);
#endif
        char buf[4096]{};
        const int n = ::recv(cli, buf, sizeof(buf) - 1, 0);
        if (n <= 0) continue;
        const std::string_view req(buf, static_cast<size_t>(n));
        const size_t lineEnd = req.find("\r\n");
        const std::string_view firstLine = req.substr(0, lineEnd);
        if (!firstLine.starts_with("GET ")) {
            sendHttpResponse(cli, 400, "Invalid request.");
            continue;
        }
        const size_t sp2 = firstLine.find(' ', 4);
        if (sp2 == std::string_view::npos) {
            sendHttpResponse(cli, 400, "Invalid request.");
            continue;
        }
        const std::string_view target = firstLine.substr(4, sp2 - 4);
        const size_t qmark = target.find('?');
        const std::string_view path = target.substr(0, qmark);
        if (path != "/callback") {
            sendHttpResponse(cli, 404, "Not found.");
            continue;
        }
        const std::string_view query = qmark == std::string_view::npos ? std::string_view{} : target.substr(qmark + 1);
        const std::string err = queryParam(query, "error");
        const std::string state = queryParam(query, "state");
        const std::string code = queryParam(query, "code");
        if (!err.empty()) {
            sendHttpResponse(cli, 400, "Spotify sign-in was cancelled. You can close this tab.");
            res.error = err;
            return res;
        }
        if (state != expectedState || code.empty()) {
            sendHttpResponse(cli, 400, "Invalid sign-in response. Please try again from ShadeTube.");
            res.error = "State mismatch";
            return res;
        }
        sendHttpResponse(cli, 200, "Spotify connected! You can close this tab and return to ShadeTube.");
        res.ok = true;
        res.code = code;
        return res;
    }

    res.error = ct.isCancellationRequested() ? "cancelled" : "Timed out waiting for browser sign-in.";
    return res;
}

// ---- Spotify Web API token / profile / tracks -----------------------------------------------------

struct TokenExchange {
    bool ok = false;
    bool refused = false;
    std::string error;
    TokenData tokens;
};

TokenExchange exchangeToken(std::vector<std::pair<std::string, std::string>> form, TokenData base, const CT& ct) {
    TokenExchange out;
    out.tokens = std::move(base);
    http::HttpResponse resp;
    try {
        resp = http::postForm(kTokenEndpoint, form, {}, ct);
    } catch (const std::exception& e) {
        out.error = e.what();
        return out;
    }
    if (resp.statusCode == 400 || resp.statusCode == 401) {
        out.refused = true;
        out.error = "HTTP " + std::to_string(resp.statusCode);
        return out;
    }
    if (!resp.isSuccessStatusCode()) {
        out.error = "HTTP " + std::to_string(resp.statusCode);
        return out;
    }
    const json j = json::parse(resp.body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        out.error = "Invalid token JSON";
        return out;
    }
    const std::string access = j.value("access_token", std::string{});
    if (access.empty()) {
        out.error = "Missing access_token";
        return out;
    }
    out.tokens.accessToken = access;
    if (const std::string rt = j.value("refresh_token", std::string{}); !rt.empty()) out.tokens.refreshToken = rt;
    const int64_t expiresIn = j.value("expires_in", int64_t{3600});
    out.tokens.expiresAt = nowUnix() + std::max<int64_t>(60, expiresIn);
    out.tokens.refused = false;
    out.ok = true;
    return out;
}

bool fetchProfile(TokenData& tokens, const CT& ct) {
    try {
        const auto resp = http::get(std::string(kApiBase) + "/me", {{"Authorization", "Bearer " + tokens.accessToken}}, ct);
        if (!resp.isSuccessStatusCode()) return false;
        const json j = json::parse(resp.body, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return false;
        tokens.accountId = j.value("id", std::string{});
        const std::string disp = j.value("display_name", std::string{});
        tokens.accountName = disp.empty() ? tokens.accountId : disp;
        return true;
    } catch (...) {
        return false;
    }
}

struct FetchResult {
    bool ok = false;
    bool refused = false;
    bool tokensUpdated = false;
    std::string error;
    TokenData tokens;
    std::vector<catalog::Track> tracks;
};

catalog::Track parseSpotifyTrackItem(const json& item) {
    catalog::Track out;
    if (!item.is_object()) return out;
    const auto tIt = item.find("track");
    if (tIt == item.end() || !tIt->is_object()) return out;
    const json& t = *tIt;
    const std::string rawId = t.value("id", std::string{});
    const std::string name = t.value("name", std::string{});
    if (rawId.empty() || name.empty()) return out;
    out.id = "spotify:track:" + rawId;
    out.name = name;
    out.durationMs = t.value("duration_ms", 0);
    out.explicitContent = t.value("explicit", false);
    out.trackNumber = t.value("track_number", 0);
    out.addedAt = parseIsoUtc(item.value("added_at", std::string{}));
    if (auto aIt = t.find("artists"); aIt != t.end() && aIt->is_array()) {
        for (const auto& a : *aIt) {
            if (!a.is_object()) continue;
            const std::string aname = a.value("name", std::string{});
            if (aname.empty()) continue;
            const std::string aid = a.value("id", std::string{});
            out.artists.push_back({aid.empty() ? std::string{} : "spotify:artist:" + aid, aname});
        }
    }
    if (auto alIt = t.find("album"); alIt != t.end() && alIt->is_object()) {
        const json& al = *alIt;
        const std::string alId = al.value("id", std::string{});
        out.album.id = alId.empty() ? std::string{} : "spotify:album:" + alId;
        out.album.name = al.value("name", std::string{});
        if (auto imIt = al.find("images"); imIt != al.end() && imIt->is_array()) {
            for (const auto& im : *imIt) {
                if (!im.is_object()) continue;
                const std::string url = im.value("url", std::string{});
                if (!url.empty()) out.album.images.push_back({url, im.value("width", 0), im.value("height", 0)});
            }
        }
    }
    return out;
}

FetchResult fetchSpotifyLikes(TokenData tokens, const CT& ct) {
    FetchResult out;
    out.tokens = std::move(tokens);

    auto refresh = [&]() -> bool {
        if (out.tokens.refreshToken.empty() || out.tokens.clientId.empty()) {
            out.refused = true;
            out.error = "Missing refresh token";
            return false;
        }
        auto ex = exchangeToken({{"grant_type", "refresh_token"},
                                 {"refresh_token", out.tokens.refreshToken},
                                 {"client_id", out.tokens.clientId}},
                                out.tokens, ct);
        if (!ex.ok) {
            out.refused = ex.refused;
            out.error = ex.error;
            return false;
        }
        out.tokens = std::move(ex.tokens);
        out.tokensUpdated = true;
        return true;
    };

    if (out.tokens.accessToken.empty() || out.tokens.expiresAt <= nowUnix() + 60) {
        if (!refresh()) return out;
    }

    std::unordered_set<std::string> seen;
    std::string url = std::string(kApiBase) + "/me/tracks?limit=50&offset=0";
    bool retried401 = false;
    for (int page = 0; page < kMaxPages && !url.empty(); ++page) {
        if (ct.isCancellationRequested()) {
            out.error = "cancelled";
            return out;
        }
        http::HttpResponse resp;
        try {
            resp = http::get(url, {{"Authorization", "Bearer " + out.tokens.accessToken}}, ct);
        } catch (const std::exception& e) {
            out.error = e.what();
            return out;
        }
        if (resp.statusCode == 401 && !retried401) {
            retried401 = true;
            if (!refresh()) return out;
            --page;
            continue;
        }
        if (resp.statusCode == 401 || resp.statusCode == 403) {
            out.refused = true;
            out.error = "HTTP " + std::to_string(resp.statusCode);
            return out;
        }
        if (!resp.isSuccessStatusCode()) {
            out.error = "HTTP " + std::to_string(resp.statusCode);
            return out;
        }
        const json j = json::parse(resp.body, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            out.error = "Invalid JSON";
            return out;
        }
        if (auto it = j.find("items"); it != j.end() && it->is_array()) {
            for (const auto& item : *it) {
                auto tr = parseSpotifyTrackItem(item);
                if (!tr.id.empty() && seen.insert(tr.id).second) out.tracks.push_back(std::move(tr));
            }
        }
        const auto nextIt = j.find("next");
        if (nextIt != j.end() && nextIt->is_string()) url = nextIt->get<std::string>();
        else url.clear();
    }
    out.ok = true;
    return out;
}

std::wstring statusText() {
    if (g().connecting) return tr(L"Tarayıcıda Spotify girişi bekleniyor…");
    if (g().loading) return tr(L"Spotify beğenileri okunuyor…");
    const size_t count = ctx().library.spotifyLiked().size();
    if (!spotify_api::connected()) {
        if (count > 0)
            return i18n::format(tr(L"{} önbellekte. Yenilemek için Spotify'a bağlan."),
                                {i18n::plural(L"{} şarkı", static_cast<long long>(count))});
        return tr(L"Henüz bağlı değil.");
    }
    if (g().tokens.refused) return tr(L"Spotify oturumu sona erdi. Yeniden bağlan.");
    if (count == 0 && g().updatedAt == 0) return tr(L"Henüz okunmadı.");
    std::wstring s = i18n::plural(L"{} şarkı", static_cast<long long>(count));
    if (g().updatedAt > 0) s += L" · " + relativeTime(g().updatedAt);
    return s;
}

struct ConnectOutcome {
    bool ok = false;
    std::string error;
    TokenData tokens;
};

} // namespace

namespace spotify_api {

bool connected() { return !g().tokens.refreshToken.empty() || !g().tokens.accessToken.empty(); }
bool connecting() { return g().connecting; }
bool loading() { return g().loading; }
bool needsSignIn() { return connected() && g().tokens.refused; }
std::string accountName() { return g().tokens.accountName; }
int64_t updatedAt() { return g().updatedAt; }

void connect() {
    if (g().connecting) return;
    const std::string clientId = trimAscii(Settings::get().spotifyClientId);
    if (!validClientId(clientId)) {
        toast(tr(L"Önce geçerli bir Spotify Client ID (32 karakter) gir."), true);
        return;
    }

    std::string verifier, challenge, oauthState;
    try {
        verifier = jam::base64url(jam::randomBytes(48));
        const auto hash = jam::sha256(verifier);
        challenge = jam::base64url(hash);
        oauthState = jam::toHex(jam::randomBytes(16));
    } catch (const std::exception& e) {
        ST_LOG_WARN(kTag, "PKCE generation failed: {}", e.what());
        toast(tr(L"Spotify girişi başlatılamadı."), true);
        return;
    }

    const std::string authUrl = std::string(kAuthEndpoint) + "?client_id=" + http::urlEncode(clientId) +
                                "&response_type=code&redirect_uri=" + http::urlEncode(kRedirectUri) +
                                "&code_challenge_method=S256&code_challenge=" + http::urlEncode(challenge) +
                                "&state=" + http::urlEncode(oauthState) + "&scope=" + http::urlEncode(kScope);

    g().connecting = true;
    g().connectCts = std::make_shared<CTS>();
    const CT ct = g().connectCts->token();
    notifyUi();
    toast(tr(L"Tarayıcıda Spotify girişi açılıyor…"));

    async(
        Priority::High, g().life.ref(),
        [clientId, verifier = std::move(verifier), oauthState = std::move(oauthState), authUrl, ct]() mutable {
            ConnectOutcome out;
            const auto cb = waitForOAuthCallback(oauthState, authUrl, ct);
            if (!cb.ok) {
                out.error = cb.error;
                return out;
            }
            TokenData base;
            base.clientId = clientId;
            auto ex = exchangeToken({{"grant_type", "authorization_code"},
                                     {"code", cb.code},
                                     {"redirect_uri", kRedirectUri},
                                     {"client_id", clientId},
                                     {"code_verifier", verifier}},
                                    std::move(base), ct);
            if (!ex.ok) {
                out.error = ex.error;
                return out;
            }
            fetchProfile(ex.tokens, ct);
            out.tokens = std::move(ex.tokens);
            out.ok = true;
            return out;
        },
        [](Result<ConnectOutcome> res) {
            g().connecting = false;
            g().connectCts.reset();
            if (!res || !res->ok) {
                const std::string err = res ? res->error : res.errorMessage();
                if (err != "cancelled") {
                    ST_LOG_WARN(kTag, "Spotify OAuth failed: {}", err);
                    toast(tr(L"Spotify bağlantısı kurulamadı."), true);
                }
                notifyUi();
                return;
            }
            g().tokens = std::move(res->tokens);
            saveTokens(g().tokens);
            const std::wstring who = toWide(g().tokens.accountName.empty() ? std::string("Spotify") : g().tokens.accountName);
            toast(i18n::format(tr(L"Spotify bağlandı: {}"), {who}));
            notifyUi();
            refreshLiked(true);
        });
}

void cancelConnect() {
    if (g().connectCts) g().connectCts->cancel();
    g().connecting = false;
    notifyUi();
}

void disconnect() {
    cancelConnect();
    if (g().fetchCts) g().fetchCts->cancel();
    g().fetchCts = std::make_shared<CTS>();
    wipeString(g().tokens.accessToken);
    wipeString(g().tokens.refreshToken);
    g().tokens = {};
    g().updatedAt = 0;
    deleteTokensFile();
    ctx().library.setSpotifyLiked({});
    toast(tr(L"Spotify bağlantısı kesildi"));
    notifyUi();
}

void refreshLiked(bool manual) {
    if (g().loading) {
        if (manual) toast(tr(L"Spotify beğenileri okunuyor…"));
        return;
    }
    if (!connected()) {
        if (manual) toast(tr(L"Önce Spotify hesabını bağla."));
        return;
    }
    g().loading = true;
    g().lastCheckAt = nowUnix();
    notifyUi();
    TokenData copy = g().tokens;
    const CT ct = g().fetchCts->token();
    async(
        Priority::Low, g().life.ref(),
        [copy = std::move(copy), ct]() mutable { return fetchSpotifyLikes(std::move(copy), ct); },
        [manual](Result<FetchResult> res) {
            g().loading = false;
            if (!res) {
                ST_LOG_WARN(kTag, "Spotify likes fetch failed: {}", res.errorMessage());
                if (manual) toast(tr(L"Spotify beğenileri okunamadı."), true);
                notifyUi();
                return;
            }
            if (res->tokensUpdated) {
                g().tokens = res->tokens;
                saveTokens(g().tokens);
            }
            if (res->refused) {
                g().tokens.refused = true;
                ST_LOG_WARN(kTag, "Spotify session refused: {}", res->error);
                if (manual) toast(tr(L"Spotify oturumu sona erdi. Yeniden bağlan."), true);
                notifyUi();
                return;
            }
            if (!res->ok) {
                ST_LOG_WARN(kTag, "Spotify likes fetch failed: {}", res->error);
                if (manual) toast(tr(L"Spotify beğenileri okunamadı."), true);
                notifyUi();
                return;
            }
            g().tokens.refused = false;
            const int64_t updated = nowUnix();
            g().updatedAt = updated;
            const size_t count = res->tracks.size();
            saveCache(g().tokens.accountId, updated, res->tracks);
            ctx().library.setSpotifyLiked(std::move(res->tracks));
            ST_LOG_INFO(kTag, "read {} liked song(s) from Spotify Web API", count);
            if (manual)
                toast(i18n::format(tr(L"Spotify beğenileri güncellendi ({})."),
                                   {i18n::plural(L"{} şarkı", static_cast<long long>(count))}));
            notifyUi();
        });
}

} // namespace spotify_api

void buildSpotifyApiRows(ui::Column* c, const std::function<void()>& rebuild) {
    g().uiChanged = rebuild;
    settingsSubheading(c, L"Spotify");
    {
        auto* idRow = c->add<SettingRow>(
            tr(L"Spotify Client ID"),
            tr(L"developer.spotify.com/dashboard adresinde bir uygulama oluştur, Redirect URI olarak "
               L"http://127.0.0.1:43821/callback ekle ve Client ID değerini buraya yapıştır. "
               L"Salt okunur (user-library-read); Client Secret gerekmez."));
        auto* box = idRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"Client ID");
        box->setText(toWide(Settings::get().spotifyClientId));
        auto save = [box] {
            const std::string val = trimAscii(toUtf8(box->text()));
            if (val != Settings::get().spotifyClientId) {
                Settings::get().spotifyClientId = val;
                Settings::get().markDirty();
            }
        };
        box->onChange = [save](const std::wstring&) { save(); };
        box->onSubmit = [save](const std::wstring&) { save(); };
        box->onBlur = save;
    }
    if (spotify_api::connected()) {
        std::wstring who = toWide(g().tokens.accountName.empty() ? std::string("Spotify") : g().tokens.accountName);
        auto* connRow = c->add<SettingRow>(
            g().tokens.refused ? tr(L"Spotify oturumu sona erdi") : i18n::format(tr(L"Bağlı: {}"), {who}),
            tr(L"Resmî Spotify Web API üzerinden salt okunur bağlantı (her 30 dakikada bir güncellenir)."));
        auto* out = connRow->control<Button>(150.f, ButtonKind::Secondary, tr(L"Bağlantıyı kes"), "logout");
        out->onClick = [] { spotify_api::disconnect(); };
    } else if (spotify_api::connecting()) {
        auto* connRow = c->add<SettingRow>(tr(L"Spotify bağlantısı"), tr(L"Tarayıcıda Spotify girişi bekleniyor…"));
        auto* cancel = connRow->control<Button>(130.f, ButtonKind::Secondary, tr(L"Vazgeç"), "close");
        cancel->onClick = [] { spotify_api::cancelConnect(); };
    } else {
        auto* connRow = c->add<SettingRow>(
            tr(L"Spotify ile bağlan"),
            tr(L"Tarayıcında resmî Spotify giriş sayfası açılır ve beğendiğin şarkılar otomatik olarak güncellenir."));
        auto* btn = connRow->control<Button>(160.f, ButtonKind::Primary, tr(L"Bağlan"), "user");
        btn->onClick = [] { spotify_api::connect(); };
    }
    {
        auto* likedRow = c->add<SettingRow>(tr(L"Spotify beğenileri"), statusText());
        auto* btn = likedRow->control<Button>(130.f, ButtonKind::Secondary,
                                              g().loading ? tr(L"Okunuyor…") : tr(L"Yenile"), "refresh");
        btn->setEnabled(!g().loading && spotify_api::connected());
        btn->onClick = [] { spotify_api::refreshLiked(true); };
    }
}

void initSpotifyApi() {
    auto& st = g();
    loadTokens();
    loadCache();
    ctx().housekeepingHooks.push_back([] {
        const std::string& src = ctx().library.likedSource();
        if (src != "spotify" && src != "both") return;
        if (!spotify_api::connected() || spotify_api::needsSignIn() || spotify_api::loading()) return;
        const int64_t now = nowUnix();
        if (now - g().lastCheckAt >= kAutoRefreshTtl) spotify_api::refreshLiked(false);
    });
    ctx().persistHooks.push_back([] {
        if (g().connectCts) g().connectCts->cancel();
        if (g().fetchCts) g().fetchCts->cancel();
        wipeString(g().tokens.accessToken);
        wipeString(g().tokens.refreshToken);
    });
    const std::string& src = Settings::get().likedSource;
    if ((src == "spotify" || src == "both") && spotify_api::connected() && !spotify_api::needsSignIn()) {
        const bool stale = st.updatedAt == 0 || (nowUnix() - st.updatedAt >= kAutoRefreshTtl);
        if (ctx().library.spotifyLiked().empty() || stale) {
            Dispatcher::postDelayed(std::chrono::milliseconds(kStartDelayMs), [ref = st.life.ref()] {
                if (!ref.expired()) spotify_api::refreshLiked(false);
            });
        }
    }
    ST_LOG_INFO(kTag, "{}; {} cached track(s)", spotify_api::connected() ? "connected" : "disconnected",
                ctx().library.spotifyLiked().size());
}

} // namespace st::app
