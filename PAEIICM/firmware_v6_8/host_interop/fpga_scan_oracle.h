#pragma once
#include "fpga_control.h"
#include <vector>
#include <array>
#include <stdexcept>
#include <cmath>
namespace scan_test {
struct Oracle{std::vector<uint8_t> pulse,dir;std::array<uint32_t,8> counts{};uint64_t end=0;};
// Directly execute requested moves, with no use of compiled burst descriptors.
inline Oracle reference(const paimage::fpga::Settings&s){
    Oracle o;o.pulse.resize(32768);o.dir.assign(32768,uint8_t(s.directions));
    unsigned idle=0;for(int a=0;a<8;++a)if(s.waves[a].activeLow)idle|=1u<<a;
    std::fill(o.pulse.begin(),o.pulse.end(),uint8_t(idle));
    auto ticks=[](double u){return uint64_t(std::floor(u*50+.5));};
    auto period=[&](unsigned a){return uint64_t(std::floor(50000000/s.waves[a].frequency+.5));};
    auto pulse=[&](unsigned a,uint64_t t){++o.counts[a];for(uint64_t x=t;x<t+ticks(s.waves[a].widthUs);++x)o.pulse.at(size_t(x))^=uint8_t(1u<<a);};
    auto direction=[&](unsigned a,uint64_t t,bool high){for(size_t x=size_t(t);x<o.dir.size();++x){o.dir[x]&=uint8_t(~(1u<<a));if(high)o.dir[x]|=uint8_t(1u<<a);}};
    unsigned f=s.motorOrder[0],m=s.motorOrder[1],z=s.motorOrder[2];
    uint64_t cursor=uint64_t(std::floor(s.laserWarmupSeconds*50000000+.5)),setup=ticks(s.directionSetupUs),wait=ticks(s.motorWaitUs);
    unsigned scanIndex=0;
    auto move=[&](unsigned a,uint32_t steps,bool scan,bool reverse){
        cursor+=wait+ticks(s.waves[a].delayUs);
        direction(a,cursor,bool((s.directions>>a)&1)!=reverse);
        cursor+=setup;uint64_t begin=cursor;
        for(uint32_t i=0;i<steps;++i){pulse(a,cursor);cursor+=period(a);}
        uint64_t end=cursor-period(a)+ticks(s.waves[a].widthUs);o.end=end;
        if(scan&&s.waves[7].enabled){for(uint64_t t=begin+ticks(s.waves[7].delayUs);t+ticks(s.waves[7].widthUs)<=end;t+=period(7))pulse(7,t);}
        if(a==m&&reverse)direction(a,end+setup,bool((s.directions>>a)&1));
        cursor+=setup;
    };
    uint32_t sections=s.waves[m].enabled?s.sectionsPerAngle:1,angles=s.waves[z].enabled?s.angleCount:1;
    for(uint32_t a=0;a<angles;++a){
        for(uint32_t sec=0;sec<sections;++sec){move(f,s.stepsPerCycle[f],true,bool(scanIndex++&1));if(sec+1<sections)move(m,s.advanceSteps[0],false,false);}
        if(a+1<angles){if(sections>1)move(m,(sections-1)*s.advanceSteps[0],false,true);move(z,s.advanceSteps[1],false,false);}
    }
    for(unsigned a:{3u,5u})if(s.waves[a].enabled){
        uint64_t first=ticks(s.waves[a].delayUs),qfirst=ticks(s.waves[a].delayUs+s.waves[a+1].delayUs);
        for(uint64_t i=0;;++i){uint64_t t=first+i*period(a),q=qfirst+i*period(a);
            if(t+ticks(s.waves[a].widthUs)>o.end||(s.waves[a+1].enabled&&q+ticks(s.waves[a+1].widthUs)>o.end))break;
            pulse(a,t);if(s.waves[a+1].enabled)pulse(a+1,q);}
    }
    return o;
}
inline paimage::fpga::Settings settings(){
    paimage::fpga::Settings s;s.directionSetupUs=.1;s.motorWaitUs=.1;s.laserWarmupSeconds=.000004;
    s.stepsPerCycle={2,3,4};s.advanceSteps={2,1};s.sectionsPerAngle=3;s.angleCount=3;s.directions=5;
    for(int a=0;a<8;++a)s.waves[a]={true,bool(a&1),1000000,.1,.04,1};
    s.waves[4].delayUs=.1;s.waves[6].delayUs=.1;s.waves[7].frequency=5000000;s.waves[7].widthUs=.02;s.waves[7].delayUs=.02;
    return s;
}
}
