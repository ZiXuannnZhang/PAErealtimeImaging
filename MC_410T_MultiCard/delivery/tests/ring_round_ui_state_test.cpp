// T6/T7/T8 — Physical-round UI state seam tests.
//
// Covers the extracted paimage::RingRoundUiState used by MainWindow for the
// unified physical-round business boundary:
//   T6  TimeoutBoundary resets per-round UI counters (frame/block)
//   T7  CountBoundary keeps the final-frame-driven reset (late old-round final
//       frame is still admitted and counted, then the frame counter resets)
//   T8  Stale pre-boundary reconstruction snapshots are rejected after a
//       TimeoutBoundary reset (no counter advance, no image pollution)
// plus the reset lifecycle (imaging start / assembler reconfigure).

#include "RingRoundUiState.h"
#include "RingRoundDirection.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++g_failures;
    }
}

} // namespace

int main()
{
    using paimage::RingRoundUiState;
    {
        paimage::RingRoundDirection bindings;
        bindings.prepareWindow({6,8,1});
        bindings.bind({1,0});
        bindings.prepareWindow({2,12,2});
        bindings.request(0);
        const auto next=bindings.bind({1,1}).window;
        const auto old=bindings.find({1,0})->window;
        check(old.revision==1 && next.revision==2 && old.previewCap(14)==8 &&
              next.previewCap(14)==12, "same P, frozen S/R per round and revision");
        for (auto threshold : {0,8,13,14,15}) {
            RingRoundUiState ui;
            ui.beginPreviewRound({1,0});
            check(ui.closePreviewGate({1,0},old.previewCap(threshold)), "gate closed");
            ui.noteReconProgress({1,0},{2,2,4,true,false});
            check((ui.snapshot().reconProgressState==paimage::RingReconProgressState::Complete)==
                  (threshold==14), "contradictory raw cap cannot confirm coverage");
            ui.onTimeoutBoundary();
            if (threshold!=14) check(ui.snapshot().reconProgressState==
                paimage::RingReconProgressState::Unconfirmed, "timeout cannot erase contradictory cap");
        }
    }

    // ── T6: TimeoutBoundary resets per-round UI counters ────────────────
    {
        RingRoundUiState ui;
        for (int i = 0; i < 3; ++i) {
            ui.recordSubmitIndex(static_cast<std::uint64_t>(i + 1));
            ui.onBlock();
        }
        for (int i = 0; i < 5; ++i) ui.onFrame();
        check(ui.frameCount() == 5, "T6 pre-timeout frame count");
        check(ui.blockCount() == 3, "T6 pre-timeout block count");

        ui.onTimeoutBoundary();
        check(ui.frameCount() == 0, "T6 timeout: frame count reset");
        check(ui.blockCount() == 0, "T6 timeout: block count reset");
        check(ui.snapshot().epoch == 1, "T6 timeout: epoch advanced");

        // New round counts from zero again.
        ui.onFrame();
        ui.recordSubmitIndex(4);
        ui.onBlock();
        check(ui.frameCount() == 1, "T6 new round frame count starts at 1");
        check(ui.blockCount() == 1, "T6 new round block count starts at 1");
    }

    // ── T7: CountBoundary keeps final-frame-driven reset ────────────────
    {
        RingRoundUiState ui;
        const int bpf = 5;
        // Round 0: 5 blocks submitted; the CountBoundary event fires when the
        // 5th logical identity is classified, BEFORE its reconstruction
        // snapshot returns.
        for (int s = 1; s <= 5; ++s) {
            ui.recordSubmitIndex(static_cast<std::uint64_t>(s));
            ui.onBlock();
        }
        ui.onCountBoundary();
        check(ui.frameCount() == 0, "T7 count boundary: no immediate reset side effect");

        // The late old-round final frame is admitted (no stale cutoff on the
        // count path), counted, and drives the frame-end reset itself.
        bool frameEnd = false;
        for (int s = 1; s <= 5; ++s) {
            check(ui.admitSnapshot(s), "T7 admit in-round snapshot");
            ui.onFrame();
            frameEnd = ui.noteSnapshot(s % bpf == 0);
            if (s < 5)
                check(!frameEnd, "T7 mid-round snapshot is not a frame end");
        }
        check(frameEnd, "T7 5th admitted snapshot completes the frame");
        check(ui.frameCount() == 5, "T7 final frame counted before reset");
        ui.resetFrameCount();
        check(ui.frameCount() == 0, "T7 frame counter reset at round end");

        // The fixture marks the last source block of each five-block round.
        // Production never derives this marker from admitted snapshot counts.
        for (int s = 6; s <= 10; ++s) {
            ui.recordSubmitIndex(static_cast<std::uint64_t>(s));
            ui.onBlock();
            ui.onFrame();
            frameEnd = ui.noteSnapshot(s % bpf == 0);
        }
        check(frameEnd, "T7 next frame end at the 10th admitted snapshot");
        check(ui.snapshot().blockCount == 10, "T7 block counter accumulates across count boundary");
    }

    // ── T8: stale pre-boundary reconstruction snapshots rejected ────────
    {
        RingRoundUiState ui;
        // Partial round: 2 blocks submitted, no completed frame (bpf=5).
        ui.recordSubmitIndex(1);    // producer identity 1
        ui.recordSubmitIndex(2);    // producer identity 2
        ui.onBlock();
        ui.onBlock();

        // TimeoutBoundary: UI counters reset immediately; stale cutoff armed
        // after ring_reset was handed to ImagingSvc.
        ui.onTimeoutBoundary();
        ui.armStaleCutoff(2);
        check(ui.frameCount() == 0, "T8 timeout: counters reset");
        check(ui.blockCount() == 0, "T8 timeout: block counter reset");

        // Stale snapshots produced from pre-reset blocks must be rejected.
        check(!ui.admitSnapshot(2), "T8 stale snapshot (submit_index=2) rejected");
        check(!ui.admitSnapshot(1), "T8 stale snapshot (submit_index=1) rejected");
        ui.noteStaleSnapshot();
        ui.noteStaleSnapshot();
        check(ui.staleSnapshotsDropped() == 2, "T8 stale drop counter");

        // New round blocks continue the producer submit_index (shm frame_seq
        // is not the admission identity and is not reset by ring_reset).
        for (int s = 3; s <= 7; ++s) {
            ui.recordSubmitIndex(static_cast<std::uint64_t>(s));
            ui.onBlock();
            check(ui.admitSnapshot(s), "T8 new-round snapshot admitted");
        }
        // Frame completes at the 5th admitted snapshot of the new round.
        bool end = false;
        for (int i = 0; i < 5; ++i) {
            ui.onFrame();
            end = ui.noteSnapshot(i == 4);
        }
        check(end, "T8 new round frame completes at 5 admitted snapshots");
        ui.resetFrameCount();
        check(ui.frameCount() == 0, "T8 new round frame counter reset at frame end");
        check(ui.snapshot().blockCount == 5, "T8 new round block count excludes stale round");
    }

    // ── Lifecycle reset (imaging start / assembler reconfigure) ─────────
    {
        RingRoundUiState ui;
        ui.recordSubmitIndex(1);
        ui.onBlock();
        ui.onFrame();
        ui.onTimeoutBoundary();
        ui.armStaleCutoff(1);
        ui.reset();
        const auto s = ui.snapshot();
        check(s.frameCount == 0 && s.blockCount == 0, "lifecycle: counters cleared");
        check(s.submissionsTotal == 0, "lifecycle: submission space cleared");
        check(s.epoch == 0 && s.staleSnapshotsDropped == 0, "lifecycle: epoch/drops cleared");
        check(ui.admitSnapshot(1), "lifecycle: stale cutoff disarmed after reset");
    }

    // ── B1..B6: producer submit_index identity domain -----------------
    {
        RingRoundUiState ui;
        ui.recordSubmitIndex(7);
        ui.onBlock();
        ui.onTimeoutBoundary();
        ui.armStaleCutoff(7);

        // B1: a failed local submit reserves no snapshot identity; it cannot
        // make the legal next identity stale.
        check(!ui.admitSnapshot(7), "B1 old producer identity rejected");
        check(ui.admitSnapshot(8), "B1 next legal producer identity admitted");

        // B2: a dontwait send gap (8 is absent; 9 is the next real identity)
        // is harmless because the cutoff remains in submit_index space.
        ui.armStaleCutoff(9);
        check(ui.admitSnapshot(10), "B2 submit_index gap does not drop new snapshot");

        const auto before = ui.snapshot();
        // B3: delayed old snapshots do not change any frame/block state.
        check(!ui.admitSnapshot(1), "B3 delayed old snapshot rejected");
        check(!ui.admitSnapshot(9), "B3 second delayed old snapshot rejected");
        ui.noteStaleSnapshot();
        ui.noteStaleSnapshot();
        const auto after = ui.snapshot();
        check(after.frameCount == before.frameCount &&
              after.blockCount == before.blockCount &&
              after.snapshotsThisRound == before.snapshotsThisRound,
              "B3 stale snapshots do not advance counters");

        // B4/B5: immediate new snapshots and a mixed old/new sequence are
        // admitted solely by the producer identity.
        check(ui.admitSnapshot(11), "B4 immediate new snapshot admitted");
        check(!ui.admitSnapshot(2), "B5 another old snapshot rejected");
        check(ui.admitSnapshot(12), "B5 new snapshot after old arrivals admitted");

        // B6: service/session lifecycle reset clears the old cutoff.
        ui.reset();
        check(ui.admitSnapshot(1), "B6 lifecycle reset accepts new identity 1");
    }

    // ── B7: CountBoundary remains final-frame driven ------------------
    {
        RingRoundUiState ui;
        for (std::uint64_t index = 1; index <= 2; ++index) {
            ui.recordSubmitIndex(index);
            ui.onBlock();
            ui.onFrame();
            ui.noteSnapshot(false);
        }
        const auto before = ui.snapshot();
        ui.onCountBoundary();
        const auto after = ui.snapshot();
        check(after.frameCount == before.frameCount &&
              after.blockCount == before.blockCount,
              "B7 CountBoundary does not reset before final frame");
        check(after.epoch == 0, "B7 CountBoundary does not advance timeout epoch");
    }

    // Ordinary previews are cumulative: 200 assembled blocks and 140
    // presentations are separate facts, neither is a completion marker.
    {
        RingRoundUiState ui;
        const paimage::RoundIdentity first{7, 0}, next{7, 1};
        ui.beginPreviewRound(first);
        for (int i = 0; i < 200; ++i) ui.onBlock();
        for (int i = 0; i < 139; ++i) {
            ui.onFrame();
            check(!ui.noteSnapshot(false), "ordinary preview isn't a true terminal");
        }
        ui.reset(true); // one-shot imaging-start UI reset after real round admission
        for (int i = 0; i < 200; ++i) ui.onBlock();
        for (int i = 0; i < 139; ++i) ui.onFrame();
        check(ui.closePreviewGate(first, 2000), "first matching gate after same-session startup reset");
        ui.onFrame(); // delayed snapshot for the frozen round still presents
        ui.noteSnapshot(false);
        const auto frozen = ui.snapshot();
        check(frozen.previewGateClosed && frozen.frameCount == 140 &&
              frozen.blockCount == 200 && frozen.frameEndEvents == 0,
              "frozen preview count remains distinct from block and terminal counts");
        ui.reset(true);
        ui.beginPreviewRound(first);
        check(ui.snapshot().previewGateClosed, "repeated round does not reopen the gate");
        check(!ui.closePreviewGate(first, 2000), "duplicate gate notification ignored");
        ui.onTimeoutBoundary();
        ui.beginPreviewRound(next);
        check(!ui.closePreviewGate(first, 2000) && !ui.snapshot().previewGateClosed,
              "new round rejects stale gate notification");
        check(ui.noteSnapshot(true), "true terminal remains distinct");
        check(ui.closePreviewGate(next, 2000), "new round has independent gate");
        ui.clearPreviewRound();
        check(!ui.snapshot().previewGateClosed && !ui.closePreviewGate(next, 2000),
              "stopped UI rejects delayed gate notification");
    }

    using State = paimage::RingReconProgressState;
    {
        RingRoundUiState ui;
        const paimage::RoundIdentity r{42, 8}, next{42, 9};
        ui.beginPreviewRound(r);
        for (int i = 0; i < 140; ++i) ui.onFrame();
        check(ui.noteReconProgress(r, {197, 200, 10, true, false}), "progress arrives without preview");
        check(ui.snapshot().reconProgressState == State::Accumulating, "before gate accumulating");
        check(ui.closePreviewGate(r, 2000), "cap closes for this physical round");
        check(ui.snapshot().reconProgressState == State::Draining, "cap does not mean short");
        check(ui.noteReconProgress(r, {200, 200, 10, true, false}), "drain can settle full coverage");
        check(ui.snapshot().reconProgressState == State::Complete && ui.frameCount() == 140,
              "200/200 coverage independent of 140 previews");
        ui.beginPreviewRound(next);
        check(!ui.noteReconProgress(r, {199, 200, 10, false, true}), "old round settlement rejected");
        check(ui.noteReconProgress(next, {199, 200, 10, false, true}), "actual end can settle short");
        check(ui.snapshot().reconProgressState == State::Incomplete, "confirmed missing");
        check(!ui.noteReconProgress(next, {200, 200, 10, true, false}), "no reopening settled round");
        ui.beginPreviewRound({42, 10});
        ui.noteReconProgress({42, 10}, {199, 200, 10, false, false});
        ui.closePreviewGate({42, 10}, 2000);
        ui.onTimeoutBoundary();
        ui.beginPreviewRound({42, 11});
        check(ui.snapshot().reconProgressState == State::Unconfirmed, "timeout is not proof of missing");
        check(paimage::ringReconProgressState({200, 200, 10, true, false}, 0) == State::Complete,
              "all exact physical blocks prove software coverage without an extra trigger");
        check(paimage::ringReconProgressState({200, 200, 10, false, true}, 2000) == State::Unconfirmed,
              "geometry mismatch never certifies completeness");
        check(paimage::ringReconProgressState({200, 200, 10, true, false}, 1990) == State::Draining,
              "mismatched physical cap cannot certify completeness");
    }

    {
        const int enabled[8] = {0,1,0,1,0,0,0,0};
        unsigned char channels[20] = {};
        float angles[20] = {};
        for (const int direction : {0,1}) for (const bool oddFirst : {false,true}) {
            for (const std::uint64_t ordinal : {0u, 50u, 199u}) {
                for (int i = 0; i < 20; ++i) {
                    const auto g = ordinal * 10 + i / 2;
                    const auto k = g / 2 + (((g % 2 == 0) == oddFirst) ? 0 : 1);
                    channels[i] = i % 2 ? 3 : 1;
                    angles[i] = float(180.0 + (direction ? 1.0 : -1.0) *
                        ((i % 2) * 180.0 + double(k) * 0.18));
                }
                auto matches = [&](std::uint64_t idx) {
                    return paimage::matchesRingBlockGeometry(angles, channels, 20, enabled, 2, 10,
                                                             1000, oddFirst, direction, 180.0, idx);
                };
                check(matches(ordinal), "absolute geometry for both directions and wavelength parities");
                check(!matches(ordinal ? ordinal - 1 : 1), "compacted or missing physical ordinal rejected");
            }
        }
    }

    if (g_failures == 0) {
        std::cout << "ring_round_ui_state_test: ALL PASS\n";
        return 0;
    }
    std::cout << "ring_round_ui_state_test: " << g_failures << " FAILURE(S)\n";
    return 1;
}
