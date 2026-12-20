"""易达公开测试环境交易验证；凭据只从供应商公开手册读取。"""
import argparse
import datetime as dt
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import pymupdf

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / 'external/ydClient_1_502_53_98/ydClient/ydAPI_c++'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute-public-demo', action='store_true', required=True)
    parser.add_argument('--binary', type=Path, required=True)
    args = parser.parse_args()
    output = ROOT / 'build/yd-public-execution'
    output.mkdir(parents=True, exist_ok=True)
    (output / 'log').mkdir(exist_ok=True)
    with pymupdf.open(SDK / 'yd_c++_api_programming_guide.pdf') as document:
        match = re.search(r'AuthCode=([a-zA-Z0-9]+)', document[1].get_text())
    if not match:
        raise RuntimeError('公开测试手册缺少授权字段')
    with tempfile.TemporaryFile() as secret:
        secret.write((match.group(1) + '\n').encode('ascii'))
        secret.seek(0)
        process = subprocess.Popen([str(args.binary.resolve()), '--execute-public-demo'],
                                   cwd=output, stdin=secret, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            raw, _ = process.communicate(timeout=140)
        except subprocess.TimeoutExpired:
            if os.name == 'nt':
                subprocess.run(['taskkill','/PID',str(process.pid),'/T','/F'],timeout=10,capture_output=True)
            else:
                process.kill()
            raw, _ = process.communicate(timeout=5)
            print('执行超时，不能证明本次订单和持仓已结束，需核对测试账户。')
    lines = [line for line in raw.decode('utf-8', errors='replace').splitlines() if line.startswith('EXECUTION_')]
    lines.append(f'PROCESS_EXIT {process.returncode}')
    report = '\n'.join(lines) + '\n'
    (output / 'result.txt').write_text(report, encoding='utf-8')
    stamp = dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    (output / f'result-{stamp}.txt').write_text(report, encoding='utf-8')
    print(report, end='')
    return process.returncode


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    raise SystemExit(main())
