#!/usr/bin/env python3
"""Export CCFB observation snapshots from one Sunshine process run as CSV.

Cohorts overlap between samples: rows are observations, never cumulative totals.
sample_gap_ms is the interval since that session's previous exported snapshot,
not a feedback outage. Rates describe submitted/confirmed traffic, not capacity.
"""

import argparse
import csv
import math
import re
import sys

COHORT = ("retained", "sent", "covered", "received", "CE", "timed", "submitted_kbps", "confirmed_kbps")
SUMMARY = ("newest_covered_submit_age_ms", "relative_delay_change_available", "relative_delay_change_ms")
FIELDS = ["session", "sample_ms", "sample_gap_ms"] + [
    f"{part}_{field}" for part in ("earlier", "recent")
    for field in (*COHORT, "unknown", "provisional_missing")
] + list(SUMMARY)


def parse_observations(lines, session=None, diagnostics=None):
    """Reject contradictory records; skip incomplete snapshots with a warning."""
    diagnostics = sys.stderr if diagnostics is None else diagnostics
    samples, latest, incomplete = {}, {}, set()
    for number, line in enumerate(lines, 1):
        if samples and "Sunshine version:" in line:
            raise ValueError(f"line {number}: process restart; split the log into separate runs")
        match = re.search(r"\bRFC 8888 session=(\S+)\s+(.*)", line)
        if not match or (session is not None and match[1] != session):
            continue
        values = dict(re.findall(r"(\w+)=(\S+)", match[2]))
        if not ({"cohort", *SUMMARY} & values.keys()):
            continue  # Existing cumulative and frame-span debug messages.
        if "sample_ms" not in values:
            raise ValueError(f"line {number}: old observation format lacks sample_ms; use a newer host")
        sample_ms = int(values["sample_ms"])
        if sample_ms < 0 or sample_ms < latest.get(match[1], -1):
            raise ValueError(f"line {number}: sample clock moved backwards; split restarted or unordered logs")
        latest[match[1]] = sample_ms
        key = (match[1], sample_ms)
        part = values.get("cohort", "summary")
        if part not in ("earlier", "recent", "summary"):
            raise ValueError(f"line {number}: unknown cohort {part!r}")
        parts = samples.setdefault(key, {})
        if part in parts and parts[part] != values:
            raise ValueError(f"line {number}: conflicting {part} data for session={key[0]} sample_ms={key[1]}")
        parts[part] = values
        missing = set(SUMMARY if part == "summary" else COHORT) - values.keys()
        if missing:
            incomplete.add(key)
            print(f"line {number}: missing {', '.join(sorted(missing))}", file=diagnostics)

    rows, previous = [], {}
    for (sid, sample_ms), parts in samples.items():
        context = f"session={sid} sample_ms={sample_ms}"
        if (sid, sample_ms) in incomplete or set(parts) != {"earlier", "recent", "summary"}:
            print(f"Skipping incomplete snapshot {context}", file=diagnostics)
            continue
        row = {"session": sid, "sample_ms": sample_ms,
               "sample_gap_ms": sample_ms - previous[sid] if sid in previous else ""}

        def numeric(values, field, integer=False):
            try:
                value = (int if integer else float)(values[field])
                if not math.isfinite(value):
                    raise ValueError("non-finite value")
                return value
            except (ValueError, OverflowError) as error:
                raise ValueError(f"{context}: invalid {field}={values[field]!r}") from error

        for part in ("earlier", "recent"):
            cohort = {field: numeric(parts[part], field, index < 6) for index, field in enumerate(COHORT)}
            if (cohort["retained"] not in (0, 1) or
                    not 0 <= cohort["received"] <= cohort["covered"] <= cohort["sent"] or
                    not 0 <= cohort["CE"] <= cohort["received"] or
                    not 0 <= cohort["timed"] <= cohort["received"]):
                raise ValueError(f"{context}: contradictory {part} counters")
            submitted, confirmed = cohort["submitted_kbps"], cohort["confirmed_kbps"]
            if ((cohort["retained"] and not 0 <= confirmed <= submitted) or
                    (not cohort["retained"] and (submitted != -1 or confirmed != -1))):
                raise ValueError(f"{context}: contradictory {part} rates")
            if not cohort["retained"]:
                cohort["submitted_kbps"] = cohort["confirmed_kbps"] = ""
            cohort["unknown"] = cohort["sent"] - cohort["covered"]
            cohort["provisional_missing"] = cohort["covered"] - cohort["received"]
            row.update({f"{part}_{field}": value for field, value in cohort.items()})
        summary = parts["summary"]
        age = numeric(summary, SUMMARY[0])
        available = numeric(summary, SUMMARY[1], True)
        delay = numeric(summary, SUMMARY[2])
        if (age < 0 and age != -1) or available not in (0, 1):
            raise ValueError(f"{context}: invalid observation availability")
        if available and not all(row[f"{part}_{field}"] for part in ("earlier", "recent")
                                 for field in ("retained", "timed")):
            raise ValueError(f"{context}: delay change needs both retained, timed cohorts")
        if age == -1 and (row["earlier_covered"] or row["recent_covered"]):
            raise ValueError(f"{context}: covered packets require a covered-submit age")
        row.update(zip(SUMMARY, (age if age != -1 else "", available, delay if available else "")))
        rows.append(row)
        previous[sid] = sample_ms
    return rows


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", default="-", help="one process run's log path, or - for stdin")
    parser.add_argument("--session", help="export only this session ID")
    args = parser.parse_args(argv)
    try:
        if args.log == "-":
            rows = parse_observations(sys.stdin, args.session)
        else:
            with open(args.log, encoding="utf-8-sig") as source:
                rows = parse_observations(source, args.session)
        if not rows:
            raise ValueError("no complete observations found; check the session, debug logging and CCFB negotiation")
    except (OSError, ValueError) as error:
        parser.exit(2, f"ccfb_observations: {error}\n")
    writer = csv.DictWriter(sys.stdout, fieldnames=FIELDS)
    writer.writeheader()
    writer.writerows(rows)


if __name__ == "__main__":
    main()
