# cdpack: what will be improved

cdpack packs the Windows release of cordinal from 0.1.5 on. This is the work still ahead of it,
roughly in order. Measurements are from November 4, 2026, on the 0.1.5 player (a 4,288,512-byte
native image) on a Windows 11 machine; the stock UPX 5.2.1 build of the same image is the reference.

## Where it stands

| | Stock UPX | cdpack (format 2) |
|---|---:|---:|
| Player bytes | 1,725,952 | 1,630,720 |
| Launch and exit | 42.2 ms | 35.8 ms |
| First paint | about 116 ms | about 111 ms |
| Idle private memory | 14.7 MB | 16.1 MB |

Item 1 has newer memory figures. Every pack is verified byte for byte against the original file before it is published, and the
loader refuses to run anything whose checksums do not match.

## 1. Memory

A packed player keeps its decoded image as private memory, which a native one shares with the file.
Measured November 9, 2026 with `cordinal-test.exe --memory-report` on one native player
(4,601,344 bytes, a 5.21 MiB image). `program` is the image's private memory: 3.09 MB at an empty
start and 3.11 MB while playing with code on demand, and 4.48 MB in every scenario before it.

| Same native player | `program` | Player bytes |
|---|---:|---:|
| format 2 | 6.71 MB | 1,731,072 |
| with the IAT directory | 5.21 MB | 1,731,072 |
| format 3 (zero pages left out) | 4.48 MB | 1,735,168 |
| format 3 with code decoded on demand | 3.09 MB | 1,823,232 |
| unpacked | 0.10 MB (1.9 to 2.3 MB resident, shared) | 4,601,344 |

The window appears in 35.6 ms with code on demand, 40.8 ms with every chunk eager and 20.8 ms
unpacked (median of five starts on this machine). Format 2 and the IAT build measured 39.4 and
38.5 ms by the older launch-and-exit method, so those two are not directly comparable.

- **The 1.3 MB above stock was `CDP1`.** The packed image had no IAT directory, so while binding
  its few imports Windows made the whole section writable, and all 1.5 MB of the compressed stream
  became private, although only three pages differ from the file. An IAT directory over the thunks
  keeps it shared.
- **Format 3 leaves out zero pages.** The decoder wrote `.data`'s uninitialized tail (207 pages)
  as zeros. Chunks now skip such runs, which stay demand-zero (`spec.md`, "Zero pages").
- **Code the profile marks cold stays compressed.** A profile of the functions the scenarios run,
  found again through the linker map, leaves 373 of the 845 `.text` pages cold: 1.46 MB in twelve
  128 KiB blocks that decode on first use (`spec.md`, "Code decoded on demand"). They cost 88 KB
  of file and save 1.39 MB of private memory, and start-up decodes less, so the window appears
  sooner than with every chunk eager. A first version used blocks of consecutive code, which
  decoded 2.75 of 3.30 MB because resident code is scattered over the section; choosing pages by
  function, and suspending the other threads across the copy so a page is never read half-written,
  is what made it pay.
- **Hot code linked first (November 16, 2026).** The profile now lists exactly the functions that
  ran (0.69 of 3.66 MiB, traced with breakpoints, not resident pages), and cordinal's cdpack build
  links them first. Of 938 `.text` pages, 618 stay cold in ten 256 KiB blocks; `program` while
  playing fell from 4.42 to 2.58 MB, and the player grew 17 KB.

- **Cold code is decommitted again (format 4, November 24, 2026).** Written image pages cannot
  be decommitted, so the player is now restored into private memory of its own, which the loader
  tells Windows is the program (`spec.md`, "Detached images"). A cold chunk nothing touched since
  the last idle trim is decommitted before the next one and decodes again on its next use: it leaves
  the commit charge as well as the working set, and is never written to the pagefile. On the player
  of that day (13 cold chunks, 3.3 MB), a second trim decommitted one untouched chunk and lowered
  the commit from 11.71 to 11.29 MB, with no chunk decoded back. The player grew 9 KB (the loader,
  22 to 32 KB).
- **The profile ages more slowly (November 30, 2026).** Two days after a refresh, 7 of 12 cold
  chunks decoded at start-up again: template instances the linker took from another object and
  renumbered lambdas no longer matched. The profile now lists a function by its name alone
  whenever no cold function shares it, unions several traces, and the packer reports how much of
  it matched; with it no cold chunk decodes in any scenario and `program` fell from 4.47 to 2.73 MB.
  Zero pages are left out at any length, and the decoder workspace has one slot per eager chunk
  instead of one per chunk (352 KiB less commit).
- **Custom CDX codec (format 5, December 2, 2026).** Replaced LZMA and the in-place branch filter
  with CDX (optimal-parsed LZ + 10-bit split rANS + x64 rel32 stream splitting + `.pdata` 3-stream
  delta-varint), overlapped startup chunk input checksums across worker threads, and taught
  `write_order` to prefer external-linkage aliases for ICF-folded COMDATs. Measured on the same
  5,962,752-byte native `cordinal.exe` against format 4 LZMA:
  - Packed size: 2,302,464 bytes vs 2,313,728 bytes (-11.3 KB; compressed stream -16.4 KB).
  - Eager decode throughput (1-thread sum): 308.2 MB/s raw / 240.1 MB/s with untransform vs 97.2 MB/s
    LZMA (2.5x to 3.2x faster); 4-thread critical path 3.52 ms vs 8.52 ms.
  - Cold-chunk latency (13 x ~256 KiB): median 1.11 ms raw / 1.50 ms full vs 3.16 ms LZMA, and 0 of
    13 cold chunks decode across all 7 everyday scenarios (`ProfileMatched` 29,484 / 29,484).
  - Launch-to-first-paint (median of 7 runs): 79.1 ms visible / 101.5 ms first-paint vs 111.2 /
    130.7 ms LZMA and 73.0 / 91.8 ms unpacked native (startup overhead cut from +37.8 ms to +9.7 ms).
  - Workspace: 11,416 bytes (`workspace_slot` = 12 KiB, `CDPW` = 52 KiB) vs 32 KiB/slot (132 KiB),
    saving 80 KiB commit; `program` dropped from 4.27 MB (with 6 stale cold chunks) to 2.77 MB.

What stays private is the rest of the image: about 1.25 MB of `.text`, `.rdata` 0.71, `.pdata`
0.20, `.rsrc` 0.15, `.data` 0.10. Next: the hot code still covers about 350 pages for 0.77 MiB.
Almost all of the hot code outside the ordered block has internal linkage, which `/ORDER` can't
place. Evaluated 128 KiB and 64 KiB `--lazy-block` sizes with CDX: they add +40 KB and +97 KB of
disk size, so 256 KiB stays the default.

## 2. Windows 10 and other machines

The loader has been run on Windows 11 only. Next: Windows 10 22H2, a single-core virtual machine
(the loader falls back to decoding chunk after chunk), machines with many cores, and forced ASLR
and other exploit-protection settings, each with the full self-test on the packed build.

## 3. Antivirus and SmartScreen

Windows Defender finds nothing in the packed player, but other products judge unfamiliar packers
harshly and SmartScreen weighs a new file's reputation. Next: scan each release with more engines
before publishing, report false positives to their vendors, and consider signing the release
executable.

## 4. Size

Splitting the image into four independently compressed chunks costs about 60 KB (3.9%); one chunk
would be 1,570,304 bytes. Ideas: cut where few matches cross the boundary instead of only where the
compressed sizes balance, try three chunks on machines' typical core counts, and widen the branch
filter to more x64 instruction forms.

## 5. Start-up speed

Format 5 cut launch-to-first-paint overhead from +37.8 ms (format 4 LZMA) down to +9.7 ms over the
unpacked native player (101.5 ms vs 91.8 ms; window visible at 79.1 ms vs 73.0 ms) by replacing
bit-by-bit LZMA with 10-bit split rANS + SWAR x64 reconstruction and overlapping startup chunk
input checksums across the worker threads. Remaining work: overlap import resolution with eager
decoding if further startup trimming is needed.

## 6. Coverage of Windows features

Images with Control Flow Guard tables, signatures or unusual load configurations are refused rather
than packed. cordinal does not use them today; each needs its own loader support and tests before it
is accepted. Delay-loaded imports are accepted since November 13, 2026 (`spec.md`): the player
delay-loads the DLLs only some features use, and the fixture calls a delay-loaded function from a
cold page.

## 7. Build and review

Release CI builds the packer with a pinned LLVM-MinGW and Python and runs this directory's suite on
every push. Still to come: a reproducible-build check (the same commit gives the same bytes on two
machines), fuzzing the loader's metadata checks, and an outside review of the loader.
