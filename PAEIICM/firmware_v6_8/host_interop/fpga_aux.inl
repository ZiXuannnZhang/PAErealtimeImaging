// Auxiliary extension does not alter the eight existing pulse channels.
bool compile(const Settings &s,uint32_t id,Compiled &out,std::wstring &e){
    if(!compileSequence(s,id,out,e))return false;
    auto fail=[&](const wchar_t *message){out={};e=message;return false;};
    auto ticks=[](double us,uint32_t &v){
        double n=us*50;if(!std::isfinite(n)||n<0||n>UINT32_MAX)return false;
        v=uint32_t(std::floor(n+.5));return true;
    };
    uint32_t delay=0,hold=0;
    const bool laserOrigin=s.mux.enabled && s.sync.laserMaster && s.waves[7].enabled;
    if(s.mux.enabled){
        if(!s.sync.enabled)return fail(L"DAQ 八路选通需要同步扫描模式及明确的采集窗口。");
        if(!ticks(s.mux.startDelayUs,delay)||!ticks(s.mux.holdUs,hold)||!hold)
            return fail(L"选通计时起点须 ≥ 0，每路保持须至少一个 20 ns 时钟，且单项不能超过 85899345.9 μs。");
        uint64_t first=uint64_t(delay)+hold,total=uint64_t(delay)+8ull*hold;
        if(first>UINT32_MAX)return fail(L"第一路等待加保持时间超出 32 位计时范围。");
        const uint64_t captureEnd=uint64_t(std::floor(s.sync.captureUs*50+.5))+(laserOrigin?out.daqPhaseTicks:0);
        if(s.waves[7].enabled && (total>captureEnd || total>get32(out.payload,11+16*7)))
            return fail(L"计时起点 + 8 × 每路保持超过采集窗口末端或基准周期，请缩短每路时间或增大采集窗口。");
    }
    out.muxStartDelayTicks=delay;out.muxHoldTicks=hold;out.muxUsesLaserClock=laserOrigin;
    put32(out.auxiliaryPayload,id);out.auxiliaryPayload.push_back(laserOrigin?5:s.mux.enabled?3:0);
    put32(out.auxiliaryPayload,delay);put32(out.auxiliaryPayload,hold);
    if(laserOrigin)put32(out.auxiliaryPayload,out.daqPhaseTicks);
    if(s.mux.enabled){
        out.summary+=L"\r\n八路选通：初始 000；计时起点 D="+precise(delay/50.0)+L" μs，每路 H="+precise(hold/50.0)+L" μs；第二路 @ "+precise((uint64_t(delay)+hold)/50.0)+L" μs，回到第 1 路 @ "+precise((uint64_t(delay)+8ull*hold)/50.0)+
            (laserOrigin?L" μs（相对激光基准周期起点）；需 PAF8 v6.7。":L" μs（相对 DAQ）；需 PAF8 v6.5。");
    }
    for(int q:{4,6})if(out.payload[0]&(1<<q)){
        auto clockPeriod=get32(out.payload,11+16*(q-1)),qPeriod=get32(out.payload,11+16*q);
        out.summary+=L"\r\n激光"+std::to_wstring(q/2-1)+L"：Clock "+precise(double(kClockHz)/clockPeriod)+L" Hz，Q "+precise(double(kClockHz)/qPeriod)+L" Hz；Q 首脉冲相对 Clock 延迟 "+precise(s.waves[q].delayUs)+L" μs。";
        if(clockPeriod!=qPeriod && s.sync.manualPeriods())out.summary+=L"独立 Q 需 PAF8 v6.3。";
        else if(clockPeriod!=qPeriod)out.summary+=L"独立 Q 需 PAF8 v6.3；激光同步时三轴脉冲组与 DAQ 使用最高已启用 Q 频率，Clock 独立。";
    }
    if(!compileFinalReturn(s,id,out,e)){out={};return false;}
    return true;
}
