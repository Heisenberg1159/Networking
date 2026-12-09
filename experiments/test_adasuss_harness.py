"""Unit tests for the AdaSUSS benchmark harness."""

import unittest

from experiments.benchmark_adasuss import SCENARIOS, STOP_REASONS, VARIANTS, parse_logs


class AdaSUSSHarnessTests(unittest.TestCase):
    def test_variants_and_scenarios(self):
        self.assertEqual(VARIANTS["cubic"], (0, 0, 0))
        self.assertEqual(VARIANTS["suss_orig"], (1, 0, 0))
        self.assertEqual(VARIANTS["adasuss"], (1, 1, 0))
        self.assertEqual(STOP_REASONS[8], "bdp")
        self.assertIn("low_rtt_100m_5ms", SCENARIOS)
        self.assertIn("queued_q32_on", SCENARIOS)

    def test_parse_logs_extracts_matching_flow_only(self):
        records = [
            "6,1,100,-;SUSSmsg id=42 execution_start flow=10 ada=1 inflate=0 sport=80 peer=50001",
            "6,2,101,-;SUSSmsg id=42 execution_start flow=11 ada=0 inflate=0 sport=80 peer=50002",
            "6,3,110,-;TCP: SUSSmsg id=42 round_stats rnd=2 ada=1 approved=28960 sent=28960 acked=0 blue_bytes=14480 blue_acked=14480 insuff=0 paced=1 stop=0 flow=10 attempt=1 g4=1 retry=0",
            "6,4,111,-;TCP: SUSSmsg id=42 round_stats rnd=2 ada=0 approved=28960 sent=0 acked=0 blue_bytes=14480 blue_acked=14480 insuff=0 paced=0 stop=4 flow=11 attempt=1 g4=1 retry=0",
            "6,5,120,-;TCP: SUSSmsg id=42 round_stats rnd=3 ada=1 approved=94592 sent=94592 acked=0 blue_bytes=57920 blue_acked=57920 insuff=0 paced=1 stop=0 flow=10 attempt=2 g4=1 retry=0",
            "6,6,130,-;TCP: SUSSmsg id=42 round_stats rnd=4 ada=1 approved=0 sent=0 acked=0 blue_bytes=210432 blue_acked=210432 insuff=0 paced=0 stop=8 flow=10 attempt=3 g4=0 retry=0",
        ]
        self.assertEqual(parse_logs(records, 50001), (2, "bdp"))
        self.assertEqual(parse_logs(records, 50002), (0, "loss"))
        self.assertEqual(parse_logs(records, 59999), (0, ""))


if __name__ == "__main__":
    unittest.main()
