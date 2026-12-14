"""Run with python3 -m unittest discover -s scripts -p test_ccfb_observations.py."""

import csv
import io
import unittest
from unittest.mock import patch

import ccfb_observations as observations


def snapshot(session="1", sample_ms=1000, retained=True, covered=8):
    prefix = f"[2026-12-12 10:20:30.123]: Debug: RFC 8888 session={session} sample_ms={sample_ms} "
    cohort = (f"retained={int(retained)} sent=10 covered={covered} received=7 CE=1 timed=6 "
              f"submitted_kbps={800 if retained else -1} confirmed_kbps={560 if retained else -1}\n")
    return [prefix + f"cohort={part} " + cohort for part in ("earlier", "recent")] + [
        prefix + f"newest_covered_submit_age_ms=12 relative_delay_change_available={int(retained)} "
        "relative_delay_change_ms=-2.5\n"
    ]


class ObservationsTest(unittest.TestCase):
    def test_interleaved_sessions_and_overlapping_samples_are_not_accumulated(self):
        one, two = snapshot(), snapshot("2", 1010)
        lines = [one[0], two[0], one[1], two[1], two[2], one[2]] + snapshot(sample_ms=1100)
        rows = observations.parse_observations(lines)
        self.assertEqual([(r["session"], r["sample_ms"]) for r in rows], [("1", 1000), ("2", 1010), ("1", 1100)])
        self.assertEqual([r["sample_gap_ms"] for r in rows], ["", "", 100])
        for row in rows:
            self.assertEqual(row["recent_sent"], 10)
            self.assertEqual(row["earlier_unknown"], 2)
            self.assertEqual(row["recent_provisional_missing"], 1)
        self.assertEqual(observations.parse_observations(lines, "2"), [rows[1]])

    def test_unavailable_values_are_empty_in_csv_and_zero_is_preserved(self):
        lines = [line.replace("covered=8 received=7 CE=1 timed=6", "covered=0 received=0 CE=0 timed=0")
                 .replace("newest_covered_submit_age_ms=12", "newest_covered_submit_age_ms=-1")
                 for line in snapshot(retained=False)]
        output = io.StringIO()
        with patch("sys.stdin", io.StringIO("".join(lines))), patch("sys.stdout", output):
            observations.main(["-", "--session", "1"])
        row = next(csv.DictReader(io.StringIO(output.getvalue())))
        for field in ("earlier_submitted_kbps", "recent_confirmed_kbps",
                      "newest_covered_submit_age_ms", "relative_delay_change_ms"):
            self.assertEqual(row[field], "")
        self.assertEqual(row["recent_received"], "0")
        self.assertEqual(row["relative_delay_change_available"], "0")

    def test_partial_snapshots_are_skipped_without_filling_missing_data(self):
        lines = snapshot()[:2] + [line.replace("timed=6 ", "") if "cohort=recent" in line else line
                                  for line in snapshot(sample_ms=1100)] + snapshot(sample_ms=1200)
        diagnostic = io.StringIO()
        rows = observations.parse_observations(lines, diagnostics=diagnostic)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["sample_ms"], 1200)
        self.assertEqual(rows[0]["sample_gap_ms"], "")
        self.assertIn("missing timed", diagnostic.getvalue())
        self.assertEqual(diagnostic.getvalue().count("Skipping incomplete snapshot"), 2)

    def test_conflicts_invalid_counts_and_session_reuse_are_rejected(self):
        cases = [
            (snapshot() + [snapshot(covered=9)[0]], "conflicting"),
            (snapshot() + snapshot(sample_ms=900), "backwards"),
            (snapshot() + ["[Info] Sunshine version: 2026.12\n"] + snapshot(sample_ms=1100), "restart"),
            (snapshot(covered=6), "contradictory"),
            ([line.replace("retained=1", "retained=0") for line in snapshot()], "contradictory"),
        ]
        for lines, message in cases:
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                observations.parse_observations(lines)

    def test_old_observations_fail_but_unrelated_debug_messages_are_ignored(self):
        with self.assertRaisesRegex(ValueError, "old observation format lacks sample_ms"):
            observations.parse_observations([line.replace("sample_ms=1000 ", "") for line in snapshot()])
        lines = ["Debug: RFC 8888 session=1 sent=100 covered=90 received=80 CE=0\n",
                 "Debug: RFC 8888 session=1 peak_regular_frame=3 tx_ms=1 rx_ms=2\n"]
        self.assertEqual(observations.parse_observations(lines), [])
        output, errors = io.StringIO(), io.StringIO()
        with patch("sys.stdin", io.StringIO("".join(lines))), patch("sys.stdout", output), patch("sys.stderr", errors):
            with self.assertRaises(SystemExit) as error:
                observations.main(["-"])
        self.assertEqual(error.exception.code, 2)
        self.assertEqual(output.getvalue(), "")
        self.assertIn("no complete observations", errors.getvalue())


if __name__ == "__main__":
    unittest.main()
