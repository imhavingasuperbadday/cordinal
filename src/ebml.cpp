// EBML element writer shared by Matroska tag writing (tagwriter_matroska.cpp) and .cord encoding.
#include "audio_encode.h"
#include <cstring>

namespace ebml {

void PutId(std::string& out, uint32_t id) {
    if (id > 0xFFFFFF) out.push_back((char)(id >> 24));
    if (id > 0xFFFF) out.push_back((char)((id >> 16) & 0xFF));
    if (id > 0xFF) out.push_back((char)((id >> 8) & 0xFF));
    out.push_back((char)(id & 0xFF));
}

void PutSize(std::string& out, uint64_t size, int fixedWidth) {
    int w = fixedWidth;
    if (!w) {
        w = 1;
        while (w < 8 && size >= ((uint64_t(1) << (w * 7)) - 1)) ++w;
    }
    const uint64_t encoded = (uint64_t(1) << (w * 7)) | size;
    for (int i = w - 1; i >= 0; --i) out.push_back((char)((encoded >> (i * 8)) & 0xFF));
}

void Elem(std::string& out, uint32_t id, std::string_view body) {
    PutId(out, id);
    PutSize(out, body.size());
    out.append(body.data(), body.size());
}

void UInt(std::string& out, uint32_t id, uint64_t value, int minBytes) {
    int n = 1;
    for (uint64_t v = value >> 8; v; v >>= 8) ++n;
    if (n < minBytes) n = minBytes;
    char buf[8];
    for (int i = n - 1; i >= 0; --i, value >>= 8) buf[i] = (char)(value & 0xFF);
    Elem(out, id, {buf, (size_t)n});
}

void Signed(std::string& out, uint32_t id, int64_t value) {
    uint64_t v = (uint64_t)value;
    char buf[8];
    for (int i = 7; i >= 0; --i, v >>= 8) buf[i] = (char)(v & 0xFF);
    Elem(out, id, {buf, 8});
}

void SimpleTag(std::string& out, std::string_view key, std::string_view value) {
    if (key.empty() || value.empty()) return;
    std::string item;
    item.reserve(key.size() + value.size() + 12);
    Elem(item, 0x45A3, key);
    Elem(item, 0x4487, value);
    Elem(out, 0x67C8, item);
}

void CoverAttachment(std::string& out, std::string_view image, uint64_t uid) {
    if (image.empty()) return;
    const bool png = image.size() >= 8 && memcmp(image.data(), "\x89PNG\r\n\x1A\n", 8) == 0;
    const bool webp = image.size() >= 12 && memcmp(image.data(), "RIFF", 4) == 0 && memcmp(image.data() + 8, "WEBP", 4) == 0;
    std::string file;
    file.reserve(image.size() + 48);
    Elem(file, 0x466E, png ? "cover.png" : webp ? "cover.webp" : "cover.jpg");
    Elem(file, 0x4660, png ? "image/png" : webp ? "image/webp" : "image/jpeg");
    Elem(file, 0x465C, image);
    UInt(file, 0x46AE, uid);
    Elem(out, 0x61A7, file);
}

std::string SeekHead(const std::vector<std::pair<uint32_t, uint64_t>>& entries) {
    std::string body, item, idBytes, out;
    for (const auto& [id, pos] : entries) {
        idBytes.clear();
        PutId(idBytes, id);
        item.clear();
        Elem(item, 0x53AB, idBytes);
        UInt(item, 0x53AC, pos, 8);
        Elem(body, 0x4DBB, item);
    }
    Elem(out, 0x114D9B74, body);
    return out;
}

}  // namespace ebml
