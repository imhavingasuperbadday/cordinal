// The equalizer on Linux (Playback > Equalizer), as the Windows build's app_eq.cpp: it edits g.settings.eq
// and is heard at once. The response curve as the engine builds it, the preamp and ten band sliders (or up
// to 20 editable parametric Peak / Low shelf / High shelf filters), presets, crossfeed and automatic preamp.
// Touching a slider or dragging the curve turns the EQ on, as on Windows; settings.ini is written when a
// drag ends or a choice is made.
#include "panels_internal.h"

#include "dsp.h"

namespace lx::panel {
namespace {

constexpr double kGraphLow = 20, kGraphHigh = 20000, kGraphRange = 18;  // Hz, Hz, +/- dB, as on Windows
constexpr double kParamMinQ = 0.1, kParamMaxQ = 18.0;

struct EqPanel {
    Rect panel, enable, parametric, crossfeed, autoPreamp, graph, import, savePreset, reset, close, headphones;
    Rect sliders[kEqBands + 1];  // [0] = preamp; each slider's channel
    // Parametric filter controls (shown in place of the 10 graphic sliders when parametric mode is on).
    Rect pPrev, pNext, pOn, pAdd, pDel, pType;
    Rect pFreq, pGain, pQ;
    std::vector<Rect> customPresets, customDelete, presets;
    bool savingPreset = false;
    TextField presetName;
    int drag = -1;      // 0..kEqBands slider, kDragCurve, kDragPFreq, kDragPGain, kDragPQ
    int focus = 1;      // the slider the arrow keys move (graphic mode)
    int selected = 0;   // the selected parametric filter
} g_eq;

constexpr int kDragCurve = kEqBands + 1;
constexpr int kDragPFreq = kEqBands + 2;
constexpr int kDragPGain = kEqBands + 3;
constexpr int kDragPQ = kEqBands + 4;

// The response curve's points cost a filter design and some 300 responses, so they are kept until the
// settings, the rate, the selected filter, or the graph change instead of being worked out on every redraw.
struct CurveCache {
    EqSettings eq;
    unsigned rate = 0;
    int selected = -1;
    Rect r;
    float step = 0;
    double peakDb = 0;
    std::vector<float> y, selY;
} g_curve;

EqSettings& Eq() { return g.settings.eq; }

float* EqValue(int i) { return i == 0 ? &Eq().preamp : &Eq().gains[i - 1]; }
float EqLow(int i) { return i == 0 ? -24.0f : -12.0f; }
float EqHigh(int i) { return 12.0f; }

unsigned EqRate() {
    unsigned rate = g.engine.Rate();
    return rate ? rate : 48000;
}

double RoundTo(double v, double step) { return std::round(v / step) * step; }

float RoundHz(double hz) {
    const double step = std::pow(10.0, std::floor(std::log10(std::max(hz, 1.0))) - 2);
    return (float)RoundTo(hz, step);
}

const char* FilterTypeLabel(EqFilterType type) {
    return type == EqFilterType::LowShelf ? "Low shelf" : type == EqFilterType::HighShelf ? "High shelf" : "Peak";
}

// An edit is heard at once; settings.ini follows when it is finished.
void EqEdited(bool finished) {
    Eq().enabled = true;
    ApplyEq();
    if (finished) SaveSettings();
    g.redraw = true;
}

void EqChoice() {  // a switch or button: heard and saved
    ApplyEq();
    SaveSettings();
    g.redraw = true;
}

void SetEqValue(int i, double v, bool finished) {
    float* value = EqValue(i);
    float next = (float)std::clamp(std::round(v * 2) / 2, (double)EqLow(i), (double)EqHigh(i));
    if (next == *value && !finished) return;
    *value = next;
    EqEdited(finished);
}

double SliderValueAt(int i, float y) {
    const Rect& r = g_eq.sliders[i];
    double t = std::clamp((y - r.y) / std::max(1.0f, r.h), 0.0f, 1.0f);
    return EqHigh(i) - t * (EqHigh(i) - EqLow(i));
}

// Turns the preamp down by the curve's highest boost, so a boosted EQ has headroom instead of
// leaning on the limiter. A curve that only cuts gets 0 dB.
void AutoPreamp() {
    EqSettings curve = Eq();
    curve.enabled = true;
    curve.preamp = 0;
    Equalizer eq;
    eq.Configure(curve, EqRate());
    Eq().preamp = -(float)(std::ceil(std::max(0.0, eq.PeakGainDb()) * 10) / 10);
    EqEdited(true);
}

void ImportAutoEq(const std::wstring& path) {
    std::string bytes = ReadSmallFile(path, 65536);
    if (bytes.empty()) {
        ShowMessage(L"Couldn't read the profile (maximum 64 KiB).");
        return;
    }
    if (bytes.starts_with("\xFF\xFE") && bytes.size() % 2 == 0) {  // UTF-16 from Windows tools
        std::wstring wide;
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) wide += (wchar_t)((uint8_t)bytes[i] | (uint8_t)bytes[i + 1] << 8);
        bytes = ToUtf8(wide);
    }
    std::wstring error;
    EqSettings settings = Eq();
    if (!ParseAutoEq(bytes, settings, error)) {
        ShowMessage(error);
        return;
    }
    Eq() = settings;
    Eq().enabled = true;
    g_eq.selected = Eq().filterCount > 0 ? 0 : -1;
    EqChoice();
    ShowMessage(L"Imported " + std::to_wstring(Eq().filterCount) + L" filters from " + FileNameOf(path) + L".");
}

std::string Db(float v) {
    char buf[16];
    snprintf(buf, sizeof(buf), std::fabs(v) < 0.05f ? "0" : "%+.1f", v);
    return buf;
}

std::string Hz(double hz) {
    char buf[16];
    if (hz >= 1000) snprintf(buf, sizeof(buf), "%gk", std::round(hz / 100) / 10);
    else snprintf(buf, sizeof(buf), "%g", std::round(hz));
    return buf;
}

double GraphX(const Rect& r, double hz) {
    return r.x + std::log(std::clamp(hz, kGraphLow, kGraphHigh) / kGraphLow) / std::log(kGraphHigh / kGraphLow) * r.w;
}
double GraphHz(const Rect& r, float x) {
    double t = std::clamp((x - r.x) / std::max(1.0f, r.w), 0.0f, 1.0f);
    return kGraphLow * std::pow(kGraphHigh / kGraphLow, t);
}
double GraphY(const Rect& r, double db) {
    return r.y + (kGraphRange - std::clamp(db, -kGraphRange, kGraphRange)) / (2 * kGraphRange) * r.h;
}
double GraphDb(const Rect& r, float y) {
    return std::clamp(kGraphRange - (y - r.y) / std::max(1.0f, r.h) * 2 * kGraphRange, -kGraphRange, kGraphRange);
}

bool AddParamFilter(double hz, double db, EqFilterType type = EqFilterType::Peak) {
    if (Eq().filterCount >= kParametricBands) {
        ShowMessage(L"The parametric EQ holds 20 filters.");
        return false;
    }
    const float q = type == EqFilterType::Peak ? kGraphicQ : 0.71f;
    Eq().filters[Eq().filterCount] = {type, RoundHz(hz), (float)RoundTo(db, 0.1), q, true};
    g_eq.selected = Eq().filterCount++;
    return true;
}

void DeleteParamFilter(int i) {
    if (i < 0 || i >= Eq().filterCount) return;
    std::copy(Eq().filters.begin() + i + 1, Eq().filters.begin() + Eq().filterCount, Eq().filters.begin() + i);
    Eq().filters[--Eq().filterCount] = {};
    g_eq.selected = std::min(i, Eq().filterCount - 1);
}

int HitParamNode(float x, float y) {
    const Rect& r = g_eq.graph;
    int best = -1;
    float bestD2 = S(10) * S(10) + 1;
    for (int i = 0; i < Eq().filterCount; ++i) {
        float nx = (float)GraphX(r, Eq().filters[i].frequency);
        float ny = (float)GraphY(r, Eq().filters[i].gain);
        float d2 = (nx - x) * (nx - x) + (ny - y) * (ny - y);
        if (d2 < bestD2) { bestD2 = d2; best = i; }
    }
    return best;
}

void ToggleParametric() {
    Eq().parametric = !Eq().parametric;
    if (Eq().parametric && !Eq().filterCount) {
        const auto gains = GraphicFilterGains(Eq().gains, EqRate());
        for (int i = 0; i < kEqBands; ++i)
            if (Eq().enabled && std::fabs(gains[i]) >= 0.01f)
                Eq().filters[Eq().filterCount++] = {EqFilterType::Peak, kEqFrequencies[i], (float)RoundTo(gains[i], 0.01), kGraphicQ, true};
        if (!Eq().filterCount) {
            Eq().filters[0] = {};
            Eq().filterCount = 1;
        }
    }
    g_eq.selected = Eq().parametric && Eq().filterCount > 0 ? std::clamp(g_eq.selected, 0, Eq().filterCount - 1) : -1;
    EqChoice();
}

// The curve as the engine builds it (the filters as designed, overlap included), drawn even while
// the EQ is off (dimmed) so it can be shaped first.
void DrawCurve(const Palette& p) {
    const Rect& r = g_eq.graph;
    Fill(r, p.bg);
    Frame(r, p.border);
    EqSettings curve = Eq();
    curve.enabled = true;
    const unsigned rate = EqRate();
    const float step = S(2);
    const int sel = Eq().parametric && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount ? g_eq.selected : -1;
    CurveCache& c = g_curve;
    if (c.y.empty() || !(c.eq == curve) || c.rate != rate || c.selected != sel || c.step != step ||
        c.r.x != r.x || c.r.y != r.y || c.r.w != r.w || c.r.h != r.h) {
        Equalizer eq;
        eq.Configure(curve, rate);
        c.y.clear();
        c.selY.clear();
        c.peakDb = eq.PeakGainDb();
        const bool drawSel = sel >= 0 && Eq().filters[sel].enabled && Eq().filterCount > 1;
        for (float x = r.x + 1; x < r.R() - 1; x += step) {
            double hz = kGraphLow * std::pow(kGraphHigh / kGraphLow, (x - r.x) / r.w);
            c.y.push_back((float)GraphY(r, std::clamp(eq.FilterDb(hz), -kGraphRange - 1, kGraphRange + 1)));
            if (drawSel) c.selY.push_back((float)GraphY(r, std::clamp(eq.BandDb(sel, hz), -kGraphRange - 1, kGraphRange + 1)));
        }
        c.eq = curve;
        c.rate = rate;
        c.selected = sel;
        c.r = r;
        c.step = step;
    }
    uint32_t color = Eq().enabled ? p.accent : p.faint;
    uint32_t fillColor = (color & 0xFFFFFF00u) | 0x30u;
    SDL_Rect clip{(int)r.x, (int)r.y, (int)r.w, (int)r.h};
    SDL_SetRenderClipRect(g.renderer, &clip);
    // Shaded area between 0 dB and the curve so boosts and cuts read at a glance.
    float zeroY = (float)GraphY(r, 0);
    float x = r.x + 1;
    for (size_t i = 0; i < c.y.size(); x += step, ++i) {
        float top = std::min(c.y[i], zeroY), bot = std::max(c.y[i], zeroY);
        if (bot > top + 0.5f) Fill({x, top, step, bot - top}, fillColor);
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);

    for (double hz : {31.0, 62.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0}) {
        float gx = std::round((float)GraphX(r, hz));
        Fill({gx, r.y + S(1), S(1), r.h - S(2)}, p.border);
    }
    for (int db = -12; db <= 12; db += 6) {
        float y = std::round((float)GraphY(r, db));
        Fill({r.x + S(1), y, r.w - S(2), S(1)}, db ? p.border : p.faint);
        DrawText(Font::Small, db > 0 ? "+" + std::to_string(db) : std::to_string(db), r.x - S(34), y - LineHeight(Font::Small) / 2,
                 p.sub, S(30), 2);
    }
    SDL_SetRenderClipRect(g.renderer, &clip);
    if (!c.selY.empty()) {
        uint32_t selColor = (color & 0xFFFFFF00u) | 0x88u;
        float sx = r.x + 1, lastX = sx;
        for (size_t i = 0; i < c.selY.size(); lastX = sx, sx += step, ++i)
            if (i) ThickLine(lastX, c.selY[i - 1], sx, c.selY[i], S(1), selColor);
    }
    x = r.x + 1;
    float lastX = x;
    for (size_t i = 0; i < c.y.size(); lastX = x, x += step, ++i)
        if (i) ThickLine(lastX, c.y[i - 1], x, c.y[i], step, color);
    if (!Eq().parametric) {
        for (int i = 0; i < kEqBands; ++i) {
            float nx = (float)GraphX(r, kEqFrequencies[i]), ny = (float)GraphY(r, Eq().gains[i]);
            float rad = i + 1 == g_eq.focus ? S(5) : S(3);
            Polygon({{nx, ny - rad}, {nx + rad, ny}, {nx, ny + rad}, {nx - rad, ny}}, color);
        }
    } else {
        for (int i = 0; i < Eq().filterCount; ++i) {
            const EqFilter& f = Eq().filters[i];
            float nx = (float)GraphX(r, f.frequency), ny = (float)GraphY(r, f.gain);
            float rad = i == g_eq.selected ? S(6) : S(4);
            uint32_t nodeColor = f.enabled ? color : p.faint;
            if (i == g_eq.selected)
                Polygon({{nx, ny - rad - S(1.5f)}, {nx + rad + S(1.5f), ny}, {nx, ny + rad + S(1.5f)}, {nx - rad - S(1.5f), ny}}, p.text);
            Polygon({{nx, ny - rad}, {nx + rad, ny}, {nx, ny + rad}, {nx - rad, ny}}, nodeColor);
        }
    }
    char badge[64];
    if (std::fabs(Eq().preamp) >= 0.05f)
        snprintf(badge, sizeof(badge), "Preamp %+.1f dB | Peak %+.1f dB", Eq().preamp, c.peakDb);
    else
        snprintf(badge, sizeof(badge), "Peak %+.1f dB", c.peakDb);
    DrawText(Font::Small, badge, r.x + S(6), r.y + S(3), p.sub, r.w - S(12), 2);
    SDL_SetRenderClipRect(g.renderer, nullptr);
}

void DrawSlider(int i, const std::string& name, const Palette& p) {
    const Rect& r = g_eq.sliders[i];
    float v = *EqValue(i), frac = (EqHigh(i) - std::clamp(v, EqLow(i), EqHigh(i))) / (EqHigh(i) - EqLow(i));
    float cx = std::round(r.x + r.w / 2), zero = r.y + (EqHigh(i) / (EqHigh(i) - EqLow(i))) * r.h;
    bool hot = g_eq.drag == i || Rect{r.x, r.y - S(6), r.w, r.h + S(12)}.In(g_mx, g_my);
    Fill({cx - S(2), r.y, S(4), r.h}, p.border);
    float y = r.y + frac * r.h;
    Fill({cx - S(2), std::min(y, zero), S(4), std::fabs(y - zero)}, Eq().enabled ? p.accent : p.faint);
    Fill({cx - S(8), std::round(y - S(3)), S(16), S(6)}, hot || i == g_eq.focus ? p.accent : p.text);
    DrawText(Font::Small, Db(v), r.x - S(6), r.y - S(20), i == g_eq.focus ? p.text : p.sub, r.w + S(12), 1);
    DrawText(Font::Small, name, r.x - S(6), r.B() + S(6), p.sub, r.w + S(12), 1);
}

void DrawHorzSlider(const Rect& r, float frac, bool centered, bool active, bool hot, const Palette& p) {
    float cy = std::round(r.y + r.h / 2);
    Fill({r.x, cy - S(2), r.w, S(4)}, p.border);
    float x = r.x + std::clamp(frac, 0.0f, 1.0f) * r.w;
    float anchor = centered ? r.x + r.w * 0.5f : r.x;
    Fill({std::min(x, anchor), cy - S(2), std::fabs(x - anchor), S(4)}, active ? p.accent : p.faint);
    Fill({std::round(x - S(4)), cy - S(7), S(8), S(14)}, hot ? p.accent : p.text);
}

void DrawEq(const Palette& p) {
    Rect panel = g_eq.panel = DrawFrame(p, S(700), S(560), "Equalizer");
    float x = panel.x + S(16), right = panel.R() - S(16), y = panel.y + S(48);
    g_eq.enable = {x, y, S(100), S(24)};
    g_eq.parametric = {x + S(108), y, S(120), S(24)};
    g_eq.crossfeed = {x + S(236), y, S(190), S(24)};
    g_eq.autoPreamp = {right - S(120), y, S(120), S(26)};
    DrawCheck(g_eq.enable, "Enabled", Eq().enabled, p);
    DrawCheck(g_eq.parametric, "Parametric", Eq().parametric, p);
    DrawCheck(g_eq.crossfeed, "Headphone crossfeed", Eq().crossfeed, p);
    DrawButton(g_eq.autoPreamp, "Auto preamp", p);
    y += S(36);
    g_eq.graph = {x + S(38), y, right - x - S(38), S(130)};
    DrawCurve(p);
    for (int i = 0; i < kEqBands; ++i) {
        float gx = (float)GraphX(g_eq.graph, kEqFrequencies[i]);
        DrawText(Font::Small, Hz(kEqFrequencies[i]), gx - S(20), g_eq.graph.B() + S(2), p.faint, S(40), 1);
    }
    y = g_eq.graph.B() + S(46);
    // The preamp, then the bands (or the parametric filter controls) to its right.
    float colW = (right - x) / (kEqBands + 2), sliderH = S(110);
    g_eq.sliders[0] = {x, y, colW, sliderH};
    DrawSlider(0, "Preamp", p);
    if (!Eq().parametric) {
        for (int i = 1; i <= kEqBands; ++i) {
            g_eq.sliders[i] = {x + colW * (i + 1), y, colW, sliderH};
            DrawSlider(i, Hz(kEqFrequencies[i - 1]), p);
        }
        g_eq.pPrev = g_eq.pNext = g_eq.pOn = g_eq.pAdd = g_eq.pDel = g_eq.pType = {};
        g_eq.pFreq = g_eq.pGain = g_eq.pQ = {};
    } else {
        for (int i = 1; i <= kEqBands; ++i) g_eq.sliders[i] = {};
        if (Eq().filterCount > 0 && (g_eq.selected < 0 || g_eq.selected >= Eq().filterCount)) g_eq.selected = 0;
        const bool hasSel = g_eq.selected >= 0 && g_eq.selected < Eq().filterCount;
        float lx = x + colW + S(18), ry = y - S(16);
        g_eq.pPrev = {lx, ry, S(26), S(24)};
        g_eq.pNext = {lx + S(30), ry, S(26), S(24)};
        DrawButton(g_eq.pPrev, "<", p);
        DrawButton(g_eq.pNext, ">", p);
        std::string title = hasSel
            ? "Filter " + std::to_string(g_eq.selected + 1) + "/" + std::to_string(Eq().filterCount)
            : "No filters";
        DrawText(Font::Normal, title, lx + S(64), ry + S(4), p.text, S(120));
        g_eq.pOn = {lx + S(184), ry, S(54), S(24)};
        DrawCheck(g_eq.pOn, "On", hasSel && Eq().filters[g_eq.selected].enabled, p);
        g_eq.pType = {lx + S(246), ry, S(94), S(24)};
        DrawButton(g_eq.pType, hasSel ? FilterTypeLabel(Eq().filters[g_eq.selected].type) : "Peak", p);
        g_eq.pAdd = {right - S(132), ry, S(62), S(24)};
        g_eq.pDel = {right - S(64), ry, S(64), S(24)};
        DrawButton(g_eq.pAdd, "+ Add", p);
        DrawButton(g_eq.pDel, "Delete", p);

        const float lblW = S(74), valW = S(76);
        const float sx = lx + lblW, sw = std::max(S(80), right - sx - valW - S(8));
        const float vx = sx + sw + S(8);
        const EqFilter f = hasSel ? Eq().filters[g_eq.selected] : EqFilter{};
        float sy = ry + S(34);
        g_eq.pFreq = {sx, sy, sw, S(22)};
        DrawText(Font::Small, "Frequency", lx, sy + S(4), p.sub);
        float fFrac = (float)(std::log(std::clamp((double)f.frequency, kGraphLow, kGraphHigh) / kGraphLow) / std::log(kGraphHigh / kGraphLow));
        DrawHorzSlider(g_eq.pFreq, fFrac, false, Eq().enabled && hasSel, g_eq.drag == kDragPFreq || g_eq.pFreq.In(g_mx, g_my), p);
        DrawText(Font::Small, hasSel ? Hz(f.frequency) + " Hz" : "-", vx, sy + S(4), p.text, valW, 2);

        sy += S(32);
        g_eq.pGain = {sx, sy, sw, S(22)};
        DrawText(Font::Small, "Gain", lx, sy + S(4), p.sub);
        float gFrac = (float)((std::clamp((double)f.gain, -kGraphRange, kGraphRange) + kGraphRange) / (2 * kGraphRange));
        DrawHorzSlider(g_eq.pGain, gFrac, true, Eq().enabled && hasSel, g_eq.drag == kDragPGain || g_eq.pGain.In(g_mx, g_my), p);
        DrawText(Font::Small, hasSel ? Db(f.gain) + " dB" : "-", vx, sy + S(4), p.text, valW, 2);

        sy += S(32);
        g_eq.pQ = {sx, sy, sw, S(22)};
        DrawText(Font::Small, "Q (width)", lx, sy + S(4), p.sub);
        float qFrac = (float)(std::log(std::clamp((double)f.q, kParamMinQ, kParamMaxQ) / kParamMinQ) / std::log(kParamMaxQ / kParamMinQ));
        DrawHorzSlider(g_eq.pQ, qFrac, false, Eq().enabled && hasSel, g_eq.drag == kDragPQ || g_eq.pQ.In(g_mx, g_my), p);
        char qbuf[16];
        snprintf(qbuf, sizeof(qbuf), "%.2f", f.q);
        DrawText(Font::Small, hasSel ? qbuf : "-", vx, sy + S(4), p.text, valW, 2);
    }
    y += sliderH + S(40);
    DrawText(Font::Normal, "Presets", x, y + S(4), p.sub);
    float px = x + S(70);
    g_eq.customPresets.clear();
    g_eq.customDelete.clear();
    for (const SavedEqPreset& preset : g.settings.customEqPresets) {
        std::string name = Utf8(preset.name);
        float delW = S(18), w = TextWidth(Font::Normal, name) + S(18) + delW;
        if (px + w > right) {
            px = x + S(70);
            y += S(30);
        }
        Rect chip{px, y, w - delW, S(26)};
        Rect del{px + w - delW, y, delW, S(26)};
        bool on = Eq().parametric == preset.eq.parametric &&
                  (Eq().parametric ? (Eq().filterCount == preset.eq.filterCount && Eq().filters == preset.eq.filters)
                                   : (Eq().gains == preset.eq.gains));
        Fill(chip, on ? p.select : chip.In(g_mx, g_my) ? p.hover : p.surface2);
        Fill(del, del.In(g_mx, g_my) ? p.hover : p.surface2);
        Frame({px, y, w, S(26)}, on ? p.accent : p.border);
        DrawText(Font::Normal, name, chip.x + S(4), TextY(chip), on ? p.selectText : p.text, chip.w - S(6), 1);
        DrawText(Font::Small, "x", del.x, TextY(del), p.sub, del.w, 1);
        g_eq.customPresets.push_back(chip);
        g_eq.customDelete.push_back(del);
        px += w + S(6);
    }
    g_eq.presets.clear();
    for (const EqPreset& preset : AllEqPresets()) {
        std::string name = Utf8(preset.name);
        float w = TextWidth(Font::Normal, name) + S(20);
        if (px + w > right) {
            px = x + S(70);
            y += S(30);
        }
        Rect chip{px, y, w, S(26)};
        bool on = !Eq().parametric && Eq().gains == preset.gains;
        if (on) Fill(chip, p.select);
        else Fill(chip, chip.In(g_mx, g_my) ? p.hover : p.surface2);
        Frame(chip, on ? p.accent : p.border);
        DrawText(Font::Normal, name, chip.x, TextY(chip), on ? p.selectText : p.text, chip.w, 1);
        g_eq.presets.push_back(chip);
        px += w + S(6);
    }
    float by = panel.B() - S(16) - S(28);
    if (g_eq.savingPreset) {
        g_eq.presetName.rect = {x, by, right - x - S(180), S(28)};
        DrawLineField(g_eq.presetName, g_eq.presetName.rect, true, true, "Preset name (Enter to save)", p);
        g_eq.savePreset = {right - S(172), by, S(76), S(28)};
        g_eq.close = {right - S(90), by, S(90), S(28)};
        g_eq.import = g_eq.reset = g_eq.headphones = {};
        DrawButton(g_eq.savePreset, "Save", p, true);
        DrawButton(g_eq.close, "Cancel", p);
    } else {
        g_eq.import = {x, by, S(130), S(28)};
        g_eq.savePreset = {x + S(138), by, S(104), S(28)};
        g_eq.reset = {x + S(250), by, S(74), S(28)};
        g_eq.headphones = {x + S(332), by, S(124), S(28)};
        g_eq.close = {right - S(90), by, S(90), S(28)};
        DrawButton(g_eq.import, "Import AutoEq...", p);
        DrawButton(g_eq.savePreset, "Save preset...", p);
        DrawButton(g_eq.reset, "Reset", p);
        DrawButton(g_eq.headphones, "Headphones...", p);
        DrawButton(g_eq.close, "Close", p, true);
    }
}

int EqSliderAt(float x, float y) {
    for (int i = 0; i <= kEqBands; ++i) {
        const Rect& r = g_eq.sliders[i];
        if (r.w > 0 && Rect{r.x, r.y - S(8), r.w, r.h + S(16)}.In(x, y)) return i;
    }
    return -1;
}

void UpdateParamSlider(int which, float x, bool finished) {
    if (!Eq().parametric || g_eq.selected < 0 || g_eq.selected >= Eq().filterCount) return;
    EqFilter& f = Eq().filters[g_eq.selected];
    const Rect& r = which == kDragPFreq ? g_eq.pFreq : which == kDragPGain ? g_eq.pGain : g_eq.pQ;
    double t = std::clamp((x - r.x) / std::max(1.0f, r.w), 0.0f, 1.0f);
    if (which == kDragPFreq) f.frequency = RoundHz(kGraphLow * std::pow(kGraphHigh / kGraphLow, t));
    else if (which == kDragPGain) f.gain = (float)RoundTo(-kGraphRange + t * 2 * kGraphRange, 0.1);
    else f.q = (float)std::clamp(RoundTo(kParamMinQ * std::pow(kParamMaxQ / kParamMinQ, t), 0.01), kParamMinQ, 30.0);
    EqEdited(finished);
}

// In graphic mode a press on the curve sets the nearest band; in parametric mode it moves the selected filter.
void EqCurveAt(float x, float y, bool finished) {
    const Rect& r = g_eq.graph;
    if (Eq().parametric) {
        if (g_eq.selected < 0 || g_eq.selected >= Eq().filterCount) return;
        EqFilter& f = Eq().filters[g_eq.selected];
        f.frequency = RoundHz(GraphHz(r, x));
        f.gain = (float)RoundTo(GraphDb(r, y), 0.1);
        EqEdited(finished);
        return;
    }
    double hz = GraphHz(r, x);
    int band = 0;
    for (int i = 1; i < kEqBands; ++i)
        if (std::fabs(std::log(kEqFrequencies[i] / hz)) < std::fabs(std::log(kEqFrequencies[band] / hz))) band = i;
    g_eq.focus = band + 1;
    SetEqValue(band + 1, GraphDb(r, y), finished);
}

void CommitSavedPreset() {
    std::wstring name = Trimmed(g_eq.presetName.text);
    g_eq.savingPreset = false;
    SDL_StopTextInput(g.window);
    if (name.empty()) { g.redraw = true; return; }
    EqSettings saved = Eq();
    saved.enabled = true;
    auto& list = g.settings.customEqPresets;
    auto it = std::find_if(list.begin(), list.end(), [&](const SavedEqPreset& p) { return p.name == name; });
    if (it != list.end()) it->eq = saved;
    else if (list.size() < 64) list.push_back({name, saved});
    SaveSettings();
    ShowMessage(L"Saved EQ preset \"" + name + L"\".");
    g.redraw = true;
}

void EqMouseDown(float x, float y, int clicks) {
    if (g_eq.savingPreset) {
        if (g_eq.savePreset.In(x, y)) return CommitSavedPreset();
        if (g_eq.close.In(x, y) || !g_eq.panel.In(x, y)) {
            g_eq.savingPreset = false;
            SDL_StopTextInput(g.window);
            g.redraw = true;
            return;
        }
        return;
    }
    if (g_eq.headphones.w > 0 && g_eq.headphones.In(x, y)) return OpenHeadphones();
    if (!g_eq.panel.In(x, y) || g_eq.close.In(x, y)) {
        ClosePanel();
        return;
    }
    if (g_eq.enable.In(x, y)) {
        Eq().enabled = !Eq().enabled;
        EqChoice();
    } else if (g_eq.parametric.In(x, y)) {
        ToggleParametric();
    } else if (g_eq.crossfeed.In(x, y)) {
        Eq().crossfeed = !Eq().crossfeed;
        EqChoice();
    } else if (g_eq.autoPreamp.In(x, y)) {
        AutoPreamp();
    } else if (g_eq.savePreset.In(x, y)) {
        g_eq.savingPreset = true;
        g_eq.presetName.all = true;
        g_eq.presetName.caret = g_eq.presetName.text.size();
        SDL_StartTextInput(g.window);
        g.redraw = true;
    } else if (g_eq.import.w > 0 && g_eq.import.In(x, y)) {
        static const SDL_DialogFileFilter filter{"AutoEq parametric profiles", "txt"};
        ChooseFile(kFileAutoEq, filter);
    } else if (g_eq.reset.In(x, y)) {
        Eq().preamp = 0;
        Eq().gains.fill(0);
        Eq().parametric = false;
        Eq().filterCount = 0;
        g_eq.selected = -1;
        EqChoice();
    } else if (g_eq.pPrev.w > 0 && g_eq.pPrev.In(x, y) && Eq().filterCount > 0) {
        g_eq.selected = (g_eq.selected + Eq().filterCount - 1) % Eq().filterCount;
        g.redraw = true;
    } else if (g_eq.pNext.w > 0 && g_eq.pNext.In(x, y) && Eq().filterCount > 0) {
        g_eq.selected = (g_eq.selected + 1) % Eq().filterCount;
        g.redraw = true;
    } else if (g_eq.pOn.w > 0 && g_eq.pOn.In(x, y) && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
        Eq().filters[g_eq.selected].enabled = !Eq().filters[g_eq.selected].enabled;
        EqEdited(true);
    } else if (g_eq.pType.w > 0 && g_eq.pType.In(x, y) && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
        auto& t = Eq().filters[g_eq.selected].type;
        t = (EqFilterType)(((int)t + 1) % 3);
        EqEdited(true);
    } else if (g_eq.pAdd.w > 0 && g_eq.pAdd.In(x, y)) {
        double hz = 1000;
        if (g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
            double cur = Eq().filters[g_eq.selected].frequency;
            hz = cur < 8000 ? cur * 2.0 : cur * 0.5;
        }
        if (AddParamFilter(std::clamp(hz, kGraphLow, kGraphHigh), 0)) EqEdited(true);
    } else if (g_eq.pDel.w > 0 && g_eq.pDel.In(x, y) && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
        DeleteParamFilter(g_eq.selected);
        EqEdited(true);
    } else if (g_eq.pFreq.w > 0 && g_eq.pFreq.In(x, y)) {
        g_eq.drag = kDragPFreq;
        UpdateParamSlider(kDragPFreq, x, false);
    } else if (g_eq.pGain.w > 0 && g_eq.pGain.In(x, y)) {
        if (clicks >= 2 && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
            Eq().filters[g_eq.selected].gain = 0;
            EqEdited(true);
        } else {
            g_eq.drag = kDragPGain;
            UpdateParamSlider(kDragPGain, x, false);
        }
    } else if (g_eq.pQ.w > 0 && g_eq.pQ.In(x, y)) {
        g_eq.drag = kDragPQ;
        UpdateParamSlider(kDragPQ, x, false);
    } else if (g_eq.graph.In(x, y)) {
        if (Eq().parametric) {
            int hit = HitParamNode(x, y);
            if (clicks >= 2) {
                if (hit >= 0) {
                    g_eq.selected = hit;
                    Eq().filters[hit].gain = 0;
                    EqEdited(true);
                } else if (AddParamFilter(GraphHz(g_eq.graph, x), GraphDb(g_eq.graph, y))) EqEdited(true);
            } else if (hit >= 0) {
                g_eq.selected = hit;
                g_eq.drag = kDragCurve;
                g.redraw = true;
            }
        } else {
            if (clicks >= 2) {
                double hz = GraphHz(g_eq.graph, x);
                int band = 0;
                for (int i = 1; i < kEqBands; ++i)
                    if (std::fabs(std::log(kEqFrequencies[i] / hz)) < std::fabs(std::log(kEqFrequencies[band] / hz))) band = i;
                g_eq.focus = band + 1;
                SetEqValue(band + 1, 0, true);
            } else {
                g_eq.drag = kDragCurve;
                EqCurveAt(x, y, false);
            }
        }
    } else if (int i = EqSliderAt(x, y); i >= 0) {
        g_eq.focus = i;
        if (clicks >= 2) SetEqValue(i, 0, true);  // a double click puts it back to 0 dB
        else {
            g_eq.drag = i;
            SetEqValue(i, SliderValueAt(i, y), false);
        }
    } else {
        for (size_t k = 0; k < g_eq.customDelete.size() && k < g.settings.customEqPresets.size(); ++k)
            if (g_eq.customDelete[k].In(x, y)) {
                g.settings.customEqPresets.erase(g.settings.customEqPresets.begin() + k);
                SaveSettings();
                g.redraw = true;
                return;
            }
        for (size_t k = 0; k < g_eq.customPresets.size() && k < g.settings.customEqPresets.size(); ++k)
            if (g_eq.customPresets[k].In(x, y)) {
                Eq() = g.settings.customEqPresets[k].eq;
                Eq().enabled = true;
                g_eq.presetName.text = g.settings.customEqPresets[k].name;
                g_eq.selected = Eq().parametric && Eq().filterCount > 0 ? 0 : -1;
                EqChoice();
                return;
            }
        for (size_t k = 0; k < g_eq.presets.size(); ++k)
            if (g_eq.presets[k].In(x, y)) {
                Eq().gains = AllEqPresets()[k].gains;
                Eq().parametric = false;
                Eq().enabled = true;
                EqChoice();
                break;
            }
    }
}

void EqText(const char* utf8) {
    if (!g_eq.savingPreset) return;
    if (LineFieldInsert(g_eq.presetName, Printable(compat::Widen(utf8)))) g.redraw = true;
}

void EqKey(const SDL_KeyboardEvent& e) {
    if (g_eq.savingPreset) {
        if (e.key == SDLK_RETURN || e.key == SDLK_KP_ENTER) return CommitSavedPreset();
        if (e.key == SDLK_ESCAPE) {
            g_eq.savingPreset = false;
            SDL_StopTextInput(g.window);
            g.redraw = true;
            return;
        }
        if (LineFieldKey(g_eq.presetName, e) >= 0) g.redraw = true;
        return;
    }
    bool shift = e.mod & SDL_KMOD_SHIFT;
    if (Eq().parametric && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
        EqFilter& f = Eq().filters[g_eq.selected];
        const double octave = shift ? 1.0 / 3 : 1.0 / 12, step = shift ? 3 : 0.5;
        switch (e.key) {
            case SDLK_ESCAPE:
            case SDLK_RETURN: ClosePanel(); return;
            case SDLK_LEFT: f.frequency = RoundHz(std::clamp(f.frequency * std::pow(2.0, -octave), kGraphLow, kGraphHigh)); EqEdited(true); return;
            case SDLK_RIGHT: f.frequency = RoundHz(std::clamp(f.frequency * std::pow(2.0, octave), kGraphLow, kGraphHigh)); EqEdited(true); return;
            case SDLK_UP: f.gain = (float)std::clamp(RoundTo(f.gain + step, 0.1), -kGraphRange, kGraphRange); EqEdited(true); return;
            case SDLK_DOWN: f.gain = (float)std::clamp(RoundTo(f.gain - step, 0.1), -kGraphRange, kGraphRange); EqEdited(true); return;
            case SDLK_PAGEUP: f.q = (float)std::clamp(RoundTo(f.q * 1.15, 0.01), kParamMinQ, 30.0); EqEdited(true); return;
            case SDLK_PAGEDOWN: f.q = (float)std::clamp(RoundTo(f.q / 1.15, 0.01), kParamMinQ, 30.0); EqEdited(true); return;
            case SDLK_DELETE: DeleteParamFilter(g_eq.selected); EqEdited(true); return;
            case SDLK_0:
            case SDLK_KP_0: f.gain = 0; EqEdited(true); return;
            default: break;
        }
    }
    int last = Eq().parametric ? 0 : kEqBands;
    switch (e.key) {
        case SDLK_ESCAPE:
        case SDLK_RETURN: ClosePanel(); break;
        case SDLK_LEFT: g_eq.focus = std::clamp(g_eq.focus - 1, 0, last); break;
        case SDLK_RIGHT: g_eq.focus = std::clamp(g_eq.focus + 1, 0, last); break;
        case SDLK_UP:
        case SDLK_DOWN:
            g_eq.focus = std::min(g_eq.focus, last);
            SetEqValue(g_eq.focus, *EqValue(g_eq.focus) + (e.key == SDLK_UP ? 1 : -1) * (shift ? 3 : 0.5), true);
            break;
        case SDLK_0:
        case SDLK_KP_0:
            g_eq.focus = std::min(g_eq.focus, last);
            SetEqValue(g_eq.focus, 0, true);
            break;
        default: break;
    }
    g.redraw = true;
}

void EqMouseMove(float x, float y) {
    if (g_eq.drag < 0) return;
    if (g_eq.drag == kDragCurve) EqCurveAt(x, y, false);
    else if (g_eq.drag >= kDragPFreq) UpdateParamSlider(g_eq.drag, x, false);
    else SetEqValue(g_eq.drag, SliderValueAt(g_eq.drag, y), false);
}

void EqMouseUp() {
    if (g_eq.drag < 0) return;
    g_eq.drag = -1;
    SaveSettings();
}

void EqWheel(float x, float y, float dy) {
    if (Eq().parametric && g_eq.graph.In(x, y) && g_eq.selected >= 0 && g_eq.selected < Eq().filterCount) {
        EqFilter& f = Eq().filters[g_eq.selected];
        f.q = (float)std::clamp(RoundTo(f.q * std::pow(1.15, dy), 0.01), kParamMinQ, 30.0);
        EqEdited(true);
    } else if (int i = EqSliderAt(x, y); i >= 0) {
        g_eq.focus = i;
        SetEqValue(i, *EqValue(i) + (dy > 0 ? 0.5 : -0.5), true);
    }
}

void EqClose() {
    if (g_eq.savingPreset) {
        g_eq.savingPreset = false;
        SDL_StopTextInput(g.window);
    }
    if (g_eq.drag >= 0) SaveSettings();
    g_eq.drag = -1;
}

}  // namespace

const Ops kEqOps{
    .draw = DrawEq,
    .mouseDown = EqMouseDown,
    .mouseMove = EqMouseMove,
    .mouseUp = EqMouseUp,
    .wheel = EqWheel,
    .key = EqKey,
    .text = EqText,
    .file = [](int purpose, const std::wstring& path) { if (purpose == kFileAutoEq) ImportAutoEq(path); },
    .close = EqClose,
};

}  // namespace lx::panel

namespace lx {
using namespace panel;

void OpenEqualizer() {
    g_kind = Kind::Eq;
    g_eq.drag = -1;
    g.redraw = true;
}

}  // namespace lx
