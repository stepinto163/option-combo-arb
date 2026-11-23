"""直接启动策略CLI，验证交易员报告、真实回报去重和原始轨迹兼容性。"""
import pathlib
import subprocess
import sys
import tempfile

single, portfolio, fixture_directory = sys.argv[1:]
fixtures = pathlib.Path(fixture_directory)


def run(executable, path, option=None):
    arguments = [executable]
    if option:
        arguments.append(option)
    arguments.append(str(path))
    return subprocess.run(arguments, capture_output=True, text=True, encoding="utf-8", timeout=8)


reports = {}
for folder, executable in [("p1", single), ("p3", portfolio)]:
    for path in sorted((fixtures / folder).glob("*.events")):
        first = run(executable, path)
        second = run(executable, path, "--report")
        trace = run(executable, path, "--trace")
        assert first.returncode == second.returncode == trace.returncode == 0, (path.name, first.stderr)
        assert first.stdout == second.stdout, path.name
        assert "OFFLINE SIMULATION" in first.stdout
        assert "RUN SUMMARY" in first.stdout
        assert "EVENT input=" not in first.stdout and "EXPECT" not in first.stdout
        assert "_TRACE 1" in trace.stdout and "RUN SUMMARY" not in trace.stdout
        reports[path.name] = first.stdout

normal = reports["sell_synthetic.events"]
assert "BUY 1 FUTURE @ 4005 | OPEN" in normal
assert "SELL 3 CALL @ 110 | OPEN" in normal
assert "BUY 3 PUT @ 100 | OPEN" in normal
assert "Position: Future +1 | Call -3 | Put +3" in normal
assert "Gross realized P&L: 1350 " in normal
assert "Latest-cycle fees: 53 raw fixture fee units" in normal
assert "synthetic minus future: 5 points" in normal
assert "Gross realized P&L: 1350 " in reports["buy_synthetic.events"]
assert "Gross realized P&L: -500 " in reports["repair_then_exit.events"]
assert "Gross realized P&L: -1100 " in reports["partial_exit.events"]
assert "DUPLICATE - not counted again" in reports["partial_exit.events"]
assert "Applied fill reports: 8" in reports["partial_exit.events"]
assert "CLOSE YESTERDAY" in reports["overnight_exit.events"]
assert "20261123 10:30:00" in reports["overnight_exit.events"]
assert "Gross realized P&L: 1200 " in reports["overnight_exit.events"]
for name in ["unknown_submission.events", "forced_exit_unavailable.events"]:
    report = reports[name]
    assert "UNFINISHED / RECOVERY REQUIRED" in report
    assert "Gross realized P&L: not finalized" in report
    assert "FLAT AND VERIFIED" not in report
assert "OUTCOME UNKNOWN; keep reservation, do not resend" in reports["unknown_submission.events"]
assert "Position: Future +1 | Call -3 | Put +3" in reports["forced_exit_unavailable.events"]
assert "exit deadline missed=YES" in reports["forced_exit_unavailable.events"]
assert "[ACCOUNT] ALERT:" in reports["forced_exit_unavailable.events"]
assert "[Combination 1] ALERT:" not in reports["forced_exit_unavailable.events"]
deadline_alert = "[20261123 14:55:00][ACCOUNT] ALERT:"
assert reports["forced_exit_unavailable.events"].count(deadline_alert) == 1

# 第二周期使用新的真实输入身份，检验汇总包含全部周期而不是仅最后一轮。
source = (fixtures / "p1" / "sell_synthetic.events").read_text(encoding="utf-8")
body = source.split("RUN\n", 1)[1]
second_cycle = []
for line in body.splitlines():
    if not line or line.startswith("#"):
        continue
    fields = line.split()
    fields[0] = str(int(fields[0]) + 10_000_000)
    operation = fields[1]
    if operation == "FILL":
        fields[2] = str(int(fields[2]) + 6)
        fields[3] = str(int(fields[3]) + 6)
    elif operation == "VERIFY":
        fields[2] = "2"
        fields[3] = str(int(fields[3]) + 14)
    elif operation == "BOOK":
        fields[3] = str(int(fields[3]) + 2)
        fields[4] = str(int(fields[4]) + 10_000_000)
    elif operation == "EXPECT_ACTIONS":
        fields[2] = str(int(fields[2]) + 6)
    second_cycle.append(" ".join(fields))

with tempfile.TemporaryDirectory() as directory:
    path = pathlib.Path(directory) / "scenario.events"
    path.write_text(source + "\n".join(second_cycle) + "\n", encoding="utf-8")
    result = run(single, path)
    assert result.returncode == 0, result.stderr
    assert "Gross realized P&L: 2700 " in result.stdout
    assert "FUTURE: bought 2, sold 2" in result.stdout
    # 没有最终核对时，即使持仓归零也不能显示完成或已确认收益。
    path.write_text(source.split("6000000 VERIFY", 1)[0], encoding="utf-8")
    result = run(single, path)
    assert result.returncode == 0, result.stderr
    assert "FLAT / AWAITING VERIFICATION" in result.stdout
    assert "Gross realized P&L: not finalized" in result.stdout
    assert "FLAT AND VERIFIED" not in result.stdout
    for executable, prefix in [(single, "P1 1\nRUN\n"), (portfolio, "P3_SIM 1 production\n")]:
        path.write_text(prefix, encoding="utf-8")
        result = run(executable, path)
        assert result.returncode != 0 and result.stderr
        assert "RUN SUMMARY" not in result.stdout
        assert run(executable, path, "--unknown").returncode == 2
        assert run(executable, pathlib.Path(directory) / "missing.events").returncode == 2

print("交易员报告：8种场景、双周期收益、未核对归零、重复成交、跨日、异常和CLI模式通过")
