// Cordinal's SILK reader and floating point prediction/synthesis, RFC 6716 section 4.2.
// Implements OpusSilk: NLSF/LPC and LTP decoding, pitch (voiced) prediction,
// stereo unmixing, packet-loss concealment, and the resampler that lifts the
// internal 8/12/16 kHz signal to 48 kHz. Fixed-point parsing feeds float synthesis.
#include "audio_opus_silk.h"
#include "audio_opus_silk_tables.h"
#include "audio_kernels.h"
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <type_traits>
#include <utility>
#include <emmintrin.h>
#ifdef CORDINAL_CODEC_TRACE
#include <cstdio>
#include <cstdlib>
#endif

namespace nativeaudio {
namespace {
using namespace silkdata;
// An entropy model is a cumulative iCDF: counts in [0,255] ending in 0.
using Model=std::span<const uint8_t>;
constexpr double pi=std::numbers::pi;
// The published 12-phase resampler kernel as one contiguous eight-tap row per phase, so the
// inner loop reads straight through its coefficients instead of selecting them per tap.
constexpr auto resamplerTaps=[] {
    std::array<std::array<int16_t,8>,12> table{};
    for (unsigned phase=0;phase<12;++phase) for (unsigned k=0;k<8;++k)
        table[phase][k]=resampler_frac_FIR_12[k<4?phase*4+k:(11-phase)*4+7-k];
    return table;
}();
int Sign(int v) { return (v>0)-(v<0); }
double Clip(double v) { return std::clamp(v,-1.0,1.0); }
// Rounding right shift (half up), matching the reference fixed-point arithmetic.
int Rounded(int64_t v,unsigned shift) { return (int)((v+(int64_t(1)<<(shift-1)))>>shift); }

// NLSF codebook bundle: the narrow (NB/MB) and wide (WB) sets share this layout.
struct LsfBook {
    unsigned order;
    const uint8_t *vectors,*first,*select,*residual,*predict;
    const int16_t *spacing;
};
const LsfBook narrow{10,NLSF_CB1_NB_MB_Q8,NLSF_CB1_iCDF_NB_MB,NLSF_CB2_SELECT_NB_MB,
    NLSF_CB2_iCDF_NB_MB,NLSF_PRED_NB_MB_Q8,NLSF_DELTA_MIN_NB_MB_Q15};
const LsfBook wide{16,NLSF_CB1_WB_Q8,NLSF_CB1_iCDF_WB,NLSF_CB2_SELECT_WB,
    NLSF_CB2_iCDF_WB,NLSF_PRED_WB_Q8,NLSF_DELTA_MIN_WB_Q15};

// Enforces the RFC's minimum spacing between adjacent NLSFs, repairing any band
// that violates it (RFC 4.2.7.5.6).
void Stabilize(std::array<int,16>& lsf,const LsfBook& book) {
    int n=book.order;
    for (int pass=0;pass<20;++pass) {
        int worst=0,gap=lsf[0]-book.spacing[0];
        for (int i=1;i<=n;++i) {
            int next=(i==n?32768:lsf[i])-lsf[i-1]-book.spacing[i];
            if (next<gap) { gap=next; worst=i; }
        }
        if (gap>=0) return;
        if (!worst) lsf[0]=book.spacing[0];
        else if (worst==n) lsf[n-1]=32768-book.spacing[n];
        else {
            int lo=book.spacing[worst]/2,hi=32768-lo;
            for (int k=0;k<worst;++k) lo+=book.spacing[k];
            for (int k=worst+1;k<=n;++k) hi-=book.spacing[k];
            int center=std::clamp((lsf[worst-1]+lsf[worst]+1)>>1,lo,hi);
            lsf[worst-1]=center-book.spacing[worst]/2;
            lsf[worst]=lsf[worst-1]+book.spacing[worst];
        }
    }
    for (int i=1;i<n;++i) { int v=lsf[i], j=i; while (j>0 && lsf[j-1]>v) { lsf[j]=lsf[j-1]; --j; } lsf[j]=v; }
    lsf[0]=std::max(lsf[0],(int)book.spacing[0]);
    for (int i=1;i<n;++i) lsf[i]=std::max(lsf[i],lsf[i-1]+book.spacing[i]);
    lsf[n-1]=std::min(lsf[n-1],32768-book.spacing[n]);
    for (int i=n-2;i>=0;--i) lsf[i]=std::min(lsf[i],lsf[i+1]-book.spacing[i+1]);
}

// Decodes one NLSF vector: stage-1 codebook index, per-coefficient residual via
// the stage-2 prediction, then reconstruction to Q15 and stabilization.
std::array<int,16> ReadLsf(OpusRange& r,const LsfBook& book,unsigned type) {
    unsigned d=book.order,index=r.Icdf({book.first+(type==2?32:0),32});
    std::array<int,16> indices{},prediction{},lsf{};
    for (unsigned i=0;i<d;++i) {
        unsigned choice=(book.select[index*d/2+i/2]>>((i&1)*4))&15;
        indices[i]=(int)r.Icdf({book.residual+9*(choice>>1),9})-4;
        if (std::abs(indices[i])==4) indices[i]+=Sign(indices[i])*(int)r.Icdf(NLSF_EXT_iCDF);
        prediction[i]=i+1<d?book.predict[i+(choice&1)*(d-1)]:0;
    }
    const uint8_t* cb=book.vectors+index*d;
    int residual=0;
    for (int i=(int)d-1;i>=0;--i) {
        residual=((residual*prediction[i])>>8)+(((indices[i]*1024-Sign(indices[i])*102)*(d==16?9830:11796))>>16);
        int left=cb[i]-(i?cb[i-1]:0),right=(i+1<(int)d?cb[i+1]:256)-cb[i];
        uint32_t squared=(1024/left+1024/right)*65536u;
        unsigned log=32-std::countl_zero(squared),f=(squared>>(log-8))&127;
        int y=((log&1)?32768:46214)>>((32-log)>>1);
        int weight=y+((213*(int)f*y)>>16);
        lsf[i]=std::clamp((int)cb[i]*128+residual*16384/weight,0,32767);
    }
    Stabilize(lsf,book); return lsf;
}

// Chirp/bandwidth expansion: scales a[i] by chirp^(i+1) in Q16.
void Expand(std::array<int32_t,16>& a,unsigned order,int chirp) {
    int64_t scale=chirp;
    for (unsigned i=0;i<order;++i) {
        a[i]=(int32_t)((a[i]*scale)>>16);
        scale=(scale*chirp+32768)>>16;
    }
}

// Tests LPC filter stability via the Levinson recursion (RFC 4.2.7.5.6);
// returns false if any reflection coefficient reaches magnitude 1.
bool Stable(const std::array<int32_t,16>& coefficients,unsigned order) {
    std::array<int64_t,16> a{},next{};
    int64_t dc=0,inverse=1ll<<30;
    for (unsigned i=0;i<order;++i) { int q=Rounded(coefficients[i],5); dc+=q; a[i]=q*4096ll; }
    if (dc>=4096) return false;
    for (int k=(int)order-1;k>=0;--k) {
        if (std::abs(a[k])>16773022) return false;
        int64_t reflection=-a[k]*128,denom=(1ll<<30)-((reflection*reflection)>>32);
        inverse=((inverse*denom)>>32)*4;
        if (inverse<107374) return false;
        if (!k) break;
        unsigned log=64-std::countl_zero((uint64_t)denom),bits=log-16;
        int64_t estimate=((1ll<<29)-1)/(denom>>(bits+1));
        int64_t error=(1ll<<29)-(((denom<<(15-bits))*estimate)>>16);
        int64_t gain=estimate*65536+((error*estimate)>>13);
        for (int i=0;i<k;++i) {
            int64_t numerator=a[i]-((a[k-i-1]*reflection+(1ll<<30))>>31);
            next[i]=std::clamp<int64_t>((numerator*gain+(1ll<<(log-1)))>>log,INT32_MIN,INT32_MAX);
        }
        a=next;
    }
    return true;
}

// Converts NLSFs to LPC coefficients (RFC 4.2.7.5.6): builds the two polynomials
// from the roots, then bandwidth-expands until the filter is stable.
std::array<int32_t,16> Lpc(const std::array<int,16>& lsf,unsigned d) {
    // These are the normative piecewise cosine values, which deliberately
    // differ from a freshly rounded cosine at several indices.
    const auto& cosines=LSFCosTab_FIX_Q12;
    constexpr unsigned order10[]{0,9,6,3,4,5,8,1,2,7};
    constexpr unsigned order16[]{0,15,8,7,4,11,12,3,2,13,10,5,6,9,14,1};
    std::array<int,16> roots{};
    for (unsigned i=0;i<d;++i) {
        unsigned index=lsf[i]>>8,fraction=lsf[i]&255;
        roots[(d==16?order16:order10)[i]]=(cosines[index]*256+(cosines[index+1]-cosines[index])*(int)fraction+8)>>4;
    }
    auto polynomial=[&](unsigned parity) {
        std::array<int64_t,9> p{}; p[0]=65536;p[1]=-roots[parity];
        for (unsigned k=1;k<d/2;++k) {
            auto old=p; old[k+1]=old[k-1];
            for (unsigned j=1;j<=k+1;++j)
                p[j]=old[j]+(j>=2?old[j-2]:0)-((int64_t(roots[2*k+parity])*old[j-1]+32768)>>16);
        }
        return p;
    };
    auto p=polynomial(0),q=polynomial(1);
    std::array<int32_t,16> a{};
    for (unsigned k=0;k<d/2;++k) {
        int64_t sum=p[k+1]+p[k],difference=q[k+1]-q[k];
        a[k]=(int32_t)(-sum-difference);a[d-1-k]=(int32_t)(difference-sum);
    }
    for (unsigned pass=0;pass<10;++pass) {
        unsigned index=0;
        for (unsigned i=1;i<d;++i) if (std::abs(int64_t(a[i]))>std::abs(int64_t(a[index]))) index=i;
        int largest=(int)std::min<int64_t>((std::abs(int64_t(a[index]))+16)>>5,163838);
        if (largest<=32767) break;
        Expand(a,d,65470-(int)(((int64_t(largest)-32767)*16384)/((int64_t(largest)*(index+1))>>2)));
        if (pass==9) for (unsigned i=0;i<d;++i) a[i]=std::clamp(Rounded(a[i],5),-32768,32767)*32;
    }
    for (unsigned pass=0;pass<16 && !Stable(a,d);++pass) Expand(a,d,65536-(2<<pass));
    std::array<int32_t,16> out{};
    for (unsigned i=0;i<d;++i) out[i]=Rounded(a[i],5);
#ifdef CORDINAL_CODEC_TRACE
    if (std::getenv("CORDINAL_SILK_NATIVE")) {
        fprintf(stderr,"lpc");for (unsigned i=0;i<d;++i) fprintf(stderr," %d",out[i]);fprintf(stderr,"\n");
    }
#endif
    return out;
}

// Maps a decoded log-gain index (0-63) to a linear Q16 gain via the RFC's
// piecewise exponential (a fractional-power approximation).
int64_t Gain(int log) {
    int value=(0x1d1c71*log>>16)+2090;
    int64_t base=1ll<<(value>>7),fraction=value&127;
    return base+(((-174*fraction*(128-fraction)>>16)+fraction)*(base>>7));
}

// All decoded parameters for one SILK frame: gains, NLSF/interpolation, pitch and
// LTP (voiced frames), excitation pulses, plus the type/offset and LTP scale.
struct Parameters {
    unsigned type=0,offset=0,interpolation=4,seed=0,order=0;
    std::array<int64_t,4> gains{};
    std::array<int,4> pitch{};
    std::array<std::array<int32_t,5>,4> ltp{};
    std::array<int,16> lsf{};
    std::array<int,320> pulses{};
    int32_t scale=15565;
};
// Per-channel persistent synthesis state. pcm/scaled hold 512 samples of history
// (10 ms at 48 kHz) followed by up to one 320-sample frame, for LTP lookback.
struct Channel {
    int logGain=0,lag=0,type=0;
    bool have=false;
    std::array<int,16> lsf{};
    std::array<int16_t,832> pcm{};
    std::array<int32_t,832> scaled{};
    int64_t previousGain=65536;
};

// Decodes a "shell" combinatorial code (RFC 4.2.7.8.1): recursively splits
// `count` pulses over `size` positions using the size-specific code table.
void Shell(OpusRange& r,int* pulses,unsigned count,unsigned size) {
    if (!count) { std::fill_n(pulses,size,0); return; }
    if (size==1) { *pulses=count;return; }
    const uint8_t* table=size==16?shell_code_table3:size==8?shell_code_table2:size==4?shell_code_table1:shell_code_table0;
    unsigned left=r.Icdf({table+shell_code_table_offsets[count],count+1});
    Shell(r,pulses,left,size/2); Shell(r,pulses+size/2,count-left,size/2);
}

// Reads one frame's excitation: per-16-block pulse counts (with escalation when a
// block reports 17), the shell-coded positions, LSB refinement and pulse signs.
void ReadPulses(OpusRange& r,Parameters& p,unsigned samples) {
    unsigned level=r.Icdf({rate_levels_iCDF+(p.type==2?9:0),9}),blocks=(samples+15)/16;
    std::array<unsigned,20> sums{},extra{};
    for (unsigned b=0;b<blocks;++b) {
        sums[b]=r.Icdf({pulses_per_block_iCDF+18*level,18});
        while (sums[b]==17) {
            if (++extra[b]>10) { r.Fail();return; }
            unsigned shift=extra[b]==10?1:0;
            sums[b]=r.Icdf({pulses_per_block_iCDF+9*18+shift,18-shift});
        }
    }
    for (unsigned b=0;b<blocks;++b) Shell(r,p.pulses.data()+b*16,sums[b],16);
    for (unsigned b=0;b<blocks;++b) if (extra[b]) for (unsigned j=0;j<16;++j)
        for (unsigned bit=0;bit<extra[b];++bit) p.pulses[b*16+j]=p.pulses[b*16+j]*2+r.Icdf2(lsb_iCDF[0]);
    for (unsigned b=0;b<blocks;++b) {
        uint8_t prob=sign_iCDF[7*(2*p.type+p.offset)+std::min(sums[b],6u)];
        for (unsigned j=0;j<16;++j) if (p.pulses[b*16+j] && !r.Icdf2(prob)) p.pulses[b*16+j]=-p.pulses[b*16+j];
    }
}

// Reads one SILK frame's parameters. `active` uses the VAD-gated type code space;
// `conditional` enables inter-frame delta coding (gains, pitch, LTP).
Parameters ReadParameters(OpusRange& r,Channel& state,unsigned rate,unsigned subframes,bool active,bool conditional,bool scale) {
    Parameters p;
    unsigned type=active?r.Icdf(type_offset_VAD_iCDF)+2:r.Icdf(type_offset_no_VAD_iCDF);
    p.type=type/2;p.offset=type&1;
    for (unsigned s=0;s<subframes;++s) {
        if (!s && !conditional) {
            unsigned high=r.Icdf({gain_iCDF+p.type*8,8});
            int gain=high*8+r.Icdf(uniform8_iCDF);
            state.logGain=state.have?std::max(gain,state.logGain-16):gain;
        } else {
            int delta=r.Icdf(delta_gain_iCDF);
            state.logGain=std::clamp(std::max(2*delta-16,state.logGain+delta-4),0,63);
        }
        p.gains[s]=Gain(state.logGain);
    }
    const auto& book=rate==16000?wide:narrow; p.order=book.order;
    p.lsf=ReadLsf(r,book,p.type);
    if (subframes==4) p.interpolation=r.Icdf(NLSF_interpolation_factor_iCDF);
    if (!state.have) p.interpolation=4;
    if (p.type==2) {
        int delta=conditional && state.type==2?(int)r.Icdf(pitch_delta_iCDF):0;
        unsigned khz=rate/1000;
        if (delta) state.lag+=delta-9;
        else {
            unsigned coarse=r.Icdf(pitch_lag_iCDF);
            unsigned fine=khz==8?r.Icdf(uniform4_iCDF):khz==12?r.Icdf(uniform6_iCDF):r.Icdf(uniform8_iCDF);
            state.lag=coarse*(khz/2)+fine+2*khz;
        }
        Model model=khz==8?(subframes==2?Model(pitch_contour_10_ms_NB_iCDF):Model(pitch_contour_NB_iCDF)):
            (subframes==2?Model(pitch_contour_10_ms_iCDF):Model(pitch_contour_iCDF));
        const int8_t* contour=khz==8?(subframes==2?CB_lags_stage2_10_ms:CB_lags_stage2):
            (subframes==2?CB_lags_stage3_10_ms:CB_lags_stage3);
        unsigned choice=r.Icdf(model);
        for (unsigned s=0;s<subframes;++s) p.pitch[s]=std::clamp(state.lag+contour[s*model.size()+choice],int(2*khz),int(18*khz));
        unsigned family=r.Icdf(LTP_per_index_iCDF);
        Model ltpModel=family==0?Model(LTP_gain_iCDF_0):family==1?Model(LTP_gain_iCDF_1):Model(LTP_gain_iCDF_2);
        const int8_t* cb=family==0?LTP_gain_vq_0:family==1?LTP_gain_vq_1:LTP_gain_vq_2;
        for (unsigned s=0;s<subframes;++s) {
            unsigned index=r.Icdf(ltpModel);
            for (unsigned k=0;k<5;++k) p.ltp[s][k]=(int32_t)cb[index*5+k]*128;
        }
        if (scale) p.scale=LTPScales_table_Q14[r.Icdf(LTPscale_iCDF)];
    }
    state.type=p.type;
    p.seed=r.Icdf(uniform4_iCDF);
    ReadPulses(r,p,subframes*rate/200);
    return p;
}

// Decodes the Q13 stereo prediction weights used to rebuild left/right from mid/side.
std::array<int,2> StereoWeights(OpusRange& r) {
    unsigned joint=r.Icdf(stereo_pred_joint_iCDF);
    std::array<int,2> w{};
    for (unsigned ch=0;ch<2;++ch) {
        unsigned index=r.Icdf(uniform3_iCDF)+3*(ch?joint%5:joint/5),fraction=r.Icdf(uniform5_iCDF);
        w[ch]=stereo_pred_quant_Q13[index]+(((stereo_pred_quant_Q13[index+1]-stereo_pred_quant_Q13[index])*6554)>>16)*(2*(int)fraction+1);
    }
    w[0]-=w[1];return w;
}

// Runs LPC/LTP excitation and synthesis for one channel at `rate` for subframes
// (rate/200 samples each), writing into `out` and shifting the 512-sample history.
template<unsigned Order,bool Voiced>
void SynthesizeSubframes(Channel& ch,const Parameters& p,const std::array<int32_t,16>& first,
                         const std::array<int32_t,16>& coefficients,unsigned count,unsigned subframes) {
    std::array<int32_t,832> residual{};
    auto saturate=[](int64_t v) { return (int32_t)std::clamp<int64_t>(v,INT32_MIN,INT32_MAX); };
    auto pcm=[](int64_t v) { return std::clamp<int64_t>(v,-32768,32767); };
    auto multiply=[](int64_t a,int64_t b) { return (a*b)>>16; };
    uint32_t seed=p.seed;
    const int offset=Voiced?(p.offset?25:8):(p.offset?60:25);
    int32_t* __restrict scaled=ch.scaled.data();
    int16_t* __restrict pcmOut=ch.pcm.data();
    for (unsigned s=0;s<subframes;++s) {
        const unsigned start=512+s*count;
        const auto& filter=s<2?first:coefficients;
        const int64_t gain=p.gains[s],adjustment=(ch.previousGain*65536)/gain;
        // Rescale the history when the gain changes, so LTP does not mix samples
        // captured at different gain stages.
        if (adjustment!=65536) for (unsigned i=start-16;i<start;++i)
            scaled[i]=saturate(multiply(scaled[i],adjustment));
        ch.previousGain=gain;
        if constexpr (Voiced) {
            if (!s || (s==2 && p.interpolation<4)) {
                int64_t inverse=(1ll<<47)/gain;
                if (!s) inverse=multiply(inverse,p.scale)*4;
                for (unsigned i=start-p.pitch[s]-2;i<start;++i) {
                    int64_t value=(int64_t)pcmOut[i]<<12;
                    for (unsigned k=0;k<Order;++k) value-=(int64_t)filter[k]*pcmOut[i-k-1];
                    residual[i]=saturate(multiply(inverse,pcm(Rounded(value,12))));
                }
            } else if (adjustment!=65536) {
                for (unsigned i=start-p.pitch[s]-2;i<start;++i) residual[i]=saturate(multiply(residual[i],adjustment));
            }
        }
        const int32_t* ltp=p.ltp[s].data();
        const int pitch=p.pitch[s];
        const int* pulses=p.pulses.data()+s*count;
        for (unsigned j=0;j<count;++j) {
            const unsigned i=start+j;
            const int pulse=pulses[j];
            int64_t excitation=pulse*16384ll-Sign(pulse)*1280+offset*64;
            seed=seed*196314165u+907633515u;
            if (seed&0x80000000) excitation=-excitation;
            seed+=pulse;
            if constexpr (Voiced) {
                int64_t prediction=2;
                const int32_t* r=residual.data()+i-pitch+2;
                for (unsigned k=0;k<5;++k) prediction+=multiply(r[-(int)k],ltp[k]);
                excitation+=2*prediction;residual[i]=saturate(excitation*2);
            }
            int64_t prediction=Order/2;
            const int32_t* hist=scaled+i-1;
            for (unsigned k=1;k<Order;++k) prediction+=multiply(hist[-(int)k],filter[k]);
            prediction+=multiply(hist[0],filter[0]);
            scaled[i]=saturate(excitation+16*prediction);
            pcmOut[i]=(int16_t)pcm(Rounded(multiply(scaled[i],gain>>6),8));
        }
    }
}

void Synthesize(Channel& ch,const Parameters& p,unsigned rate,unsigned subframes,int16_t* out) {
    unsigned count=rate/200,samples=count*subframes;
    auto coefficients=Lpc(p.lsf,p.order),first=coefficients;
    if (p.interpolation<4) {
        std::array<int,16> interpolated{};
        for (unsigned k=0;k<p.order;++k) interpolated[k]=ch.lsf[k]+((int(p.interpolation)*(p.lsf[k]-ch.lsf[k]))>>2);
        first=Lpc(interpolated,p.order);
    }
    if (p.order==16) {
        if (p.type==2) SynthesizeSubframes<16,true>(ch,p,first,coefficients,count,subframes);
        else SynthesizeSubframes<16,false>(ch,p,first,coefficients,count,subframes);
    } else {
        if (p.type==2) SynthesizeSubframes<10,true>(ch,p,first,coefficients,count,subframes);
        else SynthesizeSubframes<10,false>(ch,p,first,coefficients,count,subframes);
    }
    std::copy_n(ch.pcm.data()+512,samples,out);
    std::memmove(ch.pcm.data(),ch.pcm.data()+samples,512*sizeof(ch.pcm[0]));
    std::memmove(ch.scaled.data(),ch.scaled.data()+samples,512*sizeof(int32_t));
    ch.lsf=p.lsf;ch.have=true;
}
} // namespace

// Persistent SILK state: both channel states, stereo weights, mid/side history,
// and the resampler's allpass/FIR/delay memory (all needed to resume mid-stream).
struct OpusSilk::State {
    Channel channels[2];
    unsigned rate=0,coded=0;
    std::array<int,2> weights{};
    double mid1=0,mid2=0,side1=0;
    std::array<std::array<int32_t,6>,2> allpass{};
    std::array<std::array<int16_t,8>,2> fir{};
    std::array<std::array<int16_t,7>,2> delay{};
    unsigned inputDelay=0,ratio=0;
    double concealGain=1;
    // The first frame after a stereo packet is mono: its right output still goes through channel
    // 1's resampler, whose state continues from the stereo frames (libopus's stereo_to_mono).
    bool collapse=false;
};
struct OpusSilk::Impl : State {
    // Reused by Resample for the upsampled working buffer; not part of the saved state.
    std::vector<int16_t> upScratch_;

    // Reconfigures the decoder when the sample rate or channel count changes, as libopus's
    // silk_Decode does: a rate change discards everything. A channel-count change keeps channel 0
    // and the mid history (mono output is the mid signal one sample late, so clearing it would put
    // a click in the first frame after the switch). Mono to stereo starts the side channel, its
    // history and the prediction weights afresh, and its resampler from channel 0's; stereo to mono
    // drops the weights and side history, which mono does not use.
    void Setup(unsigned hz,unsigned count) {
        if (rate!=hz) {
            *this=Impl{};rate=hz;
            ratio=48000/hz;inputDelay=hz==8000?0:hz==12000?4:7;
        }
        if (coded!=count) {
            weights={};side1=0;
            if (count==2) {
                channels[1]=Channel{};collapse=false;
                if (coded) { allpass[1]=allpass[0];fir[1]=fir[0];delay[1]=delay[0]; }
            } else collapse=coded==2;
            coded=count;
        }
    }

    // Upsamples the internal 8/12/16 kHz signal to 48 kHz with the published SILK
    // resampler design (allpass cascade + 12-tap polyphase FIR), implemented here
    // generically rather than via reference routines. A mono packet's unmix produces
    // identical channels, so only one is filtered and both outputs take its value.
    template<class Sample>
    void Resample(const Sample* left,const Sample* right,size_t count,std::vector<float>& out,bool mono) {
#ifdef CORDINAL_CODEC_TRACE
        auto real=[](Sample v) {
            if constexpr (std::is_same_v<Sample,int16_t>) return double(v)/32768.0;
            else return double(v);
        };
        if (std::getenv("CORDINAL_SILK_NATIVE"))
            for (size_t i=0;i<count;++i) fprintf(stderr,"lp %.12g %.12g\n",real(left[i]),real(right[i]));
#endif
        size_t start=out.size();out.resize(start+count*ratio*2);
        // Published SILK filter-design coefficients, applied by this generic
        // allpass cascade and polyphase convolution. No reference routines.
        constexpr int32_t coefficients[2][3]={{1746,14986,39083},{6854,25769,55542}};
        // 16.16 phase increment per output sample; `ratio` is the integer decimation factor.
        uint32_t increment=(uint32_t)((uint64_t(rate)*2*65536+47999)/48000);
        const size_t upCount=count*2+8;
        if (upScratch_.size()<upCount*2) upScratch_.resize(upCount*2);
        int16_t* upChannels[2]={upScratch_.data(),upScratch_.data()+upCount};
        // Both channels are upsampled before the convolution, which then runs once per
        // output sample for the pair and stores them as one 8-byte interleaved write.
        const unsigned used=mono?1:2;
        for (unsigned ch=0;ch<used;++ch) {
            const Sample* input=ch?right:left;
            int16_t* up=upChannels[ch];
            std::copy(fir[ch].begin(),fir[ch].end(),up);
            int16_t delayed[1024];
            const int16_t* delayedIn=nullptr;
            if (inputDelay) {
                for (unsigned d=0;d<inputDelay;++d) delayed[d]=delay[ch][d];
                for (size_t i=0;i<count;++i) {
                    if constexpr (std::is_same_v<Sample,int16_t>) delayed[inputDelay+i]=input[i];
                    else delayed[inputDelay+i]=(int16_t)std::clamp((int)std::lround(input[i]*32768),-32768,32767);
                }
                for (unsigned d=0;d<inputDelay;++d) delay[ch][d]=delayed[count+d];
                delayedIn=delayed;
            }
            int32_t* state=allpass[ch].data();
            int32_t a0=state[0],b0=state[1],c0=state[2],a1=state[3],b1=state[4],c1=state[5];
            for (size_t i=0;i<count;++i) {
                int16_t sample;
                if (delayedIn) sample=delayedIn[i];
                else if constexpr (std::is_same_v<Sample,int16_t>) sample=input[i];
                else sample=(int16_t)std::clamp((int)std::lround(input[i]*32768),-32768,32767);
                // The two allpass branches share their input and stay independent, so they
                // are unrolled side by side with their six states held in locals.
                int64_t v0=sample*1024,v1=v0;
                int64_t e0=((v0-a0)*coefficients[0][0])>>16,e1=((v1-a1)*coefficients[1][0])>>16;
                int32_t t0=(int32_t)(v0+e0),t1=(int32_t)(v1+e1);
                v0=a0+e0;v1=a1+e1;a0=t0;a1=t1;
                e0=((v0-b0)*coefficients[0][1])>>16;e1=((v1-b1)*coefficients[1][1])>>16;
                t0=(int32_t)(v0+e0);t1=(int32_t)(v1+e1);
                v0=b0+e0;v1=b1+e1;b0=t0;b1=t1;
                e0=((v0-c0)*coefficients[0][2])>>16;e1=((v1-c1)*coefficients[1][2])>>16;
                t0=(int32_t)(v0+e0);t1=(int32_t)(v1+e1);
                v0=c0+e0;v1=c1+e1;c0=t0;c1=t1;
                up[8+i*2]=(int16_t)std::clamp(Rounded(v0,10),-32768,32767);
                up[8+i*2+1]=(int16_t)std::clamp(Rounded(v1,10),-32768,32767);
            }
            state[0]=a0;state[1]=b0;state[2]=c0;state[3]=a1;state[4]=b1;state[5]=c1;
        }
        const int16_t* upLeft=upChannels[0];
        const int16_t* upRight=upChannels[1];
        if (!mono && FastAudioKernels()) {
            AudioSilkResampleStereoAvx2(upLeft,upRight,count*ratio,increment,resamplerTaps[0].data(),out.data()+start);
        } else {
            uint32_t at=0;
            float* __restrict dst=out.data()+start;
            for (size_t i=0;i<count*ratio;++i,at+=increment) {
                unsigned phase=((at&65535)*12)>>16,offset=at>>16;
                const __m128i taps=_mm_loadu_si128((const __m128i*)resamplerTaps[phase].data());
                auto dot=[&](const int16_t* up) {
                    // Four 32-bit pair sums; no pair can overflow (|tap| <= 30567). They are
                    // widened before adding, since the eight-tap total can exceed 32 bits.
                    __m128i pairs=_mm_madd_epi16(_mm_loadu_si128((const __m128i*)(up+offset)),taps);
                    __m128i signs=_mm_srai_epi32(pairs,31);
                    __m128i halves=_mm_add_epi64(_mm_unpacklo_epi32(pairs,signs),_mm_unpackhi_epi32(pairs,signs));
                    int64_t sum=_mm_cvtsi128_si64(halves)+_mm_cvtsi128_si64(_mm_unpackhi_epi64(halves,halves));
                    return std::clamp(Rounded(sum,15),-32768,32767)*(1.0f/32768);
                };
                float s=dot(upLeft);
                dst[i*2]=s;
                dst[i*2+1]=mono?s:dot(upRight);
            }
        }
        std::copy_n(upLeft+upCount-8,8,fir[0].begin());
        if (!mono) std::copy_n(upRight+upCount-8,8,fir[1].begin());
    }

    bool Decode(OpusRange& r,unsigned count,unsigned hz,unsigned ms,std::vector<float>& out) {
        if (count<1 || count>2 || (hz!=8000 && hz!=12000 && hz!=16000) || (ms!=10 && ms!=20 && ms!=40 && ms!=60)) return false;
        Setup(hz,count);
        concealGain=1;
        unsigned frames=std::max(ms/20,1u),subframes=ms==10?2:4;
        // Per frame, per channel: the VAD active flag; then per channel: the LBRR
        // (low-bitrate redundancy) bitmask covering the preceding frames.
        bool active[2][3]{};unsigned lbrr[2]{};
        for (unsigned ch=0;ch<count;++ch) {
            for (unsigned f=0;f<frames;++f) active[ch][f]=r.Bit(1);
            lbrr[ch]=r.Bit(1);
        }
        if (frames>1) for (unsigned ch=0;ch<count;++ch) if (lbrr[ch])
            lbrr[ch]=r.Icdf(frames==2?Model(LBRR_flags_2_iCDF):Model(LBRR_flags_3_iCDF))+1;
        // LBRR frames carry a redundant copy of earlier frames, decoded first.
        Channel redundant[2];
        for (unsigned f=0;f<frames;++f) for (unsigned ch=0;ch<count;++ch) if (lbrr[ch]&(1u<<f)) {
            if (count==2 && !ch) { StereoWeights(r);if (!(lbrr[1]&(1u<<f))) r.Icdf(stereo_only_code_mid_iCDF); }
            bool previous=f && (lbrr[ch]&(1u<<(f-1)));
            ReadParameters(r,redundant[ch],hz,subframes,true,previous,!previous);
        }
        bool sideCoded=true;
        const size_t samples=(size_t)(hz/200)*subframes;
        // Main frames: stereo weights, mid-only flag, then mid (and side) parameters.
        for (unsigned f=0;f<frames;++f) {
            auto nextWeights=count==2?StereoWeights(r):std::array<int,2>{};
            bool midOnly=count==2 && !active[1][f] && r.Icdf(stereo_only_code_mid_iCDF);
            auto midParameters=ReadParameters(r,channels[0],hz,subframes,active[0][f],f!=0,f==0);
            int16_t mid[320],side[320]{},left[320],right[320];
            Synthesize(channels[0],midParameters,hz,subframes,mid);
            if (count==2 && !midOnly) {
                auto sideParameters=ReadParameters(r,channels[1],hz,subframes,active[1][f],f!=0 && sideCoded,f==0);
                Synthesize(channels[1],sideParameters,hz,subframes,side);
            } else if (count==2) channels[1]=Channel{};
            sideCoded=!midOnly;
            // Ramp the stereo weights over ~8 ms, then unmix mid/side to left/right
            // with the 3-tap inter-frame prediction (RFC 4.2.8).
            int ramp=8*hz/1000,step[2]{};
            for (unsigned k=0;k<2;++k) step[k]=Rounded(int64_t(nextWeights[k]-weights[k])*(65536/ramp),16);
            // The predictor history is normalized for concealment's benefit; round it to sample
            // units once per frame and predict in integers, like the rest of the unmix.
            int32_t middle1=(int32_t)std::lround(mid1*32768),middle2=(int32_t)std::lround(mid2*32768);
            int32_t sideHistory=(int32_t)std::lround(side1*32768);
            for (unsigned i=0;i<samples;++i) {
                int w0=(int)i<ramp?weights[0]+((int)i+1)*step[0]:nextWeights[0];
                int w1=(int)i<ramp?weights[1]+((int)i+1)*step[1]:nextWeights[1];
                int64_t middle=middle1,sum=middle2+2*middle+mid[i];
                int64_t prediction=sideHistory*256ll+((sum*512*w0)>>16)+((middle*2048*w1)>>16);
                int sideSample=std::clamp(Rounded(prediction,8),-32768,32767);
                left[i]=(int16_t)std::clamp<int64_t>(middle+sideSample,-32768,32767);
                right[i]=(int16_t)std::clamp<int64_t>(middle-sideSample,-32768,32767);
                middle2=middle1;middle1=mid[i];sideHistory=side[i];
            }
            mid1=middle1/32768.0;mid2=middle2/32768.0;side1=sideHistory/32768.0;
            weights=nextWeights;
#ifdef CORDINAL_CODEC_TRACE
            fprintf(stderr,"silk %u %u %u %u %08x\n",hz,count,midParameters.type,r.Tell(),r.FinalRange());
#endif
            Resample(left,right,samples,out,count==1 && !std::exchange(collapse,false));
        }
        // SILK reads a fixed number of bounded symbols and permits arithmetic
        // zero extension at the end of a frame. CELT enforces its own bit budget.
        return r.Healthy();
    }

    // Packet-loss concealment: repeats the last pitch period with a decaying gain,
    // then re-runs the stereo unmix. Used when a SILK payload is empty.
    bool Conceal(unsigned count,unsigned hz,unsigned ms,std::vector<float>& out) {
        if (count<1 || count>2 || (hz!=8000 && hz!=12000 && hz!=16000) || !ms || ms>60) return false;
        Setup(hz,count);
        std::vector<double> left(ms*hz/1000),right(left.size());
        // ~0.75 decay per 20 ms, applied continuously per sample.
        const double decay=std::pow(0.75,1000.0/(hz*20));
        for (unsigned i=0;i<left.size();++i) {
            double values[2]{};
            for (unsigned ch=0;ch<count;++ch) {
                auto& state=channels[ch];
                unsigned lag=state.type==2?std::clamp(state.lag,int(hz/500),int(hz*18/1000)):hz/100;
                values[ch]=state.pcm[512-lag+i%lag]/32768.0*concealGain;
            }
            double predicted=(mid2+2*mid1+values[0])*weights[0]/32768;
            left[i]=Clip((1+weights[1]/8192.0)*mid1+side1+predicted);
            right[i]=Clip((1-weights[1]/8192.0)*mid1-side1-predicted);
            mid2=mid1;mid1=values[0];side1=values[1];
            concealGain*=decay;
        }
        Resample(left.data(),right.data(),left.size(),out,count==1 && !std::exchange(collapse,false));return true;
    }
};

OpusSilk::OpusSilk():impl_(std::make_unique<Impl>()) {}
OpusSilk::~OpusSilk()=default;
void OpusSilk::Reset() { *impl_=Impl{}; }
std::shared_ptr<const OpusSilk::State> OpusSilk::Save() const { return std::make_shared<State>(*impl_); }
void OpusSilk::Load(const State& state) { static_cast<State&>(*impl_)=state; }
bool OpusSilk::Decode(OpusRange& r,unsigned ch,unsigned rate,unsigned ms,std::vector<float>& out) {
    out.clear();return impl_->Decode(r,ch,rate,ms,out);
}
bool OpusSilk::Conceal(unsigned ch,unsigned rate,unsigned ms,std::vector<float>& out) {
    out.clear();return impl_->Conceal(ch,rate,ms,out);
}
} // namespace nativeaudio
