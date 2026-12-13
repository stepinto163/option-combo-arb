"""统计筛选边界：未成熟等待不提前算成功，失败不能消失，两个方向独立。"""
import json
from pathlib import Path
import sys
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from prepare_entry_filter import DAY_MS, matured_waits, make_rule
from capital_report import load_policy
from run_entry_filter_study import validate_plan

ROOT = Path(__file__).resolve().parents[1]
SETTINGS = json.loads((ROOT / 'configs/entry-filter-study.json').read_text())
CAPITAL = load_policy(ROOT / 'configs/capital-borrowed-1.5m.cfg')


def day(index, success=False):
    origin = index * DAY_MS + 10 * 3600000
    observation = dict(origin=origin, same_day_hit=origin + 1000 if success else None,
                       first_exit=origin + 1000 if success else None)
    return dict(end_ms=index * DAY_MS + 15 * 3600000, observations=[observation, dict(
        origin=None, same_day_hit=None, first_exit=None)], lines=[[12.] * 40, [-4.] * 40],
        center=[8.] * 40, future_high=7200.)


class StatisticalRules(unittest.TestCase):
    def test_censored_success_excluded_until_horizon_complete(self):
        history = [day(index, success=True) for index in range(5)]
        self.assertEqual(matured_waits(history, 0, SETTINGS), (2, 2, 3))

    def test_unreached_origins_remain_failures(self):
        self.assertEqual(matured_waits([day(index) for index in range(5)], 0, SETTINGS), (2, 0, 3))

    def test_fee_funding_and_position_threshold(self):
        history = [day(index, success=True) for index in (0, 1, 2, 5, 6)]
        rule = make_rule(history, 0, SETTINGS, CAPITAL)
        self.assertEqual(rule['allowed'], 1)
        self.assertEqual(rule['min_open_points'], 12)
        self.assertAlmostEqual(rule['interest_budget_yuan'], 1500000 * .03 * 3 / 365)
        self.assertAlmostEqual(rule['fee_estimate_yuan'], 7200 * 200 * .000253 + 120)
        self.assertEqual(make_rule(history, 1, SETTINGS, CAPITAL)['allowed'], 0)

    def test_research_execution_threshold_mismatch_rejected(self):
        policy = dict(open_threshold_points=7, exit_threshold_points=-4, exit_1030_points=-4,
                      exit_1330_points=-4, exit_1430_points=-4)
        validate_plan(dict(settings=SETTINGS), dict(strategy_policy=policy))
        policy['exit_1430_points'] = -2
        with self.assertRaises(ValueError):
            validate_plan(dict(settings=SETTINGS), dict(strategy_policy=policy))

    def test_center_shift_and_missing_quotes(self):
        history = [day(index, success=True) for index in (0, 1, 2, 5, 6)]
        history[-1]['center'] = history[-2]['center'] = [20.] * 40
        self.assertIn('center_shift', make_rule(history, 0, SETTINGS, CAPITAL)['reason'])
        history[0] = None
        self.assertEqual(make_rule(history, 0, SETTINGS, CAPITAL)['reason'], 'insufficient_quotes')


if __name__ == '__main__':
    unittest.main()
