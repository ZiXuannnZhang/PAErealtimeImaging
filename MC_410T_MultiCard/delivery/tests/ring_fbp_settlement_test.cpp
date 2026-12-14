#include "PaimageAcquisition/PhysicalRoundNormalizer.h"
#include "RingBlockAssembler.h"
#include "RingFbpStream.h"
#include "RingRoundUiState.h"
#include <array>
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
    // Include a 16-bit wrap within the round.
    constexpr unsigned start = 65000;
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
        const auto seq = std::uint16_t(start+actual);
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

int main()
{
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
    need(trace.evidence(0,10).mismatch(),"cross-card disagreement");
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
    std::cout << "PASS 112 FBP component replays, cap mismatch, prefix, order, resets and odd block\n";
}
