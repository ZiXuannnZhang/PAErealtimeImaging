// Common START-anchored phase for scanning, laser and DAQ. All scheduling is
// compiled to integer FPGA ticks; Windows does not time any motion transition.
bool compileSync(const Settings&s,uint32_t id,Compiled&out,std::wstring&e){
    out={};e.clear();auto fail=[&](const wchar_t*m){e=m;return false;};
    unsigned seen=0;for(auto a:s.motorOrder){if(a>2||(seen&(1u<<a)))return fail(L"扫描/平移/旋转必须为不同电机。");seen|=1u<<a;}
    const auto f=s.motorOrder[0],m=s.motorOrder[1],z=s.motorOrder[2];
    if(!s.waves[f].enabled)return fail(L"同步扫描必须启用扫描电机。");
    if(s.waves[7].enabled&&s.daqMotor!=f)return fail(L"DAQ 必须跟随扫描轴。");
    if(!s.sectionsPerAngle||!s.angleCount||!s.stepsPerCycle[f]||!s.advanceSteps[0]||!s.advanceSteps[1])return fail(L"扫描脉冲数和位置数必须为正整数。");
    uint64_t warm=0,settle=0,capture=0,wait=0;
    auto ticks=[](double us,uint64_t&v,bool up=false){
        double n=us*50;if(!std::isfinite(n)||n<0||n>4320000000000.0)return false;
        v=uint64_t(up?std::ceil(n):std::floor(n+.5));return true;
    };
    if(!ticks(s.laserWarmupSeconds*1e6,warm)||!ticks(s.sync.settleUs,settle)||!ticks(s.motorWaitUs,wait))return fail(L"预热、稳定等待和换段等待须为 0..86400 秒。");
    if(!ticks(s.sync.captureUs,capture,true)||!capture)return fail(L"采集窗口时长必须大于零，且不超过 86400 秒。");
    if(!std::isfinite(s.directionSetupUs)||s.directionSetupUs<.02)return fail(L"DIR 建立/保持时间须至少 0.02 μs。");
    const uint64_t P=s.sync.laserMaster?s.motion.pulsesPerGroup:1;
    const bool manual=s.sync.manualPeriods();
    const double nominalT=double(kClockHz)/(manual?s.waves[f].frequency:s.sync.frequency);
    if(!std::isfinite(nominalT)||nominalT<2||nominalT>UINT32_MAX)return fail(L"激光基准周期超出 FPGA 范围。");
    const uint64_t masterT=uint64_t(std::floor(nominalT+.5)),stepT=masterT/P;
    if(stepT<2)return fail(L"每周期 STEP 数过多，无法在激光周期内输出。");
    uint64_t group[3]={1,1,1};group[f]=P;
    if(s.sync.allMotorGroups){group[m]=s.motion.movePulsesPerGroup[0];group[z]=s.motion.movePulsesPerGroup[1];}
    uint64_t axisT[3]={masterT,masterT,masterT};
    Settings raw=s;for(auto&w:raw.waves)w.count=1;
    if(s.sync.allMotorGroups)for(unsigned a=0;a<3;++a){
        if(manual){
            double ticksPerGroup=double(kClockHz)/s.waves[a].frequency;
            if(!std::isfinite(ticksPerGroup)||ticksPerGroup<2||ticksPerGroup>UINT32_MAX)
                return fail(L"电机周期超出 FPGA 范围。");
            axisT[a]=uint64_t(std::floor(ticksPerGroup+.5));
        }
        if(!group[a]||axisT[a]/group[a]<2)return fail(L"每周期 STEP 数过多或为零，无法输出。");
        raw.waves[a].frequency=double(kClockHz)/(axisT[a]/group[a]);
    }
    if(s.sync.laserMaster)raw.waves[f].frequency=double(kClockHz)/stepT;
    for(int a=0;a<3;++a)raw.waves[a].delayUs=s.directionSetupUs;
    Compiled c;if(!compileRaw(raw,id,c,e))return false;
    auto off=[](unsigned a){return size_t(11+16*a);};
    auto set32=[&](size_t p,uint32_t v){for(int j=0;j<4;++j)c.payload[p+j]=uint8_t(v>>(8*j));};
    auto put64=[](std::vector<uint8_t>&p,uint64_t v){put32(p,uint32_t(v));put32(p,uint32_t(v>>32));};
    uint64_t phase[8]{},period[8]{},width[8]{};
    for(unsigned a=0;a<8;++a){period[a]=get32(c.payload,off(a));width[a]=get32(c.payload,off(a)+4);
        if(!s.waves[a].enabled)continue;
        double delay=s.waves[a].delayUs;if(a==4||a==6)delay+=s.waves[a-1].delayUs;
        if(!ticks(delay,phase[a])||phase[a]>UINT32_MAX||phase[a]+width[a]>(a==f?masterT:period[a]))return fail(L"有效延迟与脉宽须放入一个周期；Q 使用外触发延迟加 Q 相对延迟。");
    }
    const uint64_t T=s.sync.laserMaster?masterT:period[f],setup=get32(c.payload,7);
    if(phase[f]+(P-1)*period[f]+width[f]+setup>T)return fail(L"一组 STEP 加延迟、脉宽和 DIR 保持时间放不进激光周期，请减少每周期步数或延迟。");
    if(s.sync.allMotorGroups)for(unsigned a=0;a<3;++a)if(s.waves[a].enabled&&phase[a]+(group[a]-1)*period[a]+width[a]+setup>axisT[a])return fail(L"电机整组 STEP、延迟和 DIR 保持时间放不进基准周期。");
    if(s.waves[7].enabled&&phase[7]+std::max(width[7],capture)>(manual?period[7]:T))return fail(L"DAQ 延迟 + 采集窗口（或脉宽）超过同步周期，请降低同步频率或调整延迟。");
    const uint64_t N=s.stepsPerCycle[f],sections=s.waves[m].enabled?s.sectionsPerAngle:1,angles=s.waves[z].enabled?s.angleCount:1;
    const uint64_t groups=(N+P-1)/P,last=(N-1)%P+1;
    const uint64_t forwards=(sections-1)*s.advanceSteps[0];
    if(N*sections>UINT32_MAX/angles||forwards>UINT32_MAX/(2*angles-1)||uint64_t(s.advanceSteps[1])*(angles-1)>UINT32_MAX)
        return fail(L"整轮任务总脉冲数超过 4294967295。");
    constexpr uint64_t limit=INT64_MAX;bool overflow=false;
    auto add=[&](uint64_t a,uint64_t b){if(a>limit||b>limit-a){overflow=true;return uint64_t(0);}return a+b;};
    auto mul=[&](uint64_t a,uint64_t b){if(b&&a>limit/b){overflow=true;return uint64_t(0);}return a*b;};
    auto align=[&](uint64_t t){return add(t,(T-t%T)%T);};
    auto duration=[&](unsigned a,uint64_t n){
        if(s.sync.allMotorGroups&&a<3)return add(add(mul((n-1)/group[a],axisT[a]),mul((n-1)%group[a],period[a])),width[a]);
        return add(mul(n-1,period[a]),width[a]);};
    auto pre=[&](unsigned a){return add(add(wait,setup),phase[a]);};
    uint64_t first=align(add(warm,add(settle,add(wait,setup))));
    uint64_t scanSpan=mul(groups,T),scanDuration=add(mul(groups-1,T),add(mul(last-1,period[f]),width[f]));
    // Keep the original sample count. Never move during an unfinished DAQ burst.
    if(manual && s.waves[7].enabled)scanSpan=std::max(scanSpan,mul(groups,period[7]));
    uint64_t moveStart=s.sync.allMotorGroups?add(align(add(scanSpan,add(wait,setup))),phase[m]):add(scanSpan,pre(m));
    uint64_t moveEnd=add(add(moveStart,duration(m,s.advanceSteps[0])),setup);
    uint64_t inner=align(add(moveEnd,add(settle,add(wait,setup))));
    uint64_t planeEnd=add(mul(sections-1,inner),scanSpan);
    bool ret=sections>1&&angles>1;
    uint64_t retStart=s.sync.allMotorGroups?add(align(add(planeEnd,add(wait,setup))),phase[m]):add(planeEnd,pre(m)),retDuration=ret?duration(m,forwards):0;
    uint64_t retEnd=ret?add(add(retStart,retDuration),setup):planeEnd;
    uint64_t rotateStart=s.sync.allMotorGroups?add(align(add(retEnd,add(wait,setup))),phase[z]):add(retEnd,pre(z));
    uint64_t rotateEnd=add(add(rotateStart,duration(z,s.advanceSteps[1])),setup);
    uint64_t outer=align(add(rotateEnd,add(settle,add(wait,setup))));
    c.sequenceEnd=add(first,add(mul(angles-1,outer),planeEnd));c.warmupTicks=first;
    if(overflow)return fail(L"同步任务时长超过 64 位时钟范围。");
    struct Burst{uint64_t delay=0,duration=0,stride=0,outer=0;uint32_t count=1,innerCount=1,outerCount=1;};
    std::array<Burst,8>b{};
    b[f]={first+phase[f],scanDuration,inner,outer,uint32_t(N),uint32_t(sections),uint32_t(angles)};
    b[m]={first+moveStart,duration(m,s.advanceSteps[0]),inner,outer,s.advanceSteps[0],uint32_t(std::max(uint64_t(1),sections-1)),uint32_t(angles)};
    b[z]={first+rotateStart,duration(z,s.advanceSteps[1]),0,outer,s.advanceSteps[1],1,uint32_t(std::max(uint64_t(1),angles-1))};
    if(sections==1)c.payload[0]&=uint8_t(~(1u<<m));
    if(angles==1)c.payload[0]&=uint8_t(~(1u<<z));
    if(s.waves[7].enabled){
        b[7]={first+phase[7],duration(7,groups),inner,outer,uint32_t(groups),uint32_t(sections),uint32_t(angles)};
        c.daqPhaseTicks=uint32_t(phase[7]);
    }
    for(int a=3;a<=6;++a){b[a].delay=phase[a];b[a].duration=width[a];
        if(s.waves[a].enabled){
            unsigned ext=(a==4||a==6)?a-1:a;
            uint64_t tail=phase[a]+width[a];
            // Preserve the paired final pulse for equal-period legacy schedules.
            if(s.waves[ext+1].enabled&&period[ext]==period[ext+1])
                tail=std::max(phase[ext]+width[ext],phase[ext+1]+width[ext+1]);
            uint64_t n=c.sequenceEnd>=tail?1+(c.sequenceEnd-tail)/period[a]:0;
            if(!n||n>UINT32_MAX)return fail(L"持续激光输出总脉冲数须为 1..4294967295。");
            b[a].count=uint32_t(n);}}
    for(int a=0;a<8;++a){set32(off(a)+8,uint32_t(b[a].delay));set32(off(a)+12,b[a].count);}
    for(int a:{0,1,2,7}){auto &v=b[a];put32(c.payload,uint32_t(v.delay>>32));put32(c.payload,v.innerCount);
        put64(c.payload,v.innerCount>1?v.stride-v.duration:0);put32(c.payload,v.outerCount);
        put64(c.payload,v.outerCount>1?v.outer-((v.innerCount-1)*v.stride+v.duration):0);}
    auto&p=c.motionPayload;put32(p,id);p.push_back(ret?uint8_t(m):255);
    put64(p,ret?first+retStart:0);put32(p,ret?uint32_t(forwards):0);put32(p,ret?uint32_t(angles-1):1);
    put64(p,ret?outer-retDuration:0);put64(p,ret?retDuration+2*setup:0);p.push_back(uint8_t(f));put64(p,scanDuration);
    put64(p,c.sequenceEnd); // v4 completion timer: keep RUNNING through final acquisition window.
    if(s.sync.allMotorGroups){for(unsigned a=0;a<3;++a){put32(p,uint32_t(group[a]));put32(p,uint32_t(axisT[a]-(group[a]-1)*period[a]-width[a]));}}
    else if(s.sync.laserMaster){put32(p,uint32_t(P));put32(p,uint32_t(T-(P-1)*period[f]-width[f]));} // v5: group size and last-fall to next-group gap.
    for(int a=0;a<3;++a)if(c.payload[0]&(1<<a))c.motorWindows[a]={b[a].delay,b[a].delay+b[a].duration};
    c.motorCycles[f]=uint32_t(sections*angles);c.motorCycles[m]=sections>1?uint32_t((sections-1)*angles+angles-1):0;c.motorCycles[z]=uint32_t(angles-1);
    std::wostringstream summary;summary<<L"扫描基准 "<<double(kClockHz)/T<<L" Hz；每周期最多 "<<P<<L" STEP；每截面 "<<N<<L" STEP / "<<groups<<L" 次 DAQ（须启用）。\r\n"
        <<sections<<L" 截面 × "<<angles<<L" 角度；位置稳定等待 "<<s.sync.settleUs<<L" μs；DAQ 采集窗口 "<<s.sync.captureUs<<L" μs。\r\n"
        <<L"每次扫描对齐 START 周期；最后完整周期结束才换位或完成。总时长 "<<double(c.sequenceEnd)/kClockHz<<L" s；需要 PAF8 v"<<(s.sync.allMotorGroups?6:s.sync.laserMaster?5:4)<<L"。";
    if(manual)summary<<L"\r\n手动周期频率 Hz：电机 1 / 2 / 3 / DAQ = "<<s.waves[0].frequency<<L" / "<<s.waves[1].frequency<<L" / "<<s.waves[2].frequency<<L" / "<<s.waves[7].frequency;
    else if(s.sync.allMotorGroups)summary<<L"\r\n三轴周期锁定最高 Q 频率；每周期 STEP：扫描 "<<group[f]<<L"，平移 "<<group[m]<<L"，旋转 "<<group[z]<<L"。各激光保持自身频率。";
    c.summary=summary.str();out=std::move(c);return true;
}
