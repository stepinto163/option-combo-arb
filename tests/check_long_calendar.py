"""63日CSV连续持仓贯通正式CLI，验证越过旧32日边界后没有重置交易或融资。"""
import csv
import datetime as dt
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from backtest_fixtures import fixture

REPO = Path(__file__).resolve().parents[1]


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)/'data'
    start = dt.date(2026,1,5)
    days = []
    current = start
    while len(days) < 63:
        if current.weekday() < 5:
            days.append(current)
        current += dt.timedelta(days=1)
    times = ['09:30:00.100000','09:30:00.600000','09:30:01.100000',
             '09:30:01.600000','09:30:02.100000']
    for day in days:
        fixture(root,int(day.strftime('%Y%m%d')),times,closing=day==days[-1])
    manifest = dict(rows_per_day={day.strftime('%Y%m%d'):41*len(times) for day in days})
    (root/'pull_summary.json').write_text(json.dumps(manifest),encoding='utf8')
    output = Path(temporary)/'result'
    command = [sys.executable,str(REPO/'tools/backtest_week.py'),'--data-root',str(root),
               '--start',str(days[0]),'--end',str(days[-1]),'--binary',sys.argv[1],
               '--capital-config',str(REPO/'configs/capital-borrowed-1.5m.cfg'),
               '--backtest-config',str(REPO/'configs/backtest-0.5ms.cfg'),
               '--exit-mode','spread-only','--output',str(output)]
    process = subprocess.run(command,cwd=REPO,capture_output=True,text=True,timeout=60)
    assert process.returncode == 0, process.stderr[-3000:]
    with (output/'cycles.csv').open(encoding='utf8') as stream:
        cycles = list(csv.DictReader(stream))
    assert len(cycles)==1 and cycles[0]['open_day']==days[0].strftime('%Y%m%d')
    assert cycles[0]['close_day']==days[-1].strftime('%Y%m%d') and cycles[0]['flat_verified']=='1'
    with (output/'daily.csv').open(encoding='utf8') as stream:
        daily = list(csv.DictReader(stream))
    assert len(daily)==63 and all(row['active']=='1' for row in daily[:-1])
    capital = json.loads((output/'capital-summary.json').read_text(encoding='utf8'))
    expected = 1500000*.03*(capital['end_calendar_seconds']-capital['start_calendar_seconds'])/365/86400
    assert abs(capital['interest_cents']/100-expected)<0.001
    assert json.loads((output/'run-metadata.json').read_text(encoding='utf8'))['state']=='completed_and_independently_checked'
    print('PASS 63 days: held across day 32, closed on day 63, full interest and independent source/capital verification')
