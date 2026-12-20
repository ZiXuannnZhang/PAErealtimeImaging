#pragma once
#include "fpga_control.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace paimage::fpga::timing {
struct Lane {
    bool enabled=false,activeLow=false;
    uint32_t period=0,width=0;
    uint64_t delay=0;
    uint32_t count=0,inner=1,outer=1;
    uint64_t innerStride=0,outerStride=0;
    uint32_t groupSize=0,groupGap=0;
    double groupStride() const {return double(groupSize-1)*period+width+groupGap;}
    double offset(uint64_t n) const {return groupSize?double(n/groupSize)*groupStride()+double(n%groupSize)*period:double(n)*period;}
    double duration() const {return count?offset(count-1)+width:std::numeric_limits<double>::infinity();}
    double end() const {return double(delay)+double(outer-1)*outerStride+double(inner-1)*innerStride+duration();}
    // Return the burst covering t, or the next burst. Arithmetic skips arbitrarily
    // many repetitions, so full-task previews never expand every step into RAM.
    double nextBurst(double t) const {
        if(!enabled||t>=end())return std::numeric_limits<double>::infinity();
        double rel=std::max(0.0,t-double(delay));
        uint64_t o=outer>1?std::min(uint64_t(rel/double(outerStride)),uint64_t(outer-1)):0;
        double base=double(delay)+double(o)*outerStride;
        uint64_t j=inner>1?std::min(uint64_t(std::max(0.0,t-base)/double(innerStride)),uint64_t(inner-1)):0;
        double burst=base+double(j)*innerStride;
        if(t>=burst+duration()){
            if(j+1<inner)burst+=innerStride;
            else if(o+1<outer)burst=base+outerStride;
            else return std::numeric_limits<double>::infinity();
        }
        return burst;
    }
    double nextPulse(double t) const {
        double burst=nextBurst(t);if(!std::isfinite(burst))return burst;
        double rel=std::max(0.0,t-burst);
        uint64_t group=groupSize?uint64_t(rel/groupStride()):0;
        uint64_t local=uint64_t(std::max(0.0,rel-(groupSize?group*groupStride():0))/period);
        if(groupSize)local=std::min(local,uint64_t(groupSize-1));
        uint64_t n=group*groupSize+local;double p=burst+offset(n);
        if(t>=p+width){++n;p=burst+offset(n);}
        if(count&&n>=count)return nextBurst(burst+duration());
        return p;
    }
    bool high(double t) const {double p=nextPulse(t);return (enabled&&p<=t&&t<p+width)!=activeLow;}
};
inline std::array<Lane,8> decode(const Compiled &c) {
    std::array<Lane,8> result{};if(c.payload.size()!=139&&c.payload.size()!=251)return result;
    auto u32=[&](size_t p){return uint32_t(c.payload[p])|uint32_t(c.payload[p+1])<<8|uint32_t(c.payload[p+2])<<16|uint32_t(c.payload[p+3])<<24;};
    auto u64=[&](size_t p){return uint64_t(u32(p))|(uint64_t(u32(p+4))<<32);};
    for(int i=0;i<8;++i){size_t p=11+16*i;auto &l=result[i];
        l={bool(c.payload[0]&(1<<i)),bool(c.payload[2]&(1<<i)),u32(p),u32(p+4),u32(p+8),u32(p+12)};
        if((c.motionPayload.size()==62&&i==c.motionPayload[37])||(c.motionPayload.size()==78&&i<3)){
            auto &v=c.motionPayload;auto m32=[&](size_t q){return uint32_t(v[q])|uint32_t(v[q+1])<<8|uint32_t(v[q+2])<<16|uint32_t(v[q+3])<<24;};
            size_t groupAt=54+(c.motionPayload.size()==78?8*i:0);l.groupSize=m32(groupAt);l.groupGap=m32(groupAt+4);
        }
        if(c.payload.size()==251&&(i<3||i==7)){p=139+28*(i==7?3:i);l.delay|=uint64_t(u32(p))<<32;
            l.inner=u32(p+4);l.outer=u32(p+16);
            uint64_t n=uint64_t(l.count)-1;
            uint64_t duration=l.groupSize?(n/l.groupSize)*(uint64_t(l.groupSize-1)*l.period+l.width+l.groupGap)+(n%l.groupSize)*l.period+l.width:n*l.period+l.width;
            l.innerStride=duration+u64(p+8);l.outerStride=uint64_t(l.inner-1)*l.innerStride+duration+u64(p+20);}
    }return result;
}
inline Lane returnLane(const Compiled &c){
    Lane l;if((c.motionPayload.size()!=46&&c.motionPayload.size()!=54&&c.motionPayload.size()!=62&&c.motionPayload.size()!=78)||c.motionPayload[4]>2)return l;
    auto u32=[&](size_t p){auto &v=c.motionPayload;return uint32_t(v[p])|uint32_t(v[p+1])<<8|uint32_t(v[p+2])<<16|uint32_t(v[p+3])<<24;};
    auto u64=[&](size_t p){return uint64_t(u32(p))|(uint64_t(u32(p+4))<<32);};
    l=decode(c)[c.motionPayload[4]];l.enabled=true;l.delay=u64(5);l.count=u32(13);l.inner=1;l.outer=u32(17);
    l.innerStride=0;l.outerStride=uint64_t(l.duration())+u64(21);return l;
}
}
