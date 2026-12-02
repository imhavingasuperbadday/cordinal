// CDP1 PE64 startup: decode into RW pages, restore Windows linkage, then make code executable.
// An EXE decodes its eager chunks on several threads at the entry point; a DLL, or an EXE on one
// core, decodes them in turn (spec.md, "Chunks and threads"). Code the profile marked cold stays
// uncommitted and is decoded by the vectored handler on its first fault, and can be decommitted
// again (spec.md, "Code decoded on demand" and "Detached images"): such an image is restored into
// private memory of its own, keeping the process's PEB, loader tables and ntdll untouched.
#include "../decoder/stream.h"
#include "../filter.h"

extern "C" __declspec(dllexport) const volatile cdp::Anchor cdp_anchor = {
    {'C', 'D', 'P', 'A', 'N', 'C', 'H', 'O', 'R', '2', '0', '2', '6', '1', 0, 0}, 0, 0, 0, 0, 0, 0};

// Export the exact freestanding core for the host measurement harness as well as the loader.
extern "C" __declspec(dllexport) __attribute__((noinline)) cdp::DecodeStatus
cdp_decode(const uint8_t *input, size_t input_bytes, uint8_t *output, size_t output_bytes,
           cdp::Models *models, size_t workspace_bytes) {
    return cdp::decode_stream(input, input_bytes, output, output_bytes, models, workspace_bytes);
}

namespace {
using Byte = uint8_t;
using Callback = void (*)(void *, uint32_t, void *);
using ThreadProc = uint32_t (*)(void *);

// Standard kernel32.dll imports bound by the Windows loader into the packed PE's IAT
// (pack.py: STUB_IMPORTS order). No PEB walking, export-table hashing or direct ntdll patching.
struct Api {
    void *(*virtual_alloc)(void *, size_t, uint32_t, uint32_t);
    int32_t (*virtual_free)(void *, size_t, uint32_t);
    int32_t (*virtual_protect)(void *, size_t, uint32_t, uint32_t *);
    int32_t (*flush_icache)(void *, const void *, size_t);
    int32_t (*terminate_process)(void *, uint32_t);
    void *(*load_library_a)(const char *);
    void *(*get_proc_address)(void *, const char *);
    uint8_t (*add_functions)(void *, uint32_t, uint64_t);
    uint8_t (*delete_functions)(void *);
    void *(*pc_to_header)(void *, void **);
    void *(*create_thread)(void *, size_t, ThreadProc, void *, uint32_t, uint32_t *);
    uint32_t (*wait_single)(void *, uint32_t);
    int32_t (*close_handle)(void *);
    void *(*create_event_w)(void *, int32_t, int32_t, const uint16_t *);
    int32_t (*set_event)(void *);
    int32_t (*reset_event)(void *);
    void *(*add_handler)(uint32_t, void *);
    void (*get_system_info)(void *);
    uint32_t (*current_thread_id)();
    int32_t (*query_working_set_ex)(void *, void *, uint32_t);
};

// The packed image's base, from the anchor's own RVA. Stepping back from &cdp_anchor as a pointer
// leaves that constant object's bounds, and clang then treats stores through anything derived
// from it as undefined: it dropped the cold path's plain counter stores and kept only the atomic
// ones. Computed as an integer the optimizer cannot see through, the base is an ordinary address.
Byte *image_base() {
    uintptr_t anchor = reinterpret_cast<uintptr_t>(&cdp_anchor);
    __asm__("" : "+r"(anchor));
    return reinterpret_cast<Byte *>(anchor - cdp_anchor.self);
}

const Api &api(Byte *base) { return *reinterpret_cast<const Api *>(base + cdp_anchor.imports); }

void *const self_process = reinterpret_cast<void *>(intptr_t(-1));

[[noreturn]] void fail(const Api &calls, unsigned reason) {
    if (calls.terminate_process)
        calls.terminate_process(self_process, 0xcd000000u | reason);
    __builtin_trap();
}

bool extent(uint32_t at, size_t bytes, uint32_t end) { return at <= end && bytes <= end - at; }

void permission(const Api &calls, Byte *at, size_t bytes, uint32_t protection) {
    uint32_t previous = 0;
    if (bytes && (!calls.virtual_protect || !calls.virtual_protect(at, bytes, protection, &previous)))
        fail(calls, 20);
}

bool commit(const Api &calls, Byte *at, size_t bytes) {
    return !bytes || (calls.virtual_alloc && calls.virtual_alloc(at, bytes, 0x1000, 4) != nullptr);
}

uint32_t image_size(const Byte *module) { return cdp::read32(module + cdp::read32(module + 60) + 24 + 56); }

struct Native {
    const Byte *optional;
    const Byte *sections;
    uint16_t count;
    uint32_t size;
    uint64_t preferred;
    bool dll;
    uint32_t directory(unsigned i) const { return cdp::read32(optional + 112 + i * 8); }
    uint32_t directory_bytes(unsigned i) const { return cdp::read32(optional + 116 + i * 8); }
};

Native native(const Api &calls, const cdp::Header *header) {
    const auto *bytes = reinterpret_cast<const Byte *>(header + 1);
    if (header->native_header_bytes < 64)
        fail(calls, 2);
    const uint32_t pe = cdp::read32(bytes + 60);
    if (!extent(pe, 264, header->native_header_bytes) || cdp::read32(bytes + pe) != 0x4550 ||
        cdp::read16(bytes + pe + 4) != 0x8664 || cdp::read16(bytes + pe + 24) != 0x20b)
        fail(calls, 3);
    const unsigned count = cdp::read16(bytes + pe + 6);
    const unsigned table = pe + 24 + cdp::read16(bytes + pe + 20);
    if (!count || count > 96 || !extent(table, count * 40, header->native_header_bytes))
        fail(calls, 4);
    const Byte *optional = bytes + pe + 24;
    return {optional, bytes + table, uint16_t(count), cdp::read32(optional + 56),
            cdp::read64(optional + 24), (cdp::read16(bytes + pe + 22) & 0x2000) != 0};
}

const cdp::Chunk *chunk_table(const cdp::Header *header) {
    const auto *bytes = reinterpret_cast<const Byte *>(header);
    return reinterpret_cast<const cdp::Chunk *>(bytes + header->metadata_bytes -
                                                header->extent_count * sizeof(cdp::Extent) -
                                                header->chunk_count * sizeof(cdp::Chunk));
}

const cdp::Extent *extent_table(const cdp::Header *header) {
    const auto *bytes = reinterpret_cast<const Byte *>(header);
    return reinterpret_cast<const cdp::Extent *>(bytes + header->metadata_bytes -
                                                 header->extent_count * sizeof(cdp::Extent));
}

bool lazy(const cdp::Header *header, uint32_t chunk) { return chunk_table(header)[chunk].flags & cdp::lazy; }

// The chunk whose extents cover `offset` (relative to memory_rva), or UINT32_MAX.
uint32_t extent_owner(const cdp::Header *header, uint32_t offset) {
    const cdp::Extent *extents = extent_table(header);
    uint32_t low = 0, high = header->extent_count;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        if (extents[middle].offset <= offset)
            low = middle + 1;
        else
            high = middle;
    }
    if (!low)
        return UINT32_MAX;
    const cdp::Extent &extent = extents[low - 1];
    return offset - extent.offset < extent.bytes ? extent.chunk : UINT32_MAX;
}

bool code_section(const Native &old, uint32_t rva) {
    for (unsigned i = 0; i < old.count; ++i) {
        const Byte *section = old.sections + i * 40;
        const uint32_t at = cdp::read32(section + 12);
        const uint32_t vs = cdp::read32(section + 8), rs = cdp::read32(section + 16);
        const uint32_t span = ((vs > rs ? vs : rs) + 4095u) & ~4095u;
        if ((cdp::read32(section + 36) & 0x20000000) && at <= rva && rva < at + span)
            return true;
    }
    return false;
}

bool pdata_section(const Native &old, uint32_t rva) {
    const uint32_t pdata_rva = old.directory(3), pdata_bytes = old.directory_bytes(3);
    if (!pdata_rva || !pdata_bytes)
        return false;
    for (unsigned i = 0; i < old.count; ++i) {
        const Byte *section = old.sections + i * 40;
        const uint32_t at = cdp::read32(section + 12);
        const uint32_t vs = cdp::read32(section + 8), rs = cdp::read32(section + 16);
        const uint32_t span = ((vs > rs ? vs : rs) + 4095u) & ~4095u;
        if (at <= pdata_rva && pdata_rva < at + span)
            return at <= rva && rva < at + span;
    }
    return false;
}

void copy_bytes(Byte *to, const Byte *from, size_t bytes) { cdp::copy_u8(to, from, bytes); }

bool str_eq(const char *a, const char *b) {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

const cdp::Header *metadata(Byte *base, const Api &calls) {
    const uint32_t size = image_size(base);
    if (!extent(cdp_anchor.metadata, cdp_anchor.metadata_bytes, size) ||
        cdp_anchor.metadata_bytes < sizeof(cdp::Header))
        fail(calls, 5);
    const auto *header = reinterpret_cast<const cdp::Header *>(base + cdp_anchor.metadata);
    if (!header->chunk_count || header->chunk_count > cdp::max_chunks || !header->extent_count ||
        header->extent_count > cdp::max_extents || !extent(cdp_anchor.workspace, 4096, size))
        fail(calls, 5);
    if (cdp::read64(header->magic) != UINT64_C(0x00314b4341504443) || header->version != cdp::version ||
        header->metadata_bytes != cdp_anchor.metadata_bytes ||
        cdp::adler32(reinterpret_cast<const Byte *>(header), header->metadata_bytes,
                     offsetof(cdp::Header, metadata_adler)) != header->metadata_adler)
        fail(calls, 6);
    const size_t tables = size_t(header->chunk_count) * sizeof(cdp::Chunk) +
                          size_t(header->extent_count) * sizeof(cdp::Extent);
    const bool attached = !(header->flags & cdp::detached);
    if (!header->memory_rva || header->memory_rva % 4096 || !header->memory_bytes ||
        header->memory_bytes > 128 * 1024 * 1024 || (header->flags & ~cdp::detached) ||
        header->cold_cap > cdp::max_chunks ||
        (attached && !extent(header->memory_rva, header->memory_bytes, cdp_anchor.metadata)) ||
        !extent(cdp_anchor.metadata + header->compressed_offset, header->compressed_bytes, size) ||
        header->compressed_offset < header->metadata_bytes ||
        !extent(sizeof(cdp::Header), header->native_header_bytes, header->metadata_bytes) ||
        header->metadata_bytes < sizeof(cdp::Header) + tables || header->copy_count > 4096 ||
        header->gap_count > 97)
        fail(calls, 7);
    return header;
}

// Applies the image's DIR64 fixups. `selected` is a cold chunk index when it is being decoded into
// RW pages (before RX), or UINT32_MAX at start-up, when every target in chunks [0, eager) applies.
void relocate(Byte *image, const Api &calls, const cdp::Header *header, const Native &old,
              uint32_t selected, uint32_t eager) {
    const uint64_t delta = uint64_t(reinterpret_cast<uintptr_t>(image)) - old.preferred;
    uint32_t at = old.directory(5), bytes = old.directory_bytes(5);
    if (!extent(at, bytes, old.size) || (delta && !bytes))
        fail(calls, 8);
    const uint32_t end = at + bytes;
    while (at < end) {
        if (!extent(at, 8, end))
            fail(calls, 9);
        const uint32_t page = cdp::read32(image + at), block = cdp::read32(image + at + 4);
        if (block < 8 || (block & 1) || !extent(at, block, end))
            fail(calls, 10);
        for (uint32_t i = 8; i < block; i += 2) {
            const uint16_t entry = cdp::read16(image + at + i);
            if (!(entry >> 12))
                continue;
            const uint32_t target = page + (entry & 4095);
            if ((entry >> 12) != 10 || !extent(target, 8, old.size))
                fail(calls, 11);
            const uint32_t offset = target - header->memory_rva;
            const uint32_t owner = extent_owner(header, offset);
            if (owner == UINT32_MAX)
                fail(calls, 41);
            if (selected != UINT32_MAX) {
                if (owner != selected)
                    continue;
            } else if (owner >= eager) {
                // A cold chunk applies its own fixups when it is decoded.
                continue;
            }
            cdp::write64(image + target, cdp::read64(image + target) + delta);
        }
        at += block;
    }
}

// Detached IAT shims: keep the process's PEB, loader tables and ntdll completely untouched, while
// answering the native image's own module-identity and resource lookups with the native base.
enum ShimSlot : uint32_t {
    shim_pc_to_header = 0,
    shim_get_mod_w,
    shim_get_mod_a,
    shim_get_mod_ex_w,
    shim_get_mod_ex_a,
    shim_get_mod_file_w,
    shim_get_mod_file_a,
    shim_find_res_w,
    shim_find_res_a,
    shim_find_res_ex_w,
    shim_find_res_ex_a,
    shim_load_res,
    shim_sizeof_res,
    shim_count
};

// The workspace's first page: initialization state, the reserved argument a deferred EXE TLS
// callback received, the cold-code coordination state, and the real API targets behind our
// detached IAT shims.
struct State {
    uint32_t phase;  // 0 not started, 1 initializing, 2 done
    uint32_t next_chunk;
    uint32_t failed;
    uint32_t tls_slot;  // a detached image's TLS index, where Windows writes it (pack.py: offset 12)
    void *reserved;
    uint32_t lock;        // 0 free, 1 held while one cold chunk is decoded or chunks are evicted
    uint32_t owner;       // thread that holds the lock, so a fault inside the decode passes on
    uint32_t eager;       // chunks [0, eager) decode at start-up; the rest are cold
    uint32_t decoded[2];  // bitset: cold chunks committed and decoded now
    void *event;          // manual-reset; set whenever the lock is released
    Byte *native;         // a detached image's restored native image; null when attached
    uint32_t native_size, pad0;
    uint32_t cap, resident, decodes, evictions;
    uint32_t clock, pad1;
    uint32_t used[cdp::max_chunks];   // clock at each cold chunk's last decode, for the cap
    uint16_t count[cdp::max_chunks];  // times each cold chunk has been decoded
    void *real_api[shim_count];
};
static_assert(sizeof(State) <= 4096 && sizeof(cdp::Models) <= cdp::workspace_slot &&
              __builtin_offsetof(State, tls_slot) == 12);

State *state_of(Byte *base) { return reinterpret_cast<State *>(base + cdp_anchor.workspace); }

// The restored native image: CDP0 of the packed one, or memory of its own when detached.
Byte *image_of(Byte *base) {
    Byte *native = state_of(base)->native;
    return native ? native : base;
}

// The first model slot is the cold path's scratch: the decode's models, and while checking idle
// eviction, the QueryWorkingSetEx page array. Both happen under the cold lock.
Byte *cold_scratch(Byte *base) { return base + cdp_anchor.workspace + 4096; }

bool in_native(const State *state, const void *address) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(address);
    const uintptr_t start = reinterpret_cast<uintptr_t>(state->native);
    return state->native && p >= start && p - start < state->native_size;
}

void *wrap_pc_to_header(void *pc, void **out) {
    State *state = state_of(image_base());
    if (in_native(state, pc)) {
        if (out)
            *out = state->native;
        return state->native;
    }
    return reinterpret_cast<void *(*)(void *, void **)>(state->real_api[shim_pc_to_header])(pc, out);
}

void *wrap_get_mod_w(const uint16_t *name) {
    State *state = state_of(image_base());
    if (!name)
        return state->native;
    return reinterpret_cast<void *(*)(const uint16_t *)>(state->real_api[shim_get_mod_w])(name);
}

void *wrap_get_mod_a(const char *name) {
    State *state = state_of(image_base());
    if (!name)
        return state->native;
    return reinterpret_cast<void *(*)(const char *)>(state->real_api[shim_get_mod_a])(name);
}

int32_t wrap_get_mod_ex_w(uint32_t flags, const void *name, void **out) {
    State *state = state_of(image_base());
    if ((flags & 4u) ? in_native(state, name) : !name) {
        if (out)
            *out = state->native;
        return 1;
    }
    return reinterpret_cast<int32_t (*)(uint32_t, const void *, void **)>(state->real_api[shim_get_mod_ex_w])(
        flags, name, out);
}

int32_t wrap_get_mod_ex_a(uint32_t flags, const void *name, void **out) {
    State *state = state_of(image_base());
    if ((flags & 4u) ? in_native(state, name) : !name) {
        if (out)
            *out = state->native;
        return 1;
    }
    return reinterpret_cast<int32_t (*)(uint32_t, const void *, void **)>(state->real_api[shim_get_mod_ex_a])(
        flags, name, out);
}

uint32_t wrap_get_mod_file_w(void *mod, uint16_t *buf, uint32_t size) {
    State *state = state_of(image_base());
    if (mod == state->native)
        mod = nullptr;
    return reinterpret_cast<uint32_t (*)(void *, uint16_t *, uint32_t)>(state->real_api[shim_get_mod_file_w])(
        mod, buf, size);
}

uint32_t wrap_get_mod_file_a(void *mod, char *buf, uint32_t size) {
    State *state = state_of(image_base());
    if (mod == state->native)
        mod = nullptr;
    return reinterpret_cast<uint32_t (*)(void *, char *, uint32_t)>(state->real_api[shim_get_mod_file_a])(
        mod, buf, size);
}

void *wrap_find_res_w(void *mod, const void *name, const void *type) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<void *(*)(void *, const void *, const void *)>(state->real_api[shim_find_res_w])(
        mod, name, type);
}

void *wrap_find_res_a(void *mod, const void *name, const void *type) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<void *(*)(void *, const void *, const void *)>(state->real_api[shim_find_res_a])(
        mod, name, type);
}

void *wrap_find_res_ex_w(void *mod, const void *type, const void *name, uint16_t lang) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<void *(*)(void *, const void *, const void *, uint16_t)>(
        state->real_api[shim_find_res_ex_w])(mod, type, name, lang);
}

void *wrap_find_res_ex_a(void *mod, const void *type, const void *name, uint16_t lang) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<void *(*)(void *, const void *, const void *, uint16_t)>(
        state->real_api[shim_find_res_ex_a])(mod, type, name, lang);
}

void *wrap_load_res(void *mod, void *res) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<void *(*)(void *, void *)>(state->real_api[shim_load_res])(mod, res);
}

uint32_t wrap_sizeof_res(void *mod, void *res) {
    State *state = state_of(image_base());
    if (!mod)
        mod = state->native;
    return reinterpret_cast<uint32_t (*)(void *, void *)>(state->real_api[shim_sizeof_res])(mod, res);
}

void *detached_shim(State *state, const char *symbol, void *real) {
    if (str_eq(symbol, "RtlPcToFileHeader")) {
        state->real_api[shim_pc_to_header] = real;
        return reinterpret_cast<void *>(&wrap_pc_to_header);
    }
    if (str_eq(symbol, "GetModuleHandleW")) {
        state->real_api[shim_get_mod_w] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_w);
    }
    if (str_eq(symbol, "GetModuleHandleA")) {
        state->real_api[shim_get_mod_a] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_a);
    }
    if (str_eq(symbol, "GetModuleHandleExW")) {
        state->real_api[shim_get_mod_ex_w] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_ex_w);
    }
    if (str_eq(symbol, "GetModuleHandleExA")) {
        state->real_api[shim_get_mod_ex_a] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_ex_a);
    }
    if (str_eq(symbol, "GetModuleFileNameW")) {
        state->real_api[shim_get_mod_file_w] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_file_w);
    }
    if (str_eq(symbol, "GetModuleFileNameA")) {
        state->real_api[shim_get_mod_file_a] = real;
        return reinterpret_cast<void *>(&wrap_get_mod_file_a);
    }
    if (str_eq(symbol, "FindResourceW")) {
        state->real_api[shim_find_res_w] = real;
        return reinterpret_cast<void *>(&wrap_find_res_w);
    }
    if (str_eq(symbol, "FindResourceA")) {
        state->real_api[shim_find_res_a] = real;
        return reinterpret_cast<void *>(&wrap_find_res_a);
    }
    if (str_eq(symbol, "FindResourceExW")) {
        state->real_api[shim_find_res_ex_w] = real;
        return reinterpret_cast<void *>(&wrap_find_res_ex_w);
    }
    if (str_eq(symbol, "FindResourceExA")) {
        state->real_api[shim_find_res_ex_a] = real;
        return reinterpret_cast<void *>(&wrap_find_res_ex_a);
    }
    if (str_eq(symbol, "LoadResource")) {
        state->real_api[shim_load_res] = real;
        return reinterpret_cast<void *>(&wrap_load_res);
    }
    if (str_eq(symbol, "SizeofResource")) {
        state->real_api[shim_sizeof_res] = real;
        return reinterpret_cast<void *>(&wrap_sizeof_res);
    }
    return real;
}

unsigned text_length(Byte *base, uint32_t rva, uint32_t limit, unsigned maximum, const Api &calls) {
    if (rva >= limit)
        fail(calls, 12);
    unsigned length = 0;
    while (length < maximum && length < limit - rva && base[rva + length])
        ++length;
    if (length == maximum || length == limit - rva)
        fail(calls, 12);
    return length;
}

void imports(Byte *base, State *state, const Api &calls, const Native &old, bool detached) {
    uint32_t at = old.directory(1), bytes = old.directory_bytes(1);
    if (!bytes)
        return;
    if (!calls.load_library_a || !calls.get_proc_address || !extent(at, bytes, old.size))
        fail(calls, 13);
    const uint32_t end = at + bytes;
    for (; extent(at, 20, end); at += 20) {
        const uint32_t name = cdp::read32(base + at + 12);
        if (!name)
            return;
        text_length(base, name, old.size, 255, calls);
        void *module = calls.load_library_a(reinterpret_cast<const char *>(base + name));
        if (!module)
            fail(calls, 14);
        uint32_t destination = cdp::read32(base + at + 16);
        uint32_t source = cdp::read32(base + at);
        if (!source)
            source = destination;
        for (;;) {
            if (!extent(source, 8, old.size) || !extent(destination, 8, old.size))
                fail(calls, 15);
            const uint64_t item = cdp::read64(base + source);
            if (!item)
                break;
            void *address = nullptr;
            if (item >> 63) {
                address = calls.get_proc_address(module, reinterpret_cast<const char *>(uintptr_t(item & 65535)));
            } else {
                if (item > UINT32_MAX - 2)
                    fail(calls, 16);
                const uint32_t text = uint32_t(item) + 2;
                text_length(base, text, old.size, 65534, calls);
                const auto *symbol = reinterpret_cast<const char *>(base + text);
                address = calls.get_proc_address(module, symbol);
                if (address && detached)
                    address = detached_shim(state, symbol, address);
            }
            if (!address)
                fail(calls, 17);
            cdp::write64(base + destination, reinterpret_cast<uintptr_t>(address));
            source += 8;
            destination += 8;
        }
    }
    fail(calls, 18);
}

// One cold chunk decodes or is evicted at a time. The event is manual-reset: every release sets
// it and every acquirer clears it, so a thread that misses one wake-up sleeps until the next.
void lock_cold(const Api &calls, State *state) {
    for (;;) {
        uint32_t expected = 0;
        if (__atomic_compare_exchange_n(&state->lock, &expected, 1, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            state->owner = calls.current_thread_id();
            calls.reset_event(state->event);
            return;
        }
        if (calls.wait_single(state->event, 0xFFFFFFFFu) != 0)
            fail(calls, 39);
    }
}

void unlock_cold(const Api &calls, State *state) {
    state->owner = 0;
    calls.set_event(state->event);
    __atomic_store_n(&state->lock, 0, __ATOMIC_RELEASE);
}

bool is_decoded(State *state, uint32_t index) {
    return (__atomic_load_n(&state->decoded[index >> 5], __ATOMIC_ACQUIRE) >> (index & 31)) & 1;
}

void set_decoded(State *state, uint32_t index, bool on) {
    const uint32_t bit = 1u << (index & 31);
    uint32_t word = __atomic_load_n(&state->decoded[index >> 5], __ATOMIC_RELAXED);
    __atomic_store_n(&state->decoded[index >> 5], on ? word | bit : word & ~bit, __ATOMIC_RELEASE);
}

// One chunk of the image (format 5): decode its CDX substreams into a scratch buffer, verify its
// Adler-32 checksum, then untransform directly into place (x64 unsplit + .pdata delta inverse). A
// cold chunk is committed read-write (DEP/NX blocks any concurrent execution attempt), untransformed,
// relocated, made execute-read and flushed before `is_decoded` is published.
bool load_chunk(Byte *base, const Api &calls, const cdp::Header *header, const Native &old,
                uint32_t index, uint32_t slot) {
    const cdp::Chunk &chunk = chunk_table(header)[index];
    const cdp::Extent *extents = extent_table(header);
    Byte *image = image_of(base);
    auto *model = reinterpret_cast<cdp::Models *>(base + cdp_anchor.workspace + 4096 +
                                                  slot * cdp::workspace_slot);
    const size_t bytes = (size_t(chunk.output_bytes) + 4095) & ~size_t(4095);
    void *scratch = calls.virtual_alloc ? calls.virtual_alloc(nullptr, bytes, 0x3000, 4) : nullptr;
    if (!scratch)
        return false;
    auto *output = static_cast<Byte *>(scratch);
    const Byte *p = reinterpret_cast<const Byte *>(header) + header->compressed_offset + chunk.input;
    const Byte *const end = p + chunk.input_bytes;
    bool ok = p < end;
    uint8_t cflags = 0;
    uint32_t u[5] = {0, 0, 0, 0, 0}, c[5] = {0, 0, 0, 0, 0};
    size_t sum_u = 0;
    if (ok) {
        cflags = *p++;
        if (cflags & ~(cdp::chunk_x64_split | cdp::chunk_jmp_varint | cdp::chunk_pdata_delta))
            ok = false;
    }
    if (ok) {
        if (cflags & cdp::chunk_x64_split) {
            for (unsigned i = 0; i < 5 && ok; ++i)
                ok = cdp::read_varint(p, end, u[i]);
            for (unsigned i = 0; i < 5 && ok; ++i)
                ok = cdp::read_varint(p, end, c[i]);
            for (unsigned i = 0; i < 5 && ok; ++i) {
                if (u[i] > chunk.output_bytes - sum_u || c[i] > size_t(end - p)) {
                    ok = false;
                    break;
                }
                ok = cdp_decode(p, c[i], output + sum_u, u[i], model, cdp::workspace_slot) ==
                     cdp::DecodeStatus::ok;
                p += c[i];
                sum_u += u[i];
            }
        } else {
            ok = cdp::read_varint(p, end, u[4]) && cdp::read_varint(p, end, c[4]) &&
                 u[4] <= chunk.output_bytes && c[4] == size_t(end - p) &&
                 cdp_decode(p, c[4], output, u[4], model, cdp::workspace_slot) ==
                     cdp::DecodeStatus::ok;
            p += c[4];
            sum_u = u[4];
        }
        if (ok)
            ok = (p == end && cdp::adler32(output, sum_u) == chunk.adler);
    }
    if (ok) {
        State *state = state_of(base);
        const bool cold = index >= state->eager;
        if (cold) {
            for (uint32_t i = 0; i < header->extent_count; ++i)
                if (extents[i].chunk == index &&
                    !commit(calls, image + header->memory_rva + extents[i].offset, extents[i].bytes))
                    fail(calls, 42);
        }
        const Byte *pb = output, *const eb = pb + u[0];
        const Byte *pc = eb, *const ec = pc + u[1];
        const Byte *pj = ec, *const ej = pj + u[2];
        const Byte *pr = ej, *const er = pr + u[3];
        const Byte *po = er, *const eo = po + u[4];
        const bool jmp_var = (cflags & cdp::chunk_jmp_varint) != 0;
        const bool pdata_delta = (cflags & cdp::chunk_pdata_delta) != 0;
        for (uint32_t i = 0; i < header->extent_count && ok; ++i) {
            const cdp::Extent &piece = extents[i];
            if (piece.chunk != index)
                continue;
            const uint32_t rva = header->memory_rva + piece.offset;
            Byte *dst = image + rva;
            if ((cflags & cdp::chunk_x64_split) && code_section(old, rva)) {
                ok = cdp::x64_unsplit_extent(pb, eb, pc, ec, pj, ej, pr, er, jmp_var, dst, piece.bytes,
                                             rva);
            } else if (pdata_delta && pdata_section(old, rva)) {
                if (size_t(eo - po) < 4) {
                    ok = false;
                } else {
                    const uint32_t pdsz = cdp::read32(po);
                    po += 4;
                    ok = size_t(eo - po) >= pdsz && cdp::pdata_untransform(po, pdsz, dst, piece.bytes);
                    po += pdsz;
                }
            } else {
                if (size_t(eo - po) < piece.bytes) {
                    ok = false;
                } else {
                    copy_bytes(dst, po, piece.bytes);
                    po += piece.bytes;
                }
            }
        }
        if (ok)
            ok = (pb == eb && pc == ec && pj == ej && pr == er && po == eo);
        if (ok && cold) {
            relocate(image, calls, header, old, index, state->eager);
            for (uint32_t i = 0; i < header->extent_count; ++i)
                if (extents[i].chunk == index)
                    permission(calls, image + header->memory_rva + extents[i].offset, extents[i].bytes,
                               0x20);
            for (uint32_t i = 0; i < header->extent_count; ++i)
                if (extents[i].chunk == index &&
                    (!calls.flush_icache ||
                     !calls.flush_icache(self_process, image + header->memory_rva + extents[i].offset,
                                         extents[i].bytes)))
                    ok = false;
        }
    }
    if (calls.virtual_free)
        calls.virtual_free(scratch, 0, 0x8000);
    return ok;
}

// Checks each chunk's compressed stream checksum before native code runs. When decoding eagerly on
// worker threads, cold-chunk checks run in parallel with eager chunk decoding (overlapped startup):
// workers check eager chunks before decoding them, and after eager chunks are claimed they check
// the cold chunks too. If any chunk checksum fails, `state->failed` stops startup with exit code 38
// before any native code runs.
bool check_chunk_input(const cdp::Header *header, uint32_t index) {
    const cdp::Chunk &chunk = chunk_table(header)[index];
    const Byte *stream = reinterpret_cast<const Byte *>(header) + header->compressed_offset;
    return cdp::adler32(stream + chunk.input, chunk.input_bytes) == chunk.input_adler;
}

// Takes eager chunks (checking input_adler + decoding) and cold chunks (checking input_adler only)
// in parallel across worker threads so startup checksums overlap with decompression.
void take_chunks(Byte *base, const Api &calls, const cdp::Header *header, const Native &old,
                 uint32_t slot) {
    State *state = state_of(base);
    for (;;) {
        if (__atomic_load_n(&state->failed, __ATOMIC_RELAXED))
            return;
        const uint32_t index = __atomic_fetch_add(&state->next_chunk, 1, __ATOMIC_RELAXED);
        if (index >= header->chunk_count)
            return;
        if (!check_chunk_input(header, index)) {
            __atomic_store_n(&state->failed, 38, __ATOMIC_RELAXED);
            return;
        }
        if (index < state->eager && !load_chunk(base, calls, header, old, index, slot)) {
            __atomic_store_n(&state->failed, 23, __ATOMIC_RELAXED);
            return;
        }
    }
}

// A decoding thread's start routine. It runs only this loader's code: its thread attach and
// detach reach cdp_tls while initialization is still in progress, so no native callback runs.
uint32_t chunk_worker(void *slot) {
    Byte *base = image_base();
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    take_chunks(base, calls, header, native(calls, header), uint32_t(uintptr_t(slot)));
    return 0;
}

// Checks the chunk and extent tables before any is used: eager chunks first, inputs contiguous,
// extents page-aligned, sorted, non-overlapping, each chunk's extents adding up to its output.
// Cold chunks need a detached image. Returns how many chunks decode at start-up.
uint32_t validate_tables(const Api &calls, const cdp::Header *header, bool dll) {
    const cdp::Chunk *chunks = chunk_table(header);
    const cdp::Extent *extents = extent_table(header);
    uint32_t input = 0, cursor = 0, totals[cdp::max_chunks], eager = 0;
    for (uint32_t i = 0; i < cdp::max_chunks; ++i)
        totals[i] = 0;
    bool cold = false;
    for (uint32_t i = 0; i < header->chunk_count; ++i) {
        if ((chunks[i].flags & ~cdp::lazy) || !chunks[i].output_bytes || !chunks[i].input_bytes ||
            chunks[i].input != input || !extent(input, chunks[i].input_bytes, header->compressed_bytes))
            fail(calls, 36);
        input += chunks[i].input_bytes;
        if (chunks[i].flags & cdp::lazy) {
            cold = true;
        } else if (cold) {
            fail(calls, 36);
        } else {
            ++eager;
        }
    }
    if (input != header->compressed_bytes || ((cold || (header->flags & cdp::detached)) &&
                                              (dll || !(header->flags & cdp::detached))))
        fail(calls, 36);
    for (uint32_t i = 0; i < header->extent_count; ++i) {
        const cdp::Extent &piece = extents[i];
        if (!piece.bytes || piece.bytes % 4096 || piece.offset % 4096 || piece.offset < cursor ||
            !extent(piece.offset, piece.bytes, header->memory_bytes) ||
            piece.chunk >= header->chunk_count)
            fail(calls, 36);
        cursor = piece.offset + piece.bytes;
        totals[piece.chunk] += piece.bytes;
    }
    for (uint32_t i = 0; i < header->chunk_count; ++i)
        if (totals[i] != chunks[i].output_bytes)
            fail(calls, 36);
    return eager;
}

// Decodes chunks [0, eager) and checks all chunks' input checksums on this thread and up to one
// worker per processor, each thread with its own model slot of the `slots` after the state page.
void decode_eager(Byte *base, const Api &calls, const cdp::Header *header, const Native &old,
                  bool parallel, uint32_t eager, uint32_t slots) {
    State *state = state_of(base);
    state->eager = eager;
    state->next_chunk = 0;
    state->failed = 0;
    uint32_t processors = 1;
    if (calls.get_system_info) {
        Byte sys_info[64];
        for (unsigned i = 0; i < sizeof(sys_info); ++i)
            sys_info[i] = 0;
        calls.get_system_info(sys_info);
        const uint32_t n = cdp::read32(sys_info + 32);
        if (n)
            processors = n;
    }
    uint32_t workers = eager < processors ? eager : processors;
    workers = workers < slots ? workers : slots;
    workers = parallel && workers > 1 && calls.create_thread && calls.wait_single && calls.close_handle
                  ? workers - 1
                  : 0;
    void *threads[cdp::max_chunks];
    for (uint32_t i = 0; i < cdp::max_chunks; ++i)
        threads[i] = nullptr;
    uint32_t started = 0;
    for (uint32_t i = 0; i < workers; ++i) {
        void *thread = calls.create_thread(nullptr, 0, chunk_worker,
                                           reinterpret_cast<void *>(uintptr_t(started + 1)), 0, nullptr);
        if (thread)
            threads[started++] = thread;
    }
    take_chunks(base, calls, header, old, 0);
    for (uint32_t i = 0; i < started; ++i) {
        if (calls.wait_single(threads[i], 0xFFFFFFFFu) != 0)
            fail(calls, 37);
        calls.close_handle(threads[i]);
    }
    if (state->failed)
        fail(calls, state->failed);
    if (state->next_chunk < header->chunk_count)
        fail(calls, 23);
}

bool address_in_chunk(Byte *base, const cdp::Header *header, uint32_t index, uintptr_t at) {
    const uintptr_t start = reinterpret_cast<uintptr_t>(image_of(base)) + header->memory_rva;
    return at - start < header->memory_bytes && extent_owner(header, uint32_t(at - start)) == index;
}

// Whether any page of cold chunk `index` is in the working set (K32QueryWorkingSetEx), asked in
// batches through the cold scratch. Unknown counts as yes so idle eviction stays conservative.
bool chunk_resident(Byte *base, const Api &calls, const cdp::Header *header, uint32_t index) {
    if (!calls.query_working_set_ex)
        return true;
    const cdp::Extent *extents = extent_table(header);
    auto *pages = reinterpret_cast<uint64_t *>(cold_scratch(base));
    constexpr uint32_t batch = cdp::workspace_slot / 16;
    Byte *image = image_of(base) + header->memory_rva;
    for (uint32_t i = 0; i < header->extent_count; ++i) {
        if (extents[i].chunk != index)
            continue;
        for (uint32_t done = 0; done < extents[i].bytes / 4096;) {
            uint32_t count = extents[i].bytes / 4096 - done;
            count = count < batch ? count : batch;
            for (uint32_t j = 0; j < count; ++j) {
                pages[j * 2] = reinterpret_cast<uintptr_t>(image + extents[i].offset) + uint64_t(done + j) * 4096;
                pages[j * 2 + 1] = 0;
            }
            if (!calls.query_working_set_ex(self_process, pages, count * 16))
                return true;
            for (uint32_t j = 0; j < count; ++j)
                if (pages[j * 2 + 1] & 1)
                    return true;
            done += count;
        }
    }
    return false;
}

// Decommits cold chunk `index` under the cold lock. Clear `is_decoded` first so any thread that
// faults on this chunk right after `VirtualFree` blocks on the lock and decodes it back cleanly.
void evict_chunk(Byte *base, const Api &calls, const cdp::Header *header, uint32_t index) {
    State *state = state_of(base);
    Byte *image = image_of(base);
    const cdp::Extent *extents = extent_table(header);
    set_decoded(state, index, false);
    for (uint32_t i = 0; i < header->extent_count; ++i) {
        if (extents[i].chunk != index)
            continue;
        if (!calls.virtual_free ||
            !calls.virtual_free(image + header->memory_rva + extents[i].offset, extents[i].bytes, 0x4000))
            fail(calls, 43);
    }
    --state->resident;
    ++state->evictions;
}

// Keeps at most `cap` cold chunks committed: decommits the ones decoded longest ago, never `keep`.
void enforce_cap(Byte *base, const Api &calls, const cdp::Header *header, uint32_t keep) {
    State *state = state_of(base);
    if (!state->cap || state->resident <= state->cap)
        return;
    while (state->resident > state->cap) {
        uint32_t oldest = UINT32_MAX;
        for (uint32_t i = state->eager; i < header->chunk_count; ++i)
            if (i != keep && is_decoded(state, i) &&
                (oldest == UINT32_MAX || state->used[i] < state->used[oldest]))
                oldest = i;
        if (oldest == UINT32_MAX)
            break;
        evict_chunk(base, calls, header, oldest);
    }
}

// Decodes a cold chunk. A thread that faults on a chunk another is already decoding waits for it.
void decode_cold(Byte *base, const Api &calls, const cdp::Header *header, uint32_t index) {
    State *state = state_of(base);
    lock_cold(calls, state);
    bool ok = is_decoded(state, index);
    if (!ok) {
        ok = load_chunk(base, calls, header, native(calls, header), index, 0);
        if (ok) {
            set_decoded(state, index, true);
            ++state->resident;
            ++state->decodes;
            ++state->count[index];
            state->used[index] = ++state->clock;
            enforce_cap(base, calls, header, index);
        }
    }
    unlock_cold(calls, state);
    if (!ok)
        fail(calls, 23);
}

struct ExceptionRecord {
    uint32_t code, flags;
    void *record;
    void *address;
    uint32_t parameters, pad;
    void *information[15];
};
struct ExceptionPointers {
    ExceptionRecord *record;
    void *context;
};

// The cold chunk holding `address`, or UINT32_MAX.
uint32_t cold_chunk(Byte *base, const cdp::Header *header, uintptr_t address) {
    const auto start = reinterpret_cast<uintptr_t>(image_of(base)) + header->memory_rva;
    if (address - start >= header->memory_bytes)
        return UINT32_MAX;
    const uint32_t index = extent_owner(header, uint32_t(address - start));
    return index != UINT32_MAX && index >= state_of(base)->eager ? index : UINT32_MAX;
}

// A cold page starts uncommitted, so its first touch faults, and faults again after an eviction.
// This handler decodes the chunk and lets the instruction run again, before any other handler or
// debugger sees the fault. A read or fetch that finds its chunk decoded raced another thread's
// decode and runs again; a write to a decoded chunk is a real fault, since code is never writable,
// and is passed on.
int32_t cold_fault(ExceptionPointers *info) {
    if (!info || !info->record || info->record->code != 0xC0000005 || info->record->parameters < 2)
        return 0;  // EXCEPTION_CONTINUE_SEARCH
    Byte *base = image_base();
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    State *state = state_of(base);
    const uint32_t index = cold_chunk(base, header, reinterpret_cast<uintptr_t>(info->record->information[1]));
    if (index == UINT32_MAX)
        return 0;
    if (is_decoded(state, index))
        return info->record->information[0] == reinterpret_cast<void *>(1) ? 0 : -1;
    // A fault inside the decode itself is a real fault: waiting would hang instead of crashing.
    if (state->lock && state->owner == calls.current_thread_id())
        return 0;
    decode_cold(base, calls, header, index);
    return -1;  // EXCEPTION_CONTINUE_EXECUTION
}

// Hook::evict. Its own return address protects the caller's chunk.
__attribute__((noinline)) uint32_t cdp_cold_evict(const void *address, uint32_t flags) {
    const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    Byte *base = image_base();
    State *state = state_of(base);
    if (state->phase != 2 || !state->native || !state->event)
        return 0;
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    const uint32_t only = address ? cold_chunk(base, header, reinterpret_cast<uintptr_t>(address)) : UINT32_MAX;
    if (address && only == UINT32_MAX)
        return 0;
    lock_cold(calls, state);
    uint32_t evicted = 0;
    if (state->resident) {
        for (uint32_t i = state->eager; i < header->chunk_count; ++i)
            if ((only == UINT32_MAX || i == only) && is_decoded(state, i) &&
                !address_in_chunk(base, header, i, caller) &&
                !((flags & cdp::evict_idle) && chunk_resident(base, calls, header, i))) {
                evict_chunk(base, calls, header, i);
                ++evicted;
            }
    }
    unlock_cold(calls, state);
    return evicted;
}

uint32_t cdp_cold_decodes(const void *address) {
    Byte *base = image_base();
    State *state = state_of(base);
    if (state->phase != 2)
        return UINT32_MAX;
    const Api &calls = api(base);
    const uint32_t index = cold_chunk(base, metadata(base, calls), reinterpret_cast<uintptr_t>(address));
    return index == UINT32_MAX ? UINT32_MAX : __atomic_load_n(&state->count[index], __ATOMIC_RELAXED);
}

void cdp_cold_status(cdp::ColdStatus *out) {
    Byte *base = image_base();
    State *state = state_of(base);
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    if (state->event)
        lock_cold(calls, state);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < header->extent_count; ++i) {
        const cdp::Extent &piece = extent_table(header)[i];
        if (lazy(header, piece.chunk) && is_decoded(state, piece.chunk))
            bytes += piece.bytes;
    }
    out->flags = header->flags;
    out->cold_chunks = header->chunk_count - state->eager;
    out->resident = state->resident;
    out->cap = state->cap;
    out->decodes = state->decodes;
    out->evictions = state->evictions;
    out->suspended = 0;
    out->pad = 0;
    out->resident_bytes = bytes;
    out->stub = base;
    out->native = image_of(base);
    if (state->event)
        unlock_cold(calls, state);
}

// A detached image's static TLS. Windows built its template, and the main thread's copy, from the
// packed TLS directory, whose pointers it relocated for the packed image; they must point into the
// native one. Each DIR64 fixup inside the native template is moved by the distance between the two,
// first in the packed template (so every thread created later copies the right values) and then in
// the main thread's own block. Runs at cdp_entry before any native thread exists.
void move_tls(const Api &calls, Byte *stub, Byte *image, const Native &old) {
    const Byte *optional = stub + cdp::read32(stub + 60) + 24;
    const uint32_t packed_tls = cdp::read32(optional + 112 + 9 * 8);
    if (!old.directory(9) || !packed_tls)
        return;
    Byte *packed = reinterpret_cast<Byte *>(cdp::read64(stub + packed_tls));
    const uint64_t length = cdp::read64(stub + packed_tls + 8) - cdp::read64(stub + packed_tls);
    const uint64_t native_start = cdp::read64(image + old.directory(9)) - reinterpret_cast<uintptr_t>(image);
    if (length > 65536 || native_start > old.size || length > old.size - native_start)
        fail(calls, 46);
    const uint64_t delta = uint64_t(reinterpret_cast<uintptr_t>(image) - reinterpret_cast<uintptr_t>(stub));
    const uint32_t index = state_of(stub)->tls_slot;
    Byte **slots = nullptr;
    __asm__("movq %%gs:0x58,%0" : "=r"(slots));
    Byte *self_block = slots ? slots[index] : nullptr;
    uint32_t previous = 0;
    if (length && (!calls.virtual_protect || !calls.virtual_protect(packed, size_t(length), 4, &previous)))
        fail(calls, 46);
    uint32_t at = old.directory(5), end = at + old.directory_bytes(5);
    while (at + 8 <= end) {
        const uint32_t page = cdp::read32(image + at), size = cdp::read32(image + at + 4);
        for (uint32_t i = 8; i < size; i += 2) {
            const uint16_t item = cdp::read16(image + at + i);
            const uint64_t target = page + (item & 4095);
            if (!(item >> 12) || target < native_start || target + 8 > native_start + length)
                continue;
            const uint64_t offset = target - native_start;
            const uint64_t moved = cdp::read64(packed + offset) + delta;
            cdp::write64(packed + offset, moved);
            if (self_block && cdp::read64(self_block + offset) + delta == moved)
                cdp::write64(self_block + offset, moved);
        }
        at += size;
    }
    if (length) {
        uint32_t ignored = 0;
        calls.virtual_protect(packed, size_t(length), previous, &ignored);
    }
}

// Applies `protection` to [rva, rva + bytes) of the native image except its cold chunks, which are
// not committed.
void protect_resident(const Api &calls, const cdp::Header *header, Byte *image, uint32_t eager, uint32_t rva,
                      uint32_t bytes, uint32_t protection) {
    const cdp::Extent *extents = extent_table(header);
    uint32_t cursor = rva;
    const uint32_t end = rva + bytes;
    for (uint32_t i = 0; i < header->extent_count && cursor < end; ++i) {
        const uint32_t low = header->memory_rva + extents[i].offset, high = low + extents[i].bytes;
        if (extents[i].chunk < eager || high <= cursor)
            continue;
        if (low >= end)
            break;
        if (low > cursor)
            permission(calls, image + cursor, low - cursor, protection);
        cursor = high;
    }
    if (cursor < end)
        permission(calls, image + cursor, end - cursor, protection);
}

// A detached image's native memory: reserved whole and committed except the cold chunks.
Byte *reserve_native(const Api &calls, const cdp::Header *header, const Native &old, bool cold) {
    void *address = calls.virtual_alloc ? calls.virtual_alloc(nullptr, old.size, 0x2000, 1) : nullptr;
    if (!address)
        fail(calls, 47);
    Byte *image = static_cast<Byte *>(address);
    const cdp::Extent *extents = extent_table(header);
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < header->extent_count; ++i) {
        const uint32_t low = header->memory_rva + extents[i].offset;
        if (cold && lazy(header, extents[i].chunk)) {
            if (!commit(calls, image + cursor, low - cursor))
                fail(calls, 47);
            cursor = low + extents[i].bytes;
        }
    }
    if (!commit(calls, image + cursor, old.size - cursor))
        fail(calls, 47);
    copy_bytes(image, reinterpret_cast<const Byte *>(header + 1), header->native_header_bytes);
    return image;
}

// Returns true when this call restored the image, false when it was already restored.
bool initialize(Byte *base, const Api &calls, const cdp::Header *header, const Native &old,
                bool parallel) {
    State *state = state_of(base);
    if (state->phase == 2)
        return false;
    if (state->phase)
        fail(calls, 19);
    state->phase = 1;
    if (old.size != header->memory_rva + header->memory_bytes)
        fail(calls, 21);
    const bool detached = (header->flags & cdp::detached) != 0;
    uint32_t tls_index = 0;
    if (header->tls_index_rva) {
        if (!extent(header->tls_index_rva, 4, old.size))
            fail(calls, 22);
        tls_index = detached ? state->tls_slot : cdp::read32(base + header->tls_index_rva);
    }
    for (unsigned i = 0; i < old.count; ++i) {
        const Byte *section = old.sections + i * 40;
        const uint32_t rva = cdp::read32(section + 12), raw = cdp::read32(section + 16);
        if (rva < header->memory_rva || !extent(rva, raw, old.size))
            fail(calls, 24);
    }
    const uint32_t eager = validate_tables(calls, header, old.dll);
    // One model slot per thread that decodes at start-up, at most one per eager chunk; cold chunks
    // decode one at a time in the first (pack.py, workspace_bytes).
    const uint32_t slots = eager ? eager : 1;
    if (!extent(cdp_anchor.workspace, 4096 + slots * cdp::workspace_slot, image_size(base)))
        fail(calls, 5);
    const bool cold = eager < header->chunk_count;
    const bool able = calls.virtual_alloc && calls.virtual_free && calls.add_handler &&
                      calls.create_event_w && calls.wait_single && calls.set_event && calls.reset_event &&
                      calls.current_thread_id;
    if (cold && able && !state->event) {
        state->event = calls.create_event_w(nullptr, 1, 0, nullptr);
        if (!state->event)
            fail(calls, 39);
    }
    if (detached) {
        state->native = reserve_native(calls, header, old, cold && able);
        state->native_size = old.size;
    }
    Byte *image = image_of(base);
    state->cap = header->cold_cap;
    decode_eager(base, calls, header, old, parallel, cold && able ? eager : header->chunk_count, slots);
    size_t cursor = sizeof(cdp::Header) + header->native_header_bytes;
    for (unsigned i = 0; i < header->gap_count; ++i) {
        if (cursor > header->metadata_bytes || header->metadata_bytes - cursor < 8)
            fail(calls, 25);
        const uint32_t bytes = cdp::read32(reinterpret_cast<const Byte *>(header) + cursor + 4);
        cursor += 8;
        if (bytes > header->metadata_bytes - cursor)
            fail(calls, 25);
        cursor += bytes;
    }
    if (cursor > header->metadata_bytes ||
        cursor + size_t(header->copy_count) * 12 + size_t(header->chunk_count) * sizeof(cdp::Chunk) +
                size_t(header->extent_count) * sizeof(cdp::Extent) !=
            header->metadata_bytes)
        fail(calls, 26);
    const auto *copies = reinterpret_cast<const Byte *>(header) + cursor;
    const uint32_t stub_size = image_size(base);
    for (unsigned i = 0; i < header->copy_count; ++i) {
        const uint32_t source = cdp::read32(copies + i * 12),
                       destination = cdp::read32(copies + i * 12 + 4);
        const uint32_t bytes = cdp::read32(copies + i * 12 + 8);
        // Sources are the packed image's own resources: past CDP0 when attached.
        if (destination < header->memory_rva || !extent(destination, bytes, old.size) ||
            (!detached && source < old.size) || !extent(source, bytes, stub_size))
            fail(calls, 27);
        for (uint32_t j = 0; j < bytes; ++j)
            image[destination + j] = base[source + j];
    }
    relocate(image, calls, header, old, UINT32_MAX, state->eager);
    if (header->tls_index_rva)
        cdp::write32(image + header->tls_index_rva, tls_index);
    imports(image, state, calls, old, detached);
    if (header->hook_rva) {
        if (!extent(header->hook_rva, sizeof(cdp::Hook), old.size) || header->hook_rva % 8)
            fail(calls, 48);
        auto *hook = reinterpret_cast<cdp::Hook *>(image + header->hook_rva);
        for (unsigned i = 0; i < 16; ++i)
            if (hook->magic[i] != cdp::hook_magic[i])
                fail(calls, 48);
        hook->version = cdp::hook_version;
        hook->bytes = sizeof(cdp::Hook);
        hook->evict = cdp_cold_evict;
        hook->decodes = cdp_cold_decodes;
        hook->status = cdp_cold_status;
    }
    if (old.directory_bytes(3)) {
        if (!calls.add_functions || old.directory_bytes(3) % 12 ||
            !extent(old.directory(3), old.directory_bytes(3), old.size) ||
            !calls.add_functions(image + old.directory(3), old.directory_bytes(3) / 12,
                                 reinterpret_cast<uintptr_t>(image)))
            fail(calls, 28);
    }
    if (detached) {
        move_tls(calls, base, image, old);
        permission(calls, image, header->memory_rva, 2);
    }
    protect_resident(calls, header, image, state->eager, header->memory_rva, header->memory_bytes, 2);
    for (unsigned i = 0; i < old.count; ++i) {
        const Byte *section = old.sections + i * 40;
        const uint32_t rva = cdp::read32(section + 12), flags = cdp::read32(section + 36);
        const uint32_t virtual_bytes = cdp::read32(section + 8), raw = cdp::read32(section + 16);
        const size_t bytes =
            (size_t(virtual_bytes > raw ? virtual_bytes : raw) + 4095) & ~size_t(4095);
        if (!extent(rva, bytes, old.size) || ((flags & 0xa0000000) == 0xa0000000))
            fail(calls, 29);
        protect_resident(calls, header, image, state->eager, rva, uint32_t(bytes),
                         flags & 0x20000000   ? 0x20
                         : flags & 0x80000000 ? 4
                                              : 2);
    }
    // The handler must exist before a cold page can run. The pages are not committed, so their
    // first touch faults whatever kind of access it is.
    if (cold && able && !calls.add_handler(1, reinterpret_cast<void *>(&cold_fault)))
        fail(calls, 39);
    state->phase = 2;
    // A cold chunk reuses the first model slot when it decodes, so the slots stay writable then.
    if (!cold || !able)
        permission(calls, base + cdp_anchor.workspace + 4096, slots * cdp::workspace_slot, 1);
    if (!calls.flush_icache || !calls.flush_icache(self_process, image, old.size))
        fail(calls, 30);
    return true;
}

void tls_callbacks(Byte *base, const Api &calls, const Native &old, uint32_t reason,
                   void *reserved) {
    if (!old.directory(9))
        return;
    if (!extent(old.directory(9), 40, old.size))
        fail(calls, 31);
    const uint64_t address = cdp::read64(base + old.directory(9) + 24);
    if (!address)
        return;
    const uint64_t rva = address - reinterpret_cast<uintptr_t>(base);
    if (rva > UINT32_MAX)
        fail(calls, 32);
    uint32_t at = uint32_t(rva);
    for (unsigned i = 0; i < 1024; ++i, at += 8) {
        if (!extent(at, 8, old.size))
            fail(calls, 32);
        const uint64_t callback = cdp::read64(base + at);
        if (!callback)
            return;
        if (callback < reinterpret_cast<uintptr_t>(base) ||
            callback - reinterpret_cast<uintptr_t>(base) >= old.size)
            fail(calls, 33);
        reinterpret_cast<Callback>(uintptr_t(callback))(base, reason, reserved);
    }
    fail(calls, 34);
}
} // namespace

// Windows holds every new thread until process initialization ends, so an EXE cannot wait for
// decoding threads in its process-attach TLS callback. It records the callback's argument and
// restores the image at the entry point instead, then runs the native process-attach callbacks
// there, still before any other native code. A DLL restores itself here, on this thread alone.
extern "C" __declspec(dllexport) void cdp_tls(void *, uint32_t reason, void *reserved) {
    Byte *base = image_base();
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    const Native old = native(calls, header);
    if (reason == 1) {
        if (old.dll)
            initialize(base, calls, header, old, false);
        else
            state_of(base)->reserved = reserved;
    }
    Byte *image = image_of(base);
    if (state_of(base)->phase == 2)
        tls_callbacks(image, calls, old, reason, reserved);
    if (reason == 0 && !reserved && old.directory_bytes(3) && calls.delete_functions)
        calls.delete_functions(image + old.directory(3));
}

extern "C" __declspec(dllexport) uint32_t cdp_entry(void *handle, uint32_t reason, void *reserved) {
    Byte *base = image_base();
    const Api &calls = api(base);
    const auto *header = metadata(base, calls);
    const Native old = native(calls, header);
    if (initialize(base, calls, header, old, !old.dll) && !old.dll)
        tls_callbacks(image_of(base), calls, old, 1, state_of(base)->reserved);
    Byte *image = image_of(base);
    const uint32_t entry = cdp::read32(old.optional + 16);
    if (!entry)
        return 1;
    if (!extent(entry, 1, old.size))
        fail(calls, 35);
    using Entry = uint32_t (*)(void *, uint32_t, void *);
    return reinterpret_cast<Entry>(image + entry)(handle, reason, reserved);
}
