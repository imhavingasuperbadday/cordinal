// Lightweight portable 3D software renderer for the Bookshelf, CD jewel cases, vertical bookcase
// spines, 3D Showcase (Cover Flow), and the 3D open jewel-case optical Disc Tray.
// Pure C++20 writing into a 32-bit BGRA top-down pixel buffer (blitted via StretchDIBits on Windows
// and SDL_UpdateTexture on Linux) with true 3D vertex projection, perspective-correct 1/z texture
// mapping, procedural shelf lighting & floor reflections, and zero external dependencies.
#pragma once
#include "theme_palette.h"

#include <cstdint>
#include <vector>

namespace shelf3d {

struct Pt2 {
    float x = 0.0f, y = 0.0f;
};

// Top-down 32-bit BGRA pixel surface (0xAARRGGBB in little-endian uint32_t).
struct Canvas {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;

    void Resize(int w, int h);
    void Clear(Rgb bg);
    void Release();
    bool Empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
};

// Lightweight view of a decoded cover image (32-bit BGRA, top-down, same layout as ArtImage).
struct TextureView {
    const uint32_t* pixels = nullptr;
    int width = 0, height = 0;
    bool Valid() const { return pixels && width > 0 && height > 0; }
};

struct CaseParams {
    int cx = 0;                 // horizontal center of case base on shelf
    int floorY = 0;             // shelf surface Y where the bottom of the case rests
    int size = 128;             // cover square size in pixels
    int discCount = 1;          // > 1 makes the 3D box visibly thicker (multi-disc / box set)
    float yawDeg = 22.0f;       // Y-axis rotation in degrees (+ turns front toward right, showing left spine)
    float pitchDeg = -6.0f;     // X-axis tilt in degrees (- tilts top slightly back / shows top edge)
    float pull = 0.0f;          // 0..1 hover/select forward pull & lift
    float discPeek = 0.0f;      // 0..1 optical disc sliding out the right side of the sleeve
    float spinAngle = 0.0f;     // radians for optical disc specular sheen
    float specX = 0.35f;        // 0..1 interactive specular reflection center X
    float specY = 0.30f;        // 0..1 interactive specular reflection center Y
    Rgb spineColor = 0x3A4A6B;
    bool selected = false;
    bool hovered = false;
    bool dropTarget = false;
    bool drawReflection = true;
    bool drawShadow = true;
    bool printedDisc = true;    // render peeking disc with printed album artwork when cover exists
    // Output: projected 2D front cover corners (TL, TR, BR, BL) so callers can place crisp labels/hit-tests!
    Pt2 frontQuad[4]{};
};

struct SpineParams {
    int x = 0;                  // left edge of spine front face
    int floorY = 0;             // shelf surface Y where bottom rests
    int width = 26, height = 148;
    float depthFrac = 1.0f;     // 0.85..1.15 subtle organic depth variation
    float vanishX = 400.0f;     // horizontal vanishing point X for true 1-point perspective top face!
    float pull = 0.0f;          // 0..1 smooth 3D pull-out forward off the shelf
    Rgb color = 0x3A4A6B;
    bool selected = false;
    bool hovered = false;
    bool dropTarget = false;
    bool multiDisc = false;
    // Output: exact front face bounds for clipped rotated spine typography
    int outX = 0, outY = 0, outW = 0, outH = 0;
};

struct DiscParams {
    int cx = 0, cy = 0;
    int radius = 56;
    float squashX = 1.0f;       // < 1.0 gives foreshortened 3D elliptical disc (e.g. peeking from tilted case)
    float squashY = 1.0f;
    float fillRatio = 0.0f;     // 0..1+ burned data ring fraction
    float spinAngle = 0.0f;     // radians
    bool overCapacity = false;
    bool active = false;
};

struct PrintedDiscParams {
    int cx = 0, cy = 0;
    int radius = 72;
    float squashX = 1.0f;
    float squashY = 1.0f;
    float spinAngle = 0.0f;     // radians (rotates printed artwork + micro-grooves)
    Rgb fallbackColor = 0x3A4A6B;
    bool drawShadow = true;
    bool active = false;
    bool scratching = false;    // subtle tactile DJ jog-wheel rim highlight while grabbed & rotated
    float burnRingRatio = 0.0f; // optional subtle burn progress ring (>0 in Disc Tray)
    bool overCapacity = false;
};

// Extracts a vibrant, palette-safe spine/accent color (0xRRGGBB) from a BGRA cover image.
Rgb ExtractCoverColor(TextureView tex, bool dark);

// Draws a true 1-point perspective 3D bookcase tier: recessed backwall with overhead gallery LED
// light pools, angled inner left/right cabinet walls receding to the vanishing point, textured
// perspective shelf plank, beveled front fascia, and cast drop shadow below.
void DrawShelfTier(Canvas& c, int x, int y, int w, int bayHeight, int ledgeHeight, const Palette& pal,
                   bool dropTarget, float scale, int lightPools = 3);

// Draws a 3D Showcase stage background (radial ambient cover glow + glossy reflective dark floor).
void DrawShowcaseStage(Canvas& c, int x, int y, int w, int h, Rgb ambientColor, const Palette& pal, float scale);

// Draws a true 3D perspective-projected jewel case / album box with 1/z perspective-correct
// bilinear cover texturing, 3D extruded spine & top faces, sleek acrylic edge highlights,
// directional cast shadow, glossy shelf reflection, optional peeking optical disc, and 3D polygon rim.
void DrawCase3D(Canvas& c, CaseParams& p, TextureView cover, const Palette& pal, float scale);

// Draws a 3D vertical bookcase spine with true 1-point perspective top face receding toward
// vanishX, beveled cylindrical front face, glossy floor reflection, and smooth 3D slide-out.
void DrawSpine3D(Canvas& c, SpineParams& p, const Palette& pal, float scale);

// Draws a 3D iridescent optical disc (circular or perspective-foreshortened ellipse) with
// rotating prismatic specular arcs and concentric accent data-fill rings.
void DrawOpticalDisc3D(Canvas& c, const DiscParams& p, const Palette& pal, float scale);

// Draws a studio-grade printed picture-disc optical CD with the album cover printed directly onto
// the disc face, holographic mirror bevel rings, studio specular sweep, frosted polycarbonate
// clamping hub, and punched-out transparent spindle hole.
void DrawPrintedDisc(Canvas& c, const PrintedDiscParams& p, TextureView cover, const Palette& pal, float scale);
void DrawPrintedDiscToBuffer(uint32_t* bgraPixels, int bufW, int bufH, const PrintedDiscParams& p,
                             TextureView cover, const Palette& pal, float scale);

// Draws a realistic 3D open jewel case resting on a desk in the Disc Tray: slightly angled left
// cover flap + clear plastic hinge + dark ribbed CD well + gleaming optical disc + soft desk shadow.
void DrawOpenJewelCase3D(Canvas& c, int x, int y, int w, int h, TextureView cover, Rgb tint,
                         float fillRatio, float spinAngle, bool overCap, bool active, bool coverHover,
                         const Palette& pal, float scale);

// Primitive helpers.
void FillRectAlpha(Canvas& c, int x, int y, int w, int h, Rgb rgb, uint8_t alpha);
void FillGradV(Canvas& c, int x, int y, int w, int h, Rgb top, Rgb bot, uint8_t alpha = 255);
void DrawBorder(Canvas& c, int x, int y, int w, int h, Rgb rgb, uint8_t alpha = 255, int thick = 1);

}  // namespace shelf3d
