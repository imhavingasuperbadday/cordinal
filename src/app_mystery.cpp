// Hidden W.D. Gaster easter egg overlay (Windows):
// When triggered (Fun == 66 + 1-in-10 hallway roll), a full-window pitch-black overlay takes over
// the player with the big Grey Door dead-center. Clicking the door flashes open into blinding white
// and enters room_mysteryman: a 320x240 pixel-art void with Mystery Man, a controllable SOUL,
// synthesized Gaster's Theme, real-time Wingdings-decoding Entry Number Seventeen dialogue, and his
// iconic startled vanish. Zero memory or window cost until triggered.
#include "app_mystery.h"

#include "app.h"
#include "mystery_door.h"
#include "sfx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace app {

namespace {

constexpr wchar_t kMysteryClass[] = L"CordinalMysteryVoid";
constexpr UINT_PTR kTickTimer = 1;
constexpr UINT kTickMs = 33;  // ~30 fps
constexpr int kRoomW = 320;
constexpr int kRoomH = 240;

enum class Phase { Hallway, Opening, Room, Vanishing, Empty };

// 9x9 crisp pixel SOUL (red heart with subtle white center glint).
constexpr const char* kSoul[9] = {
    ".RR...RR.",
    "RRRR.RRRR",
    "RRRRRRRRR",
    "RRRWRRRRR",
    "RRRRRRRRR",
    ".RRRRRRR.",
    "..RRRRR..",
    "...RRR...",
    "....R....",
};

struct MysteryOverlay {
    HWND hwnd = nullptr;
    Phase phase = Phase::Hallway;
    ULONGLONG phaseAt = 0;
    ULONGLONG lastTick = 0;
    ULONGLONG themeEndsAt = 0;
    bool hoverDoor = false;
    bool pausedMusic = false;
    bool consumed = false;

    // Logical 320x240 room state
    float soulX = 160.0f, soulY = 178.0f;
    float targetX = 160.0f, targetY = 178.0f;
    bool hasTarget = false;
    bool talkOnArrive = false;
    bool exitOnArrive = false;

    // Entry 17 dialogue state
    bool talking = false;
    int lineIndex = 0;
    int shownChars = 0;
    int tickCount = 0;
    int blipCooldown = 0;
    std::vector<std::string> lines;

    // Reusable 32-bit DIB for crisp nearest-neighbor rendering
    HBITMAP dib = nullptr;
    uint32_t* bits = nullptr;
    int dibW = 0, dibH = 0;
} m;

uint32_t ScaleColor(uint32_t rgb, int pct) {
    pct = std::clamp(pct, 0, 100);
    int r = (int)((rgb >> 16) & 0xFF) * pct / 100;
    int g2 = (int)((rgb >> 8) & 0xFF) * pct / 100;
    int b = (int)(rgb & 0xFF) * pct / 100;
    return (uint32_t)(r << 16 | g2 << 8 | b);
}

uint32_t BlendColor(uint32_t a, uint32_t b, int pct) {
    pct = std::clamp(pct, 0, 100);
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    int r = ar + (br - ar) * pct / 100;
    int g2 = ag + (bg - ag) * pct / 100;
    int bl = ab + (bb - ab) * pct / 100;
    return (uint32_t)(r << 16 | g2 << 8 | bl);
}

void FreeDib() {
    if (m.dib) DeleteObject(m.dib);
    m.dib = nullptr;
    m.bits = nullptr;
    m.dibW = m.dibH = 0;
}

bool EnsureDib(HDC dc, int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (m.dib && m.dibW == w && m.dibH == h && m.bits) return true;
    FreeDib();
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    void* px = nullptr;
    m.dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &px, nullptr, 0);
    if (!m.dib || !px) return false;
    m.bits = static_cast<uint32_t*>(px);
    m.dibW = w;
    m.dibH = h;
    return true;
}

// Big centered Grey Door rect in client coordinates during Hallway / Opening phases.
RECT BigDoorRect(int w, int h) {
    int scale = std::clamp(std::min(w / (mystery::kDoorW * 3), h / (mystery::kDoorH * 2)), 2, 6);
    int dw = mystery::kDoorW * scale;
    int dh = mystery::kDoorH * scale;
    int left = (w - dw) / 2;
    int top = (h - dh) / 2;
    return {left, top, left + dw, top + dh};
}

// Integer-scaled 320x240 room viewport centered inside the full-window black void.
RECT RoomViewport(int w, int h, int& scale) {
    scale = std::max(1, std::min(w / kRoomW, h / kRoomH));
    int rw = kRoomW * scale, rh = kRoomH * scale;
    return {(w - rw) / 2, (h - rh) / 2, (w + rw) / 2, (h + rh) / 2};
}

std::string SafeAsciiUpper(const std::wstring& s, size_t maxLen) {
    std::string out;
    out.reserve(std::min(s.size(), maxLen));
    for (wchar_t ch : s) {
        if (out.size() >= maxLen) break;
        if (ch >= L'a' && ch <= L'z') out.push_back((char)(ch - L'a' + L'A'));
        else if (ch >= 32 && ch <= 95) out.push_back((char)ch);
        else if (ch == L'\t') out.push_back(' ');
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void BuildDialogueLines() {
    m.lines.clear();
    m.lines.push_back("* ENTRY NUMBER SEVENTEEN");
    m.lines.push_back("* DARK DARKER YET DARKER");
    m.lines.push_back("* THE DARKNESS KEEPS GROWING");
    m.lines.push_back("* THE SHADOWS CUTTING DEEPER");
    m.lines.push_back("* PHOTON READINGS NEGATIVE");
    if (g.playing != kNone && g.playing < g_lib.Count()) {
        std::wstring title = g_lib.Str(g_lib[g.playing].title);
        std::string clean = SafeAsciiUpper(title, 26);
        if (!clean.empty()) m.lines.push_back("* SIGNAL: \"" + clean + "\"");
    }
    m.lines.push_back("* THIS NEXT EXPERIMENT SEEMS");
    m.lines.push_back("* VERY");
    m.lines.push_back("* VERY");
    m.lines.push_back("* INTERESTING");
    m.lines.push_back("* ...");
    m.lines.push_back("* WHAT DO YOU TWO THINK?");
}

void StartHallwayDrone() {
    constexpr unsigned kRate = 48000;
    auto clip = mystery::RenderHallwayDroneClip(kRate);
    const ULONGLONG ms = (ULONGLONG)(clip.size() / 2) * 1000 / kRate;
    sfx::PlayClip(std::move(clip), kRate, 0.58f);
    m.themeEndsAt = GetTickCount64() + ms;
}

void StartGasterTheme() {
    constexpr unsigned kRate = 48000;
    auto clip = mystery::RenderGasterThemeClip(kRate);
    const ULONGLONG ms = (ULONGLONG)(clip.size() / 2) * 1000 / kRate;
    sfx::PlayClip(std::move(clip), kRate, 0.60f);
    m.themeEndsAt = GetTickCount64() + ms;
}

void EnterRoom() {
    m.phase = Phase::Room;
    m.phaseAt = GetTickCount64();
    m.soulX = 160.0f;
    m.soulY = 174.0f;
    m.hasTarget = false;
    m.talkOnArrive = false;
    m.exitOnArrive = false;
    m.talking = false;
    m.lineIndex = 0;
    m.shownChars = 0;
    m.blipCooldown = 0;
    BuildDialogueLines();
    StartGasterTheme();
}

void BeginOpeningDoor() {
    if (m.phase != Phase::Hallway) return;
    m.phase = Phase::Opening;
    m.phaseAt = GetTickCount64();
    m.themeEndsAt = 0;
    sfx::PlayClip(mystery::RenderDoorOpenClip(48000), 48000, 0.65f);
}

void BeginVanish() {
    m.talking = false;
    m.phase = Phase::Vanishing;
    m.phaseAt = GetTickCount64();
    m.themeEndsAt = 0;
    sfx::StopClip();
    sfx::PlayClip(mystery::RenderVanishClip(48000), 48000, 0.72f);
}

void StartOrAdvanceDialogue() {
    if (m.phase != Phase::Room) return;
    if (!m.talking) {
        m.talking = true;
        m.lineIndex = 0;
        m.shownChars = 0;
        return;
    }
    if (m.lineIndex >= (int)m.lines.size()) {
        BeginVanish();
        return;
    }
    const int len = (int)m.lines[m.lineIndex].size();
    if (m.shownChars < len) {
        m.shownChars = len;
        return;
    }
    ++m.lineIndex;
    m.shownChars = 0;
    if (m.lineIndex >= (int)m.lines.size()) BeginVanish();
}

void FinishAndClose() {
    if (!m.hwnd) return;
    sfx::StopClip();
    const bool vanished = m.phase == Phase::Vanishing || m.phase == Phase::Empty;
    const bool enteredRoom = m.phase != Phase::Hallway;
    const bool resume = !enteredRoom && m.pausedMusic;
    if (vanished || enteredRoom) {
        mystery::ConsumeEncounter((uint32_t)GetTickCount64() ^ g.rng());
        m.consumed = true;
        SavePreferencesSoon();
    } else {
        mystery::HideDoor();
    }
    HWND old = m.hwnd;
    m.hwnd = nullptr;
    KillTimer(old, kTickTimer);
    DestroyWindow(old);
    FreeDib();
    if (resume && g.playing != kNone && g.engine.Paused()) TogglePause();
    if (g.hwnd) {
        SetFocus(g.hwnd);
        if (vanished) ShowMessage(L"* ...");
        else if (enteredRoom) ShowMessage(L"* The door is gone.");
    }
}

// --- Software pixel drawing helpers on m.bits (w x h) ---

void PutPx(int x, int y, uint32_t color) {
    if (x >= 0 && x < m.dibW && y >= 0 && y < m.dibH) m.bits[y * m.dibW + x] = color;
}

void FillBox(int x, int y, int w, int h, uint32_t color) {
    int x0 = std::max(0, x), y0 = std::max(0, y);
    int x1 = std::min(m.dibW, x + w), y1 = std::min(m.dibH, y + h);
    for (int py = y0; py < y1; ++py) {
        uint32_t* row = m.bits + py * m.dibW;
        for (int px = x0; px < x1; ++px) row[px] = color;
    }
}

void DrawDoorScaled(int left, int top, int scale, bool open, int alphaPct, int glowPct) {
    if (glowPct > 0) {
        // Subtle ghostly pale-grey halo breathing around the door in the pitch-black void.
        const int pad = std::max(2, scale * 2);
        const int dw = mystery::kDoorW * scale, dh = mystery::kDoorH * scale;
        for (int d = 1; d <= pad; ++d) {
            int fade = glowPct * (pad + 1 - d) * (pad + 1 - d) / ((pad + 1) * (pad + 1));
            uint32_t c = ScaleColor(open ? 0xFFFFFF : 0xA8A8B6, fade);
            FillBox(left - d, top - d, dw + d * 2, 1, c);
            FillBox(left - d, top + dh + d - 1, dw + d * 2, 1, c);
            FillBox(left - d, top - d, 1, dh + d * 2, c);
            FillBox(left + dw + d - 1, top - d, 1, dh + d * 2, c);
        }
    }
    for (int sy = 0; sy < mystery::kDoorH; ++sy) {
        for (int sx = 0; sx < mystery::kDoorW; ++sx) {
            uint32_t col = mystery::DoorPixel(sx, sy, open);
            if (col == 0xFFFFFFFF) continue;
            if (alphaPct < 100) col = ScaleColor(col, alphaPct);
            FillBox(left + sx * scale, top + sy * scale, scale, scale, col);
        }
    }
}

void DrawManScaled(int left, int top, int scale, bool startled, int alphaPct, bool glitch) {
    if (alphaPct <= 0) return;
    for (int sy = 0; sy < mystery::kManH; ++sy) {
        int jitter = 0;
        if (glitch && ((sy + m.tickCount) % 13 == 0)) jitter = ((m.tickCount & 2) ? 1 : -1) * scale;
        for (int sx = 0; sx < mystery::kManW; ++sx) {
            uint32_t col = mystery::ManPixel(sx, sy, startled);
            if (col == 0xFFFFFFFF) continue;
            if (alphaPct < 100) col = ScaleColor(col, alphaPct);
            FillBox(left + sx * scale + jitter, top + sy * scale, scale, scale, col);
        }
    }
}

void DrawSoulScaled(int cx, int cy, int scale) {
    int left = cx - (9 * scale) / 2, top = cy - (9 * scale) / 2;
    for (int sy = 0; sy < 9; ++sy) {
        for (int sx = 0; sx < 9; ++sx) {
            char ch = kSoul[sy][sx];
            if (ch == '.') continue;
            uint32_t col = ch == 'W' ? 0xFFE6E6 : 0xFF2828;
            FillBox(left + sx * scale, top + sy * scale, scale, scale, col);
        }
    }
}

void DrawRoomText(int ox, int oy, int scale, int lx, int ly, const std::string& text, int shown) {
    const int n = std::min((int)text.size(), shown);
    for (int i = 0; i < n; ++i) {
        const char ch = text[i];
        const bool decoding = (i >= n - 2) && shown < (int)text.size() && ch != ' ' && ch != '*';
        const int gx = ox + (lx + i * 7) * scale;
        const int gy = oy + ly * scale;
        for (int py = 0; py < 7; ++py) {
            for (int px = 0; px < 5; ++px) {
                bool on = decoding ? mystery::CrypticPixel((i * 5 + m.tickCount) & 7, px, py)
                                   : mystery::GlyphPixel(ch, px, py);
                if (on) FillBox(gx + px * scale, gy + py * scale, scale, scale, decoding ? 0xC8C8D4 : 0xFFFFFF);
            }
        }
    }
}

void RenderFrame(HDC dc, int w, int h) {
    if (!EnsureDib(dc, w, h)) return;
    // Pitch-black void fills the entire player window.
    std::memset(m.bits, 0, (size_t)w * (size_t)h * sizeof(uint32_t));
    const ULONGLONG now = GetTickCount64();
    const double elapsed = (double)(now - m.phaseAt) / 1000.0;

    if (m.phase == Phase::Hallway || m.phase == Phase::Opening) {
        const RECT dr = BigDoorRect(w, h);
        const int scale = (dr.right - dr.left) / mystery::kDoorW;
        const int fadeIn = m.phase == Phase::Hallway ? (int)std::clamp(elapsed * 260.0, 0.0, 100.0) : 100;
        // Faint monochrome hallway floor beneath the door, fading smoothly into pitch black at the sides.
        const int floorTop = dr.bottom - scale * 2;
        const int floorH = scale * 12;
        const int hallW = std::min<int>(w - 16, (int)(dr.right - dr.left) * 5);
        const int hallLeft = (w - hallW) / 2;
        for (int x = hallLeft; x < hallLeft + hallW; ++x) {
            double edge = 1.0 - std::fabs((double)(x - w / 2) / (hallW * 0.5));
            double falloff = std::clamp(edge * 2.2, 0.0, 1.0);
            int shade = (int)(18.0 * falloff * fadeIn / 100.0);
            int rail = (int)(44.0 * falloff * fadeIn / 100.0);
            uint32_t fill = (uint32_t)(shade << 16 | shade << 8 | shade);
            uint32_t line = (uint32_t)(rail << 16 | rail << 8 | rail);
            FillBox(x, floorTop, 1, floorH, fill);
            PutPx(x, floorTop, line);
            PutPx(x, floorTop + floorH - 1, line);
        }
        const bool open = m.phase == Phase::Opening;
        const double breath = 0.5 + 0.5 * std::sin(elapsed * 2.4);
        const int glow = open ? 68 : m.hoverDoor ? (int)(26 + 18 * breath) : (int)(7 + 5 * breath);
        DrawDoorScaled(dr.left, dr.top, scale, open, fadeIn, glow);

        if (m.phase == Phase::Opening) {
            // Blinding white flash blooming out of the open doorway before snapping into room_mysteryman.
            double flash = 0.0;
            if (elapsed > 0.14 && elapsed < 0.50) flash = std::clamp((elapsed - 0.14) / 0.28, 0.0, 1.0);
            else if (elapsed >= 0.50) flash = std::clamp(1.0 - (elapsed - 0.50) / 0.18, 0.0, 1.0);
            if (flash > 0.01) {
                const int pct = (int)(flash * 100.0);
                const size_t n = (size_t)w * (size_t)h;
                for (size_t i = 0; i < n; ++i) m.bits[i] = BlendColor(m.bits[i], 0xFFFFFF, pct);
            }
        }
    } else {
        int scale = 1;
        const RECT vp = RoomViewport(w, h, scale);
        const int ox = vp.left, oy = vp.top;
        // Faint dark grey chamber floor inside the pitch-black void.
        FillBox(ox + 48 * scale, oy + 110 * scale, 224 * scale, 96 * scale, 0x0C0C10);
        FillBox(ox + 48 * scale, oy + 110 * scale, 224 * scale, scale, 0x26262E);
        FillBox(ox + 48 * scale, oy + 206 * scale, 224 * scale, scale, 0x26262E);
        FillBox(ox + 48 * scale, oy + 110 * scale, scale, 97 * scale, 0x26262E);
        FillBox(ox + 271 * scale, oy + 110 * scale, scale, 97 * scale, 0x26262E);

        // Open exit doorway at the bottom edge of the chamber.
        FillBox(ox + 144 * scale, oy + 204 * scale, 32 * scale, 4 * scale, 0x8A8A94);
        FillBox(ox + 147 * scale, oy + 205 * scale, 26 * scale, 3 * scale, 0xDCDCE4);

        // Mystery Man standing dead-center in the room (vanishes in Phase::Vanishing).
        if (m.phase == Phase::Room || m.phase == Phase::Vanishing) {
            const bool startled = m.phase == Phase::Vanishing;
            const int alpha = startled ? (int)std::clamp((1.0 - elapsed / 0.88) * 100.0, 0.0, 100.0) : 100;
            const int hoverY = startled ? 0 : (int)std::lround(std::sin(elapsed * 2.1));
            const bool glitch = m.talking && m.lineIndex < (int)m.lines.size() &&
                                m.shownChars < (int)m.lines[m.lineIndex].size();
            DrawManScaled(ox + 148 * scale, oy + (72 + hoverY) * scale, scale, startled, alpha, glitch);
        }

        // Controllable SOUL.
        DrawSoulScaled(ox + (int)std::lround(m.soulX) * scale, oy + (int)std::lround(m.soulY) * scale, scale);

        // Classic Undertale black dialogue box with crisp white border during Entry Number Seventeen.
        if (m.talking && m.lineIndex < (int)m.lines.size()) {
            const int bx = ox + 16 * scale, by = oy + 166 * scale;
            const int bw = 288 * scale, bh = 62 * scale;
            FillBox(bx, by, bw, bh, 0xFFFFFF);
            FillBox(bx + 2 * scale, by + 2 * scale, bw - 4 * scale, bh - 4 * scale, 0x000000);
            const std::string& line = m.lines[m.lineIndex];
            // Wrap long lines cleanly across two rows inside the box.
            constexpr size_t kCols = 36;
            if (line.size() <= kCols) {
                DrawRoomText(ox, oy, scale, 28, 184, line, m.shownChars);
            } else {
                size_t split = line.rfind(' ', kCols);
                if (split == std::string::npos || split < 12) split = kCols;
                DrawRoomText(ox, oy, scale, 28, 178, line.substr(0, split), m.shownChars);
                if (m.shownChars > (int)split)
                    DrawRoomText(ox, oy, scale, 28, 194, line.substr(split + 1), m.shownChars - (int)split - 1);
            }
            // Blinking prompt arrow when the line has finished typing.
            if (m.shownChars >= (int)line.size() && ((m.tickCount / 10) & 1) == 0) {
                const int px = ox + 286 * scale, py = oy + 214 * scale;
                FillBox(px, py, 5 * scale, scale, 0xFFFFFF);
                FillBox(px + scale, py + scale, 3 * scale, scale, 0xFFFFFF);
                FillBox(px + 2 * scale, py + 2 * scale, scale, scale, 0xFFFFFF);
            }
        }
    }

    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    StretchDIBits(dc, 0, 0, w, h, 0, 0, w, h, m.bits, &bi, DIB_RGB_COLORS, SRCCOPY);
}

void StepTick() {
    const ULONGLONG now = GetTickCount64();
    const float dt = m.lastTick ? std::min(0.08f, (float)(now - m.lastTick) / 1000.0f) : 0.033f;
    m.lastTick = now;
    ++m.tickCount;

    if (m.phase == Phase::Hallway) {
        if (m.themeEndsAt && now >= m.themeEndsAt) StartHallwayDrone();
    } else if (m.phase == Phase::Opening) {
        if (now - m.phaseAt >= 680) EnterRoom();
    } else if (m.phase == Phase::Room) {
        // Loop Gaster's Theme / ANOTHER HIM unbroken while Mystery Man is present.
        if (m.themeEndsAt && now >= m.themeEndsAt) StartGasterTheme();
        if (m.talking) {
            if (m.lineIndex < (int)m.lines.size()) {
                const std::string& line = m.lines[m.lineIndex];
                if (m.shownChars < (int)line.size() && (m.tickCount % 2) == 0) ++m.shownChars;
            }
        } else {
            // Smooth SOUL movement by keyboard or click target.
            float vx = 0, vy = 0;
            if (GetKeyState(VK_LEFT) < 0 || GetKeyState('A') < 0) vx -= 1;
            if (GetKeyState(VK_RIGHT) < 0 || GetKeyState('D') < 0) vx += 1;
            if (GetKeyState(VK_UP) < 0 || GetKeyState('W') < 0) vy -= 1;
            if (GetKeyState(VK_DOWN) < 0 || GetKeyState('S') < 0) vy += 1;
            if (vx != 0 || vy != 0) {
                m.hasTarget = false;
                m.talkOnArrive = m.exitOnArrive = false;
                float len = std::sqrt(vx * vx + vy * vy);
                m.soulX += (vx / len) * 86.0f * dt;
                m.soulY += (vy / len) * 86.0f * dt;
            } else if (m.hasTarget) {
                float dx = m.targetX - m.soulX, dy = m.targetY - m.soulY;
                float dist = std::sqrt(dx * dx + dy * dy);
                if (dist <= 3.0f) {
                    m.soulX = m.targetX;
                    m.soulY = m.targetY;
                    m.hasTarget = false;
                    if (m.talkOnArrive) {
                        m.talkOnArrive = false;
                        StartOrAdvanceDialogue();
                    } else if (m.exitOnArrive) {
                        m.exitOnArrive = false;
                        FinishAndClose();
                        return;
                    }
                } else {
                    float step = std::min(dist, 98.0f * dt);
                    m.soulX += dx / dist * step;
                    m.soulY += dy / dist * step;
                }
            }
            m.soulX = std::clamp(m.soulX, 58.0f, 262.0f);
            m.soulY = std::clamp(m.soulY, 126.0f, 204.0f);
            // Walking back through the bottom exit doorway leaves the room.
            if (m.soulY >= 201.0f && std::fabs(m.soulX - 160.0f) < 18.0f) {
                FinishAndClose();
                return;
            }
        }
    } else if (m.phase == Phase::Vanishing) {
        if (now - m.phaseAt >= 950) {
            m.phase = Phase::Empty;
            m.phaseAt = now;
        }
    } else if (m.phase == Phase::Empty) {
        float vx = 0, vy = 0;
        if (GetKeyState(VK_LEFT) < 0 || GetKeyState('A') < 0) vx -= 1;
        if (GetKeyState(VK_RIGHT) < 0 || GetKeyState('D') < 0) vx += 1;
        if (GetKeyState(VK_UP) < 0 || GetKeyState('W') < 0) vy -= 1;
        if (GetKeyState(VK_DOWN) < 0 || GetKeyState('S') < 0) vy += 1;
        if (vx != 0 || vy != 0) {
            m.hasTarget = false;
            m.exitOnArrive = false;
            float len = std::sqrt(vx * vx + vy * vy);
            m.soulX += (vx / len) * 86.0f * dt;
            m.soulY += (vy / len) * 86.0f * dt;
        } else if (m.hasTarget) {
            float dx = m.targetX - m.soulX, dy = m.targetY - m.soulY;
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= 3.0f) {
                m.soulX = m.targetX;
                m.soulY = m.targetY;
                m.hasTarget = false;
                if (m.exitOnArrive) {
                    FinishAndClose();
                    return;
                }
            } else {
                float step = std::min(dist, 98.0f * dt);
                m.soulX += dx / dist * step;
                m.soulY += dy / dist * step;
            }
        }
        m.soulX = std::clamp(m.soulX, 58.0f, 262.0f);
        m.soulY = std::clamp(m.soulY, 126.0f, 204.0f);
        if (m.soulY >= 201.0f && std::fabs(m.soulX - 160.0f) < 18.0f) {
            FinishAndClose();
            return;
        }
    }

    if (m.hwnd) InvalidateRect(m.hwnd, nullptr, FALSE);
}

LRESULT CALLBACK MysteryProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            RenderFrame(dc, rc.right - rc.left, rc.bottom - rc.top);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kTickTimer) StepTick();
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                RECT rc;
                GetClientRect(hwnd, &rc);
                bool hand = false;
                if (m.phase == Phase::Hallway) {
                    RECT dr = BigDoorRect(rc.right - rc.left, rc.bottom - rc.top);
                    hand = PtInRect(&dr, pt) != 0;
                } else if (m.phase == Phase::Room || m.phase == Phase::Empty) {
                    hand = true;
                }
                SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE: {
            RECT rc;
            GetClientRect(hwnd, &rc);
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (m.phase == Phase::Hallway) {
                RECT dr = BigDoorRect(rc.right - rc.left, rc.bottom - rc.top);
                m.hoverDoor = PtInRect(&dr, pt) != 0;
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            RECT rc;
            GetClientRect(hwnd, &rc);
            const int w = rc.right - rc.left, h = rc.bottom - rc.top;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (m.phase == Phase::Hallway) {
                RECT dr = BigDoorRect(w, h);
                if (PtInRect(&dr, pt)) BeginOpeningDoor();
                else FinishAndClose();
                return 0;
            }
            if (m.phase == Phase::Room) {
                if (m.talking) {
                    StartOrAdvanceDialogue();
                    return 0;
                }
                int scale = 1;
                RECT vp = RoomViewport(w, h, scale);
                float lx = (float)(pt.x - vp.left) / scale;
                float ly = (float)(pt.y - vp.top) / scale;
                // Clicking Mystery Man walks right up to him and begins Entry Number Seventeen.
                if (lx >= 140 && lx <= 180 && ly >= 66 && ly <= 130) {
                    m.targetX = 160.0f;
                    m.targetY = 132.0f;
                    m.hasTarget = true;
                    m.talkOnArrive = true;
                    m.exitOnArrive = false;
                } else if (lx >= 138 && lx <= 182 && ly >= 196 && ly <= 214) {
                    m.targetX = 160.0f;
                    m.targetY = 202.0f;
                    m.hasTarget = true;
                    m.exitOnArrive = true;
                    m.talkOnArrive = false;
                } else {
                    m.targetX = std::clamp(lx, 58.0f, 262.0f);
                    m.targetY = std::clamp(ly, 126.0f, 200.0f);
                    m.hasTarget = true;
                    m.talkOnArrive = m.exitOnArrive = false;
                }
                return 0;
            }
            if (m.phase == Phase::Empty) {
                int scale = 1;
                RECT vp = RoomViewport(w, h, scale);
                float lx = (float)(pt.x - vp.left) / scale;
                float ly = (float)(pt.y - vp.top) / scale;
                if (lx >= 138 && lx <= 182 && ly >= 196 && ly <= 214) {
                    FinishAndClose();
                } else {
                    m.targetX = std::clamp(lx, 58.0f, 262.0f);
                    m.targetY = std::clamp(ly, 126.0f, 200.0f);
                    m.hasTarget = true;
                    m.exitOnArrive = false;
                }
                return 0;
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                FinishAndClose();
                return 0;
            }
            if (wp == VK_RETURN || wp == VK_SPACE || wp == 'Z') {
                if (m.phase == Phase::Hallway) {
                    BeginOpeningDoor();
                } else if (m.phase == Phase::Room) {
                    if (m.talking) {
                        StartOrAdvanceDialogue();
                    } else {
                        float dx = m.soulX - 160.0f, dy = m.soulY - 128.0f;
                        if (dx * dx + dy * dy <= 42.0f * 42.0f) {
                            StartOrAdvanceDialogue();
                        } else {
                            m.targetX = 160.0f;
                            m.targetY = 132.0f;
                            m.hasTarget = true;
                            m.talkOnArrive = true;
                        }
                    }
                } else if (m.phase == Phase::Empty) {
                    FinishAndClose();
                }
                return 0;
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kTickTimer);
            if (m.hwnd == hwnd) m.hwnd = nullptr;
            FreeDib();
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void RegisterMysteryClass() {
    static bool done = false;
    if (done) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = MysteryProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kMysteryClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    done = true;
}

}  // namespace

void ShowMysteryOverlay() {
    if (!g.hwnd || m.hwnd || g.size != ViewSize::Normal) return;
    RegisterMysteryClass();
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    m = {};
    m.phase = Phase::Hallway;
    m.phaseAt = m.lastTick = GetTickCount64();
    m.hwnd = CreateWindowExW(0, kMysteryClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                             0, 0, rc.right - rc.left, rc.bottom - rc.top, g.hwnd, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    if (!m.hwnd) return;
    SetWindowPos(m.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    if (g.playing != kNone && !g.engine.Paused()) {
        TogglePause();
        m.pausedMusic = true;
    }
    StartHallwayDrone();
    SetFocus(m.hwnd);
    SetTimer(m.hwnd, kTickTimer, kTickMs, nullptr);
    InvalidateRect(m.hwnd, nullptr, FALSE);
}

void ResizeMysteryOverlay() {
    if (!m.hwnd || !g.hwnd) return;
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    SetWindowPos(m.hwnd, HWND_TOP, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOACTIVATE);
    InvalidateRect(m.hwnd, nullptr, FALSE);
}

void CloseMysteryOverlay() {
    if (!m.hwnd) return;
    sfx::StopClip();
    HWND old = m.hwnd;
    m.hwnd = nullptr;
    KillTimer(old, kTickTimer);
    DestroyWindow(old);
    FreeDib();
}

bool MysteryOverlayOpen() { return m.hwnd != nullptr; }

void OnMysteryHallwayStep() {
    if (!g.hwnd || g.startupTheme || g.size != ViewSize::Normal || m.hwnd) return;
    if (mystery::OnHallwayStep(g.rng()) && mystery::DoorVisible()) ShowMysteryOverlay();
}

void OnMysterySearchWhisper(std::wstring_view query) {
    if (!g.hwnd || g.startupTheme || g.size != ViewSize::Normal || m.hwnd) return;
    std::u16string lowered;
    lowered.reserve(query.size());
    for (wchar_t ch : query) {
        if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
        lowered.push_back((char16_t)ch);
    }
    if (mystery::OnSearchWhisper(lowered) && mystery::DoorVisible()) ShowMysteryOverlay();
}

}  // namespace app
