"""直接启动策略CLI，验证交易员报告、真实回报去重和原始轨迹兼容性。"""
import pathlib
import subprocess
import sys
import tempfile

single, portfolio, replay, fixture_directory = sys.argv[1:]
fixtures = pathlib.Path(fixture_directory)


def run(executable, path, option=None):
    arguments = [executable]
    if option:
        arguments.append(option)
    arguments.append(str(path))
    return subprocess.run(arguments, capture_output=True, text=True, encoding="utf-8", timeout=8)


reports = {}
for folder, executable in [("p1", single), ("p3", portfolio), ("", replay)]:
    for path in sorted((fixtures / folder).glob("*.events")):
        first = run(executable, path)
        second = run(executable, path, "--report")
        trace = run(executable, path, "--trace")
        assert first.returncode == second.returncode == trace.returncode == 0, (path.name, first.stderr)
        assert first.stdout == second.stdout, path.name
        assert "OFFLINE SIMULATION" in first.stdout
        assert first.stdout.startswith("============================================================\nTEST CASE:")
        for field, label in [("TEST", "TEST CASE"), ("WHY", "Why needed"), ("USE_CASE", "Trading situation"), ("EXPECTED", "Expected")]:
            marker = "# " + field + ": "
            description = next(line[len(marker):] for line in path.read_text(encoding="utf-8").splitlines() if line.startswith(marker))
            assert label + ": " + description in first.stdout
        assert "Expected describes the test goal, not a passed result" in first.stdout
        if folder:
            assert "RUN SUMMARY" in first.stdout
            assert "EVENT input=" not in first.stdout and "EXPECT" not in first.stdout
        assert "_TRACE 1" in trace.stdout and "RUN SUMMARY" not in trace.stdout
        assert "TEST CASE:" not in trace.stdout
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

# 决策解释来自核心触发分支，涵盖相反方向、跨日阈值及非价差退出。
assert "4000 + 110 - 100 - 4005 = 5 points" in normal
assert "Compare: 5 >= 5 -> MET" in normal
assert "4004 - (4000 + 103.5 - 99) = -0.5 points" in normal
assert "Compare: -0.5 >= -0.5 -> MET" in normal
assert normal.index("OPEN CHECK") < normal.index("ORDER #1 |")
assert normal.index("CLOSE CHECK") < normal.index("ORDER #4 |")
reverse = reports["buy_synthetic.events"]
assert "4005 - (4000 + 100 - 100) = 5 points" in reverse
assert "4000 + 106.5 - 101 - 4006 = -0.5 points" in reverse
repair = reports["repair_then_exit.events"]
assert "Compare: 2.8 < 3 -> NOT MET" in repair
assert "Compare: 3 >= 3 -> MET" in repair
assert "REPAIR RECHECK AFTER CANCEL" in repair
assert "EXIT REASON: explicit EXIT request" in repair
assert "EXIT REASON: reverse spread" not in repair
overnight = reports["overnight_exit.events"]
assert "EXIT THRESHOLD UPDATED: -0.5 -> -1 points" in overnight
assert "Compare: -1 >= -1 -> MET" in overnight
forced = reports["forced_exit_unavailable.events"]
assert "EXIT REASON: second holding day or later: forced-exit time reached" in forced
assert "Session time >= configured cutoff 14:50:00" in forced
assert "EXIT REASON: reverse spread" not in forced
account = reports["competition_and_risk.events"]
assert "(10 + 0 + 30 + 30) / equity 100 x 100 = 70% <= 80% -> WITHIN LIMIT" in account
assert "(90 + 0 + 0 + 0) / equity 100 x 100 = 90% > 80% -> LIMIT BREACHED" in account
assert "EXIT REASON: account margin limit breached" in account
assert "EXIT REASON: explicit account STOP request" in account
assert "EXIT REASON: opening submission was not sent or has an unknown outcome" in reports["unknown_submission.events"]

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
    # 未提供说明的自定义脚本不得套用同名内置用例的目的或预期。
    custom = pathlib.Path(directory) / "sell_synthetic.events"
    custom.write_text("P0 1\n0 INTENT 1 1 1 101 buy open 3\n", encoding="utf-8")
    custom_result = run(replay, custom)
    assert custom_result.returncode == 0, custom_result.stderr
    assert "TEST CASE: Custom scenario" in custom_result.stdout
    assert "Why needed: Not specified in this scenario." in custom_result.stdout
    opening = source.split("2000000 FILL", 1)[0]
    partial = source.split("2000000 FILL 2", 1)[0]
    holding = source.split("4000000 BOOK", 1)[0]
    decision_cases = [
        (partial + "502000000 ADVANCE\n", ["EXIT REASON: opening / repair observation deadline reached", "502 ms >= deadline 502 ms"]),
        (holding + "4000000 RISK 0\n", ["EXIT REASON: risk permission withdrawn"]),
        (opening + "2000000 UPDATE 2 rejected 0 3\n", ["EXIT REASON: opening order rejected"]),
        (holding + "2000000000 BOOK 1 2 2000000000 1000000 1 1 1030 10 1 1035 10\n",
         ["Calculation unavailable: stale", "UNFINISHED / RECOVERY REQUIRED"]),
    ]
    repair_prefix = (fixtures / "p1" / "repair_then_exit.events").read_text(encoding="utf-8").split("3000000 BOOK", 1)[0]
    decision_cases.append((repair_prefix +
        "3000000 BOOK 1 2 3000000 1000000 1 1 1078 10 1 1088 10\n" +
        "4000000 BOOK 1 3 4000000 1000000 1 1 1078 10 1 1088 10\n",
        ["Distinct quote observations: 2/2", "exit after two unsuccessful observations", "EXIT REASON: repair spread check failed"]))
    depth = source.split("1000000 EXPECT", 1)[0].replace(
        "BOOK 1 1 1000000 1000000 1 1 1100 10 1 1110 10",
        "BOOK 1 1 1000000 1000000 1 2 1100 1 1090 2 1 1110 10")
    depth = depth.replace('simulation_only top_only', 'simulation_only depth_5')
    decision_cases.append((depth, ["4000 + 109.3333 - 100 - 4005 = 4.3333 points", "depth-weighted averages", "NO TRADES / NO ACTIVE COMBINATIONS"]))
    for scenario, fragments in decision_cases:
        path.write_text(scenario, encoding="utf-8")
        result = run(single, path)
        assert result.returncode == 0, result.stderr
        for fragment in fragments:
            assert fragment in result.stdout, (fragment, result.stdout)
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

print("测试目的与报告：10份脚本、双周期收益、未核对归零、重复成交、跨日、异常和CLI模式通过")
