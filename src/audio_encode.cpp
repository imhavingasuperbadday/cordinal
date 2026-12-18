// Built-in AAC/MP3/Opus encoding and gapless M4A/WebM muxing, shared by exports and device copies.
// Decoding and resampling use cordinal's own float32 PCM path directly (no int16 roundtrip); no
// playback effects are applied.
#include "audio_encode.h"
#include "aac_encoder.h"
#include "audio_packets.h"
#include "cue.h"
#include "decoder.h"
#include "encode/ac3_encoder.h"
#include "encode/he_aac_encoder.h"
#include "encode/mpc_encoder.h"
#include "encode/opus_encoder.h"
#include "encode/vorbis_encoder.h"
#include "encode/wma_encoder.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace mp4box {
size_t Writer::Begin(const char type[4]) {
    const size_t mark = out.size();
    out.append(4, '\0');
    out.append(type, 4);
    return mark;
}
size_t Writer::BeginFull(const char type[4], uint32_t versionFlags) {
    const size_t mark = Begin(type);
    Be(versionFlags, 4);
    return mark;
}
void Writer::End(size_t mark) {
    const uint32_t size = (uint32_t)(out.size() - mark);
    out[mark + 0] = (char)(size >> 24);
    out[mark + 1] = (char)(size >> 16);
    out[mark + 2] = (char)(size >> 8);
    out[mark + 3] = (char)size;
}
void Writer::Be(uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) out.push_back((char)((v >> (i * 8)) & 0xFF));
}
void Writer::Zeros(size_t count) { out.append(count, '\0'); }
void Writer::Bytes(const void* data, size_t size) { out.append(static_cast<const char*>(data), size); }
void Writer::Matrix() { Be(0x10000, 4); Zeros(12); Be(0x10000, 4); Zeros(12); Be(0x40000000, 4); }
}  // namespace mp4box

namespace {
std::string Be(uint64_t v, int bytes) {
    std::string s((size_t)bytes, '\0');
    for (int i = bytes - 1; i >= 0; --i, v >>= 8) s[(size_t)i] = (char)(v & 0xFF);
    return s;
}

std::string Box(const char* type, const std::string& body) { return Be(body.size() + 8, 4) + type + body; }

// The codec's lookahead/overlap is excluded from playback by both standard gapless descriptions.
// Native decoder checks cover the length and alignment, including the stream's final padding.
constexpr uint32_t kAacDelay = aac::kEncoderDelay;

std::string Moov(const std::vector<uint32_t>& sizes, uint64_t frames, uint32_t mdatData, unsigned kbps, const std::string& metadata,
                 uint32_t frameSamples = 1024, uint32_t delay = kAacDelay, const std::string& asc = std::string("\x11\x90", 2)) {
    const uint64_t media = (uint64_t)sizes.size() * frameSamples;
    mp4box::Writer w;
    w.out.reserve(1024 + sizes.size() * 4 + metadata.size());
    const size_t moov = w.Begin("moov");
    {
        const size_t mvhd = w.BeginFull("mvhd", 0);
        w.Zeros(8); w.Be(48000, 4); w.Be(frames, 4); w.Be(0x10000, 4); w.Be(0x100, 2);
        w.Zeros(10); w.Matrix(); w.Zeros(24); w.Be(2, 4);
        w.End(mvhd);
    }
    {
        const size_t trak = w.Begin("trak");
        {
            const size_t tkhd = w.BeginFull("tkhd", 7);
            w.Zeros(8); w.Be(1, 4); w.Zeros(4); w.Be(frames, 4);
            w.Zeros(12); w.Be(0x100, 2); w.Zeros(2); w.Matrix(); w.Zeros(8);
            w.End(tkhd);
        }
        {
            const size_t edts = w.Begin("edts");
            const size_t elst = w.BeginFull("elst", 0);
            w.Be(1, 4); w.Be(frames, 4); w.Be(delay, 4); w.Be(0x10000, 4);
            w.End(elst);
            w.End(edts);
        }
        {
            const size_t mdia = w.Begin("mdia");
            {
                const size_t mdhd = w.BeginFull("mdhd", 0);
                w.Zeros(8); w.Be(48000, 4); w.Be(media, 4); w.Be(0x55C4, 2); w.Zeros(2);
                w.End(mdhd);
            }
            {
                const size_t hdlr = w.BeginFull("hdlr", 0);
                w.Zeros(4); w.Str("soun"); w.Zeros(12); w.Bytes("SoundHandler", 13);
                w.End(hdlr);
            }
            {
                const size_t minf = w.Begin("minf");
                { const size_t smhd = w.BeginFull("smhd", 0); w.Zeros(4); w.End(smhd); }
                {
                    const size_t dinf = w.Begin("dinf");
                    const size_t dref = w.BeginFull("dref", 0);
                    w.Be(1, 4);
                    const size_t url = w.BeginFull("url ", 1);
                    w.End(url);
                    w.End(dref);
                    w.End(dinf);
                }
                {
                    const size_t stbl = w.Begin("stbl");
                    {
                        const size_t stsd = w.BeginFull("stsd", 0);
                        w.Be(1, 4);
                        const size_t mp4a = w.Begin("mp4a");
                        w.Zeros(6); w.Be(1, 2); w.Zeros(8); w.Be(2, 2); w.Be(16, 2);
                        w.Zeros(4); w.Be(48000u << 16, 4);
                        {
                            // MPEG-4 AudioSpecificConfig wrapped in ES_Descriptor (tag 0x03 -> 0x04 -> 0x05).
                            const size_t esds = w.BeginFull("esds", 0);
                            w.Be(0x03, 1); w.Be(23 + asc.size(), 1);
                            w.Bytes("\x00\x01\x00", 3);
                            w.Be(0x04, 1); w.Be(15 + asc.size(), 1);
                            w.Bytes("\x40\x15", 2); w.Be(6144, 3); w.Be(kbps * 1000, 4); w.Be(kbps * 1000, 4);
                            w.Be(0x05, 1); w.Be(asc.size(), 1); w.Str(asc);
                            w.Bytes("\x06\x01\x02", 3);
                            w.End(esds);
                        }
                        w.End(mp4a);
                        w.End(stsd);
                    }
                    { const size_t stts = w.BeginFull("stts", 0); w.Be(1, 4); w.Be(sizes.size(), 4); w.Be(frameSamples, 4); w.End(stts); }
                    { const size_t stsc = w.BeginFull("stsc", 0); w.Be(1, 4); w.Be(1, 4); w.Be(sizes.size(), 4); w.Be(1, 4); w.End(stsc); }
                    {
                        const size_t stsz = w.BeginFull("stsz", 0);
                        w.Zeros(4); w.Be(sizes.size(), 4);
                        for (uint32_t s : sizes) w.Be(s, 4);
                        w.End(stsz);
                    }
                    { const size_t stco = w.BeginFull("stco", 0); w.Be(1, 4); w.Be(mdatData, 4); w.End(stco); }
                    w.End(stbl);
                }
                w.End(minf);
            }
            w.End(mdia);
        }
        w.End(trak);
    }
    {
        // iTunSMPB, for players that read Apple's gapless note rather than the edit list.
        const uint64_t padding = media > frames + delay ? media - frames - delay : 0;
        char smpb[160];
        sprintf_s(smpb, " 00000000 %08X %08X %016llX 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000",
                  delay, (unsigned)padding, (unsigned long long)frames);
        const size_t udta = w.Begin("udta");
        const size_t meta = w.BeginFull("meta", 0);
        { const size_t hdlr = w.BeginFull("hdlr", 0); w.Zeros(4); w.Str("mdirappl"); w.Zeros(9); w.End(hdlr); }
        {
            const size_t ilst = w.Begin("ilst");
            w.Str(metadata);
            const size_t freeform = w.Begin("----");
            { const size_t mean = w.BeginFull("mean", 0); w.Str("com.apple.iTunes"); w.End(mean); }
            { const size_t name = w.BeginFull("name", 0); w.Str("iTunSMPB"); w.End(name); }
            { const size_t data = w.Begin("data"); w.Be(1, 4); w.Zeros(4); w.Str(smpb); w.End(data); }
            w.End(freeform);
            w.End(ilst);
        }
        w.End(meta);
        w.End(udta);
    }
    w.End(moov);
    return std::move(w.out);
}

// --- EBML / WebM helpers -------------------------------------------------------------------------

bool WriteAll(HANDLE f, const void* data, size_t size, uint64_t& written) {
    const auto* p = static_cast<const char*>(data);
    while (size) {
        const DWORD chunk = (DWORD)std::min<size_t>(size, 1u << 20);
        DWORD got = 0;
        if (!WriteFile(f, p, chunk, &got, nullptr) || got != chunk) return false;
        p += chunk;
        size -= chunk;
        written += chunk;
    }
    return true;
}

bool WriteAt(HANDLE f, uint64_t offset, std::string_view bytes) {
    LARGE_INTEGER at{};
    at.QuadPart = (LONGLONG)offset;
    DWORD got = 0;
    return SetFilePointerEx(f, at, nullptr, FILE_BEGIN) &&
           WriteFile(f, bytes.data(), (DWORD)bytes.size(), &got, nullptr) && got == bytes.size();
}

}  // namespace

// Shared 48 kHz interleaved float32 decoding & resampling pipeline for all lossy encoders.
bool StreamFloat48k(const std::wstring& source, const std::atomic<bool>& cancel,
                    const std::function<bool(const float*, size_t)>& push, uint64_t& frames,
                    uint32_t& sourceRate, std::wstring& error) {
    auto decoder = OpenTrackDecoder(source, 48000, error);
    if (!decoder || !decoder->Rate()) {
        if (error.empty()) error = L"Couldn't decode this file.";
        return false;
    }
    sourceRate = decoder->Rate();
    const bool passthrough = sourceRate == 48000;
    Resampler resampler;
    if (!passthrough) resampler.Init(sourceRate, 48000);
    std::vector<float> input(4096 * 2), output;
    frames = 0;
    bool ok = true;
    for (bool last = false; ok && !last && !cancel;) {
        const size_t n = decoder->Read(input.data(), 4096);
        if (passthrough) {
            if (n) {
                frames += n;
                ok = push(input.data(), n);
            } else {
                if (decoder->Failed()) { error = L"The source audio is damaged."; return false; }
                last = true;
            }
        } else {
            output.clear();
            if (n) resampler.Push(input.data(), n, output);
            else {
                if (decoder->Failed()) { error = L"The source audio is damaged."; return false; }
                resampler.Flush(output);
                last = true;
            }
            const size_t got = output.size() / 2;
            frames += got;
            if (got) ok = push(output.data(), got);
        }
    }
    return ok && !cancel && frames;
}

bool EncodeLossyAudio(const std::wstring& source, unsigned kbps, bool mp3, const std::atomic<bool>& cancel,
                      const std::function<bool(const char*, size_t)>& send, uint64_t& frames, std::wstring& error,
                      unsigned lead, unsigned tail) {
    aac::Encoder encoder;
    if (!encoder.Open(kbps, mp3)) {
        error = L"The built-in audio encoder couldn't start with this bitrate.";
        return false;
    }
    uint32_t sourceRate = 0;
    bool ok = !lead || encoder.WriteSilence(lead, send, cancel);
    ok = ok && StreamFloat48k(source, cancel,
                              [&](const float* pcm, size_t n) { return encoder.WriteFloat(pcm, n, send, cancel); },
                              frames, sourceRate, error);
    ok = ok && (!tail || encoder.WriteSilence(tail, send, cancel)) && encoder.Finish(send, cancel);
    if (!ok && error.empty()) error = cancel ? L"Cancelled." : L"The audio encoder couldn't finish this file.";
    return ok;
}

bool EncodeM4a(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::string& metadata, uint64_t* outFrames) {
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }
    std::string buffer = Box("ftyp", std::string("M4A ") + Be(0, 4) + "M4A mp42isom") + Be(0, 4) + "mdat";
    const uint32_t mdatData = (uint32_t)buffer.size();
    uint64_t written = 0;
    bool ok = true;
    auto flush = [&] {
        ok = ok && WriteAll(f, buffer.data(), buffer.size(), written);
        buffer.clear();
        return ok;
    };
    // The encoder gives ADTS; each frame's header comes off and its size goes into the sample table.
    std::vector<uint32_t> sizes;
    std::string adts;
    size_t adtsAt = 0;
    const aac::Sender take = [&](const char* data, size_t n) {
        if (adtsAt && adtsAt == adts.size()) { adts.clear(); adtsAt = 0; }
        adts.append(data, n);
        while (adts.size() - adtsAt >= 7) {
            const uint8_t* p = (const uint8_t*)adts.data() + adtsAt;
            const size_t length = (size_t)(p[3] & 3) << 11 | (size_t)p[4] << 3 | p[5] >> 5, header = (p[1] & 1) ? 7 : 9;
            if (p[0] != 0xFF || (p[1] & 0xF6) != 0xF0 || length <= header) return ok = false;
            if (adts.size() - adtsAt < length) break;
            buffer.append(adts, adtsAt + header, length - header);
            sizes.push_back((uint32_t)(length - header));
            adtsAt += length;
        }
        if (adtsAt > 4096) { adts.erase(0, adtsAt); adtsAt = 0; }
        return buffer.size() < (1u << 20) || flush();
    };
    uint64_t frames = 0;
    ok = EncodeLossyAudio(source, kbps, false, cancel, take, frames, error) && ok && adtsAt == adts.size() && !sizes.empty() &&
         frames <= UINT32_MAX && sizes.size() <= UINT32_MAX / 1024 && flush();
    // The mdat runs from its header to the moov; its size is known only now.
    const uint64_t mdatSize = written - (mdatData - 8);
    if (ok) {
        buffer = Moov(sizes, frames, mdatData, kbps, metadata);
        ok = flush() && mdatSize < (1ull << 32) && WriteAt(f, mdatData - 8, Be(mdatSize, 4)) && FlushFileBuffers(f);
    }
    CloseHandle(f);
    if (ok && outFrames) *outFrames = frames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The AAC encoder failed on this file.";
    }
    return ok;
}

bool EncodeHeAacM4a(const std::wstring& source, const std::wstring& out, unsigned kbps, bool parametricStereo,
                    const std::atomic<bool>& cancel, std::wstring& error, const std::string& metadata,
                    uint64_t* outFrames) {
    cordinal::encode::HeAacEncoder encoder;
    if (!encoder.Open((int)kbps, parametricStereo)) {
        error = L"The built-in HE-AAC encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }
    std::string buffer = Box("ftyp", std::string("M4A ") + Be(0, 4) + "M4A mp42isom") + Be(0, 4) + "mdat";
    const uint32_t mdatData = (uint32_t)buffer.size();
    uint64_t written = 0;
    bool ok = true;
    auto flush = [&] {
        ok = ok && WriteAll(f, buffer.data(), buffer.size(), written);
        buffer.clear();
        return ok;
    };

    constexpr size_t kFrame = cordinal::encode::HeAacEncoder::kFrameSamples;
    std::vector<float> pending(kFrame * 2);
    size_t filled = 0;
    std::vector<uint32_t> sizes;
    std::vector<uint8_t> pkt;
    auto emitBlock = [&] {
        pkt.clear();
        if (!encoder.Encode(pending.data(), pkt) || pkt.empty()) return ok = false;
        buffer.append(reinterpret_cast<const char*>(pkt.data()), pkt.size());
        sizes.push_back((uint32_t)pkt.size());
        filled = 0;
        return buffer.size() < (1u << 20) || flush();
    };

    uint64_t frames = 0;
    uint32_t sourceRate = 0;
    ok = StreamFloat48k(
        source, cancel,
        [&](const float* pcm, size_t n) {
            for (size_t at = 0; at < n && !cancel;) {
                const size_t take = std::min(kFrame - filled, n - at);
                std::memcpy(pending.data() + filled * 2, pcm + at * 2, take * 2 * sizeof(float));
                filled += take;
                at += take;
                if (filled == kFrame && !emitBlock()) return false;
            }
            return !cancel;
        },
        frames, sourceRate, error);
    if (ok && filled) {
        std::fill(pending.begin() + filled * 2, pending.end(), 0.0f);
        ok = emitBlock();
    }
    if (ok) {
        std::vector<std::vector<uint8_t>> tail;
        ok = encoder.Flush(tail);
        for (const auto& t : tail) {
            if (!ok || cancel) { ok = false; break; }
            if (t.empty()) continue;
            buffer.append(reinterpret_cast<const char*>(t.data()), t.size());
            sizes.push_back((uint32_t)t.size());
            if (buffer.size() >= (1u << 20)) flush();
        }
    }
    ok = ok && !cancel && !sizes.empty() && frames <= UINT32_MAX && sizes.size() <= UINT32_MAX / kFrame && flush();
    const uint64_t mdatSize = written - (mdatData - 8);
    if (ok) {
        buffer = Moov(sizes, frames, mdatData, kbps, metadata, (uint32_t)kFrame, encoder.DelaySamples(),
                      encoder.AudioSpecificConfig());
        ok = flush() && mdatSize < (1ull << 32) && WriteAt(f, mdatData - 8, Be(mdatSize, 4)) && FlushFileBuffers(f);
    }
    CloseHandle(f);
    if (ok && outFrames) *outFrames = frames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The HE-AAC encoder failed on this file.";
    }
    return ok;
}

bool EncodeWebm(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                std::wstring& error, const std::string& tagsElement, const std::string& attachmentsElement,
                uint64_t* outFrames) {
    cordinal::encode::OpusEncoder encoder;
    if (!encoder.Open(2, (int)kbps)) {
        error = L"The built-in Opus encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    // Constant EBML v4 WebM header (36 B), Info with 8-byte Duration placeholder at end (45 B),
    // and stereo 48 kHz A_OPUS Tracks with CodecDelay = 2.5 ms (120 samples) & SeekPreRoll = 80 ms (81 B).
    static constexpr uint8_t kEbml[36] = {
        0x1A, 0x45, 0xDF, 0xA3, 0x9F,
        0x42, 0x86, 0x81, 0x01,  0x42, 0xF7, 0x81, 0x01,  0x42, 0xF2, 0x81, 0x04,  0x42, 0xF3, 0x81, 0x08,
        0x42, 0x82, 0x84, 'w', 'e', 'b', 'm',  0x42, 0x87, 0x81, 0x04,  0x42, 0x85, 0x81, 0x02,
    };
    static constexpr uint8_t kInfo[45] = {
        0x15, 0x49, 0xA9, 0x66, 0xA8,
        0x2A, 0xD7, 0xB1, 0x83, 0x0F, 0x42, 0x40,
        0x4D, 0x80, 0x88, 'c', 'o', 'r', 'd', 'i', 'n', 'a', 'l',
        0x57, 0x41, 0x88, 'c', 'o', 'r', 'd', 'i', 'n', 'a', 'l',
        0x44, 0x89, 0x88, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    static constexpr uint8_t kTracks[81] = {
        0x16, 0x54, 0xAE, 0x6B, 0xCC,  0xAE, 0xCA,
        0xD7, 0x81, 0x01,  0x73, 0xC5, 0x81, 0x01,  0x83, 0x81, 0x02,  0xB9, 0x81, 0x01,  0x88, 0x81, 0x01,
        0x86, 0x86, 'A', '_', 'O', 'P', 'U', 'S',
        0x63, 0xA2, 0x93, 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x78, 0x00, 0x80, 0xBB, 0x00, 0x00, 0, 0, 0,
        0x56, 0xAA, 0x83, 0x26, 0x25, 0xA0,  0x56, 0xBB, 0x84, 0x04, 0xC4, 0xB4, 0x00,
        0xE1, 0x8D,  0xB5, 0x88, 0x40, 0xE7, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00,  0x9F, 0x81, 0x02,
    };
    static constexpr uint8_t kSegHdr[12] = {0x18, 0x53, 0x80, 0x67, 0x01, 0, 0, 0, 0, 0, 0, 0};

    std::vector<std::pair<uint32_t, uint64_t>> seeks{{0x1549A966, 0}, {0x1654AE6B, 0}};
    if (!tagsElement.empty()) seeks.push_back({0x1254C367, 0});
    if (!attachmentsElement.empty()) seeks.push_back({0x1941A469, 0});
    seeks.push_back({0x1C53BB6B, 0});
    const std::string seekHeadPlaceholder = ebml::SeekHead(seeks);
    constexpr uint64_t segSizeOffset = sizeof(kEbml) + 4;
    constexpr uint64_t segFirst = sizeof(kEbml) + sizeof(kSegHdr);
    const uint64_t infoRel = seekHeadPlaceholder.size();
    const uint64_t tracksRel = infoRel + sizeof(kInfo);
    const uint64_t tagsRel = tracksRel + sizeof(kTracks);
    const uint64_t attachRel = tagsRel + tagsElement.size();
    const uint64_t durationFileOffset = segFirst + infoRel + (sizeof(kInfo) - 8);

    struct WebmMuxer {
        HANDLE f;
        cordinal::encode::OpusEncoder& encoder;
        uint64_t segFirst, written = 0, clusterStartMs = 0, pendingTimeMs = 0, totalPackets = 0;
        unsigned clusterPackets = 0;
        bool hasPending = false;
        std::string clusterBody, scratch, tmp;
        std::vector<std::pair<uint64_t, uint64_t>> cues;
        std::vector<uint8_t> pendingPacket, packetBuf;
        float left[cordinal::encode::OpusEncoder::kFrameSamples]{};
        float right[cordinal::encode::OpusEncoder::kFrameSamples]{};
        size_t used = 0;

        bool Write(const void* data, size_t size) { return WriteAll(f, data, size, written); }
        bool Write(std::string_view s) { return s.empty() || WriteAll(f, s.data(), s.size(), written); }
        bool FlushCluster() {
            if (!clusterPackets) return true;
            cues.push_back({clusterStartMs, written - segFirst});
            scratch.clear();
            ebml::UInt(scratch, 0xE7, clusterStartMs);
            scratch += clusterBody;
            tmp.clear();
            ebml::Elem(tmp, 0x1F43B675, scratch);
            clusterBody.clear();
            clusterPackets = 0;
            return Write(tmp);
        }
        bool AppendBlock(const std::vector<uint8_t>& pkt, uint64_t timeMs, int64_t discardNs) {
            if (clusterPackets == 250 && !FlushCluster()) return false;
            if (!clusterPackets) clusterStartMs = timeMs;
            const int16_t relMs = (int16_t)(timeMs - clusterStartMs);
            const char hdr[4] = {'\x81', (char)((relMs >> 8) & 0xFF), (char)(relMs & 0xFF), discardNs > 0 ? '\x00' : '\x80'};
            scratch.assign(hdr, 4);
            scratch.append((const char*)pkt.data(), pkt.size());
            if (discardNs > 0) {
                tmp.clear();
                ebml::Elem(tmp, 0xA1, scratch);
                ebml::Signed(tmp, 0x75A2, discardNs);
                ebml::Elem(clusterBody, 0xA0, tmp);
            } else {
                ebml::Elem(clusterBody, 0xA3, scratch);
            }
            ++clusterPackets;
            return true;
        }
        bool EmitFrame() {
            const float* chPtrs[2]{left, right};
            if (!encoder.Encode(chPtrs, packetBuf)) return false;
            if (hasPending && !AppendBlock(pendingPacket, pendingTimeMs, 0)) return false;
            pendingPacket.swap(packetBuf);
            pendingTimeMs = totalPackets * 20;
            hasPending = true;
            ++totalPackets;
            used = 0;
            return true;
        }
    };

    WebmMuxer mux{f, encoder, segFirst};
    mux.clusterBody.reserve(128 * 1024);
    bool ok = mux.Write(kEbml, sizeof(kEbml)) && mux.Write(kSegHdr, sizeof(kSegHdr)) &&
              mux.Write(seekHeadPlaceholder) && mux.Write(kInfo, sizeof(kInfo)) &&
              mux.Write(kTracks, sizeof(kTracks)) && mux.Write(tagsElement) && mux.Write(attachmentsElement);

    constexpr size_t kFrame = cordinal::encode::OpusEncoder::kFrameSamples;
    uint64_t realFrames = 0;
    uint32_t sourceRate = 0;
    ok = ok && StreamFloat48k(source, cancel, [&](const float* data, size_t count) -> bool {
        for (size_t at = 0; at < count && !cancel;) {
            const size_t n = (kFrame - mux.used) < (count - at) ? (kFrame - mux.used) : (count - at);
            const float* src = data + at * 2;
            for (size_t i = 0; i < n; ++i) {
                mux.left[mux.used + i] = src[i * 2];
                mux.right[mux.used + i] = src[i * 2 + 1];
            }
            mux.used += n;
            at += n;
            if (mux.used == kFrame && !mux.EmitFrame()) return false;
        }
        return !cancel;
    }, realFrames, sourceRate, error);

    // Flush the encoder's 120-sample overlap delay and zero-pad the final 20 ms frame.
    if (ok) {
        const uint64_t expectedCoded = realFrames + cordinal::encode::OpusEncoder::kEncoderDelay;
        const size_t pad = (size_t)((kFrame - (expectedCoded % kFrame)) % kFrame);
        size_t tail = cordinal::encode::OpusEncoder::kEncoderDelay + pad;
        while (tail && ok && !cancel) {
            const size_t n = (kFrame - mux.used) < tail ? (kFrame - mux.used) : tail;
            memset(mux.left + mux.used, 0, n * sizeof(float));
            memset(mux.right + mux.used, 0, n * sizeof(float));
            mux.used += n;
            tail -= n;
            if (mux.used == kFrame) ok = mux.EmitFrame();
        }
        if (ok && mux.hasPending) {
            const int64_t discardNs = pad ? (int64_t)std::llround((double)pad * 1000000000.0 / 48000.0) : 0;
            ok = mux.AppendBlock(mux.pendingPacket, mux.pendingTimeMs, discardNs) && mux.FlushCluster();
        }
    }

    if (ok) {
        const uint64_t cuesRel = mux.written - segFirst;
        mux.clusterBody.clear();
        for (const auto& [timeMs, clusterRel] : mux.cues) {
            mux.tmp.clear();
            ebml::UInt(mux.tmp, 0xF7, 1);
            ebml::UInt(mux.tmp, 0xF1, clusterRel);
            mux.scratch.clear();
            ebml::UInt(mux.scratch, 0xB3, timeMs);
            ebml::Elem(mux.scratch, 0xB7, mux.tmp);
            ebml::Elem(mux.clusterBody, 0xBB, mux.scratch);
        }
        mux.tmp.clear();
        ebml::Elem(mux.tmp, 0x1C53BB6B, mux.clusterBody);
        ok = mux.Write(mux.tmp);

        if (ok) {
            size_t si = 0;
            seeks[si++].second = infoRel;
            seeks[si++].second = tracksRel;
            if (!tagsElement.empty()) seeks[si++].second = tagsRel;
            if (!attachmentsElement.empty()) seeks[si++].second = attachRel;
            seeks[si++].second = cuesRel;
            const std::string finalSeekHead = ebml::SeekHead(seeks);

            mux.scratch.clear();
            ebml::PutSize(mux.scratch, mux.written - segFirst, 8);
            const double durationMs = (double)realFrames * 1000.0 / 48000.0;
            uint64_t durBits = 0;
            memcpy(&durBits, &durationMs, 8);

            ok = finalSeekHead.size() == seekHeadPlaceholder.size() &&
                 WriteAt(f, segSizeOffset, mux.scratch) &&
                 WriteAt(f, segFirst, finalSeekHead) &&
                 WriteAt(f, durationFileOffset, Be(durBits, 8)) &&
                 FlushFileBuffers(f);
        }
    }

    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The WebM/Opus encoder failed on this file.";
    }
    return ok;
}

namespace ogg {

Writer::Writer(uint32_t serial, std::function<bool(const void*, size_t)> write, unsigned maxPacketsPerPage)
    : serial_(serial), maxPackets_(std::max(1u, maxPacketsPerPage)), write_(std::move(write)) {}

bool Writer::EmitPage(uint8_t flags, uint64_t granule, const std::vector<uint8_t>& lacing, const char* body, size_t bodySize) {
    const size_t headerSize = 27 + lacing.size();
    pageBuf_.resize(headerSize + bodySize);
    auto* p = reinterpret_cast<uint8_t*>(pageBuf_.data());
    memcpy(p, "OggS", 4);
    p[4] = 0;  // stream structure version
    p[5] = flags;
    for (int i = 0; i < 8; ++i) p[6 + i] = (uint8_t)((granule >> (i * 8)) & 0xFF);
    for (int i = 0; i < 4; ++i) p[14 + i] = (uint8_t)((serial_ >> (i * 8)) & 0xFF);
    const uint32_t seq = seq_++;
    for (int i = 0; i < 4; ++i) p[18 + i] = (uint8_t)((seq >> (i * 8)) & 0xFF);
    p[22] = p[23] = p[24] = p[25] = 0;
    p[26] = (uint8_t)lacing.size();
    if (!lacing.empty()) memcpy(p + 27, lacing.data(), lacing.size());
    if (bodySize) memcpy(p + headerSize, body, bodySize);
    const uint32_t crc = nativeaudio::OggCrc(p, pageBuf_.size());
    for (int i = 0; i < 4; ++i) p[22 + i] = (uint8_t)((crc >> (i * 8)) & 0xFF);
    return write_(pageBuf_.data(), pageBuf_.size());
}

bool Writer::Flush(bool eos) {
    if (!packets_) return true;
    const bool ok = EmitPage(eos ? 0x04 : 0x00, granule_, lacing_, body_.data(), body_.size());
    lacing_.clear();
    body_.clear();
    packets_ = 0;
    return ok;
}

bool Writer::Packet(std::string_view data, uint64_t granule, bool bos, bool flushAfter, bool eos) {
    const size_t segsNeeded = data.size() / 255 + 1;
    if (!bos && segsNeeded <= 255) {
        if (packets_ && (lacing_.size() + segsNeeded > 255 || packets_ >= maxPackets_)) {
            if (!Flush(false)) return false;
        }
        size_t rem = data.size();
        while (rem >= 255) {
            lacing_.push_back(255);
            rem -= 255;
        }
        lacing_.push_back((uint8_t)rem);
        body_.append(data.data(), data.size());
        granule_ = granule;
        ++packets_;
        if (flushAfter || eos) return Flush(eos);
        return true;
    }
    if (packets_ && !Flush(false)) return false;
    size_t offset = 0;
    bool cont = false;
    bool done = false;
    while (!done) {
        std::vector<uint8_t> segs;
        size_t chunk = 0;
        while (segs.size() < 255) {
            const size_t rem = data.size() - offset - chunk;
            if (rem >= 255) {
                segs.push_back(255);
                chunk += 255;
            } else {
                segs.push_back((uint8_t)rem);
                chunk += rem;
                done = true;
                break;
            }
        }
        const uint8_t flags = (uint8_t)((cont ? 0x01 : 0x00) | (!cont && bos ? 0x02 : 0x00) | (done && eos ? 0x04 : 0x00));
        if (!EmitPage(flags, done ? granule : UINT64_MAX, segs, data.data() + offset, chunk)) return false;
        offset += chunk;
        cont = true;
    }
    return true;
}

}  // namespace ogg

bool EncodeOggOpus(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                   std::wstring& error, const std::vector<std::string>& comments, uint64_t* outFrames) {
    cordinal::encode::OpusEncoder encoder;
    if (!encoder.Open(2, (int)kbps)) {
        error = L"The built-in Opus encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    uint64_t written = 0;
    ogg::Writer oggWriter(0x434F5244u, [&](const void* data, size_t size) { return WriteAll(f, data, size, written); }, 50);

    auto putLe32 = [](std::string& s, uint32_t v) {
        for (int i = 0; i < 4; ++i) s.push_back((char)((v >> (i * 8)) & 0xFF));
    };

    bool headersWritten = false;
    uint32_t sourceRate = 0;
    auto writeHeaders = [&]() -> bool {
        if (headersWritten) return true;
        headersWritten = true;
        std::string head("OpusHead", 8);
        head.push_back(1);  // version
        head.push_back(2);  // stereo
        head.push_back((char)(cordinal::encode::OpusEncoder::kEncoderDelay & 0xFF));
        head.push_back((char)((cordinal::encode::OpusEncoder::kEncoderDelay >> 8) & 0xFF));
        putLe32(head, sourceRate ? sourceRate : 48000u);
        head.append(3, '\0');  // output gain (0) + channel mapping family (0)
        if (!oggWriter.Packet(head, 0, true, true)) return false;

        std::string tags("OpusTags", 8);
        putLe32(tags, 8);
        tags += "cordinal";
        putLe32(tags, (uint32_t)comments.size());
        for (const auto& c : comments) {
            putLe32(tags, (uint32_t)c.size());
            tags += c;
        }
        return oggWriter.Packet(tags, 0, false, true);
    };

    constexpr size_t kFrame = cordinal::encode::OpusEncoder::kFrameSamples;
    float left[kFrame]{}, right[kFrame]{};
    size_t used = 0;
    std::vector<uint8_t> pendingPacket, packetBuf;
    bool hasPending = false;
    uint64_t totalPackets = 0;

    auto emitFrame = [&]() -> bool {
        if (!writeHeaders()) return false;
        const float* chPtrs[2]{left, right};
        if (!encoder.Encode(chPtrs, packetBuf)) return false;
        if (hasPending) {
            const uint64_t granule = totalPackets * kFrame;
            if (!oggWriter.Packet({reinterpret_cast<const char*>(pendingPacket.data()), pendingPacket.size()},
                                  granule, false, false, false))
                return false;
        }
        pendingPacket.swap(packetBuf);
        hasPending = true;
        ++totalPackets;
        used = 0;
        return true;
    };

    uint64_t realFrames = 0;
    bool ok = StreamFloat48k(source, cancel, [&](const float* data, size_t count) -> bool {
        for (size_t at = 0; at < count && !cancel;) {
            const size_t n = std::min(kFrame - used, count - at);
            const float* src = data + at * 2;
            for (size_t i = 0; i < n; ++i) {
                left[used + i] = src[i * 2];
                right[used + i] = src[i * 2 + 1];
            }
            used += n;
            at += n;
            if (used == kFrame && !emitFrame()) return false;
        }
        return !cancel;
    }, realFrames, sourceRate, error);

    if (ok) {
        const uint64_t expectedCoded = realFrames + cordinal::encode::OpusEncoder::kEncoderDelay;
        const size_t pad = (size_t)((kFrame - (expectedCoded % kFrame)) % kFrame);
        size_t tail = cordinal::encode::OpusEncoder::kEncoderDelay + pad;
        while (tail && ok && !cancel) {
            const size_t n = std::min(kFrame - used, tail);
            memset(left + used, 0, n * sizeof(float));
            memset(right + used, 0, n * sizeof(float));
            used += n;
            tail -= n;
            if (used == kFrame) ok = emitFrame();
        }
        if (ok && hasPending) {
            ok = oggWriter.Packet({reinterpret_cast<const char*>(pendingPacket.data()), pendingPacket.size()},
                                  expectedCoded, false, true, true) &&
                 FlushFileBuffers(f);
        }
    }

    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The Ogg Opus encoder failed on this file.";
    }
    return ok;
}

bool EncodeOggVorbis(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                     std::wstring& error, const std::vector<std::string>& comments, uint64_t* outFrames) {
    cordinal::encode::VorbisEncoder encoder;
    if (!encoder.Open(kbps)) {
        error = L"The built-in Vorbis encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    uint64_t written = 0;
    ogg::Writer oggWriter(0x564F5242u, [&](const void* data, size_t size) { return WriteAll(f, data, size, written); }, 32);

    // Vorbis I Ogg mapping: Ident on BOS page (flushed), Comment + Setup on following pages (flushed on boundary).
    bool ok = oggWriter.Packet(encoder.IdentHeader(), 0, true, true) &&
              oggWriter.Packet(encoder.CommentHeader(comments), 0, false, false) &&
              oggWriter.Packet(encoder.SetupHeader(), 0, false, true);

    constexpr size_t kHop = cordinal::encode::VorbisEncoder::kHopSamples;  // 1024
    constexpr size_t kWin = cordinal::encode::VorbisEncoder::kLongBlock;   // 2048
    float winL[kWin]{}, winR[kWin]{};
    // First half of packet 0 is 1024 zeros so packet 1 emits sample 0 with zero lag.
    size_t used = kHop;
    std::string pendingPkt, pktBuf;
    bool hasPending = false;
    uint64_t pendingGranule = 0;
    uint64_t producedBlocks = 0;

    auto emitWindow = [&]() -> bool {
        if (!encoder.EncodeWindow(winL, winR, pktBuf)) return false;
        if (hasPending && !oggWriter.Packet(pendingPkt, pendingGranule, false, false, false)) return false;
        pendingPkt.swap(pktBuf);
        pendingGranule = producedBlocks * kHop;  // packet 0 -> 0, packet 1 -> 1024, ...
        hasPending = true;
        ++producedBlocks;
        // Slide second half into first half for the next overlapping window.
        memcpy(winL, winL + kHop, kHop * sizeof(float));
        memcpy(winR, winR + kHop, kHop * sizeof(float));
        used = kHop;
        return true;
    };

    uint64_t realFrames = 0;
    uint32_t sourceRate = 0;
    ok = ok && StreamFloat48k(source, cancel, [&](const float* data, size_t count) -> bool {
        for (size_t at = 0; at < count && !cancel;) {
            const size_t n = std::min(kWin - used, count - at);
            const float* src = data + at * 2;
            for (size_t i = 0; i < n; ++i) {
                winL[used + i] = src[i * 2];
                winR[used + i] = src[i * 2 + 1];
            }
            used += n;
            at += n;
            if (used == kWin && !emitWindow()) return false;
        }
        return !cancel;
    }, realFrames, sourceRate, error);

    if (ok) {
        // Flush any partial hop in the second half, plus one final zero-padded overlap window
        // so all `realFrames` samples are reconstructed cleanly.
        if (used > kHop) {
            memset(winL + used, 0, (kWin - used) * sizeof(float));
            memset(winR + used, 0, (kWin - used) * sizeof(float));
            ok = emitWindow();
        }
        // One more window with zeros in the second half emits the final overlap block!
        if (ok) {
            memset(winL + kHop, 0, kHop * sizeof(float));
            memset(winR + kHop, 0, kHop * sizeof(float));
            ok = emitWindow();
        }
        if (ok && hasPending) {
            ok = oggWriter.Packet(pendingPkt, realFrames, false, true, true) && FlushFileBuffers(f);
        }
    }

    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The Ogg Vorbis encoder failed on this file.";
    }
    return ok;
}

bool EncodeAc3(const std::wstring& source, const std::wstring& out, unsigned kbps, bool enhanced,
               const std::atomic<bool>& cancel, std::wstring& error, const std::string& id3Tag,
               uint64_t* outFrames) {
    cordinal::encode::Ac3Encoder encoder;
    if (!encoder.Open((int)kbps, enhanced)) {
        error = L"The built-in AC-3 encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    uint64_t written = 0;
    bool ok = id3Tag.empty() || WriteAll(f, id3Tag.data(), id3Tag.size(), written);

    constexpr size_t kFrame = cordinal::encode::Ac3Encoder::kFrameSamples;
    std::vector<float> pending(kFrame * 2);
    size_t filled = 0;
    std::vector<uint8_t> pkt;
    std::string buffer;
    buffer.reserve(1u << 16);
    auto flushBuf = [&] {
        if (buffer.empty()) return ok;
        ok = ok && WriteAll(f, buffer.data(), buffer.size(), written);
        buffer.clear();
        return ok;
    };
    auto emitBlock = [&] {
        pkt.clear();
        if (!encoder.Encode(pending.data(), pkt) || pkt.empty()) return ok = false;
        buffer.append(reinterpret_cast<const char*>(pkt.data()), pkt.size());
        filled = 0;
        return buffer.size() < (1u << 16) || flushBuf();
    };

    uint64_t realFrames = 0;
    uint32_t sourceRate = 0;
    ok = ok && StreamFloat48k(
        source, cancel,
        [&](const float* pcm, size_t n) {
            for (size_t at = 0; at < n && !cancel;) {
                const size_t take = std::min(kFrame - filled, n - at);
                std::memcpy(pending.data() + filled * 2, pcm + at * 2, take * 2 * sizeof(float));
                filled += take;
                at += take;
                if (filled == kFrame && !emitBlock()) return false;
            }
            return !cancel;
        },
        realFrames, sourceRate, error);

    if (ok) {
        const size_t tailPad = filled ? (kFrame - filled) : 0;
        if (filled) {
            std::fill(pending.begin() + filled * 2, pending.end(), 0.0f);
            ok = emitBlock();
        }
        // Only emit an extra flush frame if the final partial block didn't already contain
        // at least 256 samples of zero padding for the MDCT overlap tail.
        if (ok && tailPad < (size_t)cordinal::encode::Ac3Encoder::kDelaySamples) {
            pkt.clear();
            ok = encoder.Flush(pkt);
            if (ok && !pkt.empty()) buffer.append(reinterpret_cast<const char*>(pkt.data()), pkt.size());
        }
        ok = ok && flushBuf() && FlushFileBuffers(f);
    }
    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The AC-3 encoder failed on this file.";
    }
    return ok;
}

bool EncodeWma(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::vector<std::string>& asfMetaObjects, uint64_t* outFrames) {
    cordinal::encode::WmaEncoder encoder;
    if (!encoder.Open((int)kbps)) {
        error = L"The built-in WMA encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    auto putLe = [](std::string& dst, uint64_t v, int n) {
        for (int i = 0; i < n; ++i, v >>= 8) dst.push_back((char)(v & 0xFF));
    };
    auto asfObj = [&](const char guid[16], std::string_view body) {
        std::string obj;
        obj.reserve(24 + body.size());
        obj.append(guid, 16);
        putLe(obj, 24 + body.size(), 8);
        obj.append(body.data(), body.size());
        return obj;
    };

    static constexpr char kAsfHeader[] = "\x30\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C";
    static constexpr char kAsfFileProps[] = "\xA1\xDC\xAB\x8C\x47\xA9\xCF\x11\x8E\xE4\x00\xC0\x0C\x20\x53\x65";
    static constexpr char kAsfStreamProps[] = "\x91\x07\xDC\xB7\xB7\xA9\xCF\x11\x8E\xE6\x00\xC0\x0C\x20\x53\x65";
    static constexpr char kAsfAudio[] = "\x40\x9E\x69\xF8\x4D\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B";
    static constexpr char kAsfNoEc[] = "\x00\x57\xFB\x20\x55\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B";
    static constexpr char kAsfData[] = "\x36\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C";
    static constexpr char kFileId[] = "\x43\x4F\x52\x44\x57\x4D\x41\x32\x91\x4B\xA3\x5C\x7E\x10\x29\x01";

    const uint16_t blockAlign = encoder.BlockAlign();
    const uint32_t avgBytes = encoder.AvgBytesPerSec();
    const uint32_t packetSize = 26u + blockAlign;
    constexpr uint64_t kPrerollMs = 1000;

    auto buildFileProps = [&](uint64_t fileSize, uint64_t packetCount, uint64_t realFrames) {
        const uint64_t sendDur = (uint64_t)std::llround((double)realFrames * 1e7 / 48000.0);
        const uint64_t playDur = sendDur + kPrerollMs * 10000ull;
        std::string b;
        b.reserve(80);
        b.append(kFileId, 16);
        putLe(b, fileSize, 8);
        putLe(b, 0, 8);            // creation date
        putLe(b, packetCount, 8);  // data packets count
        putLe(b, playDur, 8);      // play duration (100ns)
        putLe(b, sendDur, 8);      // send duration (100ns)
        putLe(b, kPrerollMs, 8);   // preroll (ms)
        putLe(b, 2, 4);            // flags: seekable
        putLe(b, packetSize, 4);   // min packet size
        putLe(b, packetSize, 4);   // max packet size
        putLe(b, avgBytes * 8, 4); // max bitrate
        return asfObj(kAsfFileProps, b);
    };

    std::string wavex;
    putLe(wavex, 0x0161, 2);       // WMA v2
    putLe(wavex, 2, 2);            // channels
    putLe(wavex, 48000, 4);        // sample rate
    putLe(wavex, avgBytes, 4);     // avg bytes/sec
    putLe(wavex, blockAlign, 2);   // block align
    putLe(wavex, 16, 2);           // bits per sample
    putLe(wavex, 10, 2);           // cbSize = 10
    putLe(wavex, 2048, 4);         // samples per block
    putLe(wavex, 1, 2);            // encode options: VLC exponents, no bit reservoir, fixed block
    putLe(wavex, blockAlign, 4);   // super block align

    std::string streamBody;
    streamBody.reserve(54 + wavex.size());
    streamBody.append(kAsfAudio, 16);
    streamBody.append(kAsfNoEc, 16);
    putLe(streamBody, 0, 8);       // time offset
    putLe(streamBody, wavex.size(), 4);
    putLe(streamBody, 0, 4);       // error correction data length
    putLe(streamBody, 1, 2);       // stream number 1
    putLe(streamBody, 0, 4);       // reserved
    streamBody += wavex;
    const std::string streamObj = asfObj(kAsfStreamProps, streamBody);

    std::string headerChildren = buildFileProps(0, 0, 0) + streamObj;
    uint32_t headerCount = 2;
    for (const auto& obj : asfMetaObjects) {
        if (!obj.empty()) {
            headerChildren += obj;
            ++headerCount;
        }
    }
    const uint64_t headerSize = 30 + headerChildren.size();
    std::string headerObj;
    headerObj.reserve((size_t)headerSize);
    headerObj.append(kAsfHeader, 16);
    putLe(headerObj, headerSize, 8);
    putLe(headerObj, headerCount, 4);
    headerObj.push_back(1);
    headerObj.push_back(2);
    headerObj += headerChildren;

    const uint64_t dataObjOffset = headerObj.size();
    std::string dataHeader;
    dataHeader.reserve(50);
    dataHeader.append(kAsfData, 16);
    putLe(dataHeader, 50, 8);      // patched at finish
    dataHeader.append(kFileId, 16);
    putLe(dataHeader, 0, 8);       // total data packets, patched at finish
    dataHeader.push_back(1);
    dataHeader.push_back(1);

    uint64_t written = 0;
    bool ok = WriteAll(f, headerObj.data(), headerObj.size(), written) &&
              WriteAll(f, dataHeader.data(), dataHeader.size(), written);

    std::string pktBuf;
    pktBuf.reserve(1u << 16);
    uint64_t packetCount = 0;
    auto flushBuf = [&] {
        if (pktBuf.empty()) return ok;
        ok = ok && WriteAll(f, pktBuf.data(), pktBuf.size(), written);
        pktBuf.clear();
        return ok;
    };
    auto writeAsfPacket = [&](const std::vector<uint8_t>& frameBytes) -> bool {
        if (frameBytes.size() != blockAlign) return ok = false;
        const uint32_t sendMs = (uint32_t)((packetCount * 2048ull * 1000ull) / 48000ull);
        const uint32_t presMs = sendMs + (uint32_t)kPrerollMs;
        // 26-byte single-payload ASF data packet header (matches audio_asf.cpp & FFmpeg).
        pktBuf.push_back(static_cast<char>(0x82u));  // error correction: 2 bytes opaque
        pktBuf.push_back(0);
        pktBuf.push_back(0);
        pktBuf.push_back(0x00);                 // length type flags: single payload, fixed maxPacket
        pktBuf.push_back(0x5D);                 // property flags: sid=1B, obj=1B, off=4B, rep=1B
        putLe(pktBuf, sendMs, 4);
        putLe(pktBuf, 43, 2);                   // packet duration (~42.67 ms)
        pktBuf.push_back(static_cast<char>(0x81u));  // stream 1 | keyframe
        pktBuf.push_back((char)(packetCount & 0xFF));
        putLe(pktBuf, 0, 4);                    // offset into media object
        pktBuf.push_back(8);                    // replicated data length = 8
        putLe(pktBuf, blockAlign, 4);           // media object size
        putLe(pktBuf, presMs, 4);               // presentation time
        pktBuf.append(reinterpret_cast<const char*>(frameBytes.data()), frameBytes.size());
        ++packetCount;
        return pktBuf.size() < (1u << 16) || flushBuf();
    };

    // Emit 1 priming silence frame so WmaDecoder's 2-frame startup skip lands on sample 0.
    std::vector<uint8_t> wmaFrame;
    if (ok) ok = encoder.EncodePriming(wmaFrame) && writeAsfPacket(wmaFrame);

    constexpr size_t kFrame = cordinal::encode::WmaEncoder::kFrameSamples;
    std::vector<float> pending(kFrame * 2);
    size_t filled = 0;
    uint64_t realFrames = 0;
    uint32_t sourceRate = 0;
    auto emitBlock = [&] {
        wmaFrame.clear();
        if (!encoder.Encode(pending.data(), wmaFrame) || !writeAsfPacket(wmaFrame)) return ok = false;
        filled = 0;
        return true;
    };

    ok = ok && StreamFloat48k(
        source, cancel,
        [&](const float* pcm, size_t n) {
            for (size_t at = 0; at < n && !cancel;) {
                const size_t take = std::min(kFrame - filled, n - at);
                std::memcpy(pending.data() + filled * 2, pcm + at * 2, take * 2 * sizeof(float));
                filled += take;
                at += take;
                if (filled == kFrame && !emitBlock()) return false;
            }
            return !cancel;
        },
        realFrames, sourceRate, error);

    if (ok) {
        if (filled) {
            std::fill(pending.begin() + filled * 2, pending.end(), 0.0f);
            ok = emitBlock();
        }
        if (ok) {
            wmaFrame.clear();
            ok = encoder.Flush(wmaFrame);
            if (ok && !wmaFrame.empty()) ok = writeAsfPacket(wmaFrame);
        }
        ok = ok && flushBuf();
        if (ok) {
            // Patch File Properties Object (at offset 30) and Data Object header (at dataObjOffset).
            const std::string patchedFp = buildFileProps(written, packetCount, realFrames);
            const uint64_t dataObjSize = written - dataObjOffset;
            std::string patchedData;
            patchedData.reserve(50);
            patchedData.append(kAsfData, 16);
            putLe(patchedData, dataObjSize, 8);
            patchedData.append(kFileId, 16);
            putLe(patchedData, packetCount, 8);
            patchedData.push_back(1);
            patchedData.push_back(1);
            ok = WriteAt(f, 30, patchedFp) && WriteAt(f, dataObjOffset, patchedData) && FlushFileBuffers(f);
        }
    }
    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The WMA encoder failed on this file.";
    }
    return ok;
}

bool EncodeMpc(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::string& apeTag, uint64_t* outFrames) {
    cordinal::encode::MpcEncoder encoder;
    if (!encoder.Open((int)kbps)) {
        error = L"The built-in Musepack encoder couldn't start with this bitrate.";
        return false;
    }
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Couldn't create the encoded file. Check free space and folder permissions.";
        return false;
    }

    // Reserve a fixed-width SH slot by writing AP packets to memory? No — SH varint length
    // varies by sample count, so buffer the compact SV8 AP packets (~20 KB/s) or write SH after
    // encoding into a contiguous stream. Since SH is tiny (~16 B) and total samples isn't known
    // until decoding completes for lossy/resampled sources, collect AP packets cleanly and write
    // MPCK + SH + AP... + SE + APEv2 in one sequential pass.
    constexpr size_t kFrame = cordinal::encode::MpcEncoder::kFrameSamples;
    std::vector<float> pending(kFrame * 2);
    size_t filled = 0;
    std::string apStream;
    std::string pkt;
    uint64_t encodedMpcFrames = 0;

    auto emitFrame = [&] {
        pkt.clear();
        if (!encoder.EncodeFrame(pending.data(), pkt)) return false;
        if (!pkt.empty()) apStream += pkt;
        ++encodedMpcFrames;
        filled = 0;
        return true;
    };

    uint64_t realFrames = 0;
    uint32_t sourceRate = 0;
    bool ok = StreamFloat48k(
        source, cancel,
        [&](const float* pcm, size_t n) {
            for (size_t at = 0; at < n && !cancel;) {
                const size_t take = std::min(kFrame - filled, n - at);
                std::memcpy(pending.data() + filled * 2, pcm + at * 2, take * 2 * sizeof(float));
                filled += take;
                at += take;
                if (filled == kFrame && !emitFrame()) return false;
            }
            return !cancel;
        },
        realFrames, sourceRate, error);

    if (ok) {
        // Flush partial final block plus enough silence frames to cover the 481-sample polyphase delay.
        const uint64_t needFrames = (realFrames + cordinal::encode::MpcEncoder::kDelaySamples + kFrame - 1) / kFrame;
        if (filled) {
            std::fill(pending.begin() + filled * 2, pending.end(), 0.0f);
            ok = emitFrame();
        }
        if (ok && encodedMpcFrames < needFrames) {
            std::fill(pending.begin(), pending.end(), 0.0f);
            while (ok && encodedMpcFrames < needFrames) ok = emitFrame();
        }
        if (ok) {
            pkt.clear();
            ok = encoder.FinishPacket(pkt);
            if (ok && !pkt.empty()) apStream += pkt;
        }
        if (ok) {
            uint64_t written = 0;
            const std::string sh = encoder.StreamHeaderPacket(realFrames);
            const std::string se = cordinal::encode::MpcEncoder::StreamEndPacket();
            ok = WriteAll(f, "MPCK", 4, written) &&
                 WriteAll(f, sh.data(), sh.size(), written) &&
                 WriteAll(f, apStream.data(), apStream.size(), written) &&
                 WriteAll(f, se.data(), se.size(), written) &&
                 (apeTag.empty() || WriteAll(f, apeTag.data(), apeTag.size(), written)) &&
                 FlushFileBuffers(f);
        }
    }
    CloseHandle(f);
    if (ok && outFrames) *outFrames = realFrames;
    if (!ok) {
        DeleteFileW(out.c_str());
        if (error.empty()) error = cancel ? L"Cancelled." : L"The Musepack encoder failed on this file.";
    }
    return ok;
}
