// Cover art on Linux: the embedded picture, else cover/folder/front.jpg|png beside the file,
// decoded with stb_image on a worker thread and scaled down to the size it is drawn at.
#include "cover.h"

#include "app.h"
#include "customcover.h"
#include "discart.h"
#include "draw.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#include "third_party/stb_image.h"

namespace lx {

namespace {

std::mutex g_mx;
std::condition_variable g_cv;
TrackId g_wanted = kNone;
std::wstring g_wantedPath;
unsigned g_wantedDisc = 0, g_wantedDiscTotal = 0;
int g_wantedSize = 176;  // captured with the request, so the worker never reads the scale itself
struct Thumb {
    TrackId id;
    std::wstring path;
    int size;
};
std::deque<Thumb> g_thumbs;
bool g_quit = false;
std::thread g_thread;

std::string ReadWhole(const std::wstring& path) {
    std::string data;
    FILE* f = fopen(compat::Narrow(path.c_str()).c_str(), "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size > 0 && size < 32 * 1024 * 1024) {
        data.resize((size_t)size);
        fseek(f, 0, SEEK_SET);
        if (fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    }
    fclose(f);
    return data;
}

// A cover chosen in cordinal (customcover.h) first, unless `custom` is false as for the tag editor.
std::string CoverBytes(const std::wstring& trackPath, bool custom = true) {
    std::wstring path = trackPath, file;
    std::string image;
    if (std::wstring chosen = custom ? customcover::ImageFor(trackPath) : std::wstring(); !chosen.empty()) {
        image = ReadWhole(chosen);
        if (!image.empty()) return image;
    }
    int index = 0;
    if (SplitSubtrack(path, file, index)) path = file;
    if (ReadEmbeddedArt(path, image) && !image.empty()) return image;
    std::wstring dir = DirectoryOf(path);
    for (const wchar_t* name : {L"cover.jpg", L"folder.jpg", L"front.jpg", L"cover.png", L"folder.png", L"front.png",
                                L"Cover.jpg", L"Folder.jpg", L"Front.jpg", L"Cover.png", L"Folder.png", L"Front.png"}) {
        image = ReadWhole(dir + L"/" + name);
        if (!image.empty()) return image;
    }
    return {};
}

// Bar widgets and notifications take the cover as a file: one at a time, in the runtime directory.
std::string SaveForWidgets(const std::string& bytes) {
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    std::string dir = std::string(runtime && *runtime ? runtime : "/tmp") + "/cordinal";
    mkdir(dir.c_str(), 0700);
    static int serial = 0;
    static std::string last;
    // A new name for each cover, so widgets that cache by URL show the new one.
    std::string path = dir + "/cover-" + std::to_string(getpid()) + "-" + std::to_string(++serial);
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return {};
    bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    ok = fclose(f) == 0 && ok;
    if (!last.empty()) unlink(last.c_str());
    last = ok ? path : std::string();
    return last;
}

// One axis of an area-average resize: each output pixel is the mean of the source span it covers,
// partial pixels at either end weighted by how much of them it covers. `stride` steps along the
// axis, `count` lines run across it.
void ResampleAxis(const uint8_t* src, int from, size_t srcStep, size_t srcLine, uint8_t* dst, int to, size_t dstStep,
                  size_t dstLine, int count) {
    const double ratio = (double)from / to;
    for (int o = 0; o < to; ++o) {
        const double a = o * ratio, b = (o + 1) * ratio;
        const int first = (int)a, last = std::min(from - 1, (int)std::ceil(b) - 1);
        for (int line = 0; line < count; ++line) {
            double sum[4] = {};
            for (int i = first; i <= last; ++i) {
                const double w = std::min<double>(b, i + 1) - std::max<double>(a, i);
                const uint8_t* p = src + (size_t)line * srcLine + (size_t)i * srcStep;
                for (int c = 0; c < 4; ++c) sum[c] += p[c] * w;
            }
            uint8_t* d = dst + (size_t)line * dstLine + (size_t)o * dstStep;
            for (int c = 0; c < 4; ++c) d[c] = (uint8_t)std::min(255.0, sum[c] / ratio + 0.5);
        }
    }
}

// Shrinks a cover so its shorter side is `max` pixels: covers are drawn cropped to a square of at
// most that size, so anything bigger is memory no frame shows. A 1400 px cover for a 176 px tile
// used to stop at the power of two above (350 px, four times the pixels).
void Shrink(CoverImage& img, int max) {
    const int shorter = std::min(img.width, img.height);
    if (max <= 0 || shorter <= max) return;
    const int w = std::max(1, (int)std::lround((double)img.width * max / shorter));
    const int h = std::max(1, (int)std::lround((double)img.height * max / shorter));
    std::vector<uint8_t> across((size_t)w * img.height * 4), out((size_t)w * h * 4);
    ResampleAxis(img.rgba.data(), img.width, 4, (size_t)img.width * 4, across.data(), w, 4, (size_t)w * 4, img.height);
    ResampleAxis(across.data(), img.height, (size_t)w * 4, 4, out.data(), h, (size_t)w * 4, 4, w);
    img.rgba.swap(out);
    img.width = w;
    img.height = h;
}

// Decodes `bytes` into `img`, shrunk to at most `max` pixels.
void Decode(const std::string& bytes, CoverImage& img, int max) {
    int w = 0, h = 0, n = 0;
    if (bytes.empty()) return;
    if (stbi_uc* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), (int)bytes.size(), &w, &h, &n, 4)) {
        img.width = w;
        img.height = h;
        img.rgba.assign(px, px + (size_t)w * h * 4);
        stbi_image_free(px);
        Shrink(img, max);
    }
}

// The playing track's cover first, then album headers' in the order asked.
void Worker() {
    for (;;) {
        TrackId id;
        std::wstring path;
        int thumb = 0, wanted = 512;
        unsigned disc = 0, discTotal = 0;
        {
            std::unique_lock lock(g_mx);
            g_cv.wait(lock, [] { return g_quit || g_wanted != kNone || !g_thumbs.empty(); });
            if (g_quit) return;
            if (g_wanted != kNone) {
                id = std::exchange(g_wanted, kNone);
                path = g_wantedPath;
                disc = g_wantedDisc;
                discTotal = g_wantedDiscTotal;
                wanted = g_wantedSize;
            } else {
                id = g_thumbs.front().id;
                path = std::move(g_thumbs.front().path);
                thumb = g_thumbs.front().size;
                g_thumbs.pop_front();
            }
        }
        auto* img = new CoverImage{id, 0, 0, {}, {}};
        std::string bytes = CoverBytes(path);
        if (!thumb && !bytes.empty()) img->file = SaveForWidgets(bytes);
        // The playing cover decodes at the pane's size, the same S(176) rule as Windows
        // (app_art.cpp): every size it is drawn at fits inside it at any scale, and the fade's
        // copy of it stays as small as the Windows one instead of holding a 512 px image.
        Decode(bytes, *img, thumb ? thumb : wanted);
        if (!thumb && img->width > 0) {
            CoverImage art{};
            if (std::wstring file = FindDiscArt(path, disc, discTotal); !file.empty()) Decode(ReadWhole(file), art, 512);
            img->discWidth = art.width;
            img->discHeight = art.height;
            img->discRgba = std::move(art.rgba);
        }
        if (!PostMessageW(nullptr, thumb ? WM_APP_THUMB : WM_APP_COVER, 0, (LPARAM)img)) delete img;
    }
}

}  // namespace

// The worker locks g_mx as soon as it runs, so a request starts it only after releasing that
// mutex. StartCovers itself only clears a previous stop.
void EnsureCoverThread() {
    if (g_quit || g_thread.joinable()) return;
    g_thread = std::thread(Worker);
}

void StartCovers() { g_quit = false; }

std::string TrackCoverBytes(const std::wstring& path) { return CoverBytes(path, false); }

bool DecodeCover(const std::string& bytes, int size, CoverImage& out) {
    out.width = out.height = 0;
    out.rgba.clear();
    Decode(bytes, out, size);
    return out.width > 0;
}

bool DecodeRadioIcon(const std::string& bytes, int size, CoverImage& out) {
    int w = 0, h = 0, channels = 0;
    if (bytes.empty() || bytes.size() > 256 * 1024 ||
        !stbi_info_from_memory((const stbi_uc*)bytes.data(), (int)bytes.size(), &w, &h, &channels) ||
        w <= 0 || h <= 0 || (uint64_t)w * h > 4000000) return false;
    return DecodeCover(bytes, size, out);
}

bool DecodeFetchedCover(const std::string& bytes, int thumbSize, online::Decoded& out) {
    int w = 0, h = 0, channels = 0;
    if (bytes.empty() || !stbi_info_from_memory((const stbi_uc*)bytes.data(), (int)bytes.size(), &w, &h, &channels) ||
        w <= 0 || h <= 0 || (uint64_t)w * h > 100000000)
        return false;
    CoverImage image{};
    if (!DecodeCover(bytes, thumbSize > 0 ? thumbSize : 32, image)) return false;
    out.width = w;
    out.height = h;
    if (thumbSize > 0) {
        out.thumbWidth = image.width;
        out.thumbHeight = image.height;
        out.thumb.resize((size_t)image.width * image.height);
        for (size_t i = 0; i < out.thumb.size(); ++i)
            out.thumb[i] = (uint32_t)image.rgba[i * 4] << 16 | (uint32_t)image.rgba[i * 4 + 1] << 8 | image.rgba[i * 4 + 2];
    }
    return true;
}

void StopCovers() {
    {
        std::lock_guard lock(g_mx);
        g_quit = true;
    }
    g_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

void RequestThumb(TrackId id, int size) {
    {
        std::lock_guard lock(g_mx);
        g_thumbs.push_back({id, g_lib.Path(id), size});
    }
    EnsureCoverThread();
    g_cv.notify_one();
}

void ForgetThumbs() {
    std::lock_guard lock(g_mx);
    g_thumbs.clear();
}

void RequestCover(TrackId id) {
    {
        std::lock_guard lock(g_mx);
        g_wanted = id;
        g_wantedPath = g_lib.Path(id);
        g_wantedDisc = g_lib[id].disc;
        g_wantedDiscTotal = g_lib[id].discTotal;
        g_wantedSize = (int)S(176);  // read here, on the UI thread, where the scale lives
    }
    EnsureCoverThread();
    g_cv.notify_one();
}

}  // namespace lx
