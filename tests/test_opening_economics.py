"""经济账单关键边界：方向、终值、节假日计息与缺腿，不依赖大行情。"""
import sys
import unittest
from datetime import datetime
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from opening_economics import economics, signs, actual_opening
from build_opening_economics import opening_items

CONFIG=dict(borrowed_yuan=1500000,annual_rate=.03,day_basis=365,future_delivery_rate=.0001,option_exercise_yuan_per_contract=2,exercise_contracts_reserved_per_unit=4)


class OpeningEconomicsTests(unittest.TestCase):
    def test_terminal_identity_both_directions(self):
        for direction in ('sell_synthetic','buy_synthetic'):
            quantities=signs(direction,1)
            prices=[8000,110,100]
            result=economics(prices,quantities,8000,datetime(2026,6,5),datetime(2026,6,22),100,CONFIG)
            for settlement in (6000,8000,10000):
                payoff=quantities[0]*200*(settlement-prices[0])
                payoff+=quantities[1]*100*(max(settlement-8000,0)-prices[1])
                payoff+=quantities[2]*100*(max(8000-settlement,0)-prices[2])
                self.assertAlmostEqual(payoff,result['terminal_gross_yuan'])

    def test_holiday_three_more_days(self):
        args=([8000,110,100],signs('sell_synthetic',1),8000,datetime(2026,6,5))
        a=economics(*args,datetime(2026,6,22,15),100,CONFIG)
        b=economics(*args,datetime(2026,6,19,15),100,CONFIG)
        self.assertAlmostEqual(a['interest_to_expiry_yuan']-b['interest_to_expiry_yuan'],1500000*.03/365*3)

    def test_fee_buffer_is_separate(self):
        r=economics([8000,101,100],signs('sell_synthetic',1),8000,datetime(2026,6,21),datetime(2026,6,22),0,CONFIG)
        self.assertGreater(r['net_upper_before_delivery_yuan'],0)
        self.assertEqual(r['classification'],'fee_scenario_negative')

    def test_incomplete_never_claims_terminal_gain(self):
        r=actual_opening(dict(session='1',reached_holding='0'),[],['1','2','3'],[1,-2,2],datetime(2026,6,22),CONFIG)
        self.assertFalse(r['complete'])
        self.assertNotIn('terminal_gross_yuan',r)

    def test_buy_direction_skips_valid_but_untriggered_sell_check(self):
        cycle=dict(session='1',strike='8000',direction='buy_synthetic')
        common=dict(session='1',kind='0',issue='valid',threshold_points='7',day='20260605',time='09:30:00')
        order=dict(session='1',action='submit',offset='0',day='20260605',time='09:30:00',instrument='1',side='sell')
        source=dict(cycles=[cycle],decisions=[dict(common,direction='sell_synthetic',line_points='-14'),dict(common,direction='buy_synthetic',line_points='7.5')],orders=[order],metadata=dict(inputs=[dict(symbol='IM2606',instrument='1'),dict(symbol='MO2606-C-8000',instrument='2'),dict(symbol='MO2606-P-8000',instrument='3')]))
        items,_=opening_items(source)
        self.assertEqual(items[0]['decision']['direction'],'buy_synthetic')

    def test_free_funding_has_no_fabricated_deadline(self):
        r=economics([8000,110,100],signs('sell_synthetic',1),8000,datetime(2026,6,5),datetime(2026,6,22),100,dict(CONFIG,annual_rate=0))
        self.assertEqual(r['interest_to_expiry_yuan'],0)
        self.assertIsNone(r['break_even_days'])


if __name__=='__main__':unittest.main()
