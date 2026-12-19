"""真实单日历史回归：开启/关闭桌面事件桥不能改变策略交易和资金结果。"""

import argparse
import configparser
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from management.jobs import Jobs

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--binary", type=Path, required=True)
parser.add_argument("--template", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=False)
jobs = Jobs(ROOT, args.output, args.template, args.binary, lambda: None)
values = jobs.defaults()["values"]
values["end"] = values["start"]
for label, enabled in [("plain", False), ("terminal", True)]:
    path = jobs.prepare(label, jobs.validate(values))
    config = configparser.ConfigParser(interpolation=None)
    config.read(path, encoding="utf8")
    config["replay"].update(
        terminal_enabled=str(enabled).lower(),
        start_paused="false",
        pause_on_order="false",
        speed="0",
    )
    with path.open("w", encoding="utf8") as out:
        config.write(out)
    with (path.parent / "verify.log").open("w", encoding="utf8") as log:
        subprocess.run(
            [str(args.binary.resolve()), "--config", str(path)],
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=180,
        )
first = args.output / "plain/output"
second = args.output / "terminal/output"
files = sorted(p.name for p in first.iterdir() if p.suffix in (".csv", ".json"))
assert files
for name in files:
    assert (first / name).read_bytes() == (second / name).read_bytes(), name
print(json.dumps({"status": "passed", "compared_files": files}, ensure_ascii=False))
(args.output / "comparison.json").write_text(
    json.dumps({"status": "passed", "files": files}, ensure_ascii=False, indent=2),
    encoding="utf8",
)
