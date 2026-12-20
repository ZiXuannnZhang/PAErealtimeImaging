#pragma once
#include "fpga_control.h"
#include <cmath>
#include <limits>

namespace paimage::fpga {
inline void migrateLaserMaster(Settings &s) {
    if(s.sync.laserMaster)return;
    uint64_t n=s.motion.enabled?uint64_t(s.motion.pulsesPerGroup)*s.motion.scanGroups:s.stepsPerCycle[s.motorOrder[0]];
    s.sync.totalSteps=n&&n<=UINT32_MAX?uint32_t(n):0;
    if(!s.sync.enabled)s.sync.frequency=s.motion.groupHz;
    s.sync.enabled=true;s.sync.laserMaster=true;
}
inline void migrateSync(Settings &s) {
    if(s.sync.enabled)return;
    // Preserve the old scan's STEP rate and total travel; groups become single steps.
    s.sync.frequency=s.motion.enabled?s.motion.groupHz*s.motion.pulsesPerGroup:s.waves[s.motorOrder[0]].frequency;
    uint64_t count=s.motion.enabled?uint64_t(s.motion.pulsesPerGroup)*s.motion.scanGroups:s.stepsPerCycle[s.motorOrder[0]];
    if(count&&count<=UINT32_MAX){s.motion.scanGroups=uint32_t(count);s.motion.pulsesPerGroup=1;}
    s.sync.enabled=true;
}
inline void migrateMotion(Settings &s) {
    if(s.motion.enabled)return;
    auto f=s.motorOrder[0];if(f>2)return;
    s.motion.enabled=true;s.motion.pulsesPerGroup=1;
    s.motion.scanGroups=s.stepsPerCycle[f];s.motion.groupHz=s.waves[f].frequency;
    s.motion.translationMm=s.advanceSteps[0]*s.motion.translationUmPerPulse/1000;
    s.motion.rotationDegrees=s.advanceSteps[1]*360.0/s.motion.rotationPulsesPerRev/s.motion.rotationRatio;
}
inline bool deriveMotion(Settings &s,std::wstring &error) {
    if(s.sync.allMotorGroups&&(!s.sync.laserMaster||!s.sync.enabled)){error=L"三轴分组必须启用激光同步。";return false;}
    if(s.sync.laserMaster&&!s.sync.enabled){error=L"激光分组模式必须启用同步时序。";return false;}
    if(s.sync.enabled&&s.sync.laserMaster){
        double master=0;
        for(int a:{4,6})if(s.waves[a].enabled){
            if(!s.waves[a-1].enabled){error=L"启用 Q 时须同时启用对应的 Clock（外触发）。";return false;}
            double hz=s.waves[a].frequency;
            if(!std::isfinite(hz)||hz<=0){error=L"启用的激光 Q 频率须为有限正数。";return false;}
            if(hz>master)master=hz;
        }
        if(!master&&(s.waves[3].enabled||s.waves[5].enabled)){
            error=L"激光同步需要至少启用一路 Q，三轴与 DAQ 使用最高 Q 频率；仅台架测试时可关闭全部激光并填写测试基准。";return false;
        }
        if(master)s.sync.frequency=master; // All lasers off: explicit bench-test clock.
        if(!std::isfinite(s.sync.frequency)||s.sync.frequency<=0||!s.sync.totalSteps||!s.motion.pulsesPerGroup){error=L"基准频率、每周期步数及每截面总步数须为正数。";return false;}
        s.motion.enabled=true;s.motion.groupHz=s.sync.frequency;
        s.motion.scanGroups=uint32_t((uint64_t(s.sync.totalSteps)+s.motion.pulsesPerGroup-1)/s.motion.pulsesPerGroup);
        if(s.sync.manualPeriods()){
            for(int a:{0,1,2,7})if(!std::isfinite(s.waves[a].frequency)||s.waves[a].frequency<=0){
                error=L"电机和 DAQ 周期频率须为有限正数。";return false;
            }
            if(s.motorOrder[0]<3)s.motion.groupHz=s.waves[s.motorOrder[0]].frequency;
        }else s.waves[7].frequency=s.sync.frequency;
        // Clock and Q retain independent frequencies.
    }else if(s.sync.enabled){
        if(!std::isfinite(s.sync.frequency)||s.sync.frequency<=0||s.motion.pulsesPerGroup!=1){error=L"同步扫描频率须为正数，每组须为 1 个 STEP 脉冲。";return false;}
        s.motion.groupHz=s.sync.frequency;
        for(int i:{3,5,7})s.waves[i].frequency=s.sync.frequency;
        if(s.motorOrder[0]<3)s.waves[s.motorOrder[0]].frequency=s.sync.frequency;
    }
    if(!s.motion.enabled)return true;
    const auto &m=s.motion;
    auto positive=[](double n){return std::isfinite(n)&&n>0;};
    if(s.motorOrder[0]>2){error=L"扫描电机角色无效。";return false;}
    if(!m.pulsesPerGroup||!m.scanGroups||(!s.sync.laserMaster&&uint64_t(m.pulsesPerGroup)*m.scanGroups>UINT32_MAX)){
        error=L"每组脉冲数 × 扫描组数须为 1..4294967295。";return false;}
    if(!positive(m.groupHz)||!positive(m.groupHz*m.pulsesPerGroup)){
        error=L"扫描组频率须为有限正数。";return false;}
    if(!positive(m.scanUmPerPulse)||!positive(m.translationUmPerPulse)||
       !positive(m.rotationPulsesPerRev)||!positive(m.rotationRatio)||
       !positive(m.rotationPulsesPerRev*m.rotationRatio)){
        error=L"位移标定、每圈脉冲数和传动比须为有限正数。";return false;}
    auto quantize=[&](double requested,double pulses,uint32_t &count,const wchar_t *name){
        if(!positive(requested)||!std::isfinite(pulses)||pulses<.5||pulses>double(UINT32_MAX)+.499999){
            error=std::wstring(name)+L"换算后须至少 1 个脉冲且不能超过 4294967295。";return false;}
        count=uint32_t(std::floor(pulses+.5));return true;
    };
    if(m.translationByDistance&&!quantize(m.translationMm,m.translationMm*1000/m.translationUmPerPulse,s.advanceSteps[0],L"平移距离"))return false;
    if(m.rotationByAngle&&!quantize(m.rotationDegrees,m.rotationDegrees/360*m.rotationPulsesPerRev*m.rotationRatio,s.advanceSteps[1],L"旋转角度"))return false;
    double scan=m.scanUmPerPulse*m.pulsesPerGroup*m.scanGroups/1000;
    double translation=s.advanceSteps[0]*m.translationUmPerPulse/1000*double(s.sectionsPerAngle-!!s.sectionsPerAngle);
    double rotation=s.advanceSteps[1]*360.0/m.rotationPulsesPerRev/m.rotationRatio*double(s.angleCount-!!s.angleCount);
    if(!std::isfinite(scan)||!std::isfinite(translation)||!std::isfinite(rotation)){
        error=L"行程或角度换算溢出，请检查标定参数。";return false;}
    auto f=s.motorOrder[0];if(!s.sync.manualPeriods())s.waves[f].frequency=m.groupHz*m.pulsesPerGroup;
    if(s.sync.allMotorGroups)for(unsigned role=1;role<3;++role){
        if(s.motorOrder[role]>2||!m.movePulsesPerGroup[role-1]){error=L"每周期 STEP 数须为正整数，电机角色须有效。";return false;}
        if(!s.sync.manualPeriods())s.waves[s.motorOrder[role]].frequency=s.sync.frequency*m.movePulsesPerGroup[role-1];
    }
    s.stepsPerCycle[f]=s.sync.laserMaster?s.sync.totalSteps:uint32_t(uint64_t(m.pulsesPerGroup)*m.scanGroups);
    return true;
}
}
