// Host form of the same CDX decoder and PE64 transforms used by the loader; tests exact buffer boundaries.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>
#include "../src/decoder/stream.h"
#include "../src/filter.h"

static std::vector<uint8_t> read_file(const char *path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::string("cannot read ") + path;
    return {std::istreambuf_iterator<char>(file), {}};
}

struct Guarded {
    uint8_t *allocation;
    uint8_t *data;
    explicit Guarded(size_t bytes) {
        const size_t pages = (bytes + 4095) & ~size_t(4095);
        allocation =
            static_cast<uint8_t *>(VirtualAlloc(nullptr, pages + 8192, MEM_RESERVE, PAGE_NOACCESS));
        if (!allocation || !VirtualAlloc(allocation + 4096, pages, MEM_COMMIT, PAGE_READWRITE))
            throw std::string("guard allocation failed");
        data = allocation + 4096 + pages - bytes;
    }
    ~Guarded() { VirtualFree(allocation, 0, MEM_RELEASE); }
};

struct ChunkExt {
    uint32_t rva, size, kind; // 0=other, 1=code, 2=pdata
};

static std::vector<ChunkExt> parse_extents(const char *spec) {
    std::vector<ChunkExt> out;
    std::istringstream iss(spec);
    std::string item;
    while (std::getline(iss, item, ',')) {
        if (item.empty())
            continue;
        ChunkExt ex{};
        if (std::sscanf(item.c_str(), "%u:%u:%u", &ex.rva, &ex.size, &ex.kind) != 3)
            throw std::string("bad extent spec: ") + item;
        out.push_back(ex);
    }
    return out;
}

static bool decode_chunk_impl(const uint8_t *in, size_t in_bytes, uint8_t *scratch, size_t out_bytes,
                              uint8_t *dst, const std::vector<ChunkExt> &exts, cdp::Models *model,
                              uint32_t *out_tr_adler, double *dec_ms = nullptr,
                              double *full_ms = nullptr, LARGE_INTEGER freq = {}) {
    LARGE_INTEGER t0{}, t1{}, t2{};
    if (dec_ms)
        QueryPerformanceCounter(&t0);
    const uint8_t *p = in, *const end = in + in_bytes;
    if (p >= end)
        return false;
    const uint8_t cflags = *p++;
    if (cflags & ~(cdp::chunk_x64_split | cdp::chunk_jmp_varint | cdp::chunk_pdata_delta))
        return false;
    uint32_t u[5] = {}, c[5] = {};
    size_t sum_u = 0;
    if (cflags & cdp::chunk_x64_split) {
        for (int i = 0; i < 5; ++i)
            if (!cdp::read_varint(p, end, u[i]))
                return false;
        for (int i = 0; i < 5; ++i)
            if (!cdp::read_varint(p, end, c[i]))
                return false;
        for (int i = 0; i < 5; ++i) {
            if (u[i] > out_bytes - sum_u || c[i] > size_t(end - p))
                return false;
            if (cdp::decode_stream(p, c[i], scratch + sum_u, u[i], model, sizeof(cdp::Models)) !=
                cdp::DecodeStatus::ok)
                return false;
            p += c[i];
            sum_u += u[i];
        }
    } else {
        if (!cdp::read_varint(p, end, u[4]) || !cdp::read_varint(p, end, c[4]) || u[4] > out_bytes ||
            c[4] != size_t(end - p))
            return false;
        if (cdp::decode_stream(p, c[4], scratch, u[4], model, sizeof(cdp::Models)) !=
            cdp::DecodeStatus::ok)
            return false;
        p += c[4];
        sum_u = u[4];
    }
    if (p != end)
        return false;
    if (out_tr_adler)
        *out_tr_adler = cdp::adler32(scratch, sum_u);
    if (dec_ms)
        QueryPerformanceCounter(&t1);

    const uint8_t *pb = scratch, *const eb = pb + u[0];
    const uint8_t *pc = eb, *const ec = pc + u[1];
    const uint8_t *pj = ec, *const ej = pj + u[2];
    const uint8_t *pr = ej, *const er = pr + u[3];
    const uint8_t *po = er, *const eo = po + u[4];
    const bool jmp_var = (cflags & cdp::chunk_jmp_varint) != 0;
    const bool pdata_delta = (cflags & cdp::chunk_pdata_delta) != 0;
    size_t at = 0;
    for (const auto &ex : exts) {
        if (ex.size > out_bytes - at)
            return false;
        if ((cflags & cdp::chunk_x64_split) && ex.kind == 1) {
            if (!cdp::x64_unsplit_extent(pb, eb, pc, ec, pj, ej, pr, er, jmp_var, dst + at, ex.size,
                                         ex.rva))
                return false;
        } else if (pdata_delta && ex.kind == 2) {
            if (size_t(eo - po) < 4)
                return false;
            const uint32_t pdsz = cdp::read32(po);
            po += 4;
            if (size_t(eo - po) < pdsz || !cdp::pdata_untransform(po, pdsz, dst + at, ex.size))
                return false;
            po += pdsz;
        } else {
            if (size_t(eo - po) < ex.size)
                return false;
            cdp::copy_u8(dst + at, po, ex.size);
            po += ex.size;
        }
        at += ex.size;
    }
    if (dec_ms) {
        QueryPerformanceCounter(&t2);
        *dec_ms = 1000.0 * (t1.QuadPart - t0.QuadPart) / freq.QuadPart;
        *full_ms = 1000.0 * (t2.QuadPart - t0.QuadPart) / freq.QuadPart;
    }
    return at == out_bytes && pb == eb && pc == ec && pj == ej && pr == er && po == eo;
}

int main(int argc, char **argv) try {
    if (argc >= 3 && std::string(argv[1]) == "--checksum") {
        const auto bytes = read_file(argv[2]);
        Guarded input(bytes.size() ? bytes.size() : 1);
        std::copy(bytes.begin(), bytes.end(), input.data);
        const size_t skip = argc > 3 ? std::stoull(argv[3]) : SIZE_MAX;
        std::printf("%u\n", cdp::adler32(input.data, bytes.size(), skip));
        return 0;
    }
    if (argc >= 7 && std::string(argv[1]) == "--decode-chunk") {
        const auto stream = read_file(argv[2]);
        const size_t bytes = std::stoull(argv[4]);
        const uint32_t expected_adler = uint32_t(std::stoul(argv[5]));
        const auto exts = parse_extents(argv[6]);
        if (bytes > 128 * 1024 * 1024)
            return 2;
        Guarded input(stream.size() ? stream.size() : 1), scratch(bytes ? bytes : 1),
            output(bytes ? bytes : 1), workspace(sizeof(cdp::Models));
        std::copy(stream.begin(), stream.end(), input.data);
        uint32_t got_adler = 0;
        if (!decode_chunk_impl(input.data, stream.size(), scratch.data, bytes, output.data, exts,
                               reinterpret_cast<cdp::Models *>(workspace.data), &got_adler) ||
            got_adler != expected_adler) {
            std::fprintf(stderr, "chunk decode failed (adler got=%u want=%u)\n", got_adler,
                         expected_adler);
            return 1;
        }
        std::ofstream file(argv[3], std::ios::binary);
        file.write(reinterpret_cast<char *>(output.data), std::streamsize(bytes));
        return file ? 0 : 1;
    }
    if (argc >= 6 && std::string(argv[1]) == "--bench-chunk") {
        const auto stream = read_file(argv[2]);
        const auto expected = read_file(argv[3]);
        const size_t bytes = std::stoull(argv[4]);
        const auto exts = parse_extents(argv[5]);
        const unsigned passes = argc > 6 ? unsigned(std::stoul(argv[6])) : 15;
        Guarded input(stream.size() ? stream.size() : 1), scratch(bytes ? bytes : 1),
            output(bytes ? bytes : 1), workspace(sizeof(cdp::Models));
        std::copy(stream.begin(), stream.end(), input.data);
        auto *model = reinterpret_cast<cdp::Models *>(workspace.data);
        SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR(1) << 6);
        SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        LARGE_INTEGER freq;
        QueryPerformanceFrequency(&freq);
        std::vector<double> dtimes, ftimes;
        for (unsigned i = 0; i < passes + 4; ++i) {
            double dm = 0, fm = 0;
            if (!decode_chunk_impl(input.data, stream.size(), scratch.data, bytes, output.data, exts,
                                   model, nullptr, &dm, &fm, freq) ||
                expected.size() != bytes || !std::equal(expected.begin(), expected.end(), output.data))
                return 9;
            if (i >= 4) {
                dtimes.push_back(dm);
                ftimes.push_back(fm);
            }
        }
        std::sort(dtimes.begin(), dtimes.end());
        std::sort(ftimes.begin(), ftimes.end());
        const double md = (dtimes[(dtimes.size() - 1) / 2] + dtimes[dtimes.size() / 2]) * 0.5;
        const double mf = (ftimes[(ftimes.size() - 1) / 2] + ftimes[ftimes.size() / 2]) * 0.5;
        std::printf("bytes=%zu passes=%u dec_ms=%.6f dec_MBps=%.3f full_ms=%.6f full_MBps=%.3f\n",
                    bytes, passes, md, bytes / md / 1000.0, mf, bytes / mf / 1000.0);
        return 0;
    }
    if (argc < 5) {
        std::fprintf(stderr,
                     "decode --decode|--test|--bench input expected-or-output output-size [passes]\n");
        return 2;
    }
    auto stream = read_file(argv[2]);
    const size_t bytes = std::stoull(argv[4]);
    if (bytes > 128 * 1024 * 1024)
        return 2;
    Guarded input(stream.size() ? stream.size() : 1), output(bytes ? bytes : 1),
        workspace(sizeof(cdp::Models));
    std::copy(stream.begin(), stream.end(), input.data);
    auto *model = reinterpret_cast<cdp::Models *>(workspace.data);
    auto decode = [&](size_t compressed, size_t expanded) {
        return cdp::decode_stream(input.data, compressed, output.data, expanded, model,
                                  sizeof(cdp::Models));
    };
    const auto status = decode(stream.size(), bytes);
    if (std::string(argv[1]) == "--decode") {
        if (status != cdp::DecodeStatus::ok) {
            std::fprintf(stderr, "decode status=%u\n", unsigned(status));
            return 1;
        }
        std::ofstream file(argv[3], std::ios::binary);
        file.write(reinterpret_cast<char *>(output.data), std::streamsize(bytes));
        return file ? 0 : 1;
    }
    const auto expected = read_file(argv[3]);
    if (status != cdp::DecodeStatus::ok || expected.size() != bytes ||
        !std::equal(expected.begin(), expected.end(), output.data)) {
        std::fprintf(stderr, "byte equality failed status=%u\n", unsigned(status));
        return 1;
    }
    if (std::string(argv[1]) == "--test") {
        size_t checks = 1;
        // Exact consumption rejects every truncation and every mismatched output size.
        for (size_t cut = 0; cut < stream.size(); cut += 1 + cut / 128) {
            Guarded clipped(cut ? cut : 1);
            std::copy_n(stream.data(), cut, clipped.data);
            if (cdp::decode_stream(clipped.data, cut, output.data, bytes, model, sizeof(*model)) ==
                cdp::DecodeStatus::ok)
                return 3;
            ++checks;
        }
        if (bytes && decode(stream.size(), bytes - 1) == cdp::DecodeStatus::ok)
            return 4;
        if (decode(stream.size(), bytes + 1) == cdp::DecodeStatus::ok)
            return 5;
        if (cdp::decode_stream(input.data, stream.size(), output.data, bytes, model,
                               sizeof(*model) - 1) != cdp::DecodeStatus::workspace)
            return 6;
        // Random single-bit mutations must never crash or read/write out of guarded bounds.
        unsigned seed = 0x63647835;
        for (unsigned i = 0; i < 2048 && !stream.empty(); ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            const size_t at = seed % stream.size();
            input.data[at] ^= uint8_t(1u << (seed & 7));
            const auto mutated = decode(stream.size(), bytes);
            if (unsigned(mutated) > unsigned(cdp::DecodeStatus::workspace))
                return 7;
            input.data[at] = stream[at];
            ++checks;
        }
        std::printf("PASS bytes=%zu guard/truncation/mutation checks=%zu workspace=%zu\n", bytes,
                    checks + 3, sizeof(*model));
        return 0;
    }
    if (std::string(argv[1]) != "--bench")
        return 2;
    const unsigned passes = argc > 5 ? unsigned(std::stoul(argv[5])) : 20;
    SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR(1) << 6);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    std::vector<double> times, cycles;
    for (unsigned i = 0; i < passes + 4; ++i) {
        LARGE_INTEGER start, end;
        ULONG64 before, after;
        QueryThreadCycleTime(GetCurrentThread(), &before);
        QueryPerformanceCounter(&start);
        const auto decoded = decode(stream.size(), bytes);
        QueryPerformanceCounter(&end);
        QueryThreadCycleTime(GetCurrentThread(), &after);
        if (decoded != cdp::DecodeStatus::ok ||
            !std::equal(expected.begin(), expected.end(), output.data))
            return 9;
        if (i >= 4) {
            times.push_back(1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart);
            cycles.push_back(double(after - before) / (bytes ? bytes : 1));
        }
    }
    std::sort(times.begin(), times.end());
    std::sort(cycles.begin(), cycles.end());
    const double median = (times[(times.size() - 1) / 2] + times[times.size() / 2]) * .5;
    std::printf("bytes=%zu passes=%u ms=%.6f MBps=%.3f cycles/byte=%.4f spread_pct=%.3f\n", bytes,
                passes, median, bytes / median / 1000,
                (cycles[(cycles.size() - 1) / 2] + cycles[cycles.size() / 2]) * .5,
                (times.back() - times.front()) / median * 100);
    return 0;
} catch (const std::string &error) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
} catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 2;
}
