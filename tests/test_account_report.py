"""账户展示：保证金不能重复扣权益，期货不能按名义金额扣现金。"""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from account_report import full_combo, snapshot_breakdown


class AccountReportTests(unittest.TestCase):
    def test_cash_equity_margin_and_premiums_are_distinct(self):
        policy = dict(initial_cents=100000000, borrowed_cents=100000000)
        fills = [dict(instrument='1', realized_cents='0', price_points='8000', quantity='1', side='buy'),
                 dict(instrument='2', price_points='50', quantity='2', side='sell'),
                 dict(instrument='3', price_points='60', quantity='2', side='buy')]
        marks = [dict(instrument='1', quantity='1', cost_cents='160000000', mark_points='8001', margin_cents='24003000'),
                 dict(instrument='2', quantity='-2', cost_cents='1000000', mark_points='51', margin_cents='20000000'),
                 dict(instrument='3', quantity='2', cost_cents='1200000', mark_points='59', margin_cents='0')]
        # 入金100万，权利金净付2000、期货浮盈200、费用100、利息200；保证金不扣权益。
        frame = dict(fill_count='3', fee_cents='10000', interest_cents='20000', collateral_cents='99790000',
                     equity_cents='99950000', margin_cents='44003000', frozen_cents='500000', available_cents='55287000')
        symbols = {'1': 'IM', '2': 'Call', '3': 'Put'}
        result = snapshot_breakdown(frame, marks, fills, policy, symbols)
        self.assertEqual(result['premium_received_cents'], 1000000)
        self.assertEqual(result['premium_paid_cents'], 1200000)
        self.assertEqual(result['future_floating_cents'], 20000)
        self.assertEqual(result['option_market_value_cents'], 160000)
        self.assertEqual(result['legs'][0]['cost_price'], 8000)
        self.assertTrue(full_combo(marks))
        with self.assertRaises(ValueError):
            snapshot_breakdown(dict(frame, equity_cents='55947000'), marks, fills, policy, symbols)

    def test_partial_or_mismatched_positions_are_not_called_full_combo(self):
        self.assertFalse(full_combo([]))
        partial = [dict(instrument='1', quantity='1'), dict(instrument='2', quantity='-2'), dict(instrument='3', quantity='1')]
        self.assertFalse(full_combo(partial))
        partial[-1] = dict(instrument='5', quantity='2')
        self.assertFalse(full_combo(partial))
        reverse = [dict(instrument='1', quantity='-2'), dict(instrument='2', quantity='4'), dict(instrument='3', quantity='-4')]
        self.assertTrue(full_combo(reverse))


if __name__ == '__main__':
    unittest.main()
