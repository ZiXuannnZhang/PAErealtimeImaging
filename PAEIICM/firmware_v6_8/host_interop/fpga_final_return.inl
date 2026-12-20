// A separate, motor-only finite FPGA task after confirmed normal completion.
// Every move and gap is scheduled in FPGA ticks; Windows only arms the task.
static bool compileFinalReturn(const Settings &input,uint32_t id,Compiled &c,std::wstring &e){
    if(input.finalReturnMask>7){e=L"末步复位电机选择无效。";return false;}
    if(!input.finalReturnMask)return true;
    Settings s=input;if(!deriveMotion(s,e))return false;
    const auto f=s.motorOrder[0],m=s.motorOrder[1],z=s.motorOrder[2];
    const uint64_t sections=s.waves[m].enabled?s.sectionsPerAngle:1;
    const uint64_t angles=s.waves[z].enabled?s.angleCount:1;
    std::array<uint64_t,3> displacement{};
    if(s.waves[f].enabled)displacement[f]=(sections*angles)%2?s.stepsPerCycle[f]:0;
    if(s.waves[m].enabled)displacement[m]=(sections-1)*s.advanceSteps[0];
    if(s.waves[z].enabled)displacement[z]=(angles-1)*s.advanceSteps[1];
    auto lanes=timing::decode(c);auto oldReturn=timing::returnLane(c);
    auto &r=c.finalReturn;r.payload=c.payload;r.payload[0]=0;
    const uint32_t next=id==UINT32_MAX?1:id+1;
    auto set32=[](std::vector<uint8_t>&v,size_t p,uint32_t n){for(int j=0;j<4;++j)v[p+j]=uint8_t(n>>(8*j));};
    auto put64=[](std::vector<uint8_t>&v,uint64_t n){put32(v,uint32_t(n));put32(v,uint32_t(n>>32));};
    set32(r.payload,3,next);
    for(unsigned a=0;a<3;++a){
        uint64_t expected=lanes[a].enabled?uint64_t(lanes[a].count)*lanes[a].inner*lanes[a].outer:0;
        if(oldReturn.enabled&&c.motionPayload[4]==a)expected+=uint64_t(oldReturn.count)*oldReturn.outer;
        if(expected>UINT32_MAX||displacement[a]>UINT32_MAX){e=L"末步复位累计步数超出范围。";return false;}
        r.expectedBefore[a]=uint32_t(expected);
        if((s.finalReturnMask&(1u<<a))&&s.waves[a].enabled)r.steps[a]=uint32_t(displacement[a]);
    }
    const uint64_t setup=get32(c.payload,7),wait=uint64_t(std::floor(s.motorWaitUs*50+.5));
    uint64_t cursor=0;unsigned firstAxis=3;
    std::array<uint64_t,3> durations{};
    constexpr unsigned order[3]={1,0,2};
    std::wstring moves;
    for(unsigned a:order){
        if(!r.steps[a])continue;
        auto &l=lanes[a];uint64_t n=uint64_t(r.steps[a])-1;
        uint64_t duration=l.groupSize?(n/l.groupSize)*(uint64_t(l.groupSize-1)*l.period+l.width+l.groupGap)+(n%l.groupSize)*l.period+l.width:n*l.period+l.width;
        const uint64_t pre=wait+setup+uint64_t(std::floor(s.waves[a].delayUs*50+.5));
        const uint64_t limit=INT64_MAX;
        if(pre>limit-cursor||duration>limit-(cursor+pre)||setup>limit-(cursor+pre)-duration){
            e=L"末步复位时长超出 64 位范围。";return false;
        }
        uint64_t delay=cursor+pre;cursor=delay+duration+setup;durations[a]=duration;
        r.payload[0]|=uint8_t(1u<<a);if(firstAxis==3)firstAxis=a;
        set32(r.payload,19+16*a,uint32_t(delay));set32(r.payload,23+16*a,r.steps[a]);
        const size_t ext=139+28*a;set32(r.payload,ext,uint32_t(delay>>32));
        if(!moves.empty())moves+=L" → ";
        moves+=L"电机"+std::to_wstring(a+1)+L"（"+std::to_wstring(r.steps[a])+L"步）";
    }
    r.summary=L"末步复位：";bool firstSelected=true;
    for(unsigned a:order)if(s.finalReturnMask&(1u<<a)){
        if(!firstSelected)r.summary+=L" → ";
        r.summary+=L"电机"+std::to_wstring(a+1);firstSelected=false;
    }
    r.summary+=moves.empty()?L"；所选电机已在本轮起点，无需移动。":L"；实际执行 "+moves+L"。";
    r.summary+=L" 按本轮指令步数返回；复位期间激光 / DAQ 关闭。";
    c.summary+=L"\r\n"+r.summary;
    if(firstAxis==3){r.payload.clear();return true;}
    // Preserve the original electrical idle polarity, including disabled lasers.
    r.payload[1]=uint8_t(s.directions)^r.payload[0];
    for(unsigned a:{0u,1u,2u,7u}){
        const size_t ext=139+28*(a==7?3:a);
        set32(r.payload,ext+4,1);set32(r.payload,ext+16,1);
        for(unsigned j:{8u,12u,20u,24u})set32(r.payload,ext+j,0);
    }
    auto &p=r.motionPayload;put32(p,next);p.push_back(255);
    put64(p,0);put32(p,0);put32(p,1);put64(p,0);put64(p,0);
    p.push_back(uint8_t(firstAxis));put64(p,durations[firstAxis]);put64(p,cursor);
    for(unsigned a=0;a<3;++a){
        auto &l=lanes[a];put32(p,l.groupSize?l.groupSize:1);
        put32(p,l.groupSize?l.groupGap:l.period>l.width?l.period-l.width:1);
    }
    r.endTicks=cursor;
    // A legacy task also needs its final DIR hold before a new CONFIG can reverse it.
    if(c.motionPayload.size()==46){
        uint64_t holdEnd=c.sequenceEnd;
        for(unsigned a=0;a<3;++a)if(lanes[a].enabled){
            const auto &l=lanes[a];
            const uint64_t end=l.delay+uint64_t(l.outer-1)*l.outerStride+uint64_t(l.inner-1)*l.innerStride+uint64_t(l.count-1)*l.period+l.width;
            if(end>uint64_t(INT64_MAX)-setup){e=L"末步方向保持时间溢出。";return false;}
            holdEnd=std::max(holdEnd,end+setup);
        }
        put64(c.motionPayload,holdEnd);
    }
    return true;
}
