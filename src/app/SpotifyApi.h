#pragma once
// Official Spotify Web API (OAuth 2.0 + PKCE) read-only Liked Songs sync.
// Uses the user's own Spotify Developer app Client ID (Settings::spotifyClientId) with redirect URI
// http://127.0.0.1:43821/callback and scope "user-library-read" only.
// Tokens are stored encrypted via core/Secret (<appData>/spotify-api.dat); never logged.
// Cached liked tracks live in <appData>/spotify-api-liked.json and feed Library::spotifyLiked().
#include <cstdint>
#include <functional>
#include <string>

namespace st::ui {
class Column;
}

namespace st::app {

void initSpotifyApi();
void buildSpotifyApiRows(ui::Column* c, const std::function<void()>& rebuild);

namespace spotify_api {

inline constexpr uint16_t kRedirectPort = 43821;
inline constexpr const char* kRedirectUri = "http://127.0.0.1:43821/callback";

bool connected();
bool connecting();
bool loading();
bool needsSignIn();
std::string accountName();
int64_t updatedAt();

void connect();
void cancelConnect();
void disconnect();
void refreshLiked(bool manual = true);

} // namespace spotify_api

} // namespace st::app
