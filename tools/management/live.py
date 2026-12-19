"""绑定本机策略管理目录；文件只由管理线程读取/写入，交易核心通过有界队列接收。"""
import json
from pathlib import Path
import secrets
import time
import threading

ACTIONS = {'pause': 1, 'resume': 2, 'cancel': 3, 'exit': 4}


class LiveControl:
    def __init__(self, directory):
        self.directory = Path(directory).resolve() if directory else None
        self.lock = threading.Lock()
        self.requests = {}
        # 恢复最近审计，重启页面服务不重复执行同一用户请求。
        if self.directory:
            for path in sorted((self.directory/'audit').glob('*.json'), key=lambda p:p.stat().st_mtime)[-128:]:
                item = json.loads(path.read_text(encoding='utf8'))
                if item.get('request_id'):
                    self.requests[item['request_id']] = item

    def snapshot(self):
        if not self.directory or not (self.directory/'snapshot.json').exists():
            return dict(connected=False, message='未连接策略管理通道', commands=[])
        path = self.directory/'snapshot.json'
        result = json.loads(path.read_text(encoding='utf8'))
        age = max(0, time.time() - path.stat().st_mtime)
        result['connected'] = age < 3 and result.get('alive', False)
        result['age_seconds'] = round(age, 1)
        result['message'] = '策略管理通道已连接' if result['connected'] else '策略已停止或状态超过3秒未更新，禁止提交操作'
        with self.lock:
            requests = [dict(item) for item in list(self.requests.values())[-30:]]
        for item in requests:
            reply = self.directory/'replies'/(str(item['id'])+'.json')
            if reply.exists():
                item.update(json.loads(reply.read_text(encoding='utf8')))
            if not result['connected'] and item['status'] in ('submitted', 'executing'):
                item['status'] = 'unknown'
        result['commands'] = requests
        return result

    def command(self, data):
        action = data.get('action')
        if action not in ACTIONS or not isinstance(data.get('request_id'), str) or not 1 <= len(data['request_id']) <= 80:
            raise ValueError('控制命令无效')
        if not str(data.get('reason', '')).strip() or len(str(data['reason'])) > 200:
            raise ValueError('请填写操作原因（最多200字）')
        snapshot = self.snapshot()
        if not snapshot['connected'] or not snapshot.get('ready'):
            raise ValueError('策略未就绪或状态陈旧，命令未发送')
        if str(data.get('epoch')) != str(snapshot['epoch']) or str(data.get('cycle')) != str(snapshot['cycle']):
            raise ValueError('策略实例或组合已变化，请刷新后重试')
        with self.lock:
            previous = self.requests.get(data['request_id'])
            if previous:
                if previous['action'] != action:
                    raise ValueError('相同请求ID不能更改操作')
                return previous
            if len(self.requests) >= 128:
                raise ValueError('本管理目录已达128次操作，请先停止并核对策略，再使用新的运行目录')
            key = secrets.randbelow(2**52-1)+1
            item = dict(id=key, request_id=data['request_id'], action=action, status='submitted', reason=str(data['reason']),
                        created=time.strftime('%Y-%m-%d %H:%M:%S'), epoch=snapshot['epoch'], cycle=snapshot['cycle'])
            inbox = self.directory/'inbox'
            inbox.mkdir(exist_ok=True)
            if len(list(inbox.glob('*.cmd'))) >= 16:
                raise ValueError('命令队列已满，请等待执行结果')
            # 原子发布完整命令；有效期10秒、绑定实例和周期，拒绝旧页面操作新仓。
            content = f"{key} {ACTIONS[action]} {snapshot['epoch']} {snapshot['cycle']} {int(time.time()*1000)+10000}\n"
            pending = inbox/(str(key)+'.tmp')
            pending.write_text(content, encoding='ascii')
            audit = self.directory/'audit'
            audit.mkdir(exist_ok=True)
            (audit/(str(key)+'.json')).write_text(json.dumps(item,ensure_ascii=False),encoding='utf8')
            pending.replace(inbox/(str(key)+'.cmd'))
            self.requests[data['request_id']] = item
            return item
