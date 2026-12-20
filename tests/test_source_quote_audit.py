"""真实CSV空价边界：无量空档允许，有量空价和买卖一缺失均拒绝。"""
import unittest
from check_rolling_opposite_report import valid_row, scalar_price


class MissingPrices(unittest.TestCase):
    def book(self):
        row = {}
        for side, sign in [('bid',-1),('ask',1)]:
            for level in range(1,6):
                row[f'{side}_price_{level}'] = str(100+sign*level*.2)
                row[f'{side}_volume_{level}'] = '10'
        return row

    def test_empty_price_in_unused_tail_is_not_a_fake_zero_price(self):
        row = self.book()
        row['bid_volume_5'] = '0'
        row['bid_price_5'] = ''
        self.assertTrue(valid_row(row))
        self.assertAlmostEqual(scalar_price(row,'bid',2),99.8)

    def test_live_volume_without_price_is_invalid(self):
        row = self.book()
        row['bid_price_5'] = ''
        self.assertFalse(valid_row(row))

    def test_missing_best_side_is_invalid(self):
        row = self.book()
        for level in range(1,6):
            row[f'bid_volume_{level}'] = '0'
            row[f'bid_price_{level}'] = ''
        self.assertFalse(valid_row(row))

    def test_missing_volume_is_invalid(self):
        row = self.book()
        row['ask_volume_3'] = ''
        self.assertFalse(valid_row(row))


if __name__=='__main__':
    unittest.main()
