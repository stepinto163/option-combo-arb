"""Line3边界：相同观察时刻、双向有效性、分钟统计顺序和反向开仓标记。"""
import sys
import unittest
from pathlib import Path

import pandas as pd
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from spread_midpoint import midpoint_minutes
from analyze_year_spreads import cycle_markers


class MidpointTests(unittest.TestCase):
    def test_median_is_taken_after_pointwise_difference(self):
        frame = pd.DataFrame(dict(time=[0, 500, 1000], line1=[0, 100, 100],
                                  line2=[-100, -100, 0], flags1=0, flags2=0))
        result = midpoint_minutes(frame).iloc[0]
        self.assertEqual(result['line3_median'], 50)
        self.assertNotEqual(result['line3_median'], (frame.line1.median()-frame.line2.median())/2)

    def test_both_sides_must_be_eligible(self):
        frame = pd.DataFrame(dict(time=[0, 500], line1=[8, 40], line2=[-12, -80],
                                  flags1=[0, 0], flags2=[0, 4]))
        result = midpoint_minutes(frame).iloc[0]
        self.assertEqual(result['line3_median'], 10)
        self.assertEqual(result['line3_count'], 1)
        self.assertEqual(result['line3_reference'], 35)

    def test_missing_quote_does_not_become_zero(self):
        frame = pd.DataFrame(dict(time=[0], line1=[None], line2=[-12.0], flags1=[32], flags2=[0]))
        self.assertTrue(pd.isna(midpoint_minutes(frame).iloc[0]['line3_median']))

    def test_direction_matches_triggered_order(self):
        base = dict(session='33', kind='0', issue='valid', threshold_points='7', day='20251208', time='09:30:01.200')
        decisions = [dict(base, direction='sell_synthetic', line_points='-14.4'),
                     dict(base, direction='buy_synthetic', line_points='7.5')]
        segment = dict(cycles=[dict(session='33', key='IM2512/7300/1', direction='buy_synthetic')], decisions=decisions)
        marker = cycle_markers(segment, 'IM2512/7300/1')[0]
        self.assertEqual((marker['line'], marker['value']), (2, 7.5))


if __name__ == '__main__':
    unittest.main()
