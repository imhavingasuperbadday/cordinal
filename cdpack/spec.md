# CDP1: cordinal's independent PE64 packing format

Version 5, 2026-12-02: replaces the LZMA stream codec and in-place branch filter with CDX, a
custom PE64-aware codec (LZ + 10-bit split rANS + x64 rel32 stream splitting + `.pdata`
delta-varint), shrinking `workspace_slot` from 32 KiB to 12 KiB, cutting startup and cold-chunk
decode time by ~3x, and overlapping startup chunk input checksums across worker threads.
Version 4, 2026-11-24: an EXE with cold code is restored into private memory of
its own, so cold chunks can be decommitted and decoded again (see "Detached images"); the header
gains `flags`, `hook_rva` and `cold_cap`.
Version 3, 2026-11-09: chunks may leave out whole zero pages (see "Zero pages"), and code the
profile marks cold is decoded on first use (see "Code decoded on demand").
Version 2, 2026-11-04, was first used for the 0.1.5 release; version 1, 2026-10-23, had a single stream.

This specification is independent of UPX. Integer fields are little endian. Only AMD64 PE32+
images with 4096-byte section alignment and ordinary imports, resources, DIR64 relocations,
TLS, x64 unwind information and delay imports are accepted. Signed, managed and CFG-instrumented
images are rejected until those contracts have dedicated tests. Unsupported inputs fail before
writing an executable. The native subsystem and DLL characteristics are retained.
Delay imports need no loader support: the image's own helper reaches each descriptor through the
thunk that calls it and writes the module handle and IAT slot, which are ordinary relocated image
data. Every descriptor must hold RVAs inside the image, with its handle and IAT in writable
sections, and a load configuration that asks for protected delay-load IATs is refused, because that
helper would read the packed headers. The packed headers leave the delay-import directory out; the
reconstructed native image keeps it.
The initial profile leaves the packed load-config directory empty and accepts only the tested
default MSVC configuration without OS-managed CFG/SEH/EH-continuation tables. The original load
configuration remains byte-identical in the reconstructed native image; the native CRT initializes
its security cookie. Additional load-config features need their own implementation and tests.

An attached packed image reserves the original section RVAs in a writable, non-executable `CDP0`
BSS section; a detached one restores them elsewhere (see "Detached images"). `CDPX` contains only
our compiled loader and decoder, RX from mapping onward. `CDP1` contains the versioned metadata, preserved native headers/file gaps, resource-copy records, the
chunk table, the extent table and the chunks' raw packed streams. A relocated `.rsrc` exposes every original resource name; only RCDATA may
refer to initially empty native-image memory. Non-RCDATA payloads remain file-backed and unchanged.
`CDPW` provides a 4096-byte state page and one 12288-byte (`workspace_slot`) decoder workspace per
eager chunk (at least one): the loader starts no more decoding threads than that, and cold chunks
decode one at a time in the first. A small
`.reloc` describes the packed TLS directory's VA fields. The packed overlay is copied verbatim.
The packed import directory starts with the loader's own documented `kernel32.dll` imports and adds
one existing function from each remaining native dependency, so Windows loads those modules and binds
the loader's IAT before TLS dispatch. The IAT directory covers exactly the bound `FirstThunk` arrays
(with read-only `OriginalFirstThunk` arrays preceding them): without it, Windows makes the whole
section holding them writable while it binds them, and every page of `CDP1` becomes private memory
instead of staying shared with the file. The loader image itself has no imports, CRT, heap, base
relocations, writable globals or executable stack; the packer writes the bound stub IAT's RVA into
`cdp_anchor`.

Each chunk begins with a 1-byte transform flags header (`chunk_x64_split`, `chunk_jmp_varint`,
`chunk_pdata_delta`) followed by varint stream lengths and one or more CDX streams. A CDX stream
decodes in independent blocks (typically 64 KiB) sharing a cross-block LZ window and four repeat
offsets, using 10-bit split rANS (`M=1024`, 4-way interleaved bulk literals or 4-context x64/data
models), a 192-symbol combined sequence token, 8-bit split short/long offset slot models, 4-bit
alignment models, and Elias-gamma bit-packed frequency tables; uncompressed (`lm=6`) and pure
4-way rANS (`lm=5,7`) blocks are also supported. The stream decoder must consume its entire declared
input, produce its exact declared output, and end with every rANS state at `kRansL` and every
bit-reader byte consumed. Distances must refer to initialized output and matches may never cross its
end. There is no partial-output success and no readable padding contract. The API accepts a
caller-owned, 4-byte-aligned `cdp::Models` workspace (11,416 bytes, inside the 12 KiB slot); it
allocates nothing.

Before compression, profile 2 applies two exact reversible PE64 transforms per chunk extent:
- **Executable extents (`chunk_x64_split`)**: splits recognized x64 disp32 fields (`E8` call, `E9`
  and `0F 80..8F` near jumps, `FF 15/25` indirect calls/jumps, and RIP-relative `mod=00 r/m=101`
  memory operands across REX, non-REX, `0F`, and SSE prefixes) out of the instruction body into
  separate `call` (RVA), `jmp` (signed disp32, optionally zigzag-varint), and `rip` (RVA) streams.
  Scanning skips each complete recognized instruction and the decoder reconstructs with an 8-byte
  SWAR prefilter using the exact same scanner, so embedded false matches invert byte for byte.
- **`.pdata` extents (`chunk_pdata_delta`)**: encodes each 12-byte `RUNTIME_FUNCTION` record as
  three varint streams (`begin - prev_end`, `end - begin`, `zigzag(unwind - prev_unwind)`).
Other non-executable sections are stored unmodified. File-backed visible resource payloads are zeroed
in the compressed memory image and restored from `.rsrc` after decoding. Each chunk's `adler` covers
the reconstructed native extent bytes before DIR64 relocation; `input_adler` covers the compressed
chunk payload.

The loader finds its configuration and bound `kernel32.dll` IAT through `cdp_anchor` by RIP-relative
addressing; it does not walk the PEB, hash export tables or patch `ntdll`.
It expands into writable non-executable pages, checks framing/checksum, reverses the filter,
copies resources, applies native relocations, resolves native imports and restores the OS TLS
index. It applies each native section's recorded permissions, leaving gaps read-only, and flushes
the instruction cache before invoking any original callback or entry point. All errors terminate
the process before control enters restored code. No user-mode write makes a page both writable and
executable; a cold chunk (below) is written while it is neither and is executable only afterwards.
TLS dispatch handles process/thread attach and detach; DLL entry dispatch preserves its arguments.
The probability workspace lives outside the stack. Compiler stack-usage reports are build outputs.
The OS-visible TLS template includes its own DIR64 fixups, independently of the restored native
template. Static TLS indexes survive decompression, and per-thread initialization uses that template.

The host verifier uses our decoder (`decode.exe`) to rebuild the original file from its memory image,
saved headers/gaps and original section table. Full-file SHA-256 equality is mandatory before
publishing, as are resource payloads, section order/RVAs, flags and overlay equality. The build-time
encoder (`encode.exe`, C++20 host tool built alongside `loader.exe`) self-verifies every compressed
chunk through the same freestanding `stream.h` and `filter.h` decoder before writing it; the packed
player contains only our decoder and Windows-system calls.

## Chunks, extents and threads

Version 3 cut the memory image into 1 to 64 chunks (`Header::chunk_count`), each an independent
stream with its own Adler-32 (`adler`) and compressed-input Adler-32 (`input_adler`). A chunk's
output is a list of page-aligned runs of
the image: the extent table (`Header::extent_count`) names, for each run, its offset from
`memory_rva`, its length and its chunk. The table is sorted by offset and the runs never overlap, so
a chunk may cover several runs separated by pages it leaves out; its output is the runs' bytes in
offset order. Chunks are in input order: their compressed streams are contiguous and cover the
stream exactly.

An extent never crosses a section, so it is entirely code, entirely `.pdata`, or entirely other data.
The packer transforms each extent on its own when compressing it, and the loader reverses each one
the same way, so a cut may fall anywhere and no chunk depends on a neighbour's transform state. The
verifier likewise reverses one extent at a time and the full-file hash proves every boundary.

At start-up, worker threads verify every chunk's `input_adler` in parallel with eager chunk
decoding; damage anywhere in the compressed stream still terminates the process before any native
code runs. Images of 1 MiB or more get four chunks decoded at start-up, balanced by each region's
estimated compressed size. The entry point starts one thread per chunk, up to the processor count from
`GetSystemInfo`, with `CreateThread`; every thread, the entry thread included, takes chunks through
an atomic counter, each with its own workspace slot, and the entry thread waits for the others before
restoring linkage. A thread that cannot be created leaves its chunks to the rest. Worker threads run
only loader code and return normally; their attach and detach reach the TLS callback while
initialization is still in progress, so no native callback sees them. The entry point then runs the
native process-attach TLS callbacks with the recorded argument, before the native entry point. A DLL
decodes its chunks in turn in its process-attach TLS callback, as in version 1, and never carries
cold chunks (below).

## Zero pages

Pages that no extent covers are zero, start and end on page boundaries, and lie outside code,
resource-copy destinations and relocation targets. `CDP0`, or a detached image's committed private
memory, is demand-zero, so the loader never writes them and they stay out of the working set until
the program touches them, as in a native image. The
packer leaves out every zero page outside code sections, resource-copy destinations and
relocation targets; in cordinal's player that is `.data`'s uninitialized tail (13 pages on
November 30, 2026; a 16-page floor until then left it in). `memory_adler`
still covers the whole image with its zeros. The verifier fills each gap with zeros, rejects one
inside code, and the full-file hash proves the rest.

## Code decoded on demand

`tools/make-code-profile.py` runs the memory-budget scenarios against the native player under a
debugger that breaks once on each function's first byte, and writes, for each function that ran, the
FNV-1a hash of the function's object file and decorated name. A line may also give hex byte ranges
of the function to keep eager (`start:end,...`); without them the whole function is. cordinal's build
links the listed functions first, so they fill as few pages as possible. The packer looks those
hashes up in the linker map of the image being packed, so the profile survives a relink and code
moving. Every executable page no listed range covers is cold; the packer keeps both pages eager when
a relocation crosses a page boundary between them, then groups the rest into blocks of about 256 KiB
(`LAZY_BLOCK`), each a lazy
chunk (`Chunk::flags & lazy`). A hash the map no longer has is a function that changed since the
profile was taken: its pages stay cold and are decoded when they first run, which costs one fault,
never correctness. Without a profile and a map every chunk is eager, and a DLL never has cold code
because the unload would take away the code its handler points at.

Cold chunks need a detached image (below). The loader decodes the eager chunks at start-up, leaves
each cold chunk's extents reserved but not committed, and registers a vectored exception handler
before any native code runs. The handler decodes the chunk on its first page touch, a read, a write
or an instruction fetch, before any other handler in the process sees the fault, and returns
continue-execution. One cold chunk decodes or is evicted at a time behind a lock; a thread that
faults on a chunk another is decoding waits and runs again. A write to a decoded chunk is a real
fault, since code is never writable, and is passed on. The chunk's pages are committed read-write
for the copy (so DEP/NX still faults any concurrent execution attempt onto the cold lock), then made
execute-read and flushed before the chunk is marked decoded, so W^X holds throughout and no threads
are suspended.

The loader allocates a scratch buffer for a chunk's output, scatters its extents from that buffer
and releases it; the decode API itself still allocates nothing. A lazy chunk applies the DIR64
fixups that fall inside it when it is decoded, with the relocation table already in the image. Data
sections, `.pdata`, `.rsrc` and `.reloc` are never cold: a system call that reads or writes an
uncommitted page, such as `ReadFile` into a buffer, fails with an access-violation status instead
of raising a fault the handler can see. If the system calls the handler needs are missing, the
loader decodes every chunk at start-up instead; that costs the memory the cold pages save but is
otherwise the same image.

## Detached images

An image is detached when it has cold code, or when the packer is asked to (`--detach`, which
cordinal's test companion uses so its self-test runs on this layout); `Header::flags & detached`
says so, and a DLL never is. A detached packed image has no `CDP0`: `CDPX` starts at RVA 4096, and
the packed sections keep none of the native RVAs. Its exception directory is empty. If the image has
RCDATA resources, a read-only uninitialized `CDPZ` section spans the largest RCDATA payload so those
entries stay inside the packed image bounds and read as zeros from the file, costing no commit.
Windows writes the TLS index into the state page (`State::tls_slot`).

Written image pages cannot be given back: `VirtualFree` refuses image memory, and `MEM_RESET`,
`DiscardVirtualMemory` and `OfferVirtualMemory` return `ERROR_USER_MAPPED_FILE`. So the loader
restores a detached image into private memory instead. It reserves the native image size wherever
Windows places it (the image is relocated there with its DIR64 fixups), commits the native headers,
every eager extent and the zero pages, and leaves cold extents reserved. The packed image stays
mapped and untouched: `CDP1` and `.rsrc` remain shared with the file.

Rather than mutating `PEB::ImageBaseAddress`, `LDR_DATA_TABLE_ENTRY`, `ntdll`'s module tree or
write-protected `.mrdata` (which depends on undocumented internals and triggers Windows Defender's
behavioral defense-evasion heuristics), the loader keeps Windows' process and `ntdll` structures
completely untouched. Unwind metadata is registered through documented `RtlAddFunctionTable`, and
when binding the native image's own IAT, the loader wraps `RtlPcToFileHeader`, `GetModuleHandle*`,
`GetModuleHandleEx*`, `GetModuleFileName*`, `FindResource*`, `LoadResource` and `SizeofResource`
so the native image's own module-identity, C++ exception (`_CxxThrowException` / `__CxxFrameHandler*`
in static `libvcruntime`) and RCDATA resource lookups resolve to the native base while `GetModuleFileName`
of the native handle forwards to the real packed module in `LDR`.

Windows built the static TLS template, and the main thread's block, from the packed TLS directory,
with pointers relocated for the packed image. Before any native code or thread runs, each DIR64
fixup inside the native template is moved by the distance between the two images, in the packed
template (so every thread created later copies the right values) and in the main thread's block.

A decoded cold chunk can be decommitted again, and then faults back and decodes again, the same
bytes with the same fixups. Its pages leave the working set and the commit charge at once, with no
pagefile write. The loader clears the chunk's decoded flag before calling `VirtualFree(MEM_DECOMMIT)`
under the cold lock without suspending other threads: a thread whose instruction or return address
lies in an evicted chunk faults it straight back in and continues cleanly. Eviction never drops the
chunk its own caller returns into. Two things evict:

- **The program**, through the hook. A native image may hold one `Hook` (`src/format.h`) in
  writable data, which the packer finds by its 16-byte magic (`Header::hook_rva`) and the loader
  fills in: `evict(address)` decommits the chunk holding `address`, or every idle one for null;
  `decodes(address)` counts a chunk's decodes; `status` reports the counts, the resident cold bytes
  and both images' bases. cordinal calls `evict(nullptr)` from its idle trim (`src/app_memory.cpp`).
- **The cap.** `Header::cold_cap`, when not zero, is the most cold chunks committed at once; a
  decode beyond it decommits the one decoded longest ago. It is zero, no cap, unless the packer is
  given `--cold-cap`: the loader cannot see which chunks are in use, only which ran first, so a cap
  smaller than a working set would decode the same chunks over and over.

`pe_fixture.cpp` checks a detached image's module identity (`MEM_PRIVATE` code,
`GetModuleHandle`, `GetModuleFileName`, `GetModuleHandleEx(FROM_ADDRESS)`, `RtlPcToFileHeader`)
and its static TLS on a new thread. With one cold chunk per page it checks a never-touched chunk is
`MEM_RESERVE` and not resident; that a call decodes it execute-read; that an eviction makes it
`MEM_RESERVE` again and lowers both the private working set and the commit charge by at least its
size; that the next call decodes it a second time; that a thread blocked inside a cold function
returns through its evicted page; and the cap's order.

Metadata layouts are declared in `src/format.h`; the packer writes every field explicitly and
the loader checks the version, extents and checksum before using them. `CDP1` is deliberately
incompatible with stock UPX; stock rejection is tested, not presented as UPX interoperability.
