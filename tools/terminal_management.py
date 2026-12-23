"""独立终端管理服务：历史市场进程、持续事件及带身份的核心控制。"""

from __future__ import annotations
import argparse
import configparser
import copy
import json
import math
import os
from pathlib import Path
import secrets
import subprocess
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

from management.jobs import Jobs, write_json
from management.terminal_yd import YdTestProfile


class TerminalService:
    """服务拥有子进程生命周期，桌面断开不会停止历史运行。"""

    def __init__(
        self,
        project: Path,
        directory: Path,
        template: Path,
        binary: Path,
        yd_template=None,
    ):
        self.directory = directory.resolve()
        self.directory.mkdir(parents=True, exist_ok=True)
        self.jobs = Jobs(
            project, self.directory / "runs", template, binary, lambda: None
        )
        self.binary = binary.resolve()
        self.yd = YdTestProfile(yd_template) if yd_template else None
        self.lock = threading.RLock()
        self.runs = {}
        self.active = None
        self.sequence = 0
        access = self.directory / "access.json"
        if access.exists():
            self.token = json.loads(access.read_text(encoding="utf8"))["token"]
        else:
            self.token = secrets.token_urlsafe(32)
            write_json(access, {"token": self.token})
            if os.name != "nt":
                access.chmod(0o600)
        # 服务重启不能将旧进程误当停止；未知状态禁止再启动，保留独立核对。
        for path in sorted((self.directory / "runs").glob("*/terminal-run.json")):
            item = json.loads(path.read_text(encoding="utf8"))
            if item["status"] in ("starting", "running", "stopping"):
                item["status"] = "unknown"
            self.runs[item["id"]] = item
        self.worker = None

    def defaults(self):
        result = self.jobs.defaults()
        result.update(
            schema=1,
            modes=["historical"],
            market_channels=["historical"],
            execution_channels=["simulated"],
        )
        result["values"].update(
            mode="historical",
            market_channel="historical",
            execution_channel="simulated",
            account="SIM-150W",
            speed=600,
            start_paused=False,
            pause_on_order=False,
        )
        if self.yd:
            result["modes"].append("yd_test_execution")
            result["yd_values"] = self.yd.defaults()
            result["yd_description"] = (
                f"供应商公共测试001 / {self.yd.exchange} / {self.yd.symbol} / 一档行情、单手执行验收；非五档策略测试。最长120秒后自动清理。"
            )
        return result

    def state(self):
        with self.lock:
            runs = copy.deepcopy(list(self.runs.values())[-30:])
        for item in runs:
            item["snapshot_age_s"] = max(0, time.time() - item.get("heartbeat", 0))
        return {"active": self.active, "runs": runs}

    def start(self, body):
        request_id = str(uuid.UUID(body["request_id"]))
        profile = dict(body["profile"])
        mode = profile.get("mode")
        if mode == "yd_test_execution":
            if not self.yd:
                raise ValueError("服务端未配置易达公共测试档案")
            account = "YD-PUBLIC-001"
            values = None
        else:
            account, speed, paused, breakpoint, values = self._historical_parameters(
                profile
            )
        with self.lock:
            for item in self.runs.values():
                if item["request_id"] == request_id:
                    if item["profile"] != body["profile"]:
                        raise ValueError("重复请求ID参数不同")
                    return copy.deepcopy(item)
            if self.active or any(r["status"] == "unknown" for r in self.runs.values()):
                raise ValueError("已有运行或未知进程，请先核对")
            key = time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:8]
            if mode == "yd_test_execution":
                config = self.yd.prepare(self.directory / "runs" / key, profile)
            else:
                config = self.jobs.prepare(key, values)
                settings = configparser.ConfigParser(interpolation=None)
                settings.read(config, encoding="utf8")
                settings["replay"].update(
                    terminal_enabled="true",
                    start_paused=str(paused).lower(),
                    pause_on_order=str(breakpoint).lower(),
                    speed=str(speed),
                )
                with config.open("w", encoding="utf8") as stream:
                    settings.write(stream)
            # 先让同一个C++配置解析器校验实际落盘配置，再启动运行。
            check = subprocess.run(
                [str(self.binary), "--config", str(config), "--check-config"],
                capture_output=True,
                text=True,
                encoding="utf8",
                timeout=15,
            )
            if check.returncode:
                raise ValueError("核心配置校验失败：" + check.stderr.strip()[:400])
            item = dict(
                id=key,
                request_id=request_id,
                profile=body["profile"],
                account=account,
                mode=mode,
                management=str(self.yd.state / "management")
                if mode == "yd_test_execution"
                else None,
                status="starting",
                snapshot={},
                replies={},
                config=str(config),
                output=str(config.parent / "output"),
            )
            self.runs[key], self.active = item, key
            self._save(item)
            self.worker = threading.Thread(target=self._run, args=(key,), daemon=True)
            self.worker.start()
            return copy.deepcopy(item)

    def _historical_parameters(self, profile):
        if (
            profile.pop("mode"),
            profile.pop("market_channel"),
            profile.pop("execution_channel"),
        ) != ("historical", "historical", "simulated"):
            raise ValueError("运行环境或通道不匹配")
        account = profile.pop("account")
        if (
            not isinstance(account, str)
            or not 1 <= len(account) <= 40
            or any(not (c.isascii() and (c.isalnum() or c in "-_")) for c in account)
        ):
            raise ValueError("模拟账户标识无效")
        speed = profile.pop("speed")
        paused, breakpoint = profile.pop("start_paused"), profile.pop("pause_on_order")
        if (
            type(speed) not in (int, float)
            or not math.isfinite(speed)
            or not 0 <= speed <= 100000
            or type(paused) is not bool
            or type(breakpoint) is not bool
        ):
            raise ValueError("回放速度或暂停参数无效")
        if paused or breakpoint:
            raise ValueError("历史回测默认连续运行，旧启动暂停/首单断点配置已停用，请更新终端配置")
        return account, speed, paused, breakpoint, self.jobs.validate(profile)

    def _save(self, item):
        write_json(self.directory / "runs" / item["id"] / "terminal-run.json", item)

    def stop_replay(self, body):
        """按运行身份幂等停止历史市场；不提供实盘进程终止接口。"""
        request_id = str(uuid.UUID(body["request_id"]))
        with self.lock:
            item = self.runs[body["run"]]
            if item["mode"] != "historical":
                raise ValueError("停止回测仅适用于历史模拟环境")
            if item["status"] in ("completed", "stopped", "failed"):
                return {"status": item["status"], "message": "本轮已结束，原记录保留"}
            if self.active != item["id"] or item["status"] not in ("starting", "running", "stopping"):
                raise ValueError("所选运行不是可停止的当前历史回放")
            if item["status"] != "stopping":
                folder = Path(item["output"]) / "terminal"
                folder.mkdir(parents=True, exist_ok=True)
                write_json(folder / "stop.request", {"request_id": request_id})
                item.update(status="stopping", stop_requested_at=time.time())
                self._save(item)
            return {"status": "submitted", "message": "正在停止回测并保存当前结果；不会自动平仓"}

    def _run(self, key):
        item = self.runs[key]
        folder = Path(item["config"]).parent
        process = None
        reader = None
        try:
            with (folder / "core.log").open("w", encoding="utf8") as log:
                process = subprocess.Popen(
                    [str(self.binary), "--config", item["config"]]
                    + (
                        ["--execute-public-test"]
                        if item.get("mode") == "yd_test_execution"
                        else []
                    ),
                    cwd=folder,
                    stdout=log,
                    stderr=subprocess.STDOUT,
                    creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
                )
                with self.lock:
                    item.update(status="stopping" if item["status"] == "stopping" else "running", pid=process.pid)
                    self._save(item)
                deadline = time.monotonic() + self.jobs.base.getint(
                    "replay", "wall_timeout_seconds", fallback=900
                )
                if item.get("mode") == "yd_test_execution":
                    deadline = (
                        time.monotonic() + int(item["profile"]["trading_seconds"]) + 70
                    )
                path = Path(item["output"]) / "terminal/events.jsonl"
                while True:
                    if reader is None and path.exists():
                        reader = path.open("rb")
                    if reader:
                        with self.lock:
                            while True:
                                offset = reader.tell()
                                line = reader.readline()
                                if not line.endswith(b"\n"):
                                    reader.seek(offset)
                                    break
                                event = json.loads(line)
                                if event["type"] == "snapshot":
                                    item["snapshot"] = event
                                    item["heartbeat"] = time.time()
                                elif event["type"] == "replay_stopped":
                                    item["stop_confirmed"] = True
                                elif event["type"] == "reply":
                                    item["replies"][event["id"]] = event
                    if process.poll() is not None:
                        # 再读一次EOF后的剩余完整行，不能丢失最后归零快照。
                        if reader:
                            for line in reader:
                                event = json.loads(line)
                                if event["type"] == "snapshot":
                                    item["snapshot"] = event
                                elif event["type"] == "replay_stopped":
                                    item["stop_confirmed"] = True
                                elif event["type"] == "reply":
                                    item["replies"][event["id"]] = event
                        break
                    if item.get("stop_requested_at") and time.time() - item["stop_requested_at"] > 30:
                        raise TimeoutError("停止回测超过30秒，终止模拟进程；部分结果保留，未正常完成收尾")
                    if time.monotonic() >= deadline:
                        process.kill()
                        process.wait(timeout=10)
                        raise TimeoutError(
                            "运行超过墙上时间上限；保留未平仓与未完成控制"
                        )
                    time.sleep(0.05)
                with self.lock:
                    item.update(
                        status=("stopped" if item.get("stop_confirmed") else "completed") if process.returncode == 0 else "failed",
                        exit_code=process.returncode,
                    )
        except Exception as error:
            if process and process.poll() is None:
                process.kill()
                process.wait(timeout=10)
            with self.lock:
                item.update(status="failed", error=str(error))
        finally:
            if reader:
                reader.close()
            with self.lock:
                self._save(item)
                self.active = None

    def events(self, key, cursor):
        with self.lock:
            if key not in self.runs:
                raise ValueError("未知运行")
            path = Path(self.runs[key]["output"]) / "terminal/events.jsonl"
        if cursor < 0:
            raise ValueError("事件游标无效")
        if not path.exists():
            return {"cursor": 0, "events": []}
        result = []
        with path.open("rb") as stream:
            if cursor > path.stat().st_size:
                raise ValueError("事件游标超出日志")
            if cursor:
                stream.seek(cursor - 1)
                if stream.read(1) != b"\n":
                    raise ValueError("事件游标不是完整事件边界")
            stream.seek(cursor)
            for _ in range(1000):
                offset = stream.tell()
                line = stream.readline()
                if not line.endswith(b"\n"):
                    stream.seek(offset)
                    break
                result.append(json.loads(line))
                if stream.tell() - cursor >= 1_000_000:
                    break
            return {"cursor": stream.tell(), "events": result}

    def control(self, body):
        key = body["run"]
        request_id = str(uuid.UUID(body["request_id"]))
        actions = {
            "pause": 1,
            "resume": 2,
            "cancel": 3,
            "exit": 4,
            "speed": 7,
        }
        if body["action"] not in actions:
            raise ValueError("不支持的操作")
        with self.lock:
            item = self.runs[key]
            folder = Path(item["config"]).parent
            audit = folder / ("command-" + request_id + ".json")
            if audit.exists():
                original = json.loads(audit.read_text(encoding="utf8"))
                if original["request"] != body:
                    raise ValueError("重复命令ID参数不同")
                return original
            is_yd = item.get("mode") == "yd_test_execution"
            if body["action"] == "speed":
                speed = body.get("speed")
                if is_yd or type(speed) not in (int, float) or not math.isfinite(speed) or not 0 <= speed <= 100000:
                    raise ValueError("回放速度仅用于历史环境，范围0—100000；0为最快")
            snapshot = item["snapshot"]
            if (
                item["status"] != "running"
                or not snapshot
                or time.time() - item.get("heartbeat", 0) > 3
            ):
                raise ValueError("核心未运行或状态已过期，禁止发送控制")
            if (
                str(body["epoch"]) != snapshot["epoch"]
                or (body["action"] != "speed" and str(body["session"]) != snapshot["session"])
            ):
                raise ValueError("界面会话已过期，请等待最新快照")
            if self.sequence >= 4096:
                raise ValueError("管理命令容量已满")
            self.sequence += 1
            command_id = self.sequence
            result = {"id": str(command_id), "status": "submitted", "request": body}
            # 先持久化请求身份，再原子发布；提交绝不等同于执行完成。
            write_json(audit, result)
            directory = (
                Path(item["management"]) / "inbox"
                if is_yd
                else Path(item["output"]) / "terminal/commands"
            )
            path = directory / (str(command_id) + ".tmp")
            if is_yd:
                payload = f"{command_id} {actions[body['action']]} {snapshot['epoch']} {snapshot['session']} {int(time.time() * 1000) + 10000}\n"
            else:
                payload = f"{command_id} {snapshot['epoch']} {snapshot['session']} {actions[body['action']]} {int(time.time() * 1000) + 10000}\n"
            if body["action"] == "speed":
                payload = payload.rstrip("\n") + f" {body['speed']}\n"
            path.write_text(
                payload,
                encoding="ascii",
            )
            path.replace(path.with_suffix(".cmd"))
            return result


class Handler(BaseHTTPRequestHandler):
    server_version = "OptionArbManagement/1"

    def log_message(self, *_):
        pass

    def send_json(self, code, data):
        payload = json.dumps(data, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(payload)

    def dispatch(self):
        service = self.server.service
        if not secrets.compare_digest(
            self.headers.get("Authorization", ""), "Bearer " + service.token
        ):
            self.send_json(401, {"error": "管理身份验证失败"})
            return
        if self.headers.get("Origin"):
            self.send_json(403, {"error": "此接口供桌面终端使用，不接受浏览器跨站请求"})
            return
        route = urlsplit(self.path)
        try:
            if self.command == "GET":
                query = parse_qs(route.query)
                if route.path == "/api/defaults":
                    result = service.defaults()
                elif route.path == "/api/state":
                    result = service.state()
                elif route.path == "/api/events":
                    result = service.events(
                        query["run"][0], int(query.get("cursor", ["0"])[0])
                    )
                else:
                    raise ValueError("未知接口")
            elif self.command == "POST":
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 65536:
                    raise ValueError("请求大小无效")
                body = json.loads(self.rfile.read(size))
                if route.path == "/api/start":
                    result = service.start(body)
                elif route.path == "/api/control":
                    result = service.control(body)
                elif route.path == "/api/stop-replay":
                    result = service.stop_replay(body)
                else:
                    raise ValueError("未知接口")
            else:
                raise ValueError("方法不支持")
            self.send_json(200, result)
        except (
            ValueError,
            KeyError,
            TypeError,
            OSError,
            subprocess.SubprocessError,
        ) as error:
            self.send_json(400, {"error": str(error)[:500]})

    do_GET = dispatch
    do_POST = dispatch


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--project", type=Path, default=Path(__file__).resolve().parents[1]
    )
    parser.add_argument("--directory", type=Path)
    parser.add_argument("--template", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument(
        "--yd-template", type=Path, help="仅服务端保存的供应商公共测试配置"
    )
    parser.add_argument("--port", type=int, default=8787)
    args = parser.parse_args()
    project = args.project.resolve()
    directory = args.directory or project / "build/terminal-service"
    binary = args.binary or project / (
        "build/channels/Debug/option_arb_live.exe"
        if os.name == "nt"
        else "build/historical/option_arb_live"
    )
    service = TerminalService(
        project,
        directory,
        args.template or project / "configs/replay-market.example.ini",
        binary,
        args.yd_template,
    )
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.service = service
    connection_path = directory / "connection.local.json"
    write_json(
        connection_path,
        {"url": f"http://127.0.0.1:{args.port}", "token": service.token},
    )
    if os.name != "nt":
        connection_path.chmod(0o600)
    print(
        f"管理服务已监听127.0.0.1:{args.port}；远程使用SSH隧道。连接配置：{directory / 'connection.local.json'}",
        flush=True,
    )
    server.serve_forever()


if __name__ == "__main__":
    main()
