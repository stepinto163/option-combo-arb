"""本机Web接口；只开放报告、固定历史任务及绑定的策略管理目录。"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
from pathlib import Path
import secrets
from urllib.parse import unquote, urlsplit


class ManagementServer(ThreadingHTTPServer):
    daemon_threads = True
    def __init__(self, address, reports, jobs, assets, live):
        self.reports, self.jobs, self.assets, self.live = reports, jobs, Path(assets), live
        self.token = secrets.token_urlsafe(32)
        super().__init__(address, Handler)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def setup(self):
        super().setup()
        self.connection.settimeout(15)

    def send_bytes(self, body, mime, status=200):
        self.send_response(status)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('X-Frame-Options', 'SAMEORIGIN')
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def json(self, data, status=200):
        self.send_bytes(json.dumps(data, ensure_ascii=False, allow_nan=False).encode('utf8'),
                        'application/json; charset=utf-8', status)

    def authorized(self, mutation=False):
        allowed = {f'127.0.0.1:{self.server.server_port}', f'localhost:{self.server.server_port}'}
        if self.headers.get('Host') not in allowed:
            raise PermissionError('只允许本机地址访问')
        if mutation:
            origin = self.headers.get('Origin', '')
            if origin not in {'http://' + host for host in allowed}:
                raise PermissionError('控制请求来源不匹配')
            if not secrets.compare_digest(self.headers.get('X-Control-Token', ''), self.server.token):
                raise PermissionError('控制会话已过期，请刷新页面')

    def do_GET(self):
        try:
            self.authorized()
            path = unquote(urlsplit(self.path).path)
            if path == '/api/bootstrap':
                return self.json(dict(token=self.server.token, runs=self.server.reports.list(),
                                      defaults=self.server.jobs.defaults()))
            if path == '/api/jobs':
                return self.json(self.server.jobs.snapshot())
            if path == '/api/live':
                return self.json(self.server.live.snapshot())
            if path.startswith('/api/runs/'):
                return self.json(self.server.reports.detail(path.split('/')[-1]))
            if path.startswith('/reports/'):
                _, _, key, relative = path.split('/', 3)
                file = self.server.reports.report_file(key, relative)
            else:
                relative = 'index.html' if path == '/' else path.lstrip('/')
                file = (self.server.assets/relative).resolve()
                if not file.is_relative_to(self.server.assets.resolve()) or file.name not in {'index.html','app.js','style.css','charts.js'}:
                    raise KeyError('页面不存在')
            return self.send_bytes(file.read_bytes(), (mimetypes.guess_type(str(file))[0] or 'application/octet-stream') + '; charset=utf-8')
        except PermissionError as error:
            self.json({'error': str(error)}, 403)
        except (KeyError, FileNotFoundError) as error:
            self.json({'error': str(error)}, 404)
        except Exception as error:
            self.json({'error': str(error)}, 400)

    def do_POST(self):
        try:
            self.authorized(mutation=True)
            length = int(self.headers.get('Content-Length', '0'))
            if length <= 0 or length > 32768:
                raise ValueError('请求大小无效')
            data = json.loads(self.rfile.read(length))
            path = urlsplit(self.path).path
            if path == '/api/refresh':
                result = self.server.reports.refresh()
            elif path == '/api/jobs':
                result = self.server.jobs.start(data['request_id'], data['parameters'])
            elif path.startswith('/api/jobs/') and path.endswith('/stop'):
                result = self.server.jobs.stop(path.split('/')[3])
            elif path == '/api/live/command':
                result = self.server.live.command(data)
            else:
                raise KeyError('操作不存在')
            self.json(result, 202)
        except PermissionError as error:
            self.json({'error': str(error)}, 403)
        except (ValueError, KeyError, ArithmeticError) as error:
            self.json({'error': str(error)}, 400)
        except Exception as error:
            self.json({'error': str(error)}, 500)
