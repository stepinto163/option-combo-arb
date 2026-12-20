"""未来扰动、分钟截断、缺行情及份数费息预算的统计边界。"""
import json
from pathlib import Path
import sys
import unittest
import numpy as np
import pandas as pd
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from prepare_rolling_opposite import MINUTES, rolling_rules

ROOT = Path(__file__).resolve().parents[1]
SETTINGS = json.loads((ROOT / 'configs/rolling-opposite-study.json').read_text())
CAPITAL = json.loads((ROOT / 'docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512/run-metadata.json').read_text(encoding='utf-8'))['capital_policy']


class RollingRules(unittest.TestCase):
    def frame(self):
        size = 7 * len(MINUTES)
        return pd.DataFrame(dict(day=np.repeat(np.arange(20250916, 20250923), len(MINUTES)),
            second=np.tile(np.array(MINUTES)*60, 7), line1=np.full(size, 8.),
            line2=np.full(size, -12.), future_high=np.full(size, 7500.)))

    def test_warmup_and_two_directions(self):
        rules = rolling_rules(self.frame(), 1, SETTINGS, CAPITAL)
        boundary = 5 * len(MINUTES)
        self.assertFalse(rules[0].iloc[:boundary]['allowed'].any())
        self.assertEqual(rules[0].iloc[boundary]['exit_points'], -12)
        self.assertEqual(rules[1].iloc[boundary]['exit_points'], 8)
        self.assertLess(rules[1].iloc[boundary]['min_open_points'], 0)
        self.assertTrue(rules[0].iloc[boundary]['allowed'])

    def test_current_and_future_minutes_cannot_change_prior_rule(self):
        frame = self.frame()
        original = rolling_rules(frame, 1, SETTINGS, CAPITAL)
        boundary = 5 * len(MINUTES) + 70
        frame.loc[boundary:, ['line1', 'line2', 'future_high']] = 90000
        altered = rolling_rules(frame, 1, SETTINGS, CAPITAL)
        for old, new in zip(original, altered):
            pd.testing.assert_frame_equal(old.iloc[:boundary+1], new.iloc[:boundary+1])

    def test_missing_quotes_do_not_become_zero_or_eligible(self):
        frame = self.frame()
        frame['line2'] = np.nan
        self.assertFalse(rolling_rules(frame, 1, SETTINGS, CAPITAL)[0]['allowed'].any())

    def test_complete_roundtrip_cost_and_batch_financing(self):
        frame = self.frame()
        for units in (1, 5):
            row = rolling_rules(frame, units, SETTINGS, CAPITAL)[0].iloc[-1]
            fees = 7500 * 200 * units * .000253 + 8 * units * 15
            interest = 1500000 * .03 / 365
            self.assertAlmostEqual(row['fee_budget_yuan'], fees)
            self.assertAlmostEqual(row['interest_budget_yuan'], interest)
            expected = np.ceil(((fees+interest)/(200*units) + .5 + 1 + 12)*10-1e-8)/10
            self.assertEqual(row['min_open_points'], expected)

    def test_target_updates_inside_the_month(self):
        frame = self.frame()
        frame.loc[len(MINUTES)*5:, 'line2'] = -4
        rules = rolling_rules(frame, 1, SETTINGS, CAPITAL)[0]
        self.assertGreater(rules.iloc[-1]['exit_points'], rules.iloc[len(MINUTES)*5]['exit_points'])
        self.assertLess(rules.iloc[-1]['min_open_points'], rules.iloc[len(MINUTES)*5]['min_open_points'])


if __name__ == '__main__':
    unittest.main()
