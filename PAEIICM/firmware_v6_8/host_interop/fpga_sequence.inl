// Compile finite scans; no host-timed motor transitions. v3 adds an independent
// return burst and direction scheduling, atomically armed by a second packet.
static bool compileSequence(const Settings&input,uint32_t id,Compiled &out,std::wstring&e){
    Settings s=input;out={};e.clear();if(!deriveMotion(s,e))return false;
    if(s.sync.enabled)return compileSync(s,id,out,e);
    unsigned seen=0;std::vector<unsigned> axes;
    for(auto a:s.motorOrder){if(a>2||(seen&(1u<<a))){e=L"扫描/平移/旋转必须为不同电机。";return false;}seen|=1u<<a;if(s.waves[a].enabled)axes.push_back(a);}
    auto fail=[&](const wchar_t*m){e=m;return false;};
    if(!s.sectionsPerAngle||!s.angleCount)return fail(L"每角度截面数和角度数必须大于零（均包含初始位置）。");
    if(!std::isfinite(s.laserWarmupSeconds)||s.laserWarmupSeconds<0||s.laserWarmupSeconds>86400)
        return fail(L"激光稳定等待须为 0..86400 秒。");
    if(!std::isfinite(s.motorWaitUs)||s.motorWaitUs<0||s.motorWaitUs*50>UINT32_MAX)
        return fail(L"换段等待须为 0..85899345.9 μs。");
    if(s.directionSetupUs<.02)return fail(L"DIR 建立/保持时间须至少 0.02 μs。");
    unsigned f=s.motorOrder[0],m=s.motorOrder[1],z=s.motorOrder[2];
    if(!axes.empty()&&!s.waves[f].enabled)return fail(L"必须启用所选扫描电机。");
    uint32_t sections=s.waves[m].enabled?s.sectionsPerAngle:1,angles=s.waves[z].enabled?s.angleCount:1;
    if(s.waves[7].enabled&&(!s.waves[f].enabled||s.daqMotor!=f))return fail(L"DAQ 必须绑定扫描电机；平移、回程、旋转期间禁止采集。");
    if(!s.stepsPerCycle[f]||!s.advanceSteps[0]||!s.advanceSteps[1])return fail(L"扫描步数、截面间距步数和角度间距步数必须大于零。");
    uint64_t forwardSteps=uint64_t(sections-1)*s.advanceSteps[0];
    if(uint64_t(sections)*angles>UINT32_MAX/s.stepsPerCycle[f] ||
       forwardSteps>UINT32_MAX/(uint64_t(angles)*2-1) ||
       uint64_t(angles-1)*s.advanceSteps[1]>UINT32_MAX)return fail(L"任务总脉冲数超出 4294967295，请减少步数或位置数。");
    Settings raw=s;for(auto&w:raw.waves)w.count=1;
    for(int a=0;a<3;++a)raw.waves[a].delayUs=s.directionSetupUs;
    Compiled c;if(!compileRaw(raw,id,c,e))return false;
    auto off=[](unsigned a){return size_t(11+16*a);};
    auto set32=[&](size_t p,uint32_t v){for(int j=0;j<4;++j)c.payload[p+j]=uint8_t(v>>(8*j));};
    auto put64=[](std::vector<uint8_t>&p,uint64_t v){put32(p,uint32_t(v));put32(p,uint32_t(v>>32));};
    uint64_t setup=get32(c.payload,7),wait=uint64_t(std::floor(s.motorWaitUs*50+.5));
    uint64_t warm=uint64_t(std::floor(s.laserWarmupSeconds*kClockHz+.5));c.warmupTicks=warm;
    struct Burst{uint64_t delay=0,duration=0,innerStride=0,outerStride=0;uint32_t count=1,inner=1,outer=1;};
    std::array<Burst,8>b{};uint64_t phase[8]{},period[8]{},width[8]{};
    for(int a=0;a<8;++a){period[a]=get32(c.payload,off(a));width[a]=get32(c.payload,off(a)+4);
        if(s.waves[a].enabled){double us=s.waves[a].delayUs;
            if(a==4||a==6)us+=s.waves[a-1].delayUs;
            double ticks=us*50;
            if(!std::isfinite(ticks)||ticks<0||ticks>UINT32_MAX)return fail(L"周期内延迟超出范围。");
            phase[a]=uint64_t(std::floor(ticks+.5));
            if(phase[a]+width[a]>period[a])return fail(L"周期内延迟 + 脉宽不能超过该端口的周期。");
        }
        b[a].delay=phase[a];b[a].duration=width[a];
    }
    // All arithmetic is checked before conversion; the signed tick limit also
    // leaves room for preview arithmetic and the FPGA direction windows.
    constexpr uint64_t limit=INT64_MAX;
    auto add=[&](uint64_t a,uint64_t v,uint64_t &r){if(a>limit-v)return false;r=a+v;return true;};
    auto mul=[&](uint64_t a,uint64_t v,uint64_t &r){if(v&&a>limit/v)return false;r=a*v;return true;};
    uint64_t pre[3]{},slot[3]{};uint32_t steps[3]{s.stepsPerCycle[f],s.advanceSteps[0],s.advanceSteps[1]};
    unsigned role[3]{f,m,z};
    for(int r=0;r<3;++r){pre[r]=setup+wait+phase[role[r]];
        if(!mul(steps[r],period[role[r]],slot[r])||!add(slot[r],pre[r]+setup,slot[r]))return fail(L"单段时长超出 64 位范围。");}
    uint64_t inner=0,plane=0,tmp=0,returnSlot=0,outer=0,total=0;
    if(!add(slot[0],slot[1],inner)||!mul(slot[0],sections,plane)||!mul(slot[1],sections-1,tmp)||!add(plane,tmp,plane))return fail(L"截面循环时长溢出。");
    if(angles>1&&sections>1){if(!mul(forwardSteps,period[m],returnSlot)||!add(returnSlot,pre[1]+setup,returnSlot))return fail(L"回程时长溢出。");}
    if(!add(plane,returnSlot,outer)||!add(outer,angles>1?slot[2]:0,outer)||!mul(outer,angles-1,total)||!add(total,plane,total)||!add(total,warm,total))return fail(L"任务总时长溢出。");
    if(!axes.empty()){
        c.sequenceEnd=total-(period[f]-width[f])-setup;
        b[f]={warm+pre[0],uint64_t(steps[0]-1)*period[f]+width[f],inner,outer,steps[0],sections,angles};
        b[m]={warm+slot[0]+pre[1],uint64_t(steps[1]-1)*period[m]+width[m],inner,outer,steps[1],std::max(1u,sections-1),angles};
        b[z]={warm+plane+returnSlot+pre[2],uint64_t(steps[2]-1)*period[z]+width[z],0,outer,steps[2],1,std::max(1u,angles-1)};
        if(sections==1)c.payload[0]&=uint8_t(~(1u<<m));
        if(angles==1)c.payload[0]&=uint8_t(~(1u<<z));
        c.motorCycles[f]=sections*angles;c.motorCycles[m]=sections>1?(sections-1)*angles+angles-1:0;c.motorCycles[z]=angles-1;
        for(auto a:axes)c.motorWindows[a]={b[a].delay,b[a].delay+b[a].duration};
    }else if(s.waves[3].enabled||s.waves[5].enabled)return fail(L"激光输出必须关联有限扫描任务。");
    if(s.waves[7].enabled){uint64_t offset=phase[7];
        if(offset+width[7]>b[f].duration)return fail(L"DAQ 延迟及完整脉冲必须放得进扫描区间。");
        uint64_t n=(b[f].duration-offset-width[7])/period[7]+1;
        if(n>UINT32_MAX/uint64_t(sections)/angles)return fail(L"DAQ 总触发数超出计数范围。");
        b[7]=b[f];b[7].delay+=offset;b[7].count=uint32_t(n);b[7].duration=(n-1)*period[7]+width[7];
    }
    for(int a:{3,5})if(s.waves[a].enabled){uint64_t n=UINT32_MAX;
        for(int q=a;q<=a+1;++q)if(s.waves[q].enabled){uint64_t end=phase[q]+width[q];
            if(end>c.sequenceEnd)return fail(L"激光首个完整脉冲超出任务结束时间。");
            uint64_t fit=(c.sequenceEnd-end)/period[q]+1;if(fit>UINT32_MAX)return fail(L"激光脉冲数超出计数范围。");n=std::min(n,fit);b[q].count=uint32_t(fit);}
        if(period[a]==period[a+1])b[a].count=b[a+1].count=uint32_t(n);
    }
    for(int a=0;a<8;++a){set32(off(a)+8,uint32_t(b[a].delay));set32(off(a)+12,b[a].count);}
    for(int a:{0,1,2,7}){auto &v=b[a];put32(c.payload,uint32_t(v.delay>>32));put32(c.payload,v.inner);
        put64(c.payload,v.inner>1?v.innerStride-v.duration:0);put32(c.payload,v.outer);
        put64(c.payload,v.outer>1?v.outerStride-((v.inner-1)*v.innerStride+v.duration):0);}
    // v3 MOTION: id32, return axis8, delay64, count32, repeats32,
    // gap64, direction-window width64, scan axis8, scan-burst duration64.
    auto &p=c.motionPayload;put32(p,id);bool ret=!axes.empty()&&sections>1&&angles>1;
    p.push_back(ret?uint8_t(m):255);uint64_t rd=ret?(forwardSteps-1)*period[m]+width[m]:0;
    put64(p,ret?warm+plane+pre[1]:0);put32(p,ret?uint32_t(forwardSteps):0);put32(p,ret?angles-1:1);
    put64(p,ret?outer-rd:0);put64(p,ret?rd+2*setup:0);p.push_back(uint8_t(f));put64(p,b[f].duration);
    std::wostringstream summary;
    summary<<L"激光稳定等待 "<<s.laserWarmupSeconds<<L" s；"<<sections<<L" 截面/角度 × "<<angles<<L" 角度（含初始位置）。\r\n";
    summary<<L"扫描：电机"<<f+1<<L"，左右交替、双向采集，每截面 "<<steps[0]<<L" 步。\r\n";
    summary<<L"平移：电机"<<m+1<<L"，间距 "<<steps[1]<<L" 步；换角前反向返回 "<<forwardSteps<<L" 步。\r\n";
    summary<<L"旋转：电机"<<z+1<<L"，间距 "<<steps[2]<<L" 步；DAQ 仅扫描区间，最终截面结束停机。\r\n";
    summary<<L"总时长 "<<double(c.sequenceEnd)/kClockHz<<L" s；DIR 建立/保持 "<<s.directionSetupUs<<L" μs；PAF8 v3。";
    c.summary=summary.str();out=std::move(c);return true;
}
