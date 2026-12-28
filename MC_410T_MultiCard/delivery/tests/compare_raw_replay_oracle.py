"""Compare two independently validated MainWindow raw-session replay outputs."""
import argparse
import hashlib
import json
from pathlib import Path


def load(path):
    report = json.loads((path / "oracle.json").read_text(encoding="utf-8"))
    lanes = {}
    for lane in report["files"]:
        suffix = "AB"[lane["lane"]]
        name = f"Card{lane['card'] + 1}_Ch{suffix}_oracle_{lane['fileSequence']:03d}.dat"
        binary = (path / lane["dir"] / name).read_bytes()
        if hashlib.sha256(binary).hexdigest() != lane["sha256"]:
            raise AssertionError(f"{path / lane['dir'] / name}: bytes changed after the fixture")
        key = (lane["sessionOrder"], lane["round"], lane["card"], lane["lane"])
        if key in lanes:
            raise AssertionError(f"duplicate audit key {key}")
        lanes[key] = (lane, binary)
    return report, lanes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--allow-baseline-stale-stop-timeout", action="store_true")
    args = parser.parse_args()
    baseline, actual_b = load(args.baseline)
    candidate, actual_c = load(args.candidate)
    for key in ("controlSlots", "logicalPreset", "cards", "timeoutOnly"):
        if baseline[key] != candidate[key]:
            raise AssertionError(f"different replay plan: {key}")
    if actual_b.keys() != actual_c.keys():
        raise AssertionError("different session/round/card/lane identities")
    for new in candidate["stops"]:
        if int(new["timeoutDelta"]) or new["beforeRound"] != new["afterRound"]:
            raise AssertionError(f"candidate manufactured a post-STOP idle round: {new}")
    old_edges = [int(stop["timeoutDelta"]) for stop in baseline["stops"]]
    if any(old_edges) and not args.allow_baseline_stale_stop_timeout:
        raise AssertionError("baseline created post-STOP Timeout; not permitted in this comparison")
    if len(old_edges) != len(candidate["stops"]) or any(n not in (0, 1) for n in old_edges):
        raise AssertionError("unexpected STOP history")
    for key in actual_b:
        old, old_bytes = actual_b[key]
        new, new_bytes = actual_c[key]
        if old_bytes != new_bytes:
            raise AssertionError(f"A/B byte differential for {key}")
        if old != new:
            remaining = {x for x in old if old[x] != new[x]}
            # START binds the existing reservation; only the old phantom
            # Timeout had advanced it to a different directory.
            if not (remaining == {"dir", "fileSequence"} and key[0] == 1 and old_edges[0] == 1
                    and int(old["dir"]) == int(new["dir"]) + 1
                    and old["fileSequence"] == 0 and new["fileSequence"] == 1):
                raise AssertionError(f"unexpected raw metadata differential for {key}: {remaining}")
    print(f"PASS {len(actual_b)} exact A/B files; baseline STOP extra Timeout edges={old_edges}")


if __name__ == "__main__":
    main()
