"""验证真实命令行文件链路；仅离线功能用例，不执行性能测量。"""
import hashlib
import pathlib
import subprocess
import sys
import tempfile

executable = sys.argv[1]
fixtures = pathlib.Path(sys.argv[2])


def run(path):
    return subprocess.run([executable, "--trace", str(path)], capture_output=True, timeout=5)


for filename in ("cancel_race.events", "unknown_timeout.events"):
    first = run(fixtures / filename)
    second = run(fixtures / filename)
    assert first.returncode == second.returncode == 0, (first.stderr, second.stderr)
    assert first.stdout == second.stdout, "相同输入产生不同输出"
    assert b"result=blocked" in first.stdout
    if filename == "cancel_race.events":
        assert b"result=duplicate" in first.stdout and b"result=stale" in first.stdout
        assert b"intent_totals=3,0,0" in first.stdout
    else:
        assert first.stdout.count(b"result=expired") == 1
        assert b"time=20 timer=1:2 result=expired" in first.stdout
    print(filename, "sha256=" + hashlib.sha256(first.stdout).hexdigest())

invalid_cases = [
    "", "P0 2\n", "P0 1\n-1 ADVANCE\n", "P0 1\n2 ADVANCE\n1 ADVANCE\n",
    "P0 1\n0 UNKNOWN\n", "P0 1\n0 ADVANCE extra\n", "P0 1\n0 ORDER 1\n",
    "P0 1\n18446744073709551616 ADVANCE\n",
    "P0 1\n0 INTENT 1 1 1 101 buy open 3\n1 EXPECT 1 1 0 2 trading\n",
]
with tempfile.TemporaryDirectory() as directory:
    path = pathlib.Path(directory) / "invalid.events"
    for source in invalid_cases:
        path.write_text(source, encoding="utf-8")
        result = run(path)
        assert result.returncode != 0 and result.stderr, source
    assert run(pathlib.Path(directory) / "missing.events").returncode == 2
print("命令行回放、重复输出、错误输入检查通过")
