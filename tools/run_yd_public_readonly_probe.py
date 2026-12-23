"""构建并验证易达公共测试环境；固定只读范围，独立子进程超时终止。"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path
import pymupdf

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / 'external/ydClient_1_502_53_98/ydClient/ydAPI_c++'
BUILD = ROOT / 'build/yd-public-readonly'
VCVARS = Path('C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Auxiliary/Build/vcvars64.bat')


def bounded_run(args, *, timeout, **kwargs):
    process = subprocess.Popen(args, **kwargs)
    try:
        output, _ = process.communicate(timeout=timeout)
        return process.returncode, output
    except subprocess.TimeoutExpired:
        # 只终止本次探针/编译进程及其子进程，不影响用户既有程序。
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)
        process.communicate(timeout=5)
        raise


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if os.name != 'nt':
        raise SystemExit('This runner validates the Windows SDK only.')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exchange', choices=['SHFE', 'CFFEX'], default='SHFE')
    args = parser.parse_args()
    global BUILD
    BUILD = BUILD / args.exchange.lower()
    BUILD.mkdir(parents=True, exist_ok=True)
    (BUILD / 'log').mkdir(exist_ok=True)
    compile_script = BUILD / 'compile.cmd'
    compile_script.write_text(
        '@echo off\n'
        f'call "{VCVARS}" >nul\n'
        'if errorlevel 1 exit /b 1\n'
        f'cl /nologo /EHsc /std:c++17 /utf-8 /W3 /I"{SDK / "include"}" '
        f'"{ROOT / "tools/yd_public_readonly_probe.cpp"}" '
        f'/Fo"{BUILD / "probe.obj"}" /Fe"{BUILD / "probe.exe"}" '
        f'/link "{SDK / "win64/yd.lib"}"\n', encoding='utf-8')
    code, output = bounded_run(['cmd.exe', '/d', '/c', str(compile_script)], timeout=45,
                              cwd=BUILD, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print('BUILD_EXIT', code, flush=True)
    if code:
        print(output.decode('utf-8', errors='replace'))
        return code
    # 授权信息只从供应商公开示例读取，不访问用户账户配置。
    with pymupdf.open(SDK / 'yd_c++_api_programming_guide.pdf') as document:
        match = re.search(r'AuthCode=([a-zA-Z0-9]+)', document[1].get_text())
    if not match:
        raise RuntimeError('Public test AuthCode was not found in the supplied guide.')
    environment = os.environ.copy()
    environment['PATH'] = str(SDK / 'win64') + os.pathsep + environment['PATH']
    # 标准输入使用临时文件句柄，避免授权信息出现在进程命令行。
    import tempfile
    with tempfile.TemporaryFile() as auth_input:
        auth_input.write((match.group(1) + '\n').encode('ascii'))
        auth_input.seek(0)
        code, output = bounded_run([str(BUILD / 'probe.exe'), args.exchange], timeout=60, cwd=BUILD,
                                  env=environment, stdin=auth_input,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    prefixes = ('ENVIRONMENT ', 'SDK_VERSION ', 'EVENT ', 'LOGIN', 'INIT ', 'EXCHANGE ', 'SUBSCRIBE ',
                'TARGET_INSTRUMENTS ', 'CAUGHT_UP ', 'QUOTE ', 'RESULT ', 'DESTROY ', 'START_FAILED')
    # 仅保留探针业务摘要，不公开SDK采集的机器信息或原始账户流水。
    lines = [line for line in output.decode('utf-8', errors='replace').splitlines()
             if line.startswith(prefixes)]
    lines.append(f'PROCESS_EXIT {code}')
    result = '\n'.join(lines) + '\n'
    (BUILD / 'result.txt').write_text(result, encoding='utf-8')
    print(result, end='')
    return code


if __name__ == '__main__':
    raise SystemExit(main())