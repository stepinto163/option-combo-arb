"""从既有回测原始日志重新核验并生成报告，不重跑交易引擎。"""
import argparse
import json
from pathlib import Path
from backtest_week import digest, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='含run-metadata.json的既有报告目录')
    args = parser.parse_args()
    metadata = json.loads((args.output / 'run-metadata.json').read_text(encoding='utf8'))
    # 配置被改动后不能把旧成交套在新参数名下；参数实验须完整重跑。
    for filename, field in [('strategy-config.cfg', 'strategy_config_sha256'),
                            ('capital-config.cfg', 'capital_config_sha256')]:
        expected = metadata.get(field)
        if expected and digest(args.output / filename) != expected:
            parser.error(f'{filename}与运行记录不一致，请恢复原配置或新建目录重跑')
    report(args.output, metadata)
    print(f'REPORT VERIFIED: {args.output / "report.html"}')


if __name__ == '__main__':
    main()
