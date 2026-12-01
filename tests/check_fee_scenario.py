import sys
import csv
import json
from pathlib import Path
sys.path.insert(0,'tools')
from fee_scenario import calculate
assert calculate(dict(instrument='1',quantity='1',price_points='8710.4',offset='0')) == 4007
assert calculate(dict(instrument='1',quantity='1',price_points='8713.8',offset='1')) == 40083
assert calculate(dict(instrument='1',quantity='1',price_points='8710.4',offset='2')) == 4007
assert calculate(dict(instrument='26',quantity='2',price_points='228.4',offset='1')) == 3000
output=Path('docs/reports/2026-05-11-probability-10ms')
with (output/'fee-scenario.csv').open() as handle:
    rows=list(csv.DictReader(handle))
assert len(rows)==21
assert sum(int(row['scenario_fee_cents']) for row in rows)==106131
assert sum(int(row['scenario_fee_cents']) for row in rows if row['instrument']!='1')==42000
result=json.loads((output/'fee-scenario.json').read_text(encoding='utf8'))
assert result['realized_gross_less_incurred_fees_cents']==205869
print('PASS fee units/open/close-today/close-yesterday/options; 21 fills total 1061.31, gross less incurred fees 2058.69')
