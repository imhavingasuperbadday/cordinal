// Lightweight, high-speed portable 3D software renderer for the Bookshelf, CD jewel cases,
// vertical bookcase spines, 3D Showcase (Cover Flow), printed picture-disc CDs, and the 3D open
// jewel-case optical Disc Tray (shelf_render.h).
#include "shelf_render.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace shelf3d {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

struct Vtx {
    float x = 0, y = 0;  // projected screen coords
    float invZ = 1.0f;   // 1 / cameraZ for perspective-correct UV
    float u = 0, v = 0;
};

struct RenderLuts {
    std::array<uint8_t, 256> spec{};     // Gaussian acrylic specular LUT (0..255 for dSpec in [0..1.5])
    std::array<Rgb, 256> rainbow{};      // Prismatic CD iridescence LUT
    std::array<int8_t, 256> sin8{};      // Fast -127..127 sine table for grooves/curvature

    RenderLuts() {
        for (int i = 0; i < 256; ++i) {
            float d = (float)i * (1.5f / 255.0f);
            float g = std::exp(-d * d * 34.0f);
            spec[i] = (uint8_t)std::clamp((int)(g * 255.0f + 0.5f), 0, 255);

            float a = (float)i * (2.0f * kPi / 256.0f);
            int r = (int)((0.5f + 0.5f * std::sin(a)) * 255.0f + 0.5f);
            int gr = (int)((0.5f + 0.5f * std::sin(a + 2.0943951f)) * 255.0f + 0.5f);
            int b = (int)((0.5f + 0.5f * std::sin(a + 4.1887902f)) * 255.0f + 0.5f);
            rainbow[i] = (Rgb)((std::clamp(r, 0, 255) << 16) | (std::clamp(gr, 0, 255) << 8) | std::clamp(b, 0, 255));
            sin8[i] = (int8_t)std::clamp((int)(std::sin(a) * 127.0f), -127, 127);
        }
    }
};

const RenderLuts& Luts() {
    static const RenderLuts kLuts;
    return kLuts;
}

inline uint32_t PackBgra(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

inline uint32_t RgbToBgra(Rgb c, uint8_t a = 255) {
    return ((uint32_t)a << 24) | (c & 0x00FFFFFFu);
}

inline uint8_t Div255(uint32_t v) {
    v += 128u;
    return (uint8_t)((v + (v >> 8)) >> 8);
}

inline Rgb MixRgb(Rgb a, Rgb b, float t) {
    int ti = std::clamp((int)(t * 256.0f + 0.5f), 0, 256);
    int inv = 256 - ti;
    uint32_t r = (((a >> 16) & 0xFF) * inv + ((b >> 16) & 0xFF) * ti) >> 8;
    uint32_t g = (((a >> 8) & 0xFF) * inv + ((b >> 8) & 0xFF) * ti) >> 8;
    uint32_t bl = ((a & 0xFF) * inv + (b & 0xFF) * ti) >> 8;
    return (Rgb)((r << 16) | (g << 8) | bl);
}

inline Rgb MixRgb256(Rgb a, Rgb b, int ti) {
    int inv = 256 - ti;
    uint32_t rb = (((a & 0x00FF00FFu) * (uint32_t)inv + (b & 0x00FF00FFu) * (uint32_t)ti) >> 8) & 0x00FF00FFu;
    uint32_t g = (((a & 0x0000FF00u) * (uint32_t)inv + (b & 0x0000FF00u) * (uint32_t)ti) >> 8) & 0x0000FF00u;
    return (Rgb)(rb | g);
}

inline Rgb ShadeRgb(Rgb c, float factor) {
    int f = std::max(0, (int)(factor * 256.0f + 0.5f));
    uint32_t r = std::min(255u, (((c >> 16) & 0xFF) * (uint32_t)f) >> 8);
    uint32_t g = std::min(255u, (((c >> 8) & 0xFF) * (uint32_t)f) >> 8);
    uint32_t b = std::min(255u, ((c & 0xFF) * (uint32_t)f) >> 8);
    return (Rgb)((r << 16) | (g << 8) | b);
}

inline Rgb ShadeRgb256(Rgb c, int f) {
    if (f <= 0) return 0;
    uint32_t r = (((c >> 16) & 0xFF) * (uint32_t)f) >> 8;
    uint32_t g = (((c >> 8) & 0xFF) * (uint32_t)f) >> 8;
    uint32_t b = ((c & 0xFF) * (uint32_t)f) >> 8;
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (Rgb)((r << 16) | (g << 8) | b);
}

inline void BlendPixel(uint32_t& dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) return;
    if (sa == 255) {
        dst = PackBgra(sr, sg, sb, 255);
        return;
    }
    uint32_t d = dst;
    uint32_t inv = 255u - sa;
    uint8_t r = Div255(sr * sa + ((d >> 16) & 0xFFu) * inv);
    uint8_t g = Div255(sg * sa + ((d >> 8) & 0xFFu) * inv);
    uint8_t b = Div255(sb * sa + (d & 0xFFu) * inv);
    dst = PackBgra(r, g, b, 255);
}

inline void BlendRgbPtr(uint32_t* px, int bw, int bh, int x, int y, Rgb rgb, uint8_t alpha) {
    if ((unsigned)x >= (unsigned)bw || (unsigned)y >= (unsigned)bh || alpha == 0) return;
    BlendPixel(px[(size_t)y * bw + x], (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, alpha);
}

inline void BlendRgb(Canvas& c, int x, int y, Rgb rgb, uint8_t alpha) {
    BlendRgbPtr(c.pixels.data(), c.width, c.height, x, y, rgb, alpha);
}

inline void AddLightRgb(Canvas& c, int x, int y, uint32_t lr, uint32_t lg, uint32_t lb, int scale256) {
    if ((unsigned)x >= (unsigned)c.width || (unsigned)y >= (unsigned)c.height || scale256 <= 0) return;
    uint32_t& dst = c.pixels[(size_t)y * c.width + x];
    uint32_t d = dst;
    uint32_t r = std::min(255u, ((d >> 16) & 0xFFu) + ((lr * (uint32_t)scale256) >> 8));
    uint32_t g = std::min(255u, ((d >> 8) & 0xFFu) + ((lg * (uint32_t)scale256) >> 8));
    uint32_t b = std::min(255u, (d & 0xFFu) + ((lb * (uint32_t)scale256) >> 8));
    dst = PackBgra((uint8_t)r, (uint8_t)g, (uint8_t)b, 255);
}

// Fast 16.16 fixed-point integer bilinear cover sampler (no floats, 2-channel packed interpolation!).
// u16 and v16 are in [0 .. (side-1)<<16] relative to the centered square crop `(ox, oy)`.
struct TexCrop {
    const uint32_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int side = 0;
    int maxCoord16 = 0;
    int ox = 0, oy = 0;

    static TexCrop From(TextureView tex) {
        TexCrop tc{};
        if (!tex.Valid()) return tc;
        tc.pixels = tex.pixels;
        tc.width = tex.width;
        tc.height = tex.height;
        tc.side = std::min(tex.width, tex.height);
        tc.maxCoord16 = std::max(0, (tc.side - 1) << 16);
        tc.ox = (tex.width - tc.side) / 2;
        tc.oy = (tex.height - tc.side) / 2;
        return tc;
    }

    inline Rgb Sample(int u16, int v16) const {
        if (u16 < 0) u16 = 0;
        else if (u16 > maxCoord16) u16 = maxCoord16;
        if (v16 < 0) v16 = 0;
        else if (v16 > maxCoord16) v16 = maxCoord16;

        int x0 = (u16 >> 16) + ox;
        int y0 = (v16 >> 16) + oy;
        int x1 = x0 + 1 < width ? x0 + 1 : x0;
        int y1 = y0 + 1 < height ? y0 + 1 : y0;
        uint32_t fx = (uint32_t)((u16 >> 8) & 0xFF);
        uint32_t fy = (uint32_t)((v16 >> 8) & 0xFF);
        uint32_t ifx = 256u - fx;
        uint32_t ify = 256u - fy;

        const uint32_t* row0 = pixels + (size_t)y0 * width;
        const uint32_t* row1 = pixels + (size_t)y1 * width;
        uint32_t p00 = row0[x0], p10 = row0[x1];
        uint32_t p01 = row1[x0], p11 = row1[x1];

        uint32_t topRB = (((p00 & 0x00FF00FFu) * ifx + (p10 & 0x00FF00FFu) * fx) >> 8) & 0x00FF00FFu;
        uint32_t topG = (((p00 & 0x0000FF00u) * ifx + (p10 & 0x0000FF00u) * fx) >> 8) & 0x0000FF00u;
        uint32_t botRB = (((p01 & 0x00FF00FFu) * ifx + (p11 & 0x00FF00FFu) * fx) >> 8) & 0x00FF00FFu;
        uint32_t botG = (((p01 & 0x0000FF00u) * ifx + (p11 & 0x0000FF00u) * fx) >> 8) & 0x0000FF00u;

        uint32_t rb = ((topRB * ify + botRB * fy) >> 8) & 0x00FF00FFu;
        uint32_t g = ((topG * ify + botG * fy) >> 8) & 0x0000FF00u;
        return (Rgb)(rb | g);
    }
};

// Fast angle-to-256 index approximation (zero atan2f calls, smooth continuous wrap-around!).
inline uint8_t FastAngle256(float dx, float dy) {
    float ax = std::fabs(dx), ay = std::fabs(dy);
    float denom = ax + ay;
    if (denom < 1e-5f) return 0;
    float q;
    if (dx >= 0.0f) {
        q = dy >= 0.0f ? (ay / denom) : (4.0f - ay / denom);
    } else {
        q = dy >= 0.0f ? (2.0f - ay / denom) : (2.0f + ay / denom);
    }
    return (uint8_t)((int)(q * 64.0f) & 255);
}

// Fast anti-aliased thick line along segment (tight strip stepping along major axis instead of full bbox).
void DrawLineAA(Canvas& c, float x0, float y0, float x1, float y1, Rgb rgb, uint8_t alpha, float thick = 1.4f) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.5f || alpha == 0) return;
    float half = std::max(0.6f, thick * 0.5f);
    int pad = (int)std::ceil(half + 1.0f);
    float invLen2 = 1.0f / (len * len);
    float maxDist = half + 0.65f;
    float maxDist2 = maxDist * maxDist;

    int steps = std::max(1, (int)std::ceil(len));
    float sx = dx / (float)steps, sy = dy / (float)steps;
    // Fast bbox for short/axis-aligned lines, strip-walk for diagonal lines
    if (std::fabs(dx) < 3.0f || std::fabs(dy) < 3.0f) {
        int minX = std::max(0, (int)std::floor(std::min(x0, x1) - pad));
        int maxX = std::min(c.width - 1, (int)std::ceil(std::max(x0, x1) + pad));
        int minY = std::max(0, (int)std::floor(std::min(y0, y1) - pad));
        int maxY = std::min(c.height - 1, (int)std::ceil(std::max(y0, y1) + pad));
        for (int y = minY; y <= maxY; ++y) {
            float py = (float)y + 0.5f;
            for (int x = minX; x <= maxX; ++x) {
                float px = (float)x + 0.5f;
                float t = std::clamp(((px - x0) * dx + (py - y0) * dy) * invLen2, 0.0f, 1.0f);
                float ex = px - (x0 + dx * t), ey = py - (y0 + dy * t);
                float d2 = ex * ex + ey * ey;
                if (d2 >= maxDist2) continue;
                float cov = std::clamp(maxDist - std::sqrt(d2), 0.0f, 1.0f);
                if (cov > 0.02f) BlendRgb(c, x, y, rgb, (uint8_t)(alpha * cov));
            }
        }
        return;
    }
    // Scanline-clipped diagonal band
    int minY = std::max(0, (int)std::floor(std::min(y0, y1) - pad));
    int maxY = std::min(c.height - 1, (int)std::ceil(std::max(y0, y1) + pad));
    float slopeX = dx / dy;
    float bandX = maxDist * (len / std::fabs(dy)) + 1.5f;
    for (int y = minY; y <= maxY; ++y) {
        float py = (float)y + 0.5f;
        float midX = x0 + (py - y0) * slopeX;
        int ix0 = std::max(0, (int)std::floor(midX - bandX));
        int ix1 = std::min(c.width - 1, (int)std::ceil(midX + bandX));
        for (int x = ix0; x <= ix1; ++x) {
            float px = (float)x + 0.5f;
            float t = std::clamp(((px - x0) * dx + (py - y0) * dy) * invLen2, 0.0f, 1.0f);
            float ex = px - (x0 + dx * t), ey = py - (y0 + dy * t);
            float d2 = ex * ex + ey * ey;
            if (d2 >= maxDist2) continue;
            float cov = std::clamp(maxDist - std::sqrt(d2), 0.0f, 1.0f);
            if (cov > 0.02f) BlendRgb(c, x, y, rgb, (uint8_t)(alpha * cov));
        }
    }
    (void)sx;
    (void)sy;
}

enum class QuadStyle : uint8_t { Solid = 0, CoverAcrylic, CoverReflection, SpineSide, TopBevel, ShadowQuad };

struct QuadShader {
    QuadStyle style = QuadStyle::Solid;
    TextureView tex{};
    Rgb colTop = 0, colBot = 0;
    float lightL = 1.0f, lightR = 1.0f;
    float specX = 0.35f, specY = 0.30f;
    uint8_t alpha = 255;
    bool multiDisc = false;
    int discCount = 1;
    bool dark = true;
};

inline float EdgeFn(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

// High-speed perspective-correct 1/z triangle rasterizer with O(1) scanline clipping, 16-pixel
// exact perspective span subdivision, fixed-point integer bilinear filtering, and LUT specular!
void DrawTriPerspective(Canvas& c, const Vtx& a, const Vtx& b, const Vtx& d, const QuadShader& sh) {
    float area = EdgeFn(a.x, a.y, b.x, b.y, d.x, d.y);
    if (std::fabs(area) < 0.25f) return;
    const Vtx *v0 = &a, *v1 = &b, *v2 = &d;
    if (area < 0.0f) {
        std::swap(v1, v2);
        area = -area;
    }
    const float invArea = 1.0f / area;

    const int minX = std::max(0, (int)std::floor(std::min({v0->x, v1->x, v2->x})));
    const int maxX = std::min(c.width - 1, (int)std::ceil(std::max({v0->x, v1->x, v2->x})));
    const int minY = std::max(0, (int)std::floor(std::min({v0->y, v1->y, v2->y})));
    const int maxY = std::min(c.height - 1, (int)std::ceil(std::max({v0->y, v1->y, v2->y})));
    if (minX > maxX || minY > maxY) return;

    // Edge coefficients: w_i(x, y) = A_i * x + B_i * y + C_i
    const float A0 = v2->y - v1->y, B0 = v1->x - v2->x;
    const float A1 = v0->y - v2->y, B1 = v2->x - v0->x;
    const float A2 = v1->y - v0->y, B2 = v0->x - v1->x;

    // Interpolants as linear functions of (x, y): f(x, y) = b0*f0 + b1*f1 + b2*f2
    const float uz0 = v0->u * v0->invZ, vz0 = v0->v * v0->invZ;
    const float uz1 = v1->u * v1->invZ, vz1 = v1->v * v1->invZ;
    const float uz2 = v2->u * v2->invZ, vz2 = v2->v * v2->invZ;

    const float dInvZdx = (A0 * v0->invZ + A1 * v1->invZ + A2 * v2->invZ) * invArea;
    const float dUzdx = (A0 * uz0 + A1 * uz1 + A2 * uz2) * invArea;
    const float dVzdx = (A0 * vz0 + A1 * vz1 + A2 * vz2) * invArea;

    const TexCrop tc = TexCrop::From(sh.tex);
    const bool hasTex = tc.pixels != nullptr;
    const float uvScale = hasTex ? (float)tc.maxCoord16 : 65535.0f;
    const auto& luts = Luts();

    const float startPx = (float)minX + 0.5f;
    const float startPy = (float)minY + 0.5f;
    float w0Row = EdgeFn(v1->x, v1->y, v2->x, v2->y, startPx, startPy);
    float w1Row = EdgeFn(v2->x, v2->y, v0->x, v0->y, startPx, startPy);
    float w2Row = EdgeFn(v0->x, v0->y, v1->x, v1->y, startPx, startPy);

    // Helper: tighten [xL, xR] to exact scanline interval where w0 >= 0 && w1 >= 0 && w2 >= 0!
    auto clipEdge = [](float wAtMinX, float dwdx, int baseX, int& xL, int& xR) -> bool {
        if (std::fabs(dwdx) < 1e-6f) return wAtMinX >= 0.0f;
        float cross = (float)baseX - wAtMinX / dwdx;
        if (dwdx > 0.0f) {
            int cx = (int)std::ceil(cross - 1e-5f);
            if (cx > xL) xL = cx;
        } else {
            int cx = (int)std::floor(cross + 1e-5f);
            if (cx < xR) xR = cx;
        }
        return xL <= xR;
    };

    constexpr int kSpan = 16;

    for (int y = minY; y <= maxY; ++y, w0Row += B0, w1Row += B1, w2Row += B2) {
        int xL = minX, xR = maxX;
        if (!clipEdge(w0Row, A0, minX, xL, xR)) continue;
        if (!clipEdge(w1Row, A1, minX, xL, xR)) continue;
        if (!clipEdge(w2Row, A2, minX, xL, xR)) continue;

        float dx0 = (float)(xL - minX);
        float w0 = w0Row + A0 * dx0;
        float w1 = w1Row + A1 * dx0;
        float w2 = w2Row + A2 * dx0;

        // Guard rounding on endpoints
        while (xL <= xR && (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)) {
            ++xL;
            w0 += A0;
            w1 += A1;
            w2 += A2;
        }
        if (xL > xR) continue;

        float b0 = w0 * invArea, b1 = w1 * invArea, b2 = w2 * invArea;
        float invZ = b0 * v0->invZ + b1 * v1->invZ + b2 * v2->invZ;
        float uz = b0 * uz0 + b1 * uz1 + b2 * uz2;
        float vz = b0 * vz0 + b1 * vz1 + b2 * vz2;

        uint32_t* dstRow = c.pixels.data() + (size_t)y * c.width;
        int x = xL;

        while (x <= xR) {
            int seg = std::min(kSpan, xR - x + 1);
            float z0 = invZ > 1e-6f ? (1.0f / invZ) : 0.0f;
            float u0 = std::clamp(uz * z0, 0.0f, 1.0f);
            float v0f = std::clamp(vz * z0, 0.0f, 1.0f);

            float nextInvZ = invZ + dInvZdx * (float)seg;
            float nextUz = uz + dUzdx * (float)seg;
            float nextVz = vz + dVzdx * (float)seg;

            float endInvZ = invZ + dInvZdx * (float)(seg - 1);
            float endUz = uz + dUzdx * (float)(seg - 1);
            float endVz = vz + dVzdx * (float)(seg - 1);
            float z1 = endInvZ > 1e-6f ? (1.0f / endInvZ) : 0.0f;
            float u1 = std::clamp(endUz * z1, 0.0f, 1.0f);
            float v1f = std::clamp(endVz * z1, 0.0f, 1.0f);

            float invSeg = seg > 1 ? (1.0f / (float)(seg - 1)) : 0.0f;
            float du = (u1 - u0) * invSeg;
            float dv = (v1f - v0f) * invSeg;

            if (sh.style == QuadStyle::CoverAcrylic && hasTex && sh.alpha == 255) {
                int u16 = (int)(u0 * uvScale);
                int v16 = (int)(v0f * uvScale);
                int du16 = (int)(du * uvScale);
                int dv16 = (int)(dv * uvScale);
                float u = u0, vf = v0f;
                for (int i = 0; i < seg; ++i, ++x, u16 += du16, v16 += dv16, u += du, vf += dv) {
                    Rgb pxCol = tc.Sample(u16, v16);
                    int shade256 = (int)((sh.lightL + (sh.lightR - sh.lightL) * u) * (1.05f - 0.12f * vf) * 256.0f);
                    pxCol = ShadeRgb256(pxCol, shade256);

                    if (u < 0.032f) {
                        pxCol = MixRgb256(pxCol, 0xDDE8FA, 36);
                    } else if (u < 0.042f) {
                        pxCol = ShadeRgb256(pxCol, 184);
                    }
                    float dSpec = std::fabs((u - sh.specX) * 0.78f + (vf - sh.specY) * 0.62f);
                    if (dSpec < 1.49f) {
                        int g = luts.spec[(int)(dSpec * (255.0f / 1.5f))];
                        if (g > 3) pxCol = MixRgb256(pxCol, 0xFFFFFF, (g * 36) >> 8);
                    }
                    if (vf < 0.015f || u > 0.986f) pxCol = MixRgb256(pxCol, 0xFFFFFF, 56);
                    else if (vf > 0.985f) pxCol = ShadeRgb256(pxCol, 174);
                    dstRow[x] = RgbToBgra(pxCol, 255);
                }
            } else if (sh.style == QuadStyle::CoverReflection) {
                int u16 = (int)(u0 * uvScale);
                int du16 = (int)(du * uvScale);
                float vf = v0f;
                for (int i = 0; i < seg; ++i, ++x, u16 += du16, vf += dv) {
                    float fade = 1.0f - vf;
                    uint8_t outA = (uint8_t)(sh.alpha * fade * fade);
                    if (outA < 2) continue;
                    float rv = 1.0f - vf * 0.45f;
                    Rgb pxCol = hasTex ? tc.Sample(u16, (int)(rv * uvScale))
                                       : MixRgb(sh.colTop, sh.colBot, rv);
                    BlendPixel(dstRow[x], (pxCol >> 16) & 0xFF, (pxCol >> 8) & 0xFF, pxCol & 0xFF, outA);
                }
            } else if (sh.style == QuadStyle::ShadowQuad) {
                float u = u0, vf = v0f;
                for (int i = 0; i < seg; ++i, ++x, u += du, vf += dv) {
                    float fu = (u - 0.5f) * 2.0f, fv = (vf - 0.5f) * 2.0f;
                    float d2 = fu * fu + fv * fv;
                    if (d2 >= 1.0f) continue;
                    float s = 1.0f - d2;
                    BlendPixel(dstRow[x], 0, 0, 0, (uint8_t)(sh.alpha * s * s));
                }
            } else {
                float u = u0, vf = v0f;
                int u16 = (int)(u0 * uvScale), v16 = (int)(v0f * uvScale);
                int du16 = (int)(du * uvScale), dv16 = (int)(dv * uvScale);
                for (int i = 0; i < seg; ++i, ++x, u += du, vf += dv, u16 += du16, v16 += dv16) {
                    Rgb pxCol;
                    if (hasTex) {
                        pxCol = tc.Sample(u16, v16);
                    } else {
                        pxCol = MixRgb256(sh.colTop, sh.colBot, (int)(vf * 256.0f));
                        if (sh.style == QuadStyle::CoverAcrylic) {
                            float du0 = u - 0.5f, dv0 = vf - 0.5f;
                            float r2 = du0 * du0 + dv0 * dv0;
                            if (r2 > 0.0196f && r2 < 0.1936f) {
                                int groove = 248 + (luts.sin8[(int)(r2 * 520.0f) & 255] >> 4);
                                pxCol = ShadeRgb256(pxCol, groove);
                            }
                            if ((u > 0.06f && u < 0.94f && (std::fabs(vf - 0.06f) < 0.008f || std::fabs(vf - 0.94f) < 0.008f)) ||
                                (vf > 0.06f && vf < 0.94f && (std::fabs(u - 0.06f) < 0.008f || std::fabs(u - 0.94f) < 0.008f))) {
                                pxCol = MixRgb256(pxCol, 0xFFFFFF, 26);
                            }
                        }
                    }

                    int shade256 = (int)((sh.lightL + (sh.lightR - sh.lightL) * u) * (1.05f - 0.12f * vf) * 256.0f);
                    pxCol = ShadeRgb256(pxCol, shade256);

                    if (sh.style == QuadStyle::CoverAcrylic) {
                        if (u < 0.032f) pxCol = MixRgb256(pxCol, 0xDDE8FA, 36);
                        else if (u < 0.042f) pxCol = ShadeRgb256(pxCol, 184);
                        float dSpec = std::fabs((u - sh.specX) * 0.78f + (vf - sh.specY) * 0.62f);
                        if (dSpec < 1.49f) {
                            int g = luts.spec[(int)(dSpec * (255.0f / 1.5f))];
                            if (g > 3) pxCol = MixRgb256(pxCol, 0xFFFFFF, (g * 36) >> 8);
                        }
                        if (vf < 0.015f || u > 0.986f) pxCol = MixRgb256(pxCol, 0xFFFFFF, 56);
                        else if (vf > 0.985f) pxCol = ShadeRgb256(pxCol, 174);
                    } else if (sh.style == QuadStyle::SpineSide) {
                        int cyl = 220 + ((luts.sin8[(int)(u * 127.0f) & 255] * 46) >> 7);
                        pxCol = ShadeRgb256(pxCol, cyl);
                        if (sh.multiDisc && sh.discCount > 1) {
                            int splits = std::min(sh.discCount - 1, 3);
                            for (int k = 1; k <= splits; ++k) {
                                float pos = (float)k / (float)(splits + 1);
                                if (std::fabs(u - pos) < 0.055f) pxCol = ShadeRgb256(pxCol, 148);
                            }
                        }
                        if (u < 0.08f || u > 0.92f) pxCol = MixRgb256(pxCol, 0xFFFFFF, 30);
                    } else if (sh.style == QuadStyle::TopBevel) {
                        if (vf > 0.82f) pxCol = MixRgb256(pxCol, 0xFFFFFF, 72);
                    }

                    if (sh.alpha == 255) dstRow[x] = RgbToBgra(pxCol, 255);
                    else BlendPixel(dstRow[x], (pxCol >> 16) & 0xFF, (pxCol >> 8) & 0xFF, pxCol & 0xFF, sh.alpha);
                }
            }

            invZ = nextInvZ;
            uz = nextUz;
            vz = nextVz;
        }
    }
}

void DrawQuadPerspective(Canvas& c, const Vtx q[4], const QuadShader& sh) {
    DrawTriPerspective(c, q[0], q[1], q[2], sh);
    DrawTriPerspective(c, q[0], q[2], q[3], sh);
}

void DrawHorizontalTrapezoid(Canvas& c, float yTop, float yBot, float xTL, float xTR, float xBL, float xBR,
                             Rgb colTop, Rgb colBot, uint8_t alpha = 255, bool woodGrain = false, bool dark = true) {
    if (yBot <= yTop + 0.5f || alpha == 0) return;
    int iy0 = std::max(0, (int)std::floor(yTop));
    int iy1 = std::min(c.height - 1, (int)std::ceil(yBot));
    float invH = 1.0f / (yBot - yTop);
    const auto& luts = Luts();
    for (int y = iy0; y <= iy1; ++y) {
        float v = ((float)y + 0.5f - yTop) * invH;
        if (v < 0.0f || v > 1.0f) continue;
        float xl = xTL + (xBL - xTL) * v;
        float xr = xTR + (xBR - xTR) * v;
        if (xr <= xl + 0.5f) continue;
        Rgb baseRow = MixRgb(colTop, colBot, v);
        if (woodGrain) {
            int g = 248 + ((luts.sin8[(y * 19 + (int)(v * 44.0f)) & 255] * 8) >> 7);
            baseRow = ShadeRgb256(baseRow, g);
        }
        int ix0 = std::max(0, (int)std::floor(xl));
        int ix1 = std::min(c.width - 1, (int)std::ceil(xr));
        float invSpan = 1.0f / std::max(1.0f, xr - xl);
        uint32_t* dstRow = c.pixels.data() + (size_t)y * c.width;
        if (!woodGrain && alpha == 255) {
            uint32_t solid = RgbToBgra(baseRow, 255);
            int innerL = std::min(ix1 + 1, std::max(ix0, (int)std::ceil(xl + 1.0f)));
            int innerR = std::max(innerL, std::min(ix1, (int)std::floor(xr - 1.0f)));
            for (int x = ix0; x < innerL; ++x) {
                float e = std::clamp((float)x + 0.5f - xl, 0.0f, 1.0f);
                BlendPixel(dstRow[x], (baseRow >> 16) & 0xFF, (baseRow >> 8) & 0xFF, baseRow & 0xFF, (uint8_t)(255.0f * e));
            }
            for (int x = innerL; x < innerR; ++x) dstRow[x] = solid;
            for (int x = innerR; x <= ix1; ++x) {
                float e = std::clamp(xr - ((float)x + 0.5f), 0.0f, 1.0f);
                BlendPixel(dstRow[x], (baseRow >> 16) & 0xFF, (baseRow >> 8) & 0xFF, baseRow & 0xFF, (uint8_t)(255.0f * e));
            }
            continue;
        }
        for (int x = ix0; x <= ix1; ++x) {
            float u = ((float)x + 0.5f - xl) * invSpan;
            Rgb col = baseRow;
            if (woodGrain) {
                float d = std::fabs(u - 0.5f) * 2.0f;
                float sideAO = 1.0f - 0.16f * (d * d * d);
                col = ShadeRgb256(col, (int)((dark ? sideAO : (0.94f + 0.06f * sideAO)) * 256.0f));
            }
            float dl = (float)x + 0.5f - xl;
            float dr = xr - ((float)x + 0.5f);
            if (alpha == 255 && dl >= 1.0f && dr >= 1.0f) {
                dstRow[x] = RgbToBgra(col, 255);
            } else {
                float edge = std::min(std::clamp(dl, 0.0f, 1.0f), std::clamp(dr, 0.0f, 1.0f));
                BlendPixel(dstRow[x], (col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF, (uint8_t)(alpha * edge));
            }
        }
    }
}

void DrawSoftEllipseShadowPtr(uint32_t* px, int bw, int bh, float cx, float cy, float rx, float ry, uint8_t maxAlpha) {
    if (rx <= 1.0f || ry <= 1.0f || maxAlpha == 0) return;
    int x0 = std::max(0, (int)std::floor(cx - rx));
    int x1 = std::min(bw - 1, (int)std::ceil(cx + rx));
    int y0 = std::max(0, (int)std::floor(cy - ry));
    int y1 = std::min(bh - 1, (int)std::ceil(cy + ry));
    float invRx = 1.0f / rx, invRy = 1.0f / ry;
    for (int y = y0; y <= y1; ++y) {
        float dy = ((float)y + 0.5f - cy) * invRy;
        float dy2 = dy * dy;
        if (dy2 >= 1.0f) continue;
        float spanX = rx * std::sqrt(1.0f - dy2);
        int rx0 = std::max(x0, (int)std::floor(cx - spanX));
        int rx1 = std::min(x1, (int)std::ceil(cx + spanX));
        uint32_t* dstRow = px + (size_t)y * bw;
        for (int x = rx0; x <= rx1; ++x) {
            float dx = ((float)x + 0.5f - cx) * invRx;
            float d2 = dx * dx + dy2;
            if (d2 >= 1.0f) continue;
            float f = 1.0f - d2;
            BlendPixel(dstRow[x], 0, 0, 0, (uint8_t)(maxAlpha * f * f));
        }
    }
}

inline void DrawSoftEllipseShadow(Canvas& c, float cx, float cy, float rx, float ry, uint8_t maxAlpha) {
    DrawSoftEllipseShadowPtr(c.pixels.data(), c.width, c.height, cx, cy, rx, ry, maxAlpha);
}

// Rotates a 3D point by yaw (Y axis) then pitch (X axis), then projects with perspective camera.
Vtx ProjectPoint(Vec3 local, float cy, float sy, float cp, float sp, float camDist, float focal,
                 float originX, float originY, float u, float v) {
    float x1 = local.x * cy + local.z * sy;
    float y1 = local.y;
    float z1 = -local.x * sy + local.z * cy;

    float x2 = x1;
    float y2 = y1 * cp - z1 * sp;
    float z2 = y1 * sp + z1 * cp;

    float camZ = std::max(20.0f, camDist - z2);
    float invZ = 1.0f / camZ;
    float persp = focal * invZ;
    return {originX + x2 * persp, originY + y2 * persp, invZ, u, v};
}

}  // namespace

void Canvas::Resize(int w, int h) {
    w = std::max(0, w);
    h = std::max(0, h);
    if (w == width && h == height && pixels.size() == (size_t)w * (size_t)h) return;
    width = w;
    height = h;
    pixels.assign((size_t)w * (size_t)h, 0);
}

void Canvas::Clear(Rgb bg) {
    const uint32_t v = RgbToBgra(bg, 255);
    std::fill(pixels.begin(), pixels.end(), v);
}

void Canvas::Release() {
    width = height = 0;
    pixels.clear();
    pixels.shrink_to_fit();
}

void FillRectAlpha(Canvas& c, int x, int y, int w, int h, Rgb rgb, uint8_t alpha) {
    if (w <= 0 || h <= 0 || alpha == 0) return;
    int x0 = std::max(0, x), y0 = std::max(0, y);
    int x1 = std::min(c.width, x + w), y1 = std::min(c.height, y + h);
    if (x0 >= x1 || y0 >= y1) return;
    if (alpha == 255) {
        const uint32_t v = RgbToBgra(rgb, 255);
        for (int yy = y0; yy < y1; ++yy) {
            uint32_t* row = c.pixels.data() + (size_t)yy * c.width;
            for (int xx = x0; xx < x1; ++xx) row[xx] = v;
        }
        return;
    }
    uint8_t sr = (rgb >> 16) & 0xFF, sg = (rgb >> 8) & 0xFF, sb = rgb & 0xFF;
    for (int yy = y0; yy < y1; ++yy) {
        uint32_t* row = c.pixels.data() + (size_t)yy * c.width;
        for (int xx = x0; xx < x1; ++xx) BlendPixel(row[xx], sr, sg, sb, alpha);
    }
}

void FillGradV(Canvas& c, int x, int y, int w, int h, Rgb top, Rgb bot, uint8_t alpha) {
    if (w <= 0 || h <= 0 || alpha == 0) return;
    int x0 = std::max(0, x), x1 = std::min(c.width, x + w);
    int y0 = std::max(0, y), y1 = std::min(c.height, y + h);
    if (x0 >= x1 || y0 >= y1) return;
    float invH = h > 1 ? 1.0f / (float)(h - 1) : 0.0f;
    for (int yy = y0; yy < y1; ++yy) {
        float t = (float)(yy - y) * invH;
        Rgb col = MixRgb(top, bot, t);
        if (alpha == 255) {
            uint32_t v = RgbToBgra(col, 255);
            uint32_t* row = c.pixels.data() + (size_t)yy * c.width;
            for (int xx = x0; xx < x1; ++xx) row[xx] = v;
        } else {
            uint8_t sr = (col >> 16) & 0xFF, sg = (col >> 8) & 0xFF, sb = col & 0xFF;
            uint32_t* row = c.pixels.data() + (size_t)yy * c.width;
            for (int xx = x0; xx < x1; ++xx) BlendPixel(row[xx], sr, sg, sb, alpha);
        }
    }
}

void DrawBorder(Canvas& c, int x, int y, int w, int h, Rgb rgb, uint8_t alpha, int thick) {
    if (w <= 0 || h <= 0 || thick <= 0) return;
    FillRectAlpha(c, x, y, w, thick, rgb, alpha);
    FillRectAlpha(c, x, y + h - thick, w, thick, rgb, alpha);
    FillRectAlpha(c, x, y + thick, thick, std::max(0, h - 2 * thick), rgb, alpha);
    FillRectAlpha(c, x + w - thick, y + thick, thick, std::max(0, h - 2 * thick), rgb, alpha);
}

Rgb ExtractCoverColor(TextureView tex, bool dark) {
    if (!tex.Valid()) return dark ? 0x3C4B68 : 0x7A8CA8;
    double rSum = 0, gSum = 0, bSum = 0, wSum = 0;
    const int stepX = std::max(1, tex.width / 16);
    const int stepY = std::max(1, tex.height / 16);
    for (int y = stepY / 2; y < tex.height; y += stepY) {
        for (int x = stepX / 2; x < tex.width; x += stepX) {
            uint32_t px = tex.pixels[(size_t)y * tex.width + x];
            double r = ((px >> 16) & 0xFF) / 255.0;
            double g = ((px >> 8) & 0xFF) / 255.0;
            double b = (px & 0xFF) / 255.0;
            double mx = std::max({r, g, b}), mn = std::min({r, g, b});
            double sat = mx > 0.01 ? (mx - mn) / mx : 0.0;
            double wt = 0.2 + sat * sat * 2.5 * (1.0 - std::fabs(mx - 0.55));
            rSum += r * wt;
            gSum += g * wt;
            bSum += b * wt;
            wSum += wt;
        }
    }
    if (wSum <= 0.001) return dark ? 0x3C4B68 : 0x7A8CA8;
    double r = rSum / wSum, g = gSum / wSum, b = bSum / wSum;
    double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    double targetMin = dark ? 0.18 : 0.30, targetMax = dark ? 0.46 : 0.64;
    if (lum > 0.001) {
        double clamped = std::clamp(lum, targetMin, targetMax);
        double k = clamped / lum;
        r = std::clamp(r * k, 0.0, 1.0);
        g = std::clamp(g * k, 0.0, 1.0);
        b = std::clamp(b * k, 0.0, 1.0);
    }
    return (Rgb)(((int)(r * 255.0 + 0.5) << 16) | ((int)(g * 255.0 + 0.5) << 8) | (int)(b * 255.0 + 0.5));
}

void DrawShelfTier(Canvas& c, int x, int y, int w, int bayHeight, int ledgeHeight, const Palette& pal,
                   bool dropTarget, float scale, int lightPools) {
    if (w <= 16 || bayHeight <= 16) return;
    const int bayBottom = y + bayHeight;
    const int sideW = std::max(14, (int)(26.0f * scale));
    const int deckH = std::max(22, (int)(36.0f * scale));
    const int ceilH = std::max(8, (int)(13.0f * scale));
    const int backX = x + sideW;
    const int backW = std::max(4, w - 2 * sideW);
    const int backTop = y + ceilH;
    const int backBot = bayBottom - deckH;

    // 1. Deep recessed bookcase backwall
    Rgb backTopCol = pal.dark ? ShadeRgb(pal.bg, 0.58f) : ShadeRgb(pal.bg, 0.86f);
    Rgb backBotCol = pal.dark ? MixRgb(pal.bg, pal.surface, 0.28f) : MixRgb(pal.bg, pal.surface, 0.50f);
    FillGradV(c, backX, backTop, backW, std::max(0, backBot - backTop), backTopCol, backBotCol, 255);

    int slatStep = std::max(18, (int)(28.0f * scale));
    for (int sx = backX + slatStep; sx < backX + backW - 4; sx += slatStep)
        FillRectAlpha(c, sx, backTop, 1, std::max(0, backBot - backTop), 0x000000, pal.dark ? 28 : 12);

    // 2. Overhead recessed gallery LED downlight pools (fast integer add)
    int pools = std::clamp(lightPools, 1, 5);
    Rgb ledTint = pal.dark ? MixRgb(0xFFE8C8, pal.accent, 0.12f) : 0xFFFFFF;
    uint32_t lr = (ledTint >> 16) & 0xFF, lg = (ledTint >> 8) & 0xFF, lb = ledTint & 0xFF;
    int lightY0 = std::max(0, backTop);
    int lightY1 = std::min(c.height, backBot);
    float coneH = std::max(24.0f, (float)(backBot - backTop) * 0.92f);
    float coneRx = std::max(50.0f, (float)backW / (float)pools * 0.62f);
    for (int k = 0; k < pools; ++k) {
        float lx = (float)backX + ((float)k + 0.5f) * ((float)backW / (float)pools);
        for (int yy = lightY0; yy < lightY1; ++yy) {
            float ty = (float)(yy - backTop) / coneH;
            if (ty >= 1.0f) break;
            float rx = coneRx * (0.45f + 0.55f * ty);
            float invRx = 1.0f / rx;
            float vertFade = (1.0f - ty) * (1.0f - ty);
            float rowPeak256 = (pal.dark ? 28.0f : 20.0f) * vertFade;
            if (rowPeak256 < 0.8f) break;
            int x0 = std::max(backX, (int)(lx - rx));
            int x1 = std::min(backX + backW, (int)(lx + rx));
            for (int xx = x0; xx < x1; ++xx) {
                float dx = ((float)xx - lx) * invRx;
                float hFade = 1.0f - dx * dx;
                if (hFade <= 0.0f) continue;
                int s256 = (int)(rowPeak256 * hFade * hFade);
                if (s256 > 0) AddLightRgb(c, xx, yy, lr, lg, lb, s256);
            }
        }
        int barW = std::max(14, (int)(26.0f * scale));
        FillRectAlpha(c, (int)lx - barW / 2, backTop - std::max(2, (int)(3 * scale)), barW,
                      std::max(2, (int)(2.5f * scale)), ledTint, pal.dark ? 115 : 80);
    }

    // 3. True 1-point perspective 3D cabinet inner ceiling & inner left/right cheek walls
    Rgb woodDark = pal.dark ? MixRgb(pal.surface, 0x261F1B, 0.28f) : MixRgb(pal.surface2, 0xD8CFC4, 0.30f);
    Rgb woodMid = pal.dark ? MixRgb(pal.surface2, 0x352B25, 0.24f) : MixRgb(pal.surface, 0xE6DED4, 0.25f);
    Rgb woodRim = pal.dark ? MixRgb(pal.surface2, pal.text, 0.18f) : MixRgb(pal.surface, 0xFFFFFF, 0.35f);

    DrawHorizontalTrapezoid(c, (float)y, (float)backTop,
                            (float)x, (float)(x + w),
                            (float)backX, (float)(backX + backW),
                            ShadeRgb(woodDark, 0.65f), ShadeRgb(woodDark, 0.48f), 255);

    {
        Vtx q[4] = {
            {(float)x, (float)y, 1.0f, 0, 0},
            {(float)backX, (float)backTop, 0.85f, 1, 0},
            {(float)backX, (float)backBot, 0.85f, 1, 1},
            {(float)x, (float)bayBottom, 1.0f, 0, 1},
        };
        QuadShader sh{};
        sh.style = QuadStyle::Solid;
        sh.colTop = ShadeRgb(woodMid, 0.88f);
        sh.colBot = ShadeRgb(woodDark, 0.72f);
        sh.lightL = 1.06f;
        sh.lightR = 0.66f;
        DrawQuadPerspective(c, q, sh);
    }
    {
        Vtx q[4] = {
            {(float)(backX + backW), (float)backTop, 0.85f, 0, 0},
            {(float)(x + w), (float)y, 1.0f, 1, 0},
            {(float)(x + w), (float)bayBottom, 1.0f, 1, 1},
            {(float)(backX + backW), (float)backBot, 0.85f, 0, 1},
        };
        QuadShader sh{};
        sh.style = QuadStyle::Solid;
        sh.colTop = ShadeRgb(woodMid, 0.82f);
        sh.colBot = ShadeRgb(woodDark, 0.66f);
        sh.lightL = 0.64f;
        sh.lightR = 1.02f;
        DrawQuadPerspective(c, q, sh);
    }

    FillGradV(c, backX, backTop, backW, std::max(6, (int)(12 * scale)), 0x000000, 0x000000, pal.dark ? 75 : 28);
    FillRectAlpha(c, backX, backTop, 1, std::max(0, backBot - backTop), 0x000000, pal.dark ? 110 : 45);
    FillRectAlpha(c, backX + backW - 1, backTop, 1, std::max(0, backBot - backTop), 0x000000, pal.dark ? 110 : 45);

    // 4. Deep perspective receding 3D shelf deck
    Rgb deckBack = ShadeRgb(woodDark, 0.82f);
    Rgb deckFront = MixRgb(woodMid, woodRim, 0.24f);
    if (dropTarget) {
        deckBack = MixRgb(deckBack, pal.accent, 0.25f);
        deckFront = MixRgb(deckFront, pal.accent, 0.45f);
    }
    DrawHorizontalTrapezoid(c, (float)backBot, (float)bayBottom,
                            (float)backX, (float)(backX + backW),
                            (float)x, (float)(x + w),
                            deckBack, deckFront, 255, true, pal.dark);
    FillRectAlpha(c, backX, backBot, backW, 1, 0x000000, pal.dark ? 125 : 55);

    // 5. Thick beveled front shelf fascia
    int lipH = std::max(8, ledgeHeight);
    Rgb lipTop = dropTarget ? pal.accent : woodRim;
    Rgb lipFaceTop = dropTarget ? MixRgb(woodMid, pal.accent, 0.55f) : MixRgb(woodMid, pal.surface2, 0.30f);
    Rgb lipFaceBot = dropTarget ? MixRgb(woodDark, pal.accent, 0.35f) : ShadeRgb(woodDark, 0.65f);
    FillGradV(c, x, bayBottom, w, lipH, lipFaceTop, lipFaceBot, 255);
    FillRectAlpha(c, x, bayBottom, w, std::max(1, (int)(1.8f * scale)), lipTop, dropTarget ? 255 : 225);
    FillRectAlpha(c, x, bayBottom + lipH - 1, w, 1, 0x000000, pal.dark ? 140 : 65);
    int postW = std::max(3, (int)(4 * scale));
    FillRectAlpha(c, x, y, postW, bayHeight + lipH, MixRgb(woodMid, pal.border, 0.4f), 255);
    FillRectAlpha(c, x + w - postW, y, postW, bayHeight + lipH, MixRgb(woodMid, pal.border, 0.4f), 255);

    // 6. Soft cast shadow beneath the shelf plank
    int shH = std::max(8, (int)(16.0f * scale));
    for (int i = 0; i < shH; ++i) {
        float t = 1.0f - (float)i / (float)shH;
        uint8_t a = (uint8_t)((pal.dark ? 130 : 52) * t * t);
        FillRectAlpha(c, x + postW, bayBottom + lipH + i, std::max(0, w - 2 * postW), 1, 0x000000, a);
    }
}

void DrawShowcaseStage(Canvas& c, int x, int y, int w, int h, Rgb ambientColor, const Palette& pal, float scale) {
    if (w <= 8 || h <= 8) return;
    const int horizonY = y + (int)((float)h * 0.68f);
    Rgb topBg = pal.dark ? ShadeRgb(pal.bg, 0.65f) : MixRgb(pal.bg, pal.surface, 0.4f);
    Rgb midBg = pal.dark ? MixRgb(pal.bg, ambientColor, 0.16f) : MixRgb(pal.surface, ambientColor, 0.12f);
    FillGradV(c, x, y, w, std::max(0, horizonY - y), topBg, midBg, 255);

    // Soft radial backlight halo behind center hero case (fast integer add, exact horizontal bounds)
    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)(horizonY - y) * 0.56f;
    float rx = std::max(80.0f, (float)w * 0.36f);
    float ry = std::max(60.0f, (float)(horizonY - y) * 0.65f);
    float invRx = 1.0f / rx, invRy = 1.0f / ry;
    int gy0 = std::max(y, (int)(cy - ry)), gy1 = std::min(horizonY, (int)(cy + ry));
    uint32_t ar = (ambientColor >> 16) & 0xFF, ag = (ambientColor >> 8) & 0xFF, ab = ambientColor & 0xFF;
    float peak256 = pal.dark ? 62.0f : 31.0f;
    for (int yy = gy0; yy < gy1; ++yy) {
        float dy = ((float)yy - cy) * invRy;
        float dy2 = dy * dy;
        if (dy2 >= 1.0f) continue;
        float span = rx * std::sqrt(1.0f - dy2);
        int gx0 = std::max(x, (int)(cx - span));
        int gx1 = std::min(x + w, (int)(cx + span));
        for (int xx = gx0; xx < gx1; ++xx) {
            float dx = ((float)xx - cx) * invRx;
            float f = 1.0f - (dx * dx + dy2);
            if (f <= 0.0f) continue;
            int s256 = (int)(peak256 * f * f);
            if (s256 > 0) AddLightRgb(c, xx, yy, ar, ag, ab, s256);
        }
    }

    Rgb floorNear = pal.dark ? ShadeRgb(pal.surface, 0.58f) : MixRgb(pal.surface2, pal.border, 0.30f);
    Rgb floorFar = pal.dark ? MixRgb(pal.bg, ambientColor, 0.10f) : MixRgb(pal.surface, ambientColor, 0.08f);
    FillGradV(c, x, horizonY, w, std::max(0, y + h - horizonY), floorFar, floorNear, 255);
    FillRectAlpha(c, x, horizonY, w, std::max(1, (int)(1.2f * scale)), MixRgb(pal.border, ambientColor, 0.35f), 140);
}

void DrawOpticalDisc3D(Canvas& c, const DiscParams& p, const Palette& pal, float scale) {
    if (p.radius < 8) return;
    const float sx = std::clamp(p.squashX, 0.25f, 1.2f);
    const float sy = std::clamp(p.squashY, 0.25f, 1.2f);
    const float rx = (float)p.radius * sx;
    const float ry = (float)p.radius * sy;
    const float fr = (float)p.radius;
    const float hubR = fr * 0.30f;
    const float holeR = fr * 0.13f;
    const float dataInner = fr * 0.36f;
    const float dataOuter = fr * 0.94f;
    const float burnedOuter = dataInner + (dataOuter - dataInner) * std::clamp(p.fillRatio, 0.0f, 1.0f);

    DrawSoftEllipseShadow(c, (float)p.cx + 2.0f * scale, (float)p.cy + 4.0f * scale, rx * 1.06f, ry * 1.03f,
                          pal.dark ? 115 : 60);

    int x0 = std::max(0, (int)std::floor((float)p.cx - rx - 2.0f));
    int x1 = std::min(c.width - 1, (int)std::ceil((float)p.cx + rx + 2.0f));
    int y0 = std::max(0, (int)std::floor((float)p.cy - ry - 2.0f));
    int y1 = std::min(c.height - 1, (int)std::ceil((float)p.cy + ry + 2.0f));
    const Rgb dataTint = p.overCapacity ? pal.error : pal.accent;
    const float invSx = 1.0f / sx, invSy = 1.0f / sy;
    const float maxR = fr + 0.85f, minR = std::max(0.0f, holeR - 0.85f);
    const float maxR2 = maxR * maxR, minR2 = minR * minR;
    const Rgb silver = pal.dark ? 0x727D92 : 0xBCC6D6;
    const Rgb hubBase = pal.dark ? MixRgb(pal.surface2, 0xC6D2E4, 0.38f) : MixRgb(pal.surface, 0xDCE4F0, 0.55f);
    const auto& luts = Luts();

    // Rotate light axes by spinAngle (zero trig inside pixel loop!)
    const float cSpin = std::cos(p.spinAngle), sSpin = std::sin(p.spinAngle);
    const float l1x = 0.74f * cSpin - 0.67f * sSpin, l1y = 0.74f * sSpin + 0.67f * cSpin;
    const float l2x = -0.67f * cSpin - 0.74f * sSpin, l2y = -0.67f * sSpin + 0.74f * cSpin;
    const int spinBin = (int)(p.spinAngle * (256.0f / (2.0f * kPi))) & 255;

    for (int y = y0; y <= y1; ++y) {
        float dy = ((float)(y - p.cy) + 0.5f) * invSy;
        float dy2 = dy * dy;
        if (dy2 > maxR2) continue;
        uint32_t* dstRow = c.pixels.data() + (size_t)y * c.width;
        for (int x = x0; x <= x1; ++x) {
            float dx = ((float)(x - p.cx) + 0.5f) * invSx;
            float r2 = dx * dx + dy2;
            if (r2 > maxR2 || r2 < minR2) continue;
            float dist = std::sqrt(r2);

            float edge = 1.0f;
            if (dist > fr - 0.85f) edge = std::min(edge, std::clamp((maxR - dist) * 0.59f, 0.0f, 1.0f));
            if (dist < holeR + 0.85f) edge = std::min(edge, std::clamp((dist - minR) * 0.59f, 0.0f, 1.0f));
            if (edge <= 0.01f) continue;

            float invD = 1.0f / std::max(0.5f, dist);
            float nx = dx * invD, ny = dy * invD;
            Rgb col;
            uint8_t alpha = (uint8_t)(255.0f * edge);

            if (dist < hubR) {
                float ringT = (dist - holeR) / std::max(1.0f, hubR - holeR);
                int bevel = 218 + (int)((nx * 0.6f - ny * 0.8f) * 56.0f);
                col = ShadeRgb256(hubBase, bevel);
                if (std::fabs(ringT - 0.82f) < 0.08f || ringT < 0.14f) col = MixRgb256(col, 0xFFFFFF, 96);
                alpha = (uint8_t)((alpha * 204) >> 8);
            } else {
                float d1 = nx * l1x + ny * l1y;
                float d2 = nx * l2x + ny * l2y;
                float w1 = d1 * d1;
                w1 = w1 * w1;  // sharp specular wedge along axis 1
                float w2 = d2 * d2;
                w2 = w2 * w2;
                uint8_t angBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) * 3 + (int)(dist * 2.4f));
                Rgb prismatic = luts.rainbow[angBin];

                col = MixRgb256(silver, prismatic, 62 + (int)(w1 * 50.0f));
                int specMix = (int)(w1 * 112.0f + w2 * 56.0f);
                if (specMix > 0) col = MixRgb256(col, 0xFFFFFF, std::min(220, specMix));
                col = ShadeRgb256(col, 224 + (int)(d2 * 32.0f));

                if (p.fillRatio > 0.001f && dist >= dataInner && dist <= burnedOuter) {
                    int g = 242 + (luts.sin8[((int)(dist * 76.0f)) & 255] >> 3);
                    col = ShadeRgb256(MixRgb256(col, dataTint, pal.dark ? 138 : 108), g);
                    if (std::fabs(dist - burnedOuter) < 1.3f) col = MixRgb256(col, 0xFFFFFF, 122);
                } else if (dist >= dataInner && dist <= dataOuter) {
                    int g = 249 + (luts.sin8[((int)(dist * 60.0f)) & 255] >> 4);
                    col = ShadeRgb256(col, g);
                }
                if (dist > fr - 2.0f) col = MixRgb256(col, p.active ? pal.accent : 0xFFFFFF, 115);
                else if (dist < dataInner && dist >= hubR) col = ShadeRgb256(col, 194);
            }
            BlendPixel(dstRow[x], (col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF, alpha);
        }
    }
}

void DrawPrintedDiscToBuffer(uint32_t* bgraPixels, int bufW, int bufH, const PrintedDiscParams& p,
                             TextureView cover, const Palette& pal, float scale) {
    if (!bgraPixels || bufW <= 0 || bufH <= 0 || p.radius < 10) return;
    const float sx = std::clamp(p.squashX, 0.25f, 1.2f);
    const float sy = std::clamp(p.squashY, 0.25f, 1.2f);
    const float fr = (float)p.radius;
    const float rx = fr * sx, ry = fr * sy;
    const float invSx = 1.0f / sx, invSy = 1.0f / sy;

    // True-to-life 120mm pressed picture-disc proportions:
    //  0.000..0.125 : 15mm punched-out transparent center spindle hole
    //  0.125..0.275 : 15-33mm crystal-clear polycarbonate clamping hub (double stacking ring)
    //  0.275..0.320 : 33-38mm high-contrast metallized aluminum mirror ring + rainbow diffraction
    //  0.320..0.974 : full-bleed UV-printed album cover (or visibly spinning custom vinyl/CD-R label)
    //  0.974..1.000 : razor-thin crystalline polycarbonate outer bevel rim
    const float holeR = fr * 0.125f;
    const float hubR = fr * 0.275f;
    const float mirrorInR = fr * 0.320f;
    const float artOuterR = fr * 0.974f;
    const float stackInnerR = fr * 0.214f;
    const float stackOuterR = fr * 0.260f;
    const float labelOuterR = fr * 0.585f;  // printed center label radius for no-album tracks

    if (p.drawShadow) {
        // Two-layer physical ring shadow (soft ambient + crisp close contact shadow), punching out
        // the center spindle hole so light shines straight through the cutout!
        auto drawRingShadow = [&](float offX, float offY, float rScale, uint8_t maxA) {
            const float shCx = (float)p.cx + offX;
            const float shCy = (float)p.cy + offY;
            const float shRx = rx * rScale, shRy = ry * rScale;
            const float shHole2 = (holeR * 0.90f) * (holeR * 0.90f);
            const float invShRx = 1.0f / std::max(1.0f, shRx);
            const float invShRy = 1.0f / std::max(1.0f, shRy);
            int sx0 = std::max(0, (int)std::floor(shCx - shRx));
            int sx1 = std::min(bufW - 1, (int)std::ceil(shCx + shRx));
            int sy0 = std::max(0, (int)std::floor(shCy - shRy));
            int sy1 = std::min(bufH - 1, (int)std::ceil(shCy + shRy));
            for (int y = sy0; y <= sy1; ++y) {
                float dy = ((float)y + 0.5f - shCy) * invShRy;
                float dy2 = dy * dy;
                if (dy2 >= 1.0f) continue;
                float rawDy = ((float)y + 0.5f - shCy) * invSy;
                float spanX = shRx * std::sqrt(1.0f - dy2);
                int rx0 = std::max(sx0, (int)std::floor(shCx - spanX));
                int rx1 = std::min(sx1, (int)std::ceil(shCx + spanX));
                uint32_t* row = bgraPixels + (size_t)y * bufW;
                for (int x = rx0; x <= rx1; ++x) {
                    float rawDx = ((float)x + 0.5f - shCx) * invSx;
                    if (rawDx * rawDx + rawDy * rawDy < shHole2) continue;
                    float dx = ((float)x + 0.5f - shCx) * invShRx;
                    float d2 = dx * dx + dy2;
                    if (d2 >= 1.0f) continue;
                    float f = 1.0f - d2;
                    BlendPixel(row[x], 0, 0, 0, (uint8_t)(maxA * f * f));
                }
            }
        };
        drawRingShadow(2.4f * scale, 4.4f * scale, 1.055f, pal.dark ? 96 : 52);
        drawRingShadow(1.0f * scale, 1.8f * scale, 1.018f, pal.dark ? 118 : 66);
    }

    const int x0 = std::max(0, (int)std::floor((float)p.cx - rx - 2.0f));
    const int x1 = std::min(bufW - 1, (int)std::ceil((float)p.cx + rx + 2.0f));
    const int y0 = std::max(0, (int)std::floor((float)p.cy - ry - 2.0f));
    const int y1 = std::min(bufH - 1, (int)std::ceil((float)p.cy + ry + 2.0f));

    const float maxR = fr + 0.9f;
    const float minR = std::max(0.0f, holeR - 1.4f);
    const float maxR2 = maxR * maxR;
    const float minR2 = minR * minR;

    const TexCrop tc = TexCrop::From(cover);
    const bool hasArt = tc.pixels != nullptr;
    const float invArtDiam = hasArt ? ((float)tc.maxCoord16 / (2.0f * artOuterR)) : 0.0f;
    const float halfCoord = hasArt ? ((float)tc.maxCoord16 * 0.5f) : 0.0f;

    // Precompute disc rotation matrix once (zero trig inside pixel loop!)
    const float cosA = std::cos(-p.spinAngle);
    const float sinA = std::sin(-p.spinAngle);
    const int spinBin = (int)(p.spinAngle * (256.0f / (2.0f * kPi))) & 255;

    const auto& luts = Luts();
    const Rgb clampGlass = pal.dark ? 0xD2DEEE : 0xF0F5FC;
    const Rgb chromeDark = pal.dark ? 0x2A313E : 0x5B6474;
    const Rgb chromeBright = 0xF2F6FC;
    const Rgb labelMain = p.fallbackColor ? p.fallbackColor : pal.accent;
    const Rgb labelBand = pal.dark ? MixRgb(labelMain, 0xF4EFE6, 0.78f) : MixRgb(labelMain, 0x1D222C, 0.72f);
    const Rgb vinylBase = pal.dark ? MixRgb(0x161922, labelMain, 0.14f) : MixRgb(0x282D38, labelMain, 0.16f);
    const Rgb burnAccent = p.overCapacity ? pal.error : pal.accent;
    const float burnR = mirrorInR + (artOuterR - mirrorInR) * std::clamp(p.burnRingRatio, 0.0f, 1.0f);
    const float rimEdgeW = std::max(2.2f, fr * 0.028f);

    // Overhead studio key light (-0.62, -0.78) + opposite rim catch (+0.78, -0.62)
    constexpr float kL1x = -0.62f, kL1y = -0.78f;
    constexpr float kL2x = 0.78f, kL2y = -0.62f;

    for (int y = y0; y <= y1; ++y) {
        const float dy = ((float)(y - p.cy) + 0.5f) * invSy;
        const float dy2 = dy * dy;
        if (dy2 > maxR2) continue;
        uint32_t* dstRow = bgraPixels + (size_t)y * bufW;

        const float yCosUv = dy * cosA * invArtDiam;
        const float ySinUv = dy * sinA * invArtDiam;
        const float yCosR = dy * cosA;
        const float ySinR = dy * sinA;

        for (int x = x0; x <= x1; ++x) {
            const float dx = ((float)(x - p.cx) + 0.5f) * invSx;
            const float r2 = dx * dx + dy2;
            if (r2 > maxR2 || r2 < minR2) continue;
            const float dist = std::sqrt(r2);

            // Soft 3D inner thickness shadow just inside the punched-out center hole
            if (dist < holeR - 0.45f) {
                float t = std::clamp((dist - minR) / std::max(0.5f, (holeR - 0.45f) - minR), 0.0f, 1.0f);
                BlendPixel(dstRow[x], 0, 0, 0, (uint8_t)((pal.dark ? 78.0f : 40.0f) * t * t));
                continue;
            }

            float edge = 1.0f;
            if (dist > fr - 0.9f) edge = std::min(edge, std::clamp((maxR - dist) * 0.56f, 0.0f, 1.0f));
            if (dist < holeR + 0.8f) edge = std::min(edge, std::clamp((dist - (holeR - 0.45f)) * 0.80f, 0.0f, 1.0f));
            if (edge <= 0.01f) continue;

            const float invD = 1.0f / std::max(0.5f, dist);
            const float nx = dx * invD, ny = dy * invD;
            const float dot1 = nx * kL1x + ny * kL1y;   // +1 top-left, -1 bottom-right
            const float dot2 = nx * kL2x + ny * kL2y;
            const float d1_2 = dot1 * dot1;
            const float d1_4 = d1_2 * d1_2;             // crisp studio butterfly sheen
            const float d1_8 = d1_4 * d1_4;             // pinpoint lacquer gloss highlight
            const float d2_2 = dot2 * dot2;
            const float d2_4 = d2_2 * d2_2;

            Rgb col;
            uint8_t alpha = (uint8_t)(255.0f * edge);

            if (dist < hubR) {
                // Crystal-clear polycarbonate clamping hub (truly glassy, NOT opaque gray!)
                float hubT = (dist - holeR) / std::max(1.0f, hubR - holeR);
                col = ShadeRgb256(clampGlass, 210 + (int)(dot1 * 56.0f));
                float outAlpha = pal.dark ? 0.22f : 0.30f;

                // Subtle rotating injection-mold gate shimmer inside clear plastic
                uint8_t rotBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) & 63);
                if (rotBin < 2 && hubT > 0.25f && hubT < 0.78f) {
                    col = MixRgb256(col, 0xFFFFFF, 72);
                    outAlpha += 0.14f;
                }
                // Double molded clear stacking ring ridges (bright top-left catch, dark glass underside)
                const float ridgeW = std::max(0.95f, 1.15f * scale);
                if (std::fabs(dist - stackInnerR) < ridgeW || std::fabs(dist - stackOuterR) < ridgeW) {
                    col = dot1 > -0.1f ? MixRgb256(col, 0xFFFFFF, 195) : ShadeRgb256(0x161B26, 175);
                    outAlpha = dot1 > -0.1f ? 0.68f : 0.56f;
                } else if (hubT < 0.13f) {
                    // Crisp machined inner bevel around spindle hole
                    col = dot1 > 0.0f ? 0xFFFFFF : 0x10141C;
                    outAlpha = dot1 > 0.0f ? 0.76f : 0.62f;
                } else if (hubT > 0.90f) {
                    // Dark glass refraction lip right under the chrome mirror boundary
                    col = 0x0C1018;
                    outAlpha = 0.62f;
                } else if (d1_4 > 0.25f) {
                    col = MixRgb256(col, 0xFFFFFF, (int)(d1_4 * 120.0f));
                    outAlpha += d1_4 * 0.18f;
                }
                alpha = (uint8_t)(alpha * std::min(1.0f, outAlpha));
            } else if (dist < mirrorInR) {
                // High-contrast physical aluminum chrome mirror lead-in ring + holographic diffraction!
                float chromeT = 0.18f + 0.82f * d1_2;  // deep dark chrome -> bright razor white
                col = MixRgb256(chromeDark, chromeBright, (int)(chromeT * 256.0f));
                uint8_t angBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) * 4 + (int)(dist * 3.5f));
                col = MixRgb256(col, luts.rainbow[angBin], 42 + (int)(d2_4 * 96.0f));
                if (d1_8 > 0.15f) col = MixRgb256(col, 0xFFFFFF, (int)(d1_8 * 165.0f));
                // Crisp dark 1px boundary where chrome meets silkscreen print
                if (dist > mirrorInR - 1.0f) col = ShadeRgb256(col, 118);
                else if (dist < hubR + 1.1f) col = MixRgb256(col, 0xFFFFFF, 110);
            } else if (dist >= artOuterR) {
                // Razor-thin crystalline polycarbonate outer bevel rim (true 1.2mm glass edge!)
                if (p.scratching) {
                    Rgb gripCol = MixRgb(pal.accent, 0xFFFFFF, dot1 > 0.0f ? 0.45f : 0.12f);
                    col = ShadeRgb256(gripCol, 224 + (int)(dot1 * 48.0f));
                    alpha = (uint8_t)((alpha * 244) >> 8);
                } else {
                    Rgb rimCol = dot1 > 0.0f ? MixRgb256(0x9AA6B8, 0xFFFFFF, (int)(dot1 * 215.0f))
                                             : MixRgb256(0x28303E, 0x0C1018, (int)((-dot1) * 190.0f));
                    uint8_t angBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) * 3);
                    if (d2_4 > 0.2f) rimCol = MixRgb256(rimCol, luts.rainbow[angBin], (int)(d2_4 * 95.0f));
                    col = rimCol;
                    alpha = (uint8_t)((alpha * (dot1 > 0.0f ? 228 : 210)) >> 8);
                }
            } else if (hasArt) {
                // Full-bleed lifelike UV-printed album cover on polycarbonate!
                int u16 = (int)(halfCoord + dx * cosA * invArtDiam - ySinUv);
                int v16 = (int)(halfCoord + dx * sinA * invArtDiam + yCosUv);
                col = tc.Sample(u16, v16);

                // Subtle physical 3D dome-edge bevel & studio lighting (keeps blacks rich, zero haze!)
                int lit = 249 + (int)(dot1 * 14.0f) + (luts.sin8[((int)(dist * 64.0f)) & 255] >> 5);
                if (dist > artOuterR - rimEdgeW) {
                    float rimT = (dist - (artOuterR - rimEdgeW)) / rimEdgeW;
                    lit += (int)((dot1 > 0.0f ? 26.0f : -46.0f) * rimT * rimT);
                } else if (dist < mirrorInR + 2.2f * scale) {
                    float inT = 1.0f - (dist - mirrorInR) / (2.2f * scale);
                    lit -= (int)(26.0f * inT);
                }
                col = ShadeRgb256(col, lit);

                // Realistic physical CD lacquer anisotropic reflection (crisp butterfly gloss!)
                int gloss = (int)(d1_8 * 68.0f + d1_4 * 18.0f + d2_4 * 12.0f);
                if (gloss > 2) col = MixRgb256(col, 0xFFFFFF, std::min(120, gloss));

                // Delicate rainbow edge refraction ONLY on the innermost 1.5px next to chrome
                if (dist < mirrorInR + 2.0f * scale) {
                    uint8_t angBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) * 3);
                    col = MixRgb256(col, luts.rainbow[angBin], 22);
                }
                if (p.burnRingRatio > 0.01f && std::fabs(dist - burnR) < std::max(1.2f, 1.6f * scale)) {
                    col = MixRgb256(col, burnAccent, 185);
                }
            } else {
                // Tracks WITHOUT album cover art: realistic studio-pressed vinyl/CD-R disc that
                // VISIBLY SPINS (rotated coordinates `rtx, rty` carry the split label, index bar,
                // catalog dot, and optical groove sheen)!
                const float rtx = dx * cosA - ySinR;
                const float rty = dx * sinA + yCosR;

                if (dist < labelOuterR) {
                    // Printed studio center label with crisp rotated two-tone split + catalog marker!
                    const float labelFrac = (dist - mirrorInR) / std::max(1.0f, labelOuterR - mirrorInR);
                    const bool bottomHalf = rty > 0.0f;
                    col = bottomHalf ? labelBand : labelMain;

                    // Crisp horizontal printed divider bar & subtle concentric label border rings
                    if (std::fabs(rty) < std::max(1.0f, 1.4f * scale)) {
                        col = ShadeRgb256(labelMain, 130);
                    } else if (labelFrac > 0.91f || labelFrac < 0.09f) {
                        col = MixRgb256(col, 0xFFFFFF, bottomHalf ? 30 : 85);
                    }
                    // Rotated catalog index dot ("Side A" visual anchor — unmistakably spins!)
                    float dotDx = rtx - fr * 0.44f, dotDy = rty + fr * 0.14f;
                    float dotR = std::max(2.6f, fr * 0.055f);
                    if (dotDx * dotDx + dotDy * dotDy < dotR * dotR) {
                        col = MixRgb256(labelBand, 0xFFFFFF, 160);
                    }
                    // Opposite side mini studio stripe bar
                    if (rtx < -fr * 0.34f && rtx > -fr * 0.52f && std::fabs(rty - fr * 0.16f) < std::max(1.3f, fr * 0.025f)) {
                        col = MixRgb256(labelMain, 0x000000, 120);
                    }

                    col = ShadeRgb256(col, 244 + (int)(dot1 * 20.0f));
                    int gloss = (int)(d1_8 * 58.0f + d1_4 * 18.0f);
                    if (gloss > 2) col = MixRgb256(col, 0xFFFFFF, gloss);
                } else {
                    // Dark pressed optical / vinyl groove zone with real track gaps & rotating sheen!
                    col = vinylBase;
                    int groove = 236 + ((luts.sin8[((int)(dist * 84.0f)) & 255] * 26) >> 7);
                    col = ShadeRgb256(col, groove);

                    // Realistic physical multi-track gap rings
                    float normR = dist / fr;
                    if (std::fabs(normR - 0.69f) < 0.009f || std::fabs(normR - 0.81f) < 0.009f ||
                        std::fabs(normR - 0.91f) < 0.009f) {
                        col = ShadeRgb256(col, 165);
                    }
                    // Subtle rotating studio reflection notch on outer groove ring (tracks rotation smoothly!)
                    if (rtx > 0.0f && std::fabs(rty) < std::max(1.1f, fr * 0.018f) && normR > 0.62f && normR < 0.94f) {
                        col = MixRgb256(col, labelMain, 54);
                    }

                    // Anisotropic studio butterfly reflection + delicate rainbow optical diffraction
                    uint8_t angBin = (uint8_t)((FastAngle256(dx, dy) - spinBin) * 3 + (int)(dist * 2.2f));
                    col = MixRgb256(col, luts.rainbow[angBin], 22 + (int)(d2_4 * 58.0f));
                    int sheen = (int)(d1_4 * 92.0f + d1_8 * 96.0f + d2_4 * 26.0f);
                    if (sheen > 2) col = MixRgb256(col, 0xFFFFFF, std::min(195, sheen));
                    if (dist < labelOuterR + 1.8f * scale) col = ShadeRgb256(col, 145);
                }
                if (p.burnRingRatio > 0.01f && std::fabs(dist - burnR) < std::max(1.2f, 1.6f * scale)) {
                    col = MixRgb256(col, burnAccent, 185);
                }
            }

            if (alpha == 255) dstRow[x] = RgbToBgra(col, 255);
            else BlendPixel(dstRow[x], (col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF, alpha);
        }
    }
}

void DrawPrintedDisc(Canvas& c, const PrintedDiscParams& p, TextureView cover, const Palette& pal, float scale) {
    DrawPrintedDiscToBuffer(c.pixels.data(), c.width, c.height, p, cover, pal, scale);
}

void DrawCase3D(Canvas& c, CaseParams& p, TextureView cover, const Palette& pal, float scale) {
    if (p.size < 16) return;
    const float pull = std::clamp(p.pull, 0.0f, 1.0f);
    const float halfW = (float)p.size * 0.50f;
    const float halfH = (float)p.size * 0.50f;
    const float halfD = (float)p.size * (0.075f + 0.028f * (float)std::clamp(p.discCount - 1, 0, 4));

    const float yawRad = p.yawDeg * kDeg2Rad;
    const float pitchRad = p.pitchDeg * kDeg2Rad;
    const float cy = std::cos(yawRad), sy = std::sin(yawRad);
    const float cp = std::cos(pitchRad), sp = std::sin(pitchRad);

    const float camDist = (float)p.size * 3.15f - pull * (float)p.size * 0.28f;
    const float focal = (float)p.size * 3.10f;
    const float liftY = pull * 10.0f * scale;
    const float originX = (float)p.cx;
    const float originY = (float)p.floorY - halfH - liftY;

    auto proj = [&](float lx, float ly, float lz, float u, float v) -> Vtx {
        return ProjectPoint({lx, ly, lz}, cy, sy, cp, sp, camDist, focal, originX, originY, u, v);
    };

    Vtx fTL = proj(-halfW, -halfH, +halfD, 0, 0);
    Vtx fTR = proj(+halfW, -halfH, +halfD, 1, 0);
    Vtx fBR = proj(+halfW, +halfH, +halfD, 1, 1);
    Vtx fBL = proj(-halfW, +halfH, +halfD, 0, 1);

    Vtx bTL = proj(-halfW, -halfH, -halfD, 0, 0);
    Vtx bTR = proj(+halfW, -halfH, -halfD, 1, 0);
    Vtx bBR = proj(+halfW, +halfH, -halfD, 1, 1);
    Vtx bBL = proj(-halfW, +halfH, -halfD, 0, 1);

    p.frontQuad[0] = {fTL.x, fTL.y};
    p.frontQuad[1] = {fTR.x, fTR.y};
    p.frontQuad[2] = {fBR.x, fBR.y};
    p.frontQuad[3] = {fBL.x, fBL.y};

    // 1. Glossy mirrored shelf floor reflection directly below the bottom edge of the 3D case
    if (p.drawReflection) {
        const float reflH = (float)p.size * 0.34f;
        const float floorLine = (float)p.floorY + 1.0f;
        float reflAlpha = (pal.dark ? 78.0f : 42.0f) * (1.0f - 0.55f * pull);
        Vtx rq[4] = {
            {fBL.x, floorLine + (floorLine - fBL.y) * 0.15f, fBL.invZ, 0, 0},
            {fBR.x, floorLine + (floorLine - fBR.y) * 0.15f, fBR.invZ, 1, 0},
            {fBR.x + (fBR.x - originX) * 0.06f, floorLine + reflH, fBR.invZ * 0.92f, 1, 1},
            {fBL.x + (fBL.x - originX) * 0.06f, floorLine + reflH, fBL.invZ * 0.92f, 0, 1},
        };
        QuadShader rsh{};
        rsh.style = QuadStyle::CoverReflection;
        rsh.tex = cover;
        rsh.colTop = p.spineColor;
        rsh.colBot = ShadeRgb(p.spineColor, 0.55f);
        rsh.alpha = (uint8_t)std::clamp(reflAlpha, 0.0f, 255.0f);
        DrawQuadPerspective(c, rq, rsh);
    }

    // 2. Grounded directional 3D contact + cast shadow
    if (p.drawShadow) {
        float shCx = originX + (8.0f + 5.0f * pull) * scale;
        float shCy = (float)p.floorY + (1.5f + 2.5f * pull) * scale;
        DrawSoftEllipseShadow(c, shCx, shCy, halfW * (1.12f + 0.12f * pull), (8.0f + 4.0f * pull) * scale,
                              pal.dark ? (uint8_t)(145 - 35 * pull) : (uint8_t)(72 - 18 * pull));
    }

    // 3. Peeking 3D foreshortened optical disc (printed with the album cover when cover art exists!)
    if (p.discPeek > 0.02f) {
        float cosYaw = std::max(0.45f, cy);
        int dr = (int)((float)p.size * 0.43f);
        float rightMidX = (fTR.x + fBR.x) * 0.5f;
        float rightMidY = (fTR.y + fBR.y) * 0.5f;
        int dcx = (int)(rightMidX - (float)dr * cosYaw * (0.58f - 0.72f * p.discPeek));
        int dcy = (int)rightMidY;
        if (p.printedDisc && cover.Valid()) {
            PrintedDiscParams pp{};
            pp.cx = dcx;
            pp.cy = dcy;
            pp.radius = dr;
            pp.squashX = cosYaw;
            pp.squashY = 1.0f;
            pp.spinAngle = p.spinAngle;
            pp.fallbackColor = p.spineColor;
            pp.drawShadow = true;
            pp.active = p.selected;
            DrawPrintedDisc(c, pp, cover, pal, scale);
        } else {
            DiscParams dp{};
            dp.cx = dcx;
            dp.cy = dcy;
            dp.radius = dr;
            dp.squashX = cosYaw;
            dp.squashY = 1.0f;
            dp.fillRatio = 0.80f;
            dp.spinAngle = p.spinAngle;
            dp.active = p.selected;
            DrawOpticalDisc3D(c, dp, pal, scale);
        }
    }

    // 4. Visible 3D Top edge face (strictly when top normal faces camera)
    if (EdgeFn(bTL.x, bTL.y, bTR.x, bTR.y, fTR.x, fTR.y) > 0.5f) {
        Vtx tq[4] = {
            {bTL.x, bTL.y, bTL.invZ, 0, 0},
            {bTR.x, bTR.y, bTR.invZ, 1, 0},
            {fTR.x, fTR.y, fTR.invZ, 1, 1},
            {fTL.x, fTL.y, fTL.invZ, 0, 1},
        };
        QuadShader sh{};
        sh.style = QuadStyle::TopBevel;
        sh.colTop = ShadeRgb(MixRgb(p.spineColor, 0xFFFFFF, 0.16f), 0.72f);
        sh.colBot = MixRgb(p.spineColor, 0xFFFFFF, 0.24f);
        sh.lightL = 0.96f;
        sh.lightR = 0.86f;
        DrawQuadPerspective(c, tq, sh);
    }

    // 5. Visible 3D Left Spine face OR Right edge face
    if (EdgeFn(bTL.x, bTL.y, fTL.x, fTL.y, fBL.x, fBL.y) > 0.5f) {
        Vtx sq[4] = {
            {bTL.x, bTL.y, bTL.invZ, 0, 0},
            {fTL.x, fTL.y, fTL.invZ, 1, 0},
            {fBL.x, fBL.y, fBL.invZ, 1, 1},
            {bBL.x, bBL.y, bBL.invZ, 0, 1},
        };
        QuadShader sh{};
        sh.style = QuadStyle::SpineSide;
        sh.colTop = ShadeRgb(p.spineColor, 0.92f);
        sh.colBot = ShadeRgb(p.spineColor, 0.56f);
        sh.lightL = 0.76f;
        sh.lightR = 1.06f;
        sh.multiDisc = p.discCount > 1;
        sh.discCount = p.discCount;
        DrawQuadPerspective(c, sq, sh);
    }
    if (EdgeFn(fTR.x, fTR.y, bTR.x, bTR.y, bBR.x, bBR.y) > 0.5f) {
        Vtx rq[4] = {
            {fTR.x, fTR.y, fTR.invZ, 0, 0},
            {bTR.x, bTR.y, bTR.invZ, 1, 0},
            {bBR.x, bBR.y, bBR.invZ, 1, 1},
            {fBR.x, fBR.y, fBR.invZ, 0, 1},
        };
        QuadShader sh{};
        sh.style = QuadStyle::SpineSide;
        sh.colTop = ShadeRgb(p.spineColor, 0.78f);
        sh.colBot = ShadeRgb(p.spineColor, 0.45f);
        sh.lightL = 0.95f;
        sh.lightR = 0.65f;
        sh.multiDisc = p.discCount > 1;
        sh.discCount = p.discCount;
        DrawQuadPerspective(c, rq, sh);
    }

    // 6. 3D Front Cover face
    {
        Vtx fq[4] = {fTL, fTR, fBR, fBL};
        QuadShader sh{};
        sh.style = QuadStyle::CoverAcrylic;
        sh.tex = cover;
        sh.colTop = MixRgb(p.spineColor, pal.dark ? 0x1D222E : 0xFFFFFF, pal.dark ? 0.16f : 0.22f);
        sh.colBot = ShadeRgb(p.spineColor, pal.dark ? 0.50f : 0.72f);
        sh.lightL = 0.98f + 0.08f * pull;
        sh.lightR = 0.80f + 0.18f * cy + 0.05f * pull;
        sh.specX = p.specX;
        sh.specY = p.specY;
        sh.dark = pal.dark;
        DrawQuadPerspective(c, fq, sh);
    }

    // 7. True 3D projected polygon edges
    if (p.dropTarget || p.selected || p.hovered) {
        Rgb rim = (p.dropTarget || p.selected) ? pal.accent : MixRgb(pal.accent, 0xFFFFFF, 0.45f);
        float thick = (p.dropTarget || p.selected) ? 2.2f * scale : 1.4f * scale;
        uint8_t a = (p.dropTarget || p.selected) ? 245 : 195;
        DrawLineAA(c, fTL.x, fTL.y, fTR.x, fTR.y, rim, a, thick);
        DrawLineAA(c, fTR.x, fTR.y, fBR.x, fBR.y, rim, a, thick);
        DrawLineAA(c, fBR.x, fBR.y, fBL.x, fBL.y, rim, a, thick);
        DrawLineAA(c, fBL.x, fBL.y, fTL.x, fTL.y, rim, a, thick);
    } else {
        DrawLineAA(c, fTL.x, fTL.y, fBL.x, fBL.y, 0xFFFFFF, 52, 1.0f);
    }
}

void DrawSpine3D(Canvas& c, SpineParams& p, const Palette& pal, float scale) {
    if (p.width < 6 || p.height < 24) return;
    const float pull = std::clamp(p.pull, 0.0f, 1.0f);
    const float liftY = pull * 12.0f * scale;
    const float pullFwd = pull * 8.0f * scale;
    const float x = (float)p.x;
    const float y = (float)(p.floorY - p.height) - liftY;
    const float w = (float)p.width;
    const float h = (float)p.height;
    const float topDepth = (14.0f + 8.0f * pull) * p.depthFrac * scale;

    const float centerDx = (p.vanishX - (x + w * 0.5f));
    const float skewX = std::clamp(centerDx * 0.055f, -14.0f * scale, 14.0f * scale);

    p.outX = (int)x;
    p.outY = (int)y;
    p.outW = (int)w;
    p.outH = (int)h;

    int reflH = std::max(8, (int)(20.0f * scale));
    for (int i = 0; i < reflH; ++i) {
        float t = 1.0f - (float)i / (float)reflH;
        uint8_t a = (uint8_t)((pal.dark ? 54 : 26) * t * t * (1.0f - 0.5f * pull));
        FillRectAlpha(c, (int)x, p.floorY + 1 + i, (int)w, 1, p.color, a);
    }

    DrawSoftEllipseShadow(c, x + w * 0.5f + pullFwd * 0.25f, (float)p.floorY + 2.0f * scale,
                          w * 0.68f, (5.0f + 3.0f * pull) * scale, pal.dark ? 120 : 55);

    Rgb topCol = MixRgb(p.color, 0xFFFFFF, pal.dark ? 0.24f : 0.36f);
    DrawHorizontalTrapezoid(c, y - topDepth, y,
                            x + skewX, x + w + skewX,
                            x, x + w,
                            ShadeRgb(topCol, 0.52f), topCol, 250);

    float sidePull = (pull > 0.04f ? (10.0f * pull * scale) : 0.0f) + std::fabs(skewX) * 0.25f;
    if (sidePull > 1.0f) {
        if (skewX >= 0.0f) {
            Vtx rq[4] = {
                {x + w, y, 1.0f, 0, 0},
                {x + w + sidePull, y - topDepth * 0.72f, 0.85f, 1, 0},
                {x + w + sidePull, y + h - topDepth * 0.35f, 0.85f, 1, 1},
                {x + w, y + h, 1.0f, 0, 1},
            };
            QuadShader sh{};
            sh.style = QuadStyle::SpineSide;
            sh.colTop = ShadeRgb(p.color, 0.58f);
            sh.colBot = ShadeRgb(p.color, 0.32f);
            sh.lightL = 1.0f;
            sh.lightR = 0.65f;
            DrawQuadPerspective(c, rq, sh);
        } else {
            Vtx lq[4] = {
                {x - sidePull, y - topDepth * 0.72f, 0.85f, 0, 0},
                {x, y, 1.0f, 1, 0},
                {x, y + h, 1.0f, 1, 1},
                {x - sidePull, y + h - topDepth * 0.35f, 0.85f, 0, 1},
            };
            QuadShader sh{};
            sh.style = QuadStyle::SpineSide;
            sh.colTop = ShadeRgb(p.color, 0.62f);
            sh.colBot = ShadeRgb(p.color, 0.35f);
            sh.lightL = 0.70f;
            sh.lightR = 1.0f;
            DrawQuadPerspective(c, lq, sh);
        }
    }

    int ix0 = std::max(0, (int)x), ix1 = std::min(c.width, (int)(x + w));
    int iy0 = std::max(0, (int)y), iy1 = std::min(c.height, (int)(y + h));
    const auto& luts = Luts();
    float invW = 1.0f / std::max(1.0f, w), invH = 1.0f / std::max(1.0f, h);
    for (int xx = ix0; xx < ix1; ++xx) {
        float u = ((float)xx - x) * invW;
        int cyl = 205 + ((luts.sin8[(int)(u * 127.0f) & 255] * 72) >> 7);
        if (u < 0.14f) cyl += 30;
        if (u > 0.86f) cyl -= 46;
        Rgb col = ShadeRgb256(p.color, cyl);
        for (int yy = iy0; yy < iy1; ++yy) {
            float v = ((float)yy - y) * invH;
            Rgb px = ShadeRgb256(col, (int)((1.08f - 0.22f * v) * 256.0f));
            if (v < 0.045f || v > 0.955f) px = MixRgb256(px, 0xFFFFFF, 40);
            c.pixels[(size_t)yy * c.width + xx] = RgbToBgra(px, 255);
        }
    }
    if (p.multiDisc && w >= 16.0f) {
        FillRectAlpha(c, (int)(x + w * 0.5f), iy0 + 4, 1, std::max(0, iy1 - iy0 - 8), 0x000000, 95);
    }
    if (p.dropTarget || p.selected || p.hovered) {
        Rgb rim = (p.dropTarget || p.selected) ? pal.accent : MixRgb(pal.accent, 0xFFFFFF, 0.42f);
        DrawBorder(c, ix0, iy0, std::max(1, ix1 - ix0), std::max(1, iy1 - iy0), rim, 240,
                   p.selected || p.dropTarget ? 2 : 1);
    } else {
        FillRectAlpha(c, ix0, iy0, 1, std::max(0, iy1 - iy0), 0xFFFFFF, 34);
        FillRectAlpha(c, std::max(ix0, ix1 - 1), iy0, 1, std::max(0, iy1 - iy0), 0x000000, 105);
    }
}

void DrawOpenJewelCase3D(Canvas& c, int x, int y, int w, int h, TextureView cover, Rgb tint,
                         float fillRatio, float spinAngle, bool overCap, bool active, bool coverHover,
                         const Palette& pal, float scale) {
    if (w < 40 || h < 30) return;
    DrawSoftEllipseShadow(c, (float)x + (float)w * 0.50f, (float)(y + h) + 2.0f * scale,
                          (float)w * 0.52f, 8.0f * scale, pal.dark ? 130 : 62);

    const int midX = x + w / 2;
    const int pad = std::max(3, (int)(4 * scale));
    const int lidW = std::max(16, (w - 3 * pad) / 2);
    const int lidH = std::max(16, h - 2 * pad);
    const float lift = 6.0f * scale;

    FillRectAlpha(c, x, y, w, h, pal.dark ? 0x13161E : pal.surface2, 235);
    DrawBorder(c, x, y, w, h, pal.border, 220, 1);
    FillRectAlpha(c, midX - 2, y + 2, 4, h - 4, pal.dark ? 0x090B10 : pal.border, 255);
    FillRectAlpha(c, midX, y + 2, 1, h - 4, 0xFFFFFF, 45);

    Vtx lq[4] = {
        {(float)(x + pad), (float)(y + pad) - lift * 0.35f, 1.04f, 0, 0},
        {(float)(midX - pad), (float)(y + pad), 0.96f, 1, 0},
        {(float)(midX - pad), (float)(y + h - pad), 0.96f, 1, 1},
        {(float)(x + pad), (float)(y + h - pad) + lift * 0.25f, 1.04f, 0, 1},
    };
    QuadShader lsh{};
    lsh.style = QuadStyle::CoverAcrylic;
    lsh.tex = cover;
    lsh.colTop = MixRgb(tint, pal.dark ? 0x222836 : 0xFFFFFF, 0.22f);
    lsh.colBot = ShadeRgb(tint, 0.55f);
    lsh.lightL = 1.06f;
    lsh.lightR = 0.86f;
    lsh.specX = 0.32f;
    lsh.specY = 0.28f;
    lsh.dark = pal.dark;
    DrawQuadPerspective(c, lq, lsh);
    if (coverHover) {
        DrawLineAA(c, lq[0].x, lq[0].y, lq[1].x, lq[1].y, pal.accent, 230, 1.6f * scale);
        DrawLineAA(c, lq[1].x, lq[1].y, lq[2].x, lq[2].y, pal.accent, 230, 1.6f * scale);
        DrawLineAA(c, lq[2].x, lq[2].y, lq[3].x, lq[3].y, pal.accent, 230, 1.6f * scale);
        DrawLineAA(c, lq[3].x, lq[3].y, lq[0].x, lq[0].y, pal.accent, 230, 1.6f * scale);
    }

    const int rx = midX + pad, ry = y + pad, rw = std::max(16, lidW), rh = lidH;
    FillRectAlpha(c, rx, ry, rw, rh, pal.dark ? 0x151821 : 0x262B36, 255);
    for (int ty = ry + 3; ty < ry + rh - 3; ty += 4)
        FillRectAlpha(c, rx + 2, ty, std::max(4, (int)(7 * scale)), 1, 0xFFFFFF, 26);
    DrawBorder(c, rx, ry, rw, rh, 0x000000, 120, 1);

    const int dcx = rx + rw / 2 + std::max(1, (int)(2 * scale));
    const int dcy = ry + rh / 2;
    const int dr = std::max(14, std::min(rw, rh) / 2 - std::max(4, (int)(5 * scale)));
    if (cover.Valid()) {
        PrintedDiscParams pp{};
        pp.cx = dcx;
        pp.cy = dcy;
        pp.radius = dr;
        pp.spinAngle = spinAngle;
        pp.fallbackColor = tint;
        pp.drawShadow = true;
        pp.active = active;
        pp.burnRingRatio = fillRatio;
        pp.overCapacity = overCap;
        DrawPrintedDisc(c, pp, cover, pal, scale);
    } else {
        DiscParams dp{};
        dp.cx = dcx;
        dp.cy = dcy;
        dp.radius = dr;
        dp.fillRatio = fillRatio;
        dp.spinAngle = spinAngle;
        dp.overCapacity = overCap;
        dp.active = active;
        DrawOpticalDisc3D(c, dp, pal, scale);
    }
}

}  // namespace shelf3d
