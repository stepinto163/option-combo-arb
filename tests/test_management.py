"""管理HTTP→文件桥→真实策略核心验收；柜台是明确的内存替身，不发送外部交易。"""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
from management.http import ManagementServer
from management.jobs import Jobs, simple_config
from management.live import LiveControl
from management.reports import Reports

parser = argparse.ArgumentParser()
parser.add_argument('--binary', type=Path, required=True)
args = parser.parse_args()
sys.argv = [sys.argv[0]]


def wait_for(read, predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = read()
        if predicate(value):
            return value
        time.sleep(.05)
    raise AssertionError('等待结果超时：' + repr(value))


class ManagementTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir=ROOT/'build', prefix='gui-check-')
        self.path = Path(self.temp.name)
        self.reports = Reports([ROOT/'docs/reports'])
        self.jobs = Jobs(ROOT, self.path/'runs', ROOT/'configs/replay-market.example.ini', args.binary, self.reports.refresh)
        self.live = LiveControl(self.path/'control')
        self.server = ManagementServer(('127.0.0.1', 0), self.reports, self.jobs, ROOT/'web/management', self.live)
        self.url = 'http://127.0.0.1:' + str(self.server.server_port)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.process = None

    def tearDown(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            self.process.wait(timeout=5)
        if self.process and self.process.stdout:
            output = self.process.stdout.read().decode("utf8", errors="replace")
            if self.process.returncode not in (0, None):
                print("管理测试子进程退出：", self.process.returncode, output[-1000:])
            self.process.stdout.close()
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)
        self.jobs.close()
        self.temp.cleanup()

    def request(self, path, data=None, headers=None):
        settings = {'Origin': self.url, 'X-Control-Token': self.server.token}
        settings.update(headers or {})
        payload = json.dumps(data).encode() if data is not None else None
        with urlopen(Request(self.url+path, payload, headers=settings), timeout=10) as response:
            return json.load(response)

    def test_http_report_and_boundaries(self):
        boot = self.request('/api/bootstrap')
        run = next(r for r in boot['runs'] if r['title']=='2026-05-11-to-15-historical-market-verified')
        detail = self.request('/api/runs/'+run['id'])
        original = json.loads((ROOT/'docs/reports/2026-05-11-to-15-historical-market-verified/engine-summary.json').read_text(encoding='utf8'))
        self.assertEqual(detail['summary'], original)
        self.assertEqual(detail['orders']['total'], 43)
        self.assertEqual(detail['fills']['total'], 40)
        for path, payload, headers in [('/api/refresh', {}, {'Origin':'http://invalid.example'}),
                                      ('/api/refresh', {}, {'X-Control-Token':'wrong'}),
                                      ('/api/live', None, {'Host':'invalid.example'})]:
            with self.assertRaises(HTTPError) as error:
                self.request(path, payload, headers)
            self.assertEqual(error.exception.code, 403)
        with self.assertRaises(HTTPError) as error:
            self.request('/reports/'+run['id']+'/../../../../AGENTS.md')
        self.assertEqual(error.exception.code, 404)
        with self.assertRaises(HTTPError):
            self.request('/api/live/command', dict(action='exit',reason='未连接测试',request_id='missing'))

    def test_config_units_and_rejection(self):
        values = self.jobs.defaults()['values']
        values['initial_yuan'] = '1500000.00'
        values['borrowed_yuan'] = '1500000.00'
        values['rate_percent'] = '3'
        values['end'] = values['start']
        settings = self.jobs.validate(values)
        self.jobs.prepare('units-check', settings)
        account = simple_config(self.path/'runs/units-check/account.cfg')
        self.assertEqual(account['initial_cents'], '150000000')
        self.assertEqual(account['annual_rate'], '0.03')
        with self.assertRaises(ValueError):
            self.jobs.validate(dict(values, borrowed_yuan='1500001'))
        with self.assertRaises(ValueError):
            self.jobs.validate(dict(values, depth='6'))

    def test_control_roundtrip(self):
        self.process = subprocess.Popen([str(args.binary.resolve()), '--management-harness', str(self.path/'control')],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        snapshot = wait_for(lambda:self.request('/api/live'), lambda s:s.get('ready'))
        self.assertEqual(snapshot['epoch'], '123456789012345678')
        self.assertTrue(snapshot['paused'])

        def command(action):
            current = self.request('/api/live')
            data = dict(action=action, epoch=current['epoch'], cycle=current['cycle'],
                        reason='管理链路自动验收，无外部柜台', request_id=str(uuid.uuid4()))
            submitted = self.request('/api/live/command', data)
            # 重复HTTP请求不重复生成交易核心命令。
            duplicate = self.request('/api/live/command', data)
            self.assertEqual(submitted['id'], duplicate['id'])
            result = wait_for(lambda:self.request('/api/live'),
                              lambda s:any(c['id']==submitted['id'] and c['status'] in ('completed','failed','rejected') for c in s['commands']))
            reply = next(c for c in result['commands'] if c['id']==submitted['id'])
            self.assertEqual(reply['status'], 'completed', reply)
            return result

        command('resume')
        wait_for(lambda:self.request('/api/live'), lambda s:s['active_orders']==1)
        command('pause')
        command('cancel')
        snapshot = command('exit')
        self.assertEqual(snapshot['positions'], [0,0,0])
        self.assertEqual(self.process.wait(timeout=5), 0)
        recovered = LiveControl(self.path/'control').snapshot()
        self.assertEqual(len(recovered['commands']), 4)
        self.assertFalse(recovered['connected'])
        self.assertTrue(all(c['status']=='completed' for c in recovered['commands']))


unittest.main(verbosity=2)
