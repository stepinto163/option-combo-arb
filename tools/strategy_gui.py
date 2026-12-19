"""本机策略工作台：浏览历史结果、运行历史市场、连接显式启用的策略管理通道。"""
import argparse
from pathlib import Path
import sys
from management.reports import Reports
from management.jobs import Jobs
from management.live import LiveControl
from management.http import ManagementServer


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=8765)
    parser.add_argument('--binary', type=Path, default=root/('build/channels/Debug/option_arb_live.exe' if sys.platform=='win32' else 'build/historical/option_arb_live'))
    parser.add_argument('--replay-config', type=Path, default=root/'configs/replay-market.example.ini')
    parser.add_argument('--runs-root', type=Path, default=root/'build/gui/runs')
    parser.add_argument('--reports-root', type=Path, default=root/'docs/reports')
    parser.add_argument('--live-state', type=Path, help='绑定策略state_directory下的management目录')
    args = parser.parse_args()
    if not 1024 <= args.port <= 65535:
        parser.error('端口范围1024—65535')
    reports = Reports([args.reports_root, args.runs_root])
    jobs = Jobs(root, args.runs_root, args.replay_config, args.binary, reports.refresh)
    server = ManagementServer(('127.0.0.1',args.port), reports, jobs, root/'web/management', LiveControl(args.live_state))
    print(f'策略工作台 http://127.0.0.1:{args.port} / 历史任务与策略控制分离', flush=True)
    try:
        server.serve_forever(poll_interval=.2)
    except KeyboardInterrupt:
        pass
    finally:
        jobs.close()
        server.server_close()


if __name__ == '__main__':
    main()
