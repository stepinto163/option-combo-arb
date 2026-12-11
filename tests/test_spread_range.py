"""区间分析边界：跨档数量、未来信息隔离、失败标志与未到达样本。"""
import csv
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
import pandas as pd

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from spread_observations import align_books, file_digest, read_leg
from spread_statistics import historical_position, waiting_statistics


class SpreadRangeTests(unittest.TestCase):
    def test_depth_prices_and_insufficient_quantity(self):
        """两手跨买一/买二，均价必须变化；只看一档时不能算成已满足。"""
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'quotes.csv'
            row = {'exch_time': '2025-09-18 10:00:00.000000'}
            for side, sign in [('bid', -1), ('ask', 1)]:
                for level in range(1, 6):
                    row[f'{side}_price_{level}'] = 100 + sign * level * .2
                    row[f'{side}_volume_{level}'] = 1
            with path.open('w', newline='') as stream:
                writer = csv.DictWriter(stream, fieldnames=list(row))
                writer.writeheader()
                writer.writerow(row)
            item = {'path': str(path), 'sha256': file_digest(path)}
            depth5 = read_leg(item, 2, 5)
            depth1 = read_leg(item, 2, 1)
            self.assertAlmostEqual(depth5['bid'][0], 99.7)
            self.assertAlmostEqual(depth5['ask'][0], 100.3)
            self.assertTrue(depth5['valid'][0])
            self.assertFalse(depth1['bid_enough'][0])
            self.assertTrue(np.isnan(depth1['bid'][0]))

    @staticmethod
    def book(times, bid, ask):
        size = len(times)
        return {'time': np.array(times), 'bid': np.full(size, bid), 'ask': np.full(size, ask),
                'bid_enough': np.ones(size, bool), 'ask_enough': np.ones(size, bool),
                'valid': np.ones(size, bool)}

    def test_alignment_does_not_use_future_and_marks_stale(self):
        start = int(pd.Timestamp('2025-09-18 10:00:00').value // 1000000)
        books = [self.book([start, start + 1500], 7400., 7400.2),
                 self.book([start + 100], 100., 100.2), self.book([start], 90., 90.2)]
        result = align_books(books, 7400)
        self.assertTrue(int(result.iloc[0]['flags1']) & 32)
        self.assertTrue(np.isnan(result.iloc[0]['line1']))
        self.assertEqual(result.iloc[1]['flags1'], 0)
        self.assertAlmostEqual(result.iloc[1]['line1'], 9.6)
        self.assertAlmostEqual(result.iloc[1]['line2'], -10.2)
        self.assertTrue(int(result.iloc[2]['flags1']) & 1)
        self.assertTrue(int(result.iloc[2]['flags1']) & 2)

    def test_history_excludes_opening_minute_and_future(self):
        times = pd.date_range('2025-09-18 09:30', periods=5, freq='min')
        frame = pd.DataFrame({'time': times.to_numpy(dtype='datetime64[ms]').astype('int64'),
                              'line1_median': [1, 2, 1000, 2000, 3000]})
        opening = int(pd.Timestamp('2025-09-18 09:32:30').value // 1000000)
        result = historical_position(frame, opening, 2., 5)
        self.assertEqual(result['n'], 2)
        self.assertEqual(result['percentile'], 100.)
        self.assertFalse(result['warmup_complete'])
        changed = frame.copy()
        changed.loc[2:, 'line1_median'] = -999999
        self.assertEqual(result, historical_position(changed, opening, 2., 5))

    def test_waits_keep_censored_and_exclude_same_instant(self):
        result = waiting_statistics([{'time': 100}, {'time': 300}], [np.array([100, 200])], 400)
        self.assertEqual(result['reached'], 1)
        self.assertEqual(result['censored'], 1)
        self.assertEqual(result['origins'][0]['exit_time'], 200)
        self.assertIsNone(result['origins'][1]['exit_time'])


if __name__ == '__main__':
    unittest.main()
