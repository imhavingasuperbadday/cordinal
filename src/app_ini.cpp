// settings.ini held in memory (backed by ini::Doc / ini::Patch in ini_doc.h). The Win32 profile API
// opens, parses and, for a write, rewrites the whole file on every call: about 7 ms a write on the
// maintainer's PC (November 2026), so saving the preferences (some 150 keys) froze the window for a
// second, and every menu toggle paused. Reads and writes now touch this copy; a write wakes a
// short-lived thread that saves the file once, atomically (a temporary file replaces it), a moment
// later. IniFlush saves at once and waits.
//
// Merge-on-save: every edit is also recorded in a compacted Patch. If settings.ini changed on disk
// since it was last read or written (a hand edit, another build such as Lite/Full, or another tool),
// Save() re-reads the disk file and replays only this process's pending edits on top of it instead of
// overwriting external changes from a stale snapshot.
//
// The copy follows g.iniPath: when the path changes, unsaved edits go to the old file and the new one is
// read. IniRefresh rereads the file when something else changed it (merging any unsaved edits on top).
// Lookups follow the profile API: names ignore case, the first of duplicate sections or keys wins,
// values are trimmed and lose one pair of enclosing quotes. The file is written as UTF-16.
#include "app.h"
#include "backup.h"
#include "ini_doc.h"
#include <atomic>

namespace app {
namespace {

// Shared with the saving thread: `lock` guards everything but `writing`, which keeps saves in order
// (taken before `lock`, never after).
struct Store {
    SRWLOCK lock = SRWLOCK_INIT;
    CRITICAL_SECTION writing;
    std::wstring path;  // the file `doc` came from
    bool loaded = false;
    ini::Doc<wchar_t> doc;
    ini::Patch<wchar_t> pending;    // compacted edits made since the last disk sync
    uint64_t edits = 0, saved = 0;  // edits made / edits on disk
    uint64_t fingerprint = 0;       // the file as last read or written
    bool failed = false, reported = false, writer = false;
    DWORD lastError = 0;
    Store() { InitializeCriticalSection(&writing); }
} store;

constexpr DWORD kSaveDelayMs = 300;  // a burst of edits (a whole preferences save) becomes one write

struct Exclusive {
    Exclusive() { AcquireSRWLockExclusive(&store.lock); }
    ~Exclusive() { ReleaseSRWLockExclusive(&store.lock); }
};

enum class DiskRead { Missing, Ok, Error };
DiskRead ReadAll(const std::wstring& path, std::string& bytes) {
    bytes.clear();
    if (path.empty()) return DiskRead::Missing;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? DiskRead::Missing : DiskRead::Error;
    }
    return backup::ReadBytes(path, bytes) ? DiskRead::Ok : DiskRead::Error;
}

// Text as the profile API reads it: UTF-16 with a byte-order mark, UTF-8 with one, else the ANSI code page.
std::wstring Decode(const std::string& bytes) {
    std::wstring text;
    auto convert = [&](UINT page, size_t skip) {
        int n = MultiByteToWideChar(page, 0, bytes.data() + skip, (int)(bytes.size() - skip), nullptr, 0);
        text.resize(n);
        MultiByteToWideChar(page, 0, bytes.data() + skip, (int)(bytes.size() - skip), text.data(), n);
    };
    if (bytes.size() >= 2 && (uint8_t)bytes[0] == 0xFF && (uint8_t)bytes[1] == 0xFE) {
        text.resize((bytes.size() - 2) / 2);
        memcpy(text.data(), bytes.data() + 2, text.size() * 2);
    } else if (bytes.size() >= 2 && (uint8_t)bytes[0] == 0xFE && (uint8_t)bytes[1] == 0xFF) {
        text.resize((bytes.size() - 2) / 2);
        for (size_t i = 0; i < text.size(); ++i)
            text[i] = (wchar_t)((uint8_t)bytes[2 + i * 2] << 8 | (uint8_t)bytes[3 + i * 2]);
    } else if (bytes.size() >= 3 && !memcmp(bytes.data(), "\xEF\xBB\xBF", 3)) {
        convert(CP_UTF8, 3);
    } else if (!bytes.empty()) {
        convert(CP_ACP, 0);
    }
    return text;
}

std::string SerializeDoc(const ini::Doc<wchar_t>& doc) {
    const std::wstring text = doc.Serialize(L"\r\n");
    std::string bytes("\xFF\xFE", 2);
    bytes.append((const char*)text.data(), text.size() * 2);
    return bytes;
}

void Load(const std::wstring& path, const std::string& bytes, bool readFailed = false) {
    Exclusive hold;
    store.path = path;
    store.loaded = !readFailed;
    store.fingerprint = ini::Fingerprint(bytes);
    store.saved = store.edits;
    store.pending.Clear();
    store.failed = store.reported = false;
    store.lastError = 0;
    store.doc.Parse(Decode(bytes));
}

bool TransientLock(DWORD code) { return code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED; }

template <class Op>
bool RetryTransient(Op&& op, DWORD& error, bool allowRetry = true) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (op()) {
            error = 0;
            return true;
        }
        error = GetLastError();
        if (!allowRetry || attempt == 2 || !TransientLock(error)) return false;
        Sleep(25);
    }
    return false;
}

bool WriteAtomically(const std::wstring& path, const std::string& bytes, DWORD& error) {
    static std::atomic<unsigned> serial{0};
    const std::wstring temp = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                              std::to_wstring(++serial);
    HANDLE h = INVALID_HANDLE_VALUE;
    if (!RetryTransient([&] {
            h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            return h != INVALID_HANDLE_VALUE;
        }, error))
        return false;
    DWORD written = 0;
    bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &written, nullptr) && written == bytes.size() &&
              FlushFileBuffers(h);
    if (!ok) error = GetLastError();
    CloseHandle(h);
    // ReplaceFile keeps the original's attributes and permissions, and refuses a read-only settings.ini.
    const DWORD destAttrs = ok ? GetFileAttributesW(path.c_str()) : INVALID_FILE_ATTRIBUTES;
    if (ok && destAttrs != INVALID_FILE_ATTRIBUTES) {
        ok = RetryTransient([&] {
            return ReplaceFileW(path.c_str(), temp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr,
                                nullptr) != FALSE;
        }, error, (destAttrs & FILE_ATTRIBUTE_READONLY) == 0);
        // If the old file vanished during the failed replacement, put the new file in its place rather
        // than deleting the only copy of this save.
        if (!ok && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(temp.c_str()) != INVALID_FILE_ATTRIBUTES)
            ok = RetryTransient([&] {
                return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
            }, error);
    } else if (ok) {
        ok = RetryTransient([&] {
            return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
        }, error);
    }
    // Never remove the temporary when the destination is absent: it is the only remaining copy.
    if (!ok && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileW(temp.c_str());
    return ok;
}

std::wstring FormatSaveFailure(const std::wstring& path, DWORD error) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY))
        return L"Couldn't save settings to " + path + L". Is the file read-only?";
    if (error == 0) return L"Couldn't save settings to " + path + L".";
    wchar_t message[512]{};
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
                                   message, (DWORD)std::size(message), nullptr);
    std::wstring text(message, n);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) text.pop_back();
    if (text.empty()) return L"Couldn't save settings to " + path + L" (" + std::to_wstring(error) + L").";
    return L"Couldn't save settings to " + path + L" (" + std::to_wstring(error) + L"): " + text;
}

// Writes the copy if it has unsaved edits. Safe from any thread; saves happen one at a time, in order.
// When the file on disk changed since we last synced, re-reads it and replays only our pending patch
// so external edits (hand edits, Full/Lite, or another tool) are never overwritten.
bool Save() {
    EnterCriticalSection(&store.writing);
    std::wstring path;
    std::string fastBytes;
    ini::Patch<wchar_t> patchSnapshot;
    uint64_t edits = 0, baseFp = 0;
    {
        Exclusive hold;
        if (store.path.empty()) {
            store.saved = store.edits;  // no profile to save to (some self-tests)
            store.pending.Clear();
        }
        if (store.edits == store.saved) {
            LeaveCriticalSection(&store.writing);
            return true;
        }
        path = store.path;
        baseFp = store.fingerprint;
        edits = store.edits;
        patchSnapshot = store.pending;
        fastBytes = SerializeDoc(store.doc);
    }

    std::string diskBytes;
    const DiskRead read = ReadAll(path, diskBytes);
    if (read == DiskRead::Error) {
        const DWORD error = GetLastError();
        Exclusive hold;
        if (path == store.path) {
            store.failed = true;
            store.lastError = error;
        }
        LeaveCriticalSection(&store.writing);
        return false;
    }
    const bool diskChanged = read == DiskRead::Ok && ini::Fingerprint(diskBytes) != baseFp;
    ini::Doc<wchar_t> mergedDoc;
    std::string bytes;
    if (diskChanged) {
        mergedDoc.Parse(Decode(diskBytes));
        patchSnapshot.Apply(mergedDoc);
        bytes = SerializeDoc(mergedDoc);
    } else {
        bytes = std::move(fastBytes);
    }

    DWORD saveError = 0;
    const bool ok = WriteAtomically(path, bytes, saveError);
    {
        Exclusive hold;
        if (path == store.path) {
            if (ok) {
                store.pending.DropUpTo(edits);
                if (diskChanged) {
                    store.doc = std::move(mergedDoc);
                    store.pending.Apply(store.doc);  // keep any edits that arrived during disk I/O
                }
                store.saved = edits;
                store.fingerprint = ini::Fingerprint(bytes);
                store.lastError = 0;
            } else {
                store.lastError = saveError;
            }
            store.failed = !ok;
        }
    }
    LeaveCriticalSection(&store.writing);
    return ok;
}

DWORD WINAPI SaveLater(void*) {
    for (;;) {
        Sleep(kSaveDelayMs);
        Save();
        Exclusive hold;
        // Done when nothing changed meanwhile; a failed save waits for the next edit to try again.
        if (store.edits == store.saved || store.failed) {
            store.writer = false;
            return 0;
        }
    }
}

// Brings the copy to g.iniPath before any access: a new path saves the old file and reads the new one.
void Follow() {
    const std::wstring& path = g.iniPath;
    {
        Exclusive hold;
        if (store.loaded && store.path == path) return;
    }
    Save();
    std::string bytes;
    const DiskRead read = ReadAll(path, bytes);
    Load(path, bytes, read == DiskRead::Error);
}

// Called with the lock held, after an edit.
uint64_t Edited() {
    const uint64_t seq = ++store.edits;
    if (!store.writer) {
        store.writer = true;
        HANDLE thread = CreateThread(nullptr, 64 * 1024, SaveLater, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (thread) CloseHandle(thread);
        else store.writer = false;  // saved by the next IniFlush
    }
    return seq;
}

// The report is shown once until a save succeeds again, so one failing SaveState is one message.
// Returns false while the last save failed.
bool ReportFailure() {
    bool show = false, failed;
    DWORD error = 0;
    {
        Exclusive hold;
        failed = store.failed;
        if (!failed) store.reported = false;
        else if (!store.reported) {
            show = store.reported = true;
            error = store.lastError;
        }
    }
    if (show) ShowMessage(FormatSaveFailure(g.iniPath, error));
    return !failed;
}

}  // namespace

bool IniHasKey(const wchar_t* section, const wchar_t* key) {
    if (g.safeMode) return false;
    Follow();
    Exclusive hold;
    return store.doc.HasKey(section, key);
}

std::wstring IniRead(const wchar_t* section, const wchar_t* key, const wchar_t* def) {
    if (g.safeMode) return std::wstring(ini::detail::Trim(std::wstring_view(def ? def : L"")));
    Follow();
    std::wstring value;
    Exclusive hold;
    if (store.doc.Lookup(section, key, value)) return value;
    return std::wstring(ini::detail::Trim(std::wstring_view(def ? def : L"")));
}

// GetPrivateProfileInt: the default when the key is missing or empty, else the leading number as
// RtlUnicodeStringToInteger reads it (a sign, then 0x, 0o or 0b for another base).
int IniInt(const wchar_t* section, const wchar_t* key, int def) {
    std::wstring v = IniRead(section, key, L"");
    if (v.empty()) return def;
    const wchar_t* p = v.c_str();
    while (*p && *p <= L' ') ++p;
    bool negative = false;
    if (*p == L'-' || *p == L'+') negative = *p++ == L'-';
    unsigned base = 10;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) base = 16, p += 2;
    else if (p[0] == L'0' && (p[1] == L'o' || p[1] == L'O')) base = 8, p += 2;
    else if (p[0] == L'0' && (p[1] == L'b' || p[1] == L'B')) base = 2, p += 2;
    uint32_t n = 0;
    for (;; ++p) {
        unsigned d = *p >= L'0' && *p <= L'9' ? *p - L'0' : *p >= L'a' && *p <= L'z' ? *p - L'a' + 10
                   : *p >= L'A' && *p <= L'Z' ? *p - L'A' + 10 : 99;
        if (d >= base) break;
        n = n * base + d;
    }
    return negative ? -(int)n : (int)n;
}

bool IniWrite(const wchar_t* section, const wchar_t* key, const std::wstring& value) {
    if (g.safeMode) return true;
    Follow();
    {
        Exclusive hold;
        if (!store.doc.Set(section, key, value)) return !store.failed;
        const uint64_t seq = Edited();
        store.pending.RecordSet(section, key, value, seq);
    }
    return ReportFailure();
}

void IniDelete(const wchar_t* section, const wchar_t* key) {
    if (g.safeMode) return;
    Follow();
    Exclusive hold;
    if (!key) {
        if (!store.doc.DeleteSection(section)) return;
        const uint64_t seq = Edited();
        store.pending.RecordDeleteSection(section, seq);
        return;
    }
    if (!store.doc.DeleteKey(section, key)) return;
    const uint64_t seq = Edited();
    store.pending.RecordDeleteKey(section, key, seq);
}

std::vector<std::pair<std::wstring, std::wstring>> IniEntries(const wchar_t* section) {
    if (g.safeMode) return {};
    Follow();
    Exclusive hold;
    return store.doc.Entries(section);
}

void IniReplaceSection(const wchar_t* section, const std::vector<std::pair<std::wstring, std::wstring>>& entries) {
    if (g.safeMode) return;
    if (entries.empty()) return IniDelete(section, nullptr);
    Follow();
    Exclusive hold;
    if (!store.doc.ReplaceSection(section, entries)) return;
    const uint64_t seq = Edited();
    store.pending.RecordReplaceSection(section, entries, seq);
}

std::vector<std::wstring> IniSectionNames() {
    if (g.safeMode) return {};
    Follow();
    Exclusive hold;
    return store.doc.SectionNames();
}

bool IniFlush() {
    if (g.safeMode) return true;
    Follow();
    const bool ok = Save();
    return ReportFailure() && ok;
}

void IniRefresh() {
    if (g.safeMode) return;
    Follow();
    EnterCriticalSection(&store.writing);
    const std::wstring path = g.iniPath;
    std::string bytes;
    if (ReadAll(path, bytes) != DiskRead::Error) {
        const uint64_t fp = ini::Fingerprint(bytes);
        Exclusive hold;
        if (path == store.path && fp != store.fingerprint) {
            store.doc.Parse(Decode(bytes));
            // Re-apply any unsaved edits from this process on top of the updated disk file.
            store.pending.Apply(store.doc);
            store.fingerprint = fp;
        }
    }
    LeaveCriticalSection(&store.writing);
}

}  // namespace app
