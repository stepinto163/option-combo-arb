"""将已有回撤归因Markdown生成浏览器版，保留证据链接，不重算或更改回测。"""
from pathlib import Path
import re
from exit_schedule_comparison import render_html


def main():
    output = Path('docs/reports/2025-drawdown-diagnosis')
    lines = (output/'report.md').read_text(encoding='utf-8').splitlines()
    links = []
    for line in lines:
        match = re.fullmatch(r'\[([^\]]+)\]\(([^)]+)\)', line)
        if match:
            links.append(match.groups())
    render_html(output, lines, links)
    page = output/'report.html'
    text = page.read_text(encoding='utf-8').replace('IM2512退出规则对照', '2025年大额回撤原因与退出结果')
    page.write_bytes(text.encode('utf-8'))
    print('Drawdown explanation: HTML and Markdown ready')


if __name__ == '__main__':
    main()
