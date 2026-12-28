#include "PaimageAcquisition/PhysicalRoundNormalizer.h"
#include "TriggerSeqMath.h"
#include "PaimageAcquisition/FrameConverter.h"
#include "RingBlockAssembler.h"
#include "RingFbpStream.h"
#include "RingRoundUiState.h"
#include <algorithm>
#include <array>
#include <vector>
#include <iostream>
#include <stdexcept>

using namespace paimage;
static void need(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

enum class Scenario { Normal, CapOnly, DropAfter, DropBefore, Swap, BadAngle, TailHole };

static void replay(Scenario scenario, int odd, int direction, bool median, int block)
{
    using State = RingReconProgressState;
    const int expected = 2000 / block;
    const bool capOnly = scenario == Scenario::CapOnly;
    PhysicalRoundNormalizer normalizer(2000);
    normalizer.setDisableCountBoundary(capOnly);
    normalizer.beginSession(1);
    // Include a 15-bit wrap within the round.
    constexpr unsigned start = 32200;
    normalizer.classify(1, start);
    RingBlockAssembler a;
    int enabled[8] = {1,1};
    a.configure(enabled,block,1,0.,180.,.18,1000,odd,0.,direction);
    FbpLedger ledger;
    ring_fbp_stream::Stream streams[4];
    int blocks = 0, ends = 0;
    bool geometry = true, verified = false;
    RingRoundUiState ui;
    ui.beginPreviewRound({1,0});
    a.setBlockCallback([&](auto&& raw, auto&& angles, auto&& channels, int, auto const&, bool final) {
        const auto proof = a.blockEvidence();
        const bool end = final || proof.endsInput(expected);
        if (!blocks && scenario == Scenario::BadAngle) angles[0] += .02f;
        geometry &= matchesRingBlockGeometry(angles.data(),channels.data(),2*block,enabled,2,
                                             block,1000,odd,direction,0.,blocks);
        ++blocks;
        ends += final;
        ledger.orderVerified &= proof.ordered() && proof.logicalBlock == blocks - 1;
        ledger.orderFault |= proof.mismatch();
        FbpBatch batch;
        if (!ledger.orderFault) {
            for (int j=0;j<block;++j) for (int c=0;c<2;++c) {
                const int pos=2*j+c, w=((j%2==0)==bool(odd))?0:1;
                auto& stream=streams[2*c+w];
                std::vector<ring_fbp_stream::Line> out;
                stream.push({std::vector<float>(128,raw[pos]),angles[pos]},
                            ring_sector::directionSign(direction)*.18,median,out);
                if (end && j>=block-2) stream.finish(median,out);
                batch.appended[c][w] += int(out.size());
                batch.pending[c][w] = !stream.pending.data.empty();
            }
            ledger.commit(batch);
        }
        verified = end && batch.hasOutput() && ledger.complete(enabled,1000,geometry);
        const int count = ledger.fullBlocks(enabled,block);
        need(ui.noteReconProgress({1,0},{count,expected,block,verified,final,blocks,
            ledger.minRows(enabled),ledger.pendingRows,0,ledger.orderFault,false,end}),"progress");
        if (blocks==1) {
            need(count==0 && ledger.minRows(enabled)==block/2-1,"first block overcount");
            need(batch.hasOutput()==(block>2),"first output");
        }
    });
    for (int t=1; t<=2000+(capOnly || scenario==Scenario::DropBefore); ++t) {
        if (scenario==Scenario::DropBefore && t==705) continue;
        const int actual = scenario==Scenario::Swap && (t==705 || t==706) ? 1411-t : t;
        const auto seq = addTriggerSeq(start,actual);
        const auto n = normalizer.classify(1,seq);
        if ((scenario==Scenario::DropAfter && t==705) ||
            (scenario==Scenario::TailHole && t==1999)) continue;
        if (n.logicalTriggerIndex>=2000) {
            need(capOnly && ui.closePreviewGate({1,0},2000),"gate");
            continue;
        }
        auto g=std::make_shared<TriggerGroup>();
        g->cardId=0;
        g->measurementSession=1;
        g->roundGeneration=n.roundGeneration;
        g->logicalTriggerIndex=n.logicalTriggerIndex;
        g->isFinalLogicalTrigger=n.isFinalLogicalTrigger;
        g->triggerSeq=seq;
        g->freqA=g->freqB={float(actual)};
        a.pushCardGroup(g,direction);
    }
    const bool success = scenario==Scenario::Normal || capOnly;
    need(verified==success,"unexpected coverage");
    need((ui.snapshot().reconProgressState==State::Complete)==success,"unexpected completion");
    if (success) {
        need(blocks==expected && ends==!capOnly,"invented physical end");
        need(ledger.minRows(enabled)==1000 && !ledger.pendingRows,"missing last row");
    }
    if (scenario==Scenario::Swap || scenario==Scenario::DropBefore)
        need(ledger.orderFault && ledger.minRows(enabled)<355,"ambiguous wavelength appended");
    if (scenario==Scenario::DropAfter)
        need(!ledger.orderFault && blocks==expected-1 && ends==1 &&
             ledger.minRows(enabled)==1000-block/2,"compacted logical hole");
    if (scenario==Scenario::TailHole)
        need(!ends && ledger.pendingRows==4 && ledger.minRows(enabled)==999-block/2,"tail hole");
}

// Exercise the actual wire -> normalization -> converter -> fan-in boundary.
// A full 200 blocks still arrive after a missing first trigger; never infer
// phase from those dimensions or let the first valid scan self-anchor.
static void wireAnchor(int cards, int controls, bool dropFirst, int skip = 0)
{
    constexpr int start = 32200;
    const int N = 2000 + skip;
    int enabled[8] = {1,1,cards==2,cards==2};
    PhysicalRoundNormalizer norm(N);
    norm.setStartupFilterTriggerCount(controls);
    norm.beginSession(1);
    FrameConverter converter(16,1,0);
    RingBlockAssembler assembler;
    assembler.configure(enabled,10,128,180.,180./cards,.18/cards,1000,1,0.,1,skip);
    int blocks[2]{}, markers[2]{};
    assembler.setBlockCallback([&](auto&&, auto&&, auto&&, int, auto const& r, bool final) {
        const auto e=assembler.blockEvidence();
        const int round=int(r.roundGeneration);
        need(round>=0 && round<2 && e.logicalBlock==blocks[round]++,"wire identity");
        const bool fault=controls && dropFirst && !round;
        need(e.mismatch()==fault && e.ordered()!=fault,"wire order decision");
        need(e.relativeOnly==!controls,"no-control disclosure");
        if (fault) need(e.expected==addTriggerSeq(start,controls+skip) &&
                        e.observed==addTriggerSeq(start,controls+skip+1),
                        "missing wire ID before first reconstructed sample");
        if (final) ++markers[round];
    });
    SourceCore source({cards,128,16,0},[&](Frame f) {
        converter.tagNormalization(f,norm.classify(1,f->trigger,f->first));
    },[&](std::uint16_t t,auto const& frames,bool) {
        for(const auto& f:frames) {
            auto n=norm.classify(1,t,f->first);
            converter.tagNormalization(f,n);
            if(n.logicalTriggerIndex>=0)
                need(assembler.pushCardGroup(converter.convert(f),1),"wire admission");
        }
    });
    source.prepareStart(1); source.completeStart(true,1);
    for(int i=0;i<2*(N+controls)+int(dropFirst);++i) {
        if(dropFirst && i==controls+skip/2) continue;
        const auto t=addTriggerSeq(start,i);
        std::array<std::uint8_t,516> packet{};
        packet[2]=std::uint8_t(t); packet[3]=std::uint8_t(t>>8);
        for(int card=cards-1;card>=0;--card)
            need(source.ingest(card,packet.data(),packet.size(),25000000LL*(i+1)+card)
                 ==Decision::Accepted,"source input");
    }
    for(int i=0;i<2;++i) need(blocks[i]==200 && markers[i]==1,"changed acquisition boundary");
}

static void independentDomains()
{
    FrameConverter converter(16,1,0);
    PhysicalRoundNormalizer card0(4), card1(4);
    card0.beginSession(9); card1.beginSession(9);
    for(int generation=0;generation<3;++generation) {
        RingTriggerOrder order;
        for(int i=0;i<=4;++i) for(int card=0;card<2;++card) {
            const auto t=addTriggerSeq(card?140:32766,generation*10+i);
            auto& normalizer=card?card1:card0;
            auto n=normalizer.classify(9,t);
            if (!i && generation==1 && card) continue; // no anchor for this card only
            auto f=std::make_shared<CardFrame>();
            f->trigger=t; f->card=card; f->measurementSession=9; f->bytes.resize(4);
            converter.tagNormalization(f,n);
            if(!i) continue;
            auto g=converter.convert(f);
            order.observe(g->logicalTriggerIndex,g->triggerSeq,card,g->ringSequenceOrigin);
        }
        const auto proof=order.evidence(3,4);
        need(!proof.mismatch() && proof.ordered()==(generation!=1),
             "mixed card offsets or stale anchor");
        need(proof.endsInput(1),"unknown anchor prevented preview drain");
    }
}

// Enumerate the *whole* control prefix, not only its first observation.
// This tests metadata/order properties. The wire fixture above covers packets.
enum class PrefixCase { Normal, FirstMissing, FirstSwap, Absent, OtherDomain, LateConflict };

static void prefixProperty(int cards, const std::vector<int>& permutation, PrefixCase scenario,
                           int targetCard = -1, int targetSlot = -1)
{
    constexpr int scan = 6;
    const int controls = int(permutation.size());
    const bool permuted = !std::is_sorted(permutation.begin(),permutation.end());
    PhysicalRoundNormalizer norm(scan);
    norm.setStartupFilterTriggerCount(controls);
    norm.beginSession(11);
    FrameConverter converter(16,1,0);
    int enabled[8] = {1,1,cards==2,cards==2};
    RingBlockAssembler a;
    a.configure(enabled,2,1,0.,180./cards,60./cards,3,1,0.,1);
    int blocks[2]{}, markers[2]{};
    a.setBlockCallback([&](auto&&,auto&&,auto&&,int,auto const& r,bool final) {
        const auto e=a.blockEvidence();
        const int round=int(r.roundGeneration);
        need(round>=0 && round<2 && e.logicalBlock==blocks[round]++,"prefix position");
        const bool conflict = !round && (permuted || scenario==PrefixCase::FirstSwap ||
            (controls && scenario==PrefixCase::FirstMissing) ||
            (scenario==PrefixCase::LateConflict && e.logicalBlock>0));
        const bool missing = !round && (scenario==PrefixCase::Absent ||
                                          scenario==PrefixCase::OtherDomain);
        need(e.mismatch()==conflict && e.ordered()==(!conflict && !missing),
             "contradictory or incomplete control prefix certified");
        if(final) ++markers[round];
    });
    for(int round=0;round<2;++round) {
        const int base=round ? 300 : 32765; // cross wrap in controls or scan
        PhysicalRoundClassification replay;
        for(int i=0;i<controls+scan;++i) {
            int t=i;
            if(!round && i<controls) t=permutation[i];
            if(!round && i>=controls && scenario==PrefixCase::FirstMissing) ++t;
            if(!round && scenario==PrefixCase::FirstSwap && i>=controls && i<controls+2)
                t=2*controls+1-i;
            if(!round && scenario==PrefixCase::LateConflict && i==controls+2) {
                // After one accepted block, a contradictory re-tag of the
                // same control slot must invalidate every subsequent block.
                auto bad=std::make_shared<CardFrame>();
                bad->measurementSession=11; bad->card=targetCard;
                replay.triggerSeq=addTriggerSeq(replay.triggerSeq,1);
                bad->trigger=replay.triggerSeq;
                converter.tagNormalization(bad,replay);
            }
            for(int card=cards-1;card>=0;--card) {
                auto f=std::make_shared<CardFrame>();
                f->measurementSession=11; f->card=card; f->trigger=addTriggerSeq(base,t);
                f->bytes.resize(4);
                auto n=norm.classify(11,f->trigger);
                if(!round && i==targetSlot && card==targetCard) {
                    if(scenario==PrefixCase::Absent) continue;
                    if(scenario==PrefixCase::OtherDomain) n.triggerSeq+=71;
                    replay=n;
                }
                converter.tagNormalization(f,n);
                converter.tagNormalization(f,n); // card/sync repetition is idempotent
                if(i<controls) continue;
                need(a.pushCardGroup(converter.convert(f),1),"prefix fan-in");
            }
        }
    }
    for(int r=0;r<2;++r) need(blocks[r]==3 && markers[r]==1,"prefix changed acquisition boundary");
}

static void allPrefixes()
{
    int cases=0;
    for(int controls : {0,1,2,3,5}) {
        std::vector<int> p;
        for(int i=0;i<controls;++i) p.push_back(i);
        do {
            for(int cards : {1,2})
                for(auto s : {PrefixCase::Normal,PrefixCase::FirstMissing,PrefixCase::FirstSwap}) {
                    prefixProperty(cards,p,s); ++cases;
                }
        } while(std::next_permutation(p.begin(),p.end()));
        for(int cards : {1,2}) for(int c=0;c<cards;++c) for(int i=0;i<controls;++i)
            for(auto s : {PrefixCase::Absent,PrefixCase::OtherDomain,PrefixCase::LateConflict}) {
                prefixProperty(cards,p,s,c,i); ++cases;
            }
    }
    std::cout<<"PASS "<<cases<<" two-round prefix cases\n";
}

static void directionWarnings()
{
    RingRoundUiState ui;
    const RoundIdentity first{2,0}, next{2,1};
    ui.beginPreviewRound(first);
    need(ui.noteReconProgress(first,{200,200,10,true,true}),"initial completion");
    ui.beginPreviewRound(next);
    need(ui.snapshot().previewRound==next && ui.snapshot().reconProgressState==
        RingReconProgressState::Waiting,"normal rollover kept previous result");
    need(!ui.noteReconProgress(first,{200,200,10,true,true}),"late receipt");
    RingReconProgress p{0,200,10,false,false,1};
    p.calibrationFallback=true;
    need(ui.noteReconProgress(next,p) && ui.snapshot().hasDirectionWarning(next) &&
        !ui.snapshot().hasDirectionWarning(first),"target fallback visibility");
    p.received=2; p.calibrationFallback=false; p.orderFault=true;
    need(ui.noteReconProgress(next,p) && ui.snapshot().hasDirectionWarning(next),
         "no-frame direction fault");
    p={200,200,10,true,true,200,1000,0,0,false,false,true};
    p.anchorMissing=true;
    need(ringReconProgressState(p,2000)==RingReconProgressState::Unconfirmed,"no anchor proof");
    p.anchorMissing=false; p.relativeOnly=true;
    need(ringReconProgressState(p,2000)==RingReconProgressState::Complete,"relative software coverage");
}

static_assert(addTriggerSeq(30574,2194)==0 && addTriggerSeq(30574,4099)==1905);
static_assert(subTriggerSeq(50,100)==32718);
static_assert(diffTriggerSeq(0,32767)==1 && diffTriggerSeq(2,32767)==3);
static_assert(diffTriggerSeq(32767,0)==-1 && diffTriggerSeq(10,1000)==-990);

static void rolloverWire(int start, int controls, int skip, int dropped)
{
    constexpr int recon=4000, block=10;
    PhysicalRoundNormalizer norm(skip+recon);
    norm.setStartupFilterTriggerCount(controls);
    norm.beginSession(1);
    FrameConverter converter(16,1,0);
    RingBlockAssembler assembler;
    int enabled[8]={1,1};
    assembler.configure(enabled,block,128,180.,180.,.09,2000,1,0.,1,skip);
    int blocks=0, last=-1;
    const int faultBlock=dropped<0 ? recon/block : (controls ? 0 : 209);
    assembler.setBlockCallback([&](auto&&,auto&&,auto&&,int,auto const&,bool final) {
        const auto e=assembler.blockEvidence();
        need(e.logicalBlock==blocks && final==(blocks==399),"rollover block boundary");
        need(e.relativeOnly==(controls==0),"rollover phase reference");
        if(blocks<faultBlock) {
            need(e.ordered() && !e.mismatch(),"unexpected rollover fault");
        } else {
            need(e.mismatch() && !e.ordered() && e.observed==(controls ? 0 : 1) &&
                 e.expected==dropped,"first rollover contradiction");
        }
        if(blocks==faultBlock || (!controls && blocks==209))
            std::cout<<"PASS block="<<blocks<<" mismatch="<<e.mismatch()
                     <<" observed="<<e.observed<<" expected="<<e.expected<<"\n";
        ++blocks;
    });
    SourceCore source({1,128,16,0},[&](Frame f) {
        converter.tagNormalization(f,norm.classify(1,f->trigger,f->first));
    },[&](std::uint16_t t,auto const& frames,bool) {
        for(const auto& f:frames) {
            const auto n=norm.classify(1,t,f->first);
            converter.tagNormalization(f,n);
            if(n.logicalTriggerIndex<0) continue;
            auto g=converter.convert(f);
            if(controls && dropped<0 && n.logicalTriggerIndex==0)
                need(t==1 && g->ringSequenceOrigin==1,"control rollover origin");
            last=t;
            need(assembler.pushCardGroup(g,1),"rollover fan-in");
        }
    });
    source.prepareStart(1); source.completeStart(true,1);
    for(int i=0;i<controls+skip+recon+int(dropped>=0);++i) {
        const int t=(start+i)%32768; // Independent wire reference.
        if(t==dropped) continue;
        std::array<std::uint8_t,516> packet{};
        packet[2]=std::uint8_t(t); packet[3]=std::uint8_t(t>>8);
        need(source.ingest(0,packet.data(),packet.size(),25000000LL*(i+1))==
             Decision::Accepted,"rollover input");
    }
    need(blocks==400 && (controls || last==(dropped<0 ? 1905 : 1906)),"rollover coverage");
    std::cout<<"PASS start="<<start<<" controls="<<controls<<" skip="<<skip
             <<" dropped="<<dropped<<" ordered="<<faultBlock<<"/"<<blocks<<" last="<<last<<"\n";
}

static void rolloverLog1Reproduction()
{
    rolloverWire(30574,0,100,-1);
    rolloverWire(30574,0,100,0);
}

static void rolloverControlAndMalformedCases()
{
    rolloverWire(32766,3,0,-1);
    rolloverWire(32766,3,0,32767);
    RingTriggerOrder order;
    order.observe(0,32768);
    const auto proof=order.evidence(0,1);
    need(proof.mismatch() && !proof.ordered() && proof.observed==32768,"raw bit 15 lost");
    std::cout<<"PASS malformed observed="<<proof.observed<<" expected="<<proof.expected<<"\n";
}

int main()
{
    rolloverLog1Reproduction();
    rolloverControlAndMalformedCases();
    for (int cards : {1,2}) for (int controls : {0,1,3}) for (bool drop : {false,true})
        for (int skip : {0,6})
            wireAnchor(cards,controls,drop,skip);
    independentDomains();
    allPrefixes();
    directionWarnings();
    for (auto s : {Scenario::Normal, Scenario::CapOnly, Scenario::DropAfter,
                   Scenario::DropBefore, Scenario::Swap, Scenario::BadAngle, Scenario::TailHole})
        for (int odd : {0,1}) for (int direction : {0,1})
            for (int median : {0,1}) for (int block : {2,10})
                replay(s,odd,direction,median,block);
    for (int mask=0;mask<4;++mask) {
        int called=0;
        const int failed=resetFbpPair([&](int w){ called |= 1<<w; return mask&(1<<w); });
        need(called==3 && failed==mask,"both devices must reset");
    }
    need(!evenRingBlock(11) && !evenRingBlock(0) && evenRingBlock(10),"odd block");
    RingTriggerOrder trace;
    trace.observe(0,18);
    trace.observe(0,19);
    need(trace.evidence(0,10).mismatch(),"same-card disagreement");
    for (int cap : {1990,2000,2010}) {
        RingRoundUiState ui;
        ui.beginPreviewRound({1,0});
        need(ui.noteReconProgress({1,0},{0,200,10,false,false,1,0,0,10}),"buffered prefix");
        need(ui.noteReconProgress({1,0},{0,200,10,false,false,2,0,0,20}),"long prefix");
        need(ui.noteReconProgress({1,0},{200,200,10,true,false,200,1000,0,0,false,true,true}),"final receipt");
        need(ui.closePreviewGate({1,0},cap),"gate missing");
        need((ui.snapshot().reconProgressState==RingReconProgressState::Complete)==(cap==2000),"cap check");
        ui.onTimeoutBoundary();
        need(ui.snapshot().reconProgressState!=RingReconProgressState::Complete,"timeout upgraded result");
        ui.beginPreviewRound({1,1});
        need(!ui.noteReconProgress({1,0},{200,200,10,true,true}),"stale result");
    }
    std::cout << "PASS 24 two-round wire replays including overlap losses, independent domains, direction visibility, 112 FBP component replays, cap mismatch, prefix, order, resets and odd block\n";
}
