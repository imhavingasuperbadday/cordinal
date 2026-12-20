// Playback control, playback order, now-playing strip and status bar; also the queue, the token
// bookkeeping that ties a play request to its playlist slot, and the listening statistics that
// count plays and skips. Runs on the UI thread: the engine's WM_ENGINE messages arrive through
// OnEngineEvent, and UI ticks call UpdateStatus/WaveformTick from MainTick.
#include "app.h"
#include "app_apollo.h"
#include "app_packs.h"
#include "app_shelf.h"
#include "app_search_online.h"
#include "app_helpers.h"
#include "app_discover.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include "asio.h"
#include "atmosphere.h"
#include "audio_output.h"
#include "battery.h"
#include "status_line.h"
#include "cue.h"
#include "discart.h"
#include "game_music.h"
#include "peaks.h"
#include "playlog.h"
#include "speakers.h"
#include "taste.h"

#include <array>

namespace app {

// The last requested seek preview: held by UpdateStatus until the engine agrees (RequestSeek).
static double s_seekTo = -1;
static ULONGLONG s_seekUntil = 0;

// The preview belongs to the track it was asked for: a new track starts at its own position, and
// holding the old target there would show its first half-second at the wrong spot.
static void CancelSeekPreview() {
    s_seekTo = -1;
    s_seekUntil = 0;
}

namespace {
void FeelTick();
}

PlayItem MakeItem(unsigned long long token, TrackId id) {
    PlayItem item{token, g_lib.Path(id), RgGainFor(id), g_lib[id].Duration()};
    item.estimate = g.rgOn && g.rgEstimate && g_lib[id].rgTrackGain == kNoGain && g_lib[id].rgAlbumGain == kNoGain;
    // A song of a game-music file (NSF, GBS...) is chosen by the decoder, not by a range.
    if (IsSubtrack(item.path) && !IsGameMusicFile(item.path)) {
        // A CUE track plays its slice of the file. If the sheet is gone, start -1 makes the engine
        // report an error rather than play the whole file.
        double start = 0, end = 0;
        if (SubtrackRange(item.path, start, end)) {
            item.start = start;
            item.end = end;
            item.duration = end > 0 ? end - start : item.duration;
        } else {
            item.start = -1;
        }
    }
    // Section marks use the track's own timeline, including for CUE slices. Keep that timeline
    // intact so waveform marks, lyrics, seeking and resume all use the same positions.
    Region region = RegionOf(id);
    if (region.on && region.start >= 0 && region.end - region.start > 0.05 && item.start >= 0 &&
        (item.duration <= 0 || region.end <= item.duration)) {
        item.loopStart = region.start;
        item.loopEnd = region.end;
    }
    return item;
}

// Issues a fresh token for `id` in playlist `pl`. Tokens are the engine's handle on a track; the
// map keeps the playlist slot for the answer to SetNext, and is pruned of entries too old to be
// referenced (the current and decoding tokens are always kept).
unsigned long long NewToken(TrackId id, int pl, uint32_t index) {
    EnsurePlaylistIdentities();
    unsigned long long token = g.nextToken++;
    g.tokens[token] = {id, pl};
    g.tokens[token].playlistIdentity = pl >= 0 && pl < (int)g.playlists.size() ? g.playlists[pl].identity : 0;
    g.tokens[token].index = index == UINT32_MAX ? (uint32_t)IndexIn(pl, id) : index;
    if (g.tokens.size() > 64)  // forget tokens that can no longer be referenced
        for (auto it = g.tokens.begin(); it != g.tokens.end();)
            // resumeToken is looked up again when its TrackStarted arrives; dropping it here
            // would leave playback running with no track attached.
            it = (it->first + 32 < token && it->first != g.playingToken && it->first != g.decodingToken &&
                  it->first != g.resumeToken)
                     ? g.tokens.erase(it)
                     : std::next(it);
    return token;
}

// Where `token` sits in `playlist` now, or -1 if the playlist changed under it. An anchored token
// (one made for the queue) tracks the slot it was queued after, so edits to the playlist don't
// derail it.
int TokenIndex(unsigned long long token, int playlist) {
    if (playlist < 0 || playlist >= (int)g.playlists.size()) return -1;
    auto it = g.tokens.find(token);
    if (it == g.tokens.end() || it->second.pl != playlist) return -1;
    const auto& info = it->second;
    const auto& items = g.playlists[playlist].items;
    uint32_t index = info.anchor != kNone ? info.anchorIndex : info.index;
    TrackId id = info.Position();
    return index < items.size() && items[index] == id ? (int)index : -1;
}

// The row to mark and to scroll to. A queued token's own index stays on the track it is playing;
// its anchor, which TokenIndex reports, is only where the playlist resumes afterwards.
int PlayingIndex(unsigned long long token, int playlist) {
    if (playlist < 0 || playlist >= (int)g.playlists.size()) return -1;
    auto it = g.tokens.find(token);
    if (it == g.tokens.end() || it->second.pl != playlist) return -1;
    const auto& items = g.playlists[playlist].items;
    uint32_t index = it->second.index;
    return index < items.size() && items[index] == it->second.id ? (int)index : -1;
}

// Playlist entries were removed/reordered: `mapping` gives each old slot its new one (UINT32_MAX
// when gone). Tokens for that playlist are re-pointed; one whose track vanished gets a `following`
// slot, so the queue can still continue sensibly.
void RemapOccurrences(int playlist, const std::vector<uint32_t>& mapping) {
    for (auto& [token, info] : g.tokens) {
        if (info.pl != playlist) continue;
        uint32_t old = info.anchor != kNone ? info.anchorIndex : info.index;
        if (old == UINT32_MAX) old = info.following;
        info.index = info.index < mapping.size() ? mapping[info.index] : UINT32_MAX;
        info.anchorIndex = info.anchorIndex < mapping.size() ? mapping[info.anchorIndex] : UINT32_MAX;
        info.radioNext = info.radioNext < mapping.size() ? mapping[info.radioNext] : UINT32_MAX;
        info.following = UINT32_MAX;
        if (TokenIndex(token, playlist) < 0 && old != UINT32_MAX) {
            for (size_t i = old; i < mapping.size(); ++i)
                if (mapping[i] != UINT32_MAX) { info.following = mapping[i]; break; }
            if (info.following == UINT32_MAX)
                info.following = (uint32_t)std::count_if(mapping.begin(), mapping.end(), [](uint32_t i) { return i != UINT32_MAX; });
        }
    }
    g.shuffleQueue.clear();
    g.shuffleStarted = false;
}

// A weighted draw from `items` for Autoplay and its taste picks: the weights follow
// `from`, which can't be drawn itself, and failed tracks are out. With `skipQueued` the queue and the
// playing track are out too. -1 when nothing can be drawn.
int DrawLikeThis(const std::vector<TrackId>& items, TrackId from, bool skipQueued) {
    int n = (int)items.size();
    auto weights = OrderWeights(g_lib, items, from, UnixNow(), true);
    size_t recent = std::min<size_t>(5, g.history.size());
    double total = 0;
    for (int i = 0; i < n; ++i) {
        if (items[i] == from || items[i] >= g_lib.Count() || g_lib[items[i]].Failed() ||
            (skipQueued && (items[i] == g.playing || QueuePosition(items[i]))))
            weights[i] = 0;
        // A short memory stops two strong transitions from trapping radio in a tiny loop.
        if (std::find(g.history.rbegin(), g.history.rbegin() + recent, items[i]) != g.history.rbegin() + recent)
            weights[i] *= 0.15;
        total += weights[i];
    }
    if (total <= 0) return -1;
    double draw = std::generate_canonical<double, 53>(g.rng) * total;
    for (int i = 0; i < n; ++i)
        if (weights[i] > 0 && (draw -= weights[i]) < 0) return i;
    return -1;
}

// Index of the track after `fromToken` in its playlist, honoring the playback order.
int ComputeNext(unsigned long long fromToken, bool manual, int& plOut) {
    int pl = g.active;
    auto it = g.tokens.find(fromToken);
    if (it != g.tokens.end()) {
        if (it->second.pl < 0 || it->second.pl >= (int)g.playlists.size()) return -1;
        pl = it->second.pl;
    }
    plOut = pl;
    auto& items = g.playlists[pl].items;
    int n = (int)items.size();
    if (n == 0) return -1;
    int cur = TokenIndex(fromToken, pl);
    if (cur < 0 && it != g.tokens.end() && it->second.following != UINT32_MAX && !g.shuffle && !g.radio) {
        uint32_t next = it->second.following;
        return next < items.size() ? (int)next : g.repeat == Repeat::Off ? -1 : 0;
    }
    if (g.repeat == Repeat::One && !manual && cur >= 0) return cur;
    if (g.radio) {
        // Cache by request token: gapless lookahead and repeated NeedNext must offer the same
        // track. Picks stay within the source playlist, and the explicit queue still comes first.
        if (it != g.tokens.end() && it->second.radioNext < items.size()) return (int)it->second.radioNext;
        TrackId from = it != g.tokens.end() ? it->second.id : kNone;
        int pick = DrawLikeThis(items, from, false);
        if (pick < 0 && cur >= 0 && items[cur] < g_lib.Count() && !g_lib[items[cur]].Failed()) pick = cur;
        if (it != g.tokens.end()) it->second.radioNext = (uint32_t)pick;
        return pick;
    }
    if (!g.shuffle) {
        if (cur + 1 < n) return cur + 1;
        return g.repeat != Repeat::Off ? 0 : -1;
    }
    // Keep positions until they play, so re-answering offers the same occurrence.
    if (g.shufflePl != pl) {
        g.shuffleQueue.clear();
        g.shufflePl = pl;
        g.shuffleStarted = false;
    }
    if (!g.shuffleStarted ||
        (fromToken != g.shuffleToken && (it == g.tokens.end() || (!it->second.queued && it->second.chainStart == kNone)))) {
        auto occurrence = std::find(g.shuffleQueue.begin(), g.shuffleQueue.end(), (uint32_t)cur);
        if (g.shuffle == kShuffleAlbums && g.shuffleStarted) {
            // A manual jump continues from that album's position in this pass. If it already
            // played, start afresh there so the rest of that album still stays in sequence.
            if (occurrence != g.shuffleQueue.end()) g.shuffleQueue.erase(occurrence, g.shuffleQueue.end());
            else { g.shuffleQueue.clear(); g.shuffleStarted = false; }
        } else if (occurrence != g.shuffleQueue.end()) g.shuffleQueue.erase(occurrence);
        g.shuffleToken = fromToken;
    }
    for (int pass = 0; pass < 2; ++pass) {
        while (!g.shuffleQueue.empty()) {
            uint32_t k = g.shuffleQueue.back();
            if (k < items.size()) return (int)k;
            g.shuffleQueue.pop_back();  // removed from the playlist since the pass began
        }
        if (g.shuffleStarted && g.repeat == Repeat::Off) return -1;
        if (g.shuffle == kShuffleAlbums) {
            ShuffleAlbums(g.shuffleQueue, items, g.rng, g.shuffleStarted ? -1 : cur);
            if (!g.shuffleStarted && cur >= 0)
                g.shuffleQueue.erase(g.shuffleQueue.begin(),
                    std::find(g.shuffleQueue.begin(), g.shuffleQueue.end(), (uint32_t)cur) + 1);
            std::reverse(g.shuffleQueue.begin(), g.shuffleQueue.end());
        } else {
            std::vector<double> weights;
            if (g.taste || g.skipAwareShuffle)
                weights = OrderWeights(g_lib, items, kNone, UnixNow(), g.taste);
            ShuffleTracks(g.shuffleQueue, items, g.rng, g.shuffleStarted ? -1 : cur,
                          weights.empty() ? nullptr : &weights);
            std::reverse(g.shuffleQueue.begin(), g.shuffleQueue.end());
        }
        g.shuffleStarted = true;
    }
    return cur >= 0 ? cur : 0;  // a playlist of one track, repeating
}

// The next few tracks likely to play, soonest first: the queue, then the playing playlist in
// playback order (the shuffle pass's next positions). For measuring ReplayGain ahead of time;
// it changes nothing, unlike ComputeNext.
std::vector<TrackId> UpcomingTracks() {
    constexpr size_t kAhead = 3;
    std::vector<TrackId> out;
    if (TrackId follow = FollowUpAfter(g.playingToken, false); follow != kNone) out.push_back(follow);
    for (TrackId id : g.queue) {
        if (out.size() >= kAhead) return out;
        out.push_back(id);
    }
    const int pl = g.playingPl;
    if (pl < 0 || pl >= (int)g.playlists.size()) return out;
    const auto& items = g.playlists[pl].items;
    if (g.radio) {
        auto token = g.tokens.find(g.playingToken);
        if (token != g.tokens.end() && token->second.radioNext < items.size())
            out.push_back(items[token->second.radioNext]);
        return out;
    }
    if (g.shuffle) {
        for (auto it = g.shuffleQueue.rbegin(); it != g.shuffleQueue.rend() && out.size() < kAhead; ++it)
            if (*it < items.size() && items[*it] != g.playing) out.push_back(items[*it]);
    } else {
        int cur = TokenIndex(g.playingToken, pl);
        for (int k = cur + 1; cur >= 0 && k < (int)items.size() && out.size() < kAhead; ++k) out.push_back(items[k]);
    }
    return out;
}

// A token for playing `id` between `fromToken` and the rest of its playlist: it keeps the playlist
// and the position the playlist continues from afterwards.
static unsigned long long AnchoredToken(unsigned long long fromToken, TrackId id) {
    auto it = g.tokens.find(fromToken);
    int pl = it != g.tokens.end() ? it->second.pl : g.playingPl >= 0 ? g.playingPl : g.active;
    TrackId anchor = it != g.tokens.end() ? it->second.Position() : kNone;
    uint32_t anchorIndex = (uint32_t)TokenIndex(fromToken, pl);
    uint32_t following = it != g.tokens.end() ? it->second.following : UINT32_MAX;
    unsigned long long token = NewToken(id, pl);
    g.tokens[token].anchor = anchor;
    g.tokens[token].anchorIndex = anchorIndex;
    g.tokens[token].following = following;
    return token;
}

// The token for playing the head of the queue after `fromToken`.
unsigned long long QueuedToken(unsigned long long fromToken) {
    unsigned long long token = AnchoredToken(fromToken, g.queue.front());
    g.tokens[token].queued = true;
    return token;
}

// Always play after (Preferences > Playback): the track chosen to follow the one `fromToken` plays,
// else kNone. It comes before the queue. Repeat track still repeats, and a chain stops before it
// returns to the track it began with (or after a few links), so tracks paired both ways play once.
TrackId FollowUpAfter(unsigned long long fromToken, bool manual) {
    if (!g.followUps || RadioPlaying() || (!manual && (g.stopAfterCurrent || g.repeat == Repeat::One))) return kNone;
    auto it = g.tokens.find(fromToken);
    if (it == g.tokens.end() || it->second.id >= g_lib.Count() || it->second.chain >= 8) return kNone;
    TrackId next = g_lib.FollowUp(it->second.id);
    TrackId start = it->second.chainStart != kNone ? it->second.chainStart : it->second.id;
    if (next >= g_lib.Count() || next == start || g_lib[next].Failed()) return kNone;
    return next;
}

// The token for playing `id`, the follow-up of `fromToken`. When the playlist plays it next anyway
// (an intro and its song, in album order) it is simply the playlist's next track, so the song isn't
// heard twice; otherwise the playlist resumes after the track the follow-up came from.
unsigned long long FollowUpToken(unsigned long long fromToken, TrackId id) {
    auto it = g.tokens.find(fromToken);
    if (it != g.tokens.end() && !g.shuffle && !g.radio && it->second.pl >= 0 && it->second.pl < (int)g.playlists.size()) {
        int cur = TokenIndex(fromToken, it->second.pl);
        const auto& items = g.playlists[it->second.pl].items;
        if (cur >= 0 && cur + 1 < (int)items.size() && items[cur + 1] == id)
            return NewToken(id, it->second.pl, (uint32_t)cur + 1);
    }
    TrackId start = it != g.tokens.end() ? (it->second.chainStart != kNone ? it->second.chainStart : it->second.id) : kNone;
    uint8_t chain = it != g.tokens.end() ? it->second.chain : 0;
    unsigned long long token = AnchoredToken(fromToken, id);
    g.tokens[token].chainStart = start;
    g.tokens[token].chain = (uint8_t)(chain + 1);
    return token;
}

// Whether `item` fades in over the end of what `after` plays (Preferences > Playback > Crossfade).
// Tracks of one album stay gapless unless asked, so live and continuous albums still flow.
static void MarkCrossfade(PlayItem& item, unsigned long long after, TrackId next) {
    auto it = g.tokens.find(after);
    if (!g.crossfade || it == g.tokens.end() || it->second.id >= g_lib.Count() || next >= g_lib.Count()) return;
    item.crossfade = g.crossfadeAlbums || AlbumKeyOf(g_lib[it->second.id]) != AlbumKeyOf(g_lib[next]);
}

// Answers the engine's NeedNext for `token`: the head of the queue if there is one, else the
// playlist's next track per the current order. Queued tokens are remembered so a re-answer (after
// the order or playlist changed) computes the same thing.
void AnswerNext(unsigned long long token) {
    if (g.stopAfterCurrent && (token == g.playingToken || g.playingToken == 0)) {
        g.engine.SetNext(token, nullptr);
        PrefetchWaveform(kNone);
        return;
    }
    // The queue comes first. It's only popped when the track starts, so re-answering (after the
    // order or playlist changed) offers the same head again.
    EnsureTastePicks(token);
    if (TrackId follow = FollowUpAfter(token, false); follow != kNone) {
        // A chosen pairing is joined gaplessly, never crossfaded: it's meant to run straight on.
        unsigned long long next = FollowUpToken(token, follow);
        PlayItem item = MakeItem(next, follow);
        g.engine.SetNext(token, &item);
        PrefetchWaveform(follow);
        return;
    }
    if (!g.queue.empty()) {
        unsigned long long next = QueuedToken(token);
        PlayItem item = MakeItem(next, g.queue.front());
        MarkCrossfade(item, token, g.queue.front());
        g.engine.SetNext(token, &item);
        PrefetchWaveform(g.queue.front());
        return;
    }
    int pl = 0;
    int k = ComputeNext(token, false, pl);
    if (k < 0) {
        g.engine.SetNext(token, nullptr);
        PrefetchWaveform(kNone);
        return;
    }
    TrackId id = g.playlists[pl].items[k];
    PlayItem item = MakeItem(NewToken(id, pl, (uint32_t)k), id);
    MarkCrossfade(item, token, id);
    g.engine.SetNext(token, &item);
    PrefetchWaveform(id);
}

// Re-answers the pending "what comes next" after the order or playlist changed.
void RefreshNext() {
    EnsureTastePicks(0);
    if (RadioPlaying()) return;
    if (g.decodingToken && (g.decodingToken == g.playingToken || g.playingToken == 0)) AnswerNext(g.decodingToken);
}

// Replaces what Now Playing holds with a new playback snapshot. The rows arrive in the order of the
// list they came from, so the header arrow follows that list's sort (`sortColumn` <= 0: none)
// instead of the one a previous snapshot happened to have.
static void SetNowPlayingItems(int np, std::vector<TrackId> items, int sortColumn, bool ascending) {
    Playlist& pl = g.playlists[np];
    pl.items = std::move(items);
    pl.position = {};  // a new playback snapshot has its own navigation state
    g.npCompleted = kNone;
    pl.sortColumn = sortColumn > 0 ? sortColumn : -1;
    pl.sortAscending = sortColumn > 0 ? ascending : true;
    g.shuffleQueue.clear();
    g.shuffleStarted = false;
    g.dirty = true;
    if (g.active != np) return;
    g.sortColumn = pl.sortColumn;
    g.sortAscending = pl.sortAscending;
    SetSortArrow(g.sortColumn, g.sortAscending);
    RebuildView();
}

// Playing from a view copies what it shows into Now Playing (created next to the Library tab),
// so later changes to the view never change what plays next. Returns the Now Playing index
// and moves `index` to the same track there.
int SnapshotToNowPlaying(int pl, int& index) {
    std::vector<TrackId> items;
    const Playlist& src = g.playlists[pl];
    const int sortColumn = src.sortColumn;  // read now: inserting Now Playing below may move `src`
    const bool sortAscending = src.sortAscending;
    if (pl == g.active && !g.filter.empty()) {
        // What's on screen: the search narrows the snapshot too.
        TrackId id = src.items[index];
        for (uint32_t i : g.view) items.push_back(src.items[i]);
        auto found = std::find(items.begin(), items.end(), id);
        // A track the search hides (Previous from a stopped player starts at the first item) plays from
        // the whole view instead, so the index always names a real Now Playing entry.
        if (found != items.end()) index = (int)(found - items.begin());
        else items = src.items;
    } else {
        items = src.items;
    }
    int np = FindPlaylist(PlaylistKind::NowPlaying);
    if (np < 0) {
        np = 1;
        InsertPlaylist(np, Playlist{L"Now Playing", {}, PlaylistKind::NowPlaying});
    }
    SetNowPlayingItems(np, std::move(items), sortColumn, sortAscending);
    return np;
}

// ---------------------------------------------------------------------------
// Queue

namespace {

constexpr size_t kTastePicks = 5;  // how many picks Choose by taste keeps in the queue

size_t QueuedByYou() { return g.queue.size() - std::min(g.queuePicks, g.queue.size()); }

void DropTastePicks() {
    g.queue.erase(g.queue.end() - (ptrdiff_t)std::min(g.queuePicks, g.queue.size()), g.queue.end());
    g.queuePicks = 0;
}

// What follows the current track changed: the engine's pending answer, the list's queue marks
// and the status bar's count follow it.
void QueueChanged() {
    RefreshNext();
    InvalidateRect(g.list, nullptr, FALSE);
    UpdateStatus();
}

}  // namespace

// Choose by taste fills the queue only where it does the choosing: track shuffle and Keep playing
// like this. Album shuffle keeps albums in order, Repeat track repeats and a station plays itself.
bool TastePicking() {
    return (g.radio || (g.taste && g.shuffle == kShuffleTracks)) && g.repeat != Repeat::One && !RadioPlaying();
}

// Keeps kTastePicks picks after what you queued, drawn the way the playing playlist would have gone
// on anyway: the shuffle pass's next positions (taken out of the pass, so they don't come up twice)
// or Autoplay, each pick following the one before it. Shown in the queue, they can
// be reordered, removed or kept like anything else there. Picks from another playlist or order,
// or when taste no longer chooses, are dropped. `token` is the track the picks follow (0: the one
// decoding, else the one playing).
void EnsureTastePicks(unsigned long long token) {
    if (!token) token = g.decodingToken ? g.decodingToken : g.playingToken;
    auto it = g.tokens.find(token);
    int pl = it != g.tokens.end() ? it->second.pl : -1;
    bool picking = TastePicking() && pl >= 0 && pl < (int)g.playlists.size();
    int mode = g.radio ? 2 : 1;
    bool changed = false;
    if (!picking || pl != g.picksPl || mode != g.picksMode) {
        changed = g.queuePicks > 0;
        DropTastePicks();
        g.picksPl = picking ? pl : -1;
        g.picksMode = picking ? mode : 0;
    }
    if (picking) {
        const auto& items = g.playlists[pl].items;
        while (g.queuePicks < kTastePicks) {
            int k = -1;
            if (g.radio) {
                k = DrawLikeThis(items, g.queuePicks ? g.queue.back() : it->second.id, true);
            } else {
                int from = 0;
                k = ComputeNext(token, false, from);
                if (k < 0 || g.shuffleQueue.empty() || g.shuffleQueue.back() != (uint32_t)k) break;
                g.shuffleQueue.pop_back();
            }
            if (k < 0 || k >= (int)items.size()) break;
            g.queue.push_back(items[k]);
            ++g.queuePicks;
            changed = true;
        }
    }
    if (changed) {
        InvalidateRect(g.list, nullptr, FALSE);
        UpdateStatus();
    }
}

void QueueTracks(const std::vector<TrackId>& ids, bool next) {
    if (ids.empty()) return;
    // Yours go ahead of the taste picks.
    if (next) g.queue.insert(g.queue.begin(), ids.begin(), ids.end());
    else g.queue.insert(g.queue.begin() + (ptrdiff_t)QueuedByYou(), ids.begin(), ids.end());
    PlaySfx(next ? Sfx::PlayNext : Sfx::QueueAdd, (int)g.queue.size());
    QueueChanged();  // what comes after the current track changed
    ShowMessage((next ? L"Playing next: " : L"Queued: ") + std::to_wstring(ids.size()) +
                (ids.size() == 1 ? L" track" : L" tracks") + L" (" + std::to_wstring(QueuedByYou()) + L" in the queue).");
    if (g.playing == kNone) Next();
}

// Clears everything queued, picks too; with taste choosing, fresh picks follow.
void ClearQueue() {
    if (!g.queue.empty()) PlaySfx(Sfx::QueueClear);
    g.queue.clear();
    g.queuePicks = 0;
    QueueChanged();
}

void SyncQueueForTheme(bool spotify) {
    if (g.spotifyQueueActive == spotify) return;
    const bool hadItems = !g.queue.empty() || !g.altQueue.empty();
    std::swap(g.queue, g.altQueue);
    std::swap(g.queuePicks, g.altQueuePicks);
    g.spotifyQueueActive = spotify;
    const size_t yours = g.queue.size() - std::min(g.queuePicks, g.queue.size());
    size_t erasedPicks = 0;
    for (size_t i = yours; i < g.queue.size(); ++i)
        if (!g_lib.Contains(g.queue[i])) ++erasedPicks;
    std::erase_if(g.queue, [](TrackId id) { return !g_lib.Contains(id); });
    g.queuePicks = g.queuePicks > erasedPicks ? g.queuePicks - erasedPicks : 0;
    g.queuePicks = std::min(g.queuePicks, g.queue.size());
    if (g.hwnd && hadItems) {
        RefreshNext();
        InvalidateRect(g.list, nullptr, FALSE);
        PanelsTick();
    }
}

void PlayImmediateTrack(TrackId id) {
    if (!g_lib.Contains(id)) return;
    RadioCancelPlayback();
    RememberSpot();
    FinishListening(true);
    if (g.playing != kNone && !DiscoverIsPreview(g.playing)) {
        g.history.push_back(g.playing);
        if (g.history.size() > 256) g.history.erase(g.history.begin());
    }
    g_lib[id].flags &= ~Track::kFailed;
    int np = FindPlaylist(PlaylistKind::NowPlaying);
    if (np < 0) {
        np = 1;
        InsertPlaylist(np, Playlist{L"Now Playing", {}, PlaylistKind::NowPlaying});
    }
    unsigned long long token = NewToken(id, np, UINT32_MAX);
    g.firstValidToken = token;
    g.consecutiveErrors = 0;
    g.decodingToken = token;
    PrepareWaveform(id);
    g.engine.Play(MakeItem(token, id), 0, false);
}

void InsertIntoQueue(const std::vector<TrackId>& ids, int at) {
    if (ids.empty()) return;
    at = std::clamp(at, 0, (int)QueuedByYou());
    g.queue.insert(g.queue.begin() + at, ids.begin(), ids.end());
    PlaySfx(at == 0 ? Sfx::PlayNext : Sfx::QueueAdd, (int)g.queue.size());
    QueueChanged();
    ShowMessage(L"Queued: " + std::to_wstring(ids.size()) + (ids.size() == 1 ? L" track" : L" tracks") + L" (" +
                std::to_wstring(QueuedByYou()) + L" in the queue).");
    if (g.playing == kNone) Next();
}

// `indices` are queue positions, ascending and distinct. Removing a pick lets another take its place.
void RemoveFromQueue(const std::vector<int>& indices) {
    size_t yours = QueuedByYou();
    int removed = 0;
    for (auto r = indices.rbegin(); r != indices.rend(); ++r) {
        if (*r < 0 || *r >= (int)g.queue.size()) continue;
        if ((size_t)*r >= yours) --g.queuePicks;
        g.queue.erase(g.queue.begin() + *r);
        ++removed;
    }
    if (removed) QueueChanged();
}

// Moves the entries at `indices` (ascending, distinct) to land before position `to` of the queue as it
// is now, and returns where the first of them landed. What lands among yours is yours, picks
// included; `keep` makes moved picks yours wherever they go. Yours never move below the picks.
int MoveInQueue(const std::vector<int>& indices, int to, bool keep) {
    size_t yours = QueuedByYou();
    std::vector<TrackId> moved;
    size_t movedPicks = 0;
    int before = 0;
    for (int i : indices) {
        if (i < 0 || i >= (int)g.queue.size()) continue;
        moved.push_back(g.queue[i]);
        if ((size_t)i >= yours) ++movedPicks;
        if (i < to) ++before;
    }
    if (moved.empty()) return -1;
    for (auto r = indices.rbegin(); r != indices.rend(); ++r)
        if (*r >= 0 && *r < (int)g.queue.size()) g.queue.erase(g.queue.begin() + *r);
    int insert = std::max(0, to - before);
    int yoursLeft = (int)(yours - (moved.size() - movedPicks));
    bool allPicks = movedPicks == moved.size();
    if (keep || !allPicks || insert < yoursLeft) {
        insert = std::min(insert, yoursLeft);
        g.queuePicks -= movedPicks;
    }
    insert = std::min(insert, (int)g.queue.size());
    g.queue.insert(g.queue.begin() + insert, moved.begin(), moved.end());
    QueueChanged();
    return insert;
}

// Plays queue entry `index` now: it moves to the head (a pick becomes yours) and playback goes on to it.
void PlayQueued(int index) {
    if (index < 0 || index >= (int)g.queue.size()) return;
    if (index > 0) MoveInQueue({index}, 0, true);
    else if (QueuedByYou() == 0) --g.queuePicks;
    Next();
}

// Replaces the picks with new ones. In track shuffle the old picks go to the end of the pass, so
// the new ones are the pass's next tracks and nothing is lost from it.
void RepickTaste() {
    if (!g.queuePicks) return;
    if (!g.radio && g.picksPl >= 0 && g.picksPl < (int)g.playlists.size()) {
        const auto& items = g.playlists[g.picksPl].items;
        for (size_t i = QueuedByYou(); i < g.queue.size(); ++i) {
            auto at = std::find(items.begin(), items.end(), g.queue[i]);
            if (at != items.end()) g.shuffleQueue.insert(g.shuffleQueue.begin(), (uint32_t)(at - items.begin()));
        }
    }
    DropTastePicks();
    PlaySfx(Sfx::Dice);
    QueueChanged();
}

int QueuePosition(TrackId id) {
    for (size_t i = 0; i < g.queue.size(); ++i)
        if (g.queue[i] == id) return (int)i + 1;
    return 0;
}

// Plays `items` (an album, a selection) from `index`, through Now Playing.
void PlayList(const std::vector<TrackId>& items, int index, double start, bool paused) {
    if (items.empty()) return;
    int np = FindPlaylist(PlaylistKind::NowPlaying);
    if (np < 0) {
        np = 1;
        InsertPlaylist(np, Playlist{L"Now Playing", {}, PlaylistKind::NowPlaying});
    }
    SetNowPlayingItems(np, items, -1, true);
    PlayTrack(np, std::clamp(index, 0, (int)items.size() - 1), true, start, paused);
}

// Starts `index` of playlist `pl`. A view is snapshotted into Now Playing first, so later edits to
// the view can't change what plays. `remember` pushes the outgoing track onto the history that
// Previous uses in Shuffle. `start` and `paused` open it at a place, waiting to be played.
void PlayTrack(int pl, int index, bool remember, double start, bool paused) {
    if (pl < 0 || pl >= (int)g.playlists.size()) return;
    if (index < 0 || index >= (int)g.playlists[pl].items.size()) return;
    RadioCancelPlayback();
    if (g.playlists[pl].IsView()) pl = SnapshotToNowPlaying(pl, index);
    auto& items = g.playlists[pl].items;
    RememberSpot();
    FinishListening(true);
    if (remember && g.playing != kNone && !DiscoverIsPreview(g.playing)) {
        g.history.push_back(g.playing);
        if (g.history.size() > 256) g.history.erase(g.history.begin());
    }
    TrackId id = items[index];
    // A song with a remembered place carries on from it, so choosing it again by accident (or on
    // purpose) never throws the place away. Its x in Pick up where you left off starts it over.
    if (start <= 0 && !paused && g.resumeOn)
        for (const auto& [spot, at] : g.spots)
            if (spot == id) {
                start = at;
                ShowMessage(L"Continuing from " + FormatDuration(at) + L".");
                break;
            }
    g_lib[id].flags &= ~Track::kFailed;
    unsigned long long token = NewToken(id, pl, (uint32_t)index);
    g.firstValidToken = token;
    g.consecutiveErrors = 0;
    g.decodingToken = token;
    PrepareWaveform(id);
    g.engine.Play(MakeItem(token, id), start, paused);
}

// A header row plays its album from the top.
void PlayRow(int row) {
    FlushSearch();
    if (int pos = ViewPosNear(row); pos >= 0) PlayTrack(g.active, (int)g.view[pos], true);
}

void PlayFocusedOrFirst() {
    FlushSearch();
    if (CanvasActive()) {
        LibViewPlaySelection();
        return;
    }
    int row = ListView_GetNextItem(g.list, -1, LVNI_FOCUSED);
    if (row < 0) row = ListView_GetNextItem(g.list, -1, LVNI_SELECTED);
    PlayRow(row < 0 ? 0 : row);
}

void Stop() {
    RadioCancelPlayback();
    CancelPeaks();
    if (g.playing != kNone && g.resumeOn) {
        g.resumeTrack = g.playing;
        g.resumePl = g.playingPl;
        g.resumePos = g.engine.Position();
    }
    RememberSpot();
    FinishListening(true);
    g.engine.Stop();
    CancelSeekPreview();
    g.firstValidToken = g.nextToken;
    g.tokens.clear();
    g.compactPending = true;
    g.seeking = false;
    g.playing = kNone;
    g.playingToken = 0;
    g.decodingToken = 0;
    g.playingPl = -1;
    UpdateNowPlaying();
    UpdateStatus();
    InvalidateRect(g.list, nullptr, FALSE);
    LibViewInvalidate();
}

void Next() {
    if (RadioPlaying()) return;
    while (!g.queue.empty() && g.queue.front() >= g_lib.Count()) {
        g.queue.pop_front();
        g.queuePicks = std::min(g.queuePicks, g.queue.size());
    }
    const TrackId follow = FollowUpAfter(g.playingToken, true);
    if (follow != kNone || !g.queue.empty()) {
        RememberSpot();
        FinishListening(true);
        if (g.playing != kNone) {
            g.history.push_back(g.playing);
            if (g.history.size() > 256) g.history.erase(g.history.begin());
        }
        g.consecutiveErrors = 0;
        const TrackId nextId = follow != kNone ? follow : g.queue.front();
        g_lib[nextId].flags &= ~Track::kFailed;
        unsigned long long token = follow != kNone ? FollowUpToken(g.playingToken, follow) : QueuedToken(g.playingToken);
        g.firstValidToken = token;
        g.decodingToken = token;
        PrepareWaveform(nextId);
        g.engine.Play(MakeItem(token, nextId));
        return;
    }
    int pl = 0;
    int k = ComputeNext(g.playingToken, true, pl);
    if (k >= 0) PlayTrack(pl, k, true);
}

// In Shuffle, Previous returns to the track actually played before this one (the history), since
// the shuffled order has no "before". Otherwise it steps back one, wrapping when Repeat is on.
void Previous() {
    if (RadioPlaying()) return;
    if ((g.shuffle || g.radio) && !g.history.empty()) {
        TrackId t = g.history.back();
        g.history.pop_back();
        for (int pl : {g.playingPl, g.active}) {
            int k = IndexIn(pl, t);
            if (k >= 0) {
                PlayTrack(pl, k, false);
                return;
            }
        }
    }
    int pl = g.playingPl >= 0 ? g.playingPl : g.active;
    int n = (int)g.playlists[pl].items.size();
    if (n == 0) return;
    int cur = TokenIndex(g.playingToken, pl);
    if (cur < 0) cur = IndexIn(pl, g.playing);
    bool wrap = g.repeat != Repeat::Off;
    PlayTrack(pl, cur <= 0 ? (wrap ? n - 1 : 0) : cur - 1, false);
}

// Plays the track that was stopped from where it was: in its playlist if it's still there,
// else on its own.
bool Resume() {
    TrackId id = g.resumeTrack;
    if (!g.resumeOn || g.playing != kNone || id == kNone || id >= g_lib.Count()) return false;
    double pos = g.resumePos, duration = g_lib[id].Duration();
    if (pos <= 1 || (duration > 0 && pos >= duration - 2)) pos = 0;
    int pl = g.resumePl, k = IndexIn(pl, id);
    if (k < 0) {
        pl = FindPlaylist(PlaylistKind::NowPlaying);
        k = IndexIn(pl, id);
    }
    if (k >= 0) PlayTrack(pl, k, true, pos);
    else PlayList({id}, 0, pos);
    g.resumeToken = 0;
    g.resumePos = pos;
    return true;
}

// Reopens the last session's track as Preferences asks: loaded and paused where it stopped, or
// playing from there. Both choices need Resume where you left off on. Runs at startup, and when
// those choices change while the stopped track is still waiting, so a change shows what it does.
void ReopenLastTrack() {
    if (!g.resumeOn || g.playing != kNone || (!g.resumeInSong && !g.resumePlay)) return;
    TrackId id = g.resumeTrack;
    if (id == kNone || id >= g_lib.Count()) return;
    double pos = g.resumePos, duration = g_lib[id].Duration();
    if (pos <= 1 || (duration > 0 && pos >= duration - 2)) pos = 0;
    bool paused = !g.resumePlay;
    int pl = g.resumePl, k = IndexIn(pl, id);
    if (k < 0) {
        pl = FindPlaylist(PlaylistKind::NowPlaying);
        k = IndexIn(pl, id);
    }
    if (k >= 0) PlayTrack(pl, k, false, pos, paused);
    else PlayList({id}, 0, pos, paused);
    if (!paused) return;  // TrackStarted announces it once it is heard
    // The engine announces a track only after a sample of it has been heard, and a paused one never
    // gets that far, so adopt it here: it is the current song, waiting at the place it stopped.
    g.playing = id;
    g.playingToken = g.decodingToken;
    auto info = g.tokens.find(g.decodingToken);
    g.playingPl = info != g.tokens.end() ? info->second.pl : pl;
    g.resumeTrack = kNone;
    InvalidateRect(g.list, nullptr, FALSE);
    LibViewInvalidate();
    InvalidateRect(g.tabs, nullptr, FALSE);
    if (ApolloMode()) ApolloTick();  // Apollo's status window shows the song from the first paint
}

// Stopped with nothing selected, Play continues where playback stopped.
static bool ResumeInsteadOfSelection() {
    return g.playing == kNone && SelectedTracks().empty() && Resume();
}

void PlayButton() {
    if (RadioPlaying()) { TogglePause(); return; }
    if (g.playing != kNone) {
        if (g.engine.Paused()) g.engine.SetPaused(false);
        else g.engine.Seek(0);
    } else if (RadioActive()) {
        RadioPlaySelected();
    } else if (!ResumeInsteadOfSelection()) {
        PlayFocusedOrFirst();
    }
    InvalidateRect(g.list, nullptr, FALSE);
    LibViewInvalidate();
}

void TogglePause() {
    if (RadioPlaying()) {
        g.engine.SetPaused(!g.engine.Paused());
        UpdateStatus();
        return;
    }
    if (g.playing == kNone) {
        if (RadioActive()) { RadioPlaySelected(); return; }
        if (!ResumeInsteadOfSelection()) PlayFocusedOrFirst();
        return;
    }
    g.engine.SetPaused(!g.engine.Paused());
    InvalidateRect(g.list, nullptr, FALSE);
    LibViewInvalidate();
    UpdateStatus();
}

// The slider is 0..100; the engine gets it through the chosen curve (the square by default, which
// tracks perceived loudness better than a linear ramp would). With cordinal's own volume control
// off the samples leave at full level and the slider rests, so the system's volume is the only one;
// mute still silences, being a switch rather than a level.
// Zero remembers the last audible level so unmuting can restore it.
void SetVolumePercent(int percent) {
    int previous = g.volumePercent, audible = g.lastAudibleVolume;
    g.volumePercent = std::clamp(percent, 0, 100);
    if (g.volumePercent > 0) g.lastAudibleVolume = g.volumePercent;
    if (previous != g.volumePercent) IniWrite(L"Player", L"Volume", std::to_wstring(g.volumePercent));
    if (audible != g.lastAudibleVolume) IniWrite(L"Player", L"LastAudibleVolume", std::to_wstring(g.lastAudibleVolume));
    g.engine.SetVolume(g.softwareVolume ? VolumeCurveGain(g.volumePercent / 100.0f, g.volumeCurve)
                                        : g.volumePercent ? 1.0f : 0.0f);
    SendMessageW(g.volume, TBM_SETPOS, TRUE, g.volumePercent);
    if (g.volume && (IsWindowEnabled(g.volume) != FALSE) != g.softwareVolume) {
        EnableWindow(g.volume, g.softwareVolume);
        InvalidateRect(g.volume, nullptr, TRUE);
    }
    SetTextIfChanged(g.speaker, g.volumePercent == 0 ? L"\U0001F507" : L"\U0001F50A");
}

void ToggleMute() {
    SetVolumePercent(g.volumePercent == 0 ? g.lastAudibleVolume : 0);
}

void ApplyEffects() {
    g.engine.SetReverb(g.reverb);
    g.engine.SetBitcrush(g.bitcrush);
    g.engine.SetSmartVolume(g.loudnessComp, g.nightMode);
}

// The list's Duration and BPM cells and its total follow the rate (library.h HeardCell).
static void RateChanged() {
    g.statsDirty = true;
    if (g.list) InvalidateRect(g.list, nullptr, FALSE);
}

// Both are remembered for the next start as the rate itself, not the menu index, so the file stays
// readable and a later menu reorder cannot change the saved rate. A rate the menu does not offer is
// ignored when loading (LoadPreferences), so a hand-edited value cannot leave the menu unmarked.
void SetSpeed(double speed) {
    g.speed = speed;
    g.engine.SetSpeed(speed);
    IniWrite(L"Player", L"Speed", F2S((float)speed));
    RateChanged();
    ShowMessage(speed == 1 ? L"Normal speed." : L"Playing at " + RateText() + L" (the pitch follows).");
    UpdateStatus();
}

void SetTempo(double tempo) {
    g.tempo = tempo;
    g.engine.SetTempo(tempo);
    IniWrite(L"Player", L"Tempo", F2S((float)tempo));
    RateChanged();
    ShowMessage(tempo == 1 ? L"Normal tempo." : L"Playing at " + RateText() + L" (the pitch stays).");
    UpdateStatus();
}

void SetTuning(double hz) {
    hz = std::isfinite(hz) ? std::clamp(hz, kTuningMin, kTuningMax) : kTuningDefault;
    if (std::fabs(hz - kTuningDefault) < 0.01) hz = kTuningDefault;
    g.tuningHz = hz;
    g.engine.SetPitch(hz / kTuningDefault);
    IniWrite(L"Player", L"TuningHz", F2S((float)hz));
    RateChanged();
    wchar_t buf[64];
    swprintf_s(buf, hz == kTuningDefault ? L"Normal tuning (A = 440 Hz)." : L"Tuned to A = %g Hz.", hz);
    ShowMessage(buf);
    UpdateStatus();
}

std::wstring RateText() {
    std::wstring out;
    wchar_t buf[48];
    auto add = [&](const wchar_t* part) {
        if (!out.empty()) out += L", ";
        out += part;
    };
    if (g.speed != 1) { swprintf_s(buf, L"%gx speed", g.speed); add(buf); }
    if (g.tempo != 1) { swprintf_s(buf, L"%gx tempo", g.tempo); add(buf); }
    if (g.tuningHz != kTuningDefault) { swprintf_s(buf, L"A=%g Hz", g.tuningHz); add(buf); }
    return out;
}

// "ends at 9:41 PM" in the user's clock format for a long track playing on, since on a six-hour mix
// the time left says less than the time it will be over. Empty for short tracks, while paused, and
// when the track repeats.
std::wstring EndsAtText(double pos, double dur) {
    if (dur < ui::kLongTrackSeconds || g.engine.Paused() || g.repeat == Repeat::One) return L"";
    double left = std::max(0.0, dur - pos) / std::max(0.05, g.speed * g.tempo);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER t{{now.dwLowDateTime, now.dwHighDateTime}};
    t.QuadPart += (ULONGLONG)(left * 1e7);
    FILETIME end{t.LowPart, t.HighPart};
    SYSTEMTIME utc, local;
    wchar_t buf[64];
    if (!FileTimeToSystemTime(&end, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) ||
        !GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, buf, (int)std::size(buf)))
        return L"";
    return std::wstring(L"ends at ") + buf;
}

// Battery levels for the status bar: a supported USB headset (through the headphones worker), then
// whatever Bluetooth gear reports a level. Waits until playback starts so cold startup never maps
// setupapi.dll or hid.dll, and only runs while the preference is on.
// `levels` gets the short form without device names (battery::FormatLevels).
static std::wstring BatteryText(std::wstring& levels) {
    levels.clear();
    static bool started = false;
    if (g.playing != kNone || RadioPlaying()) started = true;
    const bool watch = g.batteryStatus && started && !LightweightHidesWindow();
    battery::Watch(watch);
    if (!watch) return L"";
    // The headset worker reads the battery only on a detailed pass, so ask for one about once a minute.
    // Poll every 60 s unless saved output profiles or the Headphones dialog need quick output-change tracking.
    g.headsets.SetInterval(SavedOutputProfiles() || g.headphonesWnd ? 2 : 60);
    static ULONGLONG nextHeadsetRead = 0;
    if (const ULONGLONG now = GetTickCount64(); now >= nextHeadsetRead) {
        nextHeadsetRead = now + 60000;
        g.headsets.Start();
        g.headsets.Refresh();
    }
    std::vector<battery::Device> devices;
    if (HeadsetInfo h = g.headsets.Snapshot(); h.hardware && h.battery >= 0) {
        std::wstring name = !h.model.empty() ? h.model : h.name;
        if (name.size() > 6 && name.ends_with(L" (USB)")) name.resize(name.size() - 6);
        devices.push_back({name, h.battery});
    }
    for (battery::Device& d : battery::Latest()) devices.push_back(std::move(d));
    levels = battery::FormatLevels(devices);
    return battery::Format(devices);
}

void RevealPlayingTrack() {
    if (g.playing == kNone) return;
    if (IndexIn(g.playingPl, g.playing) < 0) {
        ShowMessage(L"The playing track is no longer in its playlist.");
        return;
    }
    if (g.active != g.playingPl) ActivatePlaylist(g.playingPl);
    // The track that is playing, not the slot a queue continues from. That slot is a different
    // song, so matching it left this one unmarked and impossible to jump to.
    int want = PlayingIndex(g.playingToken, g.playingPl);
    if (want < 0) want = IndexIn(g.playingPl, g.playing);
    auto findRow = [&] {
        for (int pos = 0; pos < (int)g.view.size(); ++pos)
            if ((int)g.view[pos] == want) return RowOfViewPos(pos);
        return -1;
    };
    if (findRow() < 0) { SetWindowTextW(g.search, L""); FlushSearch(); }
    int row = findRow();
    if (row < 0) return;
    ClearSelection();
    ListView_SetItemState(g.list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g.list, row, FALSE);
    SetFocus(g.list);
}

// Sound effects follow the volume slider, well below the music, and quieter still while it
// plays. Exclusive and ASIO output have the device to themselves, so they stay silent there.
void PlaySfx(Sfx sound, int arg, bool evenWhenOff) {
    if ((!g.soundEffects && !evenWhenOff) || g.output) return;
    bool ducked = g.playing != kNone && !g.engine.Paused();
    double v = g.volumePercent / 100.0;
    if (PlayPackThemeSound(sound, (float)(0.3 * v * v * (ducked ? 0.6 : 1)))) return;
    if (ThemeInfo(g.themeMode).gameSounds && PlayGameSound(sound, (float)(0.3 * v * v * (ducked ? 0.6 : 1)))) return;
    sfx::Play(sound, arg, ducked, (float)(0.4 * v * v * (ducked ? 0.6 : 1)));
}

// The engine may not know a length (some streams); fall back to the library's value.
double CurrentDuration() {
    if (g.playing == kNone) return 0;
    double d = g.engine.Duration();
    return d > 0 ? d : g_lib[g.playing].Duration();
}

// The engine handles a seek on its own thread, so Position() still reports the old spot for a
// few milliseconds afterwards. UpdateStatus would take that for the truth and snap the seek bar
// back there for a tick, which reads as the click "not taking". The bar is held at the requested
// position until the engine agrees, or half a second passes, so a seek that never lands can't
// pin the bar away from where playback actually is.
void RequestSeek(double seconds) {
    if (RadioPlaying()) return;
    if (g.playing != kNone) {
        PlayItem item = MakeItem(g.playingToken, g.playing);
        if (item.loopEnd > item.loopStart)
            seconds = std::clamp(seconds, item.loopStart, std::max(item.loopStart, item.loopEnd - 0.001));
        g.engine.Seek(seconds, &item);
    } else g.engine.Seek(seconds);
    s_seekTo = seconds;
    s_seekUntil = GetTickCount64() + 500;
    UpdateStatus();
    if (g.seek) InvalidateRect(g.seek, nullptr, FALSE);
}

// Use the pending target for repeated key presses while the engine is still seeking.
void SeekBy(double seconds) {
    if (g.playing == kNone) return;
    double pos = g.engine.Position();
    if (s_seekTo >= 0 && GetTickCount64() < s_seekUntil && std::fabs(pos - s_seekTo) > 0.35) pos = s_seekTo;
    double target = std::max(0.0, pos + seconds);
    double duration = CurrentDuration();
    if (duration > 0) target = std::min(target, duration);
    RequestSeek(target);
}

// ---------------------------------------------------------------------------
// Now playing, status bar

// A file with no artist (most video downloads) has an empty subtitle, so the chapter stands alone
// there rather than behind a separator with nothing before it.
std::wstring PlayingSubtitle(const std::wstring& chapter) {
    std::wstring sub = FormatTitle(g.fmtSub, Lookup(g.playing, true));
    if (!chapter.empty()) sub += (sub.empty() ? L"" : L"  \x00B7  ") + chapter;
    return sub;
}

void UpdateNowPlaying() {
    FollowNowPlayingAlbum();  // every change of the playing track comes through here
    auto setTitle = [&](std::wstring t) {
        if (g.safeMode) t += L" [Safe mode]";
        SetTextIfChanged(g.hwnd, t);
    };
    if (RadioPlaying()) {
        SetTextIfChanged(g.npTitle, RadioStationName());
        std::wstring title = RadioSongTitle();
        SetTextIfChanged(g.npSub, title.empty() ? L"Live radio" : title);
        setTitle(RadioStationName() + L" - cordinal");
    } else if (g.playing != kNone) {
        auto lookup = Lookup(g.playing, true);
        SetTextIfChanged(g.npTitle, FormatTitle(g.fmtTitle, lookup));
        SetTextIfChanged(g.npSub, PlayingSubtitle(CurrentChapterText()));
        setTitle(ApolloMode() ? ApolloWindowTitle() : FormatTitle(g.fmtWindow, lookup));
    } else if (g.resumeOn && g.resumeTrack != kNone && g.resumeTrack < g_lib.Count()) {
        // Stopped: offer to continue where playback stopped.
        auto lookup = Lookup(g.resumeTrack, false);
        SetTextIfChanged(g.npTitle, L"Continue: " + FormatTitle(L"%title%", lookup));
        std::wstring sub = FormatTitle(L"[%artist%]", lookup);
        if (std::wstring album = FormatTitle(L"[%album%]", lookup); !album.empty()) sub += (sub.empty() ? L"" : L"  \x00B7  ") + album;
        sub += (sub.empty() ? L"" : L"  \x00B7  ") + FormatDuration(g.resumePos) + L" / " + FormatTitle(L"[%length%]", lookup);
        if (g.layout.hints) sub += L"   \x25B6 Click or press Space to continue";
        SetTextIfChanged(g.npSub, sub);
        setTitle(kAppName);
    } else {
        SetTextIfChanged(g.npTitle, kAppName);
        // How to start is a hint; what to do about an empty library or playlist always shows.
        const wchar_t* hint = g.layout.hints ? L"Double-click a track to start playing." : L"";
        if (Active().items.empty())
            hint = Active().kind == PlaylistKind::Library && g.libraryFolders.empty()
                       ? L"Your library is empty: add your music folder with Library \x25B8 Library folders to keep it "
                         L"up to date, or drop folders here to add what they hold now."
                   : Active().Editable() ? L"Drop music here, or press Ctrl+O to add files."
                                         : L"Nothing here yet.";
        SetTextIfChanged(g.npSub, hint);
        setTitle(kAppName);
    }
    LoadArtFor(RadioPlaying() ? kNone : g.playing != kNone ? g.playing : g.resumeOn ? g.resumeTrack : kNone);
    PlatformTrackChanged();
    WaveformTrackChanged();
    OnlineChaptersMaybe();  // after the waveform's chapters reset for this track
    RegionTrackChanged();
    LyricsTrackChanged();
    MiniPlayerTick();
    PanelsTick();
    InvalidateColumnBody();
}

void UpdateStatus() {
    static bool showedPause = false;  // the play button's glyph: redraw only when it changes
    bool showPause = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    SetTextIfChanged(g.buttons[1], showPause ? L"Pause" : L"Play");
    if (showPause != showedPause && g.buttons[1]) InvalidateRect(g.buttons[1], nullptr, FALSE);
    showedPause = showPause;
    UpdateTaskbar();
    AnimatePointsChip();
    MiniPlayerTick();
    PlatformTick();
    FoobarTick();
    double pos = g.engine.Position(), dur = CurrentDuration();
    if (s_seekTo >= 0) {
        if (std::fabs(pos - s_seekTo) <= 0.35 || GetTickCount64() >= s_seekUntil) s_seekTo = -1;
        else pos = s_seekTo;  // the seek is still queued: show where it is heading
    }
    bool active = g.playing != kNone;
    if (active) {
        if (!g.seeking) {
            const LPARAM target = dur > 0 ? (LPARAM)(pos / dur * 1000) : 0;
            if (SendMessageW(g.seek, TBM_GETPOS, 0, 0) != target) SendMessageW(g.seek, TBM_SETPOS, FALSE, target);
        }
        if (!g.seeking) ShowPlaybackTime(pos, dur);
    } else if (RadioPlaying()) {
        if (SendMessageW(g.seek, TBM_GETPOS, 0, 0)) SendMessageW(g.seek, TBM_SETPOS, FALSE, 0);
        SetTextIfChanged(g.elapsed, L"LIVE");
        SetTextIfChanged(g.time, L"");
    } else {
        if (SendMessageW(g.seek, TBM_GETPOS, 0, 0)) SendMessageW(g.seek, TBM_SETPOS, FALSE, 0);
        SetTextIfChanged(g.elapsed, L"");
        SetTextIfChanged(g.time, L"");
    }
    PlayingRowTick();
    FeelTick();
    SyncCoverDiscTimer();
    const bool seekEnabled = active && dur > 0;
    if (!!IsWindowEnabled(g.seek) != seekEnabled) EnableWindow(g.seek, seekEnabled);
    WaveformTick();  // the waveform's color follows play/pause and the warnings
    ColumnBodyTick();
    // The subtitle names the chapter playing (UpdateNowPlaying), which moves with playback and seeks.
    static std::wstring shownChapter;
    if (active) {
        if (std::wstring ch = CurrentChapterText(); ch != shownChapter) {
            shownChapter = ch;
            SetTextIfChanged(g.npSub, PlayingSubtitle(ch));
        }
    } else {
        shownChapter.clear();
    }
    if (ApolloMode()) {  // Apollo's status window and two-part status bar
        ApolloTick();
        ApolloStatus();
        return;
    }

    if (GetTickCount64() >= g.messageUntil) {
        // Built as pieces so a narrow window can shorten the wordy ones and keep the small details at
        // the end in view (status_line.h; DrawMainItem fits them).
        constexpr const wchar_t* kDot = L"  \x2022  ";
        std::vector<statusline::Piece> line;
        std::wstring text;
        if (RadioPlaying()) text = g.engine.Paused() ? L"Radio paused." : L"Live radio: " + RadioStationName();
        else if (FoobarMode())  // foobar2000's: the playing file's format and time
            text = active ? (g.engine.Paused() ? L"Paused | " : L"") +
                                FormatTitle(L"[%codec%][ | %bitrate% kbps][ | %samplerate% Hz][ | %channels%] | %playback_time%[ / %length%]",
                                            Lookup(g.playing, true))
                          : L"Playback stopped.";
        else if (active) {
            text = (g.engine.Paused() ? L"Paused | " : L"");
            if (g.mixInfo && dur >= 3600.0) text += L"MIX | ";
            text += FormatTitle(g.fmtStatus, Lookup(g.playing, true));
        } else
            text = L"Stopped.";
        line.push_back({L"", std::move(text)});
        // The chapter playing shows for any file that has chapters: an audiobook or an album in one
        // file is no mix, and its chapter titles matter just as much.
        if (active && !FoobarMode())
            if (std::wstring ch = CurrentChapterText(); !ch.empty()) line.push_back(statusline::Chapter(kDot, ch));
        if ((active || RadioPlaying()) && !FoobarMode() && atmosphere::TrackFeelConfig().EffectiveStrength() > 0) {
            const auto& feel = TargetTrackFeel();
            if (feel.Active()) {
                std::wstring glyph = atmosphere::FeelGlyph(feel.kind);
                line.push_back({kDot, glyph + L" " + atmosphere::FeelName(feel.kind), glyph});
            }
        }
        if (g.stopAfterCurrent) line.push_back({L"  ", L"(stop after current)"});
        if (size_t yours = g.queue.size() - std::min(g.queuePicks, g.queue.size()))
            line.push_back({kDot, std::to_wstring(yours) + L" queued"});
        if (active) {
            std::wstring rate = RateText();  // once: formatting it twice was wasted work
            if (!rate.empty()) line.push_back({kDot, std::move(rate)});
        }
        if (std::wstring end = active && !FoobarMode() ? EndsAtText(pos, dur) : L""; !end.empty())
            line.push_back({kDot, std::move(end)});
        // A headset's model name is long, so its short form is just the level.
        std::wstring levels;
        if (std::wstring power = BatteryText(levels); !power.empty()) line.push_back({kDot, std::move(power), std::move(levels)});
        SetStatusLine(line);
    }

    std::wstring dsp;
    std::vector<std::wstring> statusItems;
    if (BackupBusy()) {
        dsp = BackupStatus();
    } else if (g.importRunning) {
        dsp = L"Adding audio files...";
    } else if (!g.tagPending.empty()) {
        dsp = L"Reading metadata: " + std::to_wstring(g.tagPending.size()) + L" remaining";
    } else if (OrganizeBusy()) {
        dsp = L"Organizing files...";
    } else if (TagWriteBusy()) {
        dsp = TagWriteStatus();
    } else if (!HelperToolRunning().empty()) {
        dsp = HelperToolStatus();
    } else if (g.rgRunning && !g.rgAuto) {
        int done = g.rgDone.load(), total = g.rgTotal.load();
        dsp = L"Scanning ReplayGain " + std::to_wstring(done) + L"/" + std::to_wstring(total);
        if (done > 0 && total > done && g.rgStart) {
            double elapsed = (GetTickCount64() - g.rgStart) / 1000.0;
            if (elapsed > 0.1) dsp += L"  \x2022  " + FormatDuration((total - done) * elapsed / done) + L" left";
        }
    } else {
        // Output: shared, exclusive or ASIO, the device's rate and format, and whether it's bit-perfect. A
        // track a helper program decodes says so, and claims no bit-perfect path: cordinal hasn't
        // checked that program's decoding as it checks its own.
        Engine::OutputInfo o = g.engine.Output();
        // A lost device (unplugged headphones, a Bluetooth speaker that went away) freezes the
        // clock while the output thread retries. Say so instead of looking like a stuck player.
        static bool waitedForDevice = false;
        if (o.waiting != waitedForDevice) {
            waitedForDevice = o.waiting;
            ShowMessage(o.waiting ? (!o.problem.empty() ? o.problem
                                                        : L"Audio device disconnected; waiting for an output device.")
                                  : L"Audio output is back.");
        }
        // Only shown when the layout asks for them; work in progress above always shows. Building
        // the three items otherwise was work thrown away on every tick.
        if (g.layout.statusDetails) {
            std::wstring rg = L"RG: ";
            if (!g.rgOn) {
                rg += L"off";
            } else if (active && g.playing < g_lib.Count()) {
                const Track& t = g_lib[g.playing];
                wchar_t buf[32];
                auto token = g.tokens.find(g.playingToken);
                const bool estimated = token != g.tokens.end() && token->second.estimated;
                const float gain = g.engine.PlayingGain();
                swprintf_s(buf, L"%+.1f dB%ls", 20 * std::log10(std::max(gain, 1e-6f)), estimated ? L" (estimate)" : L"");
                rg += t.rgTrackGain == kNoGain && t.rgAlbumGain == kNoGain && !estimated ? L"not measured yet" : buf;
            } else {
                rg += L"on";
            }
            if (g.rgRunning && g.rgAuto)
                rg += L"  \x2022  measuring " + std::to_wstring(g.rgDone.load()) + L"/" + std::to_wstring(g.rgTotal.load());
            const std::wstring helper = active ? HelperDecoding(g.playing) : L"";
            wchar_t out[160];
            if (!o.speaker.empty() && o.waiting)
                swprintf_s(out, L"%.48ls not answering; trying again", o.speaker.c_str());
            else if (!o.speaker.empty())
                swprintf_s(out, L"Network speaker: %.48ls%ls", o.speaker.c_str(), o.ready ? L" \x2022 48 kHz 16-bit" : L" (idle)");
            else if (o.waiting)
                swprintf_s(out, L"No audio output; waiting");
            else if (!o.ready)
                swprintf_s(out, L"%ls (idle)", g.output == 2 ? L"ASIO" : g.output ? L"Exclusive" : L"Shared");
            else if (o.dsdRate) {  // a DSD stream: the engine hands the DAC the file's bits unchanged
                const bool volumeIgnored = g.softwareVolume && g.volumePercent < 100;
                swprintf_s(out, L"%ls %ls %ls%ls%ls", o.asio ? L"ASIO" : L"Exclusive", DsdRateName(o.dsdRate),
                           o.dsdNative ? L"native" : L"(DoP)",
                           active && o.bitPerfect && helper.empty() ? L" \x2022 bit-perfect" : L"",
                           active && volumeIgnored ? L" \x2022 volume doesn't apply" : L"");
            }
            else if (o.asio)
                swprintf_s(out, L"ASIO %.48ls %g kHz %d-bit%ls%ls", o.device.c_str(), o.rate / 1000.0, o.bits,
                           o.floatFormat ? L" float" : L"", active && o.bitPerfect && helper.empty() ? L" \x2022 bit-perfect" : L"");
            else if (o.exclusive)
                swprintf_s(out, L"Exclusive %g kHz %d-bit%ls%ls", o.rate / 1000.0, o.bits, o.floatFormat ? L" float" : L"",
                           active && o.bitPerfect && helper.empty() ? L" \x2022 bit-perfect" : L"");
            else
                swprintf_s(out, L"%ls %g kHz%ls%hs", g.output == 2 ? L"Shared (ASIO unavailable)" :
                           g.output ? L"Shared (exclusive unavailable)" : L"Shared", o.rate / 1000.0,
                           o.upmix.empty() ? L"" : L" \x2022 upmixed to ", o.upmix.c_str());
            statusItems = {rg, g.eq.crossfeed ? (g.eq.enabled ? L"EQ + crossfeed" : L"Crossfeed") :
                              g.eq.enabled ? L"EQ on" : L"EQ off", out + (helper.empty() ? L"" : L" \x2022 decoded by " + helper)};
            dsp = statusItems[0] + L"  |  " + statusItems[1] + L"  |  " + statusItems[2];
        }
    }
    if (statusItems != g.statusItems) {
        g.statusItems = statusItems;
        g.statusParts[1].clear();  // redraw even if the joined text happens to match
    }
    SetStatusPart(1, dsp);

    if (g.statsDirty) {
        g.statsDirty = false;
        auto selected = SelectedTracks();
        double total = 0;
        auto& items = Active().items;
        std::wstring text;
        if (!selected.empty()) {
            for (TrackId id : selected) total += g_lib[id].Duration();
            text = std::to_wstring(selected.size()) + L" selected  \x2022  " + FormatTotalDuration(HeardSeconds(total, g.speed * g.tempo));
        } else {
            for (uint32_t i : g.view) total += g_lib[items[i]].Duration();
            text = std::to_wstring(g.view.size()) + (g.filter.empty() ? L"" : L" of " + std::to_wstring(items.size())) +
                   L" tracks  \x2022  " + FormatTotalDuration(HeardSeconds(total, g.speed * g.tempo));
        }
        SetStatusPart(2, text);
    }
    if (RadioActive()) SetStatusPart(2, std::to_wstring(RadioCount()) + L" stations");
    else if (OnlineBrowseActive()) {
        const size_t n = OnlineBrowseCount();
        SetStatusPart(2, std::to_wstring(n) + (n == 1 ? L" online result" : L" online results"));
    } else if (ShelfActive()) {
        const size_t discs = ShelfDiscCount();
        const size_t trayN = ShelfTrayCount();
        std::wstring st = std::to_wstring(discs) + (discs == 1 ? L" disc" : L" discs");
        if (trayN > 0) st += L"  \x2022  " + std::to_wstring(trayN) + L" in tray";
        SetStatusPart(2, st);
    }
}

// ---------------------------------------------------------------------------
// The status bar's middle part: each item is a button. ReplayGain switches on and off,
// EQ opens the equalizer, and the output switches between shared and exclusive.

void DrawStatusItems(HDC dc, RECT r) {
    HWND tips = g.tips;
    for (int i = 0; i < 3; ++i) g.statusItemRects[i] = {};
    int x = r.left;
    for (int i = 0; i < (int)g.statusItems.size() && i < 3; ++i) {
        const std::wstring& s = g.statusItems[i];
        SIZE ext{};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &ext);
        RECT tr{x, r.top, std::min<int>(x + ext.cx, r.right), r.bottom};
        DrawTextW(dc, s.c_str(), (int)s.size(), &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        g.statusItemRects[i] = {tr.left - S(3), r.top - S(2), tr.right + S(3), r.bottom + S(2)};
        if (tips) {
            TTTOOLINFOW ti{sizeof(ti)};
            ti.hwnd = g.status;
            ti.uId = 100 + i;
            ti.rect = g.statusItemRects[i];
            SendMessageW(tips, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
        x = tr.right;
        if (i + 1 < (int)g.statusItems.size()) {
            RECT sep{x, r.top, r.right, r.bottom};
            DrawTextW(dc, L"  |  ", -1, &sep, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            GetTextExtentPoint32W(dc, L"  |  ", 5, &ext);
            x += ext.cx;
        }
        if (x >= r.right) break;
    }
}

void ClickStatusItem(int item) {
    switch (item) {
        case 0:
            OnCommand(IDM_RG_ENABLE, 0, nullptr);
            break;
        case 1: ShowEqualizer(); break;
        // Shared, then exclusive, then ASIO when a driver is installed, then shared again.
        case 2: {
            const int next = g.output == 0 ? IDM_OUTPUT_EXCLUSIVE :
                             g.output == 1 && !ListAsioDrivers().empty() ? IDM_OUTPUT_ASIO : IDM_OUTPUT_SHARED;
            OnCommand(next, 0, nullptr);
            break;
        }
    }
    UpdateStatus();
}

void SetOutput(int mode) {
    g.output = (uint8_t)std::clamp(mode, 0, 2);
    IniWrite(L"Player", L"Exclusive", std::to_wstring(g.output).c_str());
    sfx::SetSuppressed(g.output != 0);  // lets go of the device before exclusive or ASIO output asks for it
    g.engine.SetOutputMode((OutputMode)g.output, g.asioDriver);
    if (g.output == 0) {
        ShowMessage(L"Shared output.");
    } else if (g.output == 1) {
        ShowMessage(L"Exclusive output: each track at its own rate, bit-perfect at 100% volume with EQ, "
                    L"crossfeed and ReplayGain off. Other programs can't play sound meanwhile.");
    } else {
        const std::vector<AsioDriverInfo> drivers = ListAsioDrivers();
        std::wstring name = drivers.empty() ? std::wstring() : drivers.front().name;
        for (const AsioDriverInfo& d : drivers)
            if (!_wcsicmp(d.name.c_str(), g.asioDriver.c_str())) name = d.name;
        ShowMessage(drivers.empty()
            ? std::wstring(L"ASIO output plays once an ASIO driver is installed; until then output stays shared.")
            : L"ASIO output through " + name + L": each track at its own rate, bit-perfect at 100% volume with EQ, "
              L"crossfeed and ReplayGain off. The driver's own settings choose its buffer size.");
    }
}

void ShowAsioDrivers() {
    const std::vector<AsioDriverInfo> drivers = ListAsioDrivers();
    HMENU menu = CreatePopupMenu();
    if (drivers.empty()) AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No ASIO driver is installed");
    bool chosen = false;
    for (size_t i = 0; i < drivers.size() && i < (size_t)kMaxAsioDrivers; ++i) {
        const bool current = !_wcsicmp(drivers[i].name.c_str(), g.asioDriver.c_str());
        chosen |= current;
        AppendMenuW(menu, MF_STRING | (current ? MF_CHECKED : 0), IDM_ASIO_DRIVER_BASE + (int)i, drivers[i].name.c_str());
    }
    // An unset or uninstalled choice plays through the first driver, so that one shows as chosen.
    if (!chosen && !drivers.empty()) CheckMenuItem(menu, IDM_ASIO_DRIVER_BASE, MF_BYCOMMAND | MF_CHECKED);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool playing = g.engine.Output().asio;
    AppendMenuW(menu, MF_STRING | (playing ? 0 : MF_GRAYED), IDM_ASIO_PANEL, L"Driver &settings...");
    POINT pt;
    GetCursorPos(&pt);
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(menu);
    if (command) OnCommand(command, 0, nullptr);
}

// ---------------------------------------------------------------------------
// Network speakers (speakers.h): a search on a worker, its result as a menu at the pointer, and the
// choice saved and handed to the engine.

static std::vector<speakers::Speaker> g_speakers;  // the last search's, which the menu ids index
static ULONGLONG g_speakersAt = 0;                   // when it finished
static bool g_searchingSpeakers = false;
static std::thread g_speakerWorker;

static void SpeakerMenu() {
    speakers::Speaker chosen;
    const bool on = speakers::ParseDeviceId(g.networkSpeaker, chosen);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (on ? 0 : MF_CHECKED), IDM_SPEAKER_HERE, L"&This computer");
    bool listed = false;
    for (size_t i = 0; i < g_speakers.size() && i < (size_t)kMaxSpeakers; ++i) {
        const speakers::Speaker& s = g_speakers[i];
        const bool current = on && s.udn == chosen.udn;
        listed |= current;
        std::wstring label = FromUtf8(s.name);
        if (!s.model.empty() && s.model != s.name) label += L"  (" + FromUtf8(s.model) + L")";
        AppendMenuW(menu, MF_STRING | (current ? MF_CHECKED : 0), IDM_SPEAKER_BASE + (int)i, label.c_str());
    }
    if (on && !listed)
        AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_CHECKED, 0, (FromUtf8(chosen.name) + L"  (not found just now)").c_str());
    if (g_speakers.empty()) AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No network speakers found");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_SPEAKER_SEARCH, L"&Look again");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g.hwnd);
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    DestroyMenu(menu);
    if (command) OnCommand(command, 0, nullptr);
}

#ifndef CORDINAL_NO_SPEAKERS
void ShowSpeakers(bool search) {
    if (!search && g_speakersAt && GetTickCount64() - g_speakersAt < 60000) {
        SpeakerMenu();
        return;
    }
    if (g_searchingSpeakers) return;
    if (g_speakerWorker.joinable()) g_speakerWorker.join();
    g_searchingSpeakers = true;
    ShowMessage(L"Looking for network speakers...");
    HWND hwnd = g.hwnd;
    g_speakerWorker = std::thread([hwnd] {
        auto found = std::make_unique<std::vector<speakers::Speaker>>(speakers::Discover(2500));
        if (PostMessageW(hwnd, WM_APP_SPEAKERS, 0, (LPARAM)found.get())) found.release();
    });
}

void OnSpeakersFound(LPARAM result) {
    std::unique_ptr<std::vector<speakers::Speaker>> found(reinterpret_cast<std::vector<speakers::Speaker>*>(result));
    g_searchingSpeakers = false;
    if (!found || g.closing) return;
    g_speakers = std::move(*found);
    g_speakersAt = GetTickCount64();
    ShowMessage(g_speakers.empty() ? L"No network speakers answered. They have to be on this computer's network."
                                   : std::to_wstring(g_speakers.size()) + (g_speakers.size() == 1 ? L" network speaker" : L" network speakers") +
                                         L" found.");
    if (GetForegroundWindow() == g.hwnd) SpeakerMenu();
}

void StopSpeakers(HWND hwnd) {
    if (g_speakerWorker.joinable()) g_speakerWorker.join();
    g_searchingSpeakers = false;
    MSG msg;
    while (PeekMessageW(&msg, hwnd, WM_APP_SPEAKERS, WM_APP_SPEAKERS, PM_REMOVE))
        delete reinterpret_cast<std::vector<speakers::Speaker>*>(msg.lParam);
}

void SpeakerCommand(int id) {
    if (id == IDM_SPEAKER_HERE) SetSpeakerOutput({});
    else if ((size_t)(id - IDM_SPEAKER_BASE) < g_speakers.size()) SetSpeakerOutput(speakers::DeviceId(g_speakers[id - IDM_SPEAKER_BASE]));
}

void SetSpeakerOutput(const std::string& id) {
    g.networkSpeaker = id;
    IniWrite(L"Player", L"Speaker", FromUtf8(id).c_str());
    g.engine.SetSpeaker(id);
    speakers::Speaker s;
    if (!speakers::ParseDeviceId(id, s)) ShowMessage(L"Playing on this computer.");
    else ShowMessage(L"Playing on " + FromUtf8(s.name) + L": cordinal sends it what you hear here, EQ and ReplayGain "
                     L"included. It starts a moment after you press play.");
}
#else
void ShowSpeakers(bool) {}
void OnSpeakersFound(LPARAM) {}
void StopSpeakers(HWND) {}
void SpeakerCommand(int) {}
void SetSpeakerOutput(const std::string&) {}
#endif

static int StatusItemAt(POINT pt) {
    for (int i = 0; i < (int)g.statusItems.size() && i < 3; ++i)
        if (PtInRect(&g.statusItemRects[i], pt)) return i;
    return -1;
}

LRESULT CALLBACK StatusSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;  // the paint below covers the whole bar
        case WM_PAINT: {
            // Painted off screen through the control's own paint (its parts are owner drawn),
            // then the light 3D size grip that comctl32 adds for a resizable parent is covered:
            // the window's corner resizes it anyway.
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, (int)rc.right), std::max(1, (int)rc.bottom));
            HGDIOBJ oldBmp = SelectObject(mem, bmp);
            FillSolid(mem, rc, SurfaceColor());
            DefSubclassProc(h, WM_PAINT, (WPARAM)mem, 0);
            RECT last{};
            int parts = (int)SendMessageW(h, SB_GETPARTS, 0, 0);
            if (parts > 0 && SendMessageW(h, SB_GETRECT, parts - 1, (LPARAM)&last) && last.right < rc.right)
                FillSolid(mem, {last.right - S(2), rc.top, rc.right, rc.bottom}, SurfaceColor());
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_SETCURSOR: {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (StatusItemAt(pt) >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        }
        case WM_LBUTTONUP: {
            int item = StatusItemAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            if (item >= 0) {
                ClickStatusItem(item);
                return 0;
            }
            break;
        }
        case WM_NCDESTROY:
            RemoveWindowSubclass(h, StatusSubclass, 0);
            break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

void ShowPlaybackTime(double pos, double duration) {
    SetTextIfChanged(g.elapsed, FormatDuration(pos));
    SetTextIfChanged(g.time, g.timeRemaining ? L"-" + FormatDuration(std::max(0.0, duration - pos)) : FormatDuration(duration));
}

namespace {
// Track atmosphere runtime state (UI thread only): fuses cover art and audio peaks (or live bands
// while decoding / on radio) into the six feelings (atmosphere.h), breathing softly around the cover
// art while music plays.
constexpr UINT_PTR kFeelTimer = 150;      // on g.hwnd, beside kArtFadeTimer (149)
constexpr UINT_PTR kDiscSpinTimer = 151;  // spins the printed picture-disc cover while playing
atmosphere::ArtProfile s_artProfile;
atmosphere::AudioProfile s_audioProfile;
bool s_audioFromPeaks = false;
atmosphere::FeelSmoother s_feelSmoother;
GlowPulse s_feelPulse;
bool s_feelTimerOn = false;
bool s_discTimerOn = false;
float s_discAngle = 0.0f;
LARGE_INTEGER s_discLastQpc{};
LARGE_INTEGER s_discQpcFreq{};
bool s_discDrag = false;
bool s_discScratching = false;
bool s_discWasPaused = false;
POINT s_discDownPt{};
float s_discLastAng = 0.0f;
double s_discTargetSec = 0.0;
double s_discDur = 0.0;
ULONGLONG s_feelEpoch = 0;
ULONGLONG s_feelLiveAt = 0;
float s_feelBeat = 0;

bool FeelAnimationsOn() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on != FALSE;
}

double FeelNowSeconds() {
    ULONGLONG now = GetTickCount64();
    if (!s_feelEpoch) s_feelEpoch = now;
    return (double)(now - s_feelEpoch) / 1000.0;
}

// Safe aura region surrounding `g.artRect`: expands into the player panel's empty margin around the
// cover art, clamping strictly inside `g.playerRect` and stopping shy of `g.npTitle` so no Win32
// child control is overlapped.
RECT CoverAuraRect() {
    RECT r = g.artRect;
    if (IsRectEmpty(&r)) return r;
    const int pad = S(28);
    r.left -= pad;
    r.top -= pad;
    r.right += pad;
    r.bottom += pad;
    if (!IsRectEmpty(&g.playerRect)) {
        r.left = std::max(r.left, g.playerRect.left);
        r.top = std::max(r.top, g.playerRect.top);
        r.right = std::min(r.right, g.playerRect.right);
        r.bottom = std::min(r.bottom, g.playerRect.bottom);
    } else if (g.hwnd) {
        RECT client{};
        GetClientRect(g.hwnd, &client);
        r.left = std::max(r.left, client.left);
        r.top = std::max(r.top, client.top);
        r.right = std::min(r.right, client.right);
        r.bottom = std::min(r.bottom, client.bottom);
    }
    if (g.npTitle && IsWindowVisible(g.npTitle)) {
        RECT tr{};
        GetWindowRect(g.npTitle, &tr);
        MapWindowPoints(nullptr, g.hwnd, (POINT*)&tr, 2);
        if (tr.top >= g.artRect.bottom) r.bottom = std::min(r.bottom, tr.top);
        else if (tr.left >= g.artRect.right) r.right = std::min(r.right, tr.left);
    }
    r.left = std::min(r.left, g.artRect.left);
    r.top = std::min(r.top, g.artRect.top);
    r.right = std::max(r.right, g.artRect.right);
    r.bottom = std::max(r.bottom, g.artRect.bottom);
    return r;
}

void StopFeelTimer() {
    if (s_feelTimerOn && g.hwnd) KillTimer(g.hwnd, kFeelTimer);
    s_feelTimerOn = false;
}

bool FeelWindowVisible() {
    return g.hwnd && !g.closing && IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd) && !IsRectEmpty(&g.artRect);
}

void SyncFeelTimer() {
    const bool playing = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    const bool active = atmosphere::TrackFeelConfig().EffectiveStrength() > 0 &&
                        (s_feelSmoother.Current().Active() || s_feelSmoother.Target().Active());
    const bool want = FeelWindowVisible() && active && FeelAnimationsOn() && (playing || s_feelSmoother.Transitioning());
    if (want && !s_feelTimerOn) s_feelTimerOn = SetTimer(g.hwnd, kFeelTimer, 50, nullptr) != 0;
    else if (!want && s_feelTimerOn) StopFeelTimer();
}

void UpdateTargetFeel() {
    const bool active = atmosphere::TrackFeelConfig().EffectiveStrength() > 0 && (g.playing != kNone || RadioPlaying());
    atmosphere::TrackFeel next = active ? atmosphere::Evaluate(s_audioProfile, s_artProfile) : atmosphere::TrackFeel{};
    const bool changed = next != s_feelSmoother.Target();
    s_feelSmoother.SetTarget(next, FeelNowSeconds(), FeelAnimationsOn() && FeelWindowVisible());
    SyncFeelTimer();
    if (changed && g.hwnd && !IsRectEmpty(&g.artRect)) {
        RECT aura = CoverAuraRect();
        InvalidateRect(g.hwnd, &aura, FALSE);
    }
}

void FeelTick() {
    const bool enabled = atmosphere::TrackFeelConfig().EffectiveStrength() > 0;
    const bool active = g.playing != kNone || RadioPlaying();
    if (!enabled) {
        if (s_feelSmoother.Current().Active() || s_feelSmoother.Target().Active() || s_feelSmoother.Transitioning()) {
            s_feelSmoother.Clear();
            s_feelBeat = 0;
        }
        StopFeelTimer();
        ListAtmosphereWake();
        return;
    }
    if (s_feelSmoother.Transitioning()) s_feelSmoother.Step(FeelNowSeconds());
    if (!active) {
        if (s_audioProfile.valid || s_feelSmoother.Target().Active()) {
            s_audioProfile = {};
            s_audioFromPeaks = false;
            s_feelBeat = 0;
            UpdateTargetFeel();
            RefreshPlayerTint();
        }
        SyncFeelTimer();
        ListAtmosphereWake();
        return;
    }
    // Live audio fallback for radio streams or tracks whose cached peaks are still decoding.
    if (!s_audioFromPeaks && !g.engine.Paused()) {
        const ULONGLONG now = GetTickCount64();
        if (now - s_feelLiveAt >= 350) {
            s_feelLiveAt = now;
            std::array<float, 64 * kMoodBands> bands{};
            std::array<uint8_t, 64> peaks{};
            if (g.engine.WaveformBands(bands.data(), 64) && g.engine.WaveformPeaks(peaks.data(), 64)) {
                auto live = atmosphere::AnalyzeLive(bands.data(), peaks.data(), 64);
                if (live.valid) {
                    const auto prev = s_feelSmoother.Target();
                    s_audioProfile = live;
                    UpdateTargetFeel();
                    if (s_feelSmoother.Target() != prev) RefreshPlayerTint();
                }
            }
        }
    }
    SyncFeelTimer();
    ListAtmosphereWake();
}

// What names the now playing tile when there is no art: the album, or the title for a single.
std::wstring CoverTileName() {
    TrackId id = g.playing != kNone ? g.playing : g.resumeOn ? g.resumeTrack : kNone;
    std::wstring name;
    if (id != kNone && id < g_lib.Count()) {
        name = FormatTitle(L"[%album%]", Lookup(id, false));
        if (name.empty()) name = FormatTitle(L"[%title%]", Lookup(id, false));
    }
    return name;
}
}  // namespace

const atmosphere::TrackFeel& ActiveTrackFeel() {
    static const atmosphere::TrackFeel kEmpty{};
    if (atmosphere::TrackFeelConfig().EffectiveStrength() <= 0) return kEmpty;
    return s_feelSmoother.Current();
}

const atmosphere::TrackFeel& TargetTrackFeel() {
    static const atmosphere::TrackFeel kEmpty{};
    if (atmosphere::TrackFeelConfig().EffectiveStrength() <= 0) return kEmpty;
    return s_feelSmoother.Target();
}

float FeelBreath() {
    const auto& feel = ActiveTrackFeel();
    if (!feel.Active()) return 0.0f;
    return 0.5f + 0.5f * std::sin((float)FeelNowSeconds() * 1.15f);
}

float FeelBeat() { return s_feelBeat; }

void RefreshAtmosphereAudio(const Peaks* peaks) {
    if (atmosphere::TrackFeelConfig().EffectiveStrength() <= 0) {
        s_audioProfile = {};
        s_audioFromPeaks = false;
        return;
    }
    if (peaks) {
        s_audioProfile = atmosphere::AnalyzePeaks(*peaks);
        s_audioFromPeaks = s_audioProfile.valid;
    } else {
        s_audioProfile = {};
        s_audioFromPeaks = false;
    }
    const auto prev = s_feelSmoother.Target();
    UpdateTargetFeel();
    if (s_feelSmoother.Target() != prev) RefreshPlayerTint();
}

bool FeelTimer(WPARAM id) {
    if (id != kFeelTimer) return false;
    const double now = FeelNowSeconds();
    s_feelSmoother.Step(now);
    if ((g.playing != kNone || RadioPlaying()) && !g.engine.Paused()) {
        std::array<uint8_t, 64> heard{};
        if (g.engine.WaveformPeaks(heard.data(), heard.size()))
            s_feelBeat = s_feelPulse.Step(heard.data(), (int)heard.size(), now);
    } else {
        s_feelBeat *= 0.85f;
    }
    SyncFeelTimer();
    if (g.hwnd && !IsRectEmpty(&g.artRect)) {
        RECT aura = CoverAuraRect();
        InvalidateRect(g.hwnd, &aura, FALSE);
    }
    return true;
}

void SyncCoverDiscTimer() {
    const bool playing = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    const bool want = playing && !s_discScratching && ShelfPlayerCoverDisc() && !ShelfActive() &&
                      FeelWindowVisible() && FeelAnimationsOn() && (g.artRect.right - g.artRect.left) >= S(36);
    if (want && !s_discTimerOn) {
        if (!s_discQpcFreq.QuadPart) QueryPerformanceFrequency(&s_discQpcFreq);
        QueryPerformanceCounter(&s_discLastQpc);
        s_discTimerOn = SetTimer(g.hwnd, kDiscSpinTimer, 30, nullptr) != 0;
    } else if (!want && s_discTimerOn) {
        if (g.hwnd) KillTimer(g.hwnd, kDiscSpinTimer);
        s_discTimerOn = false;
    }
}

bool CoverDiscTimer(WPARAM id) {
    if (id != kDiscSpinTimer) return false;
    const bool playing = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    if (!playing || s_discScratching || !ShelfPlayerCoverDisc() || ShelfActive() || !FeelWindowVisible() ||
        !FeelAnimationsOn()) {
        SyncCoverDiscTimer();
        return true;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 0.030f;
    if (s_discQpcFreq.QuadPart > 0 && s_discLastQpc.QuadPart > 0) {
        dt = (float)((double)(now.QuadPart - s_discLastQpc.QuadPart) / (double)s_discQpcFreq.QuadPart);
        dt = std::clamp(dt, 0.001f, 0.08f);
    }
    s_discLastQpc = now;
    s_discAngle += 0.44f * dt;  // calm, vinyl/CD-player rotation (~14s per revolution)
    if (s_discAngle > 6.2831853f) s_discAngle -= 6.2831853f;
    if (g.hwnd && !IsRectEmpty(&g.artRect)) {
        RECT inv = atmosphere::TrackFeelConfig().EffectiveStrength() > 0 && ActiveTrackFeel().Active()
                       ? CoverAuraRect()
                       : g.artRect;
        InvalidateRect(g.hwnd, &inv, FALSE);
    }
    return true;
}

bool CoverDiscSetCursor(POINT pt) {
    if (!ShelfPlayerCoverDisc() || ShelfActive() || IsRectEmpty(&g.artRect)) return false;
    if ((g.artRect.right - g.artRect.left) < S(36) || g.playing == kNone || RadioPlaying()) return false;
    if (!PtInRect(&g.artRect, pt)) return false;
    SetCursor(LoadCursorW(nullptr, IDC_HAND));
    return true;
}

bool CoverDiscMouse(UINT msg, POINT pt) {
    auto repaintDisc = [] {
        if (g.hwnd && !IsRectEmpty(&g.artRect)) {
            RECT inv = atmosphere::TrackFeelConfig().EffectiveStrength() > 0 && ActiveTrackFeel().Active()
                           ? CoverAuraRect()
                           : g.artRect;
            InvalidateRect(g.hwnd, &inv, FALSE);
        }
    };
    const int cx = (g.artRect.left + g.artRect.right) / 2;
    const int cy = (g.artRect.top + g.artRect.bottom) / 2;

    if (msg == WM_LBUTTONDOWN) {
        if (!ShelfPlayerCoverDisc() || ShelfActive() || IsRectEmpty(&g.artRect)) return false;
        if ((g.artRect.right - g.artRect.left) < S(36) || !PtInRect(&g.artRect, pt)) return false;
        if (g.playing == kNone || RadioPlaying()) return false;
        s_discDrag = true;
        s_discScratching = false;
        s_discDownPt = pt;
        s_discLastAng = std::atan2((float)(pt.y - cy), (float)(pt.x - cx));
        s_discDur = g.engine.Duration();
        if (s_discDur <= 0.0 && g.playing < g_lib.Count()) s_discDur = g_lib[g.playing].Duration();
        SetCapture(g.hwnd);
        return true;
    }
    if (!s_discDrag) return false;

    if (msg == WM_MOUSEMOVE) {
        const float ang = std::atan2((float)(pt.y - cy), (float)(pt.x - cx));
        if (!s_discScratching) {
            if (std::abs(pt.x - s_discDownPt.x) < S(3) && std::abs(pt.y - s_discDownPt.y) < S(3)) return true;
            s_discWasPaused = g.engine.Paused();
            s_discTargetSec = g.engine.Position();
            if (s_discDur <= 0.0) s_discDur = g.engine.Duration();
            if (!g.engine.BeginScratch(s_discTargetSec)) return true;
            s_discScratching = true;
            s_discLastAng = ang;
            SyncCoverDiscTimer();
            repaintDisc();
        }
        float dAng = ang - s_discLastAng;
        while (dAng > 3.14159265f) dAng -= 6.2831853f;
        while (dAng < -3.14159265f) dAng += 6.2831853f;
        // Avoid erratic angle jumps if the cursor passes straight over the exact spindle center
        const float distFromCenter = std::hypot((float)(pt.x - cx), (float)(pt.y - cy));
        if (distFromCenter < 6.0f) dAng = 0.0f;
        s_discLastAng = ang;

        s_discAngle += dAng;
        while (s_discAngle >= 6.2831853f) s_discAngle -= 6.2831853f;
        while (s_discAngle < 0.0f) s_discAngle += 6.2831853f;

        // 4.5 seconds per full 360° clockwise/counter-clockwise rotation (authentic CDJ jog-wheel feel!)
        constexpr double kSecPerRev = 4.5;
        s_discTargetSec += ((double)dAng / 6.28318530718) * kSecPerRev;
        if (s_discTargetSec < 0.0) s_discTargetSec = 0.0;
        if (s_discDur > 0.0 && s_discTargetSec > s_discDur) s_discTargetSec = s_discDur;
        g.engine.SetScratchPosition(s_discTargetSec);

        if (g.seek && s_discDur > 0.0) {
            LPARAM pos = (LPARAM)std::clamp(s_discTargetSec / s_discDur * 1000.0, 0.0, 1000.0);
            SendMessageW(g.seek, TBM_SETPOS, TRUE, pos);
        }
        ShowPlaybackTime(s_discTargetSec, s_discDur);
        repaintDisc();
        return true;
    }

    if (msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED) {
        const bool wasScratch = s_discScratching;
        s_discDrag = false;
        s_discScratching = false;
        if (msg == WM_LBUTTONUP && GetCapture() == g.hwnd) ReleaseCapture();
        if (wasScratch) {
            g.engine.EndScratch(!s_discWasPaused);
            SyncCoverDiscTimer();
            repaintDisc();
        } else if (msg == WM_LBUTTONUP) {
            if (!Resume()) RevealPlayingTrack();
        }
        return true;
    }
    return false;
}

void FeelPreferenceChanged() {
    if (atmosphere::TrackFeelConfig().EffectiveStrength() > 0) {
        if (!g.art.Empty() && !s_artProfile.valid)
            s_artProfile = atmosphere::AnalyzeArt((const uint8_t*)g.art.pixels.data(), g.art.pixels.size(), true);
        RefreshAtmosphereFromWaveform();
    } else {
        s_artProfile = {};
        s_audioProfile = {};
        s_audioFromPeaks = false;
        s_feelBeat = 0;
        s_feelSmoother.Clear();
    }
    UpdateTargetFeel();
    ApplyTheme();
    UpdateStatus();
    ListAtmosphereChanged();
    if (g.seek) InvalidateRect(g.seek, nullptr, FALSE);
    if (g.hwnd && !IsRectEmpty(&g.playerRect))
        RedrawWindow(g.hwnd, &g.playerRect, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void RefreshPlayerTint() {
    const int feelStrength = atmosphere::TrackFeelConfig().EffectiveStrength();
    if (!g.art.Empty()) {
        if (feelStrength > 0) {
            s_artProfile = atmosphere::AnalyzeArt((const uint8_t*)g.art.pixels.data(), g.art.pixels.size(), true);
            g.playerHue = s_artProfile.hue;
        } else {
            s_artProfile = {};
            g.playerHue = CoverHue((const uint8_t*)g.art.pixels.data(), g.art.pixels.size(), true);
        }
    } else {
        s_artProfile = {};
        g.playerHue = CoverTileHue(CoverTileName());
    }
    if (feelStrength > 0) UpdateTargetFeel();
    // With Album colours on the whole interface (or Track feel on Light/Dark), a new hue or feel
    // recolours the palette; ApplyTheme then calls back here with the palette current.
    if (RefreshAlbumPalette()) return;
    Rgb surface = PlayerSurface(P(), g.playerHue);
    if (feelStrength > 0 && !P().from)
        surface = atmosphere::FeelPlayerSurface(P(), surface, TargetTrackFeel(), feelStrength);
    if (g.playerBrush && surface == g.playerSurface) return;
    if (g.playerBrush) DeleteObject(g.playerBrush);
    g.playerSurface = surface;
    g.playerBrush = CreateSolidBrush(Ref(surface));
    if (g.hwnd && !IsRectEmpty(&g.playerRect))
        RedrawWindow(g.hwnd, &g.playerRect, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// The now playing cover, filling its square; without art, the album's own tile (the title's for a
// single), or a plain note before anything has played. When Track feel is active, composes a
// refined, whisper-soft halation into the margin around the cover in one flicker-free blit.
namespace {
struct DiscDib {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* bits = nullptr;
    int w = 0, h = 0;

    bool Ready(HDC target, int nw, int nh) {
        if (dc && w == nw && h == nh && bits) return true;
        Release();
        HDC mem = CreateCompatibleDC(target);
        if (!mem) return false;
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(bi.bmiHeader), nw, -nh, 1, 32};
        void* p = nullptr;
        HBITMAP created = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        if (!created || !p) {
            if (created) DeleteObject(created);
            DeleteDC(mem);
            return false;
        }
        dc = mem;
        bmp = created;
        bits = static_cast<uint32_t*>(p);
        w = nw;
        h = nh;
        old = SelectObject(dc, bmp);
        return true;
    }

    void Release() {
        if (dc && old) SelectObject(dc, old);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        bmp = nullptr;
        old = nullptr;
        bits = nullptr;
        w = h = 0;
    }
};
DiscDib s_discDib;

}  // namespace

void ReleasePlaybackMemory() {
    s_discDib.Release();
}

void PaintArt(HDC dc) {
    RECT r = g.artRect;
    const int feelStrength = atmosphere::TrackFeelConfig().EffectiveStrength();
    const auto& feel = ActiveTrackFeel();
    const RECT aura = feelStrength > 0 && feel.Active() ? CoverAuraRect() : r;
    const bool drawAura = feelStrength > 0 && feel.Active() &&
                          (aura.left < r.left || aura.top < r.top || aura.right > r.right || aura.bottom > r.bottom);
    const bool asDisc = ShelfPlayerCoverDisc() && (r.right - r.left) >= S(36) && (r.bottom - r.top) >= S(36);
    const bool discPlaying = (g.playing != kNone || RadioPlaying()) && !g.engine.Paused();
    if (asDisc) SyncCoverDiscTimer();
    if (drawAura) {
        const int w = aura.right - aura.left, h = aura.bottom - aura.top;
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(bi.bmiHeader), w, -h, 1, 32};
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp && bits) {
            const Rgb bgRgb = g.playerSurface ? g.playerSurface : P().surface;
            const RECT local{r.left - aura.left, r.top - aura.top, r.right - aura.left, r.bottom - aura.top};
            atmosphere::RenderCoverAura(static_cast<uint32_t*>(bits), w, h, local.left, local.top,
                                        local.right - local.left, local.bottom - local.top, bgRgb, g.dark, feel,
                                        feelStrength, (float)FeelNowSeconds(), s_feelBeat, true);
            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, bmp);
            RECT cr = local;
            bool drewDisc = false;
            if (asDisc) {
                Rgb tileCol = CoverTileFor(CoverTileName()).tile;
                drewDisc = ShelfPaintPlayerCoverDisc(static_cast<uint32_t*>(bits), w, h, local, g.art, tileCol,
                                                     s_discAngle, discPlaying, s_discScratching);
            }
            if (!drewDisc) {
                if (int cover = g.art.Empty() ? 0 : DiscCoverSide(cr.right - cr.left); cover && !g.disc.Empty()) {
                    int top = cr.top + (cr.bottom - cr.top - cover) / 2;
                    DrawDiscArt(mem, {cr.right - cover, top, cr.right, top + cover}, g.disc);
                    cr = {cr.left, top, cr.left + cover, top + cover};
                }
                if (PaintArtFade(mem, cr, CoverTileName())) {
                    // the change to the next cover is under way
                } else if (!g.art.Empty()) {
                    DrawCoverArt(mem, cr, g.art);
                } else {
                    DrawCoverPlaceholder(mem, cr, CoverTileName());
                }
            }
            GdiFlush();
            BitBlt(dc, aura.left, aura.top, w, h, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
            DeleteObject(bmp);
            if (!drewDisc) {
                // Draw the 1 px rim on the target DC so an edge flush with `aura` is never clipped.
                RECT frame{cr.left + aura.left, cr.top + aura.top, cr.right + aura.left, cr.bottom + aura.top};
                DrawCoverFrame(dc, frame);
            }
            return;
        }
        if (bmp) DeleteObject(bmp);
    }
    if (asDisc) {
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (w > 0 && h > 0 && s_discDib.Ready(dc, w, h)) {
            GdiFlush();
            const Rgb bgRgb = g.playerSurface ? g.playerSurface : P().surface;
            const uint32_t fill = 0xFF000000u | (bgRgb & 0x00FFFFFFu);
            std::fill(s_discDib.bits, s_discDib.bits + (size_t)w * (size_t)h, fill);
            Rgb tileCol = CoverTileFor(CoverTileName()).tile;
            if (ShelfPaintPlayerCoverDisc(s_discDib.bits, w, h, {0, 0, w, h}, g.art, tileCol, s_discAngle,
                                          discPlaying, s_discScratching)) {
                BitBlt(dc, r.left, r.top, w, h, s_discDib.dc, 0, 0, SRCCOPY);
                return;
            }
        }
    }
    // Disc art peeks out from behind the cover, which moves left and shrinks to make room.
    if (int cover = g.art.Empty() ? 0 : DiscCoverSide(r.right - r.left); cover && !g.disc.Empty()) {
        FillRect(dc, &r, PlayerBrush());  // the player's background, under the disc's corners
        int top = r.top + (r.bottom - r.top - cover) / 2;
        DrawDiscArt(dc, {r.right - cover, top, r.right, top + cover}, g.disc);
        r = {r.left, top, r.left + cover, top + cover};
    }
    if (PaintArtFade(dc, r, CoverTileName())) {
        // the change to the next cover is under way
    } else if (!g.art.Empty()) {
        DrawCoverArt(dc, r, g.art);
    } else {
        DrawCoverPlaceholder(dc, r, CoverTileName());
    }
    DrawCoverFrame(dc, r);
}

// ---------------------------------------------------------------------------
// Play statistics. A track counts as played once it has actually been heard for half its
// length (at most 4 minutes, the scrobbling rule); leaving it earlier by hand is a skip.

void TrackListening() {
    if (g.playing == kNone || g.engine.Paused()) return;
    double pos = g.engine.Position();
    if (DiscoverIsPreview(g.playing)) {  // a preview never feeds taste or statistics
        g.statTrack = g.playing;
        g.lastPos = pos;
        return;
    }
    if (g.statTrack != g.playing) {
        g.statTrack = g.playing;
        g.listened = 0;
        g.lastPos = pos;
        NoteSession(g.playing);
        return;
    }
    double delta = pos - g.lastPos;
    // Seeks jump further and don't count. Lightweight mode ticks once a second, not four times.
    if (delta > 0 && delta < (LightweightHidesWindow() ? 3.5 : 1.5)) g.listened += delta;
    double duration = g.statTrack < g_lib.Count() ? g_lib[g.statTrack].Duration() : 0;
    ObservePlayback(g.statTrack, g.lastPos, pos, duration);
    g.lastPos = pos;
}

void FinishListening(bool manual) {
    if (g.statTrack == kNone) return;
    if (DiscoverIsPreview(g.statTrack)) {  // not a play: the preview is not in the library
        g.statTrack = kNone;
        g.listened = 0;
        return;
    }
    // Credit the last partial tick; after a natural transition the position already belongs
    // to the next track, so only a manual change reads it.
    if (manual) TrackListening();
    if (ConsumeTasteSave()) g.dirty = true;
    TrackId id = g.statTrack;
    g.statTrack = kNone;
    RecordListening(id, g.listened, manual);
    g.listened = 0;
}

// Both the audio engine and paired browsers commit on the UI thread through the same rules.
void RecordListening(TrackId id, double seconds, bool manual, uint32_t when) {
    if (id >= g_lib.Count() || DiscoverIsPreview(id)) return;
    Track& t = g_lib[id];
    double needed = std::clamp(t.Duration() * 0.5, 1.0, 240.0);
    bool counted = seconds >= needed;
    bool skip = !counted && manual && seconds >= 0.5;
    if (!counted && !skip) return;
    NoteSession(id);
    uint32_t previousLastPlayed = t.lastPlayed;
    uint32_t now = when ? std::min(when, UnixNow()) : UnixNow();
    if (counted) {
        ++t.playCount;
        if (!t.firstPlayed || now < t.firstPlayed) t.firstPlayed = now;
        t.lastPlayed = std::max(t.lastPlayed, now);  // an older offline play doesn't move it back
        if (t.playCount == 100 || t.playCount == 250 || t.playCount == 500 || t.playCount % 1000 == 0) {
            std::wstring title = g_lib.Str(t.title);
            ShowMessage(std::to_wstring(t.playCount) + L"th play: " + (title.empty() ? g_lib.Str(t.file) : title) + L".");
            PlaySfx(Sfx::Milestone);
        }
    } else {
        ++t.skipCount;
    }
    LogPlay(id, now, seconds, counted, skip);  // before the award: its fatigue rule reads the log
    AnnouncePoints(AwardListen(id, seconds, counted, skip, previousLastPlayed));
    if (counted) PlatformCountedPlay(id, now, seconds, when == 0);
    g_lib.Touch();
    g.dirty = true;
}

// A WM_ENGINE event from the engine, on the UI thread. Events for tokens issued before the last
// Stop are stale and dropped. TrackStarted is where `g.playing` is updated; Ended clears it.
void OnEngineEvent(EngineEvent e, unsigned long long token) {
    if (RadioEngineEvent(e, token)) return;
    std::wstring problem;
    if (e == EngineEvent::Error || e == EngineEvent::Damaged) problem = g.engine.TakeError(token);
    if (token && token < g.firstValidToken) return;
    auto it = g.tokens.find(token);
    // A queued track leaves the queue once the engine starts on it (decoding comes before it's
    // heard, and asking what follows it must already see the rest of the queue).
    if ((e == EngineEvent::NeedNext || e == EngineEvent::Error) && it != g.tokens.end() && it->second.queued &&
        !g.queue.empty() && g.queue.front() == it->second.id) {
        g.queue.pop_front();
        g.queuePicks = std::min(g.queuePicks, g.queue.size());
        it->second.queued = false;
        InvalidateRect(g.list, nullptr, FALSE);
    }
    switch (e) {
        case EngineEvent::NeedNext:
            g.decodingToken = token;
            AnswerNext(token);
            break;
        case EngineEvent::Error: {
            std::wstring msg = std::move(problem);
            if (it != g.tokens.end() && it->second.id < g_lib.Count()) g_lib[it->second.id].flags |= Track::kFailed;
            ShowMessage(msg.empty() ? L"Couldn't play the file." : msg);
            // A track adopted for a paused reopen never became audible: it is not playing, so the
            // Continue offer comes back for it instead of a dead pause.
            if (g.playing != kNone && token == g.playingToken && g.engine.Paused()) {
                g.playing = kNone;
                g.playingToken = 0;
                g.playingPl = -1;
                g.resumeTrack = it != g.tokens.end() ? it->second.id : kNone;
                g.resumePl = it != g.tokens.end() ? it->second.pl : -1;
                g.resumePos = 0;  // the file couldn't be opened, so there is no place to continue from
                UpdateNowPlaying();
                UpdateStatus();
            }
            InvalidateRect(g.list, nullptr, FALSE);
            LibViewInvalidate();
            const int total = it != g.tokens.end() && it->second.pl >= 0 && it->second.pl < (int)g.playlists.size()
                                  ? (int)g.playlists[it->second.pl].items.size()
                                  : 1;
            g.decodingToken = token;
            if (++g.consecutiveErrors < std::clamp(total, 1, 50)) AnswerNext(token);
            else g.engine.SetNext(token, nullptr);
            break;
        }
        case EngineEvent::Damaged: {
            if (it == g.tokens.end() || it->second.id >= g_lib.Count()) break;
            Track& t = g_lib[it->second.id];
            t.flags |= Track::kFailed;
            ShowMessage(g_lib.Str(t.title ? t.title : t.file) + L": " +
                        (problem.empty() ? L"Playback failed. The audio is damaged or unreadable." : problem));
            InvalidateRect(g.list, nullptr, FALSE);
            LibViewInvalidate();
            break;
        }
        case EngineEvent::TrackStarted:
            if (it == g.tokens.end()) break;
            if (token == g.playingToken) break;  // a seek/reopened section keeps its listening session
            CancelSeekPreview();  // a previewed seek belongs to the track that is leaving
            if (g.radio && g.playing != kNone && g.statTrack == g.playing &&
                !DiscoverIsPreview(g.playing)) {
                g.history.push_back(g.playing);
                if (g.history.size() > 256) g.history.erase(g.history.begin());
            }
            // A song that gave way without being left on purpose played to its end: its place is done.
            if (g.playing != kNone && g.playing != g.spotLeft) ForgetSpot(g.playing);
            g.spotLeft = kNone;
            FinishListening(false);
            g.consecutiveErrors = 0;
            g.playingToken = token;
            g.playing = it->second.id;
            g.playingPl = it->second.pl;
            EnsureTastePicks(token);  // a track from another playlist brings picks from there
            DiscoverTrackStarted();   // a preview says how to keep it; a local song may start a look
            SpotifyTrackStarted();    // advances background next-track pre-resolve for streaming contexts
            if (token == g.resumeToken) g.engine.Seek(g.resumePos);
            g.resumeToken = 0;
            g.resumeTrack = kNone;
            UpdateNowPlaying();
            UpdateStatus();
            // Once a session: the properties line keeps saying it for each file.
            if (static bool told = false; !told && IgnoresWavPackCorrection(g_lib.Path(g.playing))) {
                told = true;
                ShowMessage(L"Playing the lossy part of a hybrid WavPack file: its .wvc correction file isn't "
                            L"used yet.");
            }
            InvalidateRect(g.list, nullptr, FALSE);
            LibViewInvalidate();
            InvalidateRect(g.tabs, nullptr, FALSE);
            MaybeAutoMeasure(true);  // the next tracks' albums before anything else
            break;
        case EngineEvent::Estimated: {
            // Applied once per token, as a slow glide, and kept until the track ends: the scan's
            // real measurement takes over the next time it plays.
            const double lufs = g.engine.TakeEstimate(token);
            if (it == g.tokens.end() || it->second.estimated || !g.rgOn || !std::isfinite(lufs)) break;
            it->second.estimated = true;
            it->second.estimate = lufs;
            g.engine.SetGain(token, RgGainForEstimate(it->second.id, lufs), true);
            if (token == g.playingToken) UpdateStatus();
            break;
        }
        case EngineEvent::Ended:
            // Ended carries token 0 by protocol; ignore a stale Ended arriving after Stop().
            if (g.playing == kNone && g.decodingToken == 0) break;
            g.resumeTrack = kNone;  // the playlist is over; nothing to continue
            if (g.playing != kNone) ForgetSpot(g.playing);
            CancelSeekPreview();
            FinishListening(false);
            g.playing = kNone;
            g.playingToken = 0;
            g.playingPl = -1;
            g.stopAfterCurrent = false;
            UpdateNowPlaying();
            UpdateStatus();
            InvalidateRect(g.list, nullptr, FALSE);
            LibViewInvalidate();
            break;
    }
}

}  // namespace app
