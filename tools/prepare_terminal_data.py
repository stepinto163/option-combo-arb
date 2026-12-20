"""复制选定交易日到运行策略的主机，逐文件校验，不改写原始盘口。"""

import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import shutil


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def prepare(source, target, first, last):
    source, target = source.resolve(), target.resolve()
    if source == target or source in target.parents:
        raise ValueError("目标必须在原始数据目录之外")
    original = json.loads(
        (source / "pull_summary.json").read_text(encoding="utf-8-sig")
    )
    days = {
        day: rows
        for day, rows in original["rows_per_day"].items()
        if first <= day <= last
    }
    if not days or first not in days or last not in days:
        raise ValueError("起止日期没有完整源数据")
    files = sorted(
        path for path in source.glob("*/*/*.csv") if path.parent.name in days
    )
    if not files:
        raise ValueError("未找到选定日期的CSV")
    records = []
    for path in [source / "contracts.csv", *files]:
        relative = path.relative_to(source)
        output = target / relative
        output.parent.mkdir(parents=True, exist_ok=True)
        expected = digest(path)
        if output.exists():
            if digest(output) != expected:
                raise ValueError("目标已有不同内容：" + str(relative))
        else:
            temporary = output.with_suffix(".copying")
            shutil.copyfile(path, temporary)
            if digest(temporary) != expected:
                raise ValueError("复制校验失败：" + str(relative))
            temporary.replace(output)
        records.append(
            {"path": str(relative), "bytes": output.stat().st_size, "sha256": expected}
        )
    metadata = dict(original)
    metadata.update(
        rows_per_day=days,
        trading_days=len(days),
        files=len(files),
        rows=sum(days.values()),
        weeks=len({path.parent.parent.name for path in files}),
        date_start=datetime.strptime(first, "%Y%m%d").date().isoformat(),
        date_end=datetime.strptime(last, "%Y%m%d").date().isoformat(),
        bytes=sum(x["bytes"] for x in records),
        notes=["终端跨系统功能验证子集；原始CSV内容未变更"],
    )
    (target / "pull_summary.json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2), encoding="utf8"
    )
    evidence = {
        "days": list(days),
        "csv_files": len(files),
        "rows": sum(days.values()),
        "files": records,
    }
    (target / "transfer-check.json").write_text(
        json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf8"
    )
    print(
        json.dumps(
            {key: evidence[key] for key in ("days", "csv_files", "rows")},
            ensure_ascii=False,
        )
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--target", required=True, type=Path)
    parser.add_argument("--from", dest="first", required=True)
    parser.add_argument("--through", required=True)
    args = parser.parse_args()
    prepare(args.source, args.target, args.first, args.through)
