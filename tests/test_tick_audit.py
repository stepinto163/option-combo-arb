"""数据审计器的独立边界检查，不代表真实行情或策略端到端验收。"""
import csv
import importlib.util
import tempfile
import unittest
from pathlib import Path

import numpy as np

SPEC = importlib.util.spec_from_file_location('tick_audit', Path(__file__).resolve().parents[1] / 'tools/audit_recorded_ticks.py')
AUDIT = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(AUDIT)


def stream(times, bid, ask, quantity):
    size = len(times)
    return dict(t=np.array(times), valid=np.ones(size, dtype=bool),
                bid=np.full(size, bid * 10 * quantity), ask=np.full(size, ask * 10 * quantity),
                bid_enough=np.ones(size, dtype=bool), ask_enough=np.ones(size, dtype=bool),
                bid_top=np.ones(size, dtype=bool), ask_top=np.ones(size, dtype=bool))


class TickAuditTests(unittest.TestCase):
    def test_closing_auction_excluded_from_continuous_comparison(self):
        times = [AUDIT.OPTION_AUCTION - 500_000, AUDIT.OPTION_AUCTION, AUDIT.CLOSE]
        feeds = [stream(times, 4004, 4005, 1), stream(times, 110, 111, 2), stream(times, 99, 100, 2)]
        result = AUDIT.aligned_pair(*feeds, 4000, continuous_only=True)
        self.assertEqual(result['timestamps'], 1)
        self.assertEqual(result['sell_synthetic']['threshold_5_points'], 1)
        self.assertEqual(AUDIT.aligned_pair(*feeds, 4000)['timestamps'], 3)

    def test_pairing_never_uses_future_quote(self):
        result = AUDIT.aligned_pair(stream([0], 4004, 4005, 1),
                                    stream([0], 110, 111, 2),
                                    stream([100_000], 99, 100, 2), 4000)
        self.assertEqual(result['timestamps'], 2)
        self.assertEqual(result['all_present'], 1)
        self.assertEqual(result['aligned_100ms'], 1)
        self.assertEqual(result['sell_synthetic']['threshold_5_points'], 1)
        self.assertEqual(result['sell_synthetic']['max_spread_points'], 5)
        self.assertEqual(result['buy_synthetic']['max_spread_points'], -8)
        outside = AUDIT.aligned_pair(stream([0], 4004, 4005, 1),
                                     stream([0], 110, 111, 2),
                                     stream([100_001], 99, 100, 2), 4000)
        self.assertEqual(outside['aligned_100ms'], 0)

    def test_weighted_depth_preserves_missing_liquidity(self):
        cost, enough = AUDIT.weighted_cost(np.array([[110, 109, np.nan], [110, np.nan, np.nan]]),
                                          np.array([[1, 1, 0], [1, 0, 0]]), 2)
        self.assertEqual(cost[0], 2190)
        self.assertEqual(enough.tolist(), [True, False])

    def test_file_flags_duplicates_crossing_and_lunch_break(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary) / '20260511'
            folder.mkdir()
            path = folder / 'IM2606.csv'
            base = ['20260511', 'IM2606', '2026-05-11 11:30:00.000000',
                    '4000', '10', '8000000', '100']
            depth = ['4000', '', '', '', '', '4000.2', '', '', '', '',
                     '1', '0', '0', '0', '0', '1', '0', '0', '0', '0']
            first = base + depth
            afternoon = first.copy()
            afternoon[2] = '2026-05-11 13:00:00.000000'
            crossed = afternoon.copy()
            crossed[2] = '2026-05-11 13:00:00.500000'
            crossed[12] = '3999.8'
            with path.open('w', newline='', encoding='utf-8') as handle:
                writer = csv.writer(handle)
                writer.writerows([AUDIT.HEADER, first, first, afternoon, crossed])
            result, _ = AUDIT.audit_file(path)
            self.assertEqual(result['rows'], 4)
            self.assertEqual(result['duplicate_records'], 1)
            self.assertEqual(result['duplicate_timestamps'], 1)
            self.assertEqual(result['crossed'], 1)
            self.assertEqual(result['valid_book_rows'], 3)
            self.assertEqual(result['interval_us'], {'500000': 1})
            self.assertEqual(result['intrasession_gaps_gt_500ms'], 0)


if __name__ == '__main__':
    unittest.main()
