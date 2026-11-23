"""真实CLI离线链路：脚本盘口→策略→通道动作→显式回报/对账→最终状态。"""
import hashlib
import pathlib
import subprocess
import sys
import tempfile

executable = sys.argv[1]
fixtures = pathlib.Path(sys.argv[2])


def run(path):
    return subprocess.run([executable, "--trace", str(path)], capture_output=True, timeout=5)


for path in sorted(fixtures.glob("*.events")):
    first = run(path)
    second = run(path)
    assert first.returncode == second.returncode == 0, (path.name, first.stderr, first.stdout[-2000:])
    assert first.stdout == second.stdout, path.name
    if path.name == "unknown_submission.events":
        assert b"END state=canceling_open gate=recovering locked=1 submits=2 cancels=2" in first.stdout
    else:
        assert b"END state=idle gate=trading locked=0" in first.stdout
        assert b"VERIFY_REQUEST" in first.stdout
    if path.name == "partial_exit.events":
        assert b"order=7 instrument=102 side=buy offset=close_today quantity=1 price=1100" in first.stdout
        assert b"order=8 instrument=103 side=sell offset=close_today quantity=3 price=980" in first.stdout
        assert b"result=duplicate" in first.stdout
    print(path.name, "sha256=" + hashlib.sha256(first.stdout).hexdigest())

valid = (fixtures / "sell_synthetic.events").read_text(encoding="utf-8")
prefix = valid.split("0 RISK 1")[0]
invalid = [
    "", "P1 2\n", "P1 1\nRUN\n",
    valid.replace("simulation_only", "production"),
    valid.replace("FEES 1 2 3 4 5 6\n", ""),
    valid.replace("CONTRACT 2 103 put 1", "CONTRACT 2 103 put 2"),
    prefix + "-1 ADVANCE\n", prefix + "2 ADVANCE\n1 ADVANCE\n",
    prefix + "0 RISK 2\n", prefix + "0 ADVANCE extra\n",
    valid.replace("6000000 EXPECT idle trading 0", "6000000 EXPECT holding trading 0"),
    prefix + "0 NEXT_SUBMIT unknown\n",
]
with tempfile.TemporaryDirectory() as directory:
    path = pathlib.Path(directory) / "invalid.events"
    for source in invalid:
        path.write_text(source, encoding="utf-8")
        result = run(path)
        assert result.returncode != 0 and result.stderr, source
    assert run(pathlib.Path(directory) / "missing.events").returncode == 2
print("P1完整CLI回放、确定性及错误输入检查通过")
