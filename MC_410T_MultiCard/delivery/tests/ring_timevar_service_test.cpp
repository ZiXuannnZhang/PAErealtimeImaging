#include "ImagingSvc.h"
#include "ImagingSharedMemory.h"
#include "RingTimevarLowpassSettings.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <cstring>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
void need(bool b,const char* m){if(!b)throw std::runtime_error(m);}
struct RingTimevarServiceTest {
    static constexpr int depth=640, lines=12, nx=20, frame=nx*nx;
    static int base(int c,int w) { return (c==0 ? 339 : 389)+13*w; }

    // Preserve identical raw sentinels across the +5 delay change.
    static std::vector<float> probe(QString path, bool cut, bool remove, int length, int delta,
                                    int singlePos=-1, int singleOffset=0) {
        const bool fbp=path!="DAS", fused=path=="cuda";
        ring_input::NativeMapping shm;
        ring_input::Mutex mutex;
        need(shm.create(ringImagingShmTotalSizeV3(depth*lines,frame,lines,frame))==ring_input::Result::Ok,"DBR mapping");
        std::memset(shm.data(),0,shm.capacity());
        auto* h=static_cast<RingImagingShmHeader*>(shm.data());
        h->magic=0x52494e47; h->version=2; h->block_size=depth*lines; h->alines=lines;
        h->frame_size=frame; h->nx=nx; h->ny=nx; h->display_nx=nx; h->display_ny=nx;
        h->display_frame_size=frame; h->snapshot_step=1;
        need(ring_input::initialize(mutex,shm.data(),shm.capacity(),1,20)==ring_input::Result::Ok,"DBR initialize");
        QJsonArray delays, enabled, radii;
        for(int c=0;c<8;++c) {
            delays.append(QJsonArray{base(c,0)+1,base(c,1)+1+(c==3?delta:0)});
            enabled.append(c==0||c==3?1:0);
            radii.append(.004);
        }
        QJsonObject ring{{"sampDepth",depth},{"daqHz",singlePos>=0 && !cut ? 60e6 : 10e6},{"alinesPerChannelPerBlock",6},
            {"alinesPerChannelPerFrame",3},{"alinesPerFrame",lines},{"enabledChannels",enabled},
            {"sysDelayPerChannel",delays},{"fov",.02},{"gridSize",.001},{"radius",.004},
            {"radiusPerChannel",radii},{"multiRadius",1},{"sectorCcw",1},{"sectorStartDeg",180.},
            {"triggerWlOdd",1},{"delayCut",int(cut)},{"shiftWL2",0},{"dbrSigRemove",int(remove)},
            {"singalImpair",0},{"soundSpeedRadiiCount",0},{"soundSpeeds",QJsonArray{1490.}},
            {"timevarLowpass",QJsonObject{{"enabled",false},{"fcMaxMhz",4.}}},
            {"fbpPreprocessBackend",fused?"cuda":"staged"},
            {"exactFbp",QJsonObject{{"enabled",fbp},{"invert",false},{"median",false},{"angularSamples",129}}}};
        if(length!=20) ring["maskLength"]=length; // exercise the wire default
        ImagingSvc svc;
        svc.processRingConfigure(ring);
        need((fbp ? svc.m_fbp[0]&&svc.m_fbp[1] : svc.m_ringCuda[0]&&svc.m_ringCuda[1])
             && bool(svc.m_fbpDevice)==fused && svc.m_ringConfig.maskLength==length,"wrong DBR backend/config");
        svc.m_running=true;
        std::vector<float> raw(lines*depth),angles(lines);
        std::vector<uint8_t> channels(lines);
        for(int pos=0;pos<lines;++pos) {
            const int c=channels[pos]=(pos%2)*3,w=pos/2%2;
            angles[pos]=180+(pos%2)*180+(pos/4+w)*60;
            if (singlePos>=0) {
                if (pos==singlePos) raw[pos*depth+base(c,w)+singleOffset]=1024.f;
                continue;
            }
            for(int offset : {-1,0,19,20,24,25,30,35})
                raw[pos*depth+base(c,w)+offset]=float(100*pos+offset+2);
        }
        ring_input::Identity id{1,1,1,0,0,0,1,true,0};
        need(ring_input::publish(mutex,shm.data(),shm.capacity(),id,raw.data(),angles.data(),channels.data(),20)
             ==ring_input::Result::Ok,"DBR publish");
        svc.processRingPulse(1,1,{0,5,5});
        need(svc.m_running && h->frame_seq==1,"DBR frame not published");
        if (fused) {
            need(svc.m_testLastRingProgress["preprocess_backend"]=="cuda" &&
                 svc.m_testCudaMeta.size()==lines,"missing CUDA submission");
        }
        for(int pos=fused?0:lines-4;pos<lines;++pos) {
            const int c=channels[pos],w=pos/2%2;
            const int b=base(c,w)+(c==3&&w==1?delta:0),first=cut?b:0;
            const int end=remove?std::min(depth,b+length):0;
            if(fused) {
                const auto& m=svc.m_testCudaMeta[pos];
                need(m.zeroRows==end && m.cut==first && !m.clipEnabled && m.shift==0,
                     "expanded CUDA row metadata mismatch");
                continue;
            }
            const auto& samples=svc.m_testDbrSamples[c][w];
            need(int(samples.size())==depth-first,"preprocessed length");
            for(int t=first;t<depth;++t)
                need(samples[t-first]==(t<end?0:raw[pos*depth+t]),"DBR sample mismatch");
        }
        if (singlePos<0) std::cout<<"PASS path="<<path.toStdString()<<" cut="<<cut<<" remove="<<remove
                 <<" L="<<length<<" Ch3/wl2 delta="<<delta<<'\n';
        auto image=svc.m_ringDisplay0;
        image.insert(image.end(),svc.m_ringDisplay1.begin(),svc.m_ringDisplay1.end());
        return image;
    }

    static void cudaSentinels() {
        // A single impulse on one middle angular line. With no cut, sample
        // faster to keep the uncut impulse inside this synthetic field of view.
        for (bool cut : {false,true}) for (int c : {0,3}) for (int w : {0,1})
        for (int offset : {19,20,24,25,30}) for (int delta : {0,5}) {
            const int pos=4+2*w+(c==3);
            const auto off=probe("cuda",cut,false,20,delta,pos,offset);
            const auto on=probe("cuda",cut,true,20,delta,pos,offset);
            need(off.size()==2*frame && on.size()==off.size(),"sentinel frame shape");
            const bool masked=offset < 20+(c==3 && w==1 ? delta : 0);
            double energy=0, result=0, diff=0;
            for (int i=0;i<frame;++i) {
                const auto other=(1-w)*frame+i;
                need(off[other]==0 && on[other]==0,"sentinel leaked into other wavelength");
                const double ref=off[w*frame+i], actual=on[w*frame+i];
                energy+=ref*ref;
                result+=actual*actual;
                diff+=(actual-ref)*(actual-ref);
            }
            std::cout<<"CUDA sentinel cut="<<cut<<" ch="<<c<<" wl="<<w+1<<" b+"<<offset
                     <<" Ch3/wl2 delta="<<delta<<" masked="<<masked<<" off="<<energy
                     <<" on="<<result<<" diff="<<diff<<std::endl;
            need(std::isfinite(energy) && energy>0,"impulse not observable with DBR off");
            need(masked ? result==0 : diff<=1e-10*energy,"CUDA single impulse mismatch");
        }
        std::cout<<"PASS 80 isolated CUDA impulses, 160 submissions, 12 metadata rows each"<<std::endl;
    }

    static void relativeDbr() {
        for(bool cut : {false,true}) for(bool remove : {false,true})
        for(int length : {0,20,700}) for(int delta : {0,5}) {
            if(delta && (!remove || length!=20)) continue;
            probe("DAS",cut,remove,length,delta);
            const auto reference=probe("staged",cut,remove,length,delta);
            const auto actual=probe("cuda",cut,remove,length,delta);
            need(actual.size()==2*frame && reference.size()==actual.size(),"DBR snapshot shape");
            double diff=0,energy=0;
            for(size_t i=0;i<actual.size();++i) {
                diff+=std::pow(double(actual[i])-reference[i],2);
                energy+=double(reference[i])*reference[i];
            }
            need((remove&&length>=depth ? energy==0 : energy>0) && diff<=1e-10*energy,
                 "fused output disagrees with sample-verified staged reference");
        }
    }

    static void run() {
        ImagingSvc svc;
        svc.m_ringConfig.sampDepth=987;
        svc.m_ringSysDelayCh[0][0]=123;
        QJsonArray channels;for(int i=0;i<8;++i)channels.append(i==0?1:0);
        QJsonObject ring{{"sampDepth",2030},{"daqHz",250e6},{"alinesPerChannelPerBlock",4},
            {"enabledChannels",channels},{"sysDelay",QJsonArray{10,12}}};
        for(const auto& invalid:{QJsonValue(QJsonValue::Null),QJsonValue(1),
            QJsonValue(QJsonObject{{"enabled",true},{"p2",2031}}),
            QJsonValue(QJsonObject{{"windowLength",1}}),
            QJsonValue(QJsonObject{{"transition","bogus"}})}) {
            ring["timevarLowpass"]=invalid;svc.processRingConfigure(ring);
            need(svc.m_ringConfig.sampDepth==987&&svc.m_ringSysDelayCh[0][0]==123,"rejected config mutated live state");
            need(!svc.m_ringTimevarConfig.enabled,"invalid config partly enabled");
        }
        const int n=2030,lines=4,nx=20,frame=nx*nx;
        ring_input::NativeMapping shm; ring_input::Mutex inputMutex;
        need(shm.create(static_cast<size_t>(ringImagingShmTotalSizeV3(n*lines,frame,lines,frame)))==ring_input::Result::Ok,"isolated SHM creation failed (other Ring instance running?)");
        std::memset(shm.data(),0,shm.capacity());
        auto* h=static_cast<RingImagingShmHeader*>(shm.data());
        h->magic=0x52494E47;h->version=2;h->block_size=n*lines;h->alines=lines;
        h->frame_size=frame;h->nx=nx;h->ny=nx;h->display_nx=nx;h->display_ny=nx;
        h->display_frame_size=frame;h->snapshot_step=1;
        need(ring_input::initialize(inputMutex,shm.data(),shm.capacity(),1,20)==ring_input::Result::Ok,"v3 initialize");
        ring["timevarLowpass"]=QJsonObject{{"enabled",true}};
        ring["fov"]=.002;ring["gridSize"]=.0001;ring["alinesPerFrame"]=8;
        ring["dbrSigRemove"]=0;ring["delayCut"]=0;ring["maskLength"]=0;
        ring["shiftWL2"]=1;
        svc.processRingConfigure(ring);
        need(svc.m_ringCuda[0]&&svc.m_ringCuda[1]&&svc.m_ringTimevarConfig.enabled,"valid config failed");
        svc.m_running=true;
        auto publish = [&](uint64_t id, uint32_t seq, uint64_t generation, bool final, int direction) {
            auto* base=static_cast<uint8_t*>(shm.data())+sizeof(RingImagingShmHeader);
            std::vector<float> rawCopy(reinterpret_cast<float*>(base),reinterpret_cast<float*>(base)+h->block_size);
            auto* anglePtr=reinterpret_cast<float*>(base+ringAnglesOffset(int(h->block_size)));
            std::vector<float> angleCopy(anglePtr,anglePtr+h->alines);
            auto* channelPtr=base+ringChannelsOffset(int(h->block_size),int(h->alines));
            std::vector<uint8_t> channelCopy(channelPtr,channelPtr+h->alines);
            ring_input::Identity identity{1,id,1,generation,0,seq,direction,final,seq};
            need(ring_input::publish(inputMutex,shm.data(),shm.capacity(),identity,rawCopy.data(),angleCopy.data(),channelCopy.data(),20)==ring_input::Result::Ok,"v3 publish");
        };
        auto fill=[&](int seq,bool bad) {
            h=static_cast<RingImagingShmHeader*>(shm.data());
            h->block_seq=seq;h->block_ready=1;
            auto* raw=reinterpret_cast<float*>(h+1);
            for(int i=0;i<n*lines;++i)raw[i]=static_cast<float>((i%37)*.01);
            if(bad)raw[n*lines-1]=std::numeric_limits<float>::quiet_NaN();
            auto* angles=reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(h+1)+ringAnglesOffset(n*lines));
            for(int i=0;i<lines;++i)angles[i]=(i/2)*180;
            auto* ch=reinterpret_cast<uint8_t*>(h+1)+ringChannelsOffset(n*lines,lines);
            for(int i=0;i<lines;++i)ch[i]=0;

        };
        fill(0,true);
        publish(1,0,0,false,-1); svc.processRingPulse(1,1);
        need(svc.m_ringBlockIndex==0&&svc.m_ringPrevWL2[0].empty(),"failed line submitted partial block/WL2 state");
        need(h->frame_seq==0,"failure generated snapshot");
        fill(1,false);
        std::vector<float> original(n*lines);
        std::memcpy(original.data(),h+1,original.size()*4);
        publish(2,0,1,false,-1); svc.processRingPulse(1,2);
        if(svc.m_ringBlockIndex!=1||svc.m_ringPrevWL2[0].empty())
            std::cerr<<"index="<<svc.m_ringBlockIndex<<" prev="<<svc.m_ringPrevWL2[0].size()
                     <<" CUDA="<<ring_recon_cuda_last_error()<<'\n';
        need(svc.m_ringBlockIndex==1&&!svc.m_ringPrevWL2[0].empty(),"valid block not processed");
        need(std::memcmp(original.data(),h+1,original.size()*4)==0,"shared input modified in-place");
        const auto frameSeq=h->frame_seq;
        fill(2,false);publish(3,0,2,false,-1);svc.processRingPulse(1,3);
        need(svc.m_ringBlockIndex==1,"new generation did not reset");
        fill(3,false);publish(4,0,1,false,-1);svc.processRingPulse(1,4);
        need(svc.m_ringBlockIndex==1,"stale generation reached reconstruction");
        need(h->frame_seq==frameSeq+1,"stale produced snapshot");
        svc.resetRingRecon();need(svc.m_ringBlockIndex==0&&svc.m_ringPrevWL2[0].empty(),"timeout/reset retained signal state");
    }
};
int main(int argc,char** argv) {QCoreApplication app(argc,argv);try {
    if(app.arguments().contains("--cuda-sentinel")) {RingTimevarServiceTest::cudaSentinels();return 0;}
    if(app.arguments().contains("--relative-dbr")) {RingTimevarServiceTest::relativeDbr();return 0;}
    RingTimevarServiceTest::run();std::cout<<"PASS service config atomicity, failure whole-block barrier, raw isolation, round/stale/reset\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
