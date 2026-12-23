# Repository Baseline and Branch Governance

## 2026-12-23 measurement-gated field candidate (local branch only)

Parent: `58652f5db133f71140d15bf28048191733f0e4b1`. Continue the local `codex/fpga-ui-layout-polish-20261221-212645` branch, not `main`. The approved seven-file source/test freeze is `94dda8d6105242aabb14c2ddb2c5732baae0f2d14a220c2443e17c076300ba91` (path: `artifacts/measurement-gate-58652f5d-20261223/FROZEN-FILES.sha256`); accompanying top-level documentation is maintained for this local commit. See the per-candidate build manifest for the exact rebuilt SHA, clean state, file set and run checks. This entry supersedes the earlier candidate’s imaging-checkbox availability, not the acquisition/FBP/FPGA protocols. No remote push or merge to main.

> 2026-12-23 local hardware-test candidate: continue `codex/fpga-ui-layout-polish-20261221-212645` from the hardware-tested parent `f1e7fd01e67ffb6c94ac9960810669c18cba9760`. This work is confined to initial Motor 1 DIR mapping, imaging-toggle access around editor/service completion, and read-only card/round display. Acquisition, firmware, raw file format and reconstruction baselines are unchanged. No push or merge to `main`. Identify the tested child by the rebuilt executable and the workspace's per-commit receipts, not by reusing its parent's package.

> Integration release branch, 2026-12-21 (UTC+8): `release/fpga-integration-v1.0.0` branches from acquisition baseline `fa16bc8fa3b13678a85aadc46e194a0a6befd7f0` (direct descendant of `origin/main` `cb04e9fa15b2dbf36069d8043e79cc0bf749d647`, 0 behind), merges control baseline `PAEIICM v1.1.0` (`ada3c53946ecd8eb5a0540e88b6f78e7a0cccbc9`) at `f65a15c`, and adds integration (`2aee218`), independent-audit remediation (`73d87c4`), and single-source `v1.0.0` versioning (`b75cd204c27450753dbbdf797b9f77bc51e72714`). Verified subtrees preserved unchanged by branch documentation closeout: `MC_410T_MultiCard` = `e25625916dfb608fb604bc1e3a5f0281b62749a7`, `PAEIICM/core` = `90da6f75b26edf4b444dea0010a96de2cc661aa2`, `PAEIICM/firmware_v6_8` = `ddf34fdede7813de9de1aa57b53e39d6eb0616d2`. Published as a standalone integration branch without advancing `origin/main` or rewriting historical refs; branch-specific naming override (`release/fpga-integration-v1.0.0` and `PAimageReceiverDiagnostics_v_1_0_0.exe`) is explicitly recorded per `BUILD_STANDARD.md` §1/§17. See [PROJECT_STATUS.md](PROJECT_STATUS.md) and [HANDOFF.md](HANDOFF.md).

> Local candidate, 2026-12-16 (UTC+8): codex/raw-imaging-independent-20261216 continues from 45013a6ec36abc5657ab43bfc2d7790dc881b42b with be82b62c4c8e8289d39dd4c4d376070b50caddf1 as a field-behavior reference, not a source rollback. Round adoption and output settlement are validated independently of main; no push, merge or hardware acceptance. See [PROJECT_STATUS.md](PROJECT_STATUS.md) and [HANDOFF.md](HANDOFF.md).

> Updated 2026-12-03 (UTC+8). The canonical source/docs and next development baseline are latest origin/main.

> Local raw/imaging split, 2026-12-16 (UTC+8): `codex/raw-measurement-imaging-split-20261216` branches from `7f02b69f313db740fdd891406b1f644af2166cf7`. Only local implementation and testing are authorized; no push, merge, deployment, or canonical branch change. See [PROJECT_STATUS.md](PROJECT_STATUS.md) for independent byte/receipt evidence and unchanged hardware gate.

> Local field-regression candidate, 2026-12-16 (UTC+8): `codex/ring-preview-status-20261214-fix` descends from `b01e6e523d1a331c91313a44ffdfe6d91b7806ac` via `f6e7e15` and `7be62b6dcb7aec369d2bacca8b7b543f9fabd64b`. Source/test tree `MC_410T_MultiCard`: `424f03f490b79cf65c840fdfcb639816790cf38b`. A test-only correction in `3473d12` updates the source/test tree to `bc08e9777caad5a329b5c61cfff9ce5cc8e47eb5` without changing product code. Local review only; no push, merge, canonical branch update, deployment or hardware acceptance. The earlier build's aggregate rejection counters do not identify the particular cause. See [PROJECT_STATUS.md](PROJECT_STATUS.md) for the distinction between field evidence and synthetic reproduction.

> Branch-only note, 2026-12-16 (UTC+8). By explicit request, continue `codex/ring-preview-status-20261214` linearly from `be82b62c4c8e8289d39dd4c4d376070b50caddf1`. This candidate neither updates nor merges `main`. See [PROJECT_STATUS.md](PROJECT_STATUS.md) for the source/test SHA and tree. Hardware acceptance and deployment remain separate gates.

## Canonical integration

### 2026-11-04 lowpass and motor integration

On 2026-11-04 the user confirmed successful hardware testing of the latest local delivery and
preceding work on codex/ring-lowpass-motor-linkage-20261029, and authorized publishing local
progress and fast-forwarding this branch into main.
Previous remote main a8c15cff203da959bd935120605e69dc32ff7145 is an ancestor of accepted source
1fb9478e71c95815671c5e1a2c1b3d6a302746d1 (10 commits ahead before documentation closeout).
Both remote main and the integration branch advance normally to the same documentation-only
descendant. No merge commit, force push, rebase, content replay or existing-history rewrite is used.

The accepted MC_410T_MultiCard tree is f178261cbf95cfdf937af01ee705f26f7c034f5a.
Closeout must preserve that entire production/test subtree. The original lowpass branch
codex/ring-timevar-lowpass-20261016@3340fbff5ed93ff2ba87b496275e663e877fa693 stays unchanged
and is contained by main ancestry. Imported motor commits retain cherry-pick -x provenance.

Historical 2026-10-13 integration was different: bd69785 content was imported as a single-parent
commit onto 6ff0e02 because those refs had diverged. Its old subtree constraint
ff2e987a3f44565496ff57f8467e891ea04757d0 applies only to that historical integration,
not today's source. That content import never made bd69785 itself an ancestor of main.

### 2026-11-07 ring realtime integration

The user confirmed hardware acceptance for the tested scope of `codex/ring-realtime-performance-20261104`.
The accepted build is `4c83ecf7b0dc0e0be8ca901ca952b7521f79393a`; the accepted `MC_410T_MultiCard` tree is
`8da942be1a382bfff8e6b4520424a58b0a461a7c`. The user explicitly authorized updating both the implementation branch and remote `main`.
The previous remote `main`, `6ae7e8940ca7088bb4ea01415da9e303f301a24a`, is an ancestor of the
accepted build. Both refs fast-forward to the same documentation-only descendant without a
merge commit or history rewrite. The accepted production/test tree is preserved.
See [the acceptance receipt](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md). Historical refs and the divergent local `main` stay unchanged.

### 2026-12-03 reliability, operator-log, and frontend-filter integration

On 2026-12-03 the user confirmed that live hardware testing based on `c6f8bc1d7396be0dc5ab9d0f8b92cda9060b7926`
resolved the frontend zero-phase filter distortion issue and observed no issues across the previously
unaccepted features accumulated on `codex/operator-log-raw-sidecar-20261119` (72 linear commits ahead of
previous remote `main` `106fa5dfaa90b199a0f66d50aca3243fd36fe3fc`). The user explicitly authorized
fast-forwarding `c6f8bc1` to remote `main` and updating the top-level project documentation.

The accepted `MC_410T_MultiCard` tree is `d76cbcb42a2ff8e66f4a58a97336f132d273df28`. Previous remote `main`
`106fa5dfaa90b199a0f66d50aca3243fd36fe3fc` is a direct ancestor of `c6f8bc1`. Both `origin/main` and
`origin/codex/operator-log-raw-sidecar-20261119` fast-forward to the same top-level documentation-only
descendant without a merge commit, force push, rebase, or history rewrite. The accepted production/test
subtree is preserved unchanged. Historical remote refs (including superseded review ref
`codex/save-ring-review-20261119@ac33de0`) and the execution workstation's divergent local `main`
(`d3054d51e19570a6ef38774b8a82326738dce53b`) stay unchanged.

### 2026-12-03 window title versioning and dual-wavelength sync zoom integration

Later on 2026-12-03 the user confirmed live hardware testing with `光声内窥实时成像系统-0889454`
(`0889454eb306520508fb74147aa15af76da38426`, 1 linear commit ahead of previous remote `main`
`60ee19fc78570a2f0dda88c60acd63ec5693ef93` on `codex/window-title-and-dual-sync-zoom-20261203`),
confirming that the versioned main window title and dual-wavelength synchronized zoom both worked as expected,
and authorized updating remote `main`.

The accepted `MC_410T_MultiCard` tree is `4e4aa586199b6775a7d31d9adc06c4e7195c4c76`. Previous remote `main`
`60ee19fc78570a2f0dda88c60acd63ec5693ef93` is a direct ancestor of `0889454`. Both `origin/main` and
`origin/codex/window-title-and-dual-sync-zoom-20261203` fast-forward to the same top-level documentation-only
descendant without a merge commit, force push, rebase, or history rewrite. The accepted production/test
subtree is preserved unchanged. Task specification provenance lives on
`origin/codex/task-docs:TASKS/主窗口标题版本化与双波长同步缩放_20261203-014500.md` (`dd758fc`). Historical remote refs
and the execution workstation's divergent local `main` (`d3054d51e19570a6ef38774b8a82326738dce53b`) stay unchanged.

## Current branch roles

| Branch | Role |
|---|---|
| release/fpga-integration-v1.0.0 | Acquisition (`fa16bc8`) + FPGA control (`PAEIICM v1.1.0` `ada3c53`) integration milestone v1.0.0; verified source/BuildIdentity `b75cd204c27450753dbbdf797b9f77bc51e72714` with versioned executable `PAimageReceiverDiagnostics_v_1_0_0.exe` and top-level doc closeout; independent branch (does not advance `origin/main`). See [PROJECT_STATUS.md](PROJECT_STATUS.md). |
| main | Canonical source/docs; hardware-tested baseline covering ring exact FBP, R1–R8 reliability & diagnostic quotas, save/ring review fixes, operator log tiering, sidecar pause, frontend zero-phase filter / head-spike sanitization (`c6f8bc1`), versioned main window title, and dual-wavelength synchronized zoom (`0889454`) |
| codex/ring-preview-status-20261214 | Originally based on `cb6af6a`; actual reconstruction feedback (`7bcab71`) followed by exact FBP per-stream settlement, ordering and save diagnostics (`130d711`), then same-card control anchoring and round status fixes (`bdebb04`) and whole-prefix validation (`70693de`). Not integrated or hardware accepted. See [PROJECT_STATUS.md](PROJECT_STATUS.md). |
| codex/window-title-and-dual-sync-zoom-20261203 | Accepted UI/display integration branch (`0889454`); retained at the 2026-12-03 main closeout revision |
| codex/operator-log-raw-sidecar-20261119 | Historical 2026-12-03 reliability/filter baseline (`60ee19f`); ancestor contained by main |
| codex/save-ring-review-068e424-20261119 | Intermediate review-fix tip `44cc5e6`; ancestor contained by main |
| codex/save-ring-review-followup-20261119 | Intermediate review-fix tip `068e424`; ancestor contained by main |
| codex/r8-export-retention-20261118 | Diagnostic export isolation & LoopLog verification tip `33cebc2`; ancestor contained by main |
| codex/audit-risk-fixes-20261118 | Audit risk fixes tip `00daa35`; ancestor contained by main |
| codex/independent-audit-repair-20261111 | Independent audit R1–R8 repair tip `3a2bb1a`; ancestor contained by main |
| codex/diagnostic-storage-cleanup-20261108 | Diagnostic quota/cleanup & maskOutOfRange removal tip `52bfb2a`; ancestor contained by main |
| codex/save-ring-review-20261119 | Diverged earlier review branch (`ac33de0` from `33cebc2`), superseded by `save-ring-review-followup-20261119`; retained read-only, do not implicitly merge |
| codex/ring-realtime-performance-20261104 | Historical 2026-11-07 ring realtime baseline (`106fa5d`); ancestor contained by main |
| codex/ring-exact-fbp-20261104 | Local exact-FBP phase tip `21d60c0`, contained by the published implementation branch |
| codex/ring-lowpass-motor-linkage-20261029 | Hardware-accepted integration; retained at the main closeout revision |
| codex/ring-timevar-lowpass-20261016 | Original ref retained at 3340fbf; contained by main |
| codex/ring-reconstruction-enhancement-20260926-181824 | Content imported from bd69785; original implementation history retained |
| codex/count-boundary-frontend-only-20260929-024946 | Same tip/source as ring branch; read-only traceability |
| codex/discovery-early-exit-localbind-20260926-123437 | A scope imported through 6744787; B scope disposition remains pending |
| codex/task-docs | Task specifications only; never an implementation baseline |
| codex/ring-zero-phase-pa-inversion-20260919-025754 | Reference-only, no maintenance; Stage B1→B2 starting-point clause superseded |
| codex/das-dual-wavelength-quality-b-tier-20260925 | Retired experiment; no further work or implicit integration |
| Session A/B/C/D, START, PhysicalRound, other backups | Historical provenance; retain remote refs |

The ring-zero-phase Stage A numerical references (formula, time axis, filter ordering/endpoints,
configuration rejection) remain closed references; do not re-derive them. Stage B1 source d8dd3da
is not implicitly imported. The retired B-tier branch's source/tests/docs/conclusions must not be
treated as canonical facts or directly merged into main.

## Accepted provenance and evidence

START-admission 6313540; PhysicalRound 52cf771; Session A eb283f6; B 676df4a;
C accepted code d9daa2d7af6bb8341349e405433824e89e42bcd4;
D traceability 69a7606f95c97c839fd618115f4092a4291d8906.
The old frontend-chain source identity was 491aa34.
The count-boundary implementation is aa9097e, lightweight package build 3c6323d, ring content tip bd69785.

Hardware acceptance remains scoped: A/B/C/D passed the current tested scope; discovery A and
count-boundary passed on 2026-10-01. Legacy bipolar/low-frequency enhancement has since been removed. Layer 2b T_arr remains unmeasured,
and discovery B awaits a decision. Main integration does not create new hardware evidence.
The existing count-boundary .log-to-.txt evidence gap remains separately recorded.
The user confirmed hardware acceptance of the lowpass/FilteredDAS/motor delivery on 2026-11-04;
see PROJECT_STATUS.md and CODEX_REPORTS/main-acceptance-20261104. The user confirmed hardware
acceptance of the ring realtime delivery (`4c83ecf`) on 2026-11-07; see CODEX_REPORTS/ring-realtime-acceptance-20261107.
On 2026-12-03 the user confirmed live hardware testing on `c6f8bc1` resolved the frontend filter head distortion
and showed no issues in the accumulated post-`106fa5d` features within the tested scope, and subsequently confirmed
live hardware testing on `0889454` (`光声内窥实时成像系统-0889454`) for the versioned main window title and
dual-wavelength synchronized zoom. None of these integrations supply a formal Layer 2b `T_arr` measurement or
establish hardware root-cause attribution for extra triggers or the head demodulation spike (`idx=1`).

## Source of truth and development

PROJECT_STATUS.md owns current state; this file owns branch/history governance;
BUILD_STANDARD.md owns toolchain, dependency and delivery rules; HANDOFF and the collaboration
guide are entry points. Specific task requirements override conflicts.

Local main follows origin/main only by fast-forward. New implementation tasks normally branch
from latest origin/main. If refs diverge, inventory and resolve the method explicitly; do not reset,
force-push, or silently replay accepted histories. Keep old histories for provenance.
Local main d3054d51e19570a6ef38774b8a82326738dce53b has one unique documentation/development
configuration commit and is left unchanged. It is not the accepted main baseline. When explicitly authorized, remote main can be fast-forwarded directly from the accepted branch;
do not reset or silently import local main.

## Local cleanup authorized 2026-10-13

The user requested only latest-main source/docs in the active workspace and reviewable disk cleanup.
Before retiring local source copies, prove remote reachability or back up unique source/docs on a
separate archival branch; never silently fold those local experiments into main.
Regenerable build trees/test outputs and remotely backed-up old checkouts may be moved into
_pending_delete/<task>/delete-candidates/ with original paths, byte counts, hashes and recovery refs.
Unique raw data, calibration results, hardware captures and unverified evidence go to a separate
protected-data/ area marked KEEP. Dependencies needed for reproducible builds are also identified
separately. The user alone performs final deletion. Never delete, empty or rewrite old _pending_delete.

Local branch refs may be retired only after remote containment is verified; remote historical branches
are not deleted. Do not recreate the user-deleted codex/local-docs-sync-20260913.
Do not mutate frozen _migration_pack provenance files. Source filenames and Git object identities
must remain recoverable from the recorded refs after a move.

## Task and integration policy

Task documents live on codex/task-docs under TASKS/<简要任务说明>_YYYYMMDD-HHMMSS.md
(TASKS/README.md exempt). Software implementation and task specifications remain separate.
Source review, automated tests, hardware acceptance, and hardware root-cause attribution are distinct.
Future source integration requires an explicit scope and recorded method. The 2026-10-13
single-parent content import resolved that historical divergence; the 2026-11-04 acceptance
instead authorizes the direct fast-forward recorded above.

## Historical branch inventory

The following is the fixed audit BEFORE the historical 2026-10-13 integration. Its ahead/behind counts use main@29bb51e,
not the new main. It is retained as history, not a live capability/merge-status table.

## 2026-10-13 remote branch inventory

Snapshot base: `main@29bb51e15243974a6812fd622e291e91550083f4` (latest remote commit before this documentation update, 2026-10-01 01:35:57 UTC+8). There are **40 branch refs including main**: **19 non-main tips are ancestors of main**, and **20 have diverged from main**. No non-main ref is simply ahead of main. No branch is deleted or rewritten by this audit.

Ahead = commits reachable from the branch but not the snapshot main; behind = commits reachable from the snapshot main but not the branch. Values come from `git rev-list --left-right --count main...branch` (behind, ahead); ancestor status was separately checked with `git merge-base --is-ancestor`. These counts describe ancestry, not how recent or approved the code is. A later docs-only commit increases the behind count for every unchanged non-main branch; it does not add source capabilities.

| Branch | Tip SHA | Latest commit time (UTC+8) | Ahead | Behind | Relation to snapshot main |
|---|---|---|---:|---:|---|
| `backup/cf-dmas-pcf-20260816` | `40760b42fd5494ddd476a2bbc91ce09da4587365` | 2026-09-07 20:36:35 | 1 | 150 | diverged; unique history retained |
| `backup/local-workspace-source-20260913` | `cab86a1933d659f8d3e68ecadaee6d20b472ec80` | 2026-09-13 16:52:16 | 2 | 150 | diverged; unique history retained |
| `backup/main-pre-diagnostics-20260912` | `3c7904da9b9ec2e96aef384081ac04fc88d7fb29` | 2026-09-07 22:55:08 | 0 | 132 | ancestor; fully contained |
| `backup/sysdelay-per-channel-20260817` | `e3c4bd46a47458fa033d946adb401909e946539a` | 2026-09-07 20:36:53 | 1 | 150 | diverged; unique history retained |
| `codex/b-tier-analysis-d1-d7-20260925` | `8c87c3fac2f62573bab636631645c1cea15c6be8` | 2026-09-25 14:07:48 | 3 | 8 | diverged; unique history retained |
| `codex/baseline-role-ack-20260907-132500` | `2873e8156cc4c1663a65c265ead2088c425b0a5b` | 2026-09-07 13:56:07 | 2 | 143 | diverged; unique history retained |
| `codex/count-boundary-frontend-only-20260929-024946` | `bd697851d2a1b6f11c39c06baf7308f1cac372ce` | 2026-09-29 12:08:20 | 17 | 3 | diverged; unique history retained |
| `codex/das-dual-wavelength-quality-b-tier-20260925` | `2573572e83538afb1c51318654f89690ef96f6f4` | 2026-09-25 16:28:16 | 11 | 8 | diverged; unique history retained |
| `codex/diagnostic-log-export-20260907` | `3c88239afaa1ac9993ad1db9eda4cfd61f242747` | 2026-09-07 13:14:25 | 1 | 148 | diverged; unique history retained |
| `codex/diagnostics-enhancement-20260912` | `c24e915ba76aeee186673943b0a474c4f7c8f5e9` | 2026-09-12 17:15:34 | 0 | 92 | ancestor; fully contained |
| `codex/discovery-early-exit-localbind-20260926-123437` | `6bca496efd76e3e0d482fb6d6584260f6dfc160f` | 2026-09-26 12:50:11 | 1 | 3 | diverged; unique history retained |
| `codex/frontend-display-fullres-20260922` | `9938269220fcaf8e81216820f6bb46549ca59888` | 2026-09-22 03:08:13 | 0 | 20 | ancestor; fully contained |
| `codex/frontend-display-naming-20260924` | `491aa34cfa9553954eea949a7703df7194eb7699` | 2026-09-24 18:04:56 | 0 | 9 | ancestor; fully contained |
| `codex/frontend-filter-stage-20260923` | `40102eae6f78f61c4d5ad4e4a32e7ce4c82f90d6` | 2026-09-23 02:44:41 | 0 | 15 | ancestor; fully contained |
| `codex/frontend-preprocessor-stage-20260922` | `25804b4c2ab0de5c9bda6d91e8954970c7235bec` | 2026-09-23 01:05:54 | 0 | 17 | ancestor; fully contained |
| `codex/host-ingress-protection-experiment-20260908` | `4001e3aff938d86d93783c9cfaf8c9791fd80d7a` | 2026-09-08 12:20:59 | 4 | 132 | diverged; unique history retained |
| `codex/integrate-abcd-to-main-20260918-1829` | `36bb556441dedd760ab363f3df4f38872bbfc93f` | 2026-09-18 18:40:37 | 0 | 27 | ancestor; fully contained |
| `codex/local-history-supplement-20260913` | `1d412e9e54fda9b13564716eb9cc1af2165bd517` | 2026-09-13 19:12:39 | 2 | 79 | diverged; unique history retained |
| `codex/local-workspace-delete-rule-20260925-200656` | `31a0cb75d8d6d186b04b1b70a9bdb280a87a2d63` | 2026-09-25 20:10:15 | 0 | 4 | ancestor; fully contained |
| `codex/network-ingress-observability-20260907` | `38b0244e0fb07ff611849bd32cc5c669be363629` | 2026-09-07 23:49:08 | 3 | 132 | diverged; unique history retained |
| `codex/physical-round-blockers-fix-20260916` | `957f7ac83c6d9b39379a844e4496e03e053a1670` | 2026-09-16 12:18:09 | 3 | 150 | diverged; unique history retained |
| `codex/physical-round-normalizer-20260914-043019` | `b4376203e7c9c8b369b6b87551f3718bd1edf424` | 2026-09-16 10:49:46 | 0 | 62 | ancestor; fully contained |
| `codex/physical-round-normalizer-integrated-20260916` | `52cf7713d7e0e935cb14663ec3470f3a25bfeb90` | 2026-09-16 17:30:15 | 0 | 57 | ancestor; fully contained |
| `codex/ring-pipeline-refactor-20260912` | `d861b4e3671293f4eb79a1401b195ec6cdfb3cad` | 2026-09-12 09:56:54 | 6 | 97 | diverged; unique history retained |
| `codex/ring-reconstruction-enhancement-20260926-181824` | `bd697851d2a1b6f11c39c06baf7308f1cac372ce` | 2026-09-29 12:08:20 | 17 | 3 | diverged; unique history retained |
| `codex/ring-zero-phase-pa-inversion-20260919-025754` | `303255076e301a503e7b69c3251d515999687715` | 2026-09-21 01:59:40 | 10 | 24 | diverged; unique history retained |
| `codex/save-gate-bugfix-20260924` | `e21b019ba73c8d62556fccd0b197b456e11f544d` | 2026-09-24 11:23:54 | 0 | 11 | ancestor; fully contained |
| `codex/session-a-round-policy-core-20260917-114452` | `eb283f64574d9043f4d4823338c31767c3b811fe` | 2026-09-17 14:56:24 | 0 | 54 | ancestor; fully contained |
| `codex/session-b-ui-observability-20260917` | `676df4a946fed56b903474354984bff44ab50875` | 2026-09-17 21:33:00 | 0 | 47 | ancestor; fully contained |
| `codex/session-c-timeout-variable-round-20260917-214638` | `d9daa2d7af6bb8341349e405433824e89e42bcd4` | 2026-09-17 23:52:45 | 0 | 45 | ancestor; fully contained |
| `codex/session-d-integration-validation-20260918-000458` | `69a7606f95c97c839fd618115f4092a4291d8906` | 2026-09-18 01:08:19 | 0 | 44 | ancestor; fully contained |
| `codex/ssh-unattended-test` | `7e53d33bb50e160862eac91e08a45799f7c33d6d` | 2026-09-07 02:46:29 | 1 | 149 | diverged; unique history retained |
| `codex/start-admission-fence-fix-20260913-003112` | `6313540f72544c0f68820c4815903abaa0b8c1e1` | 2026-09-13 10:59:53 | 0 | 84 | ancestor; fully contained |
| `codex/start-race-validation-20260912-205615` | `8431476d7ff120d774d7f6161b898f76d17b8c67` | 2026-09-12 23:34:26 | 4 | 90 | diverged; unique history retained |
| `codex/startup-ingress-diagnostics-20260911` | `c24e915ba76aeee186673943b0a474c4f7c8f5e9` | 2026-09-12 17:15:34 | 0 | 92 | ancestor; fully contained |
| `codex/task-docs` | `2b40dcb922506737e77c063e481bf1908eb7dea8` | 2026-09-30 00:56:38 | 56 | 143 | diverged; unique history retained |
| `docs/readme-main-architecture-20260912` | `f326056ee99e5f9c135635d7e97fe2027ee50fbc` | 2026-09-12 20:55:57 | 0 | 90 | ancestor; fully contained |
| `main` | `29bb51e15243974a6812fd622e291e91550083f4` | 2026-10-01 01:35:57 | 0 | 0 | canonical snapshot |
| `master` | `219188a914f892d67314094b43998a89ca860993` | 2026-09-07 20:36:04 | 1 | 150 | diverged; unique history retained |
| `safety/pre-shm-observability-20260907-155459` | `7dd7a4d443c0f5f73fd5873a68570c221c5e1f79` | 2026-09-07 11:52:03 | 0 | 143 | ancestor; fully contained |

The ring-enhancement and count-boundary refs both point to `bd697851d2a1b6f11c39c06baf7308f1cac372ce`: their trees and histories are identical. They share merge-base `c95917f` with main, have 17 unique commits, and lack the three main-only documentation commits `647b4ca`, `e185b1d`, and `29bb51e`. The count-boundary consolidation was a fast-forward **into the ring branch**, never into main. Discovery tip `6bca496` has the same merge-base with main and has one unique commit; A scope was transplanted into the ring branch at `6744787`, so partial code reuse does not make the discovery tip an ancestor of main.

Direct `git merge --ff-only` of either work branch into current main is therefore impossible. The earlier fast-forward-only integration instruction was a precondition, not evidence that main can advance to those tips today. A future integration decision must explicitly reconcile the documentation and implementation histories while preserving their provenance; do not reset/rebase/force-push main or silently bypass the merge policy. This audit performs no implementation merge.

`codex/task-docs@2b40dcb` has 56 unique commits and latest dispatch dated 2026-09-30 (postFilter harness). This is a specification update, not a production implementation or hardware-acceptance result. The reference-only and retired experimental branch roles above remain in force; their unique commit counts do not promote their content to canonical status.
