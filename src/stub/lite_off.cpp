// Stubs for features omitted from cordinal lite (tools/features.txt).
// Keeps core call sites clean while compiling out dropped subsystems and all networking.
#ifdef CORDINAL_LITE

#include "app.h"
#include "app_shelf.h"
#include "app_spotify.h"
#include "app_apollo.h"
#include "app_discover.h"
#include "app_editions.h"
#include "app_foobar.h"
#include "app_helpers.h"
#include "app_jobs.h"
#include "app_mystery.h"
#include "app_packfiles.h"
#include "app_packs.h"
#include "app_panels.h"
#include "app_platform.h"
#include "app_playback.h"
#include "app_playlists.h"
#include "app_pong.h"
#include "app_radio.h"
#include "app_search_online.h"
#include "app_settings.h"
#include "app_tools.h"
#include "app_ui.h"
#include "app_web.h"
#include "archive.h"
#include "atmosphere.h"
#include "audio_kernels.h"
#include "backup.h"
#include "battery.h"
#include "cord.h"
#include "cover_fade.h"
#include "coverupload.h"
#include "customcover.h"
#include "discart.h"
#include "discord.h"
#include "headsets.h"
#include "helpers.h"
#include "listenbrainz.h"
#include "metadata_fetch.h"
#include "migration.h"
#include "musicbrainz.h"
#include "mystery_door.h"
#include "online_search.h"
#include "packs.h"
#include "rediscover.h"
#include "speakers.h"
#include "steam.h"
#include "tag_parse.h"
#include "tag_suggest.h"
#include "textcase.h"
#include <algorithm>

// --- AVX2 kernel stubs (never called: FastAudioKernels() is false in lite) --------------------------
namespace nativeaudio {
void ApeFirChunkAvx2(int16_t*, int16_t*, int16_t*, unsigned, unsigned, bool, unsigned&, int32_t*, size_t) {}
int32_t ApeFilterAvx2(int16_t*, const int16_t*, const int16_t*, unsigned, int) { return 0; }
void AudioSbrQmfWindowAnaAvx2(const float*, const float*, float*) {}
void AudioSbrQmfWindowSynAvx2(const float*, const float*, float*) {}
void AudioFftAvx2(float*, const float*, const float*, unsigned, bool) {}
void AudioFft15Avx2(float*, float*, const float*, const float*, unsigned, bool) {}
void AudioMdctFoldAvx2(float*, const float*, const float*, const float*, const unsigned*, unsigned, unsigned, bool) {}
void AudioMdctPostAvx2(const float*, const float*, float*, unsigned, unsigned) {}
void AudioAacLongWindowAvx2(const float*, const float*, const float*, const float*, float*, float*) {}
void TtaFilterBlockAvx2(int32_t*, int32_t*, int32_t*, int32_t&, int32_t&, int32_t*, size_t, unsigned, unsigned, unsigned) {}
uint32_t TtaFilterAvx2(int32_t*, const int32_t*, const int32_t*, int32_t, uint32_t) { return 0; }
void WavPackPredictAvx2(int32_t*, size_t, int, int*, int, const int32_t (*)[8]) {}
size_t AudioCrc16FoldAvx2(const uint8_t*, size_t, uint8_t*) { return 0; }
void AudioMpegSynthesisAvx2(const float*, float*, unsigned, const float*, float*) {}
void AudioMpegSynthesis18Avx2(const float*, float*, unsigned&, const float*, float*) {}
void AudioMpegLong8Avx2(const float*, unsigned, float*, float*, const float*, const float*, const float*, const float*) {}
void AudioSilkResampleStereoAvx2(const int16_t*, const int16_t*, size_t, uint32_t, const int16_t*, float*) {}
void AudioResamplePrepareAvx2(float*, unsigned, unsigned) {}
void AudioResampleLayoutAvx2(float*, unsigned, unsigned) {}
void AudioResampleAvx2(const float*, const float*, unsigned, size_t, unsigned, unsigned, unsigned, uint64_t&, uint64_t&, float*) {}
double TruePeakAvx2(const double*, size_t, const double*, double peak) { return peak; }
}  // namespace nativeaudio

namespace cord {
struct PredictedChannel;
bool ReconstructAvx2(const PredictedChannel&) { return false; }
bool ReconstructPairAvx2(const PredictedChannel&, const PredictedChannel&) { return false; }
}  // namespace cord

// --- INI parser (used by app_custom.cpp for Layout presets) -----------------------------------------
const std::wstring* IniSection::Get(const wchar_t* key) const {
    for (const auto& [k, v] : values)
        if (k == key) return &v;
    return nullptr;
}

std::vector<IniSection> ParseIni(const std::string& bytes, bool unquote) {
    auto trim = [](std::wstring s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
        while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
        return s.substr(a, b - a);
    };
    std::wstring text;
    if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE) {
        text.resize((bytes.size() - 2) / 2);
        memcpy(text.data(), bytes.data() + 2, text.size() * 2);
    } else if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        text = FromUtf8(std::string_view(bytes).substr(3));
    } else {
        text = FromUtf8(bytes);
    }
    std::vector<IniSection> out;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(L'\n', at);
        std::wstring line = trim(text.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at));
        at = end == std::wstring::npos ? text.size() : end + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        if (line[0] == L'[' && line.back() == L']') {
            out.push_back({textcase::Fold(trim(line.substr(1, line.size() - 2))), {}});
            continue;
        }
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        if (out.empty()) out.push_back({});
        std::wstring key = textcase::Fold(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
        std::replace(key.begin(), key.end(), L' ', L'_');
        if (unquote && value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
            value = value.substr(1, value.size() - 2);
        out.back().values.emplace_back(std::move(key), std::move(value));
    }
    return out;
}

// --- Archive, Helpers, Steam, Rediscover, Tag parse/suggest, Album editions edit --------------------
bool IsArchiveFile(const std::wstring&) { return false; }
bool SplitArchivePath(const std::wstring&, std::wstring&, std::wstring&) { return false; }
std::wstring ContainerOf(const std::wstring& path) { return path; }
bool ListArchive(const std::wstring&, std::vector<std::wstring>&) { return false; }
std::shared_ptr<const std::string> ReadArchiveMember(const std::wstring&) { return nullptr; }

std::wstring HelperFileTypes() { return {}; }
std::shared_ptr<const Helper> HelperForExtension(const std::wstring&) { return nullptr; }
bool ReadHelperTags(const std::wstring&, TagData&) { return false; }
std::unique_ptr<Decoder> OpenHelperDecoder(const std::wstring&, std::wstring&) { return nullptr; }

std::vector<std::wstring> FindSteamMusicFolders(const std::atomic<bool>*, bool) { return {}; }
std::vector<SteamSong> SnapshotSteamSongs(const Library&) { return {}; }
bool PrepareSteamImport(SteamImport&, std::vector<SteamSong>, const std::atomic<bool>*) { return false; }
size_t SkipSteamDuplicates(Library&, const SteamImport&, bool) { return 0; }
bool SteamGameUninstalled(const std::wstring&) { return false; }
std::wstring SteamGameFolder(const std::wstring&) { return {}; }
std::wstring FirstSaveFolder(const std::vector<std::wstring>& folders) { return folders.empty() ? std::wstring() : folders.front(); }

std::vector<Rediscovery> FindRediscoveries(const Library&, uint32_t, size_t, size_t,
                                           const std::function<bool(TrackId)>&) { return {}; }

bool SetPreferredEdition(uint32_t, uint32_t) { return false; }
std::wstring TrackEditionLabel(TrackId) { return {}; }

// --- Backup & Migration -----------------------------------------------------------------------------
namespace backup {
bool Recover(const std::wstring&, std::wstring&) { return true; }
}  // namespace backup

namespace migration {
std::vector<std::wstring> RelocateCandidates(const Library&, const std::vector<std::wstring>&) { return {}; }
RelocateSummary PreviewRelocate(const Library&, const std::vector<std::wstring>&, const std::wstring&, const std::wstring&) { return {}; }
RelocateSummary RelocateFolder(Library&, std::map<AlbumId, AlbumMeasurement>&, std::vector<std::wstring>&, const std::wstring&, const std::wstring&) { return {}; }
TagEdit StatisticsTags(const Track&) { return {}; }
}  // namespace migration

// --- Online metadata, Cover upload, Custom cover, MusicBrainz, Online search ------------------------
namespace online {
static Settings g_liteOnlineSettings;
Settings& Config() { return g_liteOnlineSettings; }
void Start(const std::wstring&) {}
bool AnyLyricsSource() { return false; }
const wchar_t* LyricsSourceHost(LyricsSource) { return L""; }
bool FetchLyrics(const LyricsQuery&, Cancel&, LyricsFound&) { return false; }
FolderWrite WriteLrcFile(const std::wstring&, const std::string&, std::wstring&) { return FolderWrite::Failed; }
Cancel::Cancel() = default;
Cancel::~Cancel() = default;
void Cancel::Stop() {}
bool SearchableQuery(std::wstring_view) { return false; }
std::string NormalizeSearchQuery(std::wstring_view) { return {}; }
SearchReply SearchTracks(const std::string&, const import::OwnedIndex&, Cancel&, size_t,
                         const SearchFetchFn&, const SearchYtFn&) { return {}; }
}  // namespace online

namespace coverupload {
bool HostEnabled() { return false; }
void SetHostEnabled(bool) {}
void SetCommand(const std::wstring&) {}
}  // namespace coverupload

namespace customcover {
void Start(const std::wstring&) {}
std::wstring ImageFor(const std::wstring&) { return {}; }
}  // namespace customcover

namespace musicbrainz {
void Start(const std::wstring&, bool) {}
void Stop() {}
void SetEnabled(bool) {}
}  // namespace musicbrainz

// --- Scrobbling & Discord ---------------------------------------------------------------------------
namespace discord {
bool Available() { return false; }
Show Mode() { return Show::Off; }
void SetMode(Show) {}
void Update(const NowPlaying&) {}
void SetChapter(NowPlaying&, const std::vector<Chapter>&) {}
void Stop() {}
}  // namespace discord

namespace listenbrainz {
void Start(const std::wstring&, HWND, UINT) {}
void Stop() {}
bool Enabled(Service) { return false; }
bool SetToken(const std::wstring&, Service) { return false; }
void Validate(const std::wstring&) {}
bool Paused() { return false; }
void SetPaused(bool) {}
bool SendNowPlaying() { return false; }
void SetSendNowPlaying(bool) {}
void PlayingNow(const Listen&) {}
void Submit(const Listen&) {}
Status GetStatus(Service) { return {}; }
bool CurrentResult(uint64_t) { return false; }
std::wstring StoredApiKey(Service) { return {}; }
std::wstring AuthorizationUrl(Service, const std::wstring&, const std::wstring&) { return {}; }
void Authorize(Service, const std::wstring&, const std::wstring&, const std::wstring&) {}
void CancelAuthorization(Service) {}
bool FetchHistory(Service, const std::wstring&, const std::wstring&, const std::atomic<bool>&,
                  std::vector<migration::Statistics>&, std::wstring&,
                  const std::function<void(size_t, size_t)>&) { return false; }
}  // namespace listenbrainz

// --- Network speakers -------------------------------------------------------------------------------
namespace speakers {
std::vector<Speaker> Discover(unsigned) { return {}; }
std::string DeviceId(const Speaker&) { return {}; }
bool ParseDeviceId(std::string_view, Speaker&) { return false; }
Stream::~Stream() = default;
std::unique_ptr<Stream> Stream::Open(const std::string&, unsigned, bool, Callbacks,
                                     std::function<void()>, std::string& error) {
    error = "Network speakers are not included in cordinal lite.";
    return nullptr;
}
void Stream::SetActive(bool) {}
void Stream::Flush() {}
bool Stream::Failed() const { return true; }
std::string Stream::Problem() const { return {}; }
}  // namespace speakers

// --- USB HID headsets & battery (omitted from offline lite build) -----------------------------------
namespace battery {
void Watch(bool) {}
std::vector<Device> Latest() { return {}; }
std::wstring Format(const std::vector<Device>&) { return {}; }
std::wstring FormatLevels(const std::vector<Device>&) { return {}; }
}  // namespace battery

std::wstring RecognizeHeadphones(std::wstring_view) { return {}; }
std::wstring OutputProfileSection(std::wstring_view id) {
    std::wstring out = L"OutputProfile:";
    for (wchar_t c : id) out += (c == L'[' || c == L']' || c == L'\r' || c == L'\n') ? L'_' : c;
    return out;
}
struct HeadsetController::Impl {};
HeadsetController::HeadsetController() = default;
HeadsetController::~HeadsetController() = default;
void HeadsetController::Start() {}
void HeadsetController::Stop() {}
void HeadsetController::Refresh() {}
void HeadsetController::SetInterval(int) {}
HeadsetInfo HeadsetController::Snapshot() const { return {}; }
bool HeadsetController::Apply(const std::wstring&, const HeadsetChanges&) { return false; }

// --- Mystery ----------------------------------------------------------------------------------------
namespace mystery {
void LoadFun(int, uint32_t) {}
int FunToSave() { return 0; }
}  // namespace mystery

// --- app:: UI & feature lifecycle stubs -------------------------------------------------------------
namespace app {

// Themes & columns (lite keeps Follow Windows/Light/Dark and built-in columns, while preserving
// Full's PackTheme or Full-only built-in theme in settings.ini unless changed in Lite)
namespace {
bool s_liteThemePreserved = false;
ThemeMode s_liteFallbackTheme = ThemeMode::Light;
}  // namespace

ThemeMode ReadSavedTheme() {
    const ThemeMode raw = (ThemeMode)std::clamp(IniInt(L"Window", L"Theme", (int)ThemeMode::Light),
                                                0, (int)ThemeMode::Count - 1);
    const bool hasPack = !IniRead(L"Window", L"PackTheme", L"").empty();
    const ThemeMode mapped = ThemeAvailable(raw) ? raw : AvailableTheme(raw);
    s_liteThemePreserved = hasPack || !ThemeAvailable(raw);
    s_liteFallbackTheme = mapped;
    return mapped;
}
void WriteSavedTheme(ThemeMode mode) {
    if (s_liteThemePreserved && mode == s_liteFallbackTheme) return;
    s_liteThemePreserved = false;
    IniWrite(L"Window", L"Theme", std::to_wstring((int)mode));
    if (!IniRead(L"Window", L"PackTheme", L"").empty()) IniDelete(L"Window", L"PackTheme");
}
int ColumnTotal() { return ui::kColumnCount; }
const ui::Column& ColumnAt(int type) {
    static const ui::Column none{L"", 100, L"", L"", ui::kAlignLeft};
    return (type >= 0 && type < ui::kColumnCount) ? ui::kColumns[type] : none;
}

// Waveform look (lite uses default palette colors)
COLORREF WaveformPlayingColor() {
    if (Rgb pref = PreferredWaveColor(); pref != kNoRgb) return Ref(pref);
    return Ref(P().accent);
}
COLORREF WaveformRestColor() {
    if (g.fullLiveWaveform && LiveWaveformShown()) return WaveformPlayedColor();
    return Ref(P().faint);
}
void LoadWaveLook() {}
void AppendWaveLookMenu(HMENU) {}
void UpdateWaveLookMenu(HMENU) {}
bool WaveLookCommand(int) { return false; }
int WaveStyleIndex() { return 0; }
void SetWaveStyle(int) {}
bool WaveMoving() { return false; }
void SetWaveMoving(bool) {}
bool WaveGlow() { return false; }
void SetWaveGlow(bool) {}
bool WaveBlack() { return false; }
void SetWaveBlack(bool) {}
bool WaveDeltaruneColors() { return false; }
void SetWaveDeltaruneColors(bool) {}

// Apollo & Foobar alternate layouts
const int ApolloOpacityTable[5] = {100, 90, 80, 70, 60};
bool ApolloMode() { return false; }
int ApolloSkin() { return 0; }
void SetApolloSkin(int) {}
bool ApolloAnalyzer() { return false; }
void SetApolloAnalyzer(bool) {}
bool ApolloScope() { return false; }
void SetApolloScope(bool) {}
int ApolloOpacity() { return 100; }
void SetApolloOpacity(int) {}
std::wstring ApolloWindowTitle() { return L"cordinal lite"; }
void LayoutApollo(HDWP&, RECT) {}
void ApolloSync() {}
void ApolloTheme() {}
void ApolloTick() {}
void ApolloStatus() {}
void PaintApolloChrome(HDC) {}
void ApolloPaintHeader(HWND, HDC) {}
void ApolloDrawTrackIcon(HDC, const RECT&) {}
void ApolloDrawStatusPart(const DRAWITEMSTRUCT*) {}
LRESULT ApolloDrawTrackbar(NMCUSTOMDRAW*) { return CDRF_DODEFAULT; }
bool ApolloContextMenu(HWND, POINT) { return false; }
bool ApolloField(TrackId, const std::wstring&, std::wstring&) { return false; }
void ForgetApolloProbes() {}

bool FoobarMode() { return false; }
int FoobarView() { return 0; }
void SetFoobarView(int) {}
void LayoutFoobar(HDWP&, RECT) {}
void FoobarSync() {}
void FoobarTheme() {}
void FoobarTick() {}
void FoobarFoldersChanged() {}
void PaintFoobarChrome(HDC) {}
void DrawFoobarButton(const DRAWITEMSTRUCT*) {}
void DrawFoobarHeader(HDC, int, RECT) {}
void DrawFoobarCover(HDC, int, RECT) {}
RECT FoobarSliderTrack(HWND) { return {}; }
unsigned FoobarCoverRows() { return 0; }

bool SpotifyMode() { return false; }
void SpotifySync() {}
void LayoutSpotify(HDWP&, RECT) {}
void PaintSpotifyChrome(HDC) {}
bool SpotifyChromeMouse(UINT, POINT) { return false; }
bool SpotifyChromeSetCursor(POINT) { return false; }
void SpotifyTheme() {}
void SpotifyFonts() {}
void SpotifyTrimMemory() {}
void SpotifyUnloadVisuals() {}
void SpotifySearchChanged() {}
void SpotifySearchTimer() {}
bool SpotifyHandleKey(UINT, bool) { return false; }
void SpotifyOpenPlayingAlbum() {}
void SpotifyOpenPlayingArtist() {}
void SpotifyOpenArtist(const std::string&) {}
void SpotifyOpenAlbum(const std::string&, const std::string&) {}
void SpotifyTogglePlayingHeart() {}
bool SpotifyShowCordinalUi() { return false; }
void SetSpotifyShowCordinalUi(bool) {}
void SpotifyTrackStarted() {}
void SpotifyNotifyTrackSaved(TrackId) {}
void SpotifyOnlineChanged() {}
void OnSpotifyMessage(WPARAM, LPARAM) {}
void StopSpotify() {}
void SpotifyQueueDownload(const online::SearchTrack&, bool) {}
void SpotifyQueueDownloadAlbum(const WebFetchTrackList&) {}
void SpotifyQueueDownloadPlaylist(const std::string&, const std::vector<online::SearchTrack>&) {}
size_t SpotifyCoverCacheSize() { return 0; }
int SpotifyActivePageKind() { return -1; }
bool SpotifyCanGoBack() { return false; }
bool SpotifyCanGoForward() { return false; }
void SpotifyTestGoBack() {}
void SpotifyTestGoForward() {}
void SpotifyTestOpenAlbum(const std::string&, const std::string&) {}
void SpotifyTestOpenArtist(const std::string&) {}
void SpotifyTestSetCover(const std::string&) {}

// Big mode & floating panels
void LayoutBig(HDWP&, RECT) {}
void PaintBig(HDC) {}
bool BigMouse(UINT, WPARAM, LPARAM) { return false; }
bool BigSetCursor() { return false; }
bool PanelOpen(int) { return false; }
void TogglePanel(int) {}
void LoadPanels() {}
void ResetPanels() {}

// Packs & Helpers
void LoadPacks(bool) {}
HMENU PacksMenu() { return nullptr; }
bool PackCommand(int) { return false; }
void AppendPackThemes(HMENU) {}
void AppendPackColumnSets(HMENU) {}
void AppendPackAutoPlaylists(HMENU) {}
void AppendPackAccelerators(std::vector<ACCEL>&) {}
void RegisterPackHotkeys() {}
bool PackHotkey(int) { return false; }
bool PackField(TrackId, const std::wstring&, std::wstring&) { return false; }
std::wstring PackColumnName(int) { return {}; }
int PackColumnType(const std::wstring&) { return -1; }
const Pack* PackFormatOwner(int) { return nullptr; }
const PackGroups* PackGroupLook() { return nullptr; }
void ApplyPackFormats() {}
std::vector<const PackPreset*> PackPresets() { return {}; }
std::vector<const PackLayout*> PackLayoutPresets() { return {}; }
std::vector<std::wstring> TakePacks(const std::vector<std::wstring>& paths) { return paths; }

void LoadHelpers(bool) {}
void StopHelpers() {}
HMENU HelpersMenu() { return nullptr; }
void AppendHelperTools(HMENU, bool) {}
void UpdateHelperMenu(HMENU) {}
bool HelperMenuCommand(int) { return false; }
bool HelperTimer(UINT_PTR) { return false; }
void OnHelperMessage(WPARAM, LPARAM) {}
std::wstring HelperDecoding(TrackId) { return {}; }
std::wstring HelperToolRunning() { return {}; }
std::wstring HelperToolStatus() { return {}; }
std::wstring HelperCancelText() { return {}; }
int HelperToolIndex() { return -1; }

// Web server & Send to phone
void InitWebServer() {}
void StopWebServer() {}
void ShowWebServer() {}
void OpenWebPlayer() {}
void WebTick() {}
void InvalidateWebLibrary() {}
bool WebDialogMessage(MSG*) { return false; }
bool WebStartsWithCordinal() { return false; }
void SetWebStartsWithCordinal(bool) {}
void ApplyWebStart() {}

bool SendToPhoneBusy() { return false; }
bool SendToPhoneCommand(int) { return false; }
bool SendToPhoneDialogMessage(MSG*) { return false; }
void OnSendToPhoneMessage(WPARAM, LPARAM) {}
void StopSendToPhone() {}

// Online metadata, covers, lyrics, search, discovery, radar, artist info, chapters, webfetch
bool CoverFetchBusy() { return false; }
bool CoverSearchDialogMessage(MSG*) { return false; }
bool CoverContextMenu(HWND, POINT) { return false; }
bool IsCoverImageFile(const std::wstring&) { return false; }
void DropCover(const std::wstring&, POINT) {}
void OnCoverFetchMessage(WPARAM, LPARAM) {}
void AutoCoverMaybe() {}
void ClearAutoCoverMissFor(const std::vector<TrackId>&) {}
void FetchMissingCovers() {}
void CancelCoverFetch() {}
void StopCoverFetch() {}
void ShowCoverSearch(const std::vector<TrackId>&, std::function<void(const std::string&)>) {}
void ShowCoverMenuForTrack(TrackId, POINT) {}
void ChooseCoverFile(const std::vector<TrackId>&) {}
void PasteCover(const std::vector<TrackId>&) {}
bool ClipboardMayHoldCover() { return false; }
bool HasCustomCover(const std::vector<TrackId>&) { return false; }
void RestoreOriginalCovers(const std::vector<TrackId>&) {}
void OnlineSettingsChanged() {}

bool ArtistInfoDialogMessage(MSG*) { return false; }
void ShowArtistInfo() {}
void StopArtistInfo() {}
void OnArtistPlayMessage(WPARAM, LPARAM) {}

void CreateOnlineSearch(HWND) {}
bool OnlineSearchVisible() { return false; }
bool OnlineSearchFocus() { return false; }
bool OnlineSearchActivateDefault() { return false; }
int OnlineSearchWantedHeight(int) { return 0; }
HWND OnlineSearchWindow() { return nullptr; }
void OnlineSearchQueryChanged(const std::wstring&) {}
void OnlineSearchSettingChanged() {}
void OnlineSearchTimer() {}
void OnlineSearchTrimMemory() {}
void OnlineSearchViewUpdated() {}
void OnOnlineSearchMessage(WPARAM, LPARAM) {}
void OnOnlineResolveMessage(WPARAM, LPARAM) {}
void StopOnlineSearch() {}
void OnlineSearchPlay(const online::SearchTrack&, bool, bool) {}
const import::OwnedIndex& OnlineSearchOwnedSnapshot() {
    static const import::OwnedIndex empty;
    return empty;
}
bool OnlineBrowseActive() { return false; }
bool OnlineBrowseExpanded() { return false; }
bool OnlineBrowseTabOpen() { return false; }
HWND OnlineBrowseTab() { return nullptr; }
HWND OnlineBrowseView() { return nullptr; }
size_t OnlineBrowseCount() { return 0; }
void ActivateOnlineBrowse(bool) {}
void CloseOnlineBrowse() {}
void LeaveOnlineBrowse() {}
void DrawOnlineBrowseTab(const DRAWITEMSTRUCT*) {}
void OnlineBrowseFocus() {}
void OnlineBrowseFonts() {}
void OnlineBrowseSearchChanged() {}
void OnlineBrowseSearchNow() {}
void OnlineBrowseUnloadVisuals() {}

bool DiscoverCanKeep() { return false; }
bool DiscoverIsPreview(TrackId) { return false; }
bool DiscoverKeepTrack(TrackId, std::wstring*) { return false; }
void DiscoverKeep() {}
void DiscoverMaybe() {}
void DiscoverRemap(const std::vector<TrackId>&) {}
void DiscoverShutdown() {}
void DiscoverTick() {}
void DiscoverTrackStarted() {}
void OnDiscoverMessage(WPARAM, LPARAM) {}

bool ReleaseRadarDialogMessage(MSG*) { return false; }
void ShowReleaseRadar() {}
bool WebFetchDialogMessage(MSG*) { return false; }
void ShowWebFetch() {}
void StopWebFetch() {}
bool AlbumTaggerDialogMessage(MSG*) { return false; }
void ShowAlbumTagger(const std::vector<TrackId>&) {}
void MusicBrainzTick() {}

void FindChaptersOnline(TrackId) {}
void OnlineChaptersCleared(TrackId) {}
void OnlineChaptersMaybe() {}
void OnlineChaptersShutdown() {}
void OnOnlineChaptersMessage(LPARAM) {}

// Radio
void CreateRadio(HWND) {}
void DestroyRadio() {}
bool RadioActive() { return false; }
bool RadioPlaying() { return false; }
bool RadioTabOpen() { return false; }
HWND RadioTab() { return nullptr; }
HWND RadioView() { return nullptr; }
size_t RadioCount() { return 0; }
std::vector<HWND> RadioTabStops() { return {}; }
std::wstring RadioSongTitle() { return {}; }
std::wstring RadioStationName() { return {}; }
void ActivateRadio() {}
void CloseRadio() {}
void LeaveRadio() {}
void DrawRadioTab(const DRAWITEMSTRUCT*) {}
void RadioCancelPlayback() {}
void RadioFocus() {}
void RadioFonts() {}
void RadioPlaySelected() {}
void RadioSearch() {}
void RadioSearchChanged() {}
void RadioTick() {}
bool RadioEngineEvent(EngineEvent, uint64_t) { return false; }

// Library extras UI (editions, maker, organize, lint, duplicates, tag parser, shelf)
void CreateShelf(HWND) {}
void DestroyShelf() {}
HWND ShelfTab() { return nullptr; }
HWND ShelfView() { return nullptr; }
bool ShelfActive() { return false; }
bool ShelfTabOpen() { return false; }
size_t ShelfDiscCount() { return 0; }
size_t ShelfTrayCount() { return 0; }
void ActivateShelf() {}
void LeaveShelf() {}
void ToggleShelf() {}
void ShelfSendToDiscTray(const std::vector<TrackId>&, bool) {}
void ShelfShowTrackOnShelf(TrackId) {}
void ShelfAssignTracksToShelf(const std::vector<TrackId>&, const std::wstring&) {}
void ShelfPromptNewShelfAndAssign(const std::vector<TrackId>&) {}
std::vector<std::wstring> ShelfCustomNames() { return {}; }
void DrawShelfTab(const DRAWITEMSTRUCT*) {}
void ShelfSearchChanged() {}
void ShelfFonts() {}
void ShelfThemeChanged() {}
void ShelfTick() {}
void ShelfUnloadVisuals() {}
void OnShelfArtMessage() {}
bool ShelfDropFiles(HDROP, POINT) { return false; }
bool ShelfDialogMessage(MSG*) { return false; }
void ShelfFocus() {}
bool ShelfPlayerCoverDisc() { return false; }
void ShelfSetPlayerCoverDisc(bool) {}
bool ShelfPaintPlayerCoverDisc(uint32_t*, int, int, RECT, const ArtImage&, Rgb, float, bool, bool) { return false; }
bool AlbumMakerDialogMessage(MSG*) { return false; }
void ShowAlbumMaker(const std::vector<TrackId>&) {}
bool EditionCommand(int) { return false; }
bool EditionDialogMessage(MSG*) { return false; }
void AppendEditionMenu(HMENU) {}
void UpdateEditionMenu(HMENU) {}
void ShowAlbumEditionsDialog(uint32_t) {}
void ShowEditionComparisonDialog(uint32_t, uint32_t, uint32_t, uint32_t) {}
void AlbumGroupChangedInApp() {}
void AlbumGroupingTick() {}
void RequestAlbumGrouping() {}
bool OrganizeBusy() { return false; }
bool OrganizeDialogMessage(MSG*) { return false; }
bool OrganizeUsing(TrackId) { return false; }
void ShowOrganize(const std::vector<TrackId>&) {}
void OnOrganizeDone(LPARAM) {}
void StopOrganizer() {}
void UndoOrganize() {}
bool LintDialogMessage(MSG*) { return false; }
void ShowLint() {}
void StopLint() {}
bool DuplicatesDialogMessage(MSG*) { return false; }
void ShowDuplicates() {}
void StopDuplicates() {}
void DuplicatesMeasured() {}

// Collections, Backup, Migration
bool BackupBusy() { return false; }
bool BackupDialogMessage(MSG*) { return false; }
std::wstring BackupStatus() { return {}; }
void BackUpProfile() {}
void RestoreProfile() {}
void FinishProfileRestore() {}
void CancelBackup() {}
void StopBackup() {}
void OnBackupMessage(LPARAM) {}
bool CollectionBusy() { return false; }
bool CollectionRunning() { return false; }
std::wstring CollectionCancelText() { return {}; }
void ExportCollection() {}
void ImportCollection() {}
void CancelCollection() {}
void StopCollection() {}
void OnCollectionMessage(WPARAM, LPARAM) {}
bool CanUndoMigration(std::wstring&) { return false; }
uint64_t NewestMigrationTime() { return 0; }
void ImportPlaybackStatistics() {}
void PreviewImportedStatistics(const std::wstring&, migration::ImportBundle) {}
void UndoLastMigration() {}

// iPod, Convert, Rip, Copy, Sync
bool IpodBusy() { return false; }
bool IpodDialogMessage(MSG*) { return false; }
void ShowIpod() {}
void StopIpod() {}
void OnIpodMessage(WPARAM, LPARAM) {}

void InitConvert() {}
bool ConvertBusy() { return false; }
bool ConvertCommand(int) { return false; }
bool ConvertDialogMessage(MSG*) { return false; }
bool ConvertUsing(TrackId) { return false; }
void UpdateConvertMenu(HMENU) {}
void StopConverter() {}
void OnConvertMessage(WPARAM, LPARAM) {}

bool RipBusy() { return false; }
bool RipCommand(int) { return false; }
bool RipDialogMessage(MSG*) { return false; }
void StopRipper() {}
void OnRipMessage(WPARAM, LPARAM) {}

bool CopyBusy() { return false; }
bool CopyCommand(int) { return false; }
bool CopyDialogMessage(MSG*) { return false; }
void StopCopier() {}
void OnCopyMessage(WPARAM, LPARAM) {}

void ShowSync() {}
void SyncFinish() {}
void SyncLibrarySaved() {}
void SyncTick(bool) {}

// Games, Points UI, Review, Deltarune/Fountain/Mystery
void ShowGames(int) {}
void ShowCirclePong() {}
void CirclePongSyncSettings() {}
void CirclePongTheme() {}
void ShowPoints() {}
void CreatePointsChip(HWND) {}
void AnimatePointsChip() {}
void AnnouncePoints(const PointsAward&) {}
void ShowReview(bool) {}
void ToggleLeanBack() {}
void LeanBackTick() {}
void SizeLeanPanel() {}
bool LeanLyrics() { return false; }
HWND LeanBackWindow() { return nullptr; }
bool LeanPanelCommand(int) { return false; }
bool PlayGameSound(Sfx, float) { return false; }
std::vector<float> LoadGameSound(int, unsigned&) { return {}; }
bool PlayPackThemeSound(Sfx, float) { return false; }
bool RoboticSounds() { return false; }
void SetRoboticSounds(bool) {}
void ToggleRoboticSounds() {}
void MessageBlip() {}
bool FountainShown() { return false; }
bool FountainStep(UINT_PTR) { return false; }
void FountainWake() {}
void PaintFountain(HDC, const RECT&, int, int, double) {}
void CloseMysteryOverlay() {}
void ResizeMysteryOverlay() {}
void OnMysteryHallwayStep() {}
void OnMysterySearchWhisper(std::wstring_view) {}

}  // namespace app

#endif  // CORDINAL_LITE
