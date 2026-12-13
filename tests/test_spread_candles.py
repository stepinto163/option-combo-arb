"""价差K线边界：极值、开收顺序、双侧有效性及缺口。"""
import sys
import unittest
from pathlib import Path
import pandas as pd
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from spread_candles import candle_minutes, add_candle_minutes
from spread_midpoint import add_midpoint_minutes
from spread_observations import minute_summary


class CandleTests(unittest.TestCase):
    def test_short_lived_exit_survives_ohlc(self):
        frame = pd.DataFrame(dict(time=[0, 15500, 59000], line1=[3.,3.2,4.],
                                  line2=[-14.2,-4.,-9.6], flags1=0, flags2=0))
        result = candle_minutes(frame).iloc[0]
        self.assertEqual([result[f'line2_ohlc_{f}'] for f in ['open','high','low','close']],[-14.2,-4.,-14.2,-9.6])

    def test_invalid_extreme_is_not_a_valid_candle(self):
        frame = pd.DataFrame(dict(time=[0,500,1000], line1=[8.,100.,10.],
                                  line2=[-12.,-200.,-14.], flags1=[0,4,0], flags2=[0,0,0]))
        result=candle_minutes(frame).iloc[0]
        self.assertEqual(result.line1_ohlc_high,10)
        self.assertEqual(result.line2_ohlc_low,-200)
        self.assertEqual(result.line3_ohlc_high,12)
        self.assertEqual(result.line3_ohlc_low,10)

    def test_empty_minutes_and_missing_sides_stay_empty(self):
        frame=pd.DataFrame(dict(time=[0,120000],line1=[None,None],line2=[-2.,-3.],flags1=32,flags2=0))
        result=candle_minutes(frame)
        self.assertEqual(len(result),3)
        self.assertTrue(result.line1_ohlc_open.isna().all())
        self.assertTrue(result.line3_ohlc_close.isna().all())
        self.assertTrue(pd.isna(result.iloc[1].line2_ohlc_high))

    def test_quantiles_and_ohlc_names_do_not_collide(self):
        frame=pd.DataFrame(dict(time=[0,500,1000],line1=[1.,3.,9.],line2=[-4.,-6.,-12.],flags1=0,flags2=0))
        summary=add_midpoint_minutes(minute_summary(frame),frame)
        result=add_candle_minutes(summary,frame)
        self.assertEqual(len(result.columns),28)
        self.assertEqual(len(set(result.columns)),28)
        self.assertEqual(result.iloc[0].line1_ohlc_high,9)
        self.assertNotEqual(result.iloc[0].line1_high,9)

    def test_reversed_time_is_rejected(self):
        frame=pd.DataFrame(dict(time=[500,0],line1=[1.,2.],line2=[-3.,-4.],flags1=0,flags2=0))
        with self.assertRaises(ValueError):
            candle_minutes(frame)


if __name__ == '__main__':
    unittest.main()
