"""全年价差图边界：缺腿保留空值、双向等待互换、持仓身份不丢份数。"""
import unittest
from pathlib import Path
import sys

import numpy as np
import pandas as pd

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from analyze_year_spreads import align_available_books, observe_waiting, pack
from spread_statistics import waiting_statistics


class YearSpreadTests(unittest.TestCase):
    def test_empty_option_keeps_day_but_cannot_trade(self):
        books = [dict(time=np.array([1, 2, 3])), dict(time=np.array([], dtype=np.int64)), dict(time=np.array([2, 4]))]
        frame = align_available_books(books, 7400)
        self.assertEqual(frame['time'].tolist(), [1, 2, 3, 4])
        self.assertTrue(frame['line1'].isna().all() and frame['line2'].isna().all())
        self.assertTrue((frame['flags1'] == 32).all() and (frame['flags2'] == 32).all())

    def test_empty_future_is_rejected(self):
        with self.assertRaises(ValueError):
            align_available_books([dict(time=np.array([]))] * 3, 7400)

    def test_each_direction_waits_for_opposite_line(self):
        times = np.array([34500000, 34500500, 34501000])
        frame = pd.DataFrame(dict(time=times, line1=[8, -12, -3], line2=[-10, 9, -1], flags1=0, flags2=0))
        first, exits1 = observe_waiting(frame, 7, -4, 1)
        second, exits2 = observe_waiting(frame, 7, -4, 2)
        self.assertEqual(first['time'], times[0])
        self.assertEqual(second['time'], times[1])
        self.assertEqual(waiting_statistics([first], [exits1], int(times[-1]))['origins'][0]['exit_time'], times[1])
        self.assertEqual(waiting_statistics([second], [exits2], int(times[-1]))['origins'][0]['exit_time'], times[2])

    def test_unreached_exit_stays_censored(self):
        result = waiting_statistics([dict(time=100)], [np.array([], dtype=np.int64)], 1000)
        self.assertEqual(result['censored'], 1)
        self.assertIsNone(result['origins'][0]['exit_time'])

    def test_archive_preserves_missing_values(self):
        import base64, gzip, json
        value = [[1, None, -3, 32, 0]]
        self.assertEqual(json.loads(gzip.decompress(base64.b64decode(pack(value)))), value)


if __name__ == '__main__':
    unittest.main()
