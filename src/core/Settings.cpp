#include "core/Settings.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "core/SafeFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace st {

using json = nlohmann::json;

Settings& Settings::get() {
    static Settings instance;
    return instance;
}

int Settings::cornerRadiusFromStyle(const std::string& style) {
    return style == "sharp" ? 0 : style == "round" ? 8 : 2;
}

template <class T>
static void read(const json& j, const char* key, T& out) {
    if (auto it = j.find(key); it != j.end() && !it->is_null()) {
        try { out = it->get<T>(); } catch (...) {}
    }
}

static json toJson(const Settings& s, bool includeLocalState) {
    json j{
        {"volume", s.volume},
        {"shuffle", s.shuffle},
        {"repeat", static_cast<int>(s.repeat)},
        {"quality", static_cast<int>(s.quality)},
        {"normalizeVolume", s.normalizeVolume},
        {"loudnessTarget", s.loudnessTarget},
        {"preloadNext", s.preloadNext},
        {"accentMode", static_cast<int>(s.accentMode)},
        {"fixedAccent", s.fixedAccent},
        {"theme", s.theme == ThemeMode::Light ? "light" : s.theme == ThemeMode::System ? "system" : "dark"},
        {"grain", s.grain},
        {"reduceMotion", s.reduceMotion},
        {"seekWave", s.seekWave},
        {"volumeStyle", s.volumeStyle},
        {"edgeLight", s.edgeLight},
        {"pageTransitions", s.pageTransitions},
        {"uiZoom", s.uiZoom},
        {"compactLists", s.compactLists},
        {"micaBackdrop", s.micaBackdrop},
        {"themeDark", s.themeDark},
        {"themeLight", s.themeLight},
        {"cornerRadius", s.cornerRadius},
        {"uiFont", s.uiFont},
        {"syncPaused", s.syncPaused},
        {"syncOnMetered", s.syncOnMetered},
        {"syncRemoveDropped", s.syncRemoveDropped},
        {"syncCapGb", s.syncCapGb},
        {"lyricsEnabled", s.lyricsEnabled},
        {"lyricsInDownloads", s.lyricsInDownloads},
        {"lyricsTranslate", s.lyricsTranslate},
        {"lyricsTranslateTo", s.lyricsTranslateTo},
        {"lyricsTranslateProvider", s.lyricsTranslateProvider},
        {"libreTranslateUrl", s.libreTranslateUrl},
        {"lyricsRomanize", s.lyricsRomanize},
        {"lyricsSources", s.lyricsSources},
        {"scrobbleEnabled", s.scrobbleEnabled},
        {"ytmHistoryEnabled", s.ytmHistoryEnabled},
        {"likedSource", s.likedSource},
        {"spotifyClientId", s.spotifyClientId},
        {"discordEnabled", s.discordEnabled},
        {"discordAppId", s.discordAppId},
        {"sponsorBlockEnabled", s.sponsorBlockEnabled},
        {"endlessPlayback", s.endlessPlayback},
        {"smartShuffle", s.smartShuffle},
        {"tasteModel", s.tasteModel},
        {"enhancedCollections", s.enhancedCollections},
        {"altSource", s.altSource},
        {"altSourceInstance", s.altSourceInstance},
        {"altSoundCloud", s.altSoundCloud},
        {"openCatalog", s.openCatalog},
        {"catalogChosen", s.catalogChosen},
        {"localFolders", s.localFolders},
        {"localView", s.localView},
        {"localFolder", s.localFolder},
        {"libraryView", s.libraryView},
        {"librarySort", s.librarySort},
        {"listSort", s.listSort},
        {"sidebarWidth", s.sidebarWidth},
        {"sidebarCollapsed", s.sidebarCollapsed},
        {"sidebarMore", s.sidebarMore},
        {"jamName", s.jamName},
        {"jamBroker", s.jamBroker},
        {"artistEvents", s.artistEvents},
        {"remoteEnabled", s.remoteEnabled},
        {"remotePort", s.remotePort},
        {"remoteAddress", s.remoteAddress},
        {"updateCheck", s.updateCheck},
        {"eqEnabled", s.eqEnabled},
        {"eqPreset", s.eqPreset},
        {"eqGains", s.eqGains},
        {"eqPreampDb", s.eqPreampDb},
        {"crossfadeSec", s.crossfadeSec},
        {"transition", s.transition},
        {"exclusiveAudio", s.exclusiveAudio},
        {"crossfeed", s.crossfeed},
        {"musicSpeed", s.musicSpeed},
        {"podcastSpeed", s.podcastSpeed},
        {"podcastTrimSilence", s.podcastTrimSilence},
        {"podcastVoiceBoost", s.podcastVoiceBoost},
        {"startWithWindows", s.startWithWindows},
        {"startInTray", s.startInTray},
        {"trayIconMono", s.trayIconMono},
        {"shortcuts", s.shortcuts},
        {"closeToTray", s.closeToTray},
        {"language", s.language},
        {"region", s.region},
        {"miniMode", s.miniMode},
        {"miniOnTop", s.miniOnTop},
        {"taskbarProgress", s.taskbarProgress},
        {"songNotifications", s.songNotifications},
        {"previewMode", s.previewMode},
        {"videoQuality", s.videoQuality},
        {"rememberVideoMode", s.rememberVideoMode},
        {"videoMode", s.videoMode},
        {"videoOfficial", s.videoOfficial},
        {"videoOnTop", s.videoOnTop},
        {"audioCacheMb", s.audioCacheMb},
        {"bpmAnalysis", s.bpmAnalysis},
        {"keyNotation", s.keyNotation},
        {"trackColumns", s.trackColumns},
        {"visualizerMode", s.visualizerMode},
        {"visualizerLyrics", s.visualizerLyrics},
        {"proxyMode", s.proxyMode},
        {"proxyHost", s.proxyHost},
        {"proxyPort", s.proxyPort},
        {"proxyUser", s.proxyUser},
        {"proxyBypassLocal", s.proxyBypassLocal},
        {"pauseOnDeviceLoss", s.pauseOnDeviceLoss},
        {"resumeOnDeviceReturn", s.resumeOnDeviceReturn},
        {"callAction", s.callAction},
        {"privateSessionEnds", s.privateSessionEnds},
        {"aiFilter", s.aiFilter},
        {"skipExplicit", s.skipExplicit},
        {"genreLookup", s.genreLookup},
    };
    if (includeLocalState) {
        j["outputDeviceId"] = s.outputDeviceId;
        j["outputDeviceName"] = s.outputDeviceName;
        j["castDevice"] = s.castDevice;
        j["castDeviceName"] = s.castDeviceName;
        j["castDeviceAddress"] = s.castDeviceAddress;
        j["castDeviceKind"] = s.castDeviceKind;
        j["lastUpdateCheck"] = s.lastUpdateCheck;
        j["skippedVersion"] = s.skippedVersion;
        j["window"] = {{"x", s.window.x}, {"y", s.window.y}, {"width", s.window.width}, {"height", s.window.height},
                       {"maximized", s.window.maximized}};
        j["miniX"] = s.miniX;
        j["miniY"] = s.miniY;
        j["miniPlaces"] = s.miniPlaces;
        j["videoX"] = s.videoX;
        j["videoY"] = s.videoY;
        j["videoW"] = s.videoW;
        j["videoH"] = s.videoH;
        j["privateSessionUntil"] = s.privateSessionUntil;
        j["supportCardHiddenAt"] = s.supportCardHiddenAt;
    }
    return j;
}

static void applyJson(Settings& s, const json& j, bool portableOnly) {
    read(j, "volume", s.volume);
    read(j, "shuffle", s.shuffle);
    int repeatI = static_cast<int>(s.repeat), qualityI = static_cast<int>(s.quality),
        accentI = static_cast<int>(s.accentMode);
    read(j, "repeat", repeatI);
    read(j, "quality", qualityI);
    read(j, "accentMode", accentI);
    s.repeat = static_cast<RepeatMode>(std::clamp(repeatI, 0, 2));
    s.quality = static_cast<AudioQuality>(std::clamp(qualityI, 0, 2));
    s.accentMode = static_cast<AccentMode>(std::clamp(accentI, 0, 2));
    read(j, "normalizeVolume", s.normalizeVolume);
    read(j, "loudnessTarget", s.loudnessTarget);
    s.loudnessTarget = std::clamp(s.loudnessTarget, -23, -7);
    read(j, "preloadNext", s.preloadNext);
    read(j, "fixedAccent", s.fixedAccent);
    // Theme: "theme" string; older files only have the bool "lightTheme" (migrated, then no longer written).
    if (auto t = j.find("theme"); t != j.end() && t->is_string()) {
        const auto v = t->get<std::string>();
        s.theme = v == "light" ? ThemeMode::Light : v == "system" ? ThemeMode::System : ThemeMode::Dark;
    } else if (auto old = j.find("lightTheme"); old != j.end() && old->is_boolean()) {
        s.theme = old->get<bool>() ? ThemeMode::Light : ThemeMode::Dark;
    }
    read(j, "grain", s.grain);
    read(j, "reduceMotion", s.reduceMotion);
    read(j, "seekWave", s.seekWave);
    read(j, "volumeStyle", s.volumeStyle);
    if (s.volumeStyle != "knob" && s.volumeStyle != "slider" && s.volumeStyle != "bars" && s.volumeStyle != "fader")
        s.volumeStyle = "knob";
    read(j, "edgeLight", s.edgeLight);
    read(j, "pageTransitions", s.pageTransitions);
    read(j, "uiZoom", s.uiZoom);
    read(j, "compactLists", s.compactLists);
    read(j, "micaBackdrop", s.micaBackdrop);
    read(j, "themeDark", s.themeDark);
    read(j, "themeLight", s.themeLight);
    // "Köşe yuvarlaklığı": older files have the three-way "cornerStyle" (read as 0 / 2 / 8, then no longer written).
    if (auto c = j.find("cornerRadius"); c != j.end() && c->is_number()) {
        read(j, "cornerRadius", s.cornerRadius);
    } else if (auto old = j.find("cornerStyle"); old != j.end() && old->is_string()) {
        s.cornerRadius = Settings::cornerRadiusFromStyle(old->get<std::string>());
    }
    s.cornerRadius = std::clamp(s.cornerRadius, 0, 16);
    read(j, "uiFont", s.uiFont);
    read(j, "syncPaused", s.syncPaused);
    read(j, "syncOnMetered", s.syncOnMetered);
    read(j, "syncRemoveDropped", s.syncRemoveDropped);
    read(j, "syncCapGb", s.syncCapGb);
    s.syncCapGb = std::clamp(s.syncCapGb, 0, 1024);
    read(j, "lyricsEnabled", s.lyricsEnabled);
    read(j, "lyricsInDownloads", s.lyricsInDownloads);
    read(j, "lyricsTranslate", s.lyricsTranslate);
    read(j, "lyricsTranslateTo", s.lyricsTranslateTo);
    read(j, "lyricsTranslateProvider", s.lyricsTranslateProvider);
    if (s.lyricsTranslateProvider != "google" && s.lyricsTranslateProvider != "deepl" &&
        s.lyricsTranslateProvider != "mymemory" && s.lyricsTranslateProvider != "lingva" &&
        s.lyricsTranslateProvider != "libretranslate")
        s.lyricsTranslateProvider = "google";
    read(j, "libreTranslateUrl", s.libreTranslateUrl);
    read(j, "lyricsRomanize", s.lyricsRomanize);
    read(j, "lyricsSources", s.lyricsSources);
    read(j, "scrobbleEnabled", s.scrobbleEnabled);
    read(j, "ytmHistoryEnabled", s.ytmHistoryEnabled);
    read(j, "likedSource", s.likedSource);
    if (s.likedSource != "local" && s.likedSource != "spotify" && s.likedSource != "ytmusic" && s.likedSource != "both")
        s.likedSource = "local";
    read(j, "spotifyClientId", s.spotifyClientId);
    read(j, "discordEnabled", s.discordEnabled);
    read(j, "discordAppId", s.discordAppId);
    read(j, "sponsorBlockEnabled", s.sponsorBlockEnabled);
    read(j, "endlessPlayback", s.endlessPlayback);
    read(j, "smartShuffle", s.smartShuffle);
    read(j, "tasteModel", s.tasteModel);
    read(j, "enhancedCollections", s.enhancedCollections);
    read(j, "altSource", s.altSource);
    read(j, "altSourceInstance", s.altSourceInstance);
    read(j, "altSoundCloud", s.altSoundCloud);
    read(j, "openCatalog", s.openCatalog);
    if (s.openCatalog != "musicbrainz") s.openCatalog = "ytmusic";
    if (!portableOnly) {
        s.catalogChosen = j.contains("openCatalog");   // a profile from before the welcome screen asked
        read(j, "catalogChosen", s.catalogChosen);
    } else if (j.contains("catalogChosen")) {
        read(j, "catalogChosen", s.catalogChosen);
    } else if (j.contains("openCatalog")) {
        s.catalogChosen = true;
    }
    read(j, "localFolders", s.localFolders);
    read(j, "localView", s.localView);
    read(j, "localFolder", s.localFolder);
    read(j, "libraryView", s.libraryView);
    read(j, "librarySort", s.librarySort);
    read(j, "listSort", s.listSort);
    read(j, "sidebarWidth", s.sidebarWidth);
    s.sidebarWidth = std::isfinite(s.sidebarWidth) ? std::clamp(s.sidebarWidth, 200.f, 420.f) : 240.f;
    read(j, "sidebarCollapsed", s.sidebarCollapsed);
    read(j, "sidebarMore", s.sidebarMore);
    s.sidebarMore = std::clamp(s.sidebarMore, -1, 1);
    read(j, "jamName", s.jamName);
    read(j, "jamBroker", s.jamBroker);
    read(j, "artistEvents", s.artistEvents);
    read(j, "remoteEnabled", s.remoteEnabled);
    read(j, "remotePort", s.remotePort);
    read(j, "remoteAddress", s.remoteAddress);
    if (s.remotePort < 1024 || s.remotePort > 65535) s.remotePort = 48484;
    read(j, "updateCheck", s.updateCheck);
    read(j, "eqEnabled", s.eqEnabled);
    read(j, "eqPreset", s.eqPreset);
    read(j, "eqGains", s.eqGains);
    if (!s.eqGains.empty() && s.eqGains.size() != 10) s.eqGains.clear();
    read(j, "eqPreampDb", s.eqPreampDb);
    read(j, "crossfadeSec", s.crossfadeSec);
    s.crossfadeSec = std::clamp(s.crossfadeSec, 0, 12);
    read(j, "transition", s.transition);
    if (s.transition != "crossfade" && s.transition != "smart" && s.transition != "automix") s.transition = "smart";
    read(j, "exclusiveAudio", s.exclusiveAudio);
    read(j, "crossfeed", s.crossfeed);
    if (s.crossfeed != "light" && s.crossfeed != "medium" && s.crossfeed != "strong") s.crossfeed = "off";
    read(j, "musicSpeed", s.musicSpeed);
    read(j, "podcastSpeed", s.podcastSpeed);
    read(j, "podcastTrimSilence", s.podcastTrimSilence);
    read(j, "podcastVoiceBoost", s.podcastVoiceBoost);
    s.musicSpeed = std::clamp(s.musicSpeed, 0.5f, 3.f);
    s.podcastSpeed = std::clamp(s.podcastSpeed, 0.5f, 3.f);
    read(j, "startWithWindows", s.startWithWindows);
    read(j, "startInTray", s.startInTray);
    read(j, "trayIconMono", s.trayIconMono);
    read(j, "shortcuts", s.shortcuts);
    read(j, "closeToTray", s.closeToTray);
    read(j, "language", s.language);
    read(j, "region", s.region);
    read(j, "miniMode", s.miniMode);
    read(j, "miniOnTop", s.miniOnTop);
    read(j, "taskbarProgress", s.taskbarProgress);
    read(j, "songNotifications", s.songNotifications);
    read(j, "previewMode", s.previewMode);
    if (s.previewMode != "hold" && s.previewMode != "menu" && s.previewMode != "off") s.previewMode = "hold";
    read(j, "videoQuality", s.videoQuality);
    if (s.videoQuality != 480 && s.videoQuality != 1080) s.videoQuality = 720;
    read(j, "rememberVideoMode", s.rememberVideoMode);
    read(j, "videoMode", s.videoMode);
    read(j, "videoOfficial", s.videoOfficial);
    read(j, "videoOnTop", s.videoOnTop);
    read(j, "audioCacheMb", s.audioCacheMb);
    read(j, "bpmAnalysis", s.bpmAnalysis);
    read(j, "keyNotation", s.keyNotation);
    s.audioCacheMb = std::clamp(s.audioCacheMb, 0, 100 * 1024);
    read(j, "trackColumns", s.trackColumns);
    read(j, "visualizerMode", s.visualizerMode);
    read(j, "visualizerLyrics", s.visualizerLyrics);
    read(j, "proxyMode", s.proxyMode);
    if (s.proxyMode != "off" && s.proxyMode != "http" && s.proxyMode != "socks5") s.proxyMode = "system";
    read(j, "proxyHost", s.proxyHost);
    read(j, "proxyPort", s.proxyPort);
    if (s.proxyPort < 0 || s.proxyPort > 65535) s.proxyPort = 0;
    read(j, "proxyUser", s.proxyUser);
    read(j, "proxyBypassLocal", s.proxyBypassLocal);
    read(j, "pauseOnDeviceLoss", s.pauseOnDeviceLoss);
    read(j, "resumeOnDeviceReturn", s.resumeOnDeviceReturn);
    read(j, "callAction", s.callAction);
    read(j, "privateSessionEnds", s.privateSessionEnds);
    read(j, "aiFilter", s.aiFilter);
    if (s.aiFilter != "mark" && s.aiFilter != "hide") s.aiFilter = "off";
    read(j, "skipExplicit", s.skipExplicit);
    read(j, "genreLookup", s.genreLookup);
    if (!portableOnly) {
        read(j, "outputDeviceId", s.outputDeviceId);
        read(j, "outputDeviceName", s.outputDeviceName);
        read(j, "castDevice", s.castDevice);
        read(j, "castDeviceName", s.castDeviceName);
        read(j, "castDeviceAddress", s.castDeviceAddress);
        read(j, "castDeviceKind", s.castDeviceKind);
        read(j, "lastUpdateCheck", s.lastUpdateCheck);
        read(j, "skippedVersion", s.skippedVersion);
        if (auto w = j.find("window"); w != j.end() && w->is_object()) {
            read(*w, "x", s.window.x);
            read(*w, "y", s.window.y);
            read(*w, "width", s.window.width);
            read(*w, "height", s.window.height);
            read(*w, "maximized", s.window.maximized);
        }
        read(j, "miniX", s.miniX);
        read(j, "miniY", s.miniY);
        read(j, "miniPlaces", s.miniPlaces);
        read(j, "videoX", s.videoX);
        read(j, "videoY", s.videoY);
        read(j, "videoW", s.videoW);
        read(j, "videoH", s.videoH);
        read(j, "privateSessionUntil", s.privateSessionUntil);
        read(j, "supportCardHiddenAt", s.supportCardHiddenAt);
    }
    s.volume = std::clamp(s.volume, 0.0f, 1.0f);
}

void Settings::load() {
    // A damaged file is set aside as settings.json.corrupt and the previous copy (.old) loaded; with none the defaults
    // stay, and the next save writes them next to the kept file instead of over it (core/SafeFile).
    const auto loaded = safefile::readJson(paths::settingsFile());
    if (!loaded) return;
    applyJson(*this, *loaded, /*portableOnly=*/false);
}

bool Settings::save() const {
    const json j = toJson(*this, /*includeLocalState=*/true);
    // Flushed .tmp + rename, the previous file kept as .old: a crash or a power cut never leaves a truncated file.
    if (!safefile::write(paths::settingsFile(), j.dump(2, ' ', false, json::error_handler_t::replace))) {
        dirty_ = true;
        ST_LOG_WARN("settings", "settings.json not saved");
        return false;
    }
    dirty_ = false;
    return true;
}

std::string Settings::exportJson() const {
    return toJson(*this, /*includeLocalState=*/false).dump(2, ' ', false, json::error_handler_t::replace) + "\n";
}

bool Settings::importJson(std::string_view jsonText, std::string* error) {
    const json parsed = json::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        if (error) *error = "not_json";
        return false;
    }
    const json& obj = (parsed.contains("settings") && parsed["settings"].is_object()) ? parsed["settings"] : parsed;
    static const json kKnown = toJson(Settings{}, /*includeLocalState=*/false);
    bool recognized = false;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const auto& k = it.key();
        if (kKnown.contains(k) || k == "lightTheme" || k == "cornerStyle") {
            recognized = true;
            break;
        }
    }
    if (!recognized) {
        if (error) *error = "not_settings";
        return false;
    }
    Settings copy = *this;
    applyJson(copy, obj, /*portableOnly=*/true);
    *this = std::move(copy);
    dirty_ = true;
    return true;
}

void Settings::markDirty() { dirty_ = true; }

bool Settings::consumeDirty() {
    const bool d = dirty_;
    dirty_ = false;
    return d;
}

} // namespace st
