"""报告统计口径：浮亏、空仓日、周末时长与不可定义的夏普。"""
import math
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from performance_report import calculate_metrics, daily_returns, validate_risk_free_rate


def frames(equities):
    return [dict(day=str(20260511 + index), frame=str(index + 1), calendar_seconds=str(index * 86400),
                 equity_cents=str(equity), stale='0') for index, equity in enumerate(equities)]


class PerformanceReportTests(unittest.TestCase):
    def metrics(self, equities, risk_free_rate=0):
        capital = dict(initial_cents=10000, start_calendar_seconds=0, end_calendar_seconds=4 * 86400,
                       fee_cents=20, interest_cents=10, net_pnl_cents=equities[-1] - 10000)
        engine = dict(realized_gross_cents=100)
        daily = daily_returns(frames(equities), 10000, risk_free_rate)
        return calculate_metrics(capital, engine, daily, risk_free_rate), daily

    def test_unrealized_loss_is_not_hidden_in_account_return(self):
        metrics, _ = self.metrics([10000, 9900])
        self.assertAlmostEqual(metrics['account_return'], -.01)
        self.assertAlmostEqual(metrics['realized_only_return'], .007)
        self.assertAlmostEqual(metrics['annualized_realized_only_return'], .007 * 365 / 4)

    def test_sharpe_uses_sample_deviation_and_includes_flat_days(self):
        metrics, daily = self.metrics([10000, 10200, 10098])  # 日收益为0、2%、-1%。
        self.assertEqual(len(daily), 3)
        self.assertAlmostEqual(daily[-1]['daily_return'], -.01)
        self.assertAlmostEqual(metrics['sharpe'], math.sqrt(12), places=10)

    def test_last_snapshot_and_stale_day_are_preserved(self):
        snapshots = frames([10000, 10200])
        snapshots.insert(1, dict(snapshots[0], equity_cents='10100', frame='extra', stale='1'))
        daily = daily_returns(snapshots, 10000, 0)
        self.assertEqual(len(daily), 2)
        self.assertEqual(daily[0]['equity_cents'], 10100)
        self.assertEqual(daily[0]['stale'], '1')

    def test_undefined_sharpe_and_nonpositive_equity(self):
        for equities in ([10000], [10000, 10000], [0, 100]):
            metrics, _ = self.metrics(equities)
            self.assertIsNone(metrics['sharpe'])
            self.assertTrue(metrics['sharpe_unavailable_reason'])

    def test_risk_free_benchmark_is_independent(self):
        base, _ = self.metrics([10000, 10200, 10098])
        adjusted, _ = self.metrics([10000, 10200, 10098], .03)
        self.assertLess(adjusted['sharpe'], base['sharpe'])
        self.assertEqual(adjusted['account_return'], base['account_return'])
        for value in (float('nan'), float('inf'), -1, 2):
            with self.assertRaises(ValueError):
                validate_risk_free_rate(value)


if __name__ == '__main__':
    unittest.main()
