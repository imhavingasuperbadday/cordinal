// Declarations for the audio SIMD kernels. The SSE2 baseline implementations are
// always available; the AVX2/FMA versions live in the AVX2 translation unit and
// are only called after FastAudioKernels() returns true.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

namespace nativeaudio {
// NaN/infinity tests by exponent bits. MSVC's std::isfinite(float) is an out-of-line CRT
// call, which cost several percent of a decoder that checks every output sample.
inline bool Finite(float v) { uint32_t b; memcpy(&b,&v,4); return (b&0x7F800000u)!=0x7F800000u; }
inline bool AllFinite(const float* v,size_t n) {
    const __m128i exponent=_mm_set1_epi32(0x7F800000);
    __m128i bad=_mm_setzero_si128();
    size_t i=0;
    for (;i+4<=n;i+=4) bad=_mm_or_si128(bad,_mm_cmpeq_epi32(_mm_and_si128(_mm_loadu_si128((const __m128i*)(v+i)),exponent),exponent));
    bool ok=!_mm_movemask_epi8(bad);
    for (;i<n;++i) ok&=Finite(v[i]);
    return ok;
}
// Magnitudes raised to 4/3 for AAC (0..8191) and MP3 (0..8206).
const float* InverseQuantPowers();

// x64's SSE2 path is always available. AVX2/FMA is entered only after checking
// CPU support and Windows' preservation of the YMM register state.
#ifdef CORDINAL_AUDIO_NO_AVX2
inline bool FastAudioKernels() { return false; }
inline bool FastCrcKernel() { return false; }
#else
bool FastAudioKernels();
// FastAudioKernels() and carry-less multiplication (PCLMULQDQ), for AudioCrc16FoldAvx2.
bool FastCrcKernel();
#endif
// CRC-16 (polynomial 0x8005, MSB first) of p's whole 16-byte blocks, n >= 64: folds them into
// 16 bytes whose CRC, continued over the rest of p, is the CRC of all n bytes. Returns the
// bytes folded.
size_t AudioCrc16FoldAvx2(const uint8_t* p, size_t n, uint8_t* folded);
// TruePeak's interpolation (dsp.cpp) for a multiple of four frames: x is frame-major stereo with
// the 23 frames before it readable, coeff the phase 1..3 coefficients as [3][24][4] (each in all
// four lanes). Returns the larger of peak and every interpolated magnitude, each summed in the
// scalar FIR's order with no fused multiply-add, so the result is bit-identical to the baseline.
double TruePeakAvx2(const double* x, size_t frames, const double* coeff, double peak);
// FFT roots are packed by stage: complex root (half+j) serves butterfly j. quad holds the
// radix-4 passes' twiddles in pass order: t^2, t, t^3 for each four butterflies (Mdct::Init).
// grouped: the first two stages are already done (AudioMdctFoldAvx2 with grouped).
void AudioFftAvx2(float* work, const float* roots, const float* quad, unsigned size, bool grouped=false);
// FFT of 15*m points (m a power of two, at least 4): work holds 15 rows of m values, each
// bit-reversed in place, plus a sixteenth row of room; roots serve the m-point rows and
// twiddles[row*m+k] = W^(row*k). Writes the natural-order transform to out.
void AudioFft15Avx2(float* work, float* out, const float* roots, const float* twiddles, unsigned m, bool grouped=false);
// MDCT fold: `work[reverse[j]] = Mul({in[2j],-in[m-1-2j]},pre[j])`, each input first
// multiplied by its curve value unless curve is null (a flat floor). Processes four
// coefficients per iteration; work is the FFT's input order. grouped (q a multiple of 16, a
// power of two or 15 rows) also performs the first two stages of the FFT or of each row.
void AudioMdctFoldAvx2(float* work,const float* in,const float* curve,const float* pre,const unsigned* reverse,
    unsigned q,unsigned m,bool grouped=false);
// AAC long-block window/overlap for a 2048-point transform. transformed holds the
// 1024 DCT-IV coefficients; left/right are the current/next 1024-tap windows.
void AudioAacLongWindowAvx2(const float* transformed,const float* left,const float* right,
    const float* overlap,float* out,float* overlapOut);
// MDCT post-rotation: `out[2j]=Re(work[j]*post[j])`, `out[m-1-2j]=Im(...)`.
void AudioMdctPostAvx2(const float* work,const float* post,float* out,unsigned q,unsigned m);
// MPEG history has two identical 1024-float halves to make wrapped reads contiguous.
void AudioMpegSynthesisAvx2(const float* in,float* history,unsigned head,const float* factors,float* out);
void AudioMpegSynthesis18Avx2(const float* in,float* history,unsigned& head,const float* factors,float* out);
void AudioMpegLong8Avx2(const float* in,unsigned type,float* overlap,float* subbands,
    const float* pre18,const float* twiddle18,const float* post18,const float* window);
// Compact the interpolated weights for every reachable rational phase in place.
// denominator <= 256 ensures that no destination overwrites an unread source row.
// taps must be a multiple of eight in both resampler kernels.
void AudioResamplePrepareAvx2(float* table,unsigned taps,unsigned denominator);
// The same layout for a table that already holds an exact row for each of `rows` (<= 256) phases.
void AudioResampleLayoutAvx2(float* table,unsigned taps,unsigned rows);
void AudioResampleAvx2(const float* history,const float* table,unsigned taps,size_t frames,unsigned step,unsigned remainder,
    unsigned denominator,size_t& index,uint64_t& numerator,float* output);
// Stereo SILK 12-phase 8-tap polyphase FIR from upsampled int16 channels to interleaved float32.
void AudioSilkResampleStereoAvx2(const int16_t* upLeft,const int16_t* upRight,size_t frames,uint32_t increment,
    const int16_t* taps,float* output);
// One WavPack decorrelation pass with a positive term (1-8, 17 or 18) over a stereo block of
// interleaved values, both channels at once; memory is each channel's stored history and
// weight the two adaptive weights, updated in place. Same integer results as the scalar pass.
void WavPackPredictAvx2(int32_t* values,size_t frames,int term,int* weight,int step,const int32_t (*memory)[8]);
// Chunked Monkey's Audio adaptive FIR stage: processes `count` samples of `values` linearly
// in-place using history/adaptation buffers sized `order + count`. After returning, the trailing
// `order` elements of history/adaptation hold the state for the next chunk.
void ApeFirChunkAvx2(int16_t* weight, int16_t* history, int16_t* adaptation, unsigned order,
    unsigned precision, bool modern, uint32_t& average, int32_t* values, size_t count);
// One step of a Monkey's Audio adaptive filter whose order is a multiple of 32: the wrapping
// 32-bit dot product of weight and input, then weight += direction*adapt for direction -1, 0 or 1.
int32_t ApeFilterAvx2(int16_t* weight,const int16_t* input,const int16_t* adapt,unsigned order,int direction);
// Chunked True Audio eight-tap LMS filter + fixed first-order predictor over `count` samples of one channel.
void TtaFilterBlockAvx2(int32_t* qm, int32_t* dx, int32_t* dl, int32_t& error, int32_t& predictor,
    int32_t* values, size_t count, uint32_t round, unsigned shift, unsigned predictionShift);
// One step of True Audio's eight-tap filter: weights += sign(error)*dx, then round plus the
// wrapping dot product of history and the new weights.
uint32_t TtaFilterAvx2(int32_t* weights,const int32_t* dx,const int32_t* history,int32_t error,uint32_t round);
// SBR QMF windowing/folding: 320 analysis taps into 64 polyphase inputs, and 640 synthesis taps from the 1280-sample ring.
void AudioSbrQmfWindowAnaAvx2(const float* x,const float* cAna,float* u);
void AudioSbrQmfWindowSynAvx2(const float* v,const float* cSyn,float* out);
// FLAC encoder autocorrelation (13 lags r[0..12] in one pass over zero-padded x[0..n+11])
// and vectorized LPC residual folding (pure FIR, 8-wide int32 when narrow else 4-wide exact double).
void AudioFlacAutocorrAvx2(const double* x, size_t n, double* r);
bool AudioFlacResidualAvx2(const int32_t* y, size_t n, unsigned order, const int32_t* q,
                           unsigned shift, bool narrow32, uint32_t* u);
}
