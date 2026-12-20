#pragma once
#include "fpga_scan_oracle.h"
#include "fpga_motion.h"
namespace sync_test {
inline paimage::fpga::Settings settings(){
    auto s=scan_test::settings();s.motion.enabled=true;s.motion.pulsesPerGroup=1;s.motion.scanGroups=3;
    s.sync={true,500000,.34,.8};s.directionSetupUs=.02;s.motorWaitUs=.06;s.laserWarmupSeconds=.00000126;
    for(int a=0;a<3;++a)s.waves[a]={true,bool(a&1),2000000,.04,.06,1};
    for(int a=3;a<8;++a)s.waves[a]={true,bool(a&1),s.sync.frequency,.04,.3,1};
    s.waves[4].delayUs=-.1;s.waves[6].delayUs=.1;s.waves[7].delayUs=.7;
    return s;
}
// Execute moves one by one, independently of the compact burst serializer.
inline scan_test::Oracle reference(paimage::fpga::Settings s){
    std::wstring error;if(!paimage::fpga::deriveMotion(s,error))throw std::runtime_error("invalid sync oracle input");
    scan_test::Oracle o;o.pulse.resize(32768);o.dir.assign(32768,uint8_t(s.directions));
    uint8_t idle=0;for(int a=0;a<8;++a)if(s.waves[a].activeLow)idle|=1<<a;
    std::fill(o.pulse.begin(),o.pulse.end(),idle);
    auto ticks=[](double u){return uint64_t(std::floor(u*50+.5));};
    auto period=[&](unsigned a){return uint64_t(std::floor(50000000/s.waves[a].frequency+.5));};
    auto pulse=[&](unsigned a,uint64_t t){++o.counts[a];for(auto x=t;x<t+ticks(s.waves[a].widthUs);++x)o.pulse.at(size_t(x))^=uint8_t(1<<a);};
    auto dir=[&](unsigned a,uint64_t t,bool reverse){bool high=bool((s.directions>>a)&1)!=reverse;for(size_t x=size_t(t);x<o.dir.size();++x){o.dir[x]&=uint8_t(~(1<<a));if(high)o.dir[x]|=uint8_t(1<<a);}};
    auto f=s.motorOrder[0],m=s.motorOrder[1],z=s.motorOrder[2];
    uint64_t setup=ticks(s.directionSetupUs),wait=ticks(s.motorWaitUs),settle=ticks(s.sync.settleUs),T=s.sync.laserMaster?uint64_t(std::floor(50000000/s.sync.frequency+.5)):period(f);
    uint64_t P=s.sync.laserMaster?s.motion.pulsesPerGroup:1;
    uint64_t cursor=uint64_t(std::floor(s.laserWarmupSeconds*50000000+.5));unsigned scanIndex=0;
    auto move=[&](unsigned a,uint32_t count,bool reverse){
        cursor+=wait+setup;
        if(s.sync.allMotorGroups)while(cursor%T)++cursor;
        cursor+=ticks(s.waves[a].delayUs);dir(a,cursor-setup,reverse);
        uint64_t g=s.sync.allMotorGroups?s.motion.movePulsesPerGroup[a==m?0:1]:1;
        auto stepOffset=[&](uint64_t n){return s.sync.allMotorGroups?(n/g)*T+(n%g)*(T/g):n*period(a);};
        for(uint32_t n=0;n<count;++n)pulse(a,cursor+stepOffset(n));
        cursor+=stepOffset(count-1)+ticks(s.waves[a].widthUs)+setup;
        if(reverse)dir(a,cursor,false);
    };
    uint32_t sections=s.waves[m].enabled?s.sectionsPerAngle:1,angles=s.waves[z].enabled?s.angleCount:1;
    for(uint32_t angle=0;angle<angles;++angle){
        for(uint32_t section=0;section<sections;++section){
            cursor+=settle+wait+setup;while(cursor%T)++cursor;
            dir(f,cursor+ticks(s.waves[f].delayUs)-setup,bool(scanIndex++&1));
            for(uint64_t n=0;n<s.stepsPerCycle[f];){
                for(uint64_t j=0;j<P&&n<s.stepsPerCycle[f];++j,++n)pulse(f,cursor+ticks(s.waves[f].delayUs)+j*(T/P));
                if(s.waves[7].enabled)pulse(7,cursor+ticks(s.waves[7].delayUs));
                cursor+=T;
            }
            if(section+1<sections)move(m,s.advanceSteps[0],false);
        }
        if(angle+1<angles){if(sections>1)move(m,(sections-1)*s.advanceSteps[0],true);move(z,s.advanceSteps[1],false);}
    }
    o.end=cursor;
    for(int a=3;a<=6;++a)if(s.waves[a].enabled){double phase=s.waves[a].delayUs;if(a==4||a==6)phase+=s.waves[a-1].delayUs;
        unsigned ext=(a==4||a==6)?a-1:a;
        auto tail=ticks(phase)+ticks(s.waves[a].widthUs);
        if(s.waves[ext+1].enabled&&period(ext)==period(ext+1))
            tail=std::max(ticks(s.waves[ext].delayUs+s.waves[ext].widthUs),ticks(s.waves[ext].delayUs+s.waves[ext+1].delayUs)+ticks(s.waves[ext+1].widthUs));
        for(uint64_t base=0;base+tail<=o.end;base+=period(a))pulse(a,base+ticks(phase));}
    return o;
}
inline paimage::fpga::Settings laserSettings(){
    auto s=settings();s.sync.laserMaster=true;s.sync.totalSteps=11;s.motion.pulsesPerGroup=3;
    s.waves[3].frequency=500000;s.waves[5].frequency=400000;s.waves[4].frequency=s.waves[3].frequency;s.waves[6].frequency=400000;return s;
}
inline paimage::fpga::Settings axesSettings(){
    auto s=laserSettings();s.sync.allMotorGroups=true;
    s.waves[5].frequency=400000;s.waves[6].frequency=400000;s.motion.movePulsesPerGroup={3,7};
    s.advanceSteps={5,9};return s;
}

}
