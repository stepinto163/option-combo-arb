"""参数筛选不得忽略未平亏损或把停止执行的结果选为最优。"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from evaluate_spread_parameters import select_training


def candidate(name, net_equity, net_realized, closed=4, stopped=False, risk_exits=0):
    return dict(name=name, net_equity_yuan=net_equity, net_realized_yuan=net_realized,
                closed=closed, stopped=stopped, risk_exits=risk_exits)


class ParameterSelectionTests(unittest.TestCase):
    def test_unrealized_loss_cannot_improve_ranking(self):
        rows = [candidate('baseline', 100, 80), candidate('hidden_loss', -500, 1000, closed=9)]
        selected = select_training(rows)
        self.assertEqual(selected['winner'], 'baseline')
        self.assertEqual(selected['frequency_candidate'], 'hidden_loss')
        self.assertEqual(selected['validation_candidates'], ['baseline', 'hidden_loss'])

    def test_risk_exit_and_stopped_runs_cannot_win(self):
        rows = [candidate('baseline', 100, 80), candidate('stopped', 500, 500, stopped=True),
                candidate('risk_exit', 600, 600, risk_exits=1), candidate('too_few', 900, 900, closed=2)]
        self.assertEqual(select_training(rows)['winner'], 'baseline')

    def test_insufficient_evidence_is_not_a_recommendation(self):
        with self.assertRaises(ValueError):
            select_training([candidate('baseline', 100, 100, closed=1)])


if __name__ == '__main__':
    unittest.main()
