// Offline subset of the multi-axis frame compiler. No UI, INI or serial I/O.
#include "fpga_control.h"
#include "fpga_motion.h"
#include "fpga_timing.h"
#include <sstream>
#include <iomanip>
#include <utility>

namespace paimage::fpga {
namespace {
std::wstring precise(double n) {
    std::wostringstream out;
    out << std::setprecision(17) << n;
    return out.str();
}
const wchar_t *names[8] = {L"电机1 MOTOR",L"电机2 MOTOR",L"电机3 MOTOR",L"激光1 外触发",L"激光1 Q",L"激光2 外触发",L"激光2 Q",L"DAQ_SYNC"};
void put32(std::vector<uint8_t> &v, uint32_t n) { for(int i=0;i<4;++i) v.push_back(static_cast<uint8_t>(n>>(8*i))); }
uint32_t get32(const std::vector<uint8_t> &v,size_t p) { return uint32_t(v[p])|(uint32_t(v[p+1])<<8)|(uint32_t(v[p+2])<<16)|(uint32_t(v[p+3])<<24); }
}
std::vector<uint8_t> frame(uint8_t cmd,const std::vector<uint8_t>&data){if(data.size()>255)return{};std::vector<uint8_t> r{0x55,cmd,static_cast<uint8_t>(data.size())};r.insert(r.end(),data.begin(),data.end());unsigned sum=0;for(auto b:r)sum+=b;r.push_back(uint8_t(sum));return r;}
static bool compileRaw(const Settings&s,uint32_t id,Compiled &out,std::wstring&e){
 out={};e.clear();auto ticks=[&](double us,uint32_t &v){double n=us*50.0;if(!std::isfinite(n)||n<0||n>4294967295.0)return false;v=static_cast<uint32_t>(std::floor(n+0.5));return true;};uint32_t setup=0;if(s.directions>7||!ticks(s.directionSetupUs,setup)){e=L"DIR 设置越界。";return false;}
 unsigned mask=0,low=0;for(int i=0;i<8;++i){if(s.waves[i].enabled)mask|=1<<i;if(s.waves[i].activeLow)low|=1<<i;}
 out.payload={uint8_t(mask),uint8_t(s.directions),uint8_t(low)};put32(out.payload,id);put32(out.payload,setup);std::wostringstream summary;summary<<L"输出掩码 "<<mask<<L"；方向 "<<s.directions<<L"；时基 20 ns。\r\n";
 for(int i=0;i<8;++i){Wave w=s.waves[i];if(i==4||i==6){auto &parent=s.waves[i-1];if(w.enabled&&!parent.enabled){e=std::wstring(names[i])+L"启用时必须启用对应外触发。";return false;}w.delayUs+=parent.delayUs;}
 uint32_t period=0,width=0,delay=0;double p=double(kClockHz)/w.frequency;
 if(w.enabled){if(!std::isfinite(p)||w.frequency<=0||p<2||p>4294967295.0||!ticks(w.widthUs,width)||!ticks(w.delayUs,delay)){e=std::wstring(names[i])+L"：频率、脉宽或延迟超出 32 位 / 20 ns 范围。";return false;}period=uint32_t(std::floor(p+0.5));if(width==0||width>=period){e=std::wstring(names[i])+L"：取整后高 / 低持续时间均须至少一个时钟。";return false;}if(i<3&&delay<setup){e=std::wstring(names[i])+L"：启动延迟必须不少于 DIR 建立时间。";return false;}}
 put32(out.payload,period);put32(out.payload,width);put32(out.payload,delay);put32(out.payload,w.count);
 if(w.enabled)summary<<names[i]<<L": "<<std::setprecision(9)<<double(kClockHz)/period<<L" Hz，脉宽 "<<width/50.0<<L" μs，首脉冲 "<<delay/50.0<<L" μs，次数 "<<w.count<<L"\r\n";
 }out.summary=summary.str();return true;
}
#include "fpga_sync.inl"
#include "fpga_sequence.inl"
#include "fpga_final_return.inl"
#include "fpga_aux.inl"
}
