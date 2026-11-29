# Built-in encoders

These are cordinal's original encoders. They are compiled directly into the player; no
separate library, executable or system codec is loaded. Only normative format tables and
shared transforms (`../audio_*_tables.h`, `../audio_mdct.h`) are shared with cordinal's
own decoders.

## Lossless

- `flac_encoder.*`: FLAC (RFC 9639), 4 to 32 bits, 1 to 8 channels, in 4096-frame blocks.
  Chooses per channel among constant, verbatim, fixed and LPC (order 12 or less) prediction,
  with wasted bits, partitioned Rice codes and stereo decorrelation.
- `alac_encoder.*`: Apple Lossless (ALAC) in M4A, 16/20/24/32-bit, 1 to 8 channels, 4096-frame
  blocks, mid/side decorrelation, adaptive integer LPC and Golomb-Rice with zero runs.
- `tta_encoder.*`: True Audio (TTA1), 8/16/24-bit, 1 to 8 channels, fixed predictor, 8-tap
  sign-sign LMS filter, dual-k adaptive Rice coding and seek table with CRC-32.
- `wavpack_encoder.*`: WavPack 4/5 (`.wv`), 8/16/24/32-bit (with `ID_INT32_INFO` +
  `ID_WV_X_BITSTREAM` for 32-bit PCM), 1 to 8 channels, 5-pass stereo / 4-pass mono
  decorrelation, adaptive 3-median Rice coding and block CRCs.
- `ape_encoder.*`: Monkey's Audio (`.ape` v3.99 Normal), 8/16/24-bit, mono or stereo,
  4-tap/5-tap stereo predictor, 16-tap adaptive FIR and Schindler range coder.
- AIFF (`.aiff`) and WAV (`.wav`) lossless PCM muxing live directly in `../cord_export.cpp`.

## Lossy

- `mp3_encoder.*`: MPEG-1 Layer III, 32/44.1/48 kHz, mono or stereo, standard CBR bitrates.
- `aac_lc_encoder.*`: AAC-LC, 24/32/44.1/48 kHz, mono or stereo, ADTS or raw access-unit
  output with optional `ID_FIL` extension payloads.
- `he_aac_encoder.*`: HE-AAC v1 (SBR) and HE-AAC v2 (SBR + Parametric Stereo) over the
  24 kHz AAC-LC core, 48 kHz stereo: 64-band complex QMF analysis, 64-tap linear-phase 2:1
  decimator, SBR envelope/noise-floor extraction, 20-band PS IID/ICC coding and explicit
  hierarchical MPEG-4 `AudioSpecificConfig`.
- `opus_encoder.*`: Opus (RFC 6716 CELT-only fullband), 48 kHz, 20 ms frames, mono or stereo,
  32..510 kbit/s, gapless 120-sample overlap priming for both WebM (`.webm`) and Ogg Opus
  (`.opus`, RFC 7845).
- `vorbis_encoder.*`: Ogg Vorbis I (`.ogg`), 48 kHz stereo, 2048-sample long blocks, Floor 1
  Bark curve, polar stereo coupling and ternary dim-4 cascaded VQ residue coding.
- `ac3_encoder.*`: AC-3 (bsid=8, `.ac3`) and E-AC-3 (bsid=16, `.eac3`), ETSI TS 102 366,
  48 kHz stereo, KBD alpha=5 MDCT, adaptive D15/D25/D45 exponents, exact ETSI bit-allocation
  rate control, grouped/symmetric mantissas and CRC-1/CRC-2.
- `wma_encoder.*`: WMA Standard v2 (`0x0161`, `.wma` in ASF), 48 kHz stereo, fixed 2048-sample
  blocks, mid/side stereo, perceptual VLC differential exponents and run/level Huffman coding.
- `mpc_encoder.*`: Musepack SV8 (`MPCK`, `.mpc`), 48 kHz stereo, 32-band MPEG-1 polyphase
  analysis filterbank, mid/side stereo, 3-part scale factors, perceptual resolution allocation
  and gapless SV8 packet framing.
- `bitwriter.h`: MSB-first (`BitWriter`) and LSB-first (`LsbBitWriter`) bit writers.

The encoder code is part of cordinal and is covered by the repository's GPL-3.0 license. The
Windows executable embeds that notice as RCDATA; Linux packages and CMake installations include
the same repository license.
