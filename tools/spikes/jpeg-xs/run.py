"""Collect paired loopback trials from the Windows JPEG XS/PyroWave probe."""

import argparse
import csv
import io
import math
import re
import statistics
import subprocess
from pathlib import Path


def verify(rows, frames, slots):
    for row in rows:
        assert float(row["first_picture_send_ms"]) > 0
        assert float(row["complete_input_ms"]) <= float(row["decoded_ms"])
    for trial in (1, 2):
        for mode in ("pyro-gpu", "xs-hold", "xs-stream"):
            for schedule in ("unpaced", "120hz"):
                group = [r for r in rows if (r["trial"], r["mode"], r["schedule"]) == (trial, mode, schedule)]
                offered = [int(r["source_slot"]) for r in group]
                assert offered and offered == sorted(set(offered))
                if schedule == "unpaced":
                    assert offered == list(range(frames))
                else:
                    assert offered[-1] < slots
                    assert all(float(r["source_to_decode_ms"]) >= float(r["decoded_ms"]) for r in group)
    for schedule in ("unpaced", "120hz"):
        seen = {}
        for row in rows:
            if row["schedule"] == schedule and row["mode"].startswith("xs-"):
                phase = int(row["source_slot"]) % 4
                signature = tuple(row[key] for key in ("codec_bytes", "datagrams", "luma_hash"))
                assert seen.setdefault(phase, signature) == signature, "JPEG XS A/B decoded pixels or size differ"


def summarize(rows, slots):
    for mode in ("pyro-gpu", "xs-hold", "xs-stream"):
        samples = [r for r in rows if r["mode"] == mode and r["schedule"] == "unpaced"]
        print(mode, "unpaced n =", len(samples))
        for key in ("first_picture_send_ms", "complete_input_ms", "decoded_ms", "codec_bytes", "datagrams", "luma_psnr_db"):
            values = sorted(float(r[key]) for r in samples)
            print(f"  {key:22} median {statistics.median(values):.3f}  p95 {values[math.ceil(0.95 * len(values)) - 1]:.3f}")
        paced = [r for r in rows if r["mode"] == mode and r["schedule"] == "120hz"]
        on_time = sum(float(r["source_to_decode_ms"]) <= 1000 / 120 for r in paced)
        print(f"  120 Hz: decoded {len(paced)}/{2 * slots}, within one period {on_time}/{2 * slots}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--frames", type=int, default=64)
    parser.add_argument("--slots", type=int, default=240)
    parser.add_argument("--pyrowave", action="store_true", help="compare whole and progressive GPU submission")
    args = parser.parse_args()
    if args.pyrowave:
        run_pyrowave(args.probe.resolve(), args.output, args.frames, args.slots)
        return
    modes = ("pyro-gpu", "xs-hold", "xs-stream")
    rows = []
    for schedule in ("unpaced", "120hz"):
        for trial, order in enumerate((modes, reversed(modes)), start=1):
            for mode in order:
                options = [str(args.slots), "paced"] if schedule == "120hz" else [str(args.frames)]
                output = subprocess.check_output([str(args.probe.resolve()), mode, *options], text=True)
                data = list(csv.DictReader(io.StringIO(output)))
                if not data or any(r["mode"] != mode for r in data):
                    raise ValueError(f"unexpected output from {mode}")
                rows.extend(dict(trial=trial, schedule=schedule, **r) for r in data)
    verify(rows, args.frames, args.slots)
    with args.output.open("w", newline="", encoding="utf-8") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    summarize(rows, args.slots)


def run_pyrowave(probe, destination, frames, slots):
    rows = []
    for schedule, options in (("unpaced", [str(frames)]), ("120hz", [str(slots), "paced"])):
        signatures = {}
        for trial, mode in enumerate(("pyro-whole", "pyro-progressive", "pyro-progressive", "pyro-whole"), 1):
            run = subprocess.run([str(probe), mode, *options], capture_output=True, text=True, check=True)
            samples = list(csv.DictReader(io.StringIO(run.stdout)))
            if not samples or (schedule == "unpaced" and len(samples) != frames):
                raise ValueError(f"incomplete {mode} trial")
            if mode == "pyro-progressive":
                fence = re.search(r"before release fence: (\d+)/(\d+)", run.stderr)
                if not fence or int(fence[2]) != len(samples):
                    raise ValueError("missing completion fence observations")
                print(f"{schedule} trial {trial}: {fence[0]}")
            for row in samples:
                phase = int(row["source_slot"]) % 4
                signature = (row["codec_bytes"], row["luma_hash"])
                if signatures.setdefault(phase, signature) != signature:
                    raise ValueError(f"decoded pixels or encoded size changed at phase {phase}")
                rows.append(dict(trial=trial, schedule=schedule, **row))
    with destination.open("w", newline="", encoding="utf-8") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    for mode in ("pyro-whole", "pyro-progressive"):
        for key in ("first_picture_send_ms", "complete_input_ms", "decoded_ms"):
            times = sorted(float(r[key]) for r in rows if r["mode"] == mode and r["schedule"] == "unpaced")
            print(f"{mode} {key}: p50 {statistics.median(times):.3f}, p95 {times[math.ceil(.95 * len(times)) - 1]:.3f}")
        paced = [r for r in rows if r["mode"] == mode and r["schedule"] == "120hz"]
        on_time = sum(float(r["source_to_decode_ms"]) <= 1000 / 120 for r in paced)
        print(f"{mode} 120 Hz: decoded {len(paced)}/{2 * slots}, within one period {on_time}/{2 * slots}")


if __name__ == "__main__":
    main()
