#include "app/Source.h"

#include "app/AppContext.h"
#include "app/BrowseModel.h"
#include "app/CatalogMatch.h"
#include "app/Router.h"
#include "app/Shortcuts.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "musicbrainz/MusicBrainz.h"
#include "ui/Window.h"
#include "ytmusic/YtMusic.h"

#include <YoutubeExplode/Exceptions.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace st::app::source {

namespace {
// Settings::openCatalog for the worker threads (Settings belongs to the UI thread).
std::atomic<bool> g_ytm{false};

constexpr size_t kNameCacheMax = 256;
std::mutex g_cacheMutex;
std::unordered_map<std::string, std::string> g_artistNameCache;
std::unordered_map<std::string, std::string> g_albumNameCache;

std::string trimAscii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return std::string(s);
}

std::string cacheKey(bool ytm, std::string_view key) {
    return std::string(ytm ? "y:" : "m:") + toUtf8(shortcuts::fold(toWide(key)));
}

std::string cacheGet(std::unordered_map<std::string, std::string>& cache, const std::string& key) {
    std::lock_guard lock(g_cacheMutex);
    const auto it = cache.find(key);
    return it == cache.end() ? std::string{} : it->second;
}

void cachePut(std::unordered_map<std::string, std::string>& cache, const std::string& key, const std::string& id) {
    std::lock_guard lock(g_cacheMutex);
    if (cache.size() >= kNameCacheMax) cache.clear();
    cache[key] = id;
}

catalog::ArtistPage artistPageByName(const std::string& rawName, const CT& ct) {
    const std::string query = browse::cleanArtistQuery(rawName);
    if (query.empty()) return {};
    const bool ytm = g_ytm;
    const std::string key = cacheKey(ytm, query);
    if (const std::string cached = cacheGet(g_artistNameCache, key); !cached.empty()) {
        try {
            catalog::ArtistPage page = isYtmId(cached) ? ytm::artistPage(cached, ct) : mb::artistPage(cached, ct);
            if (!page.artist.name.empty()) return page;
        } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
            throw;
        } catch (const std::exception& e) {
            ST_LOG_WARN("source", "cached artist '{}' ({}) failed: {}", query, cached, e.what());
        }
    }
    auto hits = ytm ? ytm::searchKind(query, ytm::SearchKind::Artists, ct).artists : mb::searchArtists(query, 5, ct);
    std::erase_if(hits, [](const catalog::Artist& a) { return !isRoutableArtistId(a.id); });
    const auto ranked = browse::rankArtistMatches(query, hits);
    const size_t tries = std::min<size_t>(ranked.size(), 3);
    for (size_t i = 0; i < tries; ++i) {
        const auto& cand = hits[ranked[i]];
        try {
            catalog::ArtistPage page = ytm ? ytm::artistPage(cand.id, ct) : mb::artistPage(cand.id, ct);
            if (!page.artist.name.empty()) {
                cachePut(g_artistNameCache, key, page.artist.id);
                return page;
            }
        } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
            throw;
        } catch (const std::exception& e) {
            ST_LOG_WARN("source", "artist lookup '{}' ({}) failed: {}", query, cand.id, e.what());
        }
    }
    return {};
}

int titleMatchScore(std::string_view want, std::string_view cand) {
    const std::wstring fw = browse::RecentSearches::normalizeQuery(shortcuts::fold(toWide(want)));
    const std::wstring fc = browse::RecentSearches::normalizeQuery(shortcuts::fold(toWide(cand)));
    if (fw.empty() || fc.empty()) return 0;
    if (fc == fw) return 100;
    if (fc.rfind(fw, 0) == 0 || fw.rfind(fc, 0) == 0) return 70;
    return 0;
}

catalog::Album albumByName(const std::string& payload, const CT& ct) {
    const size_t sep = payload.find('\x1f');
    const std::string title = trimAscii(sep == std::string::npos ? payload : payload.substr(0, sep));
    const std::string artist = sep == std::string::npos ? std::string{} : trimAscii(payload.substr(sep + 1));
    if (title.empty()) return {};
    const bool ytm = g_ytm;
    const std::string key = cacheKey(ytm, title + "\x1f" + artist);
    if (const std::string cached = cacheGet(g_albumNameCache, key); !cached.empty()) {
        try {
            catalog::Album a = isYtmId(cached) ? ytm::album(cached, ct) : mb::album(cached, ct);
            if (!a.name.empty()) return a;
        } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
            throw;
        } catch (const std::exception& e) {
            ST_LOG_WARN("source", "cached album '{}' ({}) failed: {}", title, cached, e.what());
        }
    }
    const std::string query = artist.empty() ? title : title + " " + artist;
    const auto hits = ytm ? ytm::searchKind(query, ytm::SearchKind::Albums, ct).albums : mb::searchAlbums(query, 10, ct);
    std::vector<std::pair<double, size_t>> scored;
    for (size_t i = 0; i < hits.size(); ++i) {
        const auto& c = hits[i];
        if (!isRoutableAlbumId(c.id)) continue;
        const double score = !artist.empty() ? catmatch::albumScore(title, artist, c) : static_cast<double>(titleMatchScore(title, c.name));
        if (score >= catmatch::kAccept) scored.emplace_back(score, i);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    const size_t tries = std::min<size_t>(scored.size(), 3);
    for (size_t i = 0; i < tries; ++i) {
        const auto& cand = hits[scored[i].second];
        try {
            catalog::Album a = ytm ? ytm::album(cand.id, ct) : mb::album(cand.id, ct);
            if (!a.name.empty()) {
                cachePut(g_albumNameCache, key, a.id);
                return a;
            }
        } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
            throw;
        } catch (const std::exception& e) {
            ST_LOG_WARN("source", "album lookup '{}' ({}) failed: {}", title, cand.id, e.what());
        }
    }
    return {};
}
} // namespace

bool isSpotifyId(const std::string& id) { return id.rfind("spotify:", 0) == 0; }
bool isYtmId(const std::string& id) { return ytm::isYtmId(id); }

bool isRoutableArtistId(const std::string& id) { return !ytm::rawArtist(id).empty() || browse::isMbid(id); }
bool isRoutableAlbumId(const std::string& id) { return !ytm::rawAlbum(id).empty() || browse::isMbid(id); }

bool canOpenArtist(const catalog::ArtistRef& a) {
    return isRoutableArtistId(a.id) ||
           std::any_of(a.name.begin(), a.name.end(), [](unsigned char c) { return c > ' '; });
}

std::string artistRouteId(const catalog::ArtistRef& a) {
    if (isRoutableArtistId(a.id)) return a.id;
    const std::string clean = browse::cleanArtistQuery(a.name);
    return clean.empty() ? std::string{} : std::string(kNamePrefix) + clean;
}

std::string artistRouteId(const catalog::Artist& a) { return artistRouteId(catalog::ArtistRef{a.id, a.name}); }

std::string albumRouteId(const catalog::AlbumRef& al, const std::string& artistName) {
    if (isRoutableAlbumId(al.id)) return al.id;
    const std::string title = trimAscii(al.name);
    if (title.empty()) return {};
    const std::string artist = trimAscii(artistName);
    return std::string(kNamePrefix) + title + (artist.empty() ? std::string{} : "\x1f" + artist);
}

std::string albumRouteId(const catalog::Album& a) {
    return albumRouteId(catalog::AlbumRef{a.id, a.name, a.images}, a.artists.empty() ? std::string{} : a.artists[0].name);
}

std::string nameQuery(const std::string& id) {
    if (id.rfind(kNamePrefix, 0) != 0) return {};
    std::string s = id.substr(kNamePrefix.size());
    std::replace(s.begin(), s.end(), '\x1f', ' ');
    return browse::cleanArtistQuery(s);
}

Catalog active() {
    return Settings::get().openCatalog == "ytmusic" ? Catalog::YouTubeMusic : Catalog::MusicBrainz;
}

bool ytmMode() { return active() == Catalog::YouTubeMusic; }

std::wstring catalogName() { return Settings::get().openCatalog == "ytmusic" ? L"YouTube Music" : L"MusicBrainz"; }

std::wstring sourceLabel() {
    // Upper-cased before the brand goes in: Turkish casing would turn "MusicBrainz" into "MUSİCBRAİNZ".
    return i18n::format(toUpperTr(tr(L"Açık katalog · {}")), {ytmMode() ? L"YOUTUBE MUSIC" : L"MUSICBRAINZ"});
}

void applyOpenCatalog(bool reopen) {
    const bool ytm = Settings::get().openCatalog == "ytmusic";
    const bool changed = g_ytm.exchange(ytm) != ytm;
    if (changed) ST_LOG_INFO("source", "open catalog: {}", ytm ? "YouTube Music" : "MusicBrainz");
    // Pages built for the other catalog (Home's shelves, a search) come back against this one.
    if (reopen && changed && ctx().router) ctx().router->navigate(ctx().router->current(), true);
    if (changed && ctx().window) ctx().window->invalidate();   // the title bar's source tag
}

catalog::SearchResults search(const std::string& query, int limit, const CT& ct) {
    if (g_ytm) return ytm::search(query, limit, ct);
    return mb::search(query, limit, ct);
}

catalog::SearchResults quickSearch(const std::string& query, int limit, const CT& ct) {
    if (g_ytm) return ytm::searchQuick(query, limit, ct);
    return search(query, limit, ct);
}

bool ytmCatalog() { return g_ytm; }

catalog::Album album(const std::string& id, const CT& ct) {
    if (id.rfind(kNamePrefix, 0) == 0) return albumByName(id.substr(kNamePrefix.size()), ct);
    if (!ytm::rawAlbum(id).empty()) return ytm::album(id, ct);
    if (isSpotifyId(id)) return {};
    if (browse::isMbid(id)) return mb::album(id, ct);
    return {};
}

catalog::ArtistPage artistPage(const std::string& id, const CT& ct) {
    if (id.rfind(kNamePrefix, 0) == 0) return artistPageByName(id.substr(kNamePrefix.size()), ct);
    if (!ytm::rawArtist(id).empty()) return ytm::artistPage(id, ct);
    if (isSpotifyId(id)) return {};
    if (browse::isMbid(id)) return mb::artistPage(id, ct);
    return {};
}

std::wstring webLink(const std::string& kind, const std::string& id, const std::string& albumPlaylist) {
    if (isSpotifyId(id)) return L"https://open.spotify.com/" + toWide(kind) + L"/" + toWide(id.substr(id.rfind(':') + 1));
    if (const std::string a = ytm::rawAlbum(id); !a.empty())
        return albumPlaylist.empty() ? L"https://music.youtube.com/browse/" + toWide(a)
                                     : L"https://music.youtube.com/playlist?list=" + toWide(albumPlaylist);
    if (const std::string a = ytm::rawArtist(id); !a.empty()) return L"https://music.youtube.com/channel/" + toWide(a);
    if (const std::string p = ytm::rawPlaylist(id); !p.empty()) return L"https://music.youtube.com/playlist?list=" + toWide(p);
    if (const std::string v = ytm::rawVideo(id); !v.empty()) return L"https://music.youtube.com/watch?v=" + toWide(v);
    if (id.empty() || id.find(':') != std::string::npos) return {};
    const char* mbKind = kind == "album" ? "release-group" : kind == "track" ? "recording" : kind.c_str();
    return L"https://musicbrainz.org/" + toWide(mbKind) + L"/" + toWide(id);
}

std::wstring copyLinkLabel(const std::string& id) {
    if (isSpotifyId(id)) return tr(L"Spotify bağlantısını kopyala");
    if (isYtmId(id) || ytm::isTrackId(id)) return tr(L"YouTube Music bağlantısını kopyala");
    return tr(L"MusicBrainz bağlantısını kopyala");
}

std::vector<catalog::Album> artistReleases(const std::string& artistId, catalog::ReleaseGroup group, const CT& ct) {
    if (isYtmId(artistId)) return ytm::artistReleases(artistId, group, ct);   // its discography pages
    return {};   // MusicBrainz' artistPage lists every release group already
}

} // namespace st::app::source
