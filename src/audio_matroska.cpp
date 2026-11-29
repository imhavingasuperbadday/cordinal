// Cordinal Matroska/WebM audio demuxer. EBML and block lacing follow RFC 8794/9559.
// Selects the first preferred enabled audio track, indexes clusters in a single sequential
// pass with zero-allocation Opus/PCM frame sizing, computes per-packet timestamps and
// decodes codec-private headers to samples; PCM tracks are handled directly here.
#include "native_audio.h"
#include "audio_packets.h"
#include "audio_bits.h"
#include "audio_opus_packet.h"
#include <array>
#include <span>

namespace nativeaudio {
namespace {
// One EBML element; `first`/`end` bound its payload and `unknown` marks an open-ended size.
struct Element { uint32_t id=0;uint64_t first=0,end=0;bool unknown=false; };
// Decode an EBML variable-length integer. Identifiers keep the leading marker bit; sizes
// strip it. An all-ones pattern is the "unknown size" case handled by the caller.
__forceinline bool Vint(std::span<const uint8_t> bytes,size_t& at,uint64_t& value,unsigned& length,bool identifier=false) {
    if (at==bytes.size() || !bytes[at]) return false;
    uint8_t head=bytes[at++],marker=128;length=1;
    while (!(head&marker)) { marker>>=1;++length; }
    if (length>(identifier?4u:8u) || length-1>bytes.size()-at) return false;
    value=identifier?head:head&(marker-1);
    for (unsigned i=1;i<length;++i) value=(value<<8)|bytes[at++];
    return true;
}
// Read the next element at `at`, resolving unknown-sized elements to the parent's end.
bool Next(File& file,uint64_t at,uint64_t end,Element& e) {
    if (at>=end) return false;
    const size_t want=(size_t)std::min<uint64_t>(12,end-at);
    const uint8_t* p=file.View(at,want);if (!p) return false;
    std::span bytes(p,want);size_t used=0;uint64_t id,size;unsigned a,b;
    if (!Vint(bytes,used,id,a,true) || !Vint(bytes,used,size,b)) return false;
    bool unknown=size==((uint64_t(1)<<(b*7))-1);
    if (!unknown && size>end-at-used) return false;
    e={(uint32_t)id,at+used,unknown?end:at+used+size,unknown};return true;
}
bool IsSegmentTopLevel(uint32_t id) {
    return id==0x1f43b675 || id==0x1654ae6b || id==0x1549a966 || id==0x1c53bb6b ||
           id==0x1254c367 || id==0x114d9b74 || id==0x1043a770 || id==0x1941a469;
}
// Element value readers; any failure flips `good` instead of throwing.
uint64_t Unsigned(File& file,const Element& e,bool& good) {
    uint64_t n=e.end-e.first;if (!n || n>8) { good=false;return 0; }
    const uint8_t* p=file.View(e.first,(size_t)n);if (!p) { good=false;return 0; }
    uint64_t value=0;for (unsigned i=0;i<n;++i) value=(value<<8)|p[i];return value;
}
int64_t Signed(File& file,const Element& e,bool& good) {
    uint64_t value=Unsigned(file,e,good);unsigned bits=(unsigned)(e.end-e.first)*8;
    return good?(bits==64?(int64_t)value:(int64_t)(value<<(64-bits))>>(64-bits)):0;
}
double Float(File& file,const Element& e,bool& good) {
    uint64_t n=e.end-e.first;if (n!=4 && n!=8) { good=false;return 0; }
    const uint8_t* p=file.View(e.first,(size_t)n);if (!p) { good=false;return 0; }
    if (n==4) { uint32_t bits=U32(p,true);float value;memcpy(&value,&bits,4);return value; }
    uint64_t bits=U64(p,true);double value;memcpy(&value,&bits,8);return value;
}
bool Binary(File& file,const Element& e,std::vector<uint8_t>& out,size_t maximum) {
    if (e.end-e.first>maximum) return false;
    const uint8_t* p=file.View(e.first,(size_t)(e.end-e.first));if (!p) return false;
    out.assign(p,p+(size_t)(e.end-e.first));return true;
}
// Read one child element inside `parent`, advancing `at`. Returns false on EOF or invalid child.
bool NextChild(File& file,const Element& parent,uint64_t& at,Element& e,bool& err) {
    if (at>=parent.end) return false;
    if (!Next(file,at,parent.end,e) || e.unknown) { err=true;return false; }
    at=e.end;return true;
}
// Map a Matroska/WebM CodecID string to a Cordinal codec (0x160 keeps the WMA format tag).
uint32_t Codec(std::string_view id) {
    static constexpr struct { const char* name; uint32_t codec; } kCodecs[] = {
        {"A_AAC", AudioAac}, {"A_AAC/MPEG2/LC", AudioAac}, {"A_AAC/MPEG4/LC", AudioAac},
        {"A_AAC/MPEG2/LC/SBR", AudioAac}, {"A_AAC/MPEG4/LC/SBR", AudioAac},
        {"A_ALAC", AudioAlac}, {"A_OPUS", AudioOpus}, {"A_FLAC", AudioFlac}, {"A_VORBIS", AudioVorbis},
        {"A_MPEG/L1", AudioMpeg}, {"A_MPEG/L2", AudioMpeg}, {"A_MPEG/L3", AudioMpeg},
        {"A_AC3", AudioAc3}, {"A_PCM/INT/LIT", AudioPcmLE}, {"A_PCM/INT/BIG", AudioPcmBE},
        {"A_PCM/FLOAT/IEEE", AudioPcmFloat}, {"A_MS/ACM", 0x160},
    };
    for (const auto& k : kCodecs) if (id == k.name) return k.codec;
    return 0;
}
// Selected audio track: codec, layout and the codec-private config/prefix bytes.
struct Track {
    uint64_t number=0,type=0,delay=0,scope=1,compression=UINT64_MAX;
    uint32_t codec=0,channels=1,bits=0,rate=8000,outputRate=0;
    bool enabled=true,preferred=true,encoded=false,encrypted=false;
    std::vector<uint8_t> config,prefix;
};
// Parse a TrackEntry. Encrypted or non-headerless compressed entries invalidate the codec.
bool ReadTrack(File& file,const Element& element,Track& t) {
    bool good=true,err=false;
    uint64_t at=element.first;
    Element e;
    while (NextChild(file,element,at,e,err)) {
        switch (e.id) {
        case 0xd7:t.number=Unsigned(file,e,good);break;
        case 0x83:t.type=Unsigned(file,e,good);break;
        case 0xb9:t.enabled=Unsigned(file,e,good)!=0;break;
        case 0x88:t.preferred=Unsigned(file,e,good)!=0;break;
        case 0x56aa:t.delay=Unsigned(file,e,good);if (t.delay>1000000000000000000ull) return false;break;
        case 0x23314f:if (Float(file,e,good)!=1) return false;break;
        case 0x86: {
            const uint64_t n = e.end - e.first;
            if (n > 128) return false;
            const uint8_t* p = file.View(e.first, (size_t)n);
            if (!p) return false;
            t.codec = Codec({(const char*)p, (size_t)n});
            break;
        }
        case 0x63a2:if (!Binary(file,e,t.config,16777216)) return false;break;
        case 0xe1: {
            uint64_t a=e.first;Element ae;
            while (NextChild(file,e,a,ae,err)) {
                if (ae.id==0xb5 || ae.id==0x78b5) {
                    double value=Float(file,ae,good);if (!std::isfinite(value) || value<1 || value>768000 || value!=std::floor(value)) return false;
                    if (ae.id==0x78b5) t.outputRate=(uint32_t)value;
                    else t.rate=(uint32_t)value;
                } else if (ae.id==0x9f) { uint64_t v=Unsigned(file,ae,good);if (!v || v>32) return false;t.channels=(uint32_t)v; }
                else if (ae.id==0x6264) { uint64_t v=Unsigned(file,ae,good);if (!v || v>64) return false;t.bits=(uint32_t)v; }
                if (!good) return false;
            }
            break;
        }
        case 0x6d80: {
            uint64_t c=e.first;Element item;
            while (NextChild(file,e,c,item,err)) {
                if (item.id!=0x6240) continue;
                if (t.encoded) return false;t.encoded=true;
                uint64_t d=item.first;Element en;
                while (NextChild(file,item,d,en,err)) {
                    if (en.id==0x5031 && Unsigned(file,en,good)!=0) return false;
                    if (en.id==0x5032) t.scope=Unsigned(file,en,good);
                    if (en.id==0x5033 && Unsigned(file,en,good)) t.encrypted=true;
                    if (en.id==0x5035) t.encrypted=true;
                    if (en.id==0x5034) {
                        t.compression=0;uint64_t f=en.first;Element cp;
                        while (NextChild(file,en,f,cp,err)) {
                            if (cp.id==0x4254) t.compression=Unsigned(file,cp,good);
                            if (cp.id==0x4255 && !Binary(file,cp,t.prefix,65536)) return false;
                            if (!good) return false;
                        }
                    }
                    if (!good || err) return false;
                }
            }
            break;
        }
        }
        if (!good || err) return false;
    }
    if (t.outputRate) t.rate=t.outputRate;
    if (t.encoded && (t.encrypted || t.compression!=3 || t.scope!=1)) t.codec=0;
    return !err && good && t.number;
}
// Compute the sample count of one packet directly from its mapped bytes (prefix + body).
bool PacketSamples(const PacketFile& out,const uint8_t* body,uint32_t bodyBytes,unsigned align,unsigned& samples) {
    const uint32_t totalBytes=bodyBytes+(uint32_t)out.prefix.size();
    if (out.codec==AudioAac) { samples=1024;return true; }
    if (out.codec==AudioAc3) { samples=1536;return true; }
    if (out.codec==AudioPcmLE || out.codec==AudioPcmBE || out.codec==AudioPcmFloat) {
        if (!align || totalBytes%align) return false;
        samples=totalBytes/align;
        return samples<=65536;
    }
    if (out.codec!=AudioOpus && out.codec!=AudioAlac) { samples=0;return true; }
    std::vector<uint8_t> merged;
    const uint8_t* p=body;
    uint32_t sz=bodyBytes;
    if (!out.prefix.empty()) {
        merged.reserve(totalBytes);
        merged.assign(out.prefix.begin(),out.prefix.end());
        merged.insert(merged.end(),body,body+bodyBytes);
        p=merged.data();sz=totalBytes;
    }
    if (out.codec==AudioOpus) return OpusPacket::ParseSamples({p,sz},samples);
    Bits b(p,sz);b.Skip(19);bool partial=b.Get(1)!=0;b.Skip(3);
    samples=partial?(unsigned)b.Get(32):U32(out.config.data(),true);
    return b.Good() && samples && samples<=65536;
}
// State kept while indexing clusters sequentially in a single pass.
struct IndexState {
    uint64_t track=0,scale=1000000;
    unsigned align=0;
    bool seenPadding=false,inlineTimestamps=false,hasFirstTime=false;
    int64_t lastTime=INT64_MIN,firstTimeNs=0;
};
// Read one (Simple)Block: track, signed cluster offset, lacing mode and payload sizes.
// Sizes split into packets directly from the mapped bytes, computing packet sample counts
// inline so a second/third pass over the file is avoided.
bool Block(PacketFile& out,const Element& element,int64_t cluster,int64_t padding,IndexState& st) {
    if (element.end-element.first>32*1024*1024 || element.end-element.first<4) return false;
    const size_t blockSize=(size_t)(element.end-element.first);
    const uint8_t* p=out.file.View(element.first,blockSize);if (!p) return false;
    std::span bytes(p,blockSize);size_t at=0;uint64_t number;unsigned length;
    if (!Vint(bytes,at,number,length) || bytes.size()-at<3) return false;
    if (number!=st.track) return true;
    if (st.seenPadding) return false;
    int64_t relative=(int16_t)U16(p+at,true);unsigned lacing=(p[at+2]>>1)&3;at+=3;
    if (cluster>INT64_MAX-std::max<int64_t>(relative,0)) return false;
    int64_t time=cluster+relative;
    if (time<st.lastTime || time>INT64_MAX/(int64_t)st.scale) return false;
    st.lastTime=time;
    const int64_t timeNs=time*(int64_t)st.scale;
    if (st.inlineTimestamps) {
        if (!st.hasFirstTime) { st.hasFirstTime=true;st.firstTimeNs=timeNs; }
        else {
            const double expected=st.firstTimeNs+out.frames*(1000000000.0/out.rate);
            if (std::abs(timeNs-expected)>st.scale+2000000000.0/out.rate) return false;
        }
    } else {
        out.timestamps.emplace_back(out.packets.size(),timeNs);
    }
    unsigned count=1;
    if (lacing) { if (at==bytes.size()) return false;count=p[at++]+1;if (count<2) return false; }
    std::array<uint32_t,256> sizes{};uint64_t sum=0;
    if (lacing==2) {
        if ((bytes.size()-at)%count) return false;
        const uint32_t each=(uint32_t)((bytes.size()-at)/count);
        for (unsigned i=0;i<count;++i) sizes[i]=each;
    } else {
        int64_t previous=0;
        for (unsigned i=0;i+1<count;++i) {
            uint64_t size=0;
            if (lacing==1) {
                unsigned part;
                do { if (at==bytes.size()) return false;part=p[at++];size+=part; } while (part==255);
            } else if (lacing==3) {
                uint64_t value;if (!Vint(bytes,at,value,length)) return false;
                int64_t current=i?previous+(int64_t)value-((int64_t(1)<<(length*7-1))-1):(int64_t)value;
                if (current<0) return false;size=(uint64_t)current;previous=current;
            }
            if (size>16777216) return false;sizes[i]=(uint32_t)size;sum+=size;
        }
        if (sum>bytes.size()-at) return false;sizes[count-1]=(uint32_t)(bytes.size()-at-sum);
    }
    for (unsigned i=0;i<count;++i) {
        if (sizes[i]>16777216-out.prefix.size() || sizes[i]>bytes.size()-at || out.packets.size()>=8000000) return false;
        unsigned samples=0;
        if (!PacketSamples(out,p+at,sizes[i],st.align,samples)) return false;
        out.packets.push_back({element.first+at,out.frames,sizes[i]+(uint32_t)out.prefix.size(),samples});
        out.frames+=samples;
        at+=sizes[i];
    }
    if (padding) {
        if (padding>0) { out.trimEndNs=(uint64_t)padding;st.seenPadding=true; }
        else {
            if (out.packets.size()!=count || padding==INT64_MIN) return false;
            out.trimStartNs=(uint64_t)-padding;
        }
        if (out.trimStartNs>1000000000000000000ull || out.trimEndNs>1000000000000000000ull) return false;
    }
    return at==bytes.size();
}
// Index one cluster (known or unknown size), advancing `outEnd` to its end offset.
bool IndexCluster(PacketFile& out,const Element& cluster,IndexState& st,uint64_t& outEnd) {
    bool good=true;
    int64_t timestamp=-1;
    uint64_t at=cluster.first;
    while (at<cluster.end) {
        Element e;
        if (!Next(out.file,at,cluster.end,e)) return false;
        if (cluster.unknown && IsSegmentTopLevel(e.id)) break;
        if (e.unknown) return false;
        if (e.id==0xe7) {
            uint64_t n=Unsigned(out.file,e,good);if (!good || n>uint64_t(INT64_MAX)) return false;
            timestamp=(int64_t)n;
        } else if (e.id==0xa3) {
            if (timestamp<0 || !Block(out,e,timestamp,0,st)) return false;
        } else if (e.id==0xa0) {
            Element block,item;int64_t padding=0;uint64_t p=e.first;bool err=false;
            while (NextChild(out.file,e,p,item,err)) {
                if (item.id==0xa1) { if (block.id) return false;block=item; }
                if (item.id==0x75a2) padding=Signed(out.file,item,good);
                if (!good) return false;
            }
            if (err || !block.id || timestamp<0 || !Block(out,block,timestamp,padding,st)) return false;
        }
        at=e.end;
    }
    outEnd=at;
    return true;
}
bool FinalizeTrack(PacketFile& out,Track& selected,uint64_t scale) {
    if (!selected.number) return false;
    out.codec=selected.codec;out.rate=selected.rate;out.channels=selected.channels;out.sampleBits=selected.bits;
    out.config=std::move(selected.config);out.prefix=std::move(selected.prefix);out.delayNs=selected.delay;
    out.matroska=true;out.timestampScale=scale;out.mkvTrack=selected.number;
    if (out.codec==0x160) {
        if (out.config.size()<18 || U16(out.config.data()+16)>out.config.size()-18) return false;
        out.codec=U16(out.config.data());out.channels=U16(out.config.data()+2);out.rate=U32(out.config.data()+4);
        if (out.codec!=0x160 && out.codec!=0x161) return false;
    }
    if (out.codec==AudioAlac) {
        if (out.config.size()>=36 && Is(out.config.data()+4,"alac")) out.config.erase(out.config.begin(),out.config.begin()+12);
        if (out.config.size()<24) return false;out.rate=U32(out.config.data()+20,true);out.channels=out.config[9];
    }
    if (out.codec==AudioOpus) {
        if (out.config.size()!=19 || memcmp(out.config.data(),"OpusHead",8) || out.config[8]>15 || !out.config[9] || out.config[9]>2 || out.config[18]) return false;
        out.rate=48000;out.channels=out.config[9];if (!out.delayNs) out.skip=U16(out.config.data()+10);
    }
    return out.rate && out.rate<=768000 && out.channels && out.channels<=32;
}
IndexState MakeIndexState(const PacketFile& out) {
    IndexState st;
    st.track=out.mkvTrack;
    st.scale=out.timestampScale;
    st.align=out.channels*((out.sampleBits+7)/8);
    // Validate timestamps inline without allocating a vector when the sample rate is already
    // final (Opus and direct PCM). Codecs whose true rate can change on init (e.g. HE-AAC SBR)
    // or whose frame counts are computed later (Vorbis) keep Trim()'s validation pass.
    st.inlineTimestamps=out.codec==AudioOpus || out.codec==AudioPcmLE || out.codec==AudioPcmBE || out.codec==AudioPcmFloat;
    return st;
}
}
// Walk the EBML header, Segment, Tracks and Clusters in one sequential pass. With index=false
// the walk stops once the audio track is known (recording mkvResumeAt so FinishMatroskaIndex
// can continue from that exact offset without reopening the file).
bool PacketFile::OpenMatroska(const std::wstring& path,bool index) {
    if (!file.Size() && !file.Open(path)) return false;
    file.Sequential();
    Element header;if (!Next(file,0,file.Size(),header) || header.id!=0x1a45dfa3 || header.unknown) return false;
    bool good=true,document=false,err=false;
    {
        uint64_t p=header.first;Element e;
        while (NextChild(file,header,p,e,err)) {
            if (e.id==0x4282) {
                const uint64_t n=e.end-e.first;
                if (n>16) return false;
                const uint8_t* ptr=file.View(e.first,(size_t)n);
                if (!ptr) return false;
                const std::string_view name((const char*)ptr,(size_t)n);
                document=name=="matroska" || name=="webm";
            }
            if (e.id==0x42f7 && Unsigned(file,e,good)>1) return false;
            if (e.id==0x42f2 && Unsigned(file,e,good)>4) return false;
            if (e.id==0x42f3 && Unsigned(file,e,good)>8) return false;
            if (!good) return false;
        }
        if (err || !document) return false;
    }
    uint64_t at=header.end;Element segment;
    while (at<file.Size()) { if (!Next(file,at,file.Size(),segment)) return false;if (segment.id==0x18538067) break;if (segment.unknown) return false;at=segment.end; }
    if (segment.id!=0x18538067) return false;
    mkvSegmentEnd=segment.end;
    Track selected;std::vector<Element> deferredClusters;uint64_t scale=1000000;
    bool sawInfo=false,trackFinalized=false;
    size_t clusterCount=0;
    IndexState st;
    at=segment.first;
    while (at<segment.end) {
        Element e;if (!Next(file,at,segment.end,e)) return false;
        if (e.id==0x1654ae6b) {
            if (trackFinalized) return false;
            unsigned tracks=0;uint64_t p=e.first;Element entry;
            while (NextChild(file,e,p,entry,err)) {
                if (entry.id!=0xae) continue;if (++tracks>256) return false;
                Track t;if (!ReadTrack(file,entry,t)) return false;
                if (t.type==2 && t.enabled && t.codec && (!selected.number || (t.preferred && !selected.preferred))) selected=std::move(t);
            }
            if (err) return false;
            at=e.end;
        } else if (e.id==0x1549a966) {
            if (trackFinalized) return false;
            uint64_t p=e.first;Element item;
            while (NextChild(file,e,p,item,err)) {
                if (item.id==0x2ad7b1) scale=Unsigned(file,item,good);
                if (!good || !scale || scale>1000000000) return false;
            }
            if (err) return false;
            sawInfo=true;
            at=e.end;
        } else if (e.id==0x1f43b675) {
            if (!index && selected.number) {
                mkvResumeAt=(sawInfo && deferredClusters.empty())?at:0;
                return FinalizeTrack(*this,selected,scale);
            }
            if (++clusterCount>1000000) return false;
            if (selected.number && sawInfo && deferredClusters.empty()) {
                if (!trackFinalized) {
                    if (!FinalizeTrack(*this,selected,scale)) return false;
                    st=MakeIndexState(*this);
                    trackFinalized=true;
                }
                uint64_t clusterEnd=e.end;
                if (!IndexCluster(*this,e,st,clusterEnd)) return false;
                at=clusterEnd;
            } else {
                if (e.unknown) {
                    uint64_t scan=e.first;
                    while (scan<e.end) {
                        Element child;if (!Next(file,scan,e.end,child)) return false;
                        if (IsSegmentTopLevel(child.id)) break;
                        if (child.unknown) return false;scan=child.end;
                    }
                    e.end=scan;
                }
                deferredClusters.push_back(e);
                at=e.end;
            }
        } else if (e.unknown) return false;
        else at=e.end;
    }
    if (!trackFinalized) {
        if (!FinalizeTrack(*this,selected,scale)) return false;
        if (!index) { mkvResumeAt=0;return true; }
        st=MakeIndexState(*this);
        for (const auto& cluster:deferredClusters) {
            uint64_t unused=0;
            if (!IndexCluster(*this,cluster,st,unused)) return false;
        }
    }
    return !packets.empty();
}
bool PacketFile::FinishMatroskaIndex() {
    if (!matroska || !mkvTrack || !mkvResumeAt || mkvResumeAt>mkvSegmentEnd) return false;
    IndexState st=MakeIndexState(*this);
    size_t clusterCount=0;
    uint64_t at=mkvResumeAt;
    while (at<mkvSegmentEnd) {
        Element e;if (!Next(file,at,mkvSegmentEnd,e)) return false;
        if (e.id==0x1f43b675) {
            if (++clusterCount>1000000) return false;
            uint64_t clusterEnd=e.end;
            if (!IndexCluster(*this,e,st,clusterEnd)) return false;
            at=clusterEnd;
        } else if (e.id==0x1549a966 || e.id==0x1654ae6b) {
            return false;
        } else if (e.unknown) return false;
        else at=e.end;
    }
    return !packets.empty();
}
} // namespace nativeaudio

namespace {
using namespace nativeaudio;
// Direct PCM decoder for Matroska tracks; handles integer (LE/BE) and IEEE float.
class MatroskaPcm final : public PacketDecoder {
public:
    bool Open(const std::wstring& path) {
        if (!media_.OpenMatroska(path)) return false;
        return Init();
    }
    bool Open(PacketFile&& media) {
        media_=std::move(media);
        return Init();
    }
private:
    bool Init() {
        bits_=media_.sampleBits;channels_=media_.channels;big_=media_.codec==AudioPcmBE;floating_=media_.codec==AudioPcmFloat;
        if (!channels_ || channels_>8 || (floating_?(bits_!=32 && bits_!=64):(bits_!=8 && bits_!=16 && bits_!=24 && bits_!=32))) return false;
        return Ready(media_.rate,true);
    }
    bool Decode(const uint8_t* p,size_t bytes,std::vector<float>& out) override {
        unsigned width=bits_/8,align=width*channels_;if (bytes%align) return false;
        size_t frames=bytes/align;out.resize(frames*2);
        if (channels_==2 && !big_) {
            if (!floating_ && bits_==16) { Stereo16(p,out.data(),frames*2);return true; }
            if (!floating_ && bits_==32) { Stereo32(p,out.data(),frames*2);return true; }
            if (floating_ && bits_==32) { StereoFloat32(p,out.data(),frames*2);return true; }
        }
        for (size_t i=0;i<frames;++i) {
            float values[8]{};
            for (unsigned c=0;c<channels_;++c,p+=width) {
                float value=0;
                if (floating_) {
                    if (bits_==32) memcpy(&value,p,4);
                    else { double d;memcpy(&d,p,8);value=(float)d; }
                    if (!std::isfinite(value)) value=0;
                } else if (bits_==8) value=(int(p[0])-128)/128.0f;
                else {
                    uint32_t sample=0;for (unsigned j=0;j<width;++j) sample|=uint32_t(p[big_?width-1-j:j])<<(j*8);
                    value=(int32_t)(sample<<(32-bits_))*(1.0f/2147483648.0f);
                }
                values[c]=value;
            }
            Mix(values,channels_,out.data()+i*2);
        }
        return true;
    }
    unsigned bits_=0,channels_=0;bool big_=false,floating_=false;
};
}
std::unique_ptr<Decoder> OpenMatroskaDecoder(const std::wstring& path) {
    nativeaudio::PacketFile media;if (!media.OpenMatroska(path,false)) return nullptr;
    using namespace nativeaudio;
    switch (media.codec) {
    case AudioOpus: {
        if (media.mkvResumeAt) return media.FinishMatroskaIndex()?OpenOpusFromPackets(std::move(media)):nullptr;
        return OpenOpusDecoder(path);
    }
    case AudioVorbis: {
        if (media.mkvResumeAt) return media.FinishMatroskaIndex()?OpenVorbisFromPackets(std::move(media)):nullptr;
        return OpenVorbisDecoder(path);
    }
    case AudioPcmLE:case AudioPcmBE:case AudioPcmFloat: {
        auto decoder=std::make_unique<MatroskaPcm>();
        if (media.mkvResumeAt) return media.FinishMatroskaIndex() && decoder->Open(std::move(media))?std::move(decoder):nullptr;
        return decoder->Open(path)?std::move(decoder):nullptr;
    }
    case AudioAac:return OpenAacDecoder(path);
    case AudioAlac:return OpenAlacDecoder(path);
    case AudioFlac:return OpenFlacDecoder(path);
    case AudioMpeg:return OpenMpegDecoder(path);
    case AudioAc3:return OpenAc3Decoder(path);
    case 0x160:case 0x161:return OpenWmaDecoder(path);
    }
    return nullptr;
}
