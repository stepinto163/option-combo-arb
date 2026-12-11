"""给早期已加载旧核验器的批次补做流式复核，保留原运行元数据与交易文件。"""
import argparse
from pathlib import Path

from capital_report import verify_capital
from evaluate_spread_parameters import digest, read_json, write_json


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    args = parser.parse_args()
    plan = read_json(args.output/'selection.json')
    if plan['state'] != 'completed_and_independently_checked':
        parser.error('须等待全部原始运行完成')
    sources = [Path('tools/capital_report.py'),Path('tools/capital_source_quotes.py')]
    hashes = {str(path):digest(path) for path in sources}
    for period in plan['periods']:
        folder = args.output/period[0]
        metadata = read_json(folder/'run-metadata.json')
        if 'tools/capital_source_quotes.py' in metadata['source_sha256']:
            continue
        before = digest(folder/'capital-verification.json')
        verify_capital(folder,metadata)
        after = digest(folder/'capital-verification.json')
        if before != after or hashes != {str(path):digest(path) for path in sources}:
            raise ValueError('补充核验结果或核验器源码变化，须调查')
        write_json(folder/'capital-streaming-recheck.json',dict(
            state='passed_byte_identical',original_metadata_sha256=digest(folder/'run-metadata.json'),
            verifier_sources=hashes,verification_before_sha256=before,verification_after_sha256=after,
            note='原运行时源码哈希采集晚于模块导入；本记录单独证明最终流式核验，原元数据保留'))
        print(f'PASS streaming recheck {folder.name}',flush=True)


if __name__ == '__main__':
    main()
