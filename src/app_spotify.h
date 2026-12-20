// Spotify-style stream-and-download theme shell (ThemeMode::Spotify): left navigation rail,
// Home canvas with filter pills, Jump back in cards, and horizontal cover shelves, in-place
// Album / Artist / Playlist / Search / Downloads pages with Back/Forward history, background
// next-track pre-resolving, Heart-to-own previews, and inline download progress rings.
//
// Zero idle RAM: state is allocated lazily on first entry and decoded covers unload immediately
// when leaving the theme, hiding the window, or switching to native library views.
#pragma once
#include "app_state.h"
#include "online_search.h"

namespace app {

bool SpotifyMode();
void SpotifySync();
void LayoutSpotify(HDWP& dwp, RECT r);
void PaintSpotifyChrome(HDC dc);
bool SpotifyChromeMouse(UINT msg, POINT pt);
bool SpotifyChromeSetCursor(POINT pt);
void SpotifyTheme();
void SpotifyFonts();
void SpotifyTrimMemory();
void SpotifyUnloadVisuals();
void SpotifySearchChanged();
void SpotifySearchTimer();
bool SpotifyHandleKey(UINT vk, bool alt);
void SpotifyOpenPlayingAlbum();
void SpotifyOpenPlayingArtist();
void SpotifyOpenArtist(const std::string& artist);
void SpotifyOpenAlbum(const std::string& artist, const std::string& album);
void SpotifyTogglePlayingHeart();

// Preferences > View > Spotify: when false (default), hides cordinal-specific UI chrome
// (status bar, waveform seek, EQ button, Radio/Shelf/Tracks rail tabs) for an exact Spotify look
// while keeping the top menu bar; when true, shows those cordinal details inside the Spotify shell.
bool SpotifyShowCordinalUi();
void SetSpotifyShowCordinalUi(bool on);

// Lifecycle & playback hooks (safe to call in any theme).
void SpotifyTrackStarted();
void SpotifyNotifyTrackSaved(TrackId id);
void SpotifyRemapTracks(const std::vector<TrackId>& mapping);
void SpotifyOnlineChanged();  // online discovery setting changed while the Spotify shell may exist
void OnSpotifyMessage(WPARAM wp, LPARAM lp);
void StopSpotify();

// Inline background download queue (no modal dialogs).
void SpotifyQueueDownload(const online::SearchTrack& track, bool favoriteOnFinish = false);
void SpotifyQueueDownloadAlbum(const WebFetchTrackList& list);
void SpotifyQueueDownloadPlaylist(const std::string& title, const std::vector<online::SearchTrack>& tracks);

// For self-tests (selftest_ui.cpp): inspect state, navigation history, and cover unloading offline.
size_t SpotifyCoverCacheSize();
int SpotifyActivePageKind();
bool SpotifyCanGoBack();
bool SpotifyCanGoForward();
void SpotifyTestGoBack();
void SpotifyTestGoForward();
void SpotifyTestOpenAlbum(const std::string& artist, const std::string& album);
void SpotifyTestOpenArtist(const std::string& artist);
void SpotifyTestSetCover(const std::string& url);

}  // namespace app
