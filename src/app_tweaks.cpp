// The Tweaks registry (app_tweaks.h) and the Preferences window built from it (File ▸ Preferences,
// Ctrl+,): two native trees, the pages on the left under their group captions with All settings and
// Changed settings, and on the right every setting of the page or group chosen under its page and
// heading, an on/off one as a check box and the rest as "Label : value", with the chosen one's help below.
// One filter searches every page, its settings and its linked windows and actions. A change applies at
// once and goes through the same menu command the setting already has, so the window and the menus can
// never disagree about what a change does; Cancel puts back what the window changed, Apply and OK keep
// it. Pages also list the windows and actions that hold the rest of their area's settings.
#include "app.h"
#include "app_apollo.h"
#include "app_search_online.h"
#include "app_web.h"
#include "app_foobar.h"
#include "app_spotify.h"
#include "app_pong.h"
#include "sort.h"
#include <commdlg.h>

#include "metadata_fetch.h"
#include "peaks.h"
#include "musicbrainz.h"
#include "coverupload.h"
#include "discord.h"
#include "listenbrainz.h"

namespace app {

namespace {

const wchar_t* const kRgModes[] = {L"Album", L"Track", L"By playback order"};
const wchar_t* const kOffOn[] = {L"Off", L"On"};
const wchar_t* const kMenuNames[] = {L"Full", L"Essentials"};  // g.essentialMenus
const wchar_t* const kOutputNames[] = {L"Shared", L"Exclusive", L"ASIO"};  // g.output, an OutputMode
const wchar_t* const kDsdNames[] = {L"Convert to PCM", L"Native (DoP or ASIO)"};
const wchar_t* const kLoopNames[] = {L"Ignore loop points", L"Play the loop once, then fade",
                                     L"Play the loop twice, then fade", L"Play the loop three times, then fade"};
const wchar_t* const kReverbNames[] = {L"Off", L"Room", L"Hall", L"Plate"};
const wchar_t* const kCoverFadeNames[] = {L"Off", L"Black and white JPEG", L"Colour JPEG"};  // coverfade::Style
const wchar_t* const kBitcrushBitNames[] = {L"2 bits", L"3 bits", L"4 bits", L"5 bits", L"6 bits", L"7 bits",
                                            L"8 bits", L"9 bits", L"10 bits", L"11 bits", L"12 bits", L"13 bits",
                                            L"14 bits", L"15 bits", L"16 bits"};
const wchar_t* const kBitcrushRateNames[] = {L"2 kHz", L"4 kHz", L"6 kHz", L"8 kHz", L"11 kHz", L"16 kHz",
                                             L"22 kHz", L"32 kHz", L"48 kHz"};
static_assert(std::size(kBitcrushBitNames) == kBitcrushMaxBits - kBitcrushMinBits + 1 &&
              std::size(kBitcrushRateNames) == std::size(kBitcrushRates));
const wchar_t* const kUndoNames[] = {L"1 day", L"3 days", L"1 week", L"7 weeks"};
const wchar_t* const kSavingNames[] = {L"Ask before saving", L"Save automatically", L"Manual only (don't ask)"};
const wchar_t* const kNewMusicNames[] = {L"Add automatically", L"Review in Inbox"};
const wchar_t* const kAlbumSortNamesW[] = {L"Artist A\x2013Z", L"Album A\x2013Z", L"Year (newest)",
                                           L"Recently added", L"Most played", L"Highest rated", L"Random wall"};
static_assert(std::size(kAlbumSortNamesW) == (size_t)ui::AlbumSort::Count);
const wchar_t* const kCoverSourceNames[] = {L"Deezer", L"iTunes", L"MusicBrainz"};
const wchar_t* const kCoverSaveNames[] = {L"Save as cover.jpg in the album folder", L"Embed in the files' tags",
                                          L"Show in cordinal only"};
const wchar_t* const kSearchSaveNames[] = {L"Preview until saved", L"Play and save automatically"};
const wchar_t* const kBandWaveSizes[] = {L"Use layout size", L"Slim (26 px)", L"Medium (44 px)", L"Tall (72 px)",
                                       L"Extra tall (108 px)", L"Largest (144 px)"};
static_assert(std::size(kBandWaveSizes) == std::size(ui::kBandWaveHeights));
// The seek bar's look: a plain progress bar first, then the SeekStyle values (peaks.h) one up.
const wchar_t* const kSeekBarNames[] = {L"Progress bar", L"Waveform", L"Moodbar", L"Mood waveform"};
// Waveform reflection's shapes. Mirrored is WaveReflection on; with it off, WaveFullHeight (default on)
// picks Full height over Upper half, so a profile from before the choice opens in Full height.
const wchar_t* const kWaveShapeNames[] = {L"Upper half", L"Mirrored", L"Full height"};
const wchar_t* const kSeekShowsNames[] = {L"Whole song", L"Live audio", L"Live audio with progress"};
const wchar_t* const kMoodColorNames[] = {L"Theme", L"Vivid", L"Spectrum", L"Warm", L"Cool",
                                          L"Colour-blind friendly", L"Single colour", L"Black", L"White"};
const wchar_t* const kMoodWaveColorNames[] = {L"Same as moodbar", L"Theme", L"Vivid", L"Spectrum", L"Warm", L"Cool",
                                              L"Colour-blind friendly", L"Single colour", L"Black", L"White"};
const wchar_t* const kWaveColorNames[] = {L"Theme", L"Red", L"Orange", L"Yellow", L"Green", L"Teal",
                                          L"Blue", L"Purple", L"Pink", L"Grey", L"Black", L"White"};
const wchar_t* const kWaveRestNames[] = {L"Theme grey", L"Faded waveform colour"};
const wchar_t* const kAlbumColourNames[] = {L"Off", L"Player background", L"Whole interface"};
const wchar_t* const kAlbumStrengthNames[] = {L"Subtle", L"Normal", L"Strong", L"Bold"};
const wchar_t* const kTrackFeelStrengthNames[] = {L"Subtle", L"Normal", L"Rich"};
static_assert(std::size(kAlbumColourNames) == (size_t)AlbumColours::Interface + 1 &&
              std::size(kAlbumStrengthNames) == kAlbumStrengths &&
              std::size(kTrackFeelStrengthNames) == atmosphere::kStrengthChoices);
static_assert(std::size(kSeekBarNames) == kSeekStyles + 1 && std::size(kMoodColorNames) == kMoodColorSchemes &&
              std::size(kMoodWaveColorNames) == kMoodColorSchemes + 1 &&
              std::size(kWaveColorNames) == kWaveColorChoices && std::size(kWaveRestNames) == kWaveRestChoices);
static_assert(std::size(kLoopNames) == 4 && std::size(kReverbNames) == (size_t)ReverbPreset::Count &&
              std::size(kUndoNames) == std::size(kConvertMemoryDays) &&
              std::size(kSavingNames) == (size_t)PreferenceSaving::Count &&
              std::size(kCoverSourceNames) == online::kCoverSources);

// Choice lists for the non-tweak features below, in the same order the menus offer them.
const wchar_t* const kSpeedNames[] = {L"0.5x", L"0.75x", L"0.9x", L"Normal (1x)", L"1.1x", L"1.25x", L"1.5x", L"2x"};
const wchar_t* const kTempoNames[] = {L"0.75x", L"0.9x", L"Normal (1x)", L"1.1x", L"1.25x", L"1.5x", L"1.75x", L"2x"};
const wchar_t* const kReverbMixNames[] = {L"25%", L"40%", L"55%", L"75%"};
const wchar_t* const kWaveStyleNames[] = {L"Bars", L"Fountain bars", L"Dark Fountain (DELTARUNE)"};
const wchar_t* const kSkinNames[] = {L"Capacala", L"Butterflies", L"Letters", L"Notes", L"None"};
const wchar_t* const kOpacityNames[] = {L"20%", L"40%", L"60%", L"80%", L"100%"};
const wchar_t* const kFoobarViewNames[] = {L"By folder structure", L"By artist/album", L"By album", L"By genre"};
const wchar_t* const kDockNames[] = {L"Top", L"Bottom", L"Left", L"Right"};
const wchar_t* const kWaveSizeNames[] = {L"Slim", L"Medium", L"Tall"};
const wchar_t* const kDiscordNames[] = {L"Off", L"Song", L"Album"};
const wchar_t* const kLightweightShowsNames[] = {L"Nothing (the icon by the clock)", L"Mini player", L"Compact window"};
const wchar_t* const kLightweightNumpadNames[] = {L"Off", L"With Num Lock off", L"Always"};
static_assert(std::size(kLightweightShowsNames) == (size_t)LightweightShows::Compact + 1 &&
              std::size(kLightweightNumpadNames) == (size_t)LightweightNumpad::Always + 1);
static_assert(std::size(kSpeedNames) == std::size(kSpeeds) && std::size(kTempoNames) == std::size(kTempos) &&
              std::size(kReverbMixNames) == std::size(kReverbMixes) && std::size(kWaveStyleNames) == 3 &&
              std::size(kSkinNames) == 5 && std::size(kOpacityNames) == 5 && std::size(kFoobarViewNames) == 4 &&
              std::size(kDockNames) == (size_t)Dock::Count && std::size(kWaveSizeNames) == 3 &&
              std::size(kDiscordNames) == discord::kShowChoices);
template <size_t N>
int IndexOf(const double (&values)[N], double value) {
    for (size_t i = 0; i < N; ++i)
        if (std::fabs(values[i] - value) < 0.001) return (int)i;
    return -1;
}
template <size_t N>
int IndexOf(const float (&values)[N], float value) {
    for (size_t i = 0; i < N; ++i)
        if (std::fabs((double)values[i] - (double)value) < 0.001) return (int)i;
    return -1;
}
template <size_t N>
int IndexOf(const int (&values)[N], int value) {
    for (size_t i = 0; i < N; ++i)
        if (values[i] == value) return (int)i;
    return -1;
}
int OpacityIndex(int opacity) {
    return IndexOf(ApolloOpacityTable, opacity);
}

const wchar_t* const kCrossfadeNames[] = {L"Off", L"1 second", L"2 seconds", L"3 seconds", L"5 seconds", L"8 seconds"};
const wchar_t* const kVolumeCurveNames[] = {L"Natural", L"Linear", L"Cubic", L"Decibels (60 dB range)"};
static_assert(std::size(kCrossfadeNames) == std::size(kCrossfadeSeconds) && std::size(kVolumeCurveNames) == kVolumeCurves);

// The length applies from the next track end; the album choice from the next track chosen, which
// is re-asked now so the track already lined up follows it too.
void ApplyCrossfade() {
    g.engine.SetCrossfade(kCrossfadeSeconds[std::clamp(g.crossfade, 0, (int)std::size(kCrossfadeSeconds) - 1)]);
    RefreshNext();
}

// Grouped as the window shows them. Keys are permanent: renaming one would orphan saved values.
const Tweak kTweaks[] = {
    {"playback.resume", L"Player", L"ResumeOn", L"Resume where you left off",
     L"When cordinal starts, offer to continue the track that was playing when it closed.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.resumeOn; }, [](double v) { g.resumeOn = v != 0; }, IDM_RESUME},
    {"playback.resume_in_song", L"Player", L"ResumeInSong", L"Reopen in the last song",
     L"Cordinal starts with the last track loaded and paused at the point it stopped, instead of waiting for Continue.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.resumeInSong; }, [](double v) { g.resumeInSong = v != 0; }, 0,
     [] { ReopenLastTrack(); }},
    {"playback.resume_play", L"Player", L"ResumePlay", L"Start it playing on open",
     L"The track reopened from the last session starts playing as soon as cordinal opens, instead of waiting paused.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.resumePlay; }, [](double v) { g.resumePlay = v != 0; }, 0,
     [] { ReopenLastTrack(); }},
    {"playback.crossfade", L"Player", L"Crossfade", L"Crossfade between tracks",
     L"When one track runs into the next on its own, the end of the first fades out as the next fades in. "
     L"A track you start yourself, a radio stream and a section loop still change at once.",
     TweakType::Choice, 0, (float)std::size(kCrossfadeNames) - 1, 0, [] { return (double)g.crossfade; },
     [](double v) { g.crossfade = (int)v; }, 0, ApplyCrossfade, kCrossfadeNames},
    {"playback.crossfade_albums", L"Player", L"CrossfadeAlbums", L"Crossfade within an album",
     L"Off keeps the tracks of one album gapless, so live and continuous albums flow as recorded; the crossfade "
     L"then only joins different albums.", TweakType::Bool, 0, 1, 0, [] { return (double)g.crossfadeAlbums; },
     [](double v) { g.crossfadeAlbums = v != 0; }, 0, ApplyCrossfade},
    {"playback.follow_ups", L"Player", L"FollowUps", L"Always play after",
     L"Lets you pair two tracks so one always plays straight after the other, before the queue and Keep playing "
     L"like this. Right-click a track while another plays, or select two, to pair them. Off keeps your pairs but "
     L"ignores them.", TweakType::Bool, 0, 1, 1, [] { return (double)g.followUps; },
     [](double v) { g.followUps = v != 0; }, 0, [] { RefreshNext(); }},
    {"playback.game_loops", L"Player", L"Loops", L"Game music loops",
     L"How often a game soundtrack rip with loop points plays its loop before fading out.", TweakType::Choice, 0, 3, 2,
     [] { return (double)g.loops; }, [](double v) { g.loops = (int)v; }, IDM_LOOPS_BASE, nullptr, kLoopNames,
     nullptr, kTweakRadio},
    {"playback.skip_aware_shuffle", L"Player", L"SkipAwareShuffle", L"Skip-aware shuffle",
     L"Shuffle favors tracks you haven't repeatedly skipped in their first 30 seconds. A skip while flipping through "
     L"songs counts for less, and one just before you stop doesn't count.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.skipAwareShuffle; }, [](double v) { g.skipAwareShuffle = v != 0; }, IDM_SKIP_SHUFFLE},
    {"playback.radio", L"Player", L"Radio", L"Autoplay",
     L"Keeps the queue full using listening history, favorites and songs of similar length.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.radio; }, [](double v) { g.radio = v != 0; }, IDM_RADIO},
    {"playback.taste", L"Player", L"Taste", L"Personalize track shuffle",
     L"Use your listening history when shuffling tracks.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.taste; }, [](double v) { g.taste = v != 0; }, IDM_TASTE},
    // The key and its settings.ini value predate ASIO: 0 and 1 are shared and exclusive as they always were.
    {"output.exclusive", L"Player", L"Exclusive", L"Output",
     L"Shared plays alongside other programs through Windows. Exclusive and ASIO play each track at its own rate, "
     L"bit-perfect at 100% volume: Exclusive takes the Windows device, ASIO plays through an ASIO driver's "
     L"first two outputs (ASIO driver... picks which).",
     TweakType::Choice, 0, 2, 0, [] { return (double)g.output; }, [](double v) { g.output = (uint8_t)std::clamp((int)v, 0, 2); },
     0, [] { SetOutput(g.output); }, kOutputNames},
    {"output.dsd", L"Player", L"NativeDsd", L"Native DSD",
     L"Plays DSF and DSDIFF files as DSD to a DAC that accepts it, over DoP in exclusive mode, or ASIO's own "
     L"DSD mode when the driver has one. Only with Exclusive or ASIO output. Volume (other than mute), EQ, "
     L"effects and ReplayGain don't apply to a DSD stream, and a DAC without DoP support plays noise, so leave it off "
     L"unless the DAC supports DSD.",
     TweakType::Choice, 0, 1, 0, [] { return (double)g.nativeDsd; }, [](double v) { g.nativeDsd = v != 0; }, 0,
     [] { g.engine.SetNativeDsd(g.nativeDsd); }, kDsdNames},
    {"output.upmix", L"Player", L"Upmix", L"Upmix to surround",
     L"On a 5.1 or 7.1 device, stereo also plays from the center, subwoofer and surround speakers; the front pair "
     L"keeps the original left and right. Shared output only.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.upmix; }, [](double v) { g.upmix = v != 0; }, 0,
     [] { g.engine.SetUpmix(g.upmix); }},
    {"output.software_volume", L"Player", L"SoftwareVolume", L"Volume control in cordinal",
     L"Off sends the music at full level and leaves the volume to Windows or your amplifier; cordinal's slider "
     L"rests and only mute still works. With Exclusive or ASIO output, that keeps playback bit-perfect at any level.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.softwareVolume; }, [](double v) { g.softwareVolume = v != 0; },
     0, [] { SetVolumePercent(g.volumePercent); }},
    {"output.volume_curve", L"Player", L"VolumeCurve", L"Volume curve",
     L"How the slider's travel turns into loudness. Natural suits most listening; Linear is the plain level, "
     L"which bunches loudness at the bottom; Cubic gives finer steps when quiet; Decibels spreads 60 dB evenly.",
     TweakType::Choice, 0, kVolumeCurves - 1, 0, [] { return (double)g.volumeCurve; },
     [](double v) { g.volumeCurve = (int)v; }, 0, [] { SetVolumePercent(g.volumePercent); }, kVolumeCurveNames},
    {"replaygain.enabled", L"ReplayGain", L"Enabled", L"ReplayGain",
     L"Plays every track at a similar loudness, using measured or tagged ReplayGain values.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.rgOn; }, [](double v) { g.rgOn = v != 0; }, IDM_RG_ENABLE, nullptr, nullptr, nullptr,
     kTweakLegacyLoad},
    {"replaygain.mode", L"ReplayGain", L"SourceMode", L"Level by",
     L"Album preserves album relationships; track levels songs individually. Playback order uses track for track shuffle.",
     TweakType::Choice, 0, 2, 0, [] { return (double)g.rgMode; },
     [](double v) { g.rgMode = (ReplayGainMode)(int)v; }, 0, [] { RefreshGains(); }, kRgModes},
    {"replaygain.keep_loud", L"ReplayGain", L"KeepLoud", L"Loud songs keep their loudness",
     L"0 evens every track out; higher values turn loud songs down only part of the way.", TweakType::Float, 0, 0.9f,
     0.4f, [] { return (double)g.rgKeep; }, [](double v) { g.rgKeep = (float)v; }, 0, [] { RefreshGains(); }},
    {"replaygain.preamp", L"ReplayGain", L"Preamp", L"Preamp",
     L"Added to every track's ReplayGain.", TweakType::Float, -24, 24, 0, [] { return (double)g.rgPreamp; },
     [](double v) { g.rgPreamp = (float)v; }, 0, [] { RefreshGains(); }, nullptr, L"dB"},
    {"replaygain.preamp_without_info", L"ReplayGain", L"PreampWithoutInfo", L"Gain for unmeasured tracks",
     L"Used for tracks with no ReplayGain yet, limited so their peaks don't clip.", TweakType::Float, -24, 24, 0,
     [] { return (double)g.rgPreampNoInfo; }, [](double v) { g.rgPreampNoInfo = (float)v; }, 0,
     [] { RefreshGains(); }, nullptr, L"dB"},
    {"replaygain.auto_measure", L"ReplayGain", L"AutoMeasure", L"Measure new tracks automatically",
     L"Measures the loudness of new tracks in the background, giving way to playback and to your own scans.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.rgAutoScan; }, [](double v) { g.rgAutoScan = v != 0; },
     IDM_RG_AUTO_SCAN},
    {"replaygain.estimate", L"ReplayGain", L"EstimateUnmeasured", L"Estimate unmeasured tracks as they start",
     L"Guesses the loudness of a track with no ReplayGain from its first moments while it plays.", TweakType::Bool, 0,
     1, 1, [] { return (double)g.rgEstimate; }, [](double v) { g.rgEstimate = v != 0; }, IDM_RG_ESTIMATE},
    {"effects.reverb", L"Effects", L"Reverb", L"Reverb", L"A room around the music.", TweakType::Choice, 0, 3, 0,
     [] { return (double)g.reverb.preset; }, [](double v) { g.reverb.preset = (ReverbPreset)(int)v; },
     IDM_REVERB_BASE, nullptr, kReverbNames, nullptr, kTweakRadio},
    {"effects.reverb_amount", L"Effects", L"ReverbAmount", L"Reverb amount",
     L"How much of the room is mixed in, from 0 (none) to 1 (all of it).", TweakType::Float, 0, 1, 0.4f,
     [] { return (double)g.reverb.mix; }, [](double v) { g.reverb.mix = (float)v; }, 0, ApplyEffects},
    {"effects.loudness_compensation", L"Effects", L"LoudnessCompensation", L"Loudness compensation at low volume",
     L"Adds bass and treble as the volume goes down, so quiet listening doesn't sound thin.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.loudnessComp; }, [](double v) { g.loudnessComp = v != 0; }, IDM_LOUDNESS_COMP},
    {"effects.night_mode", L"Effects", L"NightMode", L"Night mode",
     L"Slowly lifts quiet passages and softens loud ones, for listening at night.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.nightMode; }, [](double v) { g.nightMode = v != 0; }, IDM_NIGHT_MODE},
    {"effects.bitcrush", L"Effects", L"Bitcrush", L"Bitcrush",
     L"Lo-fi crunch: fewer levels and a lower sample rate, like an old sampler or game console.", TweakType::Bool,
     0, 1, 0, [] { return (double)g.bitcrush.enabled; }, [](double v) { g.bitcrush.enabled = v != 0; },
     IDM_BITCRUSH},
    {"effects.bitcrush_bits", L"Effects", L"BitcrushBits", L"Bitcrush depth",
     L"How many bits each sample keeps. Fewer is harsher and buzzier; at 4 or fewer, quiet passages drop out.",
     TweakType::Choice, 0, (float)std::size(kBitcrushBitNames) - 1, 8 - kBitcrushMinBits,
     [] { return (double)(g.bitcrush.bits - kBitcrushMinBits); },
     [](double v) { g.bitcrush.bits = (int)v + kBitcrushMinBits; }, 0, ApplyEffects, kBitcrushBitNames},
    {"effects.bitcrush_rate", L"Effects", L"BitcrushRate", L"Bitcrush sample rate",
     L"The rate the sound is held at. Lower rates lose treble and add metallic aliasing.", TweakType::Choice, 0,
     (float)std::size(kBitcrushRateNames) - 1, kBitcrushDefaultRate,
     [] { return (double)BitcrushRateIndex(g.bitcrush.rate); },
     [](double v) { g.bitcrush.rate = kBitcrushRates[std::clamp((int)v, 0, (int)std::size(kBitcrushRates) - 1)]; }, 0,
     ApplyEffects, kBitcrushRateNames},
    {"effects.bitcrush_mix", L"Effects", L"BitcrushMix", L"Bitcrush mix",
     L"How much of the crushed sound replaces the clean one, from 0 (none) to 1 (all of it).", TweakType::Float, 0,
     1, 1, [] { return (double)g.bitcrush.mix; }, [](double v) { g.bitcrush.mix = (float)v; }, 0, ApplyEffects},
    // Seek bar and Seek bar shows each stand for two of the [Window] keys earlier versions offered as
    // separate switches (Waveform and SeekStyle; LiveWaveform and FullLiveWaveform). Those keys stay
    // as they were, so profiles move between versions unchanged; LoadTweaks and SaveTweaks keep them.
    {"view.seek_bar", L"Window", L"SeekStyle", L"Seek bar",
     L"How the seek bar looks. Moodbar colours each moment by its sound: one way for bass, the other for "
     L"treble, brighter when louder. Mood waveform keeps the waveform's shape in those colours.",
     TweakType::Choice, 0, 3, 1, [] { return g.waveform ? (double)g.seekStyle + 1 : 0.0; },
     [](double v) { g.waveform = v != 0; if (v != 0) g.seekStyle = (int)v - 1; }, 0,
     [] { WaveformTrackChanged(true); WaveformTick(); if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); },
     kSeekBarNames},
    {"view.seek_shows", L"Window", L"LiveWaveform", L"Seek bar shows",
     L"The whole song, or a moving picture of the audio being heard; seeking still works either way, and Radio "
     L"always shows live audio. With progress, what has played is lit and the rest dimmed.",
     TweakType::Choice, 0, 2, 0, [] { return !g.liveWaveform ? 0.0 : g.fullLiveWaveform ? 1.0 : 2.0; },
     [](double v) { g.liveWaveform = v != 0; if (v != 0) g.fullLiveWaveform = v == 1; }, 0,
     [] { WaveformTrackChanged(true); WaveformTick(); if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); },
     kSeekShowsNames},
    {"view.wave_60fps", L"Window", L"Wave60Fps", L"60 frames a second",
     L"Draws the live waveform and the seek bar's glow 60 times a second instead of the default 30, for "
     L"smoother motion. Uses a little more CPU.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.wave60Fps; }, [](double v) { g.wave60Fps = v != 0; }, 0,
     [] { WaveformTick(); }},
    {"view.seek_glow", L"Window", L"SeekGlow", L"Seek bar glow",
     L"A soft halo of the seek bar's colours around it that pulses with the beat, brighter where the song is loud. "
     L"Every look, whole song or live.", TweakType::Bool, 0, 1, 1, [] { return (double)g.seekGlow; }, [](double v) { g.seekGlow = v != 0; },
     0, [] { if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }},
    {"view.pause_fade", L"Window", L"PauseFade", L"Fade the waveform when pausing",
     L"The waveform's colour fades smoothly between playing and paused, instead of switching at once. Paused "
     L"turns amber, or the text colour when your waveform colour is itself amber or yellow.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.pauseFade; }, [](double v) { g.pauseFade = v != 0; },
     0, [] { WaveformTick(); if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }},
#ifndef CORDINAL_LITE
    {"view.live_fountain", L"Window", L"LiveFountain", L"Live audio for Dark Fountain",
     L"In the DELTARUNE theme, the selected fountain style follows the audio being heard, including Radio. "
     L"Song seeking still works.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.liveFountain; }, [](double v) { g.liveFountain = v != 0; }, 0,
     [] { WaveformTrackChanged(true); WaveformTick(); }},
    {"view.cover_fade", L"Window", L"CoverFade", L"Cover change",
     L"When the next song has a different cover, the cover crunches into a badly saved JPEG, all blocks and banding, and fades to an old black-and-white photograph (or a colour one), then the new cover opens out of the middle block by block. Songs from the same album keep their cover. Off while Windows animations are turned off.",
     TweakType::Choice, 0, 2, 0, [] { return (double)g.coverFade; },
     [](double v) { g.coverFade = std::clamp((int)v, 0, 2); }, 0,
     [] { if (g.hwnd) InvalidateRect(g.hwnd, &g.artRect, FALSE); }, kCoverFadeNames},
    {"view.cover_disc", L"Window", L"CoverDisc", L"Spinning cover disc",
     L"Shows the playing track's artwork printed onto a spinning optical disc in the player instead of a square cover. "
     L"Left-click and rotate the disc to scrub forward or in reverse like a DJ; turn off to go back to standard album cover art.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.coverDisc; },
     [](double v) { g.coverDisc = v != 0; }, 0,
     [] { SyncCoverDiscTimer(); if (g.hwnd) InvalidateRect(g.hwnd, &g.artRect, FALSE); }},
#endif
    {"view.band_wave_size", L"Window", L"BandWaveSize", L"Waveform height in the top or bottom bar",
     L"Sets the waveform's height only in the normal top or bottom player bar. "
     L"Big, compact and side players keep their own sizes.", TweakType::Choice, 0, 5, 0,
     [] { return (double)g.bandWaveSize; }, [](double v) { g.bandWaveSize = (int)v; }, 0,
     [] { Layout(); WaveformTrackChanged(true); WaveformTick(); }, kBandWaveSizes},
    {"view.side_vertical_wave", L"Window", L"SideVerticalWave", L"Vertical waveform in side column",
     L"When the player is docked on the left or right, runs the waveform full height down the column instead of "
     L"a horizontal bar with details below it.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.sideVerticalWave; }, [](double v) { g.sideVerticalWave = v != 0; }, IDM_LAYOUT_SIDE_VERTICAL,
     [] { Layout(); WaveformTrackChanged(true); WaveformTick(); if (g.hwnd) InvalidateRect(g.hwnd, nullptr, TRUE); }},
    {"view.side_details", L"Window", L"SideDetails", L"Side column details",
     L"Under a horizontal side-docked player, shows the audio format, mix info, chapters, or upcoming tracks "
     L"(hidden when the Up next panel is already open).", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.sideDetails; }, [](double v) { g.sideDetails = v != 0; }, 0,
     [] { Layout(); if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE); }},
    {"view.album_colors", L"Window", L"AlbumColors", L"Album colours",
     L"How much of the window takes the playing album's colour: none, the player's background and an open "
     L"album's panel, or the whole interface, its accent and selection too. Light and Dark only; text stays readable.",
     TweakType::Choice, 0, (float)AlbumColours::Interface, (float)AlbumColours::Player,
     [] { return (double)AlbumColourConfig().mode; },
     [](double v) { AlbumColourConfig().mode = (AlbumColours)std::clamp((int)v, 0, (int)AlbumColours::Interface); }, 0,
     ApplyTheme, kAlbumColourNames},
    {"view.album_color_strength", L"Window", L"AlbumColorStrength", L"Album colour strength",
     L"How strongly the album's colour shows, from Subtle to Bold. A colour that would make text hard to read "
     L"is held back.", TweakType::Choice, 0, kAlbumStrengths - 1, 1, [] { return (double)AlbumColourConfig().strength; },
     [](double v) { AlbumColourConfig().strength = std::clamp((int)v, 0, kAlbumStrengths - 1); }, 0, ApplyTheme,
     kAlbumStrengthNames},
    {"view.track_feel", L"Window", L"TrackFeel", L"Track feel",
     L"Senses whether the playing track feels warm, cool, dark, bright, dreamy or electric from its sound and "
     L"cover — shaping palette warmth, waveform glow, and depth-layered 2.5D circles pulsing with the beat "
     L"behind the track list. Text stays readable; motion stops while Windows animations are off.",
     TweakType::Bool, 0, 1, 0, [] { return (double)atmosphere::TrackFeelConfig().enabled; },
     [](double v) { atmosphere::TrackFeelConfig().enabled = v != 0; }, 0, FeelPreferenceChanged},
    {"view.track_feel_strength", L"Window", L"TrackFeelStrength", L"Track feel strength",
     L"How strongly Track feel shows across the palette, waveform glow and 2.5D beat-pulsing circles.",
     TweakType::Choice, 0, atmosphere::kStrengthChoices - 1, 1,
     [] { return (double)atmosphere::TrackFeelConfig().strength; },
     [](double v) { atmosphere::TrackFeelConfig().strength = std::clamp((int)v, 0, atmosphere::kStrengthChoices - 1); },
     0, FeelPreferenceChanged, kTrackFeelStrengthNames},
    {"view.wave_color", L"Window", L"WaveColor", L"Waveform colour",
     L"The waveform's played colour, kept bright enough to read on the player. The moodbar's Theme, Vivid and "
     L"Single colour schemes turn from it too. Paused and warnings keep their own colours.",
     TweakType::Choice, 0, kWaveColorChoices - 1, 0, [] { return (double)g.waveColor; },
     [](double v) { g.waveColor = (int)v; }, 0,
     [] { WaveformTick(); if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); if (g.list) InvalidateRect(g.list, nullptr, FALSE); },
     kWaveColorNames},
    {"view.wave_rest_color", L"Window", L"WaveRestColor", L"Waveform unplayed part",
     L"What is still to play: the theme's grey, or the waveform's own colour faded toward the background.",
     TweakType::Choice, 0, kWaveRestChoices - 1, 0, [] { return (double)g.waveRestColor; },
     [](double v) { g.waveRestColor = (int)v; }, 0,
     [] { WaveformTick(); if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }, kWaveRestNames},
    {"view.mood_colors", L"Window", L"MoodColors", L"Moodbar colours",
     L"The moodbar's colours: turned from the waveform colour, the whole colour wheel, red for bass, green "
     L"for mids and blue for treble, warm or cool shades, blue to orange (easy to tell apart with colour "
     L"blindness), one colour that stands out more for treble, or monochrome black or white.",
     TweakType::Choice, 0, kMoodColorSchemes - 1, 0, [] { return (double)g.moodColors; },
     [](double v) { g.moodColors = (int)v; }, 0,
     [] { if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); if (g.list) InvalidateRect(g.list, nullptr, FALSE); },
     kMoodColorNames},
    {"view.mood_wave_colors", L"Window", L"MoodWaveColors", L"Mood waveform colours",
     L"The Mood waveform's colours: the moodbar's, or a scheme of its own.", TweakType::Choice, 0,
     kMoodColorSchemes, 0, [] { return (double)g.moodWaveColors; }, [](double v) { g.moodWaveColors = (int)v; }, 0,
     [] { if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }, kMoodWaveColorNames},
    {"view.smooth_seek", L"Window", L"SmoothSeek", L"Smooth seek bar",
     L"Rounds off the whole song's outline and blends its moodbar colours into each other. "
     L"The live waveform keeps its detail.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.smoothSeek; }, [](double v) { g.smoothSeek = v != 0; }, 0,
     [] { if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }},
    {"view.wave_reflection", L"Window", L"WaveReflection", L"Waveform reflection",
     L"Mirrored reflects the seek bar below its center line, dimmer. Upper half stops at the center line; "
     L"Full height mirrors the waveforms as bright below as above (the Moodbar stripe keeps the upper "
     L"half).", TweakType::Choice, 0, 2, 1,
     [] { return g.waveReflection ? 1.0 : g.waveFullHeight ? 2.0 : 0.0; },
     [](double v) { g.waveReflection = v == 1; if (v != 1) g.waveFullHeight = v == 2; }, 0,
     [] { if (g.seek) InvalidateRect(g.seek, nullptr, FALSE); }, kWaveShapeNames},
    {"view.volume_wedge", L"Window", L"VolumeWedge", L"Wedge volume slider",
     L"Draws the volume control as a classic rising wedge with a block handle instead of a flat bar.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.volumeWedge; }, [](double v) { g.volumeWedge = v != 0; }, 0,
     [] { if (g.volume) InvalidateRect(g.volume, nullptr, FALSE); }},
    {"view.primary_play", L"Window", L"PrimaryPlay", L"Accent play button",
     L"Highlights Play/Pause as a filled accent circle in the side column, compact, spotlight, and big views. "
     L"Off keeps a flat button.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.primaryPlay; }, [](double v) { g.primaryPlay = v != 0; }, 0,
     [] { if (g.buttons[1]) InvalidateRect(g.buttons[1], nullptr, FALSE); }},
    {"view.calm_mood", L"Window", L"CalmMood", L"Calm moodbar column",
     L"Draws the Mood column as a slimmer softened ribbon that brightens on hover, selection, or playback. "
     L"Off draws the classic full-height vivid stripe.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.calmMood; }, [](double v) { g.calmMood = v != 0; }, 0,
     [] { if (g.list) InvalidateRect(g.list, nullptr, FALSE); }},
#ifndef CORDINAL_LITE
    {"view.battery_status", L"Window", L"BatteryStatus", L"Battery levels in the status bar",
     L"Shows how much charge connected Bluetooth headphones and speakers have left, next to what's playing.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.batteryStatus; }, [](double v) { g.batteryStatus = v != 0; }, 0,
     [] { UpdateStatus(); }},
    {"view.group_albums", L"Window", L"GroupAlbums", L"Group tracks by album",
     L"The track list shows a header with the cover above each album's tracks.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.groupAlbums; }, [](double v) { g.groupAlbums = v != 0; }, IDM_GROUP_ALBUMS},
#endif
    {"view.title_spill", L"Window", L"TitleSpill", L"Spill long titles over empty columns",
     L"Lets long titles run across blank adjacent text columns instead of clipping early.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.titleSpill; }, [](double v) { g.titleSpill = v != 0; }, 0,
     [] { if (g.list) InvalidateRect(g.list, nullptr, FALSE); }},
    {"view.fav_gutter", L"Window", L"FavGutter", L"Favorite heart in row gutter",
     L"Draws favorite hearts in column 0's indicator gutter so every title keeps a straight left edge. "
     L"Off puts the heart inline before the title.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.favGutter; }, [](double v) { g.favGutter = v != 0; }, 0,
     [] { if (g.list) InvalidateRect(g.list, nullptr, FALSE); }},
    {"view.mix_info", L"Window", L"MixInfo", L"Show MIX info for long tracks",
     L"Marks tracks an hour or longer with a MIX badge in the track list, the side column details, and the status bar.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.mixInfo; }, [](double v) { g.mixInfo = v != 0; }, 0,
     [] {
         UpdateStatus();
         if (g.list) InvalidateRect(g.list, nullptr, FALSE);
         if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE);
     }},
    {"view.menus", L"Window", L"EssentialMenus", L"Menus",
     L"Essentials keeps the everyday commands in the menu bar. The rest stay in the command palette "
     L"(Ctrl+Shift+P) and keep their shortcuts.", TweakType::Choice, 0, 1, 0,
     [] { return (double)g.essentialMenus; }, [](double v) { g.essentialMenus = v != 0; }, 0,
     RebuildMenuBar, kMenuNames},
    {"view.now_playing_album", L"Window", L"NowPlayingAlbumOnly", L"Now Playing shows the playing album",
     L"While a song with an album plays, the Now Playing tab lists the whole of that album, adding any of its "
     L"tracks the list lacks behind the playing song. Typing a search looks through the whole list again; "
     L"songs without an album always show the whole list.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.npAlbumOnly; }, [](double v) { g.npAlbumOnly = v != 0; }, 0,
     [] { if (g.hwnd && !g.playlists.empty()) RebuildView(true); }},
    {"view.group_auto_tabs", L"Window", L"GroupAutoTabs", L"One tab for auto-playlists",
     L"Auto-playlists such as Recently added and Top rated share one tab; click it again to choose "
     L"another. Off gives each its own tab.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.groupAutoTabs; }, [](double v) { g.groupAutoTabs = v != 0; }, 0, [] { RefreshTabs(); }},
    {"view.taskbar_progress", L"Window", L"TaskbarProgress", L"Show progress on the taskbar",
     L"The taskbar button fills as the track plays.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.taskbarProgress; }, [](double v) { g.taskbarProgress = v != 0; }, IDM_TASKBAR_PROGRESS},
    {"view.focus_boxes", L"Window", L"ShowFocusBoxes", L"Show focus boxes",
     L"Show outlines around the focused control for keyboard navigation.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.showFocusBoxes; }, [](double v) { g.showFocusBoxes = v != 0; }, 0, [] {
         if (g.hwnd) {
             SendMessageW(g.hwnd, WM_CHANGEUISTATE,
                          MAKEWPARAM(g.showFocusBoxes ? UIS_CLEAR : UIS_SET, UISF_HIDEFOCUS), 0);
             RedrawWindow(g.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
         }
         if (g.eqWnd) RedrawWindow(g.eqWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
     }},
    {"view.smooth_scroll", L"Window", L"SmoothScroll", L"Smooth scrolling",
     L"The library eases toward where the mouse wheel or Page Up and Page Down take it, instead of "
     L"jumping. Scrollbar drags and keyboard focus still move at once.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.smoothScroll; }, [](double v) { g.smoothScroll = v != 0; }, 0,
     [] { LibViewSmoothScrollChanged(); }},
    {"view.gpu_drawing", L"Window", L"GpuDrawing", L"Draw with the graphics card",
     L"Draws the library with the graphics card instead of the processor. Off uses less memory; turn it on "
     L"if scrolling is slow on a large, high-resolution screen.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.gpuDrawing; }, [](double v) { g.gpuDrawing = v != 0; }, 0,
     [] {
         UpdateViewMemory();  // the next paint creates the other kind of target
         if (g.hwnd) RedrawWindow(g.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
     }},
    {"view.always_on_top", L"Window", L"AlwaysOnTop", L"Always on top",
     L"Keeps cordinal's window above other windows.", TweakType::Bool, 0, 1, 0, [] { return (double)g.alwaysOnTop; },
     [](double v) { g.alwaysOnTop = v != 0; }, IDM_ALWAYS_ON_TOP},
    {"view.sound_effects", L"Player", L"SoundEffects", L"Sound effects",
     L"Small, quiet sounds for things that otherwise happen silently, such as saving tags or dropping files.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.soundEffects; }, [](double v) { g.soundEffects = v != 0; },
     IDM_SOUND_EFFECTS},
#ifndef CORDINAL_LITE
    {"view.robotic_sounds", L"Window", L"RoboticSounds", L"Robotic sounds in the DELTARUNE theme",
     L"The theme's sounds come bitcrushed, in Chapter 2's Cyber World voice, and messages are spoken in Queen's blip.",
     TweakType::Bool, 0, 1, 1, [] { return (double)RoboticSounds(); }, [](double v) { SetRoboticSounds(v != 0); },
     IDM_THEME_ROBOTIC},
#endif
    {"startup.with_windows", nullptr, nullptr, L"Start with Windows", L"Opens cordinal when you sign in to Windows.",
     TweakType::Bool, 0, 1, 0, [] { return (double)StartWithWindows(); }, [](double) {}, IDM_START_WITH_WINDOWS,
     nullptr, nullptr, nullptr, kTweakOutside},
    {"startup.saving", L"Suggestions", L"SavingMode", L"Preference saving",
     L"Whether a new window size, theme, library view, browser or layout becomes how cordinal opens: asked about once "
     L"it settles, saved as you go, or only through Startup defaults.", TweakType::Choice, 0, 2, 0,
     [] { return (double)g.preferenceSaving; }, [](double v) { g.preferenceSaving = (PreferenceSaving)(int)v; },
     IDM_PREFERENCE_ASK, nullptr, kSavingNames, nullptr, kTweakRadio | kTweakLegacyLoad},
    {"lightweight.shows", L"Lightweight", L"Shows", L"What stays on screen",
     L"In Lightweight mode: nothing but the icon by the clock (left-click it to pick a song), the round mini player, "
     L"or the compact window. Music and effects play on whichever it is.", TweakType::Choice, 0, 2, 0,
     [] { return (double)g.lightweightShows; }, [](double v) { g.lightweightShows = std::clamp((int)v, 0, 2); }, 0,
     LightweightPreferencesChanged, kLightweightShowsNames},
    {"lightweight.numpad", L"Lightweight", L"Numpad", L"Numpad remote",
     L"In Lightweight mode the numpad controls cordinal from any program: 5 pauses, 4 and 6 skip, 8 and 2 set the "
     L"volume, 7 and 9 seek, 1 mutes, 3 shuffles, 0 picks a song and . brings the window back. With Num Lock "
     L"off, turning Num Lock on gives the numpad back for typing numbers.", TweakType::Choice, 0, 2, 1,
     [] { return (double)g.lightweightNumpad; }, [](double v) { g.lightweightNumpad = std::clamp((int)v, 0, 2); }, 0,
     LightweightPreferencesChanged, kLightweightNumpadNames},
    {"lightweight.pause_work", L"Lightweight", L"PauseWork", L"Pause background library work",
     L"In Lightweight mode, ReplayGain measures only the songs about to play, not the rest of the library, and "
     L"waveforms wait until a window shows them.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.lightweightPause; }, [](double v) { g.lightweightPause = v != 0; }, 0,
     LightweightPreferencesChanged},
    // Covers every mode since November 23, 2026 (app_memory.cpp); the key and page are from when only
    // Lightweight mode trimmed, and keys are never renamed.
    {"lightweight.trim", L"Lightweight", L"TrimMemory", L"Give memory back to Windows",
     L"Memory cordinal no longer uses goes back to Windows: once it has started, when it's minimized or in "
     L"Lightweight mode, and whenever more builds up while you aren't using it, in any mode. Task Manager then "
     L"shows what cordinal is actually using.", TweakType::Bool, 0, 1, 1,
     [] { return (double)g.lightweightTrim; }, [](double v) { g.lightweightTrim = v != 0; }, 0,
     GiveMemoryBackSoon},  // turned on: what has built up goes now
#ifndef CORDINAL_LITE
    {"games.pong_collision", L"Games", L"PongCollision", L"Circle Pong paddle collision",
     L"When on, your paddle and the AI paddle collide along the circle so you can push your opponent. When off, "
     L"paddles pass through each other freely.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.pongCollision; }, [](double v) { g.pongCollision = v != 0; }, 0,
     CirclePongSyncSettings},
    {"convert.recycle", L"Convert", L"Recycle", L"Send converted originals to the Recycle Bin",
     L"When Convert replaces songs, their original files go to the Recycle Bin instead of staying where they are.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.convertRecycle; }, [](double v) { g.convertRecycle = v != 0; },
     IDM_CONVERT_RECYCLE},
    {"convert.show_originals", L"Convert", L"ShowOriginals", L"Show kept originals in the library",
     L"Originals kept after Convert replaced them appear in the library beside the new files.", TweakType::Bool, 0, 1, 0,
     [] { return (double)g.convertShowOriginals; }, [](double v) { g.convertShowOriginals = v != 0; },
     IDM_CONVERT_SHOW_ORIGINALS},
    {"convert.undo_days", L"Convert", L"Memory", L"Conversions can be undone for",
     L"How long cordinal remembers a conversion so it can put the originals back.", TweakType::Choice, 0, 3, 3,
     [] { return (double)g.convertMemory; }, [](double v) { g.convertMemory = (uint8_t)v; }, IDM_CONVERT_MEMORY_BASE,
     nullptr, kUndoNames, nullptr, kTweakRadio},
    {"convert.cd_offset", L"Rip", L"Offset", L"CD drive read offset",
     L"Your CD drive's read offset correction, as AccurateRip's list of drives gives it; Rip CD shifts the audio by that many "
     L"samples so rips match other drives'.", TweakType::Float, -3000, 3000, 0, [] { return (double)g.ripOffset; },
     [](double v) { g.ripOffset = (float)std::round(v); }, 0, nullptr, nullptr, L" samples"},
    {"scrobbling.paused", L"Scrobbling", L"Paused", L"Pause scrobbling",
     L"Stops collecting and sending listens to Last.fm, ListenBrainz and Libre.fm, keeping connections and queued listens.",
     TweakType::Bool, 0, 1, 0, [] { return (double)listenbrainz::Paused(); },
     [](double v) { listenbrainz::SetPaused(v != 0); }, 0,
     [] { ShowMessage(listenbrainz::Paused() ? L"Scrobbling is paused." : L"Scrobbling can send to connected services."); }},
    {"scrobbling.now_playing", L"Scrobbling", L"NowPlaying", L"Send now-playing updates",
     L"Shows the current song on connected services. Turning this off still submits completed listens.",
     TweakType::Bool, 0, 1, 1, [] { return (double)listenbrainz::SendNowPlaying(); },
     [](double v) { listenbrainz::SetSendNowPlaying(v != 0); }, 0,
     [] { ShowMessage(listenbrainz::SendNowPlaying() ? L"Now-playing updates are on." : L"Now-playing updates are off."); }},
    {"scrobbling.discord", L"Scrobbling", L"Discord", L"Discord status",
     L"While the Discord app runs on this computer, your status shows the song playing or the album, with how far "
     L"along it is. Nothing is shown while paused. Discord shows it only while its own Activity Privacy setting "
     L"shares your activity. Discord can only show a cover that is on the web: a cover chosen from the online "
     L"results keeps the address it came from, Upload covers for Discord sends the others, and otherwise the "
     L"album's cover from the sources under Online stands in.",
     TweakType::Choice, 0, discord::kShowChoices - 1, 0, [] { return (double)discord::Mode(); },
     [](double v) { discord::SetMode((discord::Show)v); }, 0,
     [] {
         static const wchar_t* const said[] = {L"Discord status is off.", L"Discord shows the song playing.",
                                               L"Discord shows the album playing."};
         ShowMessage(said[(int)discord::Mode()]);
     },
     kDiscordNames},
    {"scrobbling.discord_upload", L"Scrobbling", L"DiscordCoverHost", L"Upload covers for Discord",
     L"Sends the cover cordinal shows for the playing track to litterbox.catbox.moe (or catbox.moe if litterbox is "
     L"unavailable), so your Discord status shows it: embedded covers, cover files, and covers chosen or made in "
     L"cordinal. Anyone with the address can see the image. Each cover is sent once and reused while it lasts.",
     TweakType::Bool, 0, 1, 0, [] { return (double)coverupload::HostEnabled(); },
     [](double v) { coverupload::SetHostEnabled(v != 0); }, 0,
     [] {
         ShowMessage(coverupload::HostEnabled() ? L"Covers will be uploaded for your Discord status."
                                                : L"Covers won't be uploaded for your Discord status.");
     }},
#endif
    {"library.new_music", L"Library", L"Inbox", L"New music from library folders",
     L"Add music automatically or send it to the Inbox; existing Inbox tracks stay.",
     TweakType::Choice, 0, 1, 0, [] { return (double)g.inboxEnabled; }, [](double v) { g.inboxEnabled = v != 0; },
     0, [] { ShowMessage(g.inboxEnabled ? L"New music will wait in the Inbox." : L"New music will be added to the library."); },
     kNewMusicNames},
#ifndef CORDINAL_LITE
    {"library.musicbrainz", L"Library", L"MusicBrainz", L"Look up missing album editions online",
     L"Asks MusicBrainz for a release-group id when two local albums share an artist and base title and their tags "
     L"carry none. Results are cached; browsing and playback never wait for or require the network.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.musicBrainzLookup; },
     [](double v) { g.musicBrainzLookup = v != 0; musicbrainz::SetEnabled(g.musicBrainzLookup); }, 0,
     [] { musicbrainz::SetEnabled(g.musicBrainzLookup); }},
    {"library.steam_sound_effects", L"Library", L"SteamSoundEffects", L"Include game sound effects",
     L"Library \x25B8 Add Steam soundtracks also adds folders where games keep their sound effects, such as sfx or "
     L"sound. Off, it adds only music. Folders already in the library stay until you remove them in Library folders.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.steamSoundEffects; },
     [](double v) { g.steamSoundEffects = v != 0; }, 0, [] {
         ShowMessage(g.steamSoundEffects ? L"Add Steam soundtracks will include game sound effects."
                                         : L"Add Steam soundtracks will add only music.");
     }},
    {"library.ask_uninstalled_games", L"Library", L"AskRemoveUninstalledGames", L"Ask to remove uninstalled Steam games",
     L"When a Steam game in the library is uninstalled, asks whether to take its folder out of the library. Off, the "
     L"status bar still says so, and the folder stays until you remove it in Library folders.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.askRemoveUninstalledGames; },
     [](double v) { g.askRemoveUninstalledGames = v != 0; }, 0, [] {
         ShowMessage(g.askRemoveUninstalledGames ? L"cordinal will ask before removing an uninstalled Steam game."
                                                 : L"An uninstalled Steam game will only be noted in the status bar.");
     }},
    // Online sources: each says exactly what it sends, and all are off until chosen.
    {"online.covers_deezer", L"Online", L"CoversDeezer", L"Covers from Deezer",
     L"Sends the album's artist and title to api.deezer.com "
     L"when you look for a cover, or for an album cover in the Discord status.", TweakType::Bool, 0, 1, 0,
     [] { return (double)online::Config().covers[0]; }, [](double v) { online::Config().covers[0] = v != 0; }, 0,
     OnlineSettingsChanged},
    {"online.covers_itunes", L"Online", L"CoversITunes", L"Covers from iTunes",
     L"Sends the album's artist and title to itunes.apple.com "
     L"when you look for a cover, or for an album cover in the Discord status.", TweakType::Bool, 0, 1, 0,
     [] { return (double)online::Config().covers[1]; }, [](double v) { online::Config().covers[1] = v != 0; }, 0,
     OnlineSettingsChanged},
    {"online.covers_musicbrainz", L"Online", L"CoversMusicBrainz", L"Covers from MusicBrainz",
     L"Sends the album's artist and title to musicbrainz.org, then the release it finds to coverartarchive.org, "
     L"when you look for a cover or for one in the Discord status.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().covers[2]; },
     [](double v) { online::Config().covers[2] = v != 0; }, 0, OnlineSettingsChanged},
    {"online.cover_first", L"Online", L"CoverFirst", L"Preferred cover source",
     L"Its covers are listed first, and it wins when two covers are about as good.", TweakType::Choice, 0, 2, 0,
     [] { return (double)online::Config().coverFirst; }, [](double v) { online::Config().coverFirst = (int)v; }, 0,
     OnlineSettingsChanged, kCoverSourceNames},
    {"online.cover_save", L"Online", L"CoverSave", L"Save chosen covers",
     L"Shown in cordinal only, or as a folder file, no audio file changes. Embedding rewrites each track's tags; Undo last tag edit takes it back.",
     TweakType::Choice, 0, 2, 2, [] { return (double)online::Config().coverSave; },
     [](double v) { online::Config().coverSave = (int)v; }, 0, OnlineSettingsChanged, kCoverSaveNames},
    {"online.cover_overwrite", L"Online", L"CoverOverwrite", L"Replace an existing cover file",
     L"When off, an album folder that already has cover.jpg, folder.jpg or front.jpg keeps it.", TweakType::Bool, 0, 1,
     0, [] { return (double)online::Config().coverOverwrite; },
     [](double v) { online::Config().coverOverwrite = v != 0; }, 0, OnlineSettingsChanged},
    {"online.auto_covers", L"Online", L"AutoCovers", L"Search for missing album covers automatically",
     L"When a track plays without a cover, asks the enabled cover sources for its album's cover and saves it "
     L"(or shows it in cordinal only when Save chosen covers is set to Embed). Albums with no cover found aren't "
     L"searched again unless you add a cover.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().autoCovers; },
     [](double v) { online::Config().autoCovers = v != 0; }, 0, [] { AutoCoverMaybe(); }},
    {"online.lyrics_lrclib", L"Online", L"LyricsLrcLib", L"Lyrics from LrcLib",
     L"Sends the song's artist, title, album and length to lrclib.net when it has no lyrics of its own.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().lyrics[0]; },
     [](double v) { online::Config().lyrics[0] = v != 0; }, 0, LyricsSourcesChanged},
    {"online.lyrics_ovh", L"Online", L"LyricsOvh", L"Lyrics from lyrics.ovh",
     L"Sends the song's artist and title to api.lyrics.ovh when it has no lyrics of its own and LrcLib had none.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().lyrics[1]; },
     [](double v) { online::Config().lyrics[1] = v != 0; }, 0, LyricsSourcesChanged},
    {"online.artist_info", L"Online", L"ArtistInfo", L"Artist info from MusicBrainz and Wikipedia",
     L"Sends the artist's name to musicbrainz.org, which also lists their albums, then asks wikidata.org and "
     L"en.wikipedia.org for the article it names.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().artistInfo; },
     [](double v) { online::Config().artistInfo = v != 0; }, 0, OnlineSettingsChanged},
    {"online.album_tags", L"Online", L"AlbumTags", L"Album tags from MusicBrainz",
     L"Sends the album's title and artist to musicbrainz.org when you choose Tag album from MusicBrainz, then the ids of the few releases that match, to read their tracks.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().albumTags; },
     [](double v) { online::Config().albumTags = v != 0; }, 0, OnlineSettingsChanged},
    {"online.chapters", L"Online", L"ChaptersYouTube", L"Chapters from YouTube",
     L"For a track 20 minutes or longer with no chapters of its own, sends the video id in its file name, or "
     L"else its title, to youtube.com and reads the chapters from the video's description. They're kept in "
     L"cordinal like pasted chapters; the file isn't changed.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().chapters; },
     [](double v) { online::Config().chapters = v != 0; }, 0, [] { OnlineChaptersMaybe(); }},
    {"online.accurate_rip", L"Online", L"AccurateRip", L"Verify CD rips with AccurateRip",
     L"Sends a disc's AccurateRip ids and track count to accuraterip.com during CD ripping and offset calibration to verify ripped tracks against other pressings.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().accurateRip; },
     [](double v) { online::Config().accurateRip = v != 0; }, 0, OnlineSettingsChanged},
    {"online.save_music", L"Online", L"SaveMusic", L"Save music from the web",
     L"Downloads a link you paste from soundcloud.com, youtube.com or open.spotify.com: the audio, its cover and its details, saved as your own file in the library. A Spotify link's audio is the same recording matched on YouTube.",
     TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().saveMusic; },
     // Nothing to refresh when this changes: the window reads the switch when a save is
     // asked for, so the apply callback is an honest no-op.
     [](double v) { online::Config().saveMusic = v != 0; }, 0, [] {}},
     {"online.release_radar", L"Online", L"ReleaseRadar", L"New releases by your favorite artists",
      L"Asks musicbrainz.org about the artists you play and heart most for their albums from the last six months, when you open Library > New releases. Saving one downloads its tracks from YouTube, the same recording matched there.",
      TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().releaseRadar; },
      [](double v) { online::Config().releaseRadar = v != 0; }, 0, [] {}},
      {"online.discover_radio", L"Online", L"DiscoverRadio", L"Discover songs outside your library",
       L"While Autoplay is on, every few songs plays one you don't own yet, from an artist related to the one playing. MusicBrainz chooses it and the audio is matched on YouTube; it is not added to your library until Ctrl+Alt+K keeps it.",
       TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().discoverRadio; },
       [](double v) { online::Config().discoverRadio = v != 0; }, 0, [] {}},
      {"online.search_music", L"Online", L"SearchMusic", L"Search online for songs not in your library",
       L"Sends what you type in Search to api.deezer.com (and itunes.apple.com or youtube.com if needed) to show songs you don't own yet under your local results. Playing one matches it on YouTube.",
       TweakType::Bool, 0, 1, 0, [] { return (double)online::Config().searchMusic; },
       [](double v) { online::Config().searchMusic = v != 0; }, 0, OnlineSearchSettingChanged},
      {"online.search_save", L"Online", L"SearchSave", L"Save played search results automatically",
       L"Whether playing a song from online search keeps it as a temporary preview until you save it, or saves it straight into your library folder.",
       TweakType::Choice, 0, 1, 0, [] { return (double)online::Config().searchSave; },
       [](double v) { online::Config().searchSave = std::clamp((int)v, 0, 1); }, 0, [] {}, kSearchSaveNames},
#endif
    {"library.explorer_menu", L"Explorer", L"FolderMenu", L"Play folders from Explorer",
     L"Right-clicking a folder offers Play with cordinal and Add to cordinal; a folder plays its tracks like a "
     L"command line does.", TweakType::Bool, 0, 1, 1, [] { return (double)g.explorerMenu; },
     [](double v) { g.explorerMenu = v != 0; }, 0, ApplyExplorerMenu},
#ifndef CORDINAL_LITE
    {"library.web_start", L"Web", L"Start", L"Start the web server with cordinal",
     L"Turns on the web server whenever cordinal starts, so a paired phone or browser can play your library.",
     TweakType::Bool, 0, 1, 0, [] { return (double)WebStartsWithCordinal(); },
     [](double v) { SetWebStartsWithCordinal(v != 0); }, 0, ApplyWebStart},
#endif
    // Non-tweak features: rates, sizes and menu-only windows, exposed as preferences so every
    // persistent choice is one home (Preferences). Speed and tempo write their own [Player] keys as
    // they change (SetSpeed/SetTempo); the reverb-mix preset is a session rate and never reaches the
    // file (see SaveTweaks). Everything else reuses the ini key its feature already writes.
    {"playback.speed", L"Player", L"Speed", L"Playback speed",
     L"Kept for the next start, at the menu's rate. Pitch follows.",
     TweakType::Choice, 0, (float)std::size(kSpeedNames) - 1, 3,
     [] { return (double)std::max(0, IndexOf(kSpeeds, g.speed)); },
     [](double v) { if (int i = (int)v; i >= 0 && i < (int)std::size(kSpeedNames)) SetSpeed(kSpeeds[i]); },
     IDM_SPEED_BASE, nullptr, kSpeedNames, nullptr, kTweakRadio | kTweakLegacyLoad},
    {"playback.tempo", L"Player", L"Tempo", L"Playback tempo",
     L"Kept for the next start, like speed. Pitch stays.",
     TweakType::Choice, 0, (float)std::size(kTempoNames) - 1, 2,
     [] { return (double)std::max(0, IndexOf(kTempos, g.tempo)); },
     [](double v) { if (int i = (int)v; i >= 0 && i < (int)std::size(kTempoNames)) SetTempo(kTempos[i]); },
     IDM_TEMPO_BASE, nullptr, kTempoNames, nullptr, kTweakRadio | kTweakLegacyLoad},
    {"playback.tuning", L"Player", L"TuningHz", L"Tuning (A4)",
     L"Concert pitch in Hz (440 Hz is standard). Shifts pitch without changing tempo; kept for the next start.",
     TweakType::Float, (float)kTuningMin, (float)kTuningMax, (float)kTuningDefault,
     [] { return g.tuningHz; }, [](double v) { SetTuning(v); },
     0, nullptr, nullptr, L"Hz", kTweakLegacyLoad},
    {"playback.time_remaining", L"Player", L"TimeRemaining", L"Show the time remaining",
     L"The time beside the seek bar counts down to the end of the track instead of up from its start.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.timeRemaining; }, [](double v) { g.timeRemaining = v != 0; }, 0,
     UpdateStatus},
    {"effects.reverb_mix_choice", L"Effects", L"ReverbMixChoice", L"Reverb amount (preset)",
     L"The menu's preset amounts, as an alternative to dragging the slider: 25%, 40%, 55% or 75%. "
     L"The first preset at or below the slider is shown.",
     TweakType::Choice, 0, 3, 1,
     [] { return (double)std::max(0, IndexOf(kReverbMixes, g.reverb.mix)); },
     [](double v) { if (int i = (int)v; i >= 0 && i <= 3) OnCommand(IDM_REVERB_MIX_BASE + i, 0, nullptr); },
     IDM_REVERB_MIX_BASE, nullptr, kReverbMixNames, nullptr, kTweakRadio | kTweakLegacyLoad},
    {"library.cover_size", L"Library", L"CoverSize", L"Album cover size",
     L"The covers' size in the Albums and Artists views, in pixels. Ctrl+wheel over the view also changes it. "
     L"Startup defaults offers to keep it for the next start.",
     TweakType::Float, 80, 300, 160, [] { return (double)g.coverSize; },
     [](double v) { LibViewSetCoverSize((int)std::lround(v)); }, 0, nullptr, nullptr, L"px"},
    {"library.album_sort", L"Library", L"AlbumSort", L"Sort albums by",
     L"How the Albums and Albums & Tracks views order your library.",
     TweakType::Choice, 0, (float)((int)ui::AlbumSort::Count - 1), 0, [] { return (double)(int)g.albumSort; },
     [](double v) { g.albumSort = (ui::AlbumSort)std::clamp((int)v, 0, (int)ui::AlbumSort::Count - 1); },
     IDM_ALBUM_SORT_BASE, nullptr, kAlbumSortNamesW, nullptr, kTweakRadio},
    {"library.quick_filters", L"Library", L"QuickFilters", L"Show quick filter bar",
     L"Adds one-click filter pills (Favorites, Unplayed, Recently added, Lossless, 4+ stars) above the library.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.quickFilters; },
     [](double v) { g.quickFilters = v != 0; }, IDM_QUICK_FILTER_TOGGLE},
    {"library.show_playlists", L"Library", L"ShowPlaylists", L"Show playlists in Library",
     L"Shows a compact horizontal playlists bar inside the Library view in normal themes (Light, Dark, etc.), including playlists saved from the Spotify theme.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.showLibraryPlaylists; },
     [](double v) { g.showLibraryPlaylists = v != 0; }, 0, [] { if (g.hwnd) Layout(); }},
    {"library.cover_gap", L"Library", L"CoverGap", L"Album cover spacing",
     L"The least space between covers in the Albums and Artists views, in pixels. A row spreads out to fill the "
     L"width, up to twice this.", TweakType::Float, 4, 48, 16, [] { return (double)g.coverGap; },
     [](double v) { g.coverGap = std::clamp((int)std::lround(v), 4, 48); }, 0, LibViewRelayout, nullptr, L"px"},
    {"library.browser_height", L"Library", L"BrowserHeight", L"Column browser height",
     L"The column browser's height in pixels. Drag the splitter under it to change it, too.",
     TweakType::Float, 60, 2000, 150, [] { return (double)g.browserHeight; },
     [](double v) { g.defaultBrowserHeight = g.browserHeight = std::clamp((int)std::lround(v), 60, 2000); }, 0,
     [] {
         SaveBrowserSettings();
         if (g.hwnd) Layout();
     },
     nullptr, L"px"},
#ifndef CORDINAL_LITE
    {"view.wave_style", L"Waveform", L"Left", L"Waveform style",
     L"How the seek bar draws: plain bars, the fountain's bars, or the Dark Fountain itself. "
     L"Only drawn in the DELTARUNE theme.",
     TweakType::Choice, 0, 2, 2, [] { return (double)WaveStyleIndex(); },
     [](double v) { SetWaveStyle((int)v); }, IDM_WAVE_STYLE_BASE, nullptr, kWaveStyleNames, nullptr, kTweakRadio},
    {"view.wave_moving", L"Waveform", L"Motion", L"Fountain moving",
     L"The fountain keeps moving while a track plays and slows to a stop on pause, like the game.",
     TweakType::Bool, 0, 1, 1, [] { return (double)WaveMoving(); },
     [](double v) { SetWaveMoving(v != 0); }, IDM_WAVE_MOTION},
    {"view.wave_deltarune_colors", L"Waveform", L"DeltaruneColors", L"Fountain colours",
     L"The fountain's light follows DELTARUNE's hue wheel instead of the position's played colour.",
     TweakType::Bool, 0, 1, 1, [] { return (double)WaveDeltaruneColors(); },
     [](double v) { SetWaveDeltaruneColors(v != 0); }, IDM_WAVE_DR_COLORS},
    {"view.wave_glow", L"Waveform", L"Glow", L"Fountain glow",
     L"The room behind the fountain in the game's colors, instead of black.",
     TweakType::Bool, 0, 1, 1, [] { return (double)WaveGlow(); },
     [](double v) { SetWaveGlow(v != 0); }, IDM_WAVE_GLOW},
    {"view.wave_black", L"Waveform", L"Black", L"Black surroundings",
     L"The fountain's backdrop is black, as in the game, instead of the bar's surface color.",
     TweakType::Bool, 0, 1, 1, [] { return (double)WaveBlack(); },
     [](double v) { SetWaveBlack(v != 0); }, IDM_WAVE_BLACK},
    {"view.apollo_analyzer", L"Apollo", L"Analyzer", L"Frequency analyzer",
     L"Apollo's frequency analyzer band under the toolbar.",
     TweakType::Bool, 0, 1, 1, [] { return (double)ApolloAnalyzer(); },
     [](double v) { SetApolloAnalyzer(v != 0); }, 0, [] { ApolloSync(); }, nullptr, nullptr, kTweakLegacyLoad},
    {"view.apollo_scope", L"Apollo", L"Oscilloscope", L"Oscilloscope",
     L"Apollo's oscilloscope band under the toolbar.",
     TweakType::Bool, 0, 1, 1, [] { return (double)ApolloScope(); },
     [](double v) { SetApolloScope(v != 0); }, 0, [] { ApolloSync(); }, nullptr, nullptr, kTweakLegacyLoad},
    {"view.apollo_rebar", L"Apollo", L"Rebar", L"Apollo toolbar background",
     L"Which of Apollo's four bitmaps the toolbar uses, or none.",
     TweakType::Choice, 0, 4, 0, [] { return (double)ApolloSkin(); },
     [](double v) { SetApolloSkin((int)v); }, 0, [] { ApolloSync(); }, kSkinNames, nullptr, kTweakLegacyLoad},
    {"view.apollo_opacity", L"Apollo", L"RebarOpacity", L"Apollo toolbar opacity",
     L"How faint the toolbar's background bitmap is, in percent. Grayed with a none background.",
     TweakType::Choice, 0, 4, 1, [] { return (double)std::max(0, OpacityIndex(ApolloOpacity())); },
     [](double v) { static const int kOpacities[5] = {20, 40, 60, 80, 100}; if (int i = (int)v; i >= 0 && i <= 4) SetApolloOpacity(kOpacities[i]); },
     0, [] { ApolloSync(); }, kOpacityNames, nullptr, kTweakLegacyLoad},
    {"view.foobar_view", L"Foobar", L"AlbumListView", L"Album List view",
     L"How the Album List panel groups the library: by folder, by artist and album, by album, or by genre.",
     TweakType::Choice, 0, 3, 0, [] { return (double)FoobarView(); },
     [](double v) { SetFoobarView((int)v); }, 0, [] { FoobarSync(); }, kFoobarViewNames, nullptr, kTweakLegacyLoad},
#endif
#ifndef CORDINAL_NO_ONLINE
    {"view.spotify_cordinal_ui", L"Spotify", L"ShowCordinalUi", L"Show cordinal UI details",
     L"Shows cordinal's status bar, waveform seek bar, EQ button, and Tracks / Radio / Shelf tabs inside the Spotify theme. Turn off for a pure Spotify look (keeps the top menu bar).",
     TweakType::Bool, 0, 1, 0, [] { return (double)SpotifyShowCordinalUi(); },
     [](double v) { SetSpotifyShowCordinalUi(v != 0); }, 0, [] { if (g.hwnd && SpotifyMode()) Layout(); }},
#endif
    // Window layout: each choice shows or hides one part of the normal window's player, or sets
    // where it docks and how the waveform fills it. They update the live and startup layouts.
    // SaveMainLayout writes all visible parts as one string, so SaveTweaks skips these rows.
    {"window.player_dock", L"Layout", L"Player", L"Player position",
     L"Where the player sits in the normal window: top, bottom, left or right.",
     TweakType::Choice, 0, 3, 0, [] { return (double)(int)g.layout.player; },
     [](double v) { g.defaultLayout.player = g.layout.player = (Dock)(int)v; }, 0, ApplyMainLayout, kDockNames},
    {"window.wave_size", L"Layout", L"Wave", L"Waveform size",
     L"How tall the waveform band is, or how wide the column: slim, medium or tall.",
     TweakType::Choice, 0, 2, 0, [] { return (double)g.layout.waveSize; },
     [](double v) { g.defaultLayout.waveSize = g.layout.waveSize = (uint8_t)v; }, 0, ApplyMainLayout, kWaveSizeNames},
    {"window.wave_own_row", L"Layout", L"WaveRow", L"Waveform on its own row",
     L"At the top or bottom, the waveform on a line of its own under the buttons.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.waveOwnRow; },
     [](double v) { g.defaultLayout.waveOwnRow = g.layout.waveOwnRow = v != 0; }, 0, ApplyMainLayout},
    {"window.panels_left", L"Layout", L"PanelsLeft", L"Side panels on the left",
     L"The side panels (Up next, lyrics) take the left side instead of the right.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.panelsLeft; },
     [](double v) { g.defaultLayout.panelsLeft = g.layout.panelsLeft = v != 0; }, 0, ApplyMainLayout},
    {"window.transport", L"Layout", L"PartsTransport", L"Show previous, play and next",
     L"The transport buttons in the player.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.transport; },
     [](double v) { g.defaultLayout.transport = g.layout.transport = v != 0; }, 0, ApplyMainLayout},
    {"window.order", L"Layout", L"PartsOrder", L"Show shuffle and repeat",
     L"The shuffle and repeat buttons in the player.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.order; },
     [](double v) { g.defaultLayout.order = g.layout.order = v != 0; }, 0, ApplyMainLayout},
    {"window.wave", L"Layout", L"PartsWaveform", L"Show waveform seek bar",
     L"The waveform seek bar in the player.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.wave; },
     [](double v) { g.defaultLayout.wave = g.layout.wave = v != 0; }, 0, ApplyMainLayout},
    {"window.times", L"Layout", L"PartsTimes", L"Show times",
     L"The elapsed and remaining times beside the waveform.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.times; },
     [](double v) { g.defaultLayout.times = g.layout.times = v != 0; }, 0, ApplyMainLayout},
    {"window.volume", L"Layout", L"PartsVolume", L"Show volume",
     L"The volume control in the player.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.volume; },
     [](double v) { g.defaultLayout.volume = g.layout.volume = v != 0; }, 0, ApplyMainLayout},
    {"window.now_playing", L"Layout", L"PartsNowPlaying", L"Show now playing",
     L"The now playing line: cover, title and artist.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.nowPlaying; },
     [](double v) { g.defaultLayout.nowPlaying = g.layout.nowPlaying = v != 0; }, 0, ApplyMainLayout},
    {"window.large_cover", L"Layout", L"PartsLargeCover", L"Show large cover",
     L"A larger cover in the now playing line.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.largeCover; },
     [](double v) { g.defaultLayout.largeCover = g.layout.largeCover = v != 0; }, 0, ApplyMainLayout},
#ifndef CORDINAL_LITE
    {"window.points", L"Layout", L"PartsPoints", L"Show level and points",
     L"The level and points chip beside now playing.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.points; },
     [](double v) { g.defaultLayout.points = g.layout.points = v != 0; }, 0, ApplyMainLayout},
#endif
    {"window.tabs", L"Layout", L"PartsTabs", L"Show playlist tabs",
     L"The playlist tabs above the track list.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.tabs; },
     [](double v) { g.defaultLayout.tabs = g.layout.tabs = v != 0; }, 0, ApplyMainLayout},
    {"window.search", L"Layout", L"PartsSearch", L"Show search box",
     L"The search box beside the playlist tabs.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.search; },
     [](double v) { g.defaultLayout.search = g.layout.search = v != 0; }, 0, ApplyMainLayout},
    {"window.views", L"Layout", L"PartsViews", L"Show library view buttons",
     L"The Library's view buttons above the track list.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.views; },
     [](double v) { g.defaultLayout.views = g.layout.views = v != 0; }, 0, ApplyMainLayout},
    {"window.up_next", L"Layout", L"PartsUpNext", L"Show up next panel",
     L"The Up next panel beside the track list.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.upNext; },
     [](double v) { g.defaultLayout.upNext = g.layout.upNext = v != 0; }, 0, ApplyMainLayout},
    {"window.status", L"Layout", L"PartsStatus", L"Show status bar",
     L"The status bar at the bottom of the window.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.status; },
     [](double v) { g.defaultLayout.status = g.layout.status = v != 0; }, 0, ApplyMainLayout},
    {"window.menu_bar", L"Layout", L"PartsMenuBar", L"Show menu bar",
     L"The menu bar. When hidden, Alt or a right-click on the player still opens the menus.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.menuBar; },
     [](double v) { g.defaultLayout.menuBar = g.layout.menuBar = v != 0; }, 0, ApplyMainLayout},
    {"window.tab_counts", L"Layout", L"PartsTabCounts", L"Show track counts on tabs",
     L"The item count after each tab's name.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.tabCounts; },
     [](double v) { g.defaultLayout.tabCounts = g.layout.tabCounts = v != 0; }, 0, ApplyMainLayout},
    {"window.status_details", L"Layout", L"PartsStatusDetails", L"Show audio details in the status bar",
     L"ReplayGain, equalizer and output details in the status bar.",
     TweakType::Bool, 0, 1, 1, [] { return (double)g.layout.statusDetails; },
     [](double v) { g.defaultLayout.statusDetails = g.layout.statusDetails = v != 0; }, 0, ApplyMainLayout},
    {"window.hints", L"Layout", L"PartsHints", L"Show playback hints",
     L"How-to hints in the now playing line.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layout.hints; },
     [](double v) { g.defaultLayout.hints = g.layout.hints = v != 0; }, 0, ApplyMainLayout},
    {"window.layout_bar", L"Layout", L"LayoutBar", L"Show layout top bar",
     L"Shows a live customization bar at the top of the normal window for presets, docking, parts and colours.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.layoutBar; },
     [](double v) { g.layoutBar = v != 0; }, IDM_LAYOUT_BAR},
    {"window.quick_bar", L"Layout", L"QuickBar", L"Show customizable quick top bar",
     L"Shows a customizable bar of your chosen actions and toggles (Favorite, EQ, Lyrics, Up next, commands) at the top of the window.",
     TweakType::Bool, 0, 1, 0, [] { return (double)g.quickBar; },
     [](double v) { g.quickBar = v != 0; }, IDM_QUICKBAR_TOGGLE},
    {"window.side_panel_width", L"Layout", L"SideWidth", L"Side panel width",
     L"Width of the Up next and lyrics side panels in 96-DPI pixels.",
     TweakType::Float, 180, 480, 300, [] { return (double)g.layout.sideWidth; },
     [](double v) { g.defaultLayout.sideWidth = g.layout.sideWidth = std::clamp((int)std::lround(v), 180, 480); }, 0, ApplyMainLayout, nullptr, L"px"},
    {"window.pad", L"Layout", L"Pad", L"Window padding",
     L"Outer margin around the player and library controls in 96-DPI pixels.",
     TweakType::Float, 0, 16, 4, [] { return (double)g.layout.pad; },
     [](double v) { g.defaultLayout.pad = g.layout.pad = std::clamp((int)std::lround(v), 0, 16); }, 0, ApplyMainLayout, nullptr, L"px"},
#define COLOR_TWEAK(key, sec, ini, lbl, hlp, isDark, field) \
    {key, sec, ini, lbl, hlp, TweakType::Color, -1, 16777215, -1, \
     [] { Rgb c = CustomThemeColors(isDark).field; return c == kNoRgb ? -1.0 : (double)c; }, \
     [](double v) { CustomThemeColors(isDark).field = v < 0 ? kNoRgb : (Rgb)std::clamp((int)std::lround(v), 0, 0xFFFFFF); }, \
     0, [] { ApplyTheme(); }}
    COLOR_TWEAK("theme.light_accent", L"ThemeLight", L"Accent", L"Accent colour",
                L"Marks what is playing and primary actions in Light mode.", false, accent),
    COLOR_TWEAK("theme.light_bg", L"ThemeLight", L"Bg", L"Background",
                L"Main track list and content background in Light mode.", false, bg),
    COLOR_TWEAK("theme.light_surface", L"ThemeLight", L"Surface", L"Chrome surface",
                L"Player bar, tabs, status bar and toolbar surface in Light mode.", false, surface),
    COLOR_TWEAK("theme.light_surface2", L"ThemeLight", L"Surface2", L"Elevated surface",
                L"Inputs, buttons and card surfaces in Light mode.", false, surface2),
    COLOR_TWEAK("theme.light_border", L"ThemeLight", L"Border", L"Borders and dividers",
                L"Hairline dividers and control borders in Light mode.", false, border),
    COLOR_TWEAK("theme.light_text", L"ThemeLight", L"Text", L"Primary text",
                L"Track titles and main labels in Light mode.", false, text),
    COLOR_TWEAK("theme.light_sub", L"ThemeLight", L"Sub", L"Secondary text",
                L"Artist names, durations and captions in Light mode.", false, sub),
    COLOR_TWEAK("theme.light_select", L"ThemeLight", L"Select", L"Selection highlight",
                L"Selected rows and active items in Light mode.", false, select),
    COLOR_TWEAK("theme.light_playing", L"ThemeLight", L"Playing", L"Playing highlight",
                L"Playing track highlight in Light mode.", false, playing),
    COLOR_TWEAK("theme.dark_accent", L"ThemeDark", L"Accent", L"Accent colour",
                L"Marks what is playing and primary actions in Dark mode.", true, accent),
    COLOR_TWEAK("theme.dark_bg", L"ThemeDark", L"Bg", L"Background",
                L"Main track list and content background in Dark mode.", true, bg),
    COLOR_TWEAK("theme.dark_surface", L"ThemeDark", L"Surface", L"Chrome surface",
                L"Player bar, tabs, status bar and toolbar surface in Dark mode.", true, surface),
    COLOR_TWEAK("theme.dark_surface2", L"ThemeDark", L"Surface2", L"Elevated surface",
                L"Inputs, buttons and card surfaces in Dark mode.", true, surface2),
    COLOR_TWEAK("theme.dark_border", L"ThemeDark", L"Border", L"Borders and dividers",
                L"Hairline dividers and control borders in Dark mode.", true, border),
    COLOR_TWEAK("theme.dark_text", L"ThemeDark", L"Text", L"Primary text",
                L"Track titles and main labels in Dark mode.", true, text),
    COLOR_TWEAK("theme.dark_sub", L"ThemeDark", L"Sub", L"Secondary text",
                L"Artist names, durations and captions in Dark mode.", true, sub),
    COLOR_TWEAK("theme.dark_select", L"ThemeDark", L"Select", L"Selection highlight",
                L"Selected rows and active items in Dark mode.", true, select),
    COLOR_TWEAK("theme.dark_playing", L"ThemeDark", L"Playing", L"Playing highlight",
                L"Playing track highlight in Dark mode.", true, playing),
#undef COLOR_TWEAK
};

// The window's pages: All settings, then one per key prefix, in the groups the page list captions.
// A page may also link to related windows or actions, using the same commands as the menus.
struct Link {
    int command;
    const wchar_t* label;
};
struct Page {
    const char* prefix;    // null: every setting
    const wchar_t* name;
    const wchar_t* about;  // the line under the page's title
    const wchar_t* group;  // the caption above the page in the list, where a group starts
    Link links[4];
};
const Page kPages[] = {
    {nullptr, L"All settings", L"Every setting on one page, under the page it belongs to.", nullptr, {}},
    {"playback.", L"Playback", L"Resuming, how tracks change, shuffle and radio, and this session's speed.", L"Sound", {}},
    {"output.", L"Output", L"Shared, exclusive or ASIO output, and the volume control.", nullptr,
#ifdef CORDINAL_LITE
     {{IDM_ASIO_DRIVERS, L"&ASIO driver..."}, {IDM_HEADPHONES, L"&Headphones and devices..."}}},
#else
     {{IDM_ASIO_DRIVERS, L"&ASIO driver..."}, {IDM_SPEAKERS, L"&Network speaker..."},
      {IDM_HEADPHONES, L"&Headphones and devices..."}}},
#endif
    {"replaygain.", L"ReplayGain", L"Even loudness from track to track, and measuring it.", nullptr,
     {{IDM_RG_SCAN_SEL, L"Scan &selection"}, {IDM_RG_SCAN_PL, L"Scan &playlist"},
      {IDM_RG_SCAN_ALL, L"Scan &library"}, {IDM_RG_CANCEL, L"&Cancel scan"}}},
    {"effects.", L"Effects", L"Reverb, volume shaping and bitcrush, after the equalizer.", nullptr,
     {{IDM_EQUALIZER, L"&Equalizer..."}}},
    {"view.", L"View", L"The seek bar and its colours, and how the window behaves.", L"Look",
     {{IDM_FORMAT, L"Title &formatting..."}, {IDM_KEYBOARD, L"&Keyboard shortcuts..."}}},
    {"window.", L"Layout", L"Where the player sits, which parts show, and spacing.", nullptr,
     {{IDM_LAYOUT_BAR, L"&Customize layout bar"}, {IDM_LAYOUT_KEEP_DEFAULT, L"&Keep as default"},
      {IDM_LAYOUT_SAVE, L"&Save this layout"}, {IDM_LAYOUT_PRESET_BASE, L"&Reset layout"}}},
    {"theme.", L"Theme & colours", L"Independent Light and Dark palette colours, kept across mode switches.", nullptr,
     {{IDM_THEME_RESET_LIGHT, L"Reset &Light colours"}, {IDM_THEME_RESET_DARK, L"Reset &Dark colours"},
      {IDM_LAYOUT_BAR, L"&Customize layout bar"}}},
    {"library.", L"Library", L"New music, sizes in the library views, and Explorer.", L"Collection",
#ifdef CORDINAL_LITE
     {{IDM_LIBRARY_FOLDERS, L"Library &folders..."}}},
#else
     {{IDM_LIBRARY_FOLDERS, L"Library &folders..."}, {IDM_RELOCATE_FOLDER, L"&Relocate missing folder..."},
      {IDM_SYNC, L"Sync wit&h other PCs..."}, {IDM_WEB_SERVER, L"&Web server..."}}},
    {"convert.", L"Conversion", L"Converting between formats, putting the originals back, and ripping CDs.", nullptr, {}},
    {"online.", L"Online", L"Covers, lyrics and artist info from the web. Each says what it sends, and all start off.",
     nullptr, {{IDM_FETCH_COVERS, L"&Fetch missing covers..."}}},
    {"scrobbling.", L"Scrobbling", L"Listens sent to connected services, and your Discord status.", nullptr,
     {{IDM_LISTENBRAINZ, L"&Scrobbling..."}}},
#endif
    {"startup.", L"Startup", L"How cordinal opens, and what it keeps for next time.", L"General",
     {{IDM_STARTUP_DEFAULTS, L"&Startup defaults..."}, {IDM_DATA_CACHES, L"&Data and caches..."}}},
    {"lightweight.", L"Lightweight mode",
     L"Music in the background on little memory and CPU (Ctrl+Shift+L). Win+Alt+Space picks a song from any "
     L"program; Keyboard shortcuts changes it and the numpad's keys.",
     nullptr, {{IDM_LIGHTWEIGHT, L"&Lightweight mode"}, {IDM_KEYBOARD, L"&Keyboard shortcuts..."}}},
#ifndef CORDINAL_LITE
    {"games.", L"Games", L"Circle Pong and the built-in games.", nullptr,
     {{IDM_GAME_CIRCLE_PONG, L"Play &Circle Pong..."}}},
#endif
};
constexpr int kLinks = (int)std::size(kPages[0].links);

// Headings inside a page, each above the setting it names and the ones after it on that page.
struct Heading {
    const char* key;
    const wchar_t* title;
};
const Heading kHeadings[] = {
    {"playback.resume", L"Resuming"}, {"playback.crossfade", L"Track changes"},
    {"playback.skip_aware_shuffle", L"Shuffle and radio"}, {"playback.speed", L"Speed and time"},
    {"output.exclusive", L"Device"}, {"output.software_volume", L"Volume"},
    {"replaygain.enabled", L"Levelling"}, {"replaygain.auto_measure", L"Measuring"},
    {"effects.reverb", L"Reverb"}, {"effects.loudness_compensation", L"Volume shaping"}, {"effects.bitcrush", L"Bitcrush"},
    {"view.seek_bar", L"Seek bar"}, {"view.album_colors", L"Colours"}, {"view.smooth_seek", L"Shape"},
    {"view.group_albums", L"Window"}, {"view.sound_effects", L"Sounds"}, {"view.wave_style", L"Dark Fountain"},
    {"view.apollo_analyzer", L"Apollo"}, {"view.foobar_view", L"Album List"},
    {"view.spotify_cordinal_ui", L"Spotify"},
    {"window.player_dock", L"Arrangement"}, {"window.transport", L"Parts shown"},
    {"window.side_panel_width", L"Sizes and spacing"},
    {"theme.light_accent", L"Light theme"}, {"theme.dark_accent", L"Dark theme"},
    {"library.new_music", L"Adding music"}, {"library.explorer_menu", L"Outside cordinal"},
    {"library.cover_size", L"Sizes"},
    {"online.covers_deezer", L"Covers"}, {"online.lyrics_lrclib", L"Lyrics"}, {"online.artist_info", L"Artist info"},
    {"online.discover_radio", L"Discovery"},
};

bool OnPage(const Tweak& t, int page) {
    const char* prefix = kPages[page].prefix;
    return !prefix || !strncmp(t.key, prefix, strlen(prefix));
}

int PageOf(const Tweak& t) {
    for (int i = 1; i < (int)std::size(kPages); ++i)
        if (OnPage(t, i)) return i;
    return 0;
}

std::wstring KeyText(const Tweak& t) { return std::wstring(t.key, t.key + strlen(t.key)); }

// The heading each setting sits under on its own page: the last one at or before it in the
// registry, so a heading still shows when the setting it names is filtered out.
const wchar_t* HeadingOf(int tweak) {
    const int page = PageOf(kTweaks[tweak]);
    const wchar_t* heading = nullptr;
    for (int i = 0; i <= tweak; ++i) {
        if (PageOf(kTweaks[i]) != page) continue;
        for (const Heading& h : kHeadings)
            if (!strcmp(h.key, kTweaks[i].key)) heading = h.title;
    }
    return heading;
}

// The window's controls; the settings tree's items are the window's own, below.
constexpr int kIdHelp = 99, kIdFilter = 100, kIdPageTree = 103, kIdTree = 104, kIdResetPage = 105, kIdResetAll = 106,
              kIdOk = 108, kIdApply = 109;  // Cancel is IDCANCEL
constexpr UINT kMsgRetext = WM_APP + 2;  // posted after a number is typed in place: show the item's text again
constexpr LPARAM kGroupParam = 1000;     // a page-tree group's lParam: this plus its first page
constexpr LPARAM kChangedParam = 2000;   // the page tree's Changed settings

// One item of the settings tree: a page or heading over others, a setting, or a page's link.
enum class TreeKind : uint8_t { Node, Setting, Link };
struct TreeItem {
    TreeKind kind = TreeKind::Node;
    int index = -1;                 // Setting: a kTweaks index; Link: page * kLinks + link; Node: its page, or -1
    const wchar_t* name = nullptr;  // Node: the page's or heading's name
    HTREEITEM item = nullptr;
    std::wstring text;              // what the tree was last given, so a refresh only touches what changed
    int state = -1;
};

struct PreferencesWindow {
    HWND hwnd = nullptr, pageTree = nullptr, tree = nullptr, filterLabel = nullptr, search = nullptr, help = nullptr;
    HWND resetAll = nullptr, resetPage = nullptr, ok = nullptr, close = nullptr, apply = nullptr;
    HIMAGELIST checks = nullptr;    // the settings tree's check boxes, drawn in the palette
    Rgb checksFor[3] = {};          // the colours they were drawn in
    HTREEITEM pageItems[std::size(kPages)] = {}, groupItems[std::size(kPages)] = {};  // by page; groups by first page
    HTREEITEM changedItem = nullptr;
    int first = 0, last = 0;        // the pages shown, as kPages indices; 0 is every page
    bool changed = false;           // Changed settings: every page's settings that differ from their defaults
    std::vector<TreeItem> items;
    std::vector<std::pair<int, double>> before;  // what this window changed, oldest first, with its value before
    bool filling = false;           // the trees are being filled in, so their notifications are not choices
    bool editing = false;           // EditNumber is opening the tree's edit box
    std::optional<double> typed;    // the number typed there, set once the box has gone
} w;

bool Searching() { return GetWindowTextLengthW(w.search) > 0; }

void RefreshValues();

bool LinkEnabled(int command) {
    const bool manual = g.rgRunning && !g.rgAuto;
    switch (command) {
        case IDM_RG_SCAN_SEL: return !manual && !SelectedTracks().empty();
        case IDM_RG_SCAN_PL: return !manual && !Active().items.empty();
        case IDM_RG_SCAN_ALL: return !manual && replaygain::HasLibraryTracks();
        case IDM_RG_CANCEL: return manual;
        case IDM_LAYOUT_KEEP_DEFAULT: return g.layout != g.defaultLayout;
        default: return true;
    }
}

// A page's link runs its menu command: the ones that change settings shown here at once, so the window
// shows the result, and the rest (windows, scans) after this message, as from the menu.
void RunLink(int command) {
    if (command == IDM_THEME_RESET_LIGHT || command == IDM_THEME_RESET_DARK || command == IDM_LAYOUT_BAR ||
        command == IDM_LAYOUT_SAVE || command == IDM_LAYOUT_PRESET_BASE) {
        SendMessageW(g.hwnd, WM_COMMAND, MAKEWPARAM(command, 0), 0);
        RefreshValues();
    } else {
        PostMessageW(g.hwnd, WM_COMMAND, MAKEWPARAM(command, 0), 0);
    }
}

// A typed value as it reads best: 16, 0.4, -2.5.
std::wstring NumberText(double value) {
    wchar_t text[32];
    swprintf_s(text, L"%.2f", value);
    std::wstring s = text;
    while (s.size() > 1 && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    return s == L"-0" ? L"0" : s;
}

// A float with its unit, with one space whether or not the unit carries its own.
std::wstring FloatText(const Tweak& t, double value) {
    std::wstring s = NumberText(value);
    if (t.unit) s += (t.unit[0] == L' ' ? L"" : L" ") + std::wstring(t.unit);
    return s;
}

Rgb DefaultColorForTweak(const Tweak& t) {
    const bool darkTweak = !strncmp(t.key, "theme.dark_", 11);
    const Palette& base = darkTweak ? DarkPalette() : LightPalette();
    if (strstr(t.key, "_accent")) return base.accent;
    if (strstr(t.key, "_bg")) return base.bg;
    if (strstr(t.key, "_surface2")) return base.surface2;
    if (strstr(t.key, "_surface")) return base.surface;
    if (strstr(t.key, "_border")) return base.border;
    if (strstr(t.key, "_text")) return base.text;
    if (strstr(t.key, "_sub")) return base.sub;
    if (strstr(t.key, "_select")) return base.select;
    return base.playing;
}

// The colour dialog for a colour setting, opening on its colour now; false when it is cancelled.
bool PickColor(const Tweak& t, double& picked) {
    static COLORREF custom[16]{};
    const Rgb current = t.get() >= 0 ? (Rgb)t.get() : DefaultColorForTweak(t);
    CHOOSECOLORW cc{sizeof(cc), w.hwnd, nullptr, Ref(current), custom, CC_RGBINIT | CC_FULLOPEN, 0, nullptr, nullptr};
    if (!ChooseColorW(&cc)) return false;
    picked = (double)(((Rgb)GetRValue(cc.rgbResult) << 16) | ((Rgb)GetGValue(cc.rgbResult) << 8) |
                      (Rgb)GetBValue(cc.rgbResult));
    return true;
}

// The window is a dozen controls whatever it shows: the settings are items of one tree, where a sheet of
// their own controls made some 700 windows, took two seconds to fill and held four times the memory.
// Cancel, Escape and the close box put back what this window changed since it opened or since Apply.

constexpr const wchar_t* kChangedAbout = L"Every setting that differs from its default, under its page.";

bool Listed(int page) { return w.first == 0 ? page > 0 : page >= w.first && page <= w.last; }

// The last page of the group that starts at `first`.
int GroupEnd(int first) {
    int last = first;
    while (last + 1 < (int)std::size(kPages) && !kPages[last + 1].group) ++last;
    return last;
}

// A label as plain text, without its '&' mnemonic, and the other way for a menu item.
std::wstring PlainLabel(const wchar_t* label) {
    std::wstring s;
    for (const wchar_t* p = label; *p; ++p) {
        if (*p == L'&' && !*++p) break;
        s += *p;
    }
    return s;
}
std::wstring MenuLabel(const wchar_t* text) {
    std::wstring s;
    for (const wchar_t* p = text; *p; ++p) s += *p == L'&' ? std::wstring(L"&&") : std::wstring(1, *p);
    return s;
}

const Link& LinkOf(const TreeItem& item) { return kPages[item.index / kLinks].links[item.index % kLinks]; }

std::wstring ValueText(const Tweak& t) {
    const double v = t.get();
    if (t.type == TweakType::Float) return FloatText(t, v);
    if (t.type == TweakType::Color) {
        wchar_t text[32];
        const Rgb shown = v >= 0 ? (Rgb)std::clamp((int)std::lround(v), 0, 0xFFFFFF) : DefaultColorForTweak(t);
        swprintf_s(text, v >= 0 ? L"#%06X" : L"Default (#%06X)", (unsigned)shown);
        return text;
    }
    return TweakText(t, v);
}

std::wstring ItemText(const TreeItem& item) {
    if (item.kind == TreeKind::Node) return item.name;
    if (item.kind == TreeKind::Link) return PlainLabel(LinkOf(item).label);
    const Tweak& t = kTweaks[item.index];
    return t.type == TweakType::Bool ? std::wstring(t.label) : std::wstring(t.label) + L" : " + ValueText(t);
}

// The check box (1 off, 2 on, 0 none), plus 4 for bold, a setting changed from its default, and 8 for a
// link that can't run now, which custom draw shows faint.
int ItemState(const TreeItem& item) {
    if (item.kind == TreeKind::Link) return LinkEnabled(LinkOf(item).command) ? 0 : 8;
    if (item.kind != TreeKind::Setting) return 0;
    const Tweak& t = kTweaks[item.index];
    return (t.type == TweakType::Bool ? (t.get() != 0 ? 2 : 1) : 0) | (TweakChanged(t) ? 4 : 0);
}

void ShowItem(TreeItem& item) {
    std::wstring text = ItemText(item);
    const int state = ItemState(item);
    if (text == item.text && state == item.state) return;
    TVITEMW it{};
    it.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_STATE;
    it.hItem = item.item;
    it.pszText = text.data();
    it.stateMask = TVIS_STATEIMAGEMASK | TVIS_BOLD;
    it.state = INDEXTOSTATEIMAGEMASK(state & 3) | (state & 4 ? TVIS_BOLD : 0);
    TreeView_SetItem(w.tree, &it);
    if ((state ^ item.state) & 8) {
        RECT r;
        if (TreeView_GetItemRect(w.tree, item.item, &r, FALSE)) InvalidateRect(w.tree, &r, FALSE);
    }
    item.text = std::move(text);
    item.state = state;
}

HTREEITEM InsertItem(HTREEITEM parent, TreeKind kind, int index, const wchar_t* name = nullptr) {
    TreeItem item{kind, index, name};
    item.text = ItemText(item);
    item.state = ItemState(item);
    TVINSERTSTRUCTW ins{};
    ins.hParent = parent;
    ins.hInsertAfter = TVI_LAST;
    ins.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_STATE;
    ins.item.pszText = item.text.data();
    ins.item.lParam = (LPARAM)w.items.size();
    ins.item.stateMask = TVIS_STATEIMAGEMASK | TVIS_BOLD;
    ins.item.state = INDEXTOSTATEIMAGEMASK(item.state & 3) | (item.state & 4 ? TVIS_BOLD : 0);
    item.item = TreeView_InsertItem(w.tree, &ins);
    w.items.push_back(std::move(item));
    return w.items.back().item;
}

// The w.items index of a settings-tree item, or -1.
int ItemIndex(HTREEITEM item) {
    if (!item) return -1;
    TVITEMW it{};
    it.mask = TVIF_HANDLE | TVIF_PARAM;
    it.hItem = item;
    if (!TreeView_GetItem(w.tree, &it) || it.lParam < 0 || (size_t)it.lParam >= w.items.size()) return -1;
    return (int)it.lParam;
}
int SelectedItem() { return ItemIndex(TreeView_GetSelection(w.tree)); }
int SelectedTweak() {
    const int i = SelectedItem();
    return i >= 0 && w.items[i].kind == TreeKind::Setting ? w.items[i].index : -1;
}

// The check boxes in the palette, as the state images: none, off, on. GDI leaves the alpha byte clear,
// which the image list would take for see-through, so every pixel is made opaque afterwards.
HIMAGELIST MakeChecks() {
    const int box = std::max(11, S(13)), cw = box + S(5), ch = box + S(3);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = cw * 3;
    bi.bmiHeader.biHeight = -ch;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        return nullptr;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillSolid(dc, {0, 0, cw * 3, ch}, Ref(P().surface2));
    const int round = std::max(3, S(4));
    for (int i = 1; i <= 2; ++i) {
        const bool on = i == 2;
        const int x = i * cw + S(1), y = (ch - box) / 2;
        HBRUSH brush = CreateSolidBrush(Ref(on ? P().accent : P().surface2));
        HPEN pen = CreatePen(PS_SOLID, 1, Ref(on ? P().accent : P().sub));
        HGDIOBJ oldBrush = SelectObject(dc, brush), oldPen = SelectObject(dc, pen);
        RoundRect(dc, x, y, x + box, y + box, round, round);
        if (on) {
            HPEN tick = CreatePen(PS_SOLID, std::max(1, S(2)), Ref(TextOn(P().accent)));
            SelectObject(dc, tick);
            const POINT mark[3] = {{x + box * 5 / 22, y + box * 11 / 22}, {x + box * 9 / 22, y + box * 15 / 22},
                                   {x + box * 17 / 22, y + box * 7 / 22}};
            Polyline(dc, mark, 3);
            SelectObject(dc, pen);
            DeleteObject(tick);
        }
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
    }
    GdiFlush();
    for (uint32_t *p = (uint32_t*)bits, *end = p + (size_t)cw * 3 * ch; p < end; ++p) *p |= 0xFF000000u;
    SelectObject(dc, oldBmp);
    DeleteDC(dc);
    HIMAGELIST list = ImageList_Create(cw, ch, ILC_COLOR32, 3, 0);
    if (list && ImageList_Add(list, bmp, nullptr) < 0) {
        ImageList_Destroy(list);
        list = nullptr;
    }
    DeleteObject(bmp);
    return list;
}

// The trees take the palette's colours, again whenever they change (the Theme page edits them here).
void ThemeTrees() {
    const Rgb colors[3] = {P().surface2, P().accent, P().text};
    if (w.checks && std::equal(colors, colors + 3, w.checksFor)) return;
    const bool first = !w.checks;
    std::copy(colors, colors + 3, w.checksFor);
    for (HWND tree : {w.pageTree, w.tree}) {
        ApplyControlTheme(tree, g.dark);
        TreeView_SetBkColor(tree, Ref(P().surface2));
        TreeView_SetTextColor(tree, TextColor());
    }
    HIMAGELIST old = w.checks;
    w.checks = MakeChecks();
    TreeView_SetImageList(w.tree, w.checks, TVSIL_STATE);
    if (old) ImageList_Destroy(old);
    if (!first) {  // a theme chosen while the window is open: the rest of it follows too
        for (HWND c : {w.resetAll, w.resetPage, w.ok, w.close, w.apply}) ApplyControlTheme(c, g.dark);
        SetWindowTheme(w.search, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
        ApplyWindowTheme(w.hwnd, P());
        RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    } else {
        InvalidateRect(w.tree, nullptr, TRUE);
    }
}

constexpr const wchar_t* kHelpHint =
    L" Double-click a setting or press Enter to change it, Delete to reset it, Esc to cancel and Ctrl+Enter for OK.";

// How many settings and linked actions the filter found, and the keys that use the list.
std::wstring SearchSummaryText(int settings, int links) {
    std::wstring text;
    if (settings) text = std::to_wstring(settings) + (settings == 1 ? L" setting" : L" settings");
    if (links) {
        if (!text.empty()) text += L" and ";
        text += std::to_wstring(links) + (links == 1 ? L" action" : L" actions");
    }
    return text + (settings + links == 1 ? L" matches the filter." : L" match the filter.") +
           L" Down goes to the best match; Escape clears the filter.";
}

std::wstring SettingHelp(const Tweak& t) {
    std::wstring text = t.help;
    if (t.type == TweakType::Float) {
        text += L" Range: " + NumberText(t.min) + L" to " + NumberText(t.max);
        if (t.unit) text += (t.unit[0] == L' ' ? L"" : L" ") + std::wstring(t.unit);
        text += L".";
    }
    text += L" Default: " + (t.type == TweakType::Float ? FloatText(t, t.def) : TweakText(t, t.def)) + L".";
    return text;
}

int TextHeight(HDC dc, const std::wstring& text, int width) {
    RECT r{0, 0, width, 0};
    DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    return (int)r.bottom;
}

// The room the help under the tree takes at `width`: the tallest of every setting's help and every page's
// line, so the tree keeps its size as the choice moves, or `now` when that is taller still (a contrast
// warning). Measuring them all takes a few milliseconds, so the tallest is kept for one width and font.
int HelpRoom(int width, const std::wstring& now) {
    static struct {
        int width = -1;
        HFONT font = nullptr;
        int height = 0;
    } known;
    HDC dc = GetDC(w.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    if (known.width != width || known.font != g.font) {
        known = {width, g.font, 0};
        for (const Tweak& t : kTweaks)
            if (TweakShown(t))
                known.height = std::max(known.height, TextHeight(
                    dc, SettingHelp(t) + L" (" + kPages[PageOf(t)].name + L")", width));
        for (const Page& page : kPages)
            known.height = std::max(known.height, TextHeight(dc, page.about + std::wstring(kHelpHint), width));
        known.height = std::max(known.height, TextHeight(dc, kChangedAbout + std::wstring(kHelpHint), width));
        known.height = std::max(known.height, TextHeight(dc, SearchSummaryText(999, 99), width));
    }
    const int height = std::max(known.height, TextHeight(dc, now, width));
    SelectObject(dc, old);
    ReleaseDC(w.hwnd, dc);
    return height;
}

void LayoutPreferences();

// The line under the settings: the chosen setting's help and default, or what the chosen page holds.
void ShowHelp() {
    const int index = SelectedItem();
    std::wstring text;
    if (w.items.empty()) {
        text = Searching()  ? L"No setting or action matches the filter. Escape clears the filter."
               : w.changed ? L"No setting differs from its default."
                           : L"These settings have windows of their own.";
    } else if (index >= 0 && w.items[index].kind == TreeKind::Setting) {
        const Tweak& t = kTweaks[w.items[index].index];
        text = SettingHelp(t);
        if (!strncmp(t.key, "theme.", 6)) {
            const std::wstring light = PaletteLegibility(CustomPalette(false)), dark = PaletteLegibility(CustomPalette(true));
            if (!light.empty()) text += L" Contrast warning (Light): " + light + L".";
            else if (!dark.empty()) text += L" Contrast warning (Dark): " + dark + L".";
        } else if (!strncmp(t.key, "window.", 7) && g.layout != g.defaultLayout) {
            text += L" Keep as default also saves temporary layout changes.";
        }
        if (Searching()) text += std::wstring(L" (") + kPages[PageOf(t)].name + L")";
    } else if (index < 0 && Searching()) {
        int settings = 0, links = 0;
        for (const TreeItem& item : w.items) {
            if (item.kind == TreeKind::Setting) ++settings;
            else if (item.kind == TreeKind::Link) ++links;
        }
        text = SearchSummaryText(settings, links);
    } else if (index < 0 && w.changed && !Searching()) {
        text = std::wstring(kChangedAbout) + kHelpHint;
    } else {
        // The page of the chosen heading or link, else the pages chosen: one, every one (0), or a group (-1).
        int page = Searching() ? 0 : w.first == w.last ? w.first : -1;
        if (index >= 0)
            page = w.items[index].kind == TreeKind::Link ? w.items[index].index / kLinks : w.items[index].index;
        if (page >= 0) {
            text = kPages[page].about;
        } else {  // a group: the pages it holds
            for (int p = w.first; p <= w.last; ++p)
                text += (p == w.first ? L"" : p == w.last ? L" and " : L", ") + std::wstring(kPages[p].name);
            text += L".";
        }
        if (index < 0) text += kHelpHint;
    }
    SetTextIfChanged(w.help, text);
    RECT room;
    GetClientRect(w.help, &room);
    if (HDC dc = GetDC(w.help)) {  // an extra the room wasn't measured for makes room for itself
        HGDIOBJ old = SelectObject(dc, g.font);
        const bool over = TextHeight(dc, text, room.right) > room.bottom;
        SelectObject(dc, old);
        ReleaseDC(w.help, dc);
        if (over) LayoutPreferences();
    }
}

// A button that turns off while it has the keyboard would leave the window with none.
void EnableButton(HWND button, bool enabled) {
    if (!enabled && GetFocus() == button) SetFocus(w.tree);
    EnableWindow(button, enabled);
}

// The reset button names what the tree lists, so it is never confused with Reset all.
const wchar_t* ResetShownLabel() {
    if (!Searching() && !w.changed && w.first > 0) {
        if (w.first == w.last) return L"Reset &page";
        return L"Reset &group";
    }
    return L"Reset &shown";
}

void RefreshValues() {
    if (!w.hwnd || !w.tree) return;
    ThemeTrees();
    // A value put back by hand, here or from a menu, leaves Cancel nothing to undo and Apply nothing to keep.
    std::erase_if(w.before, [](const std::pair<int, double>& b) { return kTweaks[b.first].get() == b.second; });
    w.filling = true;
    bool here = false;
    for (TreeItem& item : w.items) {
        ShowItem(item);
        here = here || (item.kind == TreeKind::Setting && TweakChanged(kTweaks[item.index]));
    }
    // The page tree shows in bold where settings differ from their defaults.
    int changed[std::size(kPages)] = {};
    for (const Tweak& t : kTweaks) changed[PageOf(t)] += TweakShown(t) && TweakChanged(t);
    auto bold = [](HTREEITEM item, bool on) {
        if (item && ((TreeView_GetItemState(w.pageTree, item, TVIS_BOLD) & TVIS_BOLD) != 0) != on)
            TreeView_SetItemState(w.pageTree, item, on ? TVIS_BOLD : 0, TVIS_BOLD);
    };
    int total = 0, group = 0;
    for (int page = (int)std::size(kPages) - 1; page >= 1; --page) {  // backwards: a group's first page ends it
        total += changed[page];
        group += changed[page];
        bold(w.pageItems[page], changed[page] > 0);
        if (kPages[page].group) {
            bold(w.groupItems[page], group > 0);
            group = 0;
        }
    }
    bold(w.pageItems[0], total > 0);
    bold(w.changedItem, total > 0);
    w.filling = false;
    SetTextIfChanged(w.resetPage, ResetShownLabel());
    EnableButton(w.resetAll, total > 0);
    EnableButton(w.resetPage, here);
    EnableButton(w.apply, !w.before.empty());
    ShowHelp();
}

// Every change goes through here, so Cancel knows the value it had before this window first changed it.
void Change(int tweak, double value) {
    const bool known = std::any_of(w.before.begin(), w.before.end(), [&](const auto& b) { return b.first == tweak; });
    if (!known) w.before.push_back({tweak, kTweaks[tweak].get()});
    SetTweak(kTweaks[tweak], value);
    if (w.hwnd) RefreshValues();  // SetTweak refreshes only on a change
}

// Cancel: what this window changed goes back, latest first.
void Revert() {
    const auto before = std::move(w.before);
    w.before.clear();
    for (auto it = before.rbegin(); it != before.rend(); ++it) SetTweak(kTweaks[it->first], it->second);
}

// Reset all covers every setting, Reset page those the tree lists.
void ResetSettings(bool all) {
    std::vector<int> targets;
    if (all) {
        for (int i = 0; i < (int)std::size(kTweaks); ++i)
            if (TweakShown(kTweaks[i]) && TweakChanged(kTweaks[i])) targets.push_back(i);
    } else {
        for (const TreeItem& item : w.items)
            if (item.kind == TreeKind::Setting && TweakChanged(kTweaks[item.index])) targets.push_back(item.index);
    }
    for (int i : targets) Change(i, kTweaks[i].def);
    const int count = (int)targets.size();
    ShowMessage(count == 1 ? L"Reset 1 setting to its default."
                           : L"Reset " + std::to_wstring(count) + L" settings to their defaults.");
}

POINT ItemPoint(HTREEITEM item) {
    RECT r{};
    TreeView_GetItemRect(w.tree, item, &r, TRUE);
    POINT p{r.left, r.bottom};
    ClientToScreen(w.tree, &p);
    return p;
}

void ItemMenu(int index, POINT at);

// A number typed in place: the item shows the number alone while its edit box is open.
void EditNumber(int index) {
    TreeItem& item = w.items[index];
    TVITEMW it{};
    std::wstring number = NumberText(kTweaks[item.index].get());
    it.mask = TVIF_HANDLE | TVIF_TEXT;
    it.hItem = item.item;
    it.pszText = number.data();
    TreeView_SetItem(w.tree, &it);
    item.text = number;
    SetFocus(w.tree);
    w.editing = true;
    HWND edit = TreeView_EditLabel(w.tree, item.item);
    w.editing = false;
    if (edit) {
        SendMessageW(edit, EM_LIMITTEXT, 24, 0);
    } else {
        item.text.clear();
        ShowItem(item);
    }
}

// Double-click, Enter or F2: an on/off setting flips, a choice opens its list, a number is typed in place,
// a colour opens the colour dialog, and a link runs.
void Activate(int index) {
    if (index < 0) return;
    const TreeItem item = w.items[index];
    if (item.kind == TreeKind::Link) {
        if (LinkEnabled(LinkOf(item).command)) RunLink(LinkOf(item).command);
        return;
    }
    if (item.kind != TreeKind::Setting) return;
    const Tweak& t = kTweaks[item.index];
    if (t.type == TweakType::Bool) {
        Change(item.index, t.get() == 0);
    } else if (t.type == TweakType::Float) {
        EditNumber(index);
    } else if (t.type == TweakType::Color) {
        if (double picked; PickColor(t, picked)) Change(item.index, picked);
    } else {
        ItemMenu(index, ItemPoint(item.item));
    }
}

// A setting's menu: a choice's (or on/off's) values with the current one ticked, or the way to change it,
// then Reset to default. A link's is Open.
void ItemMenu(int index, POINT at) {
    if (index < 0 || w.items[index].kind == TreeKind::Node) return;
    const TreeItem item = w.items[index];
    constexpr int kChange = 1000, kReset = 1001;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (item.kind == TreeKind::Link) {
        AppendMenuW(menu, MF_STRING | (LinkEnabled(LinkOf(item).command) ? 0 : MF_GRAYED), kChange, L"&Open");
    } else {
        const Tweak& t = kTweaks[item.index];
        if (t.type == TweakType::Bool || t.type == TweakType::Choice) {
            for (int c = 0; c <= (int)t.max; ++c)
                AppendMenuW(menu, MF_STRING, c + 1, MenuLabel(t.choices ? t.choices[c] : kOffOn[c]).c_str());
            CheckMenuRadioItem(menu, 1, (UINT)t.max + 1, (UINT)std::clamp((int)t.get(), 0, (int)t.max) + 1, MF_BYCOMMAND);
        } else {
            AppendMenuW(menu, MF_STRING, kChange, t.type == TweakType::Float ? L"&Edit value" : L"&Choose colour...");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (TweakChanged(t) ? 0 : MF_GRAYED), kReset, L"&Reset to default");
    }
    const int command = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0,
                                            w.hwnd, nullptr);
    DestroyMenu(menu);
    if (!w.hwnd || command <= 0) return;
    if (command == kChange) {
        if (item.kind == TreeKind::Link) Activate(index);
        else if (kTweaks[item.index].type == TweakType::Float) {
            EditNumber(index);
        } else if (double picked; PickColor(kTweaks[item.index], picked)) {
            Change(item.index, picked);
        }
    } else if (command == kReset) {
        Change(item.index, kTweaks[item.index].def);
    } else {
        Change(item.index, command - 1);
    }
}

// The settings of the pages chosen, or with a filter every matching setting and page link: each page under
// its name (one page alone needs none), its settings under their headings, and its links last. A filter
// ranks settings and links together by their best match, and leaves out links in Changed settings. Changed
// settings lists only the settings that differ from their defaults (filtered too, when there is a filter)
// and no links; one reset there stays listed until the view is chosen again, so the tree doesn't shift.
void Rebuild(int keep) {
    const std::wstring query = WindowText(w.search);
    const bool searching = !query.empty();
    auto wanted = [](int i) { return TweakShown(kTweaks[i]) && (!w.changed || TweakChanged(kTweaks[i])); };
    struct Pick {
        TreeKind kind;  // Setting or Link
        int index;      // a kTweaks index, or page * kLinks + link
        int page;
    };
    std::vector<Pick> picks;
    if (searching) {
        std::vector<Pick> all;
        std::vector<std::wstring> texts;
        for (int i = 0; i < (int)std::size(kTweaks); ++i) {
            const Tweak& t = kTweaks[i];
            all.push_back({TreeKind::Setting, i, PageOf(t)});
            texts.push_back(std::wstring(t.label) + L" " + kPages[PageOf(t)].name + L" " + KeyText(t) + L" " + t.help);
        }
        for (int page = 1; page < (int)std::size(kPages) && !w.changed; ++page)
            for (int l = 0; l < kLinks; ++l)
                if (const Link& link = kPages[page].links[l]; link.label) {
                    all.push_back({TreeKind::Link, page * kLinks + l, page});
                    texts.push_back(PlainLabel(link.label) + L" " + kPages[page].name);
                }
        for (int n : RankMatches(texts, query)) {
            const Pick& pick = all[n];
            if (pick.kind == TreeKind::Setting && !wanted(pick.index)) continue;
            picks.push_back(pick);
        }
    } else {
        for (int i = 0; i < (int)std::size(kTweaks); ++i)
            if (wanted(i) && Listed(PageOf(kTweaks[i]))) picks.push_back({TreeKind::Setting, i, PageOf(kTweaks[i])});
        for (int page = 1; page < (int)std::size(kPages) && !w.changed; ++page) {
            if (!Listed(page)) continue;
            for (int l = 0; l < kLinks; ++l)
                if (kPages[page].links[l].label) picks.push_back({TreeKind::Link, page * kLinks + l, page});
        }
    }
    // Each page in turn: in their order, or filtered, the page of the best match first and each page's rows
    // best first (RankMatches' order), so Down from the filter reaches the best match.
    std::vector<int> pages, order(std::size(kPages), INT_MAX);
    for (int page = 1; page < (int)std::size(kPages) && !searching; ++page) order[page] = (int)pages.size(), pages.push_back(page);
    for (const Pick& pick : picks)
        if (searching && pick.page > 0 && order[pick.page] == INT_MAX)
            order[pick.page] = (int)pages.size(), pages.push_back(pick.page);
    std::stable_sort(picks.begin(), picks.end(),
                     [&](const Pick& a, const Pick& b) { return order[a.page] < order[b.page]; });
    w.filling = true;
    SetWindowRedraw(w.tree, FALSE);
    TreeView_DeleteAllItems(w.tree);
    w.items.clear();
    const bool onePage = !searching && w.first > 0 && w.first == w.last;
    HTREEITEM select = nullptr;
    size_t at = 0;
    for (int page : pages) {
        const size_t from = at;
        while (at < picks.size() && picks[at].page == page) ++at;
        if (from == at) continue;
        const HTREEITEM pageNode = onePage ? TVI_ROOT : InsertItem(TVI_ROOT, TreeKind::Node, page, kPages[page].name);
        HTREEITEM under = pageNode;
        const wchar_t* lastHeading = nullptr;
        for (size_t n = from; n < at; ++n) {
            const Pick& pick = picks[n];
            if (pick.kind == TreeKind::Link) {
                InsertItem(pageNode, TreeKind::Link, pick.index);
                continue;
            }
            const int i = pick.index;
            if (!searching) {
                const wchar_t* heading = HeadingOf(i);
                if (heading && heading != lastHeading) under = InsertItem(pageNode, TreeKind::Node, page, heading);
                lastHeading = heading;
            }
            const HTREEITEM item = InsertItem(under, TreeKind::Setting, i);
            if (i == keep) select = item;
        }
    }
    for (const TreeItem& item : w.items)
        if (item.kind == TreeKind::Node) TreeView_Expand(w.tree, item.item, TVE_EXPAND);
    SetWindowRedraw(w.tree, TRUE);
    if (select) TreeView_SelectItem(w.tree, select);
    if (!w.items.empty()) TreeView_EnsureVisible(w.tree, select ? select : w.items[0].item);
    w.filling = false;
    InvalidateRect(w.tree, nullptr, TRUE);
    const wchar_t* name = w.changed                         ? L"Changed settings"
                          : !query.empty() || w.first == 0 ? kPages[0].name
                          : w.first == w.last              ? kPages[w.first].name
                                                           : kPages[w.first].group;
    SetTextIfChanged(w.hwnd, std::wstring(L"Preferences: ") + name);
    RefreshValues();
}

void SelectPage(HTREEITEM item) {
    w.filling = true;
    TreeView_SelectItem(w.pageTree, item);
    w.filling = false;
}

void FillPages() {
    auto insert = [](HTREEITEM parent, const wchar_t* text, LPARAM param) {
        TVINSERTSTRUCTW ins{};
        ins.hParent = parent;
        ins.hInsertAfter = TVI_LAST;
        ins.item.mask = TVIF_TEXT | TVIF_PARAM;
        ins.item.pszText = const_cast<wchar_t*>(text);
        ins.item.lParam = param;
        return TreeView_InsertItem(w.pageTree, &ins);
    };
    HTREEITEM group = TVI_ROOT;
    for (int page = 1; page < (int)std::size(kPages); ++page) {
        if (kPages[page].group) group = w.groupItems[page] = insert(TVI_ROOT, kPages[page].group, kGroupParam + page);
        w.pageItems[page] = insert(group, kPages[page].name, page);
    }
    w.pageItems[0] = insert(TVI_ROOT, kPages[0].name, 0);  // All settings, last, as the tree's widest view
    w.changedItem = insert(TVI_ROOT, L"Changed settings", kChangedParam);
    for (HTREEITEM item : w.groupItems)
        if (item) TreeView_Expand(w.pageTree, item, TVE_EXPAND);
}

void LayoutPreferences() {
    if (!w.hwnd || !w.tree) return;
    RECT rc;
    GetClientRect(w.hwnd, &rc);
    const int pad = S(8), gap = S(6), buttonW = S(84), resetW = S(90), buttonH = S(26), fieldH = S(24);
    const int navW = std::clamp((int)rc.right / 4, S(164), S(230)), by = rc.bottom - pad - buttonH;
    MoveWindow(w.pageTree, pad, pad, navW, std::max(S(60), (int)rc.bottom - 2 * pad), TRUE);
    const int x = pad + navW + pad, width = std::max(S(120), (int)rc.right - x - pad);
    HDC dc = GetDC(w.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    SIZE label{};
    GetTextExtentPoint32W(dc, L"Filter:", 7, &label);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(w.hwnd, dc);
    const int labelW = (int)label.cx + S(2);
    MoveWindow(w.filterLabel, x, pad + (fieldH - (int)tm.tmHeight) / 2, labelW, tm.tmHeight, TRUE);
    MoveWindow(w.search, x + labelW + gap, pad, width - labelW - gap, fieldH, TRUE);
    // At most eight lines of help, so a large font still leaves the tree room.
    const int helpH = std::min(HelpRoom(width, WindowText(w.help)), (int)tm.tmHeight * 8);
    const int helpY = by - pad - helpH, treeY = pad + fieldH + pad;
    MoveWindow(w.tree, x, treeY, width, std::max(S(60), helpY - gap - treeY), TRUE);
    MoveWindow(w.help, x, helpY, width, helpH, TRUE);
    MoveWindow(w.resetAll, x, by, resetW, buttonH, TRUE);
    MoveWindow(w.resetPage, x + resetW + gap, by, resetW, buttonH, TRUE);
    int bx = rc.right - pad - buttonW;
    for (HWND button : {w.apply, w.close, w.ok}) {
        MoveWindow(button, bx, by, buttonW, buttonH, TRUE);
        bx -= buttonW + gap;
    }
}

void OpenOn(const Tweak* wanted) {
    int keep = SelectedTweak();
    if (wanted) {  // on the setting's own page, with no filter hiding it
        keep = (int)(wanted - kTweaks);
        w.filling = true;
        SetWindowTextW(w.search, L"");
        w.filling = false;
        w.first = w.last = PageOf(*wanted);
        w.changed = false;
        SelectPage(w.pageItems[w.first]);
    }
    Rebuild(keep);
    ShowWindow(w.hwnd, SW_SHOW);
    FocusPlayerView(w.hwnd);
    SetFocus(wanted && SelectedTweak() == keep ? w.tree : w.pageTree);
}

// From the filter (Down or Enter) or the page tree (Enter) to the settings, on the first matching setting
// rather than its page when none is chosen yet.
// (The choice is made before the tree has the keys: taking them, a tree with none chooses its first row.)
void EnterTree() {
    if (!TreeView_GetSelection(w.tree))
        for (const TreeItem& item : w.items)
            if (item.kind != TreeKind::Node) {
                TreeView_SelectItem(w.tree, item.item);
                TreeView_EnsureVisible(w.tree, item.item);
                break;
            }
    SetFocus(w.tree);
}

// The filter's own keys: Down goes to the settings, and Escape clears a filter before it can cancel the
// window, as on Linux. The edit box doesn't ask for Escape, so it says it wants it while there is text.
// (The text's length is asked only for those keys: asking sends this window a message of its own.)
LRESULT CALLBACK FilterKeys(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_GETDLGCODE: {
            const MSG* m = reinterpret_cast<const MSG*>(lp);
            const LRESULT code = DefSubclassProc(h, msg, wp, lp);
            const bool escape = m && m->message == WM_KEYDOWN && m->wParam == VK_ESCAPE;
            return escape && GetWindowTextLengthW(h) > 0 ? code | DLGC_WANTALLKEYS : code;
        }
        case WM_KEYDOWN:
            if (wp == VK_DOWN) return EnterTree(), 0;
            if (wp == VK_ESCAPE && GetWindowTextLengthW(h) > 0) return SetWindowTextW(h, L""), 0;
            break;
        case WM_CHAR:
            if (wp == 0x1B) return 0;  // the Escape above, which the edit box would beep at
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(h, FilterKeys, 0);
            break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

LRESULT OnNotify(const NMHDR* hdr, LPARAM lp) {
    if (hdr->hwndFrom == w.pageTree) {
        if (hdr->code == TVN_SELCHANGEDW && !w.filling) {
            const LPARAM param = reinterpret_cast<const NMTREEVIEWW*>(lp)->itemNew.lParam;
            w.changed = param == kChangedParam;
            if (w.changed) {
                w.first = w.last = 0;
            } else if (param >= kGroupParam) {
                w.first = (int)(param - kGroupParam);
                w.last = GroupEnd(w.first);
            } else {
                w.first = w.last = (int)param;
            }
            w.filling = true;  // choosing a page ends the filter
            SetWindowTextW(w.search, L"");
            w.filling = false;
            Rebuild(SelectedTweak());
        }
        return 0;
    }
    if (hdr->hwndFrom != w.tree) return 0;
    switch (hdr->code) {
        case TVN_SELCHANGEDW:
            if (!w.filling) ShowHelp();
            return 0;
        case NM_CLICK: {  // a click on a check box flips it; the tree has no check boxes of its own
            const DWORD pos = GetMessagePos();
            TVHITTESTINFO hit{{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)}};
            ScreenToClient(w.tree, &hit.pt);
            const int index = ItemIndex(TreeView_HitTest(w.tree, &hit));
            if (index < 0 || !(hit.flags & TVHT_ONITEMSTATEICON) || w.items[index].kind != TreeKind::Setting)
                return 0;
            TreeView_SelectItem(w.tree, w.items[index].item);
            Activate(index);
            return TRUE;
        }
        case NM_DBLCLK: {
            const DWORD pos = GetMessagePos();
            TVHITTESTINFO hit{{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)}};
            ScreenToClient(w.tree, &hit.pt);
            const int index = ItemIndex(TreeView_HitTest(w.tree, &hit));
            if (index < 0 || !(hit.flags & TVHT_ONITEM) || w.items[index].kind == TreeKind::Node) return 0;
            Activate(index);
            return TRUE;
        }
        case TVN_KEYDOWN: {
            const int index = SelectedItem();
            switch (reinterpret_cast<const NMTVKEYDOWN*>(lp)->wVKey) {
                case VK_SPACE: Activate(index); return TRUE;  // TRUE: not an incremental search
                case VK_F2: Activate(index); return 0;
                case VK_DELETE:
                    if (index >= 0 && w.items[index].kind == TreeKind::Setting)
                        Change(w.items[index].index, kTweaks[w.items[index].index].def);
                    return 0;
            }
            return 0;
        }
        case TVN_BEGINLABELEDITW:  // only EditNumber's, never a slow second click on the item
            return !w.editing;
        case TVN_ENDLABELEDITW: {
            // The tree is still taking its edit box down, so the value is set, and the item's
            // "Label : value" put back, once it has gone.
            // The setting goes along with its row: a click on the page tree ends the edit and rebuilds the
            // tree before the message arrives, when that row may be another setting's.
            const auto* di = reinterpret_cast<const NMTVDISPINFOW*>(lp);
            const int index = ItemIndex(di->item.hItem);
            const int tweak = index >= 0 && w.items[index].kind == TreeKind::Setting ? w.items[index].index : -1;
            w.typed = std::nullopt;
            if (tweak >= 0 && di->item.pszText) {
                wchar_t* end = nullptr;
                const double v = wcstod(di->item.pszText, &end);
                if (end != di->item.pszText) w.typed = v;  // text that is no number changes nothing
            }
            PostMessageW(w.hwnd, kMsgRetext, (WPARAM)index, (LPARAM)tweak);
            return FALSE;
        }
        case NM_CUSTOMDRAW: {  // a link that can't run now is faint
            auto* cd = reinterpret_cast<NMTVCUSTOMDRAW*>(lp);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                const size_t i = (size_t)cd->nmcd.lItemlParam;
                if (i < w.items.size() && (w.items[i].state & 8) && !(cd->nmcd.uItemState & CDIS_SELECTED))
                    cd->clrText = Ref(P().faint);
            }
            return CDRF_DODEFAULT;
        }
    }
    return 0;
}

LRESULT CALLBACK PreferencesProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            w.hwnd = h;
            auto make = [&](DWORD ex, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h, (HMENU)(INT_PTR)id,
                                         g.inst, nullptr);
                SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
                return c;
            };
            // Created in tab order: pages, filter, settings, then the buttons.
            w.pageTree = make(WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"Pages",
                              TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | WS_TABSTOP,
                              kIdPageTree);
            w.filterLabel = make(0, WC_STATICW, L"&Filter:", SS_LEFT, 0);
            w.search = make(WS_EX_CLIENTEDGE, WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, kIdFilter);
            SendMessageW(w.search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Settings and actions");
            SetWindowTheme(w.search, g.dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
            SetWindowSubclass(w.search, FilterKeys, 0, 0);
            w.tree = make(WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"Settings",
                          TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS | TVS_EDITLABELS | WS_TABSTOP, kIdTree);
            for (HWND tree : {w.pageTree, w.tree})
                TreeView_SetExtendedStyle(tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
            w.help = make(0, WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, kIdHelp);
            w.resetAll = make(0, WC_BUTTONW, L"Reset &all", BS_PUSHBUTTON | WS_TABSTOP, kIdResetAll);
            w.resetPage = make(0, WC_BUTTONW, L"Reset &page", BS_PUSHBUTTON | WS_TABSTOP, kIdResetPage);
            w.ok = make(0, WC_BUTTONW, L"OK", BS_PUSHBUTTON | WS_TABSTOP, kIdOk);
            w.close = make(0, WC_BUTTONW, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL);
            w.apply = make(0, WC_BUTTONW, L"&Apply", BS_PUSHBUTTON | WS_TABSTOP, kIdApply);
            for (HWND c : {w.resetAll, w.resetPage, w.ok, w.close, w.apply}) ApplyControlTheme(c, g.dark);
            ApplyWindowTheme(h, P());
            ThemeTrees();  // before any item, so the check boxes count in the rows' height
            FillPages();
            SelectPage(w.pageItems[0]);
            LayoutPreferences();
            SetTimer(h, 1, 250, nullptr);  // a link's state can change while this modeless window stays open
            return 0;
        }
        case WM_TIMER:
            w.filling = true;
            for (TreeItem& item : w.items)
                if (item.kind == TreeKind::Link) ShowItem(item);
            w.filling = false;
            return 0;
        case WM_SIZE:
            LayoutPreferences();
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(660), S(440)};
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) RefreshValues();
            break;
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, g.surfaceBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
            return SurfaceControlColor((HDC)wp, (HWND)lp == w.help ? SubColor() : TextColor());
        case WM_CTLCOLOREDIT:
            return FieldControlColor((HDC)wp);
        case WM_NOTIFY:
            return OnNotify(reinterpret_cast<const NMHDR*>(lp), lp);
        case WM_CONTEXTMENU: {
            if ((HWND)wp != w.tree) break;
            POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int index = SelectedItem();
            if (at.x == -1 && at.y == -1) {  // Shift+F10 or the menu key: the chosen setting's
                if (index >= 0) at = ItemPoint(w.items[index].item);
            } else {
                TVHITTESTINFO hit{at};
                ScreenToClient(w.tree, &hit.pt);
                index = ItemIndex(TreeView_HitTest(w.tree, &hit));
                if (index >= 0) TreeView_SelectItem(w.tree, w.items[index].item);
            }
            ItemMenu(index, at);
            return 0;
        }
        case kMsgRetext: {  // after a number was typed in place: clamped to its range, as a typed value is
            const size_t index = (size_t)wp;
            const int tweak = (int)lp;
            if (w.typed && tweak >= 0 && tweak < (int)std::size(kTweaks)) Change(tweak, *w.typed);
            // A rebuilt tree has given every row its "Label : value" already.
            if (index < w.items.size() && w.items[index].kind == TreeKind::Setting && w.items[index].index == tweak) {
                w.items[index].text.clear();
                ShowItem(w.items[index]);
            }
            w.typed = std::nullopt;
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp), code = HIWORD(wp);
            if (id == kIdFilter && code == EN_CHANGE && !w.filling) {
                // A filter covers every page, so the page tree says so.
                if (Searching() && w.first != 0) {
                    w.first = w.last = 0;
                    SelectPage(w.pageItems[0]);
                }
                Rebuild(SelectedTweak());
            } else if (id == IDOK) {  // Enter from the dialog keys: change the chosen setting, or go to the settings
                HWND focus = GetFocus();
                if (GetKeyState(VK_CONTROL) < 0) {  // Ctrl+Enter is OK, wherever the keys are
                    w.before.clear();
                    DestroyWindow(h);
                } else if (focus == w.tree) Activate(SelectedItem());
                else if (focus == w.search || focus == w.pageTree) EnterTree();
                else if (focus && GetParent(focus) == h && GetDlgCtrlID(focus) != kIdTree) SendMessageW(focus, BM_CLICK, 0, 0);
            } else if (code == BN_CLICKED || id == IDCANCEL) {
                switch (id) {
                    case kIdResetAll: ResetSettings(true); break;
                    case kIdResetPage: ResetSettings(false); break;
                    case kIdApply:
                        w.before.clear();
                        RefreshValues();
                        break;
                    case kIdOk:
                        w.before.clear();
                        DestroyWindow(h);
                        break;
                    case IDCANCEL:
                        Revert();
                        DestroyWindow(h);
                        break;
                }
            }
            return 0;
        }
        case WM_CLOSE:
            Revert();
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:  // the trees empty as they go, which must not read as a page or setting chosen
            w.filling = true;
            break;
        case WM_NCDESTROY:
            if (w.checks) ImageList_Destroy(w.checks);
            w = PreferencesWindow{};
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

std::span<const Tweak> Tweaks() { return kTweaks; }

bool TweakShown(const Tweak& t) {
    if (!discord::Available() && (!strcmp(t.key, "scrobbling.discord") || !strcmp(t.key, "scrobbling.discord_upload")))
        return false;  // no application id yet
    // The Reverb amount slider already covers the menu's presets; a second row for them only repeats it.
    if (!strcmp(t.key, "effects.reverb_mix_choice")) return false;
    if (!kExtraThemes && (!strcmp(t.key, "view.live_fountain") || !strcmp(t.key, "view.robotic_sounds"))) return false;
    // The fountain, Apollo and foobar rows only draw in themes this build leaves out.
    const char* themeOnly[] = {"view.wave_style", "view.wave_moving", "view.wave_deltarune_colors",
                               "view.wave_glow", "view.wave_black", "view.foobar_view"};
    if (!kExtraThemes)
        for (const char* key : themeOnly)
            if (!strcmp(t.key, key)) return false;
    return true;
}

const Tweak* FindTweak(std::string_view key) {
    for (const Tweak& t : kTweaks)
        if (key == t.key) return &t;
    return nullptr;
}

const wchar_t* TweakPage(const Tweak& t) { return kPages[PageOf(t)].name; }

// Floats are saved with two decimals, so anything closer than that is the default.
bool TweakChanged(const Tweak& t) { return std::fabs(t.get() - t.def) > 0.004; }

std::wstring TweakText(const Tweak& t, double value) {
    if (t.type == TweakType::Color) {
        if (value < 0) return L"theme colour";
        wchar_t text[16];
        swprintf_s(text, L"#%06X", (unsigned)std::clamp((int)std::lround(value), 0, 0xFFFFFF));
        return text;
    }
    if (t.type == TweakType::Float) {
        wchar_t text[48];
        if (!t.unit) swprintf_s(text, L"%.2f", value);
        else if (t.unit[0] == L' ') swprintf_s(text, L"%.2f%ls", value, t.unit);
        else swprintf_s(text, L"%.2f %ls", value, t.unit);
        return text;
    }
    int i = std::clamp((int)value, 0, (int)t.max);
    return t.choices ? t.choices[i] : kOffOn[i];
}

// Reads each tweak as LoadPreferences always has: an integer is clamped into range, anything not a
// finite number keeps the default.
//
// Rows whose value another record owns are skipped: the window.* rows are the [Layout] Parts string
// (LoadMainLayout), the library size rows are the approved defaults in [Library], and the Apollo
// and foobar2000 rows read and write their feature's own keys. Loading them as plain single keys
// would split one record in two. Seek bar, Seek bar shows and Waveform reflection are two keys each
// (SeekBarKeys).
static bool TweakHasOwnIniRow(const Tweak& t) {
    const char* owned[] = {"library.cover_size", "library.browser_height", "view.apollo_analyzer",
                           "view.apollo_scope", "view.apollo_rebar", "view.apollo_opacity", "view.foobar_view",
                           "view.seek_bar", "view.seek_shows", "view.wave_reflection", "view.wave_style",
                           "view.wave_moving", "view.wave_deltarune_colors", "view.wave_glow", "view.wave_black"};
    if (!strncmp(t.key, "window.", 7) && strcmp(t.key, "window.layout_bar") != 0 && strcmp(t.key, "window.quick_bar") != 0)
        return false;
    for (const char* key : owned)
        if (!strcmp(t.key, key)) return false;
    return true;
}
// Loaded/last-saved baseline for diff-aware SaveTweaks(): untouched keys are never rewritten to
// settings.ini, so external edits and keys owned by other builds (e.g. Full vs. Lite) stay intact.
static struct {
    std::wstring path;
    bool valid = false;
    bool waveform = true;
    int seekStyle = kSeekWaveform;
    bool liveWaveform = false;
    bool fullLiveWaveform = true;
    bool waveReflection = true;
    bool waveFullHeight = true;
    std::vector<double> values;
} s_tweakBaseline;

static bool SameTweakValue(const Tweak& t, double a, double b) {
    if (t.type == TweakType::Float) return std::fabs(a - b) < 1e-4;
    return a == b;
}

static void WriteTweakRow(const Tweak& t, double v) {
    if (t.type == TweakType::Color) {
        if (v < 0) IniDelete(t.section, t.iniKey);
        else {
            wchar_t hex[16];
            swprintf_s(hex, L"#%06X", (unsigned)std::clamp((int)std::lround(v), 0, 0xFFFFFF));
            IniWrite(t.section, t.iniKey, hex);
        }
        return;
    }
    IniWrite(t.section, t.iniKey, t.type == TweakType::Float ? F2S((float)v) : std::to_wstring((int)v));
}

// The [Window] keys behind Seek bar, Seek bar shows and Waveform reflection, read and written as
// they always were; WaveFullHeight is new beside WaveReflection.
static void SeekBarKeys(bool save, bool force = true) {
    struct Key { const wchar_t* name; int def; int* number; bool* flag; int* baseNum; bool* baseFlag; };
    const Key keys[] = {
        {L"Waveform", 1, nullptr, &g.waveform, nullptr, &s_tweakBaseline.waveform},
        {L"SeekStyle", kSeekWaveform, &g.seekStyle, nullptr, &s_tweakBaseline.seekStyle, nullptr},
        {L"LiveWaveform", 0, nullptr, &g.liveWaveform, nullptr, &s_tweakBaseline.liveWaveform},
        {L"FullLiveWaveform", 1, nullptr, &g.fullLiveWaveform, nullptr, &s_tweakBaseline.fullLiveWaveform},
        {L"WaveReflection", 1, nullptr, &g.waveReflection, nullptr, &s_tweakBaseline.waveReflection},
        {L"WaveFullHeight", 1, nullptr, &g.waveFullHeight, nullptr, &s_tweakBaseline.waveFullHeight},
    };
    for (const Key& k : keys) {
        if (save) {
            if (k.number) {
                if (force || *k.number != *k.baseNum) {
                    *k.baseNum = *k.number;
                    IniWrite(L"Window", k.name, std::to_wstring(*k.number));
                }
            } else {
                if (force || *k.flag != *k.baseFlag) {
                    *k.baseFlag = *k.flag;
                    IniWrite(L"Window", k.name, std::to_wstring((int)*k.flag));
                }
            }
        } else if (k.number) {
            *k.number = std::clamp(IniInt(L"Window", k.name, k.def), 0, kSeekStyles - 1);
            *k.baseNum = *k.number;
        } else {
            *k.flag = IniInt(L"Window", k.name, k.def) != 0;
            *k.baseFlag = *k.flag;
        }
    }
}

// Writes only what this tweak owns, not every registry row as a full SavePreferences does.
static void PersistTweak(const Tweak& t) {
    if (t.flags & kTweakOutside) return;
    // Layout saves through ApplyMainLayout. Cover size and browser height wait for review. Their
    // apply paths (ApplyMainLayout / LibViewSetCoverSize) already refresh the window.
    if (!strncmp(t.key, "window.", 7) && strcmp(t.key, "window.layout_bar") != 0 && strcmp(t.key, "window.quick_bar") != 0)
        return;
    if (!strcmp(t.key, "library.cover_size") || !strcmp(t.key, "library.browser_height")) return;
    // Apollo and foobar2000 rows write their own sections inside put/apply.
    if (!strncmp(t.key, "view.apollo_", 12) || !strcmp(t.key, "view.foobar_view")) return;
    if (!strcmp(t.key, "view.seek_bar") || !strcmp(t.key, "view.seek_shows") ||
        !strcmp(t.key, "view.wave_reflection")) {
        SeekBarKeys(true, true);
        return;
    }
    if (!TweakHasOwnIniRow(t)) return;
    // Speed and tempo are written by their own setters (SetSpeed/SetTempo) as the rate, not the
    // row's index; the reverb-mix preset is a session rate and never reaches the file.
    if (t.flags & kTweakLegacyLoad && (!strcmp(t.key, "playback.speed") || !strcmp(t.key, "playback.tempo") ||
                                       !strcmp(t.key, "effects.reverb_mix_choice")))
        return;
    const double v = t.get();
    WriteTweakRow(t, v);
    if (s_tweakBaseline.valid && s_tweakBaseline.path == g.iniPath) {
        const ptrdiff_t idx = &t - kTweaks;
        if (idx >= 0 && (size_t)idx < s_tweakBaseline.values.size()) s_tweakBaseline.values[(size_t)idx] = v;
    }
}

void SetTweak(const Tweak& t, double value) {
    if (!std::isfinite(value)) return;
    value = std::clamp(value, (double)t.min, (double)t.max);
    if (t.type != TweakType::Float) value = std::round(value);
    if (value == t.get()) return;
    if (t.flags & kTweakRadio || t.command) {
        OnCommand(t.flags & kTweakRadio ? t.command + (int)value : t.command, 0, nullptr);
        // Menu-backed tweaks schedule a full save; flush so SetTweak stays synchronous for tests.
        FlushPendingPreferences();
    } else {
        t.put(value);
        if (t.apply) t.apply();
        PersistTweak(t);
    }
    if (w.hwnd) RefreshValues();
}

static bool ParseHexColor(const std::wstring& s, Rgb& out) {
    if (s.empty()) return false;
    const wchar_t* p = s[0] == L'#' ? s.c_str() + 1 : s.c_str();
    if (wcslen(p) != 6) return false;
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end) return false;
    out = (Rgb)(v & 0xFFFFFFu);
    return true;
}

void SnapshotTweakBaseline() {
    s_tweakBaseline.path = g.iniPath;
    s_tweakBaseline.valid = true;
    s_tweakBaseline.waveform = g.waveform;
    s_tweakBaseline.seekStyle = g.seekStyle;
    s_tweakBaseline.liveWaveform = g.liveWaveform;
    s_tweakBaseline.fullLiveWaveform = g.fullLiveWaveform;
    s_tweakBaseline.waveReflection = g.waveReflection;
    s_tweakBaseline.waveFullHeight = g.waveFullHeight;
    s_tweakBaseline.values.resize(std::size(kTweaks));
    for (size_t i = 0; i < std::size(kTweaks); ++i) s_tweakBaseline.values[i] = kTweaks[i].get();
}

void LoadTweaks() {
    SeekBarKeys(false);
    for (const Tweak& t : kTweaks) {
        if (t.flags & (kTweakLegacyLoad | kTweakOutside)) continue;
        if (!TweakHasOwnIniRow(t)) continue;
        if (t.type == TweakType::Color) {
            Rgb c = 0;
            t.put(ParseHexColor(IniRead(t.section, t.iniKey, L""), c) ? (double)c : -1.0);
            continue;
        }
        double v = t.type == TweakType::Float ? IniFloat(t.section, t.iniKey, t.def)
                                              : (double)IniInt(t.section, t.iniKey, (int)t.def);
        if (!std::isfinite(v)) v = t.def;
        if (t.type == TweakType::Bool) v = v != 0;
        t.put(std::clamp(v, (double)t.min, (double)t.max));
    }
    SnapshotTweakBaseline();
}

void SaveTweaks() {
    const bool force = !s_tweakBaseline.valid || s_tweakBaseline.path != g.iniPath ||
                       s_tweakBaseline.values.size() != std::size(kTweaks);
    if (force) {
        s_tweakBaseline.path = g.iniPath;
        s_tweakBaseline.valid = true;
        s_tweakBaseline.values.resize(std::size(kTweaks));
    }
    SeekBarKeys(true, force);
    for (size_t i = 0; i < std::size(kTweaks); ++i) {
        const Tweak& t = kTweaks[i];
        if (t.flags & kTweakOutside) continue;
        // The layout, library-size, Apollo and foobar2000 rows are written by the record their
        // feature owns (SaveMainLayout, SaveBrowserSettings, SaveApollo, the Album List combo), not
        // as one key per row, so a profile never has two copies to reconcile.
        if (!TweakHasOwnIniRow(t)) continue;
        // Speed and tempo are written by their setters as the rate, and the reverb-mix preset is a
        // session rate that names the menu's own choice: none of them has a row value to write here.
        if (t.flags & kTweakLegacyLoad && (!strcmp(t.key, "playback.speed") || !strcmp(t.key, "playback.tempo") ||
                                           !strcmp(t.key, "effects.reverb_mix_choice")))
            continue;
        const double v = t.get();
        if (!force && SameTweakValue(t, v, s_tweakBaseline.values[i])) continue;
        s_tweakBaseline.values[i] = v;
        WriteTweakRow(t, v);
    }
}

bool PreferencesDialogMessage(MSG* msg) {
    if (!w.hwnd) return false;
    // Ctrl+F belongs to the window's filter, not the main search behind it.
    if ((msg->hwnd == w.hwnd || IsChild(w.hwnd, msg->hwnd)) && msg->message == WM_KEYDOWN && msg->wParam == 'F' &&
        GetKeyState(VK_CONTROL) < 0) {
        SetFocus(w.search);
        SendMessageW(w.search, EM_SETSEL, 0, -1);
        return true;
    }
    return IsDialogMessageW(w.hwnd, msg);
}

std::vector<PreferenceLink> PreferenceLinks() {
    std::vector<PreferenceLink> links;
    for (const Page& page : kPages)
        for (const Link& link : page.links)
            if (link.label && (link.command != IDM_RG_CANCEL || (g.rgRunning && !g.rgAuto)))
                links.push_back({link.command, link.label, page.name});
    return links;
}

void ShowPreferences(const char* key) {
    if (!w.hwnd) {
        RegisterAppClass(L"CordinalPreferences", PreferencesProc);
        OpenPlayerView(L"CordinalPreferences", L"Preferences", 760, 560);
        if (!w.hwnd) return;
    }
    OpenOn(key ? FindTweak(key) : nullptr);
}

}  // namespace app
