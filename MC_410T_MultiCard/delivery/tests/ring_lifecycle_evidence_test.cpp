#include "RingFbpHandshake.h"
#include "RingVideoDeadline.h"
#include "PaimageAcquisition/RawSaveAudit.h"
#include <iostream>
#include <stdexcept>

namespace {
void check(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}
void handshake() {
    RingFbpHandshake state;
    for (std::uint64_t i=1;i<=1000;++i) {
        state.arm(i,i+100);
        check(!state.started(i,i+100),"premature START");
        check(!state.configure(i-1,i+100) && !state.configure(i,i+101),"stale configuration");
        check(state.configure(i,i+100) && !state.configure(i,i+100),"configuration idempotence");
        check(!state.started(i-1,i+100) && !state.started(i,i+99),"stale START");
        check(state.started(i,i+100) && !state.started(i,i+100),"START exactly once");
        check(state.matches(i,i+100) && !state.matches(i-1,i+100),"fault provenance");
        state.clear();
        check(!state.matches(i,i+100) && !state.started(i,i+100),"late event after teardown");
    }
}
void video() {
    using namespace std::chrono_literals;
    using D=RingVideoDeadline;
    const auto t=D::Clock::now();
    D closing{t,t};
    closing.close(t+2s);
    closing.close(t+3s);
    check(closing.accept(t+3999ms) && !closing.accept(t+4s),"terminal grace cannot be prolonged");
    check(closing.cutoff(t+4s)==t+2s,"grace cannot add fabricated capture duration");
    D stall{t,t};
    check(!stall.accept(t+8s),"no further round or source signal");
    D running{t,t};
    for (int s=1;s<900;++s) check(running.accept(t+std::chrono::seconds(s)),"early cap");
    check(!running.accept(t+15min),"endless round must settle");
}
void raw() {
    paimage::RawSaveTotals clean;
    clean.expected=clean.admitted=clean.confirmed=17;
    clean.excluded=2; clean.controls=3;
    check(clean.covered(),"policy exclusions are not write failures");
    auto subset=clean; subset.partial=true; subset.expected=100;
    check(!subset.covered() && !subset.gap(),"intentional late enable");
    auto slice=clean; ++slice.fragments;
    check(!slice.covered() && !slice.gap(),"fragment not whole");
    auto scope=std::make_shared<paimage::RawSaveScope>();
    int warnings=0,received=0;
    scope->sink=[&](const paimage::RawSaveReceipt& r) {
        if (std::string(r.event)=="round") ++received;
        else ++warnings;
    };
    paimage::RawSaveAudit first,second;
    first.scope=second.scope=scope;
    first.totals=second.totals=clean;
    first.round={1,1}; second.round={1,2};
    first.warn("queue_full"); first.totals.queueFull=1;
    first.settle(); second.settle();
    check(warnings==1 && received==2 && scope->completed.gap(),"lost sticky warning");
    scope->completed={}; first.totals=clean;
    --first.totals.confirmed; ++second.totals.confirmed;
    first.settle(); second.settle();
    check(!scope->completed.covered(),"cross-round cancellation");
}
}
int main() {
    try { handshake(); video(); raw(); }
    catch(const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
    std::cout<<"PASS acquisition receipts, video deadlines, FBP START provenance\n";
}
