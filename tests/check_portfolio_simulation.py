"""P3完整CLI仿真链路与确定性检查，不连接外部服务。"""
import hashlib
import pathlib
import subprocess
import sys
import tempfile

executable, directory = sys.argv[1:]
fixtures = pathlib.Path(directory)


def run(path):
    return subprocess.run([executable, "--trace", str(path)], capture_output=True, timeout=8)


for path in sorted(fixtures.glob("*.events")):
    first, second = run(path), run(path)
    assert first.returncode == second.returncode == 0, (path.name, first.stderr, first.stdout[-2500:])
    assert first.stdout == second.stdout, path.name
    if path.name == "competition_and_risk.events":
        assert b"END active=0 gate=trading reduce_only=1 final_incomplete=0 submits=12 cancels=0" in first.stdout
        submissions = [line for line in first.stdout.splitlines() if line.startswith(b"SUBMIT ")]
        assert all(b"strategy=3 " in line for line in submissions[:3])
        assert all(b"strategy=8 " in line for line in submissions[3:6])
    elif path.name == "overnight_exit.events":
        assert b"END active=0 gate=trading reduce_only=0 final_incomplete=0 submits=6 cancels=0" in first.stdout
        assert first.stdout.count(b"offset=close_yesterday") == 3
        assert b"fee_version=2" in first.stdout
    else:
        assert b"END active=1 gate=recovering reduce_only=1 final_incomplete=1 submits=3 cancels=0" in first.stdout
        assert b"offset=close_yesterday" not in first.stdout
    print(path.name, "sha256=" + hashlib.sha256(first.stdout).hexdigest())

prefix = "P3_SIM 1 synthetic_p3_v1\n"
invalid = [
    "", "P3_SIM 2 synthetic_p3_v1\n", "P3_SIM 1 production\n",
    prefix + "20261120 34200 -1 ADVANCE\n",
    prefix + "20261120 34200 1 UNKNOWN\n",
    prefix + "20261120 86400 1 ADVANCE\n",
    prefix + "20261123 34200 1 ADVANCE\n",
    prefix + "20261120 34200 1 ADVANCE extra\n",
    prefix + "20261120 34200 1 EXPECT_ACCOUNT 1 0 0 0\n",
    prefix + "20261123 34200 1 ROLL 2\n",
    prefix + "20261120 34200 1 NEXT_SUBMIT unknown\n",
]
with tempfile.TemporaryDirectory() as directory:
    path = pathlib.Path(directory) / "invalid.events"
    for source in invalid:
        path.write_text(source, encoding="utf-8")
        result = run(path)
        assert result.returncode != 0 and result.stderr, source
    assert run(pathlib.Path(directory) / "missing.events").returncode == 2
print("P3账户竞争、风控、跨日和错误输入CLI检查通过")
