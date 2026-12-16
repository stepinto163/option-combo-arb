"""生成回撤归因浏览器版；图片和交互入口保留在对应事件旁，不修改回测。"""
import html
from pathlib import Path
import re

from exit_schedule_comparison import render_html


def main():
    output = Path('docs/reports/2025-drawdown-diagnosis')
    lines = (output / 'report.md').read_text(encoding='utf-8').splitlines()
    replacements = {}
    prepared = []
    for number, line in enumerate(lines):
        match = re.fullmatch(r'(!?)\[([^\]]+)\]\(([^)]+)\)', line)
        if not match:
            prepared.append(line)
            continue
        image, label, path = match.groups()
        label, path = html.escape(label), html.escape(path, quote=True)
        token = f'DOCUMENT_RESOURCE_{number}'
        if image:
            resource = f'<figure><a href="{path}"><img src="{path}" alt="{label}" loading="lazy"></a><figcaption>{label}（点击查看原尺寸）</figcaption></figure>'
        else:
            resource = f'<p><a href="{path}">{label}</a></p>'
        replacements[f'<p>{token}</p>'] = resource
        prepared.append(token)
    render_html(output, prepared, [])
    page = output / 'report.html'
    text = page.read_text(encoding='utf-8').replace('IM2512退出规则对照', '2025年大额回撤原因与退出结果')
    for token, resource in replacements.items():
        text = text.replace(token, resource)
    text = text.replace('</style>', 'figure{margin:24px 0}figure img{display:block;width:100%;height:auto;border:1px solid #d9dfe5;box-sizing:border-box}figcaption{font-size:14px;color:#425466;margin-top:8px}</style>')
    page.write_bytes(text.encode('utf-8'))
    print('Drawdown explanation: HTML, charts and adjacent interactive links ready')


if __name__ == '__main__':
    main()
