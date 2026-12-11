"""安全解压2025年五个录制包并核对交易日覆盖；不展开行情到日志。"""
import argparse
import datetime as dt
import json
import shutil
import zipfile
from pathlib import Path, PurePosixPath

from evaluate_spread_parameters import digest, write_json


ARCHIVES = ('IM2503 25.1.2-25.3.19.zip', 'IM2506 25.3.20-25.6.18.zip',
            'IM2509 25.6.19-25.9.15.zip', 'IM2512 25.9.16-25.12.15.zip',
            'IM2603 25.12.16-25.12.31.zip')
EXPIRIES = {'IM2503': '2025-03-21', 'IM2506': '2025-06-20', 'IM2509': '2025-09-19',
            'IM2512': '2025-12-19', 'IM2603': '2026-03-20'}


def trading_calendar():
    """中金所2024年第74号通知；调休周末仍不开市。"""
    holidays = [('2025-01-01','2025-01-01'),('2025-01-28','2025-02-04'),
                ('2025-04-04','2025-04-06'),('2025-05-01','2025-05-05'),
                ('2025-05-31','2025-06-02'),('2025-10-01','2025-10-08')]
    spans = [(dt.date.fromisoformat(start),dt.date.fromisoformat(end)) for start,end in holidays]
    first = dt.date(2025,1,1)
    dates = [first+dt.timedelta(days=offset) for offset in range(365)]
    return {day.strftime('%Y%m%d') for day in dates
            if day.weekday()<5 and not any(start<=day<=end for start,end in spans)}


def inspect_archive(path):
    with zipfile.ZipFile(path) as archive:
        members = [item for item in archive.infolist() if not item.is_dir()]
        names = [item.filename for item in members]
        if len(names) != len(set(names)):
            raise ValueError('压缩包包含重复路径')
        for name in names:
            parts = PurePosixPath(name).parts
            if '\\' in name or ':' in name or name.startswith('/') or '..' in parts or parts[0] != path.stem:
                raise ValueError('压缩包包含越界或非预期路径')
        manifest = json.loads(archive.read(path.stem+'/pull_summary.json').decode('utf-8-sig'))
        days = sorted(manifest['rows_per_day'])
        expected_files = len(days)*61
        csvs = [name for name in names if name.endswith('.csv') and not name.endswith('/contracts.csv')]
        if manifest['files_failed'] or len(csvs) != expected_files:
            raise ValueError('源清单报告失败或日期合约文件不完整')
        return dict(archive=path.name, sha256=digest(path), segment=path.stem,
                    future=manifest['future'], days=days, rows=sum(manifest['rows_per_day'].values()),
                    files=len(csvs), bytes=sum(item.file_size for item in members),
                    expiry=EXPIRIES[manifest['future']])


def extract_archive(source, destination):
    """只写新文件；读取至EOF会验证ZIP CRC，保留原压缩包不改动。"""
    with zipfile.ZipFile(source) as archive:
        for item in archive.infolist():
            target = (destination/item.filename).resolve()
            if not target.is_relative_to(destination):
                raise ValueError('解压路径越界')
            if item.is_dir():
                target.mkdir(parents=True,exist_ok=True)
                continue
            target.parent.mkdir(parents=True,exist_ok=True)
            with archive.open(item) as reader, target.open('xb') as writer:
                shutil.copyfileobj(reader,writer,length=1024*1024)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    args = parser.parse_args()
    args.output = args.output.resolve()
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出须为空，不能覆盖已有行情')
    inventory = [inspect_archive(args.source/name) for name in ARCHIVES]
    days = [day for item in inventory for day in item['days']]
    if len(days) != len(set(days)) or set(days) != trading_calendar():
        raise ValueError('交易日存在重叠或与2025交易所日历不一致')
    if shutil.disk_usage(args.output.parent).free < sum(item['bytes'] for item in inventory)+2_000_000_000:
        raise ValueError('可用磁盘空间不足')
    args.output.mkdir(parents=True,exist_ok=True)
    evidence = dict(state='extracting',trading_days=len(days),archives=inventory,
                    calendar_source='https://www.ddqh.com/services/noticeinfo/8349.html')
    write_json(args.output/'archive-audit.json',evidence)
    for item in inventory:
        print(f"EXTRACT {item['future']} days={len(item['days'])} rows={item['rows']}",flush=True)
        extract_archive(args.source/item['archive'],args.output)
    evidence['state'] = 'extracted_crc_verified'
    write_json(args.output/'archive-audit.json',evidence)
    print(f'COMPLETE calendar_days={len(days)}',flush=True)


if __name__ == '__main__':
    main()
