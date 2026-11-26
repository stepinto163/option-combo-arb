"""P2真实可执行文件的离线参数/配置检查；不允许发起网络连接。"""
from pathlib import Path
import subprocess
import sys
import tempfile

binary = str(Path(sys.argv[1]).resolve())
version = sys.argv[2] if len(sys.argv) > 2 else "6.7.7"
secret = "LOCAL_TEST_PASSWORD_DO_NOT_PRINT"
config = "\n".join([
    "CTP_USER=test_user", "CTP_PASSWORD=" + secret, "CTP_BROKER_ID=test",
    "CTP_APPID=test_app", "CTP_AUTHCODE=test_auth", "CTP_TD_FRONT=tcp://127.0.0.1:12345",
    "CTP_MD_FRONT=tcp://127.0.0.1:12346", "CTP_PRODUCTION_MODE=true",
    "IGNORED_DEMO_SETTING=do_not_inherit",
])


def run(arguments, expected, fragment):
    result = subprocess.run([binary, *arguments], text=True, capture_output=True, timeout=10)
    output = result.stdout + result.stderr
    assert result.returncode == expected, (arguments[0] if arguments else "no-args", result.returncode, output)
    assert fragment in output, output
    assert secret not in output, "凭据不应出现在输出"


run(["--version"], 0, "v" + version + "_")
run(["--help"], 0, "no order/cancel/settlement-confirm calls")
run([], 2, "READ-ONLY")
run(["--trade"], 2, "READ-ONLY")
run(["--connect-read-only", "unused", "unknown", "IF2612", "IO2612-C-4000", "IO2612-P-4000"], 2, "READ-ONLY")
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "connection.env"
    path.write_text(config, encoding="utf-8")
    run(["--check-config", str(path)], 0, "connection_not_attempted")
    run(["--check-backup-config", str(path)], 1, "ERROR")
    path.write_text(config + "\nCTP_MD_BACKUP=tcp://127.0.0.1:12347\nCTP_TD_BACKUP=tcp://127.0.0.1:12348", encoding="utf-8")
    run(["--check-backup-config", str(path)], 0, "connection_not_attempted")
    for invalid in (
        config + "\nCTP_USER=duplicate",
        config.replace("CTP_USER=test_user", "CTP_USER="),
        config.replace("CTP_USER=test_user", "CTP_USER=" + "x" * 100),
        config.replace("CTP_PASSWORD=" + secret, "CTP_PASSWORD='" + secret),
        config.replace("CTP_PRODUCTION_MODE=true", "CTP_PRODUCTION_MODE=false"),
        config.replace("tcp://127.0.0.1:12345", "tcp://127.0.0.1:99999"),
        config.replace("CTP_AUTHCODE=test_auth", "UNRELATED_AUTH=test_auth"),
        config + "\nX=\x00",
    ):
        path.write_text(invalid, encoding="utf-8")
        run(["--check-config", str(path)], 1, "ERROR")
    path.unlink()
    run(["--check-config", str(path)], 1, "ERROR")
print("PASS P2 probe CLI: SDK loading, strict configuration, redaction, no implicit connection")
