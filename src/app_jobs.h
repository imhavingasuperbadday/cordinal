// Declarations of the background jobs and their UI-side handlers, implemented in app_workers.cpp
// (tag reading, ReplayGain) and app_memory.cpp (compaction). The worker entry points run off the UI
// thread; the Accept*/On*/Finish* functions run on it and consume the workers' posted payloads.
#pragma once
#include "app_state.h"

namespace app {

bool ScanInProgress();

void QueueTags(const std::vector<TrackId>& ids);
// After LoadState. The tag thread starts only when a batch is already waiting or a later
// batch is dispatched. QueueTags does not start it, so a test can drain the queue itself.
void ArmTagWorker(HWND hwnd);
void AcceptTagBatch(std::vector<TagResult>* results);
void TagWorker(HWND hwnd);
float RgGainFor(TrackId id);
float RgGainForEstimate(TrackId id, double lufs);
void ReplayGainEqTick();
void RefreshGains(bool includePlaying = true);
void RgWorker(HWND hwnd, std::vector<TrackPath> items, std::vector<std::pair<uint64_t, uint64_t>> sizeAndTime,
              unsigned generation, bool background);
void UpdateAlbumGains(const std::vector<TrackId>& ids);
// Compaction remaps the saved measurements; only their derived cache needs resetting then.
void ForgetAlbumDynamics(bool keepMeasurements = false);
void ScanReplayGain(const std::vector<TrackId>& ids);
void MaybeAutoMeasure(bool priority);
// Bounded background batch: upcoming tracks first, then their albums and the library.
std::vector<TrackId> AutoMeasureTracks(const std::vector<TrackId>& upcoming, size_t limit,
                                       bool includeTempo = false);
void CancelReplayGain();
void ClearReplayGain(const std::vector<TrackId>& ids);
void WriteReplayGainTags(const std::vector<TrackId>& ids);
// Ratings and play counts into the files' tags (migration::StatisticsTags), journaled for undo.
void WriteStatisticsTags(const std::vector<TrackId>& ids);
void AddPaths(const std::vector<std::wstring>& inputs, bool playFirst);
void LoadArtFor(TrackId id, bool refresh = false);
void ReleaseHiddenArt();  // Lightweight mode with no visible window: drops decoded cover pixels
void EnsureVisibleArt();  // reloads cover pixels if they were dropped while hidden
// The cover's change to the next one (cover_fade.h), app_art.cpp. PaintArtFade draws the cover square `r`
// while a change is under way (the outgoing cover until the next arrives, then the frames) and returns
// true; otherwise it draws nothing. `tile` names the placeholder the change ends on when there is no art.
bool PaintArtFade(HDC dc, const RECT& r, const std::wstring& tile);
bool ArtFadeTimer(WPARAM id);  // WM_TIMER on g.hwnd: true when it was the change's frame timer
bool ArtFadeActive();          // waiting for the next cover or running
void AppendFiles(int playlist, const std::vector<std::wstring>& files, bool playFirst);
void OnImportResult(LPARAM lp);
bool NoteUnwatchedFolders(const std::vector<std::wstring>& folders);
void WatchImportedFolders();
void OnArtResult(LPARAM lp);
void StopBackgroundJobs();
void CompactLibrary();
void FinishReplayGain(WPARAM wp, LPARAM lp);

}  // namespace app
