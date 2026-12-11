"""以独立到期现金流核对两种方向的终值，拒绝缺腿和错行权价。"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from loss_attribution import terminal_gross


class TerminalPayoffTests(unittest.TestCase):
    def positions(self, direction):
        return [dict(instrument='1',quantity=str(2*direction),cost_cents='231476000'),
                dict(instrument='2',quantity=str(-4*direction),cost_cents='5656000'),
                dict(instrument='3',quantity=str(4*direction),cost_cents='13856000')]

    def test_both_directions_match_final_cash_flows(self):
        for direction in (1,-1):
            gross = terminal_gross(self.positions(direction),dict(first_strike=6000))
            for settlement in (4500,6000,8000):
                future = 2*200*(settlement-5786.9)
                short_calls = 4*100*(141.4-max(0,settlement-6000))
                long_puts = 4*100*(max(0,6000-settlement)-346.4)
                self.assertAlmostEqual(gross/100,direction*(future+short_calls+long_puts))
            self.assertEqual(gross,324000*direction)

    def test_partial_position_rejected(self):
        positions = self.positions(1)
        positions[2]['quantity']='3'
        with self.assertRaises(ValueError):
            terminal_gross(positions,dict(first_strike=6000))

    def test_wrong_strike_pair_rejected(self):
        positions = self.positions(1)
        positions[2]['instrument']='5'
        with self.assertRaises(ValueError):
            terminal_gross(positions,dict(first_strike=6000))


if __name__ == '__main__':
    unittest.main()
