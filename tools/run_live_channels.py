"""统一通道启动器的独立看门狗；自动测试需显式开关，仅转发脱敏启动摘要。"""
import argparse
import configparser
from pathlib import Path
import subprocess
import sys
import os
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', required=True, type=Path)
    parser.add_argument('--config', required=True, type=Path)
    parser.add_argument('--check-config', action='store_true')
    parser.add_argument('--execute-public-test', action='store_true')
    args = parser.parse_args()
    binary, config = args.binary.resolve(), args.config.resolve()
    command = [str(binary), '--config', str(config)]
    # 先由同一个C++解析器校验，避免Python与C++对非法配置产生不同解释。
    checked = subprocess.run(command + ['--check-config'], capture_output=True, encoding='utf-8', errors='replace', timeout=10)
    if checked.returncode or args.check_config:
        print(checked.stdout + checked.stderr, end='')
        return checked.returncode
    settings = configparser.ConfigParser(interpolation=None)
    settings.read(config, encoding='utf-8-sig')
    runtime = settings['runtime']
    automatic = runtime.get('mode') in ('yd_test_execution', 'yd_test_strategy')
    if automatic and not args.execute_public_test:
        parser.error('自动测试需要 --execute-public-test')
    if args.execute_public_test:
        command.append('--execute-public-test')
    state = Path(runtime['state_directory'])
    if not state.is_absolute():
        state = config.parent / state
    state.mkdir(parents=True, exist_ok=True)
    timeout = runtime.getint('startup_timeout_seconds', 40) + runtime.getint('observation_seconds', 15) + 15
    if automatic:
        timeout = runtime.getint('startup_timeout_seconds', 40) + settings.getint('trading', 'max_seconds', fallback=60) + 30
    if runtime.get('mode') == 'historical':
        timeout = settings.getint('replay', 'wall_timeout_seconds', fallback=900)
    uncertainty = ('simulation_incomplete=true' if runtime.get('mode') == 'historical'
                   else 'positions_unverified=true' if automatic else 'orders_sent=0')
    # SDK原始输出只进入临时文件，避免账户/机器信息混入终端摘要；正式日志由C++写出。
    with tempfile.TemporaryDirectory(prefix='option-arb-start-') as temporary:
        capture = Path(temporary) / 'sdk-output.log'
        with capture.open('wb') as raw:
            process = subprocess.Popen(command, cwd=state, stdin=subprocess.DEVNULL, stdout=raw, stderr=subprocess.STDOUT)
            with capture.open('rb') as reader:
                deadline = time.monotonic() + timeout
                pending = b''
                def output_new_lines(final=False):
                    nonlocal pending
                    pending += reader.read(65536)
                    lines = pending.split(b'\n')
                    pending = b'' if final else lines.pop()
                    for line in lines:
                        text = line.decode('utf-8', errors='replace').strip()
                        if text.startswith(('INFO service=option_arb_live ', 'ERROR service=option_arb_live ', 'DAY ')):
                            print(text, flush=True)
                    # SDK异常输出一条极长行时，不让摘要器无限积累内存。
                    if len(pending) > 65536:
                        pending = b''
                def terminate():
                    if process.poll() is None:
                        if os.name == 'nt':
                            subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True, timeout=10)
                        else:
                            process.kill()
                    process.wait(timeout=5)
                try:
                    while process.poll() is None:
                        output_new_lines()
                        if time.monotonic() >= deadline:
                            terminate()
                            output_new_lines(final=True)
                            print('ERROR service=option_arb_live component=watchdog state=timeout ' + uncertainty)
                            return 124
                        time.sleep(0.05)
                except KeyboardInterrupt:
                    terminate()
                    print('INFO service=option_arb_live component=watchdog state=interrupted ' + uncertainty)
                    return 130
                output_new_lines(final=True)
                return process.returncode



if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    raise SystemExit(main())
