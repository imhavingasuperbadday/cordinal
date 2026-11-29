// Cordinal Ogg Opus adapter: native rate, header gain, preskip and final granule trimming.
// Owns the packet-level Opus driver: parses each packet's TOC, selects the SILK
// speech layer (configs < 16) and/or the CELT music layer, applies CELT redundancy
// and loss concealment, and exposes 48 kHz interleaved floats to PacketDecoder.
// Key invariant: captures/restores the full SILK + CELT state so seeks are exact.
#include "native_audio.h"
#include "audio_packets.h"
#include "audio_opus_packet.h"
#include "audio_opus_celt.h"
#include "audio_opus_silk.h"
#include "audio_opus_tables.h"
#include <bit>
#include <emmintrin.h>
#include <numbers>
#ifdef CORDINAL_CODEC_TRACE
#include <cstdio>
#endif

namespace {
using namespace nativeaudio;
class OpusDecoder final : public PacketDecoder {
public:
    bool Open(const std::wstring& path) {
        if (!media_.OpenOggOpus(path)) return false;
        // Header output gain is stored as Q7.8 dB; convert to a linear multiplier.
        gain_=(float)std::pow(10.0,(int16_t)U16(media_.config.data()+16)/(256.0*20));
        return Ready(48000);
    }
    bool Open(PacketFile&& media) {
        media_=std::move(media);
        if (media_.codec!=AudioOpus || media_.config.size()<19) return false;
        gain_=(float)std::pow(10.0,(int16_t)U16(media_.config.data()+16)/(256.0*20));
        return Ready(48000);
    }
private:
    // Snapshot of both layer decoders plus the mode-transition flags. Opus has no
    // per-packet keyframes, so seeking must resume from such a captured state.
    struct History : State {
        std::shared_ptr<const OpusCelt::State> celt;
        std::shared_ptr<const OpusSilk::State> silk;
        int previous;
        bool redundancy;
    };
    std::shared_ptr<const State> Capture() const override {
        auto history=std::make_shared<History>();
        history->celt=celt_.Save();history->silk=silk_.Save();
        history->previous=previous_;history->redundancy=previousRedundancy_;return history;
    }
    bool Restore(const State& state) override {
        const auto& history=static_cast<const History&>(state);
        celt_.Load(*history.celt);silk_.Load(*history.silk);
        previous_=history.previous;previousRedundancy_=history.redundancy;return true;
    }
    // No preroll distance guarantees a clean start: a packet may depend on
    // arbitrarily old history, so the caller must supply a captured state.
    size_t Preroll() const override { return SIZE_MAX; }
    size_t PreviewPreroll() const override { return 12; }
    void Reset() override { celt_.Reset(); silk_.Reset(); previous_=-1;previousRedundancy_=false; }
    bool Decode(const uint8_t* data,size_t bytes,std::vector<float>& out) override {
        OpusPacket packet;
        if (!packet.Parse({data,bytes})) return false;
        unsigned config=packet.toc>>3;
        // TOC: config selects mode and frame duration; its low two bits are the
        // duration code, bit 2 is the stereo flag. `end` is the last CELT band
        // present for this configuration.
        unsigned lm=config&3,channels=(packet.toc&4)?2:1,end=config>=28?21:config>=24?19:config>=20?17:13;
        std::vector<float>& block=block_;
        for (auto payload:packet.Frames()) {
            OpusRange range(payload);
            // 0 = SILK-only, 1 = hybrid (SILK + CELT high band), 2 = CELT-only.
            unsigned mode=config<12?0:config<16?1:2;
            bool redundant=false,atBeginning=false;
            size_t redundantBytes=0;
            uint32_t redundantRange=0;
            // SILK layer (configs 0-15). A switch away from CELT-only invalidates
            // SILK's prediction history.
            if (config<16) {
                if (previous_==2) silk_.Reset();
                // config<12 is SILK-only (8/12/16 kHz, 10/20/40/60 ms); configs
                // 12-15 are 10/20 ms hybrid, so SILK carries the low band.
                unsigned ms=config<12?((config&3)==3?60:10u<<(config&3)):(10u<<(config&1));
                unsigned rate=config<4?8000:config<8?12000:16000;
                // A payload of <=1 byte is a lost/empty frame: run concealment.
                if (payload.size()<=1) {
                    if (!silk_.Conceal(channels,rate,ms,block)) return false;
                } else if (!silk_.Decode(range,channels,rate,ms,block)) return false;
                // Optional CELT redundancy: a low-band copy of a previous or
                // upcoming frame, signalled inside the SILK payload, used to hide
                // packet loss. Decoded first if it precedes the SILK data.
                if (range.Tell()+17+(mode==1?20:0)<=(int)payload.size()*8) {
                    redundant=mode==0 || range.Bit(12);
                    if (redundant) {
                        atBeginning=range.Bit(1);
                        redundantBytes=mode==1?range.Uniform(256)+2:payload.size()-(range.Tell()+7)/8;
                        if (redundantBytes>payload.size() || (int)(payload.size()-redundantBytes)*8<range.Tell() ||
                            !range.Restrict(payload.size()-redundantBytes)) return false;
                    }
                }
                auto readRedundancy=[&] {
                    OpusRange red(payload.last(redundantBytes));
                    if (!celt_.Decode(red,channels,1,0,config<4?13:config<12?17:config<14?19:21,redundancy_)) return false;
                    redundantRange=red.FinalRange();return true;
                };
                if (redundant && atBeginning && !readRedundancy()) return false;
                if (config>=12) {
                    if (previous_!=1) celt_.Reset();
                    if (!celt_.Decode(range,channels,ms==10?2:3,17,config>=14?21:19,high_) || high_.size()!=block.size()) return false;
                    size_t i=0,sz=block.size();
                    for (;i+4<=sz;i+=4) _mm_storeu_ps(block.data()+i,_mm_add_ps(_mm_loadu_ps(block.data()+i),_mm_loadu_ps(high_.data()+i)));
                    for (;i<sz;++i) block[i]+=high_[i];
                } else if (previous_==1) {
                    const uint8_t silence[]{255,255};OpusRange fade(silence);
                    if (!celt_.Decode(fade,channels,0,0,config<4?13:17,high_)) return false;
                    for (size_t i=0;i<high_.size();++i) block[i]+=high_[i];
                }
                if (redundant) {
                    if (!atBeginning) { celt_.Reset();if (!readRedundancy()) return false; }
                    // Overlap-add the redundancy copy into the frame using the
                    // CELT overlap window (240 samples at 48 kHz).
                    size_t start=atBeginning?120:block.size()/2-120,redStart=120;
                    if (atBeginning) std::copy_n(redundancy_.begin(),240,block.begin());
                    for (unsigned i=0;i<120;++i) {
                        double a=std::sin((i+0.5)*(std::numbers::pi/240));
                        float weight=(float)std::pow(std::sin(a*a*(std::numbers::pi/2)),2);
                        for (unsigned ch=0;ch<2;++ch) {
                            float red=redundancy_[(redStart+i)*2+ch];
                            float& dst=block[(start+i)*2+ch];
                            dst=atBeginning?red*(1-weight)+dst*weight:dst*(1-weight)+red*weight;
                        }
                    }
                }
            } else {
                // CELT-only layer (configs 16-31).
                if (previous_!=2 && !previousRedundancy_) celt_.Reset();
                if (!celt_.Decode(range,channels,lm,0,end,block)) return false;
            }
#ifdef CORDINAL_CODEC_TRACE
            fprintf(stderr,"range %08x\n",payload.size()<=1?0:range.FinalRange()^redundantRange);
#endif
            if (gain_==1 && out.empty()) out.swap(block);
            else if (gain_==1) out.insert(out.end(),block.begin(),block.end());
            else {
                size_t at=out.size();out.resize(at+block.size());
                const __m128 g=_mm_set1_ps(gain_);
                size_t i=0,sz=block.size();
                for (;i+4<=sz;i+=4) _mm_storeu_ps(out.data()+at+i,_mm_mul_ps(_mm_loadu_ps(block.data()+i),g));
                for (;i<sz;++i) out[at+i]=block[i]*gain_;
            }
            // Record mode/redundancy so the next packet knows whether each layer
            // needs to be reset (discontinuous history) or may continue.
            previous_=mode;previousRedundancy_=redundant && !atBeginning;
        }
        return true;
    }
    OpusCelt celt_;
    OpusSilk silk_;
    // Per-frame scratch, kept to reuse its storage; a lone unscaled frame is swapped out whole.
    std::vector<float> block_,high_,redundancy_;
    // Linear multiplier from the Ogg Opus header output gain.
    float gain_=1;
    // Previous packet's mode (-1 = none) and whether it trailed with CELT
    // redundancy; together they decide which layer state must be reset.
    int previous_=-1;
    bool previousRedundancy_=false;
};
}
std::unique_ptr<Decoder> OpenOpusDecoder(const std::wstring& path) {
    auto d=std::make_unique<OpusDecoder>();if (!d->Open(path)) return nullptr;return d;
}
namespace nativeaudio {

bool OpusPacket::ParseSamples(std::span<const uint8_t> bytes, unsigned& outSamples) {
    OpusPacket pkt;
    if (!pkt.Parse(bytes)) return false;
    outSamples = pkt.samples;
    return true;
}

bool OpusPacket::Parse(std::span<const uint8_t> bytes) {
    frameCount = 0;
    if (bytes.empty()) return false;
    toc = bytes[0];
    const unsigned config = toc >> 3;
    const unsigned duration = config >= 16 ? 120u << (config & 3)
                                           : config >= 12 ? 480u << (config & 1)
                                                          : (config & 3) == 3 ? 2880u : 480u << (config & 3);
    const unsigned code = toc & 3;
    unsigned count = code == 0 ? 1 : 2;
    bool vbr = code == 2;
    size_t at = 1, end = bytes.size();
    if (code == 3) {
        if (at == end) return false;
        const unsigned flags = bytes[at++];
        count = flags & 63;
        vbr = (flags & 128) != 0;
        if (!count || count > 48) return false;
        if (flags & 64) {
            unsigned n;
            do {
                if (at == end) return false;
                n = bytes[at++];
                const unsigned pad = n == 255 ? 254 : n;
                if (pad > end - at) return false;
                end -= pad;
            } while (n == 255);
        }
    }
    if (count * duration > 5760) return false;
    size_t lengths[48];
    if (vbr) {
        size_t total = 0;
        for (unsigned i = 0; i + 1 < count; ++i) {
            if (at == end) return false;
            unsigned n = bytes[at++];
            if (n >= 252) {
                if (at == end) return false;
                n += bytes[at++] * 4;
            }
            lengths[i] = n;
            total += n;
        }
        if (total > end - at) return false;
        lengths[count - 1] = end - at - total;
    } else {
        if ((end - at) % count) return false;
        const size_t each = (end - at) / count;
        for (unsigned i = 0; i < count; ++i) lengths[i] = each;
    }
    for (unsigned i = 0; i < count; ++i) {
        const size_t n = lengths[i];
        if (n > 1275 || n > end - at) return false;
        frameData[i] = bytes.subspan(at, n);
        at += n;
    }
    frameCount = count;
    samples = count * duration;
    return at == end;
}

const CeltPulseTable& CeltPulseCounts() {
    static const CeltPulseTable* table = [] {
        auto* t = new CeltPulseTable{};
        (*t)[0][0] = 1;
        for (int n = 1; n <= 176; ++n)
            for (int k = 1; k <= 177; ++k)
                (*t)[n][k] = (uint32_t)std::min<uint64_t>(
                    UINT32_MAX, uint64_t((*t)[n - 1][k]) + (*t)[n][k - 1] + (*t)[n - 1][k - 1]);
        return t;
    }();
    return *table;
}

static int CeltMul15(int a, int b) { return (int)((int64_t(a) * b + 16384) >> 15); }

int CeltCosine(int angle) {
    int x = (4096 + angle * angle) >> 13;
    int poly = 8277 + CeltMul15(-626, x);
    poly = -7651 + CeltMul15(x, poly);
    return 32768 - x + CeltMul15(x, poly);
}

int CeltLogTan(int sine, int cosine) {
    int s = sine ? 32 - std::countl_zero((unsigned)sine) : 0;
    int c = cosine ? 32 - std::countl_zero((unsigned)cosine) : 0;
    sine <<= 15 - s;
    cosine <<= 15 - c;
    return (s - c) * 2048 + CeltMul15(sine, 7932 + CeltMul15(sine, -2597)) -
           CeltMul15(cosine, 7932 + CeltMul15(cosine, -2597));
}

int CeltLogCost(unsigned count) {
    static constexpr int table[] = {0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29, 30, 31, 32, 32, 33, 34, 34, 35, 36, 36, 37, 37};
    return count < std::size(table) ? table[count] : (int)std::ceil(std::log2(count) * 8);
}

static int CeltConstrainedSum(const CeltBands& vals, const CeltBands& threshold, const CeltBands& caps,
                              int first, int last, int floor) {
    int sum = 0, i = last - 1;
    for (; i >= first; --i) {
        if (vals[i] >= threshold[i]) break;
        const int f = vals[i] >= floor ? floor : 0;
        sum += f < caps[i] ? f : caps[i];
    }
    for (; i >= first; --i) sum += vals[i] < caps[i] ? vals[i] : caps[i];
    return sum;
}

static void CeltWeights(CeltBands& v, int quality, bool offset, int first, int last, const CeltBands& scale,
                        const CeltBands& tilt, const CeltBands& boost, const CeltBands& caps) {
    for (int i = first; i < last; ++i) {
        int base = quality == 11 ? caps[i] : (scale[i] * opusdata::allocation[quality][i]) >> 2;
        if (base > 0) base = base + tilt[i] > 0 ? base + tilt[i] : 0;
        v[i] = base + (offset ? boost[i] : 0);
    }
}

CeltAllocation CeltAllocate(const CeltAllocCoder& coder, int first, int last, int channels, int lm, int trim,
                            int budget, const CeltBands& boost, const CeltBands& caps) {
    namespace d = opusdata;
    CeltAllocation result;
    const int floor = channels * 8, skipReserve = budget >= 8 ? 8 : 0;
    budget = (budget > 0 ? budget : 0) - skipReserve;
    int intensityReserve = channels == 2 ? CeltLogCost(last - first) : 0, dualReserve = 0;
    if (intensityReserve > budget) intensityReserve = 0;
    else { budget -= intensityReserve; if (channels == 2 && budget >= 8) { dualReserve = 8; budget -= 8; } }
    CeltBands threshold{}, tilt{}, scale{};
    int stop = first;
    for (int i = first; i < last; ++i) {
        const int w = d::bands[i + 1] - d::bands[i];
        const int th = (3 * w * (1 << lm) * 8) >> 4;
        threshold[i] = th > floor ? th : floor;
        tilt[i] = (channels * w * (trim - 5 - lm) * (last - i - 1) * (1 << (lm + 3))) >> 6;
        if ((w << lm) == 1) tilt[i] -= floor;
        scale[i] = (channels * w) << lm;
        if (boost[i]) stop = i;
    }
    CeltBands low{}, high{}, delta{}, trial{};
    int lo = 0, hi = 11;
    while (lo + 1 < hi) {
        const int mid = (lo + hi) / 2;
        CeltWeights(trial, mid, true, first, last, scale, tilt, boost, caps);
        if (CeltConstrainedSum(trial, threshold, caps, first, last, floor) <= budget) lo = mid;
        else hi = mid;
    }
    CeltWeights(low, lo, lo != 0, first, last, scale, tilt, boost, caps);
    CeltWeights(high, hi, true, first, last, scale, tilt, boost, caps);
    for (int i = first; i < last; ++i) delta[i] = high[i] > low[i] ? high[i] - low[i] : 0;
    lo = 0; hi = 64;
    for (int step = 0; step < 6; ++step) {
        const int mid = (lo + hi) / 2;
        for (int i = first; i < last; ++i) trial[i] = low[i] + ((mid * delta[i]) >> 6);
        if (CeltConstrainedSum(trial, threshold, caps, first, last, floor) <= budget) lo = mid;
        else hi = mid;
    }
    CeltBands bits{};
    int active = first - 1;
    for (int i = first; i < last; ++i) {
        bits[i] = low[i] + ((lo * delta[i]) >> 6);
        if (bits[i] >= threshold[i]) active = i;
    }
    int used = 0;
    for (int i = first; i < last; ++i) {
        if (i > active) bits[i] = bits[i] >= floor ? floor : 0;
        if (bits[i] > caps[i]) bits[i] = caps[i];
        used += bits[i];
    }
    int coded = last;
    for (;;) {
        const int band = coded - 1;
        if (band <= stop) { budget += skipReserve; break; }
        const int left = budget - used, width = d::bands[coded] - d::bands[first];
        const int per = left / width, remainder = left - width * per;
        const int bw = d::bands[band + 1] - d::bands[band];
        const int remExtra = remainder - (d::bands[band] - d::bands[first]);
        int available = bits[band] + per * bw + (remExtra > 0 ? remExtra : 0);
        const int minAvail = threshold[band] > floor + 8 ? threshold[band] : floor + 8;
        if (available >= minAvail) {
            if (coder.skipBit(coder.ctx)) break;
            used += 8;
            available -= 8;
        }
        used -= bits[band] + intensityReserve;
        if (intensityReserve) intensityReserve = CeltLogCost(band - first);
        used += intensityReserve;
        bits[band] = available >= floor ? floor : 0;
        used += bits[band];
        --coded;
    }
    result.coded = coded;
    result.intensity = intensityReserve ? first + coder.intensity(coder.ctx, coded + 1 - first) : 0;
    if (result.intensity <= first) { budget += dualReserve; dualReserve = 0; }
    result.dual = dualReserve && coder.dualBit(coder.ctx);
    const int left = budget - used, width = d::bands[coded] - d::bands[first];
    int per = left / width, remainder = left - width * per;
    for (int i = first; i < coded; ++i) {
        const int w = d::bands[i + 1] - d::bands[i];
        const int extra = remainder < w ? remainder : w;
        bits[i] += per * w + extra;
        remainder -= extra;
    }
    int balance = 0;
    for (int i = first; i < coded; ++i) {
        const int n = (d::bands[i + 1] - d::bands[i]) << lm, total = bits[i] + balance;
        int excess = 0;
        if (n > 1) {
            excess = total > caps[i] ? total - caps[i] : 0;
            bits[i] = total - excess;
            const int degrees = channels * n + (channels == 2 && n > 2 && !result.dual && i < result.intensity);
            const int lg = degrees * (d::logN400[i] + 8 * lm);
            int offset = (lg >> 1) - degrees * 21;
            if (n == 2) offset += degrees * 2;
            if (bits[i] + offset < degrees * 16) offset += lg >> 2;
            else if (bits[i] + offset < degrees * 24) offset += lg >> 3;
            int fine = (bits[i] + offset + degrees * 4) / (degrees * 8);
            if (fine < 0) fine = 0;
            if (fine > 8) fine = 8;
            const int maxFine = bits[i] / (channels * 8);
            if (fine > maxFine) fine = maxFine;
            result.fine[i] = fine;
            result.priority[i] = fine * degrees * 8 >= bits[i] + offset;
            bits[i] -= fine * channels * 8;
        } else {
            excess = total > floor ? total - floor : 0;
            bits[i] = total - excess;
            result.priority[i] = 1;
        }
        if (excess > 0) {
            const int a = excess / (channels * 8), b = 8 - result.fine[i];
            const int extra = a < b ? a : b;
            result.fine[i] += extra;
            const int consumed = extra * channels * 8;
            result.priority[i] = consumed >= excess - balance;
            excess -= consumed;
        }
        balance = excess;
    }
    result.balance = balance;
    for (int i = coded; i < last; ++i) {
        result.fine[i] = bits[i] / (channels * 8);
        result.priority[i] = result.fine[i] < 1;
        bits[i] = 0;
    }
    result.shape = bits;
    return result;
}

std::unique_ptr<Decoder> OpenOpusFromPackets(PacketFile&& media) {
    auto d=std::make_unique<OpusDecoder>();if (!d->Open(std::move(media))) return nullptr;return d;
}
}
