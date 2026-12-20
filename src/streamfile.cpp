// FileSource/FileRewrite implementation behind streamfile.h: positional reads of a file's ranges,
// and a temp-file rewrite of one that atomically replaces the original on Commit. All I/O uses a
// fixed 64 KiB buffer so a song is never held whole in memory.
#include "streamfile.h"
#include "backup.h"

#include <algorithm>
#include <atomic>
#include <iterator>

namespace {
std::wstring LastErrorText(const wchar_t* what) {
    wchar_t buf[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, GetLastError(), 0, buf,
                   (DWORD)std::size(buf), nullptr);
    std::wstring text = std::wstring(what) + L": " + buf;
    while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) text.pop_back();
    return text;
}
}  // namespace

FileSource::FileSource(const std::wstring& path) {
    handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    LARGE_INTEGER size{};
    if (Valid() && GetFileSizeEx(handle_, &size) && size.QuadPart >= 0) size_ = (uint64_t)size.QuadPart;
    else Close();
}

void FileSource::Close() {
    if (Valid()) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
}

// Reads exactly `bytes` bytes starting at `offset`, or returns false. A request that runs past the
// end of the file fails without reading.
bool FileSource::Read(uint64_t offset, size_t bytes, char* out) {
    if (!Valid() || offset > size_ || bytes > size_ - offset) return false;
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(handle_, at, nullptr, FILE_BEGIN)) return false;
    for (size_t done = 0; done < bytes;) {
        DWORD chunk = (DWORD)std::min<size_t>(bytes - done, 64 * 1024), got = 0;
        if (!ReadFile(handle_, out + done, chunk, &got, nullptr) || got != chunk) return false;
        done += got;
    }
    return true;
}

bool FileSource::Read(uint64_t offset, size_t bytes, std::string& out) {
    if (!Valid() || offset > size_ || bytes > size_ - offset) return false;
    out.resize(bytes);
    return Read(offset, bytes, out.data());
}

FileRewrite::FileRewrite(const std::wstring& path, FileSource& source, std::wstring& error)
    : path_(path), source_(source), error_(error) {
    static std::atomic<unsigned> serial{0};
    temp_ = path + L".cordinal-tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++serial);
    handle_ = CreateFileW(temp_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    ok_ = handle_ != INVALID_HANDLE_VALUE;
    if (!ok_) error_ = LastErrorText(L"Couldn't create a temporary file");
}

FileRewrite::~FileRewrite() {
    if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
        DeleteFileW(temp_.c_str());
    }
}

bool FileRewrite::Write(std::string_view bytes) {
    for (size_t done = 0; ok_ && done < bytes.size();) {
        DWORD chunk = (DWORD)std::min<size_t>(bytes.size() - done, 64 * 1024), written = 0;
        ok_ = WriteFile(handle_, bytes.data() + done, chunk, &written, nullptr) && written == chunk;
        done += written;
        if (!ok_) error_ = LastErrorText(L"Couldn't write the file");
    }
    return ok_;
}

bool FileRewrite::Copy(uint64_t offset, uint64_t bytes) {
    if (!ok_) return false;
    if (offset > source_.Size() || bytes > source_.Size() - offset) {
        error_ = L"The source range is outside the file.";
        return ok_ = false;
    }
    if (!buffer_) buffer_ = std::make_unique_for_overwrite<char[]>(64 * 1024);
    while (bytes) {
        size_t n = (size_t)std::min<uint64_t>(bytes, 64 * 1024);
        if (!source_.Read(offset, n, buffer_.get())) {
            error_ = L"Couldn't read the original file.";
            return ok_ = false;
        }
        if (!Write({buffer_.get(), n})) return false;
        offset += n;
        bytes -= n;
    }
    return true;
}

bool FileRewrite::Commit() {
    if (!ok_ || handle_ == INVALID_HANDLE_VALUE) return false;
    ok_ = FlushFileBuffers(handle_) != FALSE;
    if (!ok_) {
        error_ = LastErrorText(L"Couldn't flush the file");
        return false;
    }
    CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
    source_.Close();  // ReplaceFile needs the original's read handle released.
    ok_ = ReplaceFileW(path_.c_str(), temp_.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr) != FALSE;
    // ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: the original was already unlinked while temp_ holds the
    // only remaining copy of the user's audio file. Try to move it into place and never delete temp_
    // unless path_ is confirmed present on disk.
    if (!ok_ && GetFileAttributesW(path_.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(temp_.c_str()) != INVALID_FILE_ATTRIBUTES)
        ok_ = MoveFileExW(temp_.c_str(), path_.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok_) {
        error_ = LastErrorText(L"Couldn't replace the file (is it open in another program?)");
        if (GetFileAttributesW(path_.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileW(temp_.c_str());
    }
    return ok_;
}

bool FileRewrite::Zeros(uint64_t bytes) {
    if (!ok_) return false;
    if (!buffer_) buffer_ = std::make_unique_for_overwrite<char[]>(64 * 1024);
    memset(buffer_.get(), 0, 64 * 1024);
    while (bytes) {
        size_t n = (size_t)std::min<uint64_t>(bytes, 64 * 1024);
        if (!Write({buffer_.get(), n})) return false;
        bytes -= n;
    }
    return true;
}

// Lite also reads small files and publishes Now Playing, without the backup and restore UI.
namespace backup {
bool ReadBytes(const std::wstring& file, std::string& bytes, uint64_t max) {
    FileSource input(file);
    return input.Valid() && input.Size() <= max && input.Read(0, (size_t)input.Size(), bytes);
}
bool TransientLock(DWORD code) { return code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED; }

template <class Op>
bool RetryTransient(Op&& op, bool allowRetry = true) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (op()) return true;
        if (!allowRetry || attempt == 2 || !TransientLock(GetLastError())) return false;
        Sleep(25);
    }
    return false;
}

bool WriteBytes(const std::wstring& file, std::string_view bytes) {
    HANDLE h = INVALID_HANDLE_VALUE;
    if (!RetryTransient([&] {
            h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            return h != INVALID_HANDLE_VALUE;
        }))
        return false;
    bool ok = true;
    for (size_t at = 0; at < bytes.size() && ok;) {
        DWORD n = (DWORD)std::min<size_t>(65536, bytes.size() - at), written = 0;
        ok = WriteFile(h, bytes.data() + at, n, &written, nullptr) && written == n;
        at += written;
    }
    ok = ok && FlushFileBuffers(h);
    const DWORD err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(file.c_str());
        SetLastError(err);
    }
    return ok;
}

bool WriteAtomic(const std::wstring& file, std::string_view bytes) {
    static std::atomic<unsigned> serial{0};
    const std::wstring temp = file + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                              std::to_wstring(++serial);
    if (!WriteBytes(temp, bytes)) return false;
    const DWORD attrs = GetFileAttributesW(file.c_str());
    const bool allowRetry = attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_READONLY) == 0;
    const bool ok = RetryTransient([&] {
        return MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }, allowRetry);
    if (!ok) {
        const DWORD err = GetLastError();
        DeleteFileW(temp.c_str());
        SetLastError(err);
    }
    return ok;
}
}  // namespace backup
