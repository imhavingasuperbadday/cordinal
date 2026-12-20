// Preferences on Linux (File > Preferences, Ctrl+,), as the Windows build's Tweaks registry and window
// (app_tweaks.cpp) for the settings this build has: a page per area plus All settings, one filter over
// the settings and linked actions, and each setting with its help, range, default and reset. A change
// applies at once through the same function its menu item uses, and is saved. The command palette lists
// these settings too.
#include "panels_internal.h"

#include "coverupload.h"
#include "discord.h"
#include "listenbrainz.h"
#include "metadata_fetch.h"
#include "musicbrainz.h"
#include "search_online_ui.h"
#include "textcase.h"
#include "waybar.h"

#include <array>
#include <climits>
#include <cstring>
#include <cwctype>

namespace lx::panel {
namespace {

// The Windows build's Preferences (app_tweaks.cpp) for the settings this build has: a page per area
// plus All settings, one search across them, and each setting with its help, its default and a reset.
// A change applies at once through the same function its menu item uses, and is saved.
enum class PrefType { Bool, Float, Choice };
struct Pref {
    const char* key;  // in settings.ini; permanent, as renaming one would orphan saved values
    const char* page;
    const char* label;
    const char* help;
    PrefType type;
    float min, max, def, step;
    double (*get)();
    void (*set)(double);
    const char* const* choices = nullptr;
    const char* unit = nullptr;
};

const char* const kRgModes[] = {"Album", "Track", "By playback order"};
const char* const kOffOn[] = {"Off", "On"};
const char* const kDiscordNames[] = {"Off", "Song", "Album"};
const char* const kLightweightShowsNames[] = {"Nothing (the tray icon)", "Mini player", "Compact window"};
const char* const kLightweightNumpadNames[] = {"Off", "With Num Lock off", "Always"};
const char* const kLoopNames[] = {"Ignore loop points", "Play the loop once, then fade", "Play the loop twice, then fade",
                                  "Play the loop three times, then fade"};
const char* const kReverbNames[] = {"Off", "Room", "Hall", "Plate"};
const char* const kCoverFadeNames[] = {"Off", "Black and white JPEG", "Colour JPEG"};  // coverfade::Style
const char* const kSavingNames[] = {"Ask before saving", "Save automatically", "Manual only (don't ask)"};
const char* const kNewMusicNames[] = {"Add automatically", "Review in Inbox"};
const char* const kBandWaveSizes[] = {"Use layout size", "Slim (26 px)", "Medium (44 px)", "Tall (72 px)",
                                    "Extra tall (108 px)", "Largest (144 px)"};
static_assert(std::size(kBandWaveSizes) == std::size(ui::kBandWaveHeights));
// The seek bar's look: a plain progress bar first, then the SeekStyle values (peaks.h) one up.
const char* const kSeekBarNames[] = {"Progress bar", "Waveform", "Moodbar", "Mood waveform"};
// Waveform reflection's shapes. Mirrored is wave_reflection on; with it off, wave_full_height (default on)
// picks Full height over Upper half, so settings from before the choice open in Full height.
const char* const kWaveShapeNames[] = {"Upper half", "Mirrored", "Full height"};
const char* const kSeekShowsNames[] = {"Whole song", "Live audio", "Live audio with progress"};
const char* const kMoodColorNames[] = {"Theme", "Vivid", "Spectrum", "Warm", "Cool", "Colour-blind friendly",
                                       "Single colour", "Black", "White"};
const char* const kMoodWaveColorNames[] = {"Same as moodbar", "Theme", "Vivid", "Spectrum", "Warm", "Cool",
                                           "Colour-blind friendly", "Single colour", "Black", "White"};
const char* const kWaveColorNames[] = {"Theme", "Red", "Orange", "Yellow", "Green", "Teal", "Blue", "Purple", "Pink",
                                       "Grey", "Black", "White"};
const char* const kWaveRestNames[] = {"Theme grey", "Faded waveform colour"};
const char* const kAlbumColourNames[] = {"Off", "Player background", "Whole interface"};
const char* const kAlbumStrengthNames[] = {"Subtle", "Normal", "Strong", "Bold"};
const char* const kTrackFeelStrengthNames[] = {"Subtle", "Normal", "Rich"};
static_assert(std::size(kAlbumColourNames) == (size_t)AlbumColours::Interface + 1 &&
              std::size(kAlbumStrengthNames) == kAlbumStrengths &&
              std::size(kTrackFeelStrengthNames) == atmosphere::kStrengthChoices);
static_assert(std::size(kSeekBarNames) == kSeekStyles + 1 && std::size(kMoodColorNames) == kMoodColorSchemes &&
              std::size(kMoodWaveColorNames) == kMoodColorSchemes + 1 &&
              std::size(kWaveColorNames) == kWaveColorChoices && std::size(kWaveRestNames) == kWaveRestChoices);
const char* const kBitcrushBitNames[] = {"2 bits", "3 bits", "4 bits", "5 bits", "6 bits", "7 bits", "8 bits",
                                         "9 bits", "10 bits", "11 bits", "12 bits", "13 bits", "14 bits", "15 bits",
                                         "16 bits"};
const char* const kBitcrushRateNames[] = {"2 kHz", "4 kHz", "6 kHz", "8 kHz", "11 kHz", "16 kHz", "22 kHz", "32 kHz",
                                          "48 kHz"};
static_assert(std::size(kBitcrushBitNames) == kBitcrushMaxBits - kBitcrushMinBits + 1 &&
              std::size(kBitcrushRateNames) == std::size(kBitcrushRates));
const char* const kUndoNames[] = {"1 day", "3 days", "1 week", "7 weeks"};
const char* const kCrossfadeNames[] = {"Off", "1 second", "2 seconds", "3 seconds", "5 seconds", "8 seconds"};
const char* const kVolumeCurveNames[] = {"Natural", "Linear", "Cubic", "Decibels (60 dB range)"};
static_assert(std::size(kCrossfadeNames) == std::size(kCrossfadeSeconds) && std::size(kVolumeCurveNames) == kVolumeCurves);
const char* const kCoverSourceNames[] = {"Deezer", "iTunes", "MusicBrainz"};
const char* const kCoverSaveNames[] = {"Save as cover.jpg in the album folder", "Embed in the files' tags",
                                      "Show in cordinal only"};
const char* const kSearchSaveNames[] = {"Preview until saved", "Play and save automatically"};
const char* const kMenuNames[] = {"Full", "Essentials"};  // Settings::essentialMenus
static_assert(std::size(kCoverSourceNames) == online::kCoverSources);
static_assert(std::size(kReverbNames) == (size_t)ReverbPreset::Count);

Settings& Cfg() { return g.settings; }
void Saved() {
    SaveSettings();
    g.redraw = true;
}

const Pref kPrefs[] = {
    {"resume_on", "Playback", "Resume where you left off",
     "When cordinal starts, offer to continue the track that was playing when it closed.", PrefType::Bool,
     0, 1, 1, 1, [] { return (double)Cfg().resumeOn; }, [](double v) { SetResumeOn(v != 0); }},
    {"resume_in_song", "Playback", "Reopen in the last song",
     "Cordinal starts with the last track loaded and paused at the point it stopped, instead of waiting for Continue.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().resumeInSong; },
     [](double v) { Cfg().resumeInSong = v != 0; ReopenLastTrack(); Saved(); }},
    {"resume_play", "Playback", "Start it playing on open",
     "The track reopened from the last session starts playing as soon as cordinal opens, instead of waiting paused.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().resumePlay; },
     [](double v) { Cfg().resumePlay = v != 0; ReopenLastTrack(); Saved(); }},
    {"crossfade", "Playback", "Crossfade between tracks",
     "When one track runs into the next on its own, the end of the first fades out as the next fades in. "
     "A track you start yourself, a radio stream and a section loop still change at once.",
     PrefType::Choice, 0, (float)std::size(kCrossfadeNames) - 1, 0, 1, [] { return (double)Cfg().crossfade; },
     [](double v) { Cfg().crossfade = (int)v; ApplyEffects(); RefreshNext(); Saved(); }, kCrossfadeNames},
    {"crossfade_albums", "Playback", "Crossfade within an album",
     "Off keeps the tracks of one album gapless, so live and continuous albums flow as recorded; the crossfade "
     "then only joins different albums.", PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().crossfadeAlbums; },
     [](double v) { Cfg().crossfadeAlbums = v != 0; RefreshNext(); Saved(); }},
    {"follow_ups", "Playback", "Always play after",
     "Lets you pair two tracks so one always plays straight after the other, before the queue and Keep playing "
     "like this. Right-click a track while another plays, or select two, to pair them. Off keeps your pairs but "
     "ignores them.", PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().followUps; },
     [](double v) { Cfg().followUps = v != 0; RefreshNext(); Saved(); }},
    {"loops", "Playback", "Game music loops", "How often a game soundtrack rip with loop points plays its loop before fading out.",
     PrefType::Choice, 0, 3, 2, 1, [] { return (double)Cfg().loops; },
     [](double v) { Cfg().loops = (int)v; ApplyEffects(); Saved(); }, kLoopNames},
    {"skip_aware_shuffle", "Playback", "Skip-aware shuffle",
     "Shuffle favors tracks you haven't repeatedly skipped in their first 30 seconds. A skip while flipping through "
     "songs counts for less, and one just before you stop doesn't count.", PrefType::Bool,
     0, 1, 0, 1, [] { return (double)Cfg().skipAwareShuffle; }, [](double v) { SetSkipAwareShuffle(v != 0); }},
    {"radio", "Playback", "Autoplay",
     "Keeps the queue full using listening history, favorites and songs of similar length.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().radio; }, [](double v) { SetRadio(v != 0); }},
    {"taste", "Playback", "Personalize track shuffle",
     "Use your listening history when shuffling tracks.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().taste; }, [](double v) { SetTaste(v != 0); }},
    {"exclusive", "Output", "Exclusive output",
     "Each track plays at its own rate, bit-perfect at 100% volume with the EQ and ReplayGain off.", PrefType::Bool, 0, 1, 0,
     1, [] { return (double)Cfg().exclusive; }, [](double v) { SetExclusive(v != 0); }},
    {"upmix", "Output", "Upmix to surround",
     "On a 5.1 or 7.1 device, stereo also plays from the center, subwoofer and surround speakers; the front pair "
     "keeps the original left and right. Shared output only.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().upmix; },
     [](double v) { Cfg().upmix = v != 0; g.engine.SetUpmix(Cfg().upmix); Saved(); }},
    {"software_volume", "Output", "Volume control in cordinal",
     "Off sends the music at full level and leaves the volume to the system or your amplifier; cordinal's slider "
     "rests and only mute still works. With Exclusive output, that keeps playback bit-perfect at any level.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().softwareVolume; },
     [](double v) { Cfg().softwareVolume = v != 0; SetVolume(Cfg().volume); Saved(); }},
    {"volume_curve", "Output", "Volume curve",
     "How the slider's travel turns into loudness. Natural suits most listening; Linear is the plain level, "
     "which bunches loudness at the bottom; Cubic gives finer steps when quiet; Decibels spreads 60 dB evenly.",
     PrefType::Choice, 0, kVolumeCurves - 1, 0, 1, [] { return (double)Cfg().volumeCurve; },
     [](double v) { Cfg().volumeCurve = (int)v; SetVolume(Cfg().volume); Saved(); }, kVolumeCurveNames},
    {"rg_enabled", "ReplayGain", "ReplayGain", "Plays every track at a similar loudness, using measured or tagged ReplayGain values.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().rg.on; }, [](double v) { SetReplayGain(v != 0); }},
    {"rg_mode", "ReplayGain", "Level by",
     "Album preserves album relationships; track levels songs individually. Playback order uses track for track shuffle.",
     PrefType::Choice, 0, 2, 0, 1, [] { return (double)Cfg().rg.mode; },
     [](double v) { Cfg().rg.mode = (ReplayGainMode)(int)v; RefreshGains(); Saved(); }, kRgModes},
    {"rg_keep", "ReplayGain", "Loud songs keep their loudness",
     "0 evens every track out; higher values turn loud songs down only part of the way.", PrefType::Float, 0, 0.9f, 0.4f,
     0.05f, [] { return (double)Cfg().rg.keep; }, [](double v) { Cfg().rg.keep = (float)v; RefreshGains(); Saved(); }},
    {"rg_preamp", "ReplayGain", "Preamp", "Added to every track's ReplayGain.", PrefType::Float, -24, 24, 0, 0.5f,
     [] { return (double)Cfg().rg.preamp; }, [](double v) { Cfg().rg.preamp = (float)v; RefreshGains(); Saved(); }, nullptr, "dB"},
    {"rg_preamp_noinfo", "ReplayGain", "Gain for unmeasured tracks",
     "Used for tracks with no ReplayGain yet, limited so their peaks don't clip.", PrefType::Float, -24, 24, 0, 0.5f,
     [] { return (double)Cfg().rg.preampNoInfo; }, [](double v) { Cfg().rg.preampNoInfo = (float)v; RefreshGains(); Saved(); },
     nullptr, "dB"},
    {"rg_autoscan", "ReplayGain", "Measure new tracks automatically",
     "Measures the loudness of new tracks in the background, giving way to playback and to your own scans.", PrefType::Bool,
     0, 1, 1, 1, [] { return (double)Cfg().rgAutoScan; }, [](double v) { Cfg().rgAutoScan = v != 0; Saved(); }},
    {"rg_estimate", "ReplayGain", "Estimate unmeasured tracks as they start",
     "Guesses the loudness of a track with no ReplayGain from its first moments while it plays.", PrefType::Bool, 0, 1, 1, 1,
     [] { return (double)Cfg().rgEstimate; }, [](double v) { Cfg().rgEstimate = v != 0; Saved(); }},
    {"reverb", "Effects", "Reverb", "A room around the music.", PrefType::Choice, 0, 3, 0, 1,
     [] { return (double)Cfg().reverb.preset; },
     [](double v) { Cfg().reverb.preset = (ReverbPreset)(int)v; ApplyEffects(); Saved(); }, kReverbNames},
    {"reverb_amount", "Effects", "Reverb amount", "How much of the room is mixed in, from 0 (none) to 1 (all of it).",
     PrefType::Float, 0, 1, 0.4f, 0.05f, [] { return (double)Cfg().reverb.mix; },
     [](double v) { Cfg().reverb.mix = (float)v; ApplyEffects(); Saved(); }},
    {"loudness_compensation", "Effects", "Loudness compensation at low volume",
     "Adds bass and treble as the volume goes down, so quiet listening doesn't sound thin.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().loudnessComp; }, [](double v) { Cfg().loudnessComp = v != 0; ApplyEffects(); Saved(); }},
    {"night_mode", "Effects", "Night mode", "Slowly lifts quiet passages and softens loud ones, for listening at night.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().nightMode; },
     [](double v) { Cfg().nightMode = v != 0; ApplyEffects(); Saved(); }},
    {"bitcrush", "Effects", "Bitcrush",
     "Lo-fi crunch: fewer levels and a lower sample rate, like an old sampler or game console.", PrefType::Bool, 0, 1,
     0, 1, [] { return (double)Cfg().bitcrush.enabled; },
     [](double v) { Cfg().bitcrush.enabled = v != 0; ApplyEffects(); Saved(); }},
    {"bitcrush_bits", "Effects", "Bitcrush depth",
     "How many bits each sample keeps. Fewer is harsher and buzzier; at 4 or fewer, quiet passages drop out.",
     PrefType::Choice, 0, (float)std::size(kBitcrushBitNames) - 1, 8 - kBitcrushMinBits, 1,
     [] { return (double)(Cfg().bitcrush.bits - kBitcrushMinBits); },
     [](double v) { Cfg().bitcrush.bits = (int)v + kBitcrushMinBits; ApplyEffects(); Saved(); }, kBitcrushBitNames},
    {"bitcrush_rate", "Effects", "Bitcrush sample rate",
     "The rate the sound is held at. Lower rates lose treble and add metallic aliasing.", PrefType::Choice, 0,
     (float)std::size(kBitcrushRateNames) - 1, kBitcrushDefaultRate, 1,
     [] { return (double)BitcrushRateIndex(Cfg().bitcrush.rate); },
     [](double v) {
         Cfg().bitcrush.rate = kBitcrushRates[std::clamp((int)v, 0, (int)std::size(kBitcrushRates) - 1)];
         ApplyEffects();
         Saved();
     }, kBitcrushRateNames},
    {"bitcrush_mix", "Effects", "Bitcrush mix",
     "How much of the crushed sound replaces the clean one, from 0 (none) to 1 (all of it).", PrefType::Float, 0, 1, 1,
     0.05f, [] { return (double)Cfg().bitcrush.mix; },
     [](double v) { Cfg().bitcrush.mix = (float)v; ApplyEffects(); Saved(); }},
    // Seek bar and Seek bar shows each stand for two settings earlier versions offered as separate
    // switches; settings.ini keeps those keys as they were, as on Windows (app_tweaks.cpp).
    {"seek_bar", "View", "Seek bar",
     "How the seek bar looks. Moodbar colours each moment by its sound: one way for bass, the other for "
     "treble, brighter when louder. Mood waveform keeps the waveform's shape in those colours.",
     PrefType::Choice, 0, 3, 1, 1, [] { return Cfg().waveform ? (double)Cfg().seekStyle + 1 : 0.0; },
     [](double v) { Cfg().waveform = v != 0; if (v != 0) Cfg().seekStyle = (int)v - 1; Saved(); }, kSeekBarNames},
    {"seek_shows", "View", "Seek bar shows",
     "The whole song, or a moving picture of the audio being heard; seeking still works either way, and Radio "
     "always shows live audio. With progress, what has played is lit and the rest dimmed.",
     PrefType::Choice, 0, 2, 0, 1, [] { return !Cfg().liveWaveform ? 0.0 : Cfg().fullLiveWaveform ? 1.0 : 2.0; },
     [](double v) { Cfg().liveWaveform = v != 0; if (v != 0) Cfg().fullLiveWaveform = v == 1; Saved(); },
     kSeekShowsNames},
    {"wave_60fps", "View", "60 frames a second",
     "Draws the live waveform and the seek bar's glow 60 times a second instead of the default 30, for "
     "smoother motion. Uses a little more CPU.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().wave60Fps; }, [](double v) { Cfg().wave60Fps = v != 0; Saved(); }},
    {"seek_glow", "View", "Seek bar glow",
     "A soft halo of the seek bar's colours around it that pulses with the beat, brighter where the song is loud. "
     "Every look, whole song or live.", PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().seekGlow; },
     [](double v) { Cfg().seekGlow = v != 0; Saved(); }},
    {"pause_fade", "View", "Fade the waveform when pausing",
     "The waveform's colour fades smoothly between playing and paused, instead of switching at once. Paused "
     "turns amber, or the text colour when your waveform colour is itself amber or yellow.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().pauseFade; },
     [](double v) { Cfg().pauseFade = v != 0; Saved(); }},
    {"live_fountain", "View", "Live audio for Dark Fountain",
     "In the DELTARUNE theme, Dark Fountain follows the audio being heard, including Radio. "
     "Song seeking still works.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().liveFountain; }, [](double v) { Cfg().liveFountain = v != 0; Saved(); }},
    {"cover_fade", "View", "Cover change",
     "When the next song has a different cover, the cover crunches into a badly saved JPEG, all blocks and banding, and fades to an old black-and-white photograph (or a colour one), then the new cover opens out of the middle block by block. Songs from the same album keep their cover.",
     PrefType::Choice, 0, 2, 0, 1, [] { return (double)Cfg().coverFade; },
     [](double v) { Cfg().coverFade = std::clamp((int)v, 0, 2); Saved(); }, kCoverFadeNames},
    {"band_wave_size", "View", "Waveform height in the top or bottom bar",
     "Sets the waveform's height in the normal player bar. Other player modes keep their own sizes.",
     PrefType::Choice, 0, 5, 0, 1, [] { return (double)Cfg().bandWaveSize; },
     [](double v) { Cfg().bandWaveSize = (int)v; Saved(); }, kBandWaveSizes},
    {"side_vertical_wave", "View", "Vertical waveform in side column",
     "When the player is docked on the left or right, runs the waveform full height down the column instead of "
     "a horizontal bar with details below it.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().sideVerticalWave; },
     [](double v) { Cfg().sideVerticalWave = v != 0; DoLayout(); g.redraw = true; Saved(); }},
    {"side_details", "View", "Side column details",
     "Under a horizontal side-docked player, shows the audio format, mix info, chapters, or upcoming tracks "
     "(hidden when the Up next panel is already open).",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().sideDetails; },
     [](double v) { Cfg().sideDetails = v != 0; DoLayout(); g.redraw = true; Saved(); }},
    {"album_colors", "View", "Album colours",
     "How much of the window takes the playing album's colour: none, the player's background and an open "
     "album's panel, or the whole interface, its accent and selection too. Light and Dark only; text stays readable.",
     PrefType::Choice, 0, (float)AlbumColours::Interface, (float)AlbumColours::Player, 1,
     [] { return (double)AlbumColourConfig().mode; },
     [](double v) { AlbumColourConfig().mode = (AlbumColours)std::clamp((int)v, 0, (int)AlbumColours::Interface);
                    g.redraw = true; Saved(); }, kAlbumColourNames},
    {"album_color_strength", "View", "Album colour strength",
     "How strongly the album's colour shows, from Subtle to Bold. A colour that would make text hard to read "
     "is held back.", PrefType::Choice, 0, kAlbumStrengths - 1, 1, 1, [] { return (double)AlbumColourConfig().strength; },
     [](double v) { AlbumColourConfig().strength = std::clamp((int)v, 0, kAlbumStrengths - 1); g.redraw = true; Saved(); },
     kAlbumStrengthNames},
    {"track_feel", "View", "Track feel",
     "Senses whether the playing track feels warm, cool, dark, bright, dreamy or electric from its sound and "
     "cover — shaping palette warmth, waveform glow, and depth-layered 2.5D circles pulsing with the beat "
     "behind the track list. Text stays readable.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)atmosphere::TrackFeelConfig().enabled; },
     [](double v) { atmosphere::TrackFeelConfig().enabled = v != 0; g.redraw = true; Saved(); }},
    {"track_feel_strength", "View", "Track feel strength",
     "How strongly Track feel shows across the palette, waveform glow and 2.5D beat-pulsing circles.",
     PrefType::Choice, 0, atmosphere::kStrengthChoices - 1, 1, 1,
     [] { return (double)atmosphere::TrackFeelConfig().strength; },
     [](double v) { atmosphere::TrackFeelConfig().strength = std::clamp((int)v, 0, atmosphere::kStrengthChoices - 1);
                    g.redraw = true; Saved(); }, kTrackFeelStrengthNames},
    {"wave_color", "View", "Waveform colour",
     "The waveform's played colour, kept bright enough to read on the player. The moodbar's Theme, Vivid and "
     "Single colour schemes turn from it too. Paused and warnings keep their own colours.",
     PrefType::Choice, 0, kWaveColorChoices - 1, 0, 1, [] { return (double)Cfg().waveColor; },
     [](double v) { Cfg().waveColor = (int)v; Saved(); }, kWaveColorNames},
    {"wave_rest_color", "View", "Waveform unplayed part",
     "What is still to play: the theme's grey, or the waveform's own colour faded toward the background.",
     PrefType::Choice, 0, kWaveRestChoices - 1, 0, 1, [] { return (double)Cfg().waveRestColor; },
     [](double v) { Cfg().waveRestColor = (int)v; Saved(); }, kWaveRestNames},
    {"mood_colors", "View", "Moodbar colours",
     "The moodbar's colours: turned from the waveform colour, the whole colour wheel, red for bass, green "
     "for mids and blue for treble, warm or cool shades, blue to orange (easy to tell apart with colour "
     "blindness), one colour that stands out more for treble, or monochrome black or white.",
     PrefType::Choice, 0, kMoodColorSchemes - 1, 0, 1, [] { return (double)Cfg().moodColors; },
     [](double v) { Cfg().moodColors = (int)v; Saved(); }, kMoodColorNames},
    {"mood_wave_colors", "View", "Mood waveform colours",
     "The Mood waveform's colours: the moodbar's, or a scheme of its own.", PrefType::Choice, 0, kMoodColorSchemes, 0,
     1, [] { return (double)Cfg().moodWaveColors; }, [](double v) { Cfg().moodWaveColors = (int)v; Saved(); },
     kMoodWaveColorNames},
    {"smooth_seek", "View", "Smooth seek bar",
     "Rounds off the whole song's outline and blends its moodbar colours into each other. "
     "The live waveform keeps its detail.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().smoothSeek; },
     [](double v) { Cfg().smoothSeek = v != 0; Saved(); }},
    {"wave_reflection", "View", "Waveform reflection",
     "Mirrored reflects the seek bar below its center line, dimmer. Upper half stops at the center line; "
     "Full height mirrors the waveforms as bright below as above (the Moodbar stripe keeps the upper "
     "half).",
     PrefType::Choice, 0, 2, 1, 1, [] { return Cfg().waveReflection ? 1.0 : Cfg().waveFullHeight ? 2.0 : 0.0; },
     [](double v) { Cfg().waveReflection = v == 1; if (v != 1) Cfg().waveFullHeight = v == 2; Saved(); },
     kWaveShapeNames},
    {"volume_wedge", "View", "Wedge volume slider",
     "Draws the volume control as a classic rising wedge with a block handle instead of a flat bar.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().volumeWedge; },
     [](double v) { Cfg().volumeWedge = v != 0; g.redraw = true; Saved(); }},
    {"primary_play", "View", "Accent play button",
     "Highlights Play/Pause as a filled accent circle in the side column, compact, spotlight, and big views. "
     "Off keeps a flat button.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().primaryPlay; },
     [](double v) { Cfg().primaryPlay = v != 0; g.redraw = true; Saved(); }},
    {"calm_mood", "View", "Calm moodbar column",
     "Draws the Mood column as a slimmer softened ribbon that brightens on hover, selection, or playback. "
     "Off draws the classic full-height vivid stripe.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().calmMood; },
     [](double v) { Cfg().calmMood = v != 0; g.redraw = true; Saved(); }},
    {"title_spill", "View", "Spill long titles over empty columns",
     "Lets long titles run across blank adjacent text columns instead of clipping early.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().titleSpill; },
     [](double v) { Cfg().titleSpill = v != 0; g.redraw = true; Saved(); }},
    {"fav_gutter", "View", "Favorite heart in row gutter",
     "Draws favorite hearts in column 0's indicator gutter so every title keeps a straight left edge. "
     "Off puts the heart inline before the title.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().favGutter; },
     [](double v) { Cfg().favGutter = v != 0; g.redraw = true; Saved(); }},
    {"mix_info", "View", "Show MIX info for long tracks",
     "Marks tracks an hour or longer with a MIX badge in the track list, the side column details, and the status bar.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().mixInfo; },
     [](double v) { Cfg().mixInfo = v != 0; g.redraw = true; Saved(); }},
    {"battery_status", "View", "Battery levels in the status bar",
     "Shows how much charge connected Bluetooth headphones and speakers have left, next to what's playing.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().batteryStatus; },
     [](double v) { Cfg().batteryStatus = v != 0; g.redraw = true; Saved(); }},
    {"scrobbling_paused", "Scrobbling", "Pause scrobbling",
     "Stops collecting and sending listens to Last.fm, ListenBrainz and Libre.fm, keeping connections and queued listens.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)listenbrainz::Paused(); },
     [](double v) { listenbrainz::SetPaused(v != 0); Saved(); }},
    {"scrobbling_now_playing", "Scrobbling", "Send now-playing updates",
     "Shows the current song on connected services. Turning this off still submits completed listens.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)listenbrainz::SendNowPlaying(); },
     [](double v) { listenbrainz::SetSendNowPlaying(v != 0); Saved(); }},
    {"discord_status", "Scrobbling", "Discord status",
     "While the Discord app runs on this computer, your status shows the song playing or the album, with how far "
     "along it is. Nothing is shown while paused. Discord shows it only while its own Activity Privacy setting "
     "shares your activity. Discord can only show a cover that is on the web: a cover chosen from the online "
     "results keeps the address it came from, Upload covers for Discord sends the others, and otherwise the "
     "album's cover from the sources under Online stands in.",
     PrefType::Choice, 0, discord::kShowChoices - 1, 0, 1, [] { return (double)discord::Mode(); },
     [](double v) { discord::SetMode((discord::Show)v); Saved(); }, kDiscordNames},
    {"discord_cover_host", "Scrobbling", "Upload covers for Discord",
     "Sends the cover cordinal shows for the playing track to litterbox.catbox.moe (or catbox.moe if litterbox is "
     "unavailable), so your Discord status shows it: embedded covers, cover files, and covers chosen or made in "
     "cordinal. Anyone with the address can see the image. Each cover is sent once and reused while it lasts.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)coverupload::HostEnabled(); },
     [](double v) { coverupload::SetHostEnabled(v != 0); Saved(); }},
    {"musicbrainz_lookup", "Library", "Look up missing album editions online",
     "Asks MusicBrainz for a release-group id when two local albums share an artist and base title and their tags carry none. "
     "Results are cached; browsing and playback never wait for or require the network.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().musicBrainzLookup; },
     [](double v) { Cfg().musicBrainzLookup = v != 0; musicbrainz::SetEnabled(v != 0); Saved(); }},
    {"steam_sound_effects", "Library", "Include game sound effects",
     "Library > Add Steam soundtracks also adds folders where games keep their sound effects, such as sfx or sound. "
     "Off, it adds only music. Folders already in the library stay until you remove them in Library folders.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().steamSoundEffects; },
     [](double v) { Cfg().steamSoundEffects = v != 0; Saved(); }},
    {"ask_uninstalled_games", "Library", "Ask to remove uninstalled Steam games",
     "When a Steam game in the library is uninstalled, asks whether to take its folder out of the library. Off, the "
     "status bar still says so, and the folder stays until you remove it in Library folders.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().askRemoveUninstalledGames; },
     [](double v) { Cfg().askRemoveUninstalledGames = v != 0; Saved(); }},
    // Online sources, as on Windows: each says exactly what it sends, and all are off until chosen.
    {"online_covers_deezer", "Online", "Covers from Deezer",
     "Sends the album's artist and title to api.deezer.com "
     "when you look for a cover, or for an album cover in the Discord status.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)online::Config().covers[0]; },
     [](double v) { online::Config().covers[0] = v != 0; Saved(); AutoCoverMaybe(); }},
    {"online_covers_itunes", "Online", "Covers from iTunes",
     "Sends the album's artist and title to itunes.apple.com "
     "when you look for a cover, or for an album cover in the Discord status.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)online::Config().covers[1]; },
     [](double v) { online::Config().covers[1] = v != 0; Saved(); AutoCoverMaybe(); }},
    {"online_covers_musicbrainz", "Online", "Covers from MusicBrainz",
     "Sends the album's artist and title to musicbrainz.org, then the release it finds to coverartarchive.org, "
     "when you look for a cover or for one in the Discord status.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().covers[2]; },
     [](double v) { online::Config().covers[2] = v != 0; Saved(); AutoCoverMaybe(); }},
    {"online_cover_first", "Online", "Preferred cover source",
     "Its covers are listed first, and it wins when two covers are about as good.", PrefType::Choice, 0, 2, 0, 1,
     [] { return (double)online::Config().coverFirst; }, [](double v) { online::Config().coverFirst = (int)v; Saved(); },
     kCoverSourceNames},
    {"online_cover_save", "Online", "Save chosen covers",
     "Shown in cordinal only, or as a folder file, no audio file changes. Embedding rewrites each track's tags; Undo last tag edit takes it back.",
     PrefType::Choice, 0, 2, 2, 1, [] { return (double)online::Config().coverSave; },
     [](double v) { online::Config().coverSave = (int)v; Saved(); }, kCoverSaveNames},
    {"online_cover_overwrite", "Online", "Replace an existing cover file",
     "When off, an album folder that already has cover.jpg, folder.jpg or front.jpg keeps it.", PrefType::Bool, 0, 1, 0,
     1, [] { return (double)online::Config().coverOverwrite; },
     [](double v) { online::Config().coverOverwrite = v != 0; Saved(); }},
    {"online_auto_covers", "Online", "Search for missing album covers automatically",
     "When a track plays without a cover, asks the enabled cover sources for its album's cover and saves it "
     "(or shows it in cordinal only when Save chosen covers is set to Embed). Albums with no cover found aren't "
     "searched again unless you add a cover.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().autoCovers; },
     [](double v) { online::Config().autoCovers = v != 0; Saved(); AutoCoverMaybe(); }},
    {"online_lyrics_lrclib", "Online", "Lyrics from LrcLib",
     "Sends the song's artist, title, album and length to lrclib.net when it has no lyrics of its own.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().lyrics[0]; },
     [](double v) { online::Config().lyrics[0] = v != 0; LyricsSourcesChanged(); Saved(); }},
    {"online_lyrics_ovh", "Online", "Lyrics from lyrics.ovh",
     "Sends the song's artist and title to api.lyrics.ovh when it has no lyrics of its own and LrcLib had none.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().lyrics[1]; },
     [](double v) { online::Config().lyrics[1] = v != 0; LyricsSourcesChanged(); Saved(); }},
    {"online_artist_info", "Online", "Artist info from MusicBrainz and Wikipedia",
     "Sends the artist's name to musicbrainz.org, which also lists their albums, then asks wikidata.org and "
     "en.wikipedia.org for the article it names.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().artistInfo; },
     [](double v) { online::Config().artistInfo = v != 0; Saved(); }},
    {"online_album_tags", "Online", "Album tags from MusicBrainz",
     "Sends the album's title and artist to musicbrainz.org when you choose Tag album from MusicBrainz, then the ids of the few releases that match, to read their tracks.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().albumTags; },
     [](double v) { online::Config().albumTags = v != 0; Saved(); }},
    {"online_chapters", "Online", "Chapters from YouTube",
     "For a track 20 minutes or longer with no chapters of its own, sends the video id in its file name, or else its "
     "title, to youtube.com and reads the chapters from the video's description. They're kept in cordinal like pasted "
     "chapters; the file isn't changed.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().chapters; },
     [](double v) { online::Config().chapters = v != 0; Saved(); OnlineChaptersMaybe(); }},
    {"online_accurate_rip", "Online", "Verify CD rips with AccurateRip",
     "Sends a disc's AccurateRip ids and track count to accuraterip.com during CD ripping and offset calibration to verify ripped tracks against other pressings.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().accurateRip; },
     [](double v) { online::Config().accurateRip = v != 0; Saved(); }},
    {"online_save_music", "Online", "Save music from the web",
     "Downloads the link you paste from that site: the audio, its cover and its details, saved as your own "
     "file in the library. A Spotify link's audio is the same recording matched on YouTube. A Spotify "
     "export or CSV playlist imports the same way, skipping every song your library already has.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().saveMusic; },
     [](double v) { online::Config().saveMusic = v != 0; Saved(); }},
     {"online_release_radar", "Online", "New releases by your favorite artists",
      "Asks musicbrainz.org about the artists you play and heart most for their albums from the last six "
      "months, when you open Library > New releases. Saving one downloads its tracks from YouTube, the same "
      "recording matched there.",
      PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().releaseRadar; },
      [](double v) { online::Config().releaseRadar = v != 0; Saved(); }},
     {"online_discover_radio", "Online", "Discover songs outside your library",
      "While Autoplay is on, every few songs plays one you don't own yet, from an artist related "
      "to the one playing. MusicBrainz chooses it and the audio is matched on YouTube; it is not added to your "
      "library until Ctrl+Alt+K keeps it.",
      PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().discoverRadio; },
      [](double v) { online::Config().discoverRadio = v != 0; Saved(); }},
     {"online_search_music", "Online", "Search online for songs not in your library",
      "When on, the search box and song picker also look up songs not yet in your library. Only the words you type "
      "are sent to Deezer (and iTunes or YouTube if needed).",
      PrefType::Bool, 0, 1, 0, 1, [] { return (double)online::Config().searchMusic; },
      [](double v) { online::Config().searchMusic = v != 0; Saved(); OnlineSearchSettingChanged(); }},
     {"online_search_save", "Online", "When playing a search result",
      "Preview plays from a temporary folder and leaves your library untouched until you save it. Save "
      "automatically puts played search results into your library folder right away.",
      PrefType::Choice, 0, 1, 0, 1, [] { return (double)online::Config().searchSave; },
      [](double v) { online::Config().searchSave = std::clamp((int)v, 0, 1); Saved(); }, kSearchSaveNames},
    {"group_albums", "View", "Group tracks by album", "The track list shows a header with the cover above each album's tracks.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().groupAlbums; },
     [](double v) { Cfg().groupAlbums = v != 0; RebuildRows(); Saved(); }},
    {"essential_menus", "View", "Menus",
     "Essentials keeps the everyday commands in the menu bar. The rest stay in the command palette (Ctrl+Shift+P) "
     "and keep their shortcuts.", PrefType::Choice, 0, 1, 0, 1, [] { return (double)Cfg().essentialMenus; },
     [](double v) { Cfg().essentialMenus = v != 0; g.redraw = true; Saved(); }, kMenuNames},
    {"now_playing_album", "View", "Now Playing shows the playing album",
     "While a song with an album plays, the Now Playing tab lists the whole of that album, adding any of its tracks "
     "the list lacks behind the playing song. Typing a search looks through the whole list again; songs without an "
     "album always show the whole list.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().npAlbumOnly; },
     [](double v) { Cfg().npAlbumOnly = v != 0; RebuildRows(); Saved(); }},
    {"group_auto_tabs", "View", "One tab for auto-playlists",
     "Auto-playlists such as Recently added and Top rated share one tab; click it again to choose another. Off gives "
     "each its own tab.", PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().groupAutoTabs; },
     [](double v) { Cfg().groupAutoTabs = v != 0; g.redraw = true; Saved(); }},
    {"points_chip", "View", "Show level and points",
     "Shows your rank, level and points beside the now-playing lines, and announces a new level.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().layout.points; },
     [](double v) { Cfg().layout.points = Cfg().defaultLayout.points = v != 0; g.redraw = true; Saved(); }},
    {"layout_bar", "Layout", "Show layout top bar",
     "Shows a live customization bar at the top of the normal window for presets, docking, parts and colours.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().layoutBar; },
     [](double v) { Cfg().layoutBar = v != 0; g.redraw = true; Saved(); }},
    {"quick_bar", "Layout", "Show customizable quick top bar",
     "Shows a customizable bar of your chosen actions and toggles (Favorite, EQ, Lyrics, Up next, commands) at the top of the window.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().quickBar; },
     [](double v) { Cfg().quickBar = v != 0; g.redraw = true; Saved(); }},
    {"layout_side_width", "Layout", "Side panel width",
     "Width of the Up next and lyrics side panels in 96-DPI pixels.", PrefType::Float, 180, 480, 300, 10,
     [] { return (double)Cfg().layout.sideWidth; },
     [](double v) {
         Cfg().layout.sideWidth = Cfg().defaultLayout.sideWidth = std::clamp((int)std::lround(v), 180, 480);
         g.redraw = true;
         Saved();
     }, nullptr, "px"},
    {"layout_pad", "Layout", "Window padding",
     "Outer margin around the player and library controls in 96-DPI pixels.", PrefType::Float, 0, 16, 4, 1,
     [] { return (double)Cfg().layout.pad; },
     [](double v) {
         Cfg().layout.pad = Cfg().defaultLayout.pad = std::clamp((int)std::lround(v), 0, 16);
         g.redraw = true;
         Saved();
     }, nullptr, "px"},
    {"preference_saving", "Startup", "Preference saving",
     "Whether a new theme, library view or browser becomes how cordinal opens: asked about once it settles, saved as you go, or only "
     "through Startup defaults.", PrefType::Choice, 0, 2, 0, 1, [] { return (double)(int)Cfg().preferenceSaving; },
     [](double v) { SetPreferenceSaving((PreferenceSaving)(int)v); }, kSavingNames},
    {"time_remaining", "Playback", "Show the time remaining",
     "The time beside the seek bar counts down to the end of the track instead of showing its length.", PrefType::Bool, 0, 1, 1, 1,
     [] { return (double)Cfg().timeRemaining; }, [](double v) { Cfg().timeRemaining = v != 0; Saved(); }},
    {"smooth_scroll", "View", "Smooth scrolling",
     "The library eases toward where the mouse wheel or Page Up and Page Down take it, instead of "
     "jumping. Scrollbar drags and keyboard focus still move at once.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().smoothScroll; },
     [](double v) { Cfg().smoothScroll = v != 0; Saved(); }},
    {"always_on_top", "View", "Always on top", "Keeps cordinal's window above other windows.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().alwaysOnTop; }, [](double v) { Cfg().alwaysOnTop = v != 0; SDL_SetWindowAlwaysOnTop(g.window, v != 0); Saved(); }},
    {"gpu_drawing", "View", "Draw with the graphics card",
     "Draws the window with the graphics card instead of the processor. Off uses less memory; turn it on if scrolling is slow on a "
     "large, high-resolution screen. Changes take effect immediately.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().gpuDrawing; }, [](double v) { SetGpuDrawing(v != 0); Saved(); }},
    {"sound_effects", "View", "Sound effects",
     "Small, quiet sounds for things that otherwise happen silently, such as saving tags or dropping files.", PrefType::Bool, 0, 1,
     0, 1, [] { return (double)Cfg().soundEffects; }, [](double v) { Cfg().soundEffects = v != 0; Saved(); }},
    {"robotic_sounds", "View", "Robotic sounds in the DELTARUNE theme",
     "The theme's sounds come bitcrushed, in Chapter 2's Cyber World voice, and messages are spoken in Queen's blip.",
     PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().roboticSounds; },
     [](double v) { Cfg().roboticSounds = v != 0; Saved(); if (v != 0) MessageBlip(); }},
    {nullptr, "Startup", "Start on login", "Opens cordinal when you log in (an entry in ~/.config/autostart).", PrefType::Bool,
     0, 1, 0, 1, [] { return (double)StartsOnLogin(); }, [](double v) { if ((v != 0) != StartsOnLogin()) ToggleStartOnLogin(); }},
    {nullptr, "Startup", "Show on the top bar",
     "Puts cordinal's icon on Waybar, the top bar of Omarchy and other Hyprland or Sway desktops, while cordinal runs: "
     "click it to show cordinal, right-click to pause, middle-click for the next song. This adds a module to your "
     "Waybar config (~/.config/waybar) and turning it off takes it out again.", PrefType::Bool,
     0, 1, 0, 1, [] { return (double)waybar::Shown(); }, [](double v) { if ((v != 0) != waybar::Shown()) ToggleTopBar(); }},
    // Lightweight mode (lightweight.cpp), the Windows build's lightweight.* rows.
    {"lightweight_shows", "Lightweight mode", "What stays on screen",
     "In Lightweight mode: nothing but the tray icon (click it to pick a song), the round mini player, or the compact "
     "window. Music and effects play on whichever it is.", PrefType::Choice, 0, 2, 0, 1,
     [] { return (double)Cfg().lightweightShows; },
     [](double v) { Cfg().lightweightShows = std::clamp((int)v, 0, 2); Saved(); LightweightPreferencesChanged(); },
     kLightweightShowsNames},
    {"lightweight_numpad", "Lightweight mode", "Numpad remote",
     "In Lightweight mode the numpad controls cordinal from any program (the desktop may ask first): 5 pauses, 4 and 6 skip, 8 and 2 "
     "set the volume, 7 and 9 seek, 1 mutes, 3 shuffles, 0 picks a song and . brings the window back. With Num Lock "
     "off, turning Num Lock on gives the numpad back for typing numbers.", PrefType::Choice, 0, 2, 1, 1,
     [] { return (double)Cfg().lightweightNumpad; },
     [](double v) { Cfg().lightweightNumpad = std::clamp((int)v, 0, 2); Saved(); LightweightPreferencesChanged(); },
     kLightweightNumpadNames},
    {"lightweight_pause_work", "Lightweight mode", "Pause background library work",
     "In Lightweight mode, ReplayGain measures only the songs about to play, not the rest of the library, and "
     "waveforms wait until a window shows them.", PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().lightweightPause; },
     [](double v) { Cfg().lightweightPause = v != 0; Saved(); }},
    {"lightweight_trim", "Lightweight mode", "Give memory back to the system",
     "Memory cordinal no longer uses goes back to the system: once it has started, when you switch to another program "
     "or Lightweight mode, and whenever more builds up while you aren't using it, in any mode. A system monitor then "
     "shows what cordinal is actually using.", PrefType::Bool, 0, 1, 1, 1, [] { return (double)Cfg().lightweightTrim; },
     [](double v) {
         Cfg().lightweightTrim = v != 0;
         Saved();
         GiveMemoryBackSoon();  // turned on: what has built up goes now
     }},
    {"pong_collision", "Games", "Circle Pong paddle collision",
     "When on, your paddle and the AI paddle collide along the circle so you can push your opponent. When off, "
     "paddles pass through each other freely.", PrefType::Bool, 0, 1, 0, 1,
     [] { return (double)Cfg().pongCollision; },
     [](double v) { Cfg().pongCollision = v != 0; Saved(); }},
    {"inbox_enabled", "Library", "New music from library folders",
     "Add new music automatically, or review it in the Inbox first. Existing Inbox tracks stay there.",
     PrefType::Choice, 0, 1, 0, 1, [] { return (double)Cfg().inboxEnabled; },
     [](double v) {
         Cfg().inboxEnabled = v != 0;
         Saved();
         ShowMessage(Cfg().inboxEnabled ? L"New music will wait in the Inbox." : L"New music will be added to the library.");
     }, kNewMusicNames},
    {"cover_gap", "Library", "Album cover spacing",
     "The least space between covers in the Albums and Artists views, in pixels. A row spreads out to fill the "
     "width, up to twice this.", PrefType::Float, 4, 48, 16, 2, [] { return (double)Cfg().coverGap; },
     [](double v) { Cfg().coverGap = std::clamp((int)std::lround(v), 4, 48); CanvasRelayout(); Saved(); }, nullptr, "px"},
    {"album_sort", "Library", "Sort albums by",
     "How the Albums and Albums & Tracks views order your library.", PrefType::Choice, 0,
     (double)((int)ui::AlbumSort::Count - 1), 0, 1, [] { return (double)(int)Cfg().albumSort; },
     [](double v) {
         Cfg().albumSort = (ui::AlbumSort)std::clamp((int)v, 0, (int)ui::AlbumSort::Count - 1);
         CanvasRebuild();
         Saved();
     }, ui::kAlbumSortNames},
    {"quick_filters", "Library", "Show quick filter bar",
     "Adds one-click filter pills (Favorites, Unplayed, Recently added, Lossless, 4+ stars) above the library.",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().quickFilters; },
     [](double v) { Cfg().quickFilters = v != 0; g.redraw = true; Saved(); }},
    {"show_library_playlists", "Library", "Show playlists in Library",
     "Shows a compact horizontal playlists bar inside the Library view in normal themes (Light, Dark, etc.).",
     PrefType::Bool, 0, 1, 0, 1, [] { return (double)Cfg().showLibraryPlaylists; },
     [](double v) { Cfg().showLibraryPlaylists = v != 0; g.redraw = true; Saved(); }},
    {"web_start", "Library", "Start the web server with cordinal",
     "Turns on the web server whenever cordinal starts, so a paired phone or browser can play your library.", PrefType::Bool,
     0, 1, 0, 1, [] { return (double)Cfg().webStart; }, [](double v) { Cfg().webStart = v != 0; Saved(); }},
    {"convert_recycle", "Conversion", "Send converted originals to the Recycle Bin",
     "When Convert replaces songs, their original files go to the Recycle Bin instead of staying where they are.", PrefType::Bool,
     0, 1, 1, 1, [] { return (double)Cfg().convertRecycle; }, [](double v) { Cfg().convertRecycle = v != 0; Saved(); }},
    {"convert_show_originals", "Conversion", "Show kept originals in the library",
     "Originals kept after Convert replaced them appear in the library beside the new files.", PrefType::Bool,
     0, 1, 0, 1, [] { return (double)Cfg().convertShowOriginals; }, [](double v) { SetConvertShowOriginals(v != 0); Saved(); }},
    {"convert_undo_days", "Conversion", "Conversions can be undone for",
     "How long cordinal remembers a conversion so it can put the originals back.", PrefType::Choice,
     0, 3, 3, 1, [] { return (double)Cfg().convertMemory; }, [](double v) { SetConvertMemory((unsigned)v); Saved(); }, kUndoNames},
    {"rip_offset", "Conversion", "CD drive read offset",
     "Your CD drive's read offset correction, as AccurateRip's list of drives gives it; Rip CD shifts the audio by that many "
     "samples so rips match other drives'.", PrefType::Float, -3000, 3000, 0, 1, [] { return (double)Cfg().ripOffset; },
     [](double v) { Cfg().ripOffset = (int)std::lround(v); Saved(); }, nullptr, " samples"},
};

struct PrefLink {
    const char* label;
    void (*open)();
    bool (*enabled)() = nullptr;
    bool (*shown)() = nullptr;
    bool action = false;  // a scan keeps Preferences open, rather than replacing it with another panel
};
struct PrefPage {
    const char* name;   // null for All settings
    const char* about;  // the line under the page's title, as on Windows
    PrefLink links[4];
    const char* group = nullptr;  // the caption above the page in the list, where a group starts
};
// The Windows build's pages, captions and lines (app_tweaks.cpp, kPages): sound, look, the collection,
// and the rest. Layout has no settings of its own here; its page links to the windows that hold them.
const PrefPage kPrefPages[] = {
    {nullptr, "Every setting on one page, under the page it belongs to.", {}},
    {"Playback", "Resuming, how tracks change, shuffle and radio, and the time shown.", {}, "Sound"},
    {"Output", "Exclusive output and the volume control.",
     {{"Output device...", OpenOutputDevice}, {"Headphones and devices...", OpenHeadphones}}},
    {"ReplayGain", "Even loudness from track to track, and measuring it.",
     {{"Scan selection", [] { ScanReplayGain(SelectedTracks()); },
       [] { return (!g.rgRunning || g.rgAuto) &&
                   std::any_of(g.selected.begin(), g.selected.end(), [](char value) { return value != 0; }); }, nullptr, true},
      {"Scan playlist", [] { ScanReplayGain(PlaylistTracks(Active())); },
       [] { return (!g.rgRunning || g.rgAuto) && !g.rows.empty(); }, nullptr, true},
      {"Scan library", [] { ScanReplayGain(replaygain::LibraryTracks()); },
       [] { return (!g.rgRunning || g.rgAuto) && replaygain::HasLibraryTracks(); }, nullptr, true},
      {"Cancel scan", CancelReplayGain, nullptr, [] { return g.rgRunning && !g.rgAuto; }, true}}},
    {"Effects", "Reverb, volume shaping and bitcrush, after the equalizer.", {{"Equalizer...", OpenEqualizer}}},
    {"View", "The seek bar and its colours, and how the window behaves.", {{"Title formatting...", OpenFormat}}, "Look"},
    {"Layout", "Where the player sits and which parts of the normal window show.",
     {{"Customize layout...", OpenLayout}, {"Keep as default", [] { RunLayoutAction(kLayoutKeepDefault, 0); },
       [] { return Cfg().layout != Cfg().defaultLayout; }, nullptr, true},
      {"Startup defaults...", OpenStartupDefaults}}},
    {"Library", "New music, sizes in the library views, and the web server.",
     {{"Library folders...", OpenLibraryFolders}, {"Relocate missing folder...", OpenRelocateFolder},
      {"Sync with other PCs...", OpenSync}, {"Web server...", OpenWebServer}},
     "Collection"},
    {"Conversion", "Converting to .cord, and putting the originals back.", {}},
    {"Online", "Covers, lyrics and artist info from the web. Each says what it sends, and all start off.",
     {{"Fetch missing covers...", FetchMissingCovers, [] { return !CoverFetchBusy(); }}}},
    {"Scrobbling", "Listens sent to connected services, and your Discord status.", {{"Scrobbling...", OpenListenBrainz}}},
    {"Startup", "How cordinal opens, and what it keeps for next time.",
     {{"Startup defaults...", OpenStartupDefaults}, {"Data and caches...", OpenDataCaches}}, "General"},
    {"Lightweight mode", "Music in the background on little memory and CPU (Ctrl+Shift+L).",
     {{"Lightweight mode", ToggleLightweight}}},
    {"Games", "Circle Pong and the built-in games.", {{"Play Circle Pong...", OpenPong}}},
};

// Headings inside a page, each above the setting it names and the ones after it on that page.
struct PrefHeading {
    const char* key;
    const char* title;
};
const PrefHeading kPrefHeadings[] = {
    {"resume_on", "Resuming"}, {"crossfade", "Track changes"}, {"skip_aware_shuffle", "Shuffle and radio"},
    {"time_remaining", "Time"}, {"exclusive", "Device"}, {"software_volume", "Volume"},
    {"rg_enabled", "Levelling"}, {"rg_autoscan", "Measuring"},
    {"reverb", "Reverb"}, {"loudness_compensation", "Volume shaping"}, {"bitcrush", "Bitcrush"},
    {"seek_bar", "Seek bar"}, {"album_colors", "Colours"}, {"smooth_seek", "Shape"}, {"group_albums", "Window"},
    {"sound_effects", "Sounds"}, {"musicbrainz_lookup", "Adding music"}, {"cover_gap", "Sizes"},
    {"web_start", "Outside cordinal"},
    {"online_covers_deezer", "Covers"}, {"online_lyrics_lrclib", "Lyrics"}, {"online_artist_info", "Artist info"},
};

int FindPrefPage(const Pref& t) {
    for (int i = 1; i < (int)std::size(kPrefPages); ++i)
        if (!strcmp(kPrefPages[i].name, t.page)) return i;
    return 0;
}

// The heading a setting sits under on its page: the last one at or before it, so a heading still
// shows when the setting it names is hidden.
const char* FindPrefHeading(int pref) {
    const char* heading = nullptr;
    for (int i = 0; i <= pref; ++i) {
        if (strcmp(kPrefs[i].page, kPrefs[pref].page) || !kPrefs[i].key) continue;
        for (const PrefHeading& h : kPrefHeadings)
            if (!strcmp(h.key, kPrefs[i].key)) heading = h.title;
    }
    return heading;
}

// Where each setting sits, found once: the tables never change.
struct PrefPlace {
    int page = 0;
    const char* heading = nullptr;
};
const PrefPlace& PlaceOf(int pref) {
    static const auto places = [] {
        std::array<PrefPlace, std::size(kPrefs)> a{};
        for (int i = 0; i < (int)std::size(kPrefs); ++i) a[i] = {FindPrefPage(kPrefs[i]), FindPrefHeading(i)};
        return a;
    }();
    return places[pref];
}

// A typed value as it reads best: 16, 0.4, -2.5 (app_tweaks.cpp, NumberText).
std::string NumberText(double value) {
    char text[32];
    snprintf(text, sizeof(text), "%.2f", value);
    std::string s = text;
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

std::string PrefText(const Pref& t, double v);

// A number with its unit, with one space whether or not the unit carries its own.
std::string NumberWithUnit(const Pref& t, double v) {
    std::string s = NumberText(v);
    if (t.unit) s += (t.unit[0] == ' ' ? "" : " ") + std::string(t.unit);
    return s;
}

// Windows puts the range and default after the help, and with a search the page the setting is on.
std::string HelpText(int pref, bool searching) {
    const Pref& t = kPrefs[pref];
    std::string help = t.help;
    if (t.type == PrefType::Float) {
        help += " Range: " + NumberText(t.min) + " to " + NumberText(t.max);
        if (t.unit) help += (t.unit[0] == ' ' ? "" : " ") + std::string(t.unit);
        help += ".";
    }
    const std::string def = t.type == PrefType::Float ? NumberWithUnit(t, t.def) : PrefText(t, t.def);
    help += " Default: " + def + ".";
    if (searching) help += std::string(" (") + t.page + ")";
    return help;
}

// What the panel's controls share: the filter, an open drop-down list, a number being typed in place and
// the settings tree's scrolling.
struct PrefsPanel {
    bool reveal = false;  // scroll the chosen row into view on the next draw
    int dropped = -1;     // the open drop-down list: a kPrefs index, or -1
    int dropHover = -1;
    int editing = -1;     // the number setting being typed into, or -1
    std::string editText;
    bool thumbDrag = false;
    float thumbGrab = 0;
    std::wstring search;  // the filter
    float scroll = 0, contentH = 0;
    Rect panel, caption, captionClose, client, searchBox, scrollArea, scrollBar, thumb, dropList;  // scrollArea: inside the settings tree
} g_prefs;

bool LinkEnabled(const PrefLink& link) { return !link.enabled || link.enabled(); }

bool Changed(const Pref& t) { return std::fabs(t.get() - t.def) > 1e-4; }

std::string PrefText(const Pref& t, double v) {
    char buf[48];
    switch (t.type) {
        case PrefType::Bool: return kOffOn[v != 0];
        case PrefType::Choice: return t.choices[std::clamp((int)std::lround(v), 0, (int)t.max)];
        case PrefType::Float:
            if (t.unit && !strcmp(t.unit, "dB")) snprintf(buf, sizeof(buf), "%+.1f %s", v, t.unit);
            else if (t.unit && t.unit[0] == ' ') snprintf(buf, sizeof(buf), "%.0f%s", v, t.unit);
            else if (t.unit) snprintf(buf, sizeof(buf), "%.0f %s", v, t.unit);
            else snprintf(buf, sizeof(buf), "%.2f", v);
            return buf;
    }
    return {};
}

// The settings of themes this build leaves out (theme_palette.h) are never shown.
bool PrefShown(const Pref& t) {
    if (t.key && !discord::Available() && (!strcmp(t.key, "discord_status") || !strcmp(t.key, "discord_cover_host")))
        return false;  // no application id yet
    return kExtraThemes || !t.key || (strcmp(t.key, "live_fountain") && strcmp(t.key, "robotic_sounds"));
}

// --- Windows' controls, light (the Explorer theme) or dark (DarkMode_Explorer, DarkMode_CFD) -----------

constexpr uint32_t kFocusBlue = 0x0078D7;  // the system highlight: a focused field, a drop-down's pick

struct ControlColors {
    uint32_t fill, hot, pressed, border, text, field, fieldBorder, fieldHot;
};
ControlColors Controls(const Palette& p) {
    if (p.dark) return {0x333333, 0x454545, 0x3A3A3A, 0x9B9B9B, p.text, 0x191919, 0x9B9B9B, 0xC8C8C8};
    return {0xFDFDFD, 0xF5F5F5, 0xE8E8E8, 0xD0D0D0, 0x000000, 0xFFFFFF, 0x7A7A7A, 0x171717};
}

// A push button: rounded, filled, a one-pixel border, the label centred.
void PrefButton(const Rect& r, const std::string& label, const Palette& p, bool enabled = true, bool focused = false) {
    const ControlColors c = Controls(p);
    const bool hot = enabled && r.In(g_mx, g_my);
    FillRound(r, S(4), hot ? c.hot : c.fill);
    FrameRound(r, S(4), focused ? kFocusBlue : c.border);
    DrawText(Font::Normal, label, r.x, TextY(r), enabled ? c.text : p.faint, r.w, 1);
}

// An edit field: square, a one-pixel border that darkens on hover and turns blue with the keyboard.
void PrefField(const Rect& r, const std::string& text, const char* cue, const Palette& p, bool focused) {
    const ControlColors c = Controls(p);
    Fill(r, c.field);
    Frame(r, focused ? kFocusBlue : r.In(g_mx, g_my) ? c.fieldHot : c.fieldBorder);
    const float tx = r.x + S(5), ty = TextY(r);
    // Typing goes at the end; an input method's composition shows there until it commits.
    const std::string shown = focused ? text + g_preedit : text;
    if (shown.empty() && cue) DrawText(Font::Normal, cue, tx, ty, p.sub, r.w - S(10));
    if (!shown.empty()) DrawText(Font::Normal, shown, tx, ty, c.text, r.w - S(10));
    if (focused) DrawComposition(shown, text.size(), tx, ty, tx, r.R() - S(5), p.accent, c.text);
}

// The settings tree's scroll bar, as Windows' classic one: arrows at the ends and a thumb sized to the page.
void PrefScrollBar(const Rect& r, float scroll, float content, const Palette& p) {
    const uint32_t track = p.dark ? 0x171717 : 0xF0F0F0, thumb = p.dark ? 0x4D4D4D : 0xCDCDCD,
                   thumbHot = p.dark ? 0x7A7A7A : 0xA6A6A6, arrow = p.dark ? 0x999999 : 0x606060;
    Fill(r, track);
    const float a = r.w;
    for (int end = 0; end < 2; ++end) {
        const float cx = r.x + r.w / 2, cy = end ? r.B() - a / 2 : r.y + a / 2, d = S(3.5f);
        const float s = end ? 1 : -1;
        Polygon({{cx - d, cy - s * d / 2}, {cx + d, cy - s * d / 2}, {cx, cy + s * d / 2}}, arrow);
    }
    const float travel = r.h - 2 * a, h = std::max(S(17), travel * r.h / std::max(content, r.h));
    const float y = r.y + a + (content > r.h ? (travel - h) * scroll / (content - r.h) : 0);
    g_prefs.thumb = {r.x + S(2), y, r.w - S(4), h};
    Fill(g_prefs.thumb, g_prefs.thumbDrag || g_prefs.thumb.In(g_mx, g_my) ? thumbHot : thumb);
}

// The window, as the Windows build's (app_tweaks.cpp): the pages as a tree on the left, under their group
// captions with All settings and Changed settings, and on the right every setting of the page or group chosen
// as one tree, under its page and heading, an on/off one as a check box and the rest as "Label : value". A
// change applies at once through SetPref; Cancel, Escape and the close box put back what the panel changed
// since it opened or since Apply, and OK keeps it.
enum class TreeKind { Node, Setting, Link };
struct TreeRow {
    TreeKind kind = TreeKind::Node;
    int index = -1;              // Setting: a kPrefs index; Link: page * kTreeLinks + link; Node: its page
    const char* name = nullptr;  // Node: the page's or heading's name
    int depth = 0;
    bool operator==(const TreeRow& o) const { return kind == o.kind && index == o.index && name == o.name; }
};
constexpr int kTreeGroup = 1000;  // a page-tree group's id: this plus its first page
constexpr int kTreeChanged = 2000;   // the page tree's Changed settings
constexpr int kTreeLinks = (int)std::size(kPrefPages[0].links);
const char* const kButtons[] = {"Reset all", "Reset page", "OK", "Cancel", "Apply"};
struct TreePanel {
    int choice = 0;           // the page-tree row chosen: a page, kTreeGroup plus a group's first page, or kTreeChanged
    int first = 0, last = 0;  // the pages it shows; 0 is every page
    bool changed = false;     // Changed settings: every page's settings that differ from their defaults
    std::vector<int> changedList;  // what differed when Changed settings was chosen, so a reset stays listed
    TreeRow selected;
    bool hasSelection = false;
    int focus = 0;            // which has the keys: 0 the settings, 1 the pages, 2 + n button n
    bool reverting = false;
    std::vector<std::pair<int, const char*>> closed;  // collapsed rows: page and name; a group is (its id, null)
    std::vector<std::pair<int, double>> before;  // what the panel changed, oldest first, with its value before
    std::vector<TreeRow> rows;                // as last drawn
    std::vector<std::pair<Rect, int>> pageRows;  // as last drawn: a row of the page tree and its id
    float rowH = 0;
    Rect pageList, settings, help, button[std::size(kButtons)], dropBox;
} g_tree;

// The second reset names what the tree lists, so it is never confused with Reset all.
const char* TreeResetLabel() {
    if (!g_prefs.search.empty() || g_tree.changed || g_tree.choice == 0) return "Reset shown";
    return g_tree.first == g_tree.last ? "Reset page" : "Reset group";
}
const char* TreeButtonLabel(int i) { return i == 1 ? TreeResetLabel() : kButtons[i]; }

// Every change made while the panel is open comes through SetPref, which tells this the value it had before
// the panel first changed it.
void TreeRemember(int pref) {
    if (g_kind != Kind::Prefs || g_tree.reverting) return;
    for (const auto& b : g_tree.before)
        if (b.first == pref) return;
    g_tree.before.push_back({pref, kPrefs[pref].get()});
}

// An open drop-down's list under its box (or above it, where the window ends first), the current
// choice and the one under the mouse in the system highlight.
void DrawDropList(const Palette& p) {
    if (g_prefs.dropped == -1) return;
    const Pref& t = kPrefs[g_prefs.dropped];
    const int count = (int)t.max + 1, selected = (int)std::lround(t.get());
    const Rect box = g_tree.dropBox;
    if (box.w <= 0 || box.B() <= g_prefs.scrollArea.y || box.y >= g_prefs.scrollArea.B()) {  // scrolled away
        g_prefs.dropped = -1;
        return;
    }
    const ControlColors c = Controls(p);
    const float itemH = LineHeight(Font::Normal) + S(4);
    Rect list{box.x, box.B() + S(1), box.w, itemH * count + S(2)};
    if (list.B() > g_prefs.client.B() && box.y - list.h - S(1) >= g_prefs.client.y) list.y = box.y - list.h - S(1);
    g_prefs.dropList = list;
    Fill(list, c.field);
    Frame(list, p.dark ? 0x9B9B9B : 0x646464);
    for (int i = 0; i < count; ++i) {
        const Rect r{list.x + S(1), list.y + S(1) + i * itemH, list.w - S(2), itemH};
        const bool lit = g_prefs.dropHover >= 0 ? i == g_prefs.dropHover : i == selected;
        if (lit) Fill(r, kFocusBlue);
        const char* name = t.choices[i];
        DrawText(Font::Normal, name, r.x + S(4), TextY(r), lit ? 0xFFFFFF : c.text, r.w - S(8));
    }
}

void ClampPrefsScroll();

bool TreeListed(int page) {
    return g_tree.first == 0 ? page > 0 : page >= g_tree.first && page <= g_tree.last;
}

// The last page of the group that starts at `first`.
int TreeGroupEnd(int first) {
    int last = first;
    while (last + 1 < (int)std::size(kPrefPages) && !kPrefPages[last + 1].group) ++last;
    return last;
}

void TreeChoose(int id) {
    g_tree.choice = id;
    g_tree.changed = id == kTreeChanged;
    g_tree.first = g_tree.changed ? 0 : id >= kTreeGroup ? id - kTreeGroup : id;
    g_tree.last = g_tree.changed ? 0 : id >= kTreeGroup ? TreeGroupEnd(g_tree.first) : id;
    g_tree.changedList.clear();
    for (int i = 0; i < (int)std::size(kPrefs) && g_tree.changed; ++i)
        if (Changed(kPrefs[i])) g_tree.changedList.push_back(i);
    g_prefs.search.clear();  // choosing a page ends the filter
    g_prefs.scroll = 0;
    g_tree.hasSelection = false;
}

bool TreeClosed(int page, const char* name) {
    return std::find(g_tree.closed.begin(), g_tree.closed.end(), std::pair{page, name}) != g_tree.closed.end();
}
void TreeToggle(int page, const char* name) {
    auto it = std::find(g_tree.closed.begin(), g_tree.closed.end(), std::pair{page, name});
    if (it == g_tree.closed.end()) g_tree.closed.push_back({page, name});
    else g_tree.closed.erase(it);
}

const PrefLink& TreeLink(int id) { return kPrefPages[id / kTreeLinks].links[id % kTreeLinks]; }
bool TreeLinkUsable(int id) { return (!TreeLink(id).shown || TreeLink(id).shown()) && LinkEnabled(TreeLink(id)); }

// The filter's words, folded case, and the rank of one searchable text: 0 a start with the whole filter,
// 1 a word that starts with it, 2 any match, -1 none, as the Windows build's RankMatches ranks them.
struct TreeQuery {
    std::wstring text;
    std::vector<std::wstring> words;
};
TreeQuery ParseTreeQuery(const std::wstring& raw) {
    const std::wstring folded = textcase::Fold(raw);
    TreeQuery q;
    size_t at = 0;
    while (at < folded.size()) {
        while (at < folded.size() && folded[at] == L' ') ++at;
        size_t end = folded.find(L' ', at);
        if (end == std::wstring::npos) end = folded.size();
        if (end > at) q.words.push_back(folded.substr(at, end - at));
        at = end;
    }
    for (const auto& word : q.words) {
        if (!q.text.empty()) q.text += L" ";
        q.text += word;
    }
    return q;
}
int TreeSearchRank(const std::wstring& text, const TreeQuery& q) {
    for (const auto& word : q.words)
        if (text.find(word) == std::wstring::npos) return -1;
    if (q.words.empty() || text.starts_with(q.text)) return 0;
    for (size_t at = text.find(q.words[0]); at != std::wstring::npos; at = text.find(q.words[0], at + 1))
        if (at == 0 || !std::iswalnum(text[at - 1])) return 1;
    return 2;
}

struct TreePick {
    TreeKind kind = TreeKind::Setting;  // Setting or Link
    int index = -1;                     // a kPrefs index, or page * kTreeLinks + link
    int page = 0;
};

// The rows the tree lists, collapsed or not: the pages chosen in the registry's order, or with a filter
// every matching setting and page link, best first as RankMatches ranks them.
std::vector<TreePick> TreePicks() {
    std::vector<TreePick> picks;
    const bool searching = !g_prefs.search.empty();
    if (searching) {
        const TreeQuery q = ParseTreeQuery(g_prefs.search);
        std::vector<TreePick> all;
        std::vector<std::wstring> texts;
        for (int i = 0; i < (int)std::size(kPrefs); ++i) {
            const Pref& t = kPrefs[i];
            if (!PrefShown(t)) continue;
            all.push_back({TreeKind::Setting, i, PlaceOf(i).page});
            texts.push_back(textcase::Fold(compat::Widen(
                (std::string(t.label) + " " + t.page + " " + (t.key ? t.key : "") + " " + t.help).c_str())));
        }
        for (int page = 1; page < (int)std::size(kPrefPages) && !g_tree.changed; ++page)
            for (int l = 0; l < kTreeLinks; ++l)
                if (const PrefLink& link = kPrefPages[page].links[l]; link.label) {
                    all.push_back({TreeKind::Link, page * kTreeLinks + l, page});
                    texts.push_back(textcase::Fold(compat::Widen(
                        (std::string(link.label) + " " + kPrefPages[page].name).c_str())));
                }
        std::vector<std::pair<int, int>> ranked;  // rank, all index
        for (int n = 0; n < (int)all.size(); ++n) {
            const TreePick& pick = all[n];
            if (pick.kind == TreeKind::Setting && g_tree.changed &&
                std::find(g_tree.changedList.begin(), g_tree.changedList.end(), pick.index) == g_tree.changedList.end())
                continue;
            if (const int rank = TreeSearchRank(texts[n], q); rank >= 0) ranked.push_back({rank, n});
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& r : ranked) picks.push_back(all[r.second]);
    } else {
        for (int page = 1; page < (int)std::size(kPrefPages); ++page) {
            if (!TreeListed(page)) continue;
            for (int i = 0; i < (int)std::size(kPrefs); ++i) {
                const Pref& t = kPrefs[i];
                if (!PrefShown(t) || PlaceOf(i).page != page) continue;
                if (g_tree.changed && std::find(g_tree.changedList.begin(), g_tree.changedList.end(), i) == g_tree.changedList.end())
                    continue;
                picks.push_back({TreeKind::Setting, i, page});
            }
            for (int l = 0; l < kTreeLinks && !g_tree.changed; ++l)
                if (kPrefPages[page].links[l].label) picks.push_back({TreeKind::Link, page * kTreeLinks + l, page});
        }
    }
    return picks;
}

// Each page under its name (one page alone needs none), its settings under their headings and its links
// last, leaving out what a collapsed row holds. Changed settings has no links, and a setting reset there
// stays listed until the view is chosen again, so the tree doesn't shift under the keyboard.
std::vector<TreeRow> TreeRows() {
    const bool searching = !g_prefs.search.empty();
    const bool onePage = !searching && g_tree.first > 0 && g_tree.first == g_tree.last;
    // Each page in turn: in their order, or filtered, the page of the best match first and each page's
    // rows best first, so Down from the filter reaches the best match.
    std::vector<TreePick> picks = TreePicks();
    std::vector<int> pages, order(std::size(kPrefPages), INT_MAX);
    for (int page = 1; page < (int)std::size(kPrefPages) && !searching; ++page) order[page] = (int)pages.size(), pages.push_back(page);
    for (const TreePick& pick : picks)
        if (searching && pick.page > 0 && order[pick.page] == INT_MAX)
            order[pick.page] = (int)pages.size(), pages.push_back(pick.page);
    std::stable_sort(picks.begin(), picks.end(),
                     [&](const TreePick& a, const TreePick& b) { return order[a.page] < order[b.page]; });
    std::vector<TreeRow> rows;
    size_t at = 0;
    for (int page : pages) {
        const size_t from = at;
        while (at < picks.size() && picks[at].page == page) ++at;
        if (from == at) continue;
        int depth = 0;
        if (!onePage) {
            rows.push_back({TreeKind::Node, page, kPrefPages[page].name, 0});
            if (!searching && TreeClosed(page, kPrefPages[page].name)) continue;
            depth = 1;
        }
        const char* lastHeading = nullptr;
        int under = depth;
        bool hidden = false;
        for (size_t n = from; n < at; ++n) {
            const TreePick& pick = picks[n];
            if (pick.kind == TreeKind::Link) {
                rows.push_back({TreeKind::Link, pick.index, nullptr, depth});
                continue;
            }
            const int i = pick.index;
            if (!searching) {
                const char* heading = PlaceOf(i).heading;
                if (heading && heading != lastHeading) {
                    rows.push_back({TreeKind::Node, page, heading, depth});
                    hidden = TreeClosed(page, heading);
                    under = depth + 1;
                }
                lastHeading = heading;
            }
            if (!hidden) rows.push_back({TreeKind::Setting, i, nullptr, under});
        }
    }
    return rows;
}

std::string TreeText(const TreeRow& row) {
    if (row.kind == TreeKind::Node) return row.name;
    if (row.kind == TreeKind::Link) return TreeLink(row.index).label;
    const Pref& t = kPrefs[row.index];
    if (t.type == PrefType::Bool) return t.label;
    const std::string value = t.type == PrefType::Float ? NumberWithUnit(t, t.get()) : PrefText(t, t.get());
    return std::string(t.label) + " : " + value;
}

int TreeSelectedRow() {
    if (!g_tree.hasSelection) return -1;
    for (size_t n = 0; n < g_tree.rows.size(); ++n)
        if (g_tree.rows[n] == g_tree.selected) return (int)n;
    return -1;
}

bool TreeButtonEnabled(int button) {
    auto changed = [](int i) { return Changed(kPrefs[i]); };
    switch (button) {
        case 0:  // Reset all
            for (int i = 0; i < (int)std::size(kPrefs); ++i)
                if (PrefShown(kPrefs[i]) && changed(i)) return true;
            return false;
        case 1:  // Reset page, group or shown
            for (const TreePick& pick : TreePicks())
                if (pick.kind == TreeKind::Setting && changed(pick.index)) return true;
            return false;
        case 4: return !g_tree.before.empty();  // Apply
        default: return true;
    }
}

constexpr const char* kHelpHint =
    " Double-click a setting or press Enter to change it, Delete to reset it, Esc to cancel and Ctrl+Enter for OK.";
constexpr const char* kChangedAbout = "Every setting that differs from its default, under its page.";

// How many settings and linked actions the filter found, and the keys that use the list.
std::string SearchSummary(int settings, int links) {
    std::string text;
    if (settings) text = std::to_string(settings) + (settings == 1 ? " setting" : " settings");
    if (links) {
        if (!text.empty()) text += " and ";
        text += std::to_string(links) + (links == 1 ? " action" : " actions");
    }
    return text + (settings + links == 1 ? " matches the filter." : " match the filter.") +
           " Down goes to the best match; Escape clears the filter.";
}

// The line under the settings: the chosen setting's help and default, or what the chosen page holds.
std::string TreeHelp() {
    const bool searching = !g_prefs.search.empty();
    if (g_tree.rows.empty())
        return searching ? "No setting or action matches the filter. Escape clears the filter."
               : g_tree.changed ? "No setting differs from its default."
                                   : "These settings have windows of their own.";
    const int n = TreeSelectedRow();
    if (n >= 0 && g_tree.rows[n].kind == TreeKind::Setting) return HelpText(g_tree.rows[n].index, searching);
    if (n < 0 && searching) {
        int settings = 0, links = 0;
        for (const TreePick& pick : TreePicks()) {
            if (pick.kind == TreeKind::Setting) ++settings;
            else if (pick.kind == TreeKind::Link) ++links;
        }
        return SearchSummary(settings, links);
    }
    if (n < 0 && g_tree.changed && !searching) return std::string(kChangedAbout) + kHelpHint;
    // The chosen heading's or link's page, else the pages chosen: one, every one (0), or a group (-1).
    int page = searching ? 0 : g_tree.choice >= kTreeGroup ? -1 : g_tree.first;
    if (n >= 0)
        page = g_tree.rows[n].kind == TreeKind::Link ? g_tree.rows[n].index / kTreeLinks : g_tree.rows[n].index;
    std::string text;
    if (page >= 0) {
        text = kPrefPages[page].about;
    } else {  // a group: the pages it holds
        for (int p = g_tree.first; p <= g_tree.last; ++p)
            text += std::string(p == g_tree.first ? "" : p == g_tree.last ? " and " : ", ") + kPrefPages[p].name;
        text += ".";
    }
    if (n < 0) text += kHelpHint;
    return text;
}

// The lines the help under the tree takes at `width`: the most of every setting's help (as a filter shows
// it, the longer) and every page's line, so the tree keeps its size as the choice moves. Wrapping them all
// measures thousands of words, so the count is kept for one width and font.
int TreeHelpLines(float width) {
    static float knownWidth = -1, knownSample = -1;
    static int known = 0;
    const float sample = TextWidth(Font::Normal, "The quick brown fox jumps over the lazy dog");
    if (width != knownWidth || sample != knownSample) {
        knownWidth = width;
        knownSample = sample;
        known = 0;
        for (int i = 0; i < (int)std::size(kPrefs); ++i)
            if (PrefShown(kPrefs[i])) known = std::max(known, (int)Wrap(Font::Normal, HelpText(i, true), width).size());
        for (const PrefPage& page : kPrefPages)
            known = std::max(known, (int)Wrap(Font::Normal, std::string(page.about) + kHelpHint, width).size());
        known = std::max(known, (int)Wrap(Font::Normal, std::string(kChangedAbout) + kHelpHint, width).size());
        known = std::max(known, (int)Wrap(Font::Normal, SearchSummary(999, 99), width).size());
    }
    return known;
}

// A tree's open or closed mark, in the space before the row's text.
void TreeChevron(float x, const Rect& r, bool open, uint32_t rgb) {
    const float cx = x + S(8), cy = std::round(r.y + r.h / 2), d = S(3.5f), w = std::max(1.0f, S(1));
    if (open) {
        ThickLine(cx - d, cy - d / 2, cx, cy + d / 2, w, rgb);
        ThickLine(cx, cy + d / 2, cx + d, cy - d / 2, w, rgb);
    } else {
        ThickLine(cx - d / 2, cy - d, cx + d / 2, cy, w, rgb);
        ThickLine(cx + d / 2, cy, cx - d / 2, cy + d, w, rgb);
    }
}

// The page tree: each group's caption over its pages, then All settings and Changed settings, in bold
// where settings differ from their defaults.
void DrawPageTree(const Palette& p, const ControlColors& c) {
    const Rect& list = g_tree.pageList;
    Fill(list, c.field);
    Frame(list, c.fieldBorder);
    int changed[std::size(kPrefPages)] = {}, total = 0;
    for (int i = 0; i < (int)std::size(kPrefs); ++i)
        if (PrefShown(kPrefs[i]) && Changed(kPrefs[i])) ++changed[PlaceOf(i).page], ++total;
    g_tree.pageRows.clear();
    const float rh = g_tree.rowH;
    float y = list.y + S(2);
    SDL_Rect clip{(int)list.x + 1, (int)list.y + 1, (int)list.w - 2, (int)list.h - 2};
    SDL_SetRenderClipRect(g.renderer, &clip);
    auto row = [&](int id, const char* text, int depth, bool parent, bool bold) {
        const Rect r{list.x + 1, y, list.w - 2, rh};
        const bool on = id == g_tree.choice;
        if (on) Fill(r, p.select);
        const float x = r.x + S(4) + depth * S(16);
        if (parent) TreeChevron(x, r, !TreeClosed(id, nullptr), on ? p.selectText : p.sub);
        DrawText(bold ? Font::Bold : Font::Normal, text, x + S(16), TextY(r), on ? p.selectText : p.text, r.R() - x - S(20));
        g_tree.pageRows.push_back({r, id});
        y += rh;
    };
    bool open = true;
    int depth = 0;
    for (int page = 1; page < (int)std::size(kPrefPages); ++page) {
        if (kPrefPages[page].group) {
            int group = 0;
            for (int q = page; q <= TreeGroupEnd(page); ++q) group += changed[q];
            row(kTreeGroup + page, kPrefPages[page].group, 0, true, group > 0);
            open = !TreeClosed(kTreeGroup + page, nullptr);
            depth = 1;
        }
        if (open) row(page, kPrefPages[page].name, depth, false, changed[page] > 0);
    }
    row(0, "All settings", 0, false, total > 0);  // last, as the tree's widest view
    row(kTreeChanged, "Changed settings", 0, false, total > 0);
    SDL_SetRenderClipRect(g.renderer, nullptr);
}

void DrawSettingsTree(const Palette& p, const ControlColors& c) {
    const Rect& box = g_tree.settings;
    Fill(box, c.field);
    Frame(box, c.fieldBorder);
    const float rh = g_tree.rowH;
    const Rect inner{box.x + 1, box.y + 1, box.w - 2, box.h - 2};
    g_prefs.scrollArea = inner;
    g_prefs.contentH = g_tree.rows.size() * rh + S(4);
    g_prefs.scrollBar = {};
    if (g_prefs.contentH > inner.h) g_prefs.scrollBar = {inner.R() - S(17), inner.y, S(17), inner.h};
    const float width = inner.w - g_prefs.scrollBar.w;
    const int current = TreeSelectedRow();
    if (current < 0) g_tree.hasSelection = false;  // its row went with a filter or a collapse
    if (g_prefs.reveal && current >= 0) {
        const float top = S(2) + current * rh;
        if (top < g_prefs.scroll) g_prefs.scroll = top;
        else if (top + rh > g_prefs.scroll + inner.h) g_prefs.scroll = top + rh - inner.h;
    }
    g_prefs.reveal = false;
    ClampPrefsScroll();
    g_tree.dropBox = {};
    SDL_Rect clip{(int)inner.x, (int)inner.y, (int)width, (int)inner.h};
    SDL_SetRenderClipRect(g.renderer, &clip);
    for (size_t n = 0; n < g_tree.rows.size(); ++n) {
        const TreeRow& row = g_tree.rows[n];
        const Rect r{inner.x, inner.y + S(2) + n * rh - g_prefs.scroll, width, rh};
        if (r.B() <= inner.y || r.y >= inner.B()) continue;
        const bool on = (int)n == current;
        if (on) Fill(r, p.select);
        const uint32_t ink = on ? p.selectText : row.kind == TreeKind::Link && !TreeLinkUsable(row.index) ? p.faint : p.text;
        float x = r.x + S(4) + row.depth * S(16);
        if (row.kind == TreeKind::Node)
            TreeChevron(x, r, !g_prefs.search.empty() || !TreeClosed(row.index, row.name), on ? p.selectText : p.sub);
        x += S(16);
        Font font = Font::Normal;
        if (row.kind == TreeKind::Setting) {
            const Pref& t = kPrefs[row.index];
            if (Changed(t)) font = Font::Bold;
            if (t.type == PrefType::Bool) {
                DrawCheck({x, r.y, S(14), r.h}, "", t.get() != 0 ? 1 : 0, p);
                x += S(20);
            }
            if (g_prefs.editing == row.index) {  // the number typed in place
                const std::string label = std::string(t.label) + " : ";
                DrawText(font, label, x, TextY(r), ink);
                const float fx = x + TextWidth(font, label);
                PrefField({fx, r.y + S(1), std::min(S(120), r.R() - fx - S(4)), r.h - S(2)}, g_prefs.editText, nullptr, p, true);
                continue;
            }
            if (g_prefs.dropped == row.index)
                g_tree.dropBox = {x, r.y, std::clamp(TextWidth(font, TreeText(row)), S(200), std::max(S(200), r.R() - x)), r.h};
        }
        DrawText(font, TreeText(row), x, TextY(r), ink, r.R() - x - S(4));
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);
    if (g_prefs.scrollBar.w > 0) PrefScrollBar(g_prefs.scrollBar, g_prefs.scroll, g_prefs.contentH, p);
}

void DrawPrefs(const Palette& p) {
    // A value put back by hand, here or from a menu, leaves Cancel nothing to undo and Apply nothing to keep.
    std::erase_if(g_tree.before, [](const std::pair<int, double>& b) { return std::fabs(kPrefs[b.first].get() - b.second) < 1e-9; });
    if (g_tree.focus >= 2 && !TreeButtonEnabled(g_tree.focus - 2)) g_tree.focus = 0;
    const Rect out = OutputRect();
    Fill(out, p.bg, 190);
    const float captionH = S(31);
    const float cw = out.w - 2, ch = out.h - captionH - 2;
    Rect& panel = g_prefs.panel = {std::round(out.x + (out.w - cw - 2) / 2), std::round(out.y + (out.h - ch - captionH - 2) / 2), cw + 2, ch + captionH + 2};
    Fill(panel, p.surface);
    Frame(panel, p.dark ? 0x505050 : 0xA0A0A0);
    const Rect caption = g_prefs.caption = {panel.x + 1, panel.y + 1, panel.w - 2, captionH};
    Fill(caption, p.dark ? p.surface : 0xFFFFFF);
    const bool searching = !g_prefs.search.empty();
    const char* name = g_tree.changed                    ? "Changed settings"
                       : searching || g_tree.choice == 0 ? "All settings"
                       : g_tree.choice >= kTreeGroup ? kPrefPages[g_tree.first].group
                                                           : kPrefPages[g_tree.first].name;
    DrawText(Font::Menu, std::string("Preferences: ") + name, caption.x + S(12), TextY(caption, Font::Menu), p.dark ? p.text : 0x000000);
    const Rect x = g_prefs.captionClose = {caption.R() - S(46), caption.y, S(46), caption.h};
    const bool closeHot = x.In(g_mx, g_my);
    if (closeHot) Fill(x, 0xC42B1C);
    DrawFluentIcon("dismiss", x.x + x.w / 2, x.y + x.h / 2, S(10), closeHot ? 0xFFFFFF : p.dark ? p.text : 0x000000);
    const Rect c = g_prefs.client = {panel.x + 1, caption.B(), panel.w - 2, ch};

    const ControlColors colors = Controls(p);
    g_tree.rowH = LineHeight(Font::Normal) + S(6);
    const float pad = S(8), gap = S(6), buttonW = S(84), resetW = S(90), buttonH = S(26), fieldH = S(24);
    const float navW = std::clamp(std::round(c.w / 4), S(164), S(230)), by = c.B() - pad - buttonH;
    g_tree.pageList = {c.x + pad, c.y + pad, navW, std::max(S(60), c.h - 2 * pad)};
    DrawPageTree(p, colors);
    const float x0 = g_tree.pageList.R() + pad, width = std::max(S(120), c.R() - x0 - pad);
    const float labelW = TextWidth(Font::Normal, "Filter:") + S(2), lineH = LineHeight(Font::Normal);
    DrawText(Font::Normal, "Filter:", x0, c.y + pad + std::round((fieldH - lineH) / 2), p.text);
    g_prefs.searchBox = {x0 + labelW + gap, c.y + pad, width - labelW - gap, fieldH};
    PrefField(g_prefs.searchBox, Utf8(g_prefs.search), "Settings and actions", p, g_prefs.editing < 0 && g_prefs.dropped == -1);
    // The help's room: its tallest, or more for an extra it wasn't measured for, but at most eight lines,
    // so a large font still leaves the tree room.
    g_tree.rows = TreeRows();
    const auto help = Wrap(Font::Normal, TreeHelp(), width);
    const int lines = std::min(8, std::max(TreeHelpLines(width), (int)help.size()));
    const float helpH = lineH * lines, helpY = by - pad - helpH, treeY = c.y + pad + fieldH + pad;
    g_tree.settings = {x0, treeY, width, std::max(S(60), helpY - gap - treeY)};
    DrawSettingsTree(p, colors);
    g_tree.help = {x0, helpY, width, helpH};
    for (int i = 0; i < std::min(lines, (int)help.size()); ++i) DrawText(Font::Normal, help[i], x0, helpY + i * lineH, p.sub, width);
    // Reset all and the view's reset under the settings; OK, Cancel and Apply at the right.
    g_tree.button[0] = {x0, by, resetW, buttonH};
    g_tree.button[1] = {x0 + resetW + gap, by, resetW, buttonH};
    for (int i = 4; i >= 2; --i) g_tree.button[i] = {c.R() - pad - buttonW - (4 - i) * (buttonW + gap), by, buttonW, buttonH};
    for (int i = 0; i < (int)std::size(kButtons); ++i)
        PrefButton(g_tree.button[i], TreeButtonLabel(i), p, TreeButtonEnabled(i), g_tree.focus == i + 2);
    DrawDropList(p);
}

void SetPref(const Pref& t, double v, bool roundToStep = true) {
    v = std::clamp(v, (double)t.min, (double)t.max);
    if (roundToStep && t.type == PrefType::Float) v = std::round(v / t.step) * t.step;
    if (std::fabs(v - t.get()) > 1e-6) {
        TreeRemember((int)(&t - kPrefs));
        t.set(v);
    }
    g.redraw = true;
}

void ClampPrefsScroll() {
    g_prefs.scroll = std::clamp(g_prefs.scroll, 0.0f, std::max(0.0f, g_prefs.contentH - g_prefs.scrollArea.h));
}

// A typed number goes in when Enter is pressed or the field is left, clamped to its range
// (CommitNumber); text that is not a number leaves the value as it was.
void CommitNumber() {
    if (g_prefs.editing < 0) return;
    const Pref& t = kPrefs[g_prefs.editing];
    char* end = nullptr;
    const double v = strtod(g_prefs.editText.c_str(), &end);
    if (end != g_prefs.editText.c_str()) SetPref(t, v);
    g_prefs.editing = -1;
    g_prefs.editText.clear();
    g.redraw = true;
}

// A press on the settings tree's scroll bar: the thumb drags, the arrows step, the track pages.
void ScrollBarDown(float x, float y) {
    const Rect& sb = g_prefs.scrollBar;
    if (g_prefs.thumb.In(x, y)) {
        g_prefs.thumbDrag = true;
        g_prefs.thumbGrab = y - g_prefs.thumb.y;
    } else if (y < sb.y + sb.w) g_prefs.scroll -= S(24);
    else if (y >= sb.B() - sb.w) g_prefs.scroll += S(24);
    else g_prefs.scroll += y < g_prefs.thumb.y ? -g_prefs.scrollArea.h : g_prefs.scrollArea.h;
    ClampPrefsScroll();
}

// Cancel, Escape and the close box: what the panel changed goes back, latest first, and it closes.
void TreeCancel() {
    const auto before = std::move(g_tree.before);
    g_tree.before.clear();
    g_tree.reverting = true;
    for (auto it = before.rbegin(); it != before.rend(); ++it) SetPref(kPrefs[it->first], it->second, false);
    g_tree.reverting = false;
    ClosePanel();
}

// Reset all covers every setting, Reset page/group/shown those the tree lists.
void TreeReset(bool all) {
    std::vector<int> targets;
    if (all) {
        for (int i = 0; i < (int)std::size(kPrefs); ++i)
            if (PrefShown(kPrefs[i]) && Changed(kPrefs[i])) targets.push_back(i);
    } else {
        for (const TreePick& pick : TreePicks())
            if (pick.kind == TreeKind::Setting && Changed(kPrefs[pick.index])) targets.push_back(pick.index);
    }
    for (int i : targets) SetPref(kPrefs[i], kPrefs[i].def);
    const int count = (int)targets.size();
    ShowMessage(count == 1 ? L"Reset 1 setting to its default." : L"Reset " + std::to_wstring(count) + L" settings to their defaults.");
}

void TreePress(int button) {
    if (!TreeButtonEnabled(button)) return;
    switch (button) {
        case 0: TreeReset(true); break;
        case 1: TreeReset(false); break;
        case 2:  // OK
            g_tree.before.clear();
            ClosePanel();
            break;
        case 3: TreeCancel(); break;
        case 4: g_tree.before.clear(); break;  // Apply
    }
}

// Double-click, Enter, Space or F2: an on/off setting flips, a choice opens its list, a number is typed in
// place, and a link runs (one that opens another panel closes this one, keeping what was changed).
void TreeActivate(const TreeRow& row) {
    if (row.kind == TreeKind::Link) {
        if (!TreeLinkUsable(row.index)) return;
        const PrefLink& link = TreeLink(row.index);
        if (!link.action) ClosePanel();
        link.open();
        return;
    }
    if (row.kind != TreeKind::Setting) return;
    const Pref& t = kPrefs[row.index];
    if (t.type == PrefType::Bool) {
        SetPref(t, t.get() != 0 ? 0 : 1);
    } else if (t.type == PrefType::Choice) {
        g_prefs.dropped = row.index;
        g_prefs.dropHover = -1;
    } else {
        g_prefs.editing = row.index;
        g_prefs.editText = NumberText(t.get());
    }
}

void TreeMouseDown(float x, float y, int clicks) {
    if (!g_prefs.panel.In(x, y) || g_prefs.captionClose.In(x, y)) return TreeCancel();
    for (const auto& [r, id] : g_tree.pageRows) {
        if (!r.In(x, y)) continue;
        g_tree.focus = 1;
        // A group's mark, or a double-click on it, opens or closes it; a click on the row chooses it.
        if (id >= kTreeGroup && (x < r.x + S(20) || clicks == 2)) TreeToggle(id, nullptr);
        else if (id != g_tree.choice || !g_prefs.search.empty()) TreeChoose(id);
        return;
    }
    for (int i = 0; i < (int)std::size(kButtons); ++i)
        if (g_tree.button[i].In(x, y)) return TreePress(i);
    if (g_prefs.scrollBar.w > 0 && g_prefs.scrollBar.In(x, y)) return ScrollBarDown(x, y);
    const Rect& tree = g_prefs.scrollArea;
    if (!tree.In(x, y)) return;
    g_tree.focus = 0;
    const int n = (int)std::floor((y - tree.y - S(2) + g_prefs.scroll) / g_tree.rowH);
    if (n < 0 || n >= (int)g_tree.rows.size()) return;
    const TreeRow row = g_tree.rows[n];
    g_tree.selected = row;
    g_tree.hasSelection = true;
    const float rx = tree.x + S(4) + row.depth * S(16);  // where the row's mark sits; its text starts S(16) on
    if (row.kind == TreeKind::Node) {
        if (x < rx + S(16) || clicks == 2) TreeToggle(row.index, row.name);
    } else if (row.kind == TreeKind::Setting && kPrefs[row.index].type == PrefType::Bool && x >= rx + S(16) &&
               x < rx + S(36)) {
        TreeActivate(row);  // the check box
    } else if (clicks == 2) {
        TreeActivate(row);
    }
}

// Up and Down move through the tree that has the keys (from the filter, to the first or last setting), Left
// and Right close and open a row (or go to the one over it), Enter, Space and F2 change the chosen setting,
// Delete resets it, Ctrl+Enter is OK, and Tab goes from the settings to the pages and on through the
// buttons. Escape clears the filter, then cancels.
void TreeKey(const SDL_KeyboardEvent& e) {
    auto& c = g_tree;
    const int current = TreeSelectedRow();
    const int count = (int)c.rows.size();
    auto select = [&](int n) {
        if (n < 0 || n >= count) return;
        c.selected = c.rows[n];
        c.hasSelection = true;
        g_prefs.reveal = true;
    };
    int page = 0;  // the chosen row of the page tree
    while (page < (int)c.pageRows.size() - 1 && c.pageRows[page].second != c.choice) ++page;
    switch (e.key) {
        case SDLK_TAB: {
            const int step = e.mod & SDL_KMOD_SHIFT ? -1 : 1, stops = 2 + (int)std::size(kButtons);
            int f = c.focus;
            for (int n = 0; n < stops; ++n) {
                f = (f + step + stops) % stops;
                if (f < 2 || TreeButtonEnabled(f - 2)) break;
            }
            c.focus = f;
            break;
        }
        case SDLK_ESCAPE:
            if (!g_prefs.search.empty()) {
                g_prefs.search.clear();
                c.hasSelection = false;
            } else {
                TreeCancel();
            }
            break;
        case SDLK_BACKSPACE:
            if (e.mod & SDL_KMOD_CTRL) g_prefs.search.clear();
            else if (!g_prefs.search.empty()) g_prefs.search.pop_back();
            g_prefs.scroll = 0;
            c.hasSelection = false;
            break;
        case SDLK_UP:
        case SDLK_DOWN: {
            const int d = e.key == SDLK_UP ? -1 : 1;
            if (c.focus == 1) {
                if (!c.pageRows.empty()) TreeChoose(c.pageRows[std::clamp(page + d, 0, (int)c.pageRows.size() - 1)].second);
            } else {
                c.focus = 0;
                if (current >= 0) {
                    select(std::clamp(current + d, 0, count - 1));
                } else {  // from the filter: the first match or action (going up, the last), not its page
                    int n = d > 0 ? 0 : count - 1;
                    while (n >= 0 && n < count && c.rows[n].kind == TreeKind::Node) n += d;
                    select(n >= 0 && n < count ? n : d > 0 ? 0 : count - 1);
                }
            }
            break;
        }
        case SDLK_LEFT:
        case SDLK_RIGHT: {
            const bool right = e.key == SDLK_RIGHT;
            if (c.focus == 1) {
                if (c.choice >= kTreeGroup && right == TreeClosed(c.choice, nullptr)) TreeToggle(c.choice, nullptr);
            } else if (current >= 0) {
                const TreeRow& row = c.rows[current];
                if (row.kind == TreeKind::Node && right == TreeClosed(row.index, row.name)) {
                    TreeToggle(row.index, row.name);
                } else if (!right && row.depth > 0) {
                    for (int n = current - 1; n >= 0; --n)
                        if (c.rows[n].kind == TreeKind::Node && c.rows[n].depth == row.depth - 1) {
                            select(n);
                            break;
                        }
                }
            }
            break;
        }
        case SDLK_RETURN:
        case SDLK_SPACE:
        case SDLK_F2:
            if (e.key == SDLK_RETURN && (e.mod & SDL_KMOD_CTRL)) TreePress(2);  // OK, wherever the keys are
            else if (c.focus >= 2) TreePress(c.focus - 2);
            else if (c.focus == 1) c.focus = 0;
            else if (current >= 0) TreeActivate(c.rows[current]);
            break;
        case SDLK_DELETE:
            if (current >= 0 && c.rows[current].kind == TreeKind::Setting)
                SetPref(kPrefs[c.rows[current].index], kPrefs[c.rows[current].index].def);
            break;
        case SDLK_PAGEUP: g_prefs.scroll -= g_prefs.scrollArea.h; break;
        case SDLK_PAGEDOWN: g_prefs.scroll += g_prefs.scrollArea.h; break;
        default: break;
    }
    ClampPrefsScroll();
    g.redraw = true;
}

void PrefsMouseDown(float x, float y, int clicks) {
    g.redraw = true;  // a list opens, a page changes or a value flips: show it on this frame
    // An open drop-down takes the click: a choice picks, anywhere else closes it.
    if (g_prefs.dropped != -1) {
        const int dropped = g_prefs.dropped;
        g_prefs.dropped = -1;
        const Rect& list = g_prefs.dropList;
        if (list.In(x, y)) {
            const int i = (int)((y - list.y - S(1)) / (LineHeight(Font::Normal) + S(4)));
            SetPref(kPrefs[dropped], std::clamp(i, 0, (int)kPrefs[dropped].max));
        }
        return;
    }
    CommitNumber();
    TreeMouseDown(x, y, clicks);
}

void PrefsMouseMove(float x, float y) {
    if (g_prefs.thumbDrag) {
        const Rect& sb = g_prefs.scrollBar;
        const float travel = sb.h - 2 * sb.w - g_prefs.thumb.h;
        if (travel > 0) g_prefs.scroll = (y - g_prefs.thumbGrab - sb.y - sb.w) / travel * (g_prefs.contentH - g_prefs.scrollArea.h);
        ClampPrefsScroll();
        g.redraw = true;
    }
    if (g_prefs.dropped != -1) {
        const Rect& list = g_prefs.dropList;
        const int hover = list.In(x, y) ? (int)((y - list.y - S(1)) / (LineHeight(Font::Normal) + S(4))) : -1;
        if (hover != g_prefs.dropHover) g_prefs.dropHover = hover, g.redraw = true;
    }
}

void PrefsMouseUp() { g_prefs.thumbDrag = false; }

// An open list takes Up, Down, Enter, Space and Escape, and a number being typed takes the keys; the rest
// go to the trees (TreeKey).
void PrefsKey(const SDL_KeyboardEvent& e) {
    if (g_prefs.dropped != -1) {
        const int count = (int)kPrefs[g_prefs.dropped].max + 1;
        int& at = g_prefs.dropHover;
        if (at < 0) at = (int)std::lround(kPrefs[g_prefs.dropped].get());
        if (e.key == SDLK_UP || e.key == SDLK_DOWN) {
            at = std::clamp(at + (e.key == SDLK_UP ? -1 : 1), 0, count - 1);
        } else if (e.key == SDLK_RETURN || e.key == SDLK_SPACE) {
            SetPref(kPrefs[g_prefs.dropped], at);
            g_prefs.dropped = -1;
        } else if (e.key == SDLK_ESCAPE) {
            g_prefs.dropped = -1;
        }
        g.redraw = true;
        return;
    }
    if (g_prefs.editing >= 0) {  // a number being typed
        if (e.key == SDLK_RETURN || e.key == SDLK_TAB) CommitNumber();
        else if (e.key == SDLK_ESCAPE) g_prefs.editing = -1, g_prefs.editText.clear();
        else if (e.key == SDLK_BACKSPACE && !g_prefs.editText.empty()) g_prefs.editText.pop_back();
        g.redraw = true;
        return;
    }
    TreeKey(e);
}

void PrefsText(const char* text) {
    if (g_prefs.dropped != -1) return;
    if (g_prefs.editing >= 0) {  // a number: digits, a sign and a point
        for (const char* c = text; *c; ++c)
            if (isdigit((unsigned char)*c) || *c == '.' || *c == '-' || *c == '+') g_prefs.editText += *c;
        g.redraw = true;
        return;
    }
    // Typing filters every page (within Changed settings, when that is chosen); Space changes the chosen row.
    // A filter never starts with a space: on the page tree, Space hands the keys to the settings (TreeKey)
    // before its text arrives here, and as a filter it would match nearly every setting.
    if (!strcmp(text, " ") && (g_tree.hasSelection || g_tree.focus >= 2 || g_prefs.search.empty())) return;
    g_prefs.search += compat::Widen(text);
    if (!g_tree.changed) g_tree.choice = g_tree.first = g_tree.last = 0;
    g_tree.focus = 0;
    g_tree.hasSelection = false;
    g_prefs.scroll = 0;
    g.redraw = true;
}

void PrefsWheel(float, float, float dy) {
    if (g_prefs.dropped != -1) return;
    g_prefs.scroll -= dy * S(60);
    ClampPrefsScroll();
}

}  // namespace

size_t PrefCount() { return std::size(kPrefs); }
bool PrefListed(int i) { return PrefShown(kPrefs[i]); }

PaletteCommand PrefCommand(int i) {
    const Pref& t = kPrefs[i];
    return {t.label, std::string("Preferences \xE2\x80\xBA ") + t.page, PrefText(t, t.get()), true, false};
}

std::wstring PrefSearchText(int i) {
    const Pref& t = kPrefs[i];
    return textcase::Fold(compat::Widen((std::string(t.label) + " " + t.page + " preferences " + (t.key ? t.key : "")).c_str()));
}

void RunPref(int i) {
    const Pref& t = kPrefs[i];
    if (t.type == PrefType::Bool) {
        SetPref(t, t.get() != 0 ? 0 : 1);
        ShowMessage(compat::Widen(t.label) + (t.get() != 0 ? L": on." : L": off."));
    } else {
        OpenPreferences();
        g_prefs.search = compat::Widen(t.label);
    }
}

const Ops kPrefsOps{
    .draw = DrawPrefs,
    .mouseDown = PrefsMouseDown,
    .mouseMove = PrefsMouseMove,
    .mouseUp = PrefsMouseUp,
    .wheel = PrefsWheel,
    .key = PrefsKey,
    .text = PrefsText,
    .typing = true,
};

}  // namespace lx::panel

namespace lx {
using namespace panel;

void OpenPreferences() {
    g_kind = Kind::Prefs;
    g_prefs.search.clear();
    g_prefs.scroll = 0;
    g_prefs.dropped = g_prefs.editing = -1;
    // It opens on All settings with every row open, as a new Windows window does.
    g_tree.choice = g_tree.first = g_tree.last = 0;
    g_tree.changed = false;
    g_tree.hasSelection = false;
    g_tree.focus = 0;
    g_tree.closed.clear();
    g_tree.before.clear();
    SDL_StartTextInput(g.window);  // typing filters
    g.redraw = true;
}

int CheckPreferenceTree();

// ReplayGain's page lists its three scans and Cancel scan, each usable only when it can run, and Enter on
// Cancel scan stops a scan without closing the panel.
int CheckPreferences() {
    const auto saved = g_prefs;
    const auto savedTree = g_tree;
    const auto kind = g_kind;
    const bool running = g.rgRunning, automatic = g.rgAuto, cancelled = g.rgCancel;
    OpenPreferences();
    int rg = 1;
    while (rg < (int)std::size(kPrefPages) - 1 && std::string_view(kPrefPages[rg].name) != "ReplayGain") ++rg;
    TreeChoose(rg);
    g.rgRunning = false;
    g.rgAuto = false;
    DrawPrefs(CurrentPalette());
    auto row = [&](int link) {
        for (size_t n = 0; n < g_tree.rows.size(); ++n)
            if (g_tree.rows[n].kind == TreeKind::Link && g_tree.rows[n].index == rg * kTreeLinks + link) return (int)n;
        return -1;
    };
    bool idle = row(0) >= 0 && row(1) >= 0 && row(2) >= 0 && row(3) >= 0 && !TreeLinkUsable(rg * kTreeLinks + 3) &&
                TreeLinkUsable(rg * kTreeLinks + 2) == replaygain::HasLibraryTracks();
    g.rgRunning = true;
    DrawPrefs(CurrentPalette());
    const bool active = !TreeLinkUsable(rg * kTreeLinks) && !TreeLinkUsable(rg * kTreeLinks + 1) &&
                        !TreeLinkUsable(rg * kTreeLinks + 2) && TreeLinkUsable(rg * kTreeLinks + 3);
    if (row(3) >= 0) {
        g_tree.selected = g_tree.rows[row(3)];
        g_tree.hasSelection = true;
    }
    SDL_KeyboardEvent key{};
    key.key = SDLK_RETURN;
    PrefsKey(key);
    const bool keyboard = g.rgCancel && g_kind == Kind::Prefs;
    g.rgRunning = running;
    g.rgAuto = automatic;
    g.rgCancel = cancelled;
    g_prefs = saved;
    g_tree = savedTree;
    g_kind = kind;
    if (kind != Kind::Prefs) SDL_StopTextInput(g.window);
    printf("%s ReplayGain Preferences lists three scans and Cancel scan, each usable only when it can run\n",
           idle && active ? "ok  " : "FAIL");
    printf("%s ReplayGain Preferences cancels a scan from the keys without closing the panel\n", keyboard ? "ok  " : "FAIL");
    return (!idle || !active) + !keyboard + CheckPreferenceTree();
}

// The page tree's groups over their pages, a layout that fits, a check box that Space flips at once, Escape
// (Cancel) putting it back, Apply keeping it, a filter over every page, and Changed settings.
int CheckPreferenceTree() {
    const auto saved = g_prefs;
    const auto savedTree = g_tree;
    const auto kind = g_kind;
    int pref = 0;
    while (pref < (int)std::size(kPrefs) - 1 && !(kPrefs[pref].key && !strcmp(kPrefs[pref].key, "group_albums"))) ++pref;
    const bool albumsBefore = Cfg().groupAlbums;
    OpenPreferences();
    DrawPrefs(CurrentPalette());
    size_t groups = 0;
    for (const PrefPage& page : kPrefPages) groups += page.group != nullptr;
    const auto& rows = g_tree.pageRows;
    // Each group's caption over its pages, then All settings and Changed settings.
    bool fits = rows.size() == std::size(kPrefPages) + groups + 1 && rows.front().second == kTreeGroup + 1 &&
                rows[rows.size() - 2].second == 0 && rows.back().second == kTreeChanged && !g_tree.rows.empty() &&
                g_tree.rows.front().kind == TreeKind::Node && g_tree.settings.B() <= g_tree.help.y &&
                g_tree.help.B() <= g_tree.button[0].y && g_tree.pageList.R() < g_tree.settings.x &&
                g_tree.button[0].R() <= g_tree.button[1].x;
    float right = g_tree.button[1].R();
    for (int i = 2; i < (int)std::size(kButtons); ++i) {
        fits &= g_tree.button[i].x >= right && g_tree.button[i].R() <= g_prefs.client.R();
        right = g_tree.button[i].R();
    }
    printf("%s Preferences lays out its page tree, settings tree, help and five buttons without overlap\n",
           fits ? "ok  " : "FAIL");
    auto chooseAlbums = [&] {
        OpenPreferences();
        TreeChoose(PlaceOf(pref).page);
        g_tree.selected = {TreeKind::Setting, pref};
        g_tree.hasSelection = true;
        DrawPrefs(CurrentPalette());
    };
    SDL_KeyboardEvent key{};
    chooseAlbums();
    const bool listed = TreeSelectedRow() >= 0 && TreeText(g_tree.rows[TreeSelectedRow()]) == kPrefs[pref].label &&
                        TreeButtonLabel(1) == std::string("Reset page");
    key.key = SDLK_SPACE;
    PrefsKey(key);
    const bool flipped = Cfg().groupAlbums != albumsBefore && g_tree.before.size() == 1 && TreeButtonEnabled(4);
    key.key = SDLK_ESCAPE;
    PrefsKey(key);
    const bool cancelled = Cfg().groupAlbums == albumsBefore && g_kind != Kind::Prefs;
    chooseAlbums();
    key.key = SDLK_SPACE;
    PrefsKey(key);
    TreePress(4);  // Apply
    const bool applyOff = !TreeButtonEnabled(4);
    key.key = SDLK_ESCAPE;
    PrefsKey(key);
    const bool applied = applyOff && Cfg().groupAlbums != albumsBefore && g_kind != Kind::Prefs;
    chooseAlbums();
    key.key = SDLK_SPACE;
    PrefsKey(key);
    key.key = SDLK_RETURN;
    key.mod = SDL_KMOD_LCTRL;
    PrefsKey(key);  // Ctrl+Enter: OK
    key.mod = SDL_KMOD_NONE;
    const bool okay = Cfg().groupAlbums == albumsBefore && g_kind != Kind::Prefs;
    printf("%s Preferences flips a check box with Space, Escape puts it back, and Apply and Ctrl+Enter keep it\n",
           listed && flipped && cancelled && applied && okay ? "ok  " : "FAIL");
    OpenPreferences();
    PrefsText("crossfade");
    DrawPrefs(CurrentPalette());
    bool filtered = g_tree.choice == 0 && !g_tree.rows.empty() && TreeButtonLabel(1) == std::string("Reset shown") &&
                    TreeHelp().find("match the filter. Down goes to the best match; Escape clears the filter.") != std::string::npos;
    for (const TreeRow& row : g_tree.rows) filtered &= row.kind != TreeKind::Link && (row.kind != TreeKind::Node || row.depth == 0);
    key.key = SDLK_DOWN;  // from the filter: the first match, not its page
    PrefsKey(key);
    filtered &= TreeSelectedRow() >= 0 && g_tree.rows[TreeSelectedRow()].kind == TreeKind::Setting;
    // The best match leads even when other pages' help mentions the words: their pages come after its page.
    OpenPreferences();
    PrefsText("seek bar");
    DrawPrefs(CurrentPalette());
    PrefsKey(key);
    const int seek = TreeSelectedRow();
    filtered &= seek >= 0 && g_tree.rows[seek].kind == TreeKind::Setting && kPrefs[g_tree.rows[seek].index].key &&
                !strcmp(kPrefs[g_tree.rows[seek].index].key, "seek_bar");
    // Words can be given in any order, as on Windows.
    OpenPreferences();
    PrefsText("bar seek");
    DrawPrefs(CurrentPalette());
    key.key = SDLK_DOWN;
    PrefsKey(key);
    const int reordered = TreeSelectedRow();
    filtered &= reordered >= 0 && g_tree.rows[reordered].kind == TreeKind::Setting &&
                kPrefs[g_tree.rows[reordered].index].key && !strcmp(kPrefs[g_tree.rows[reordered].index].key, "seek_bar");
    // Space on the page tree hands the keys to the settings, and its text event types no filter.
    OpenPreferences();
    TreeChoose(PlaceOf(pref).page);
    g_tree.focus = 1;
    key.key = SDLK_SPACE;
    PrefsKey(key);
    PrefsText(" ");
    filtered &= g_tree.focus == 0 && g_prefs.search.empty() && g_tree.choice == PlaceOf(pref).page;
    printf("%s Preferences filters every page, listing matches under their pages, and Down picks the best match\n",
           filtered ? "ok  " : "FAIL");
    // The filter finds page actions too, and numeric help states its range and default.
    OpenPreferences();
    TreeChoose(kTreeGroup + 1);
    DrawPrefs(CurrentPalette());
    const bool groupReset = g_tree.first < g_tree.last && TreeButtonLabel(1) == std::string("Reset group");
    OpenPreferences();
    PrefsText("equalizer");
    DrawPrefs(CurrentPalette());
    bool linkSearch = g_tree.choice == 0 && TreeButtonLabel(1) == std::string("Reset shown") &&
                      TreeHelp().find("action") != std::string::npos &&
                      TreeHelp().find("Down goes to the best match; Escape clears the filter.") != std::string::npos;
    bool foundLink = false;
    for (const TreeRow& row : g_tree.rows)
        if (row.kind == TreeKind::Link && TreeText(row) == "Equalizer...") foundLink = true;
    key.key = SDLK_DOWN;
    PrefsKey(key);
    const int linkRow = TreeSelectedRow();
    linkSearch &= foundLink && linkRow >= 0 && g_tree.rows[linkRow].kind == TreeKind::Link &&
                  TreeText(g_tree.rows[linkRow]) == "Equalizer...";
    int preamp = 0;
    while (preamp < (int)std::size(kPrefs) - 1 && !(kPrefs[preamp].key && !strcmp(kPrefs[preamp].key, "rg_preamp"))) ++preamp;
    const bool rangeHelp = HelpText(preamp, false).find("Range: -24 to 24 dB.") != std::string::npos &&
                           HelpText(preamp, false).find("Default: 0 dB.") != std::string::npos;
    printf("%s Preferences filters page actions too, names each reset view, and shows numeric ranges\n",
           groupReset && linkSearch && rangeHelp ? "ok  " : "FAIL");
    // With Group tracks by album changed, Changed settings lists it with every other changed setting and no
    // links, and Delete resets it while it stays listed.
    OpenPreferences();
    if (!Changed(kPrefs[pref])) SetPref(kPrefs[pref], kPrefs[pref].def != 0 ? 0 : 1);
    TreeChoose(kTreeChanged);
    DrawPrefs(CurrentPalette());
    int differ = 0, settings = 0, links = 0, albums = -1;
    for (int i = 0; i < (int)std::size(kPrefs); ++i) differ += PrefShown(kPrefs[i]) && Changed(kPrefs[i]);
    for (size_t n = 0; n < g_tree.rows.size(); ++n) {
        settings += g_tree.rows[n].kind == TreeKind::Setting;
        links += g_tree.rows[n].kind == TreeKind::Link;
        if (g_tree.rows[n] == TreeRow{TreeKind::Setting, pref}) albums = (int)n;
    }
    bool changedView = Changed(kPrefs[pref]) && albums >= 0 && settings == differ && !links &&
                       TreeButtonLabel(1) == std::string("Reset shown");
    if (albums >= 0) {
        g_tree.selected = g_tree.rows[albums];
        g_tree.hasSelection = true;
        key.key = SDLK_DELETE;
        PrefsKey(key);
        DrawPrefs(CurrentPalette());
        changedView &= !Changed(kPrefs[pref]) && TreeSelectedRow() >= 0;
    }
    printf("%s Preferences' Changed settings lists what differs from its default, and a reset stays listed\n",
           changedView ? "ok  " : "FAIL");
    g_prefs = saved;
    g_tree = savedTree;
    g_kind = kind;
    if (kind != Kind::Prefs) SDL_StopTextInput(g.window);
    if (Cfg().groupAlbums != albumsBefore) SetPref(kPrefs[pref], albumsBefore);
    SaveSettings();
    return !fits + !(listed && flipped && cancelled && applied && okay) + !filtered + !(groupReset && linkSearch && rangeHelp) +
           !changedView;
}

}  // namespace lx
