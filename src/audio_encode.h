// Native MP3/AAC/Opus encoding and M4A/WebM/Ogg muxing. Each caller owns its output or sibling temporary file.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Compact append-in-place MP4/ISOBMFF box builder shared by EncodeM4a, EncodeHeAacM4a and ExportAlac.
namespace mp4box {
struct Writer {
    std::string out;
    size_t Begin(const char type[4]);
    size_t BeginFull(const char type[4], uint32_t versionFlags);
    void End(size_t mark);
    void Be(uint64_t v, int bytes);
    void Zeros(size_t count);
    void Bytes(const void* data, size_t size);
    void Str(std::string_view s) { out.append(s.data(), s.size()); }
    void Matrix();
};
}  // namespace mp4box

// Compact append-in-place EBML/WebM element builders shared by EncodeWebm, cord_export and tagwriter_matroska.
namespace ebml {
void PutId(std::string& out, uint32_t id);
void PutSize(std::string& out, uint64_t size, int fixedWidth = 0);
void Elem(std::string& out, uint32_t id, std::string_view body);
void UInt(std::string& out, uint32_t id, uint64_t value, int minBytes = 1);
void Signed(std::string& out, uint32_t id, int64_t value);
void SimpleTag(std::string& out, std::string_view key, std::string_view value);
void CoverAttachment(std::string& out, std::string_view image, uint64_t uid);
std::string SeekHead(const std::vector<std::pair<uint32_t, uint64_t>>& entries);
}  // namespace ebml

// RFC 3533 Ogg page writer shared by Ogg Opus and Ogg Vorbis muxers.
namespace ogg {
class Writer {
public:
    Writer(uint32_t serial, std::function<bool(const void*, size_t)> write, unsigned maxPacketsPerPage = 50);
    // Writes one logical packet. When `flushAfter` is true (BOS, header pages, or EOS), flushes the
    // page immediately after the packet ends.
    bool Packet(std::string_view data, uint64_t granule, bool bos, bool flushAfter, bool eos = false);
    bool Flush(bool eos = false);

private:
    bool EmitPage(uint8_t flags, uint64_t granule, const std::vector<uint8_t>& lacing, const char* body, size_t bodySize);

    uint32_t serial_ = 0;
    uint32_t seq_ = 0;
    unsigned maxPackets_ = 50;
    std::function<bool(const void*, size_t)> write_;
    std::vector<uint8_t> lacing_;
    std::string body_;
    std::string pageBuf_;
    uint64_t granule_ = 0;
    unsigned packets_ = 0;
};
}  // namespace ogg

// Produces a complete gapless M4A (AAC-LC), with optional prebuilt ilst items. Failed writes remove `out`.
bool EncodeM4a(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::string& metadata = {}, uint64_t* outFrames = nullptr);
// Produces a complete gapless HE-AAC v1 (SBR) or HE-AAC v2 (SBR + PS) M4A at 48 kHz stereo.
bool EncodeHeAacM4a(const std::wstring& source, const std::wstring& out, unsigned kbps, bool parametricStereo,
                    const std::atomic<bool>& cancel, std::wstring& error, const std::string& metadata = {},
                    uint64_t* outFrames = nullptr);
// Produces a complete gapless WebM (Opus CELT) with SeekHead, Cues and optional prebuilt
// Matroska Tags / Attachments elements. Failed writes remove `out`.
bool EncodeWebm(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                std::wstring& error, const std::string& tagsElement = {}, const std::string& attachmentsElement = {},
                uint64_t* outFrames = nullptr);
// Produces a complete gapless Ogg Opus (.opus) file (RFC 7845) with OpusHead, OpusTags (carrying
// `comments` including any base64 METADATA_BLOCK_PICTURE entries), pre-skip and final granule.
bool EncodeOggOpus(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                   std::wstring& error, const std::vector<std::string>& comments = {}, uint64_t* outFrames = nullptr);
// Produces a complete gapless Ogg Vorbis (.ogg) file (Vorbis I) with Identification, Comment
// (including base64 METADATA_BLOCK_PICTURE entries) and Setup headers, and exact final granule.
bool EncodeOggVorbis(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
                     std::wstring& error, const std::vector<std::string>& comments = {}, uint64_t* outFrames = nullptr);
// Produces an AC-3 (.ac3, enhanced=false) or E-AC-3 (.eac3, enhanced=true) file at 48 kHz stereo
// with an optional leading ID3v2 tag. Failed writes remove `out`.
bool EncodeAc3(const std::wstring& source, const std::wstring& out, unsigned kbps, bool enhanced,
               const std::atomic<bool>& cancel, std::wstring& error, const std::string& id3Tag = {},
               uint64_t* outFrames = nullptr);
// Produces an ASF-muxed WMA Standard v2 (.wma) file at 48 kHz stereo with optional prebuilt
// ASF Content Description & Extended Content Description objects. Failed writes remove `out`.
bool EncodeWma(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::vector<std::string>& asfMetaObjects = {}, uint64_t* outFrames = nullptr);
// Produces a gapless Musepack SV8 (.mpc) file at 48 kHz stereo with optional trailing APEv2 tag.
// Failed writes remove `out`.
bool EncodeMpc(const std::wstring& source, const std::wstring& out, unsigned kbps, const std::atomic<bool>& cancel,
               std::wstring& error, const std::string& apeTag = {}, uint64_t* outFrames = nullptr);
// Emits ADTS or raw MP3 frames, without playback processing. `frames` excludes codec priming/padding.
// `lead` and `tail` frames of silence go before and after the source (not counted in `frames`), so a
// gapless header can place the audio exactly.
bool EncodeLossyAudio(const std::wstring& source, unsigned kbps, bool mp3, const std::atomic<bool>& cancel,
                      const std::function<bool(const char*, size_t)>& send, uint64_t& frames, std::wstring& error,
                      unsigned lead = 0, unsigned tail = 0);
