// Cordinal ALAC: bounded Golomb codes, adaptive integer prediction, stereo unmixing.
// The packet syntax is defined by Apple's ALAC format; no reference decoder is linked.
// Decodes the MP4 'alac' codec; a partial frame supplies only its final n samples.
#include "native_audio.h"
#include "audio_bits.h"
#include "audio_packets.h"
#include <bit>
#include <type_traits>
#include <array>

namespace {
using namespace nativeaudio;
// Wrap to `bits` signed bits, matching ALAC's modulo arithmetic on intermediates.
int Sign(int64_t x) { return (x>0)-(x<0); }
int64_t Wrap(int64_t x,unsigned bits) { return int64_t(uint64_t(x)<<(64-bits))>>(64-bits); }

// Each refill holds at least 56 bits. The longest code is a nine-bit
// escape and a raw sample (up to 33 bits for a stereo difference).
__forceinline uint64_t Golomb(FastBits& b,unsigned k,unsigned escape) {
    b.Refill();
    const uint64_t word=b.Window();
    const unsigned prefix=63-HighestBit(~word|(1ull<<54));
    if (prefix==9) {
        b.Drop(9+escape);
        return (word<<9)>>(64-escape);
    }
    // A zero remainder uses only k-1 bits, including the k=1 unary case.
    const uint32_t tail=(uint32_t)((word<<(prefix+1))>>(64-k));
    b.Drop(prefix+1+k-(tail<2));
    return ((uint64_t(prefix)<<k)-prefix)+(tail<2?0:tail-1);
}

struct Predictor {
    unsigned order=0, shift=0, factor=0, mode=0;
    int16_t coefficients[31]{};
    // Per-channel predictor header: mode, shift, quantization factor and order/taps.
    void Header(Bits& b) {
        mode=(unsigned)b.Get(4); shift=(unsigned)b.Get(4);
        factor=(unsigned)b.Get(3); order=(unsigned)b.Get(5);
        for (unsigned i=0;i<order;++i) coefficients[i]=(int16_t)b.Signed(16);
    }
    // Fast narrow (width + shift <= 32) branchless adaptive restoration for 32-bit samples.
    // All taps, differences and remaining-error updates stay in registers with zero branch
    // mispredictions on the per-sample adaptation cutoff.
    void Restore4Narrow(int32_t* s,size_t n,unsigned width) {
        const unsigned predictionShift=shift;
        const unsigned widthShift=32-width;
        const uint32_t rounding=predictionShift?(1u<<(predictionShift-1)):0u;
        const int32_t shiftMask=predictionShift?((1<<predictionShift)-1):0;
        auto wrap32=[widthShift](uint32_t x) -> int32_t {
            return (int32_t)(x<<widthShift)>>widthShift;
        };
        for (size_t i=1;i<=4 && i<n;++i) s[i]=wrap32((uint32_t)s[i]+(uint32_t)s[i-1]);
        if (n<=5) return;
        int32_t c0=coefficients[0],c1=coefficients[1],c2=coefficients[2],c3=coefficients[3];
        int32_t base=s[0],s3=s[1],s2=s[2],s1=s[3],s0=s[4];
        for (size_t i=5;i<n;++i) {
            const int32_t residual=s[i];
            const int32_t d0=(int32_t)((uint32_t)s0-(uint32_t)base);
            const int32_t d1=(int32_t)((uint32_t)s1-(uint32_t)base);
            const int32_t d2=(int32_t)((uint32_t)s2-(uint32_t)base);
            const int32_t d3=(int32_t)((uint32_t)s3-(uint32_t)base);
            const uint32_t sum=rounding+(uint32_t)c0*(uint32_t)d0+(uint32_t)c1*(uint32_t)d1
                                       +(uint32_t)c2*(uint32_t)d2+(uint32_t)c3*(uint32_t)d3;
            const int32_t out=wrap32((uint32_t)base+(uint32_t)((int32_t)sum>>predictionShift)+(uint32_t)residual);
            s[i]=out;
            const int32_t neg=residual>>31;
            int32_t rem=(residual^neg)-neg;
            const int32_t bias=neg&shiftMask;
            auto adapt=[&](int32_t& c,int32_t d,int32_t dist) {
                const int32_t active=-(rem>0);
                const int32_t sd=(d>0)-(d<0);
                c=(int16_t)(c+(((sd^neg)-neg)&active));
                const int32_t dn=d>>31;
                const int32_t absd=(d^dn)-dn;
                rem-=dist*((absd+bias)>>predictionShift);
            };
            adapt(c3,d3,1); adapt(c2,d2,2); adapt(c1,d1,3); adapt(c0,d0,4);
            base=s3; s3=s2; s2=s1; s1=s0; s0=out;
        }
        coefficients[0]=(int16_t)c0; coefficients[1]=(int16_t)c1;
        coefficients[2]=(int16_t)c2; coefficients[3]=(int16_t)c3;
    }
    template<unsigned Order> void RestoreOrderNarrow(int32_t* s,size_t n,unsigned width) {
        const unsigned predictionShift=shift;
        const unsigned widthShift=32-width;
        const uint32_t rounding=predictionShift?(1u<<(predictionShift-1)):0u;
        const int32_t shiftMask=predictionShift?((1<<predictionShift)-1):0;
        auto wrap32=[widthShift](uint32_t x) -> int32_t {
            return (int32_t)(x<<widthShift)>>widthShift;
        };
        for (size_t i=1;i<=Order && i<n;++i) s[i]=wrap32((uint32_t)s[i]+(uint32_t)s[i-1]);
        int32_t c[Order];
        for (unsigned j=0;j<Order;++j) c[j]=coefficients[j];
        for (size_t i=Order+1;i<n;++i) {
            const int32_t base=s[i-Order-1],residual=s[i];
            int32_t diff[Order];
            uint32_t sum=rounding;
            for (unsigned j=0;j<Order;++j) {
                diff[j]=(int32_t)((uint32_t)s[i-j-1]-(uint32_t)base);
                sum+=(uint32_t)c[j]*(uint32_t)diff[j];
            }
            s[i]=wrap32((uint32_t)base+(uint32_t)((int32_t)sum>>predictionShift)+(uint32_t)residual);
            const int32_t neg=residual>>31;
            int32_t rem=(residual^neg)-neg;
            const int32_t bias=neg&shiftMask;
            for (unsigned j=Order;j--;) {
                const int32_t active=-(rem>0);
                const int32_t d=diff[j];
                const int32_t sd=(d>0)-(d<0);
                c[j]=(int16_t)(c[j]+(((sd^neg)-neg)&active));
                const int32_t dn=d>>31;
                const int32_t absd=(d^dn)-dn;
                rem-=(int32_t)(Order-j)*((absd+bias)>>predictionShift);
            }
        }
        for (unsigned j=0;j<Order;++j) coefficients[j]=(int16_t)c[j];
    }
    // General fallback for non-specialized orders, wide shifts or 32-bit (int64_t) samples.
    template<class T> void RestoreGeneral(T* s,size_t n,unsigned width,bool narrow) {
        const unsigned taps=order,predictionShift=shift;
        const int64_t rounding=predictionShift?int64_t(1)<<(predictionShift-1):0;
        int16_t coef[31];
        for (unsigned j=0;j<taps;++j) coef[j]=coefficients[j];
        for (size_t i=1;i<=taps && i<n;++i) s[i]=(T)Wrap((int64_t)s[i]+s[i-1],width);
        for (size_t i=taps+1;i<n;++i) {
            const int64_t base=s[i-taps-1],residual=s[i];
            int64_t prediction=rounding;
            if (narrow) {
                uint32_t sum=(uint32_t)prediction;
                for (unsigned j=0;j<taps;++j) sum+=(uint32_t)coef[j]*((uint32_t)s[i-j-1]-(uint32_t)base);
                prediction=(int32_t)sum;
            } else for (unsigned j=0;j<taps;++j) prediction+=coef[j]*(s[i-j-1]-base);
            s[i]=(T)Wrap(base+(prediction>>predictionShift)+residual,width);
            const int direction=Sign(residual);
            using Adaptive=std::conditional_t<sizeof(T)==4,int32_t,int64_t>;
            Adaptive remaining=(Adaptive)(residual*direction);
            for (unsigned j=taps;direction && j-- && remaining>0;) {
                Adaptive difference=(Adaptive)(base-s[i-j-1]);
                int adjustment=Sign(difference)*direction;
                coef[j]=(int16_t)(coef[j]-adjustment);
                remaining-=direction*Adaptive(taps-j)*((adjustment*difference)>>predictionShift);
            }
        }
        for (unsigned j=0;j<taps;++j) coefficients[j]=coef[j];
    }
    template<class T> void Restore(std::vector<T>& samples,unsigned width) {
        if (!order || samples.empty()) return;
        T* s=samples.data();
        const size_t n=samples.size();
        if (order==31) { for (size_t i=1;i<n;++i) s[i]=(T)Wrap((int64_t)s[i]+s[i-1],width); return; }
        const bool narrow=width+shift<=32;
        if constexpr (sizeof(T)==4) {
            if (narrow) {
                if (order==4) { Restore4Narrow(s,n,width); return; }
                if (order==6) { RestoreOrderNarrow<6>(s,n,width); return; }
                if (order==8) { RestoreOrderNarrow<8>(s,n,width); return; }
            }
        }
        RestoreGeneral(s,n,width,narrow);
    }
};

class AlacDecoder final : public PacketDecoder {
public:
    bool Open(const std::wstring& path) {
        // The magic cookie is an ALACSpecificConfig: block size, sample width, history
        // parameters, Rice limit, channel count and sample rate.
        const uint8_t* magic=media_.file.Open(path)?media_.file.View(0,4):nullptr;
        const bool caf=magic && Is(magic,"caff");
        if (!(caf?media_.OpenCaf(path):media_.OpenMp4(path)) || media_.codec!=0x616c6163) return false;
        // A CAF cookie may wrap the config in QuickTime atoms: 'frma' naming the format, then an
        // 'alac' atom whose version and flags come before it. Unwrap both.
        auto& c=media_.config;
        if (caf && c.size()>=12 && !memcmp(c.data()+4,"frma",4)) c.erase(c.begin(),c.begin()+12);
        if (caf && c.size()>=12 && !memcmp(c.data()+4,"alac",4)) c.erase(c.begin(),c.begin()+12);
        if (media_.config.size()<24) return false;
        const auto* p=media_.config.data();
        block_=U32(p,true); bits_=p[5]; historyWeight_=p[6]; historyStart_=p[7]; riceLimit_=p[8]; channels_=p[9];
        unsigned rate=U32(p+20,true);
        if (p[4] || !block_ || block_>65536 || bits_<4 || bits_>32 || !riceLimit_ || riceLimit_>31 ||
            !channels_ || channels_>8 || !rate || rate>768000 || rate!=media_.rate) return false;
        return Ready(rate,true);
    }
    bool LosslessFormat(PcmFormat& f) const override {
        if (channels_>2 || bits_>24) return false;
        f.rate=rate_;f.channels=channels_;f.bits=bits_;f.frames=(uint64_t)std::llround(Duration()*rate_);
        return true;
    }
private:
    // Decode residuals with an adaptive Golomb parameter; runs of zeros are coded at once.
    template<class T> bool Residuals(Bits& bits,std::vector<T>& values,unsigned width,unsigned factor) {
        FastBits b(bits);
        FastBits::Tail tail;
        uint32_t mean=historyStart_;
        const uint32_t weight=historyWeight_*factor/4;
        const unsigned limit=riceLimit_;
        const uint64_t maxV=uint64_t(1)<<width;
        T* dst=values.data();
        const size_t total=values.size();
        unsigned signOffset=0;
        for (size_t i=0;i<total;) {
            // One bounds check covers the sample and its optional zero run.
            if (!b.Safe() && !b.Pad(tail)) return false;
            const unsigned k=std::min(HighestBit((mean>>9)+3),limit);
            const uint64_t code=Golomb(b,k,width), v=code+signOffset;
            if (v>maxV) return false;
            dst[i++]=(T)((v>>1) ^ (uint64_t(0)-(v&1)));
            mean=code>65535?65535:uint32_t(weight*(uint32_t)v+mean-((weight*mean)>>9));
            signOffset=0;
            if (mean<128 && i<total) {
                const unsigned kr=mean?7-HighestBit(mean)+((mean+16)>>6):8;
                const unsigned eff=std::min(kr,limit);
                // Match original divisor mask ((1<<kr)-1)&((1<<limit)-1) == (1<<min(kr,limit))-1.
                const uint64_t run=eff==kr?Golomb(b,kr,16):[&]() -> uint64_t {
                    b.Refill();
                    const uint64_t word=b.Window();
                    const unsigned prefix=63-HighestBit(~word|(1ull<<54));
                    if (prefix==9) { b.Drop(25); return (word<<9)>>48; }
                    const uint32_t t=(uint32_t)((word<<(prefix+1))>>(64-kr));
                    b.Drop(prefix+1+kr-(t<2));
                    return uint64_t(prefix)*((1u<<eff)-1)+(t<2?0:t-1);
                }();
                if (run>total-i) return false;
                std::fill_n(dst+i,(size_t)run,0);
                i+=(size_t)run; signOffset=run<65535; mean=0;
            }
        }
        return b.Commit();
    }
    bool Decode(const uint8_t* p,size_t bytes,std::vector<float>& out) override {
        return bits_<=24?DecodeSamples<int32_t>(p,bytes,out):DecodeSamples<int64_t>(p,bytes,out);
    }
    // An ALAC frame is a sequence of 3-bit-tagged elements, one or two channels each, with
    // its own predictor header and optional stereo matrix parameters.
    template<class T> bool DecodeSamples(const uint8_t* p,size_t bytes,std::vector<float>& out) {
        Bits b(p,bytes);
        unsigned channel=0, count=0;
        auto& planar=planar_;
        auto& values=[&]() -> std::array<std::vector<T>,2>& {
            if constexpr (sizeof(T)==4) return samples32_;else return samples64_;
        }();
        while (b.Good() && b.Left()>=3) {
            unsigned tag=(unsigned)b.Get(3);
            if (tag==7) break;
            if (tag==6) { size_t n=(size_t)b.Get(4); if (n==15) n+=b.Get(8)-1; b.Skip(n*8); continue; }
            if (tag==4) { b.Skip(4); bool align=b.Get(1)!=0; size_t n=(size_t)b.Get(8); if (n==255) n+=b.Get(8); if (align) b.Align(); b.Skip(n*8); continue; }
            if (tag!=0 && tag!=1 && tag!=3) return false;
            unsigned pair=tag==1?2:1;
            b.Skip(4);
            if (b.Get(12) || channel+pair>channels_) return false;
            bool partial=b.Get(1)!=0;
            unsigned low=(unsigned)b.Get(2)*8; bool raw=b.Get(1)!=0;
            unsigned n=partial?(unsigned)b.Get(32):block_;
            if (!n || n>block_ || low>16 || low>=bits_ || (channel && n!=count)) return false;
            if (!channel) {
                count=n;
                if (channels_<=2) out.resize(size_t(n)*2);
                else planar.resize(size_t(n)*channels_);
            }
            for (unsigned c=0;c<pair;++c) values[c].resize(n);
            unsigned matrixShift=0; int matrixWeight=0;
            // Raw channels are stored as signed bits_-wide samples with no prediction.
            if (raw) {
                low=0;
                for (unsigned i=0;i<n;++i) for (unsigned c=0;c<pair;++c) values[c][i]=(T)b.Signed(bits_);
            } else {
                matrixShift=(unsigned)b.Get(8); matrixWeight=(int)b.Signed(8);
                if (matrixShift>31) return false;
                Predictor pred[2];
                for (unsigned c=0;c<pair;++c) { pred[c].Header(b); if (pred[c].mode>1) return false; }
                if (low==8) {
                    const size_t total=size_t(n)*pair;
                    lows8_.resize(total+1);
                    FastBits fb(b); FastBits::Tail tail;
                    size_t i=0;
                    for (;i+7<=total;i+=7) {
                        if (!fb.Safe() && !fb.Pad(tail)) return false;
                        fb.Refill();
                        uint64_t word=fb.Window();
                        fb.Drop(56);
#ifdef _MSC_VER
                        word=_byteswap_uint64(word);
#else
                        word=__builtin_bswap64(word);
#endif
                        memcpy(lows8_.data()+i,&word,8);
                    }
                    if (!fb.Commit()) return false;
                    for (;i<total;++i) lows8_[i]=(uint8_t)b.Get(8);
                } else if (low==16) {
                    const size_t total=size_t(n)*pair;
                    lows16_.resize(total);
                    FastBits fb(b); FastBits::Tail tail;
                    size_t i=0;
                    for (;i+3<=total;i+=3) {
                        if (!fb.Safe() && !fb.Pad(tail)) return false;
                        fb.Refill();
                        uint64_t word=fb.Window();
                        fb.Drop(48);
                        lows16_[i]=(uint16_t)(word>>48);
                        lows16_[i+1]=(uint16_t)(word>>32);
                        lows16_[i+2]=(uint16_t)(word>>16);
                    }
                    if (!fb.Commit()) return false;
                    for (;i<total;++i) lows16_[i]=(uint16_t)b.Get(16);
                }
                unsigned width=bits_-low+pair-1;
                for (unsigned c=0;c<pair;++c) {
                    if (!Residuals(b,values[c],width,pred[c].factor)) return false;
                    if (pred[c].mode) for (unsigned i=1;i<n;++i) values[c][i]=(T)Wrap((int64_t)values[c][i]+values[c][i-1],width);
                    pred[c].Restore(values[c],width);
                }
            }
            const double scale=std::ldexp(1.0,1-(int)bits_);
            // Stereo of up to 24 bits mixes exactly in 32-bit lanes when side*matrixWeight fits
            // in int32_t (always true for matrixWeight in {0,1} or bits_-low <= 23).
            unsigned first=0;
            if constexpr (sizeof(T)==4) if (channels_==2 && pair==2 && (matrixWeight==0 || matrixWeight==1 || bits_-low<=23)) {
                const __m128i widthShift=_mm_cvtsi32_si128(32-bits_),matrixCount=_mm_cvtsi32_si128(matrixShift),lowCount=_mm_cvtsi32_si128(low);
                const __m128i mask16=_mm_set1_epi32(0xFFFF),zero=_mm_setzero_si128(),mwVec=_mm_set1_epi32(matrixWeight);
                const __m128 gain=_mm_set1_ps((float)scale);
                const int32_t* leftSrc=values[0].data();
                const int32_t* rightSrc=values[1].data();
                float* dst=out.data();
                for (;first+4<=n;first+=4) {
                    __m128i l=_mm_loadu_si128((const __m128i*)(leftSrc+first));
                    __m128i r=_mm_loadu_si128((const __m128i*)(rightSrc+first));
                    if (matrixWeight==1) {
                        __m128i side=r; r=_mm_sub_epi32(l,_mm_sra_epi32(r,matrixCount)); l=_mm_add_epi32(r,side);
                    } else if (matrixWeight) {
                        __m128i side=r;
                        __m128i p02=_mm_mul_epu32(r,mwVec);
                        __m128i p13=_mm_mul_epu32(_mm_srli_si128(r,4),mwVec);
                        __m128i prod=_mm_unpacklo_epi32(_mm_shuffle_epi32(p02,0x08),_mm_shuffle_epi32(p13,0x08));
                        r=_mm_sub_epi32(l,_mm_sra_epi32(prod,matrixCount));
                        l=_mm_add_epi32(r,side);
                    }
                    if (low==8) {
                        __m128i w16=_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(lows8_.data()+first*2)),zero);
                        l=_mm_or_si128(_mm_sll_epi32(l,lowCount),_mm_and_si128(w16,mask16));
                        r=_mm_or_si128(_mm_sll_epi32(r,lowCount),_mm_srli_epi32(w16,16));
                    } else if (low==16) {
                        __m128i w16=_mm_loadu_si128((const __m128i*)(lows16_.data()+first*2));
                        l=_mm_or_si128(_mm_sll_epi32(l,lowCount),_mm_and_si128(w16,mask16));
                        r=_mm_or_si128(_mm_sll_epi32(r,lowCount),_mm_srli_epi32(w16,16));
                    }
                    l=_mm_sra_epi32(_mm_sll_epi32(l,widthShift),widthShift);
                    r=_mm_sra_epi32(_mm_sll_epi32(r,widthShift),widthShift);
                    __m128 leftFloat=_mm_mul_ps(_mm_cvtepi32_ps(l),gain),rightFloat=_mm_mul_ps(_mm_cvtepi32_ps(r),gain);
                    _mm_storeu_ps(dst+first*2,_mm_unpacklo_ps(leftFloat,rightFloat));
                    _mm_storeu_ps(dst+first*2+4,_mm_unpackhi_ps(leftFloat,rightFloat));
                }
            }
            for (unsigned i=first;i<n;++i) {
                if (pair==2 && matrixWeight) {
                    int64_t r=values[0][i]-(((int64_t)values[1][i]*matrixWeight)>>matrixShift);
                    values[0][i]=(T)(r+values[1][i]); values[1][i]=(T)r;
                }
                for (unsigned c=0;c<pair;++c) {
                    int64_t v=values[c][i];
                    if (low==8) v=(int64_t)((uint64_t(v)<<8)|lows8_[i*pair+c]);
                    else if (low==16) v=(int64_t)((uint64_t(v)<<16)|lows16_[i*pair+c]);
                    float sample=(float)(Wrap(v,bits_)*scale);
                    if (channels_==1) out[i*2]=out[i*2+1]=sample;
                    else if (channels_==2) out[i*2+channel+c]=sample;
                    else planar[size_t(channel+c)*n+i]=sample;
                }
            }
            channel+=pair;
        }
        if (!b.Good() || channel!=channels_ || !count) return false;
        if (channels_<=2) return true;
        out.resize(size_t(count)*2);
        // ALAC order: C,L,R,(Ls,Rs),(Cs),LFE. Normalize before Cordinal's downmix.
        static constexpr uint8_t order[9][8]={{},{0},{0,1},{1,2,0},{1,2,0,3},{1,2,0,3,4},
            {1,2,0,5,3,4},{1,2,0,6,3,4,5},{3,4,0,7,5,6,1,2}};
        for (unsigned i=0;i<count;++i) {
            float v[8]{}; for (unsigned c=0;c<channels_;++c) v[c]=planar[size_t(order[channels_][c])*count+i];
            Mix(v,channels_,out.data()+i*2);
        }
        return true;
    }
    unsigned block_=0,bits_=0,channels_=0,historyWeight_=0,historyStart_=0,riceLimit_=0;
    std::array<std::vector<int32_t>,2> samples32_;
    std::array<std::vector<int64_t>,2> samples64_;
    std::vector<uint8_t> lows8_;
    std::vector<uint16_t> lows16_;
    std::vector<float> planar_;
};
} // namespace

std::unique_ptr<Decoder> OpenAlacDecoder(const std::wstring& path) {
    auto d=std::make_unique<AlacDecoder>();
    if (!d->Open(path)) return nullptr;
    return d;
}
