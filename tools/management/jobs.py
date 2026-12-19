"""历史回放任务：固定程序与数据来源、独立配置、单任务、独立超时和明确终态。"""
import configparser
import copy
import datetime as dt
from decimal import Decimal
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading
import time
import uuid


def simple_config(path):
    values = {}
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        line = line.split('#', 1)[0].strip()
        if line:
            key, value = line.split('=', 1)
            values[key.strip()] = value.strip()
    return values


def write_json(path, data):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding='utf8')
    temporary.replace(path)


# 页面只改这些业务参数；程序路径、账户环境与数据路径由启动命令固定。
FIELDS = {
    'open_points': ('strategy', 'open_threshold_points', 0, 100000, False),
    'exit_points': ('strategy', 'exit_threshold_points', -100000, 100000, False),
    'repair_points': ('strategy', 'repair_threshold_points', 0, 100000, False),
    'depth': ('strategy', 'quote_depth', 1, 5, True),
    'initial_yuan': ('account', 'initial_cents', 1, 100000000, False),
    'borrowed_yuan': ('account', 'borrowed_cents', 0, 100000000, False),
    'rate_percent': ('account', 'annual_rate', 0, 100, False),
    'units': ('account', 'max_batch_units', 1, 100, True),
    'latency_us': ('simulation', 'latency_us', 1, 5000000, True),
    'loss_weight': ('simulation', 'loss_weight', 0, 100, False),
    'seed': ('simulation', 'seed', 0, 4294967295, True),
}


class Jobs:
    def __init__(self, project, directory, template, binary, refresh):
        self.project, self.directory = Path(project).resolve(), Path(directory).resolve()
        self.template, self.binary = Path(template).resolve(), Path(binary).resolve()
        self.refresh = refresh
        self.directory.mkdir(parents=True, exist_ok=True)
        self.lock = threading.Lock()
        self.items, self.process, self.active = {}, None, None
        self.closed = False
        self.worker = None
        self.base = configparser.ConfigParser(interpolation=None)
        self.base.read(self.template, encoding='utf-8-sig')
        self._load_template()
        for file in sorted(self.directory.glob('*/job.json'))[-50:]:
            item = json.loads(file.read_text(encoding='utf8'))
            if item['status'] in ('queued', 'running', 'stopping'):
                item['status'] = 'unknown'
                item['message'] = '上次管理服务非正常结束；需独立确认旧回放已停止'
            self.items[item['id']] = item

    def _load_template(self):
        mode = self.base['runtime']
        if (mode['mode'], mode['market_channel'], mode['execution_channel']) != ('historical', 'historical', 'simulated'):
            raise ValueError('GUI第一版只接受历史市场配置')
        if any(section.startswith('channel.') for section in self.base.sections()):
            raise ValueError('历史配置不能包含真实柜台连接信息')
        for section, names in {'replay': ('data_root', 'universe'), 'strategy': ('config', 'entry_filter'),
                               'account': ('config',)}.items():
            for name in names:
                if self.base[section].get(name):
                    path = Path(self.base[section][name])
                    self.base[section][name] = str((self.template.parent/path).resolve())
        self.strategy = simple_config(Path(self.base['strategy']['config']))
        self.account = simple_config(Path(self.base['account']['config']))
        self.manifest = json.loads((Path(self.base['replay']['data_root'])/'pull_summary.json').read_text(encoding='utf-8-sig'))
        self.days = sorted(self.manifest['rows_per_day'])

    def defaults(self):
        values = {'start': self.base['replay']['from'], 'end': self.base['replay']['through']}
        for field, (section, key, minimum, maximum, integer) in FIELDS.items():
            source = self.strategy if section == 'strategy' else self.account if section == 'account' else self.base['simulation']
            number = Decimal(source[key])
            if field in ('initial_yuan', 'borrowed_yuan'):
                number /= 100
            if field == 'rate_percent':
                number *= 100
            values[field] = str(int(number)) if integer else str(number)
        return dict(values=values, days=self.days, binary_ready=self.binary.is_file(),
                    dataset=Path(self.base['replay']['data_root']).name,
                    dynamic=bool(self.base['strategy'].get('entry_filter')))

    def validate(self, supplied):
        if set(supplied) != set(FIELDS) | {'start', 'end'}:
            raise ValueError('参数缺失或含不支持的字段')
        values = dict(supplied)
        for field, (_, _, minimum, maximum, integer) in FIELDS.items():
            number = Decimal(str(values[field]))
            if not number.is_finite() or not minimum <= number <= maximum or (integer and number != int(number)):
                raise ValueError('参数超出范围：' + field)
            if field.endswith('_points') and number * 10 != int(number * 10):
                raise ValueError('点差须精确到0.1点')
            if field.endswith('_yuan') and number * 100 != int(number * 100):
                raise ValueError('资金须精确到分')
            values[field] = str(int(number)) if integer else str(number)
        if values['start'] not in self.days or values['end'] not in self.days or values['start'] > values['end']:
            raise ValueError('起止日期须是本数据集内的交易日，且开始不晚于结束')
        if Decimal(values['borrowed_yuan']) > Decimal(values['initial_yuan']):
            raise ValueError('借款不能超过账户本金')
        if self.base['strategy'].get('entry_filter'):
            raise ValueError('滚动规则表须与参数重新生成；本版页面只启动固定阈值回放')
        return values

    def snapshot(self):
        with self.lock:
            return copy.deepcopy(list(reversed(list(self.items.values())))[0:30])

    def start(self, request_id, supplied):
        uuid.UUID(request_id)
        values = self.validate(supplied)
        with self.lock:
            for item in self.items.values():
                if item.get('request_id') == request_id:
                    if item['parameters'] != values:
                        raise ValueError('同一请求ID不能用于不同参数')
                    return copy.deepcopy(item)
            if self.closed or self.active or any(item['status'] == 'unknown' for item in self.items.values()):
                raise ValueError('已有回放运行或上次任务状态未知，请先核对')
            if not self.binary.is_file():
                raise ValueError('未找到统一启动器，请先按运行文档编译')
            key = dt.datetime.now().strftime('%Y%m%d-%H%M%S') + '-' + uuid.uuid4().hex[:6]
            item = dict(id=key, request_id=request_id, parameters=values, status='queued',
                        created=dt.datetime.now().isoformat(timespec='seconds'), message='准备独立配置', lines=[])
            self.items[key], self.active = item, key
        # 文件与子进程由后台任务处理，HTTP受理不等于启动成功或回放完成。
        self.worker = threading.Thread(target=self._run, args=(key,), daemon=True)
        self.worker.start()
        return copy.deepcopy(item)

    def update(self, key, **changes):
        with self.lock:
            self.items[key].update(changes)
            data = copy.deepcopy(self.items[key])
        if (self.directory/key).exists():
            write_json(self.directory/key/'job.json', data)

    def prepare(self, key, values):
        folder = self.directory/key
        folder.mkdir()
        settings = copy.deepcopy(self.base)
        strategy, account = dict(self.strategy), dict(self.account)
        for field, (section, name, *_) in FIELDS.items():
            number = Decimal(values[field])
            if field.endswith('_yuan'):
                number = int(number * 100)
            if field == 'rate_percent':
                number /= 100
            target = strategy if section == 'strategy' else account if section == 'account' else settings['simulation']
            target[name] = str(number)
        # 简洁表单明确采用全天固定平仓目标；不暗中保留旧的分时放宽值。
        for name in ('exit_1030_points', 'exit_1330_points', 'exit_1430_points'):
            strategy[name] = values['exit_points']
        for name, data in [('strategy', strategy), ('account', account)]:
            path = folder/(name+'.cfg')
            path.write_text(''.join(f'{k}={v}\n' for k, v in data.items()), encoding='utf8')
            settings[name]['config'] = str(path)
        settings['strategy']['exit_mode'] = 'spread-only'
        settings['runtime']['state_directory'] = str(folder/'state')
        settings['replay'].update(output=str(folder/'output'), **{'from': values['start'], 'through': values['end']})
        path = folder/'runtime.ini'
        with path.open('w', encoding='utf8') as stream:
            settings.write(stream)
        return path

    def _run(self, key):
        try:
            values = self.items[key]['parameters']
            config = self.prepare(key, values)
            with self.lock:
                stopped = self.closed or self.items[key]['status'] == 'stopping'
                if not stopped:
                    self.items[key]['status'] = 'running'
            if stopped:
                self.update(key, status='canceled', message='启动前已停止，没有运行回放')
                return
            self.update(key, message='启动历史市场；完成后独立核验并生成报告')
            command = [sys.executable, str(self.project/'tools/run_historical_market.py'),
                       '--config', str(config), '--binary', str(self.binary)]
            environment = dict(os.environ, PYTHONUTF8='1', PYTHONUNBUFFERED='1')
            options = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == 'nt' else {'start_new_session': True}
            with (self.directory/key/'process.log').open('wb') as output:
                process = subprocess.Popen(command, cwd=self.project, stdout=output, stderr=subprocess.STDOUT,
                                           stdin=subprocess.DEVNULL, env=environment, **options)
                with self.lock:
                    self.process = process
                self._watch(key, process)
            self._finish(key, process.returncode)
        except Exception as error:
            self.update(key, status='failed', message=str(error)[:700])
        finally:
            with self.lock:
                self.active, self.process = None, None
            self.refresh()

    def _watch(self, key, process):
        deadline = time.monotonic() + self.base.getint('replay', 'wall_timeout_seconds', fallback=900) + 300
        while process.poll() is None:
            with self.lock:
                stopping = self.items[key]['status'] == 'stopping'
            if stopping or time.monotonic() > deadline:
                self.terminate(process)
                if not stopping:
                    self.update(key, status='timed_out', message='回放或报告超时，结果未验收')
                break
            self.read_progress(key)
            time.sleep(.5)
        process.wait(timeout=10)
        self.read_progress(key)

    def read_progress(self, key):
        path = self.directory/key/'process.log'
        with path.open('rb') as source:
            source.seek(max(0, path.stat().st_size - 16000))
            lines = source.read().decode('utf8', errors='replace').splitlines()[-45:]
        self.update(key, lines=[line[:800] for line in lines])

    def _finish(self, key, code):
        current = self.items[key]['status']
        if current == 'stopping':
            self.update(key, status='canceled', message='已停止回放进程；未完成结果保留，不表示交易平仓', exit_code=code)
        elif current != 'timed_out':
            state = self.directory/key/'output/run-metadata.json'
            verified = state.exists() and json.loads(state.read_text(encoding='utf8')).get('state') == 'completed_and_independently_checked'
            success = code == 0 and verified
            self.update(key, status='completed' if success else 'failed', exit_code=code,
                        message='回放与独立核验完成，可在历史结果中查看' if success else '运行失败或独立核验未完成，请查看日志')

    @staticmethod
    def terminate(process):
        if process.poll() is not None:
            return
        if os.name == 'nt':
            subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True, timeout=10)
        else:
            os.killpg(process.pid, signal.SIGTERM)
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)

    def stop(self, key):
        with self.lock:
            if key != self.active or self.items[key]['status'] not in ('queued', 'running', 'stopping'):
                raise ValueError('任务没有运行，无需停止')
            self.items[key]['status'] = 'stopping'
            return copy.deepcopy(self.items[key])

    def close(self):
        with self.lock:
            self.closed = True
            process = self.process
            if self.active:
                self.items[self.active]['status'] = 'stopping'
        if process:
            self.terminate(process)
        if self.worker:
            self.worker.join(timeout=15)
