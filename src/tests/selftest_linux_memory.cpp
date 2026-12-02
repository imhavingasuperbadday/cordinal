// Linux memory checks (memory.cpp, platform/render.cpp, cover.cpp), as on Windows (selftest_ui.cpp's
// TrimWatch cases): giving memory back drops a read-only file mapping's pages and keeps them
// readable, leaves a written copy of a file exactly as it was, and a large texture costs nothing
// until it is drawn into. The program's code sits in 16 KiB mappings, a cover decodes to the size
// it is drawn at, and a texture can be read back instead of keeping a second copy of its pixels.
// A socket the main loop watches wakes it without a polling timer. Runs with --check-layout on the
// offscreen window; nothing is saved.
#ifndef _WIN32
#include "../linux/cover.h"
#include "../linux/ui.h"
#include "../linux/ui_internal.h"

#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace lx {

namespace {

// The resident kB of the mapping that starts at `p`, from /proc/self/smaps; -1 when not found.
long MappingRss(const void* p) {
    FILE* f = fopen("/proc/self/smaps", "r");
    if (!f) return -1;
    char line[512];
    bool mine = false;
    long rss = -1;
    const unsigned long long want = (unsigned long long)(uintptr_t)p;
    while (fgets(line, sizeof line, f)) {
        unsigned long long start = 0, end = 0;
        if (sscanf(line, "%llx-%llx ", &start, &end) == 2 && strchr(line, '-') < strchr(line, ' ')) {
            mine = start == want;
            continue;
        }
        long kb = 0;
        if (mine && sscanf(line, "Rss: %ld kB", &kb) == 1) {
            rss = kb;
            break;
        }
    }
    fclose(f);
    return rss;
}

// A 24-bit BMP of `w` by `h` pixels in one colour, for stb_image to decode.
std::string Bmp(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    const uint32_t row = ((uint32_t)w * 3 + 3) & ~3u, size = 54 + row * (uint32_t)h;
    std::string out(size, '\0');
    auto put = [&](size_t at, uint32_t v, int n) { for (int i = 0; i < n; ++i) out[at + i] = (char)(v >> (8 * i)); };
    out[0] = 'B', out[1] = 'M';
    put(2, size, 4), put(10, 54, 4), put(14, 40, 4), put(18, (uint32_t)w, 4), put(22, (uint32_t)h, 4);
    put(26, 1, 2), put(28, 24, 2), put(34, row * (uint32_t)h, 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t at = 54 + (size_t)y * row + (size_t)x * 3;
            out[at] = (char)b, out[at + 1] = (char)g, out[at + 2] = (char)r;
        }
    return out;
}

// The process's anonymous memory in bytes: what a texture's pixels take, without code paging in.
size_t AnonBytes() {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    long kb = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "RssAnon: %ld kB", &kb) == 1) break;
    fclose(f);
    return (size_t)kb << 10;
}

}  // namespace

int CheckLinuxMemory() {
    int failed = 0;
    auto check = [&](bool ok, const char* message) {
        printf("%s %s\n", ok ? "ok  " : "FAIL", message);
        fflush(stdout);
        failed += !ok;
    };

    // A file read through a read-only mapping and the same file written through a private one.
    char dir[] = "/tmp/cordinal-memory-XXXXXX";
    if (!mkdtemp(dir)) {
        check(false, "memory: a scratch folder");
        return failed;
    }
    const std::string path = std::string(dir) + "/pages.bin";
    constexpr size_t kBytes = 256 << 10;
    std::string bytes(kBytes, '\0');
    for (size_t i = 0; i < kBytes; ++i) bytes[i] = (char)(i * 7 + 3);
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    const bool wrote = fd >= 0 && write(fd, bytes.data(), kBytes) == (ssize_t)kBytes;
    auto* ro = wrote ? (const char*)mmap(nullptr, kBytes, PROT_READ, MAP_PRIVATE, fd, 0) : (const char*)MAP_FAILED;
    auto* rw = wrote ? (char*)mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) : (char*)MAP_FAILED;
    if (fd >= 0) close(fd);
    if (ro != MAP_FAILED && rw != MAP_FAILED) {
        unsigned sum = 0;
        for (size_t i = 0; i < kBytes; i += 4096) sum += (unsigned char)ro[i] + (unsigned char)rw[i];
        rw[4096] = 'X';  // a written copy of one page, then read-only, as the loader leaves relocated data
        mprotect(rw, kBytes, PROT_READ);
        const long before = MappingRss(ro);
        const size_t dropped = DropCleanFilePages();
        const long after = MappingRss(ro);
        if (!(before >= 200 && after == 0 && dropped >= (size_t)before << 10))
            printf("     read-only mapping: %ld kB before, %ld kB after, %zu bytes dropped\n", before, after, dropped);
        check(before >= 200 && after == 0 && dropped >= (size_t)before << 10,
              "memory: giving memory back drops a read-only file mapping's pages");
        check(memcmp(ro, bytes.data(), kBytes) == 0, "memory: and its pages read the file again afterwards");
        check(rw[4096] == 'X' && rw[0] == bytes[0] && MappingRss(rw) > 0,
              "memory: a written copy of a file, made read-only since, keeps what was written");
        check(sum != 0, "memory: the mappings were read");
    } else {
        check(false, "memory: mapping the scratch file");
    }
    if (ro != MAP_FAILED) munmap((void*)ro, kBytes);
    if (rw != MAP_FAILED) munmap(rw, kBytes);
    unlink(path.c_str());
    rmdir(dir);

    // A glyph atlas page is 1024 by 1024 (4 MiB): it may cost only the rows a glyph lands in.
    malloc_trim(0);
    const size_t start = AnonBytes();
    SDL_Texture* page = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 1024, 1024);
    const size_t created = AnonBytes();
    uint32_t glyph[16 * 16];
    for (uint32_t& p : glyph) p = 0x80FFFFFFu;
    SDL_Rect at{8, 8, 16, 16};
    const bool updated = page && SDL_UpdateTexture(page, &at, glyph, 16 * 4);
    const size_t drawn = AnonBytes();
    check(page && created < start + (512 << 10), "memory: a new 4 MiB texture costs nothing until drawn into");
    check(updated && drawn < start + (512 << 10), "memory: one glyph in it costs only the rows it touches");
    SDL_DestroyTexture(page);

    // The program's code in mappings of at most 16 KiB (SplitCodeMappings), so a fault in cold code
    // brings in that much and not the kernel's 64 KiB around it.
    {
        char exe[4096];
        const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        size_t pieces = 0, largest = 0;
        if (FILE* f = n > 0 ? fopen("/proc/self/maps", "r") : nullptr) {
            exe[n] = 0;
            char line[4352];
            while (fgets(line, sizeof line, f)) {
                unsigned long long a = 0, b = 0;
                char perms[5] = {};
                char* path = strchr(line, '/');
                if (!path || sscanf(line, "%llx-%llx %4s", &a, &b, perms) != 3 || perms[2] != 'x') continue;
                path[strcspn(path, "\n")] = 0;
                if (strcmp(path, exe) != 0) continue;
                ++pieces;
                largest = std::max(largest, (size_t)(b - a));
            }
            fclose(f);
        }
        if (pieces < 16 || largest > (16 << 10)) printf("     code: %zu mappings, the largest %zu bytes\n", pieces, largest);
        check(pieces >= 16 && largest <= (16 << 10), "memory: the program's code is mapped in pieces of at most 16 KiB");
    }

    // A cover shrinks so its shorter side is the size asked for, not the power of two above it.
    {
        CoverImage big{}, small{};
        const bool decoded = DecodeCover(Bmp(1400, 1000, 200, 120, 40), 176, big);
        const bool kept = DecodeCover(Bmp(150, 120, 10, 20, 30), 176, small);
        bool even = decoded && !big.rgba.empty();
        for (size_t i = 0; even && i < big.rgba.size(); i += 4)
            even = big.rgba[i] == 200 && big.rgba[i + 1] == 120 && big.rgba[i + 2] == 40 && big.rgba[i + 3] == 255;
        if (!(decoded && big.width == 246 && big.height == 176)) printf("     cover: %d by %d\n", big.width, big.height);
        check(decoded && big.width == 246 && big.height == 176, "memory: a 1400 by 1000 cover decodes to 246 by 176 for 176");
        check(even, "memory: and keeps its colour exactly");
        check(kept && small.width == 150 && small.height == 120, "memory: a cover smaller than asked stays as it is");
    }

    // A cover's texture is read back (CoverPixels) instead of kept twice: ARGB can be locked, in
    // its words as written; ABGR, which is stored converted, can't.
    {
        SDL_Texture* argb = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 4, 2);
        SDL_Texture* abgr = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, 4, 2);
        void* pixels = nullptr;
        int pitch = 0;
        bool locked = argb && SDL_LockTexture(argb, nullptr, &pixels, &pitch) && pitch == 16;
        if (locked) {
            for (int i = 0; i < 8; ++i) ((uint32_t*)pixels)[i] = 0xFF000000u | (uint32_t)i * 0x010203u;
            SDL_UnlockTexture(argb);
            void* again = nullptr;
            locked = SDL_LockTexture(argb, nullptr, &again, &pitch) && again == pixels && ((uint32_t*)again)[5] == (0xFF000000u | 5 * 0x010203u);
        }
        void* none = nullptr;
        check(locked, "memory: an ARGB texture's pixels read back as written");
        check(abgr && !SDL_LockTexture(abgr, nullptr, &none, &pitch), "memory: an ABGR texture refuses to lock");
        SDL_DestroyTexture(argb);
        SDL_DestroyTexture(abgr);
    }

    // A part of the window drawn on its own (SDL_BeginWindowPart) takes every drawing call, even one
    // over the whole window, only inside the part.
    {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(g.window, &pw, &ph);
        SDL_SetRenderClipRect(g.renderer, nullptr);
        SDL_SetRenderDrawColor(g.renderer, 0, 0, 0, 255);
        SDL_RenderClear(g.renderer);
        SDL_RenderPresent(g.renderer);
        const SDL_Rect want{10, 12, 20, 6};
        SDL_Rect part{};
        const bool began = SDL_BeginWindowPart(g.window, 0, &want, &part);
        SDL_SetRenderDrawColor(g.renderer, 255, 255, 255, 255);
        SDL_RenderClear(g.renderer);
        SDL_FRect all{0, 0, (float)pw, (float)ph};
        SDL_RenderFillRect(g.renderer, &all);
        SDL_UpdateWindowSurfaceRects(g.window, &part, 1);
        bool inside = true, outside = true;
        if (SDL_Surface* shot = SDL_RenderReadPixels(g.renderer, nullptr)) {
            for (int y = 0; y < shot->h; ++y)
                for (int x = 0; x < shot->w; ++x) {
                    const uint32_t c = ((const uint32_t*)((const uint8_t*)shot->pixels + (size_t)y * shot->pitch))[x] & 0xFFFFFF;
                    const bool in = x >= part.x && x < part.x + part.w && y >= part.y && y < part.y + part.h;
                    (in ? inside : outside) &= in ? c == 0xFFFFFF : c == 0;
                }
            SDL_DestroySurface(shot);
        } else {
            inside = outside = false;
        }
        check(began && part.x == 10 && part.y == 12 && part.w == 20 && part.h == 6, "memory: a window part is the rectangle asked for");
        check(inside && outside, "memory: drawing in a part touches only the part, even over the whole window");
    }

    // The clock's frame (RenderClock) redraws the band and status bar as parts, to the very pixels a
    // whole frame draws, and gives way to a whole frame while a dialog is up.
    {
        RebuildRows();  // the checks before this one leave the list as they found it, not as drawn
        const std::wstring savedMessage = g.message;
        g.message.clear();  // a message fading out is a whole frame's
        CloseMenus();
        Render();
        auto band = [] {
            std::vector<uint32_t> px;
            SDL_Rect r{(int)L.player.x, (int)L.player.y, (int)L.player.w, (int)L.player.h};
            if (r.w <= 0 || r.h <= 0) return px;
            if (SDL_Surface* shot = SDL_RenderReadPixels(g.renderer, &r)) {
                for (int y = 0; y < shot->h; ++y) {
                    const uint32_t* row = (const uint32_t*)((const uint8_t*)shot->pixels + (size_t)y * shot->pitch);
                    px.insert(px.end(), row, row + shot->w);
                }
                SDL_DestroySurface(shot);
            }
            return px;
        };
        const std::vector<uint32_t> whole = band();
        const bool quiet = RenderClock();
        const std::vector<uint32_t> parts = band();
        g_aboutOpen = true;
        const bool dialog = RenderClock();
        g_aboutOpen = false;
        g.message = savedMessage;
        Render();
        check(quiet, "memory: a quiet window takes the clock's frame as parts");
        check(!whole.empty() && whole == parts, "memory: the band drawn as a part matches the whole frame's");
        check(!dialog, "memory: with a dialog up the clock's frame is a whole frame");
    }

    // A trim keeps the album covers the last frame drew and lets the ones kept for scrolling back go.
    {
        auto add = [](uint64_t key, uint64_t used) {
            Thumb t;
            t.texture = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 8, 8);
            t.done = true;
            t.used = used;
            t.bytes = 8 * 8 * 4;
            g_thumbBytes += t.bytes;
            g_thumbs[key] = t;
        };
        const uint64_t shownKey = 0xC0FFEE01ull, oldKey = 0xC0FFEE02ull;
        const size_t before = g_thumbBytes;
        add(shownKey, g_frame);
        add(oldKey, g_frame - 1);
        ReleaseUiCaches();
        const bool shown = g_thumbs.count(shownKey) == 1, gone = g_thumbs.count(oldKey) == 0;
        if (auto it = g_thumbs.find(shownKey); it != g_thumbs.end()) {
            SDL_DestroyTexture(it->second.texture);
            g_thumbBytes -= it->second.bytes;
            g_thumbs.erase(it);
        }
        check(shown && gone && g_thumbBytes <= before, "memory: a trim keeps the covers on screen and drops the rest");
    }

    // The main loop sleeps until something is due. A socket it watches (SDL_WatchFd: the shortcut
    // portal's) ends its wait as soon as it is ready, where the portal was polled every 100 ms, and
    // a watch cleared again ends nothing even with the socket still ready.
    if (int ends[2]; pipe2(ends, O_CLOEXEC) == 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {}
        SDL_WatchFd(ends[0], POLLIN);
        const bool sent = write(ends[1], "x", 1) == 1;
        const uint64_t start = SDL_GetTicks();
        while (SDL_WaitEventTimeout(&e, 3000)) {}
        const uint64_t woke = SDL_GetTicks() - start;
        SDL_WatchFd(-1, 0);
        const uint64_t quiet = SDL_GetTicks();
        while (SDL_WaitEventTimeout(&e, 60)) {}
        const uint64_t slept = SDL_GetTicks() - quiet;
        close(ends[0]);
        close(ends[1]);
        check(sent && woke < 1000 && slept >= 60,
              "battery: a watched socket ends the main loop's wait at once, and a cleared watch doesn't");
    }
    return failed;
}

}  // namespace lx
#endif
