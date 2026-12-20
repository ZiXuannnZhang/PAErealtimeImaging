#include "fpga_control.h"
#include "fpga_timing.h"
#include "fpga_scan_oracle.h"
#include "fpga_sync_oracle.h"
#include <filesystem>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <utility>
using namespace paimage::fpga;
void writeHex(const std::filesystem::path &p, const std::vector<uint8_t>& bytes) {
    std::ofstream f(p); for(auto b:bytes) f<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(b)<<'\n';
    f.close();
    if(!f) throw std::runtime_error("Cannot write vector: " + p.string());
}
std::vector<uint8_t> readHex(const std::filesystem::path &p) {
    std::ifstream f(p); if(!f) throw std::runtime_error("Missing RTL response");
    std::vector<uint8_t> v;
    std::string token;
    while (f >> token) {
        if (token.size()!=2 || token.find_first_not_of("0123456789abcdefABCDEF")!=std::string::npos || v.size()>=259)
            throw std::runtime_error("Invalid byte in " + p.string());
        v.push_back(uint8_t(std::stoul(token,nullptr,16)));
    }
    if (!f.eof()) throw std::runtime_error("RTL response read failed");
    return v;
}
std::vector<uint8_t> decode(const std::vector<uint8_t>& v,uint8_t cmd) {
    if(v.size()<4 || v[0]!=0x55 || v[1]!=cmd || size_t(v[2])+4!=v.size()) throw std::runtime_error("Bad RTL frame");
    std::vector<uint8_t> p(v.begin()+3,v.end()-1);
    if(frame(cmd,p)!=v) throw std::runtime_error("RTL checksum mismatch");
    return p;
}
Settings independentSettings(){auto s=sync_test::axesSettings();s.waves[4].frequency=250000;s.waves[6].frequency=600000;return s;}

void verifyCaps(const std::vector<uint8_t>& wire) {
    const std::vector<uint8_t> expected{'P','A','F','8',6,8,0x80,0xf0,0xfa,2,1,8,3,0xff};
    if (decode(wire,0xb8)!=expected)
        throw std::runtime_error("Expected PAF8 6.8 / 50 MHz / map 1 / 8 pulses / 3 dirs / flags FF");
}

// Fixed, active-high fixtures. No saved settings or physical devices involved.
void exportAudit(const std::filesystem::path& dir) {
    for (int n=0; n<3; ++n) {
        Settings s;
        s.sync.enabled=s.sync.laserMaster=s.sync.allMotorGroups=true;
        s.sync.totalSteps=n ? 16 : 1600;
        s.sync.settleUs=100;
        s.laserWarmupSeconds=0;
        s.sectionsPerAngle=s.angleCount=2;
        s.motion.pulsesPerGroup=16;
        for (int a=0; a<8; ++a)
            s.waves[a]={(a!=5 && a!=6) || n==2, false, 100, 10, 100, 1};
        if (n==2) {
            s.waves[3].delayUs=50;
            s.waves[5].delayUs=70;
            s.waves[6].delayUs=120;
            s.waves[5].frequency=s.waves[6].frequency=200;
        }
        const uint32_t id=0x12345678;
        Compiled c;
        std::wstring error;
        if (!compile(s,id,c,error) || c.motionPayload.size()!=78 || c.payload.size()!=251)
            throw std::runtime_error("Laser fixture compile failed");
        auto suffix=std::to_string(n)+".hex";
        writeHex(dir/("audit_config_"+suffix),frame(0x21,c.payload));
        writeHex(dir/("audit_motion_"+suffix),frame(0x25,c.motionPayload));
        writeHex(dir/("audit_start_"+suffix),frame(0x22,{0x78,0x56,0x34,0x12}));
        auto lanes=timing::decode(c);
        std::ofstream meta(dir/("audit_meta_"+suffix));
        meta.exceptions(std::ios::badbit | std::ios::failbit);
        meta<<std::hex<<c.sequenceEnd<<'\n';
        for (unsigned i=0; i<8; ++i) {
            const auto& l=lanes[i];
            if (i>=3 && i<=6 && l.enabled) {
                const unsigned ext=i<5 ? 3 : 5;
                const unsigned period=ext==3 ? 500000 : 250000;
                const auto first=uint64_t(50*(s.waves[ext].delayUs+(i==ext ? 0 : s.waves[i].delayUs)));
                const auto tail=uint64_t(50*(s.waves[ext].delayUs+s.waves[ext+1].delayUs+10));
                if (l.period!=period || l.width!=500 || l.delay!=first || l.inner!=1 || l.outer!=1 ||
                    l.count!=1+(c.sequenceEnd-tail)/period || (!n && l.count<=10))
                    throw std::runtime_error("Laser period, phase or count mismatch");
            }
            meta<<unsigned(l.enabled)<<'\n'<<l.period<<'\n'<<l.width<<'\n'<<l.delay<<'\n'<<l.count<<'\n';
        }
        meta.close();
        std::cout<<"audit "<<n<<" end="<<c.sequenceEnd<<" ticks\n";
    }
}

int wmain(int argc,wchar_t**argv) {
    try {
        if(argc!=3 || (std::wstring(argv[1])!=L"export" && std::wstring(argv[1])!=L"verify")) throw std::runtime_error("Usage: host_interop export|verify directory");
        std::filesystem::path dir(argv[2]); std::wstring error;
        if(std::wstring(argv[1])==L"export") {
            std::filesystem::create_directories(dir);
            unsigned syncOrder[3]={0,1,2};int syncCase=0;
            auto exportSync=[&](Settings s){
                Compiled c;if(!compile(s,0x12345678,c,error))throw std::runtime_error("Sync compile failed");
                auto o=sync_test::reference(s);auto suffix=std::to_string(syncCase++)+".hex";
                writeHex(dir/("sync_config_"+suffix),frame(0x21,c.payload));writeHex(dir/("sync_motion_"+suffix),frame(0x25,c.motionPayload));
                writeHex(dir/("sync_expected_"+suffix),o.pulse);writeHex(dir/("sync_dirs_"+suffix),o.dir);
                std::ofstream end(dir/("sync_end_"+suffix));end.exceptions(std::ios::badbit | std::ios::failbit);end<<std::hex<<o.end<<'\n';end.close();
            };
            do{for(unsigned sections:{1u,2u,3u})for(unsigned angles:{1u,2u,3u}){auto s=sync_test::settings();
                std::copy(syncOrder,syncOrder+3,s.motorOrder.begin());s.daqMotor=syncOrder[0];s.sectionsPerAngle=sections;s.angleCount=angles;exportSync(s);
            }}while(std::next_permutation(syncOrder,syncOrder+3));
            {auto s=sync_test::settings();s.motion.scanGroups=1;for(int a=1;a<8;++a)s.waves[a].enabled=false;exportSync(s);}
            {auto s=sync_test::settings();s.waves[7].delayUs=1.8;s.sync.captureUs=.2;s.waves[1].frequency=333333;s.waves[2].frequency=777777;exportSync(s);}
            unsigned laserOrder[3]={0,1,2};
            do{for(uint32_t p:{1u,3u,7u})for(uint32_t total:{1u,11u,14u}){
                auto s=sync_test::laserSettings();s.motion.pulsesPerGroup=p;s.sync.totalSteps=total;
                std::copy(laserOrder,laserOrder+3,s.motorOrder.begin());s.daqMotor=laserOrder[0];exportSync(s);
            }}while(std::next_permutation(laserOrder,laserOrder+3));
            unsigned axesOrder[3]={0,1,2};
            do{for(auto groups:{std::array<uint32_t,2>{1,1},{3,7},{7,3}})for(uint32_t total:{1u,11u,14u}){
                auto s=sync_test::axesSettings();std::copy(axesOrder,axesOrder+3,s.motorOrder.begin());s.daqMotor=axesOrder[0];
                s.motion.movePulsesPerGroup=groups;s.sync.totalSteps=total;exportSync(s);
            }}while(std::next_permutation(axesOrder,axesOrder+3));
            unsigned order[3]={0,1,2};int scenario=0;
            do {for(unsigned sections:{1u,2u,3u})for(unsigned angles:{1u,2u,3u}){
                auto s=scan_test::settings();std::copy(order,order+3,s.motorOrder.begin());s.daqMotor=order[0];s.sectionsPerAngle=sections;s.angleCount=angles;
                Compiled c;if(!compile(s,0x12345678,c,error))throw std::runtime_error("Compile failed");
                auto expected=scan_test::reference(s);auto suffix=std::to_string(scenario++)+".hex";
                writeHex(dir/("nested_config_"+suffix),frame(0x21,c.payload));
                writeHex(dir/("nested_motion_"+suffix),frame(0x25,c.motionPayload));
                writeHex(dir/("nested_expected_"+suffix),expected.pulse);
                writeHex(dir/("nested_dirs_"+suffix),expected.dir);
            }}while(std::next_permutation(order,order+3));
            {auto s=scan_test::settings();s.laserWarmupSeconds=0;s.motorWaitUs=0;for(int a=0;a<3;++a)s.waves[a].delayUs=0;
             Compiled c;if(!compile(s,0x12345678,c,error))throw std::runtime_error("Zero wait rejected");
             auto expected=scan_test::reference(s);writeHex(dir/"nested_config_54.hex",frame(0x21,c.payload));writeHex(dir/"nested_motion_54.hex",frame(0x25,c.motionPayload));
             writeHex(dir/"nested_expected_54.hex",expected.pulse);writeHex(dir/"nested_dirs_54.hex",expected.dir);}
            auto s=independentSettings();s.mux={true,.14,.04};Compiled c;if(!compile(s,0x12345678,c,error))throw std::runtime_error("Host compile failed");
            auto expected=sync_test::reference(s);
            writeHex(dir/"host_config.hex",frame(0x21,c.payload));writeHex(dir/"host_motion.hex",frame(0x25,c.motionPayload));
            writeHex(dir/"host_aux.hex",frame(0x26,c.auxiliaryPayload));
            std::vector<uint8_t> mux(expected.pulse.size()),alarm(expected.pulse.size());
            const auto daqPhase=size_t(std::llround(s.waves[7].delayUs*50));
            int lastReference=-1,lastLaser=-1;bool previous=false;
            for(size_t tick=0;tick<expected.pulse.size();++tick){
                auto asserted=expected.pulse[tick]^0xaa;
                const size_t daqTick=tick+daqPhase;
                const bool acquisition=daqTick<expected.pulse.size() && ((expected.pulse[daqTick]^0xaa)&128)!=0;
                if(acquisition&&!previous)lastReference=int(tick);
                previous=acquisition;
                // Independent oracle: D=7 and H=2 relative to scan cycle start.
                const int sinceReference=int(tick)-lastReference;
                mux[tick]=lastReference>=0&&tick<expected.end&&sinceReference<7+8*2
                    ?uint8_t(std::max(0,(sinceReference-7)/2)):0;
                if(asserted&0x78)lastLaser=int(tick);
            }
            for(int tick=0;tick<=lastLaser;++tick)alarm[tick]=1;
            writeHex(dir/"host_mux.hex",mux);writeHex(dir/"host_alarm.hex",alarm); std::ofstream end(dir/"host_end.hex");end<<std::hex<<expected.end;
            writeHex(dir/"host_expected.hex",expected.pulse);writeHex(dir/"host_dirs.hex",expected.dir);
            writeHex(dir/"host_start.hex",frame(0x22,{0x78,0x56,0x34,0x12}));
            writeHex(dir/"host_cap.hex",frame(0x20,{}));writeHex(dir/"host_status.hex",frame(0x24,{}));writeHex(dir/"host_stop.hex",frame(0x23,{}));

            if (syncCase!=164 || scenario!=54) throw std::runtime_error("Missing schedule");
            end.close();
            if (!end) throw std::runtime_error("Cannot write host_end");
            exportAudit(dir);
        } else {
            verifyCaps(readHex(dir/"rtl_cap.hex"));
            verifyCaps(readHex(dir/"rtl_cap_recovery.hex"));
            auto framing=decode(readHex(dir/"rtl_framing_error.hex"),0xaf);
            if (framing.size()!=2 || framing[1]!=7) throw std::runtime_error("Expected UART framing error");
            const std::pair<const char*,uint8_t> acks[] = {
                {"rtl_config_ack.hex",0x21}, {"rtl_aux_ack.hex",0x26}, {"rtl_motion_ack.hex",0x25},
                {"rtl_start_ack.hex",0x22}, {"rtl_stop_ack.hex",0x23}
            };
            for (const auto& [name,cmd] : acks) {
                if (decode(readHex(dir/name),0xa0)!=std::vector<uint8_t>{cmd})
                    throw std::runtime_error(std::string("ACK mismatch: ")+name);
            }
            auto status=decode(readHex(dir/"rtl_done.hex"),0xB9);
            if(status.size()!=39 || status[0]!=3 || status[1]!=0 || status[2]!=1 ||
               std::vector<uint8_t>(status.begin()+3,status.begin()+7)!=std::vector<uint8_t>{0x78,0x56,0x34,0x12})
                throw std::runtime_error("Done status mismatch");
            const auto expected=sync_test::reference(independentSettings()).counts;
            for(int i=0;i<8;++i) {
                if((uint32_t(status[7+i*4])|uint32_t(status[8+i*4])<<8|uint32_t(status[9+i*4])<<16|uint32_t(status[10+i*4])<<24)!=expected[i])
                    throw std::runtime_error("Emitted count mismatch");
            }
            auto stopped=decode(readHex(dir/"rtl_stopped.hex"),0xB9);
            // STOP clears state, preserving the run ID and emitted counts.
            status[0]=0;
            if (stopped!=status) throw std::runtime_error("Stop status mismatch");
        }
        std::cout<<"PASS: PAF8 v6.8 protocol "<<(std::wstring(argv[1])==L"export"?"export":"RTL interop")<<'\n';
        return 0;
    } catch(const std::exception&e) {std::cerr<<e.what()<<'\n'; return 1;}
}
