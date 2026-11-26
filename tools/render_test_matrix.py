"""从验收基线与证据映射生成离线矩阵；--check 检查遗漏、悬空引用和过期产物。"""
import argparse
from collections import Counter
import html
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
BASELINE = ROOT / "docs/design/03-acceptance-scenarios.md"
OUTPUT = ROOT / "docs/testing/coverage.html"
GROUPS = {"Q": "行情与信号", "O": "订单与缺腿", "R": "撤单竞态与账本", "E": "平仓与风险", "S": "恢复与运行边界"}
LABELS = {"mapped": "已有L1检查", "partial": "局部检查 / 有缺口", "missing": "尚未实现"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"重复映射键：{key}")
        result[key] = value
    return result


def source_link(reference):
    path, _, symbol = reference.partition("#")
    label = f"{Path(path).name} · {symbol}" if symbol else path
    return f'<a href="../../{html.escape(path, quote=True)}">{html.escape(label)}</a>'


def render():
    scenarios = {}
    # 后半部为历史阶段覆盖摘要，不应当作新的验收定义行。
    baseline = BASELINE.read_text(encoding="utf-8").split("## 性能证据的独立边界", 1)[0]
    for line in baseline.splitlines():
        if re.match(r"\| [QORES]\d{2} \|", line):
            fields = [field.strip() for field in line.strip("|").split("|")]
            require(len(fields) == 4, f"验收行列数错误：{line}")
            require(fields[0] not in scenarios, f"重复场景：{fields[0]}")
            scenarios[fields[0]] = fields[1:]
    require(scenarios, "未读到验收场景")
    coverage = json.loads((ROOT / "tests/coverage.json").read_text(encoding="utf-8"), object_pairs_hook=read_unique_object)
    require(set(scenarios) == set(coverage), f"基线/映射不同：缺少 {sorted(set(scenarios) - set(coverage))}；多余 {sorted(set(coverage) - set(scenarios))}")
    fixture_root = ROOT / "tests/fixtures"
    fixtures = {path.relative_to(fixture_root).as_posix(): path for path in fixture_root.rglob("*.events")}
    referenced_fixtures = set()
    counts = Counter()
    rows = []
    for identifier, (situation, expected, constraint) in scenarios.items():
        entry = coverage[identifier]
        require(set(entry) == {"checks", "fixtures", "gap"}, f"未知或缺失字段：{identifier}")
        require(isinstance(entry["gap"], str), f"缺口必须为文本：{identifier}")
        for field in ("checks", "fixtures"):
            require(isinstance(entry[field], list) and all(isinstance(item, str) for item in entry[field]), f"证据列表无效：{identifier}/{field}")
            require(len(set(entry[field])) == len(entry[field]), f"重复证据：{identifier}/{field}")
        for reference in entry["checks"]:
            path, _, symbol = reference.partition("#")
            source = (ROOT / path).resolve()
            require(source.is_relative_to(ROOT) and source.is_file() and path.startswith("tests/"), f"测试文件不存在或越界：{reference}")
            if symbol:
                content = source.read_text(encoding="utf-8")
                require(re.search(r"\bvoid\s+" + re.escape(symbol) + r"\s*\(\s*\)\s*\{", content), f"测试函数不存在：{reference}")
                require(re.search(r'"[^"\n]+"\s*,\s*' + re.escape(symbol) + r"\s*\}", content), f"函数未登记在测试列表：{reference}")
        for name in entry["fixtures"]:
            require(name in fixtures, f"脚本不存在：{name}")
            referenced_fixtures.add(name)
        has_evidence = bool(entry["checks"] or entry["fixtures"])
        require(has_evidence or entry["gap"], f"缺少证据或缺口说明：{identifier}")
        status = "missing" if not has_evidence else "partial" if entry["gap"] else "mapped"
        counts[status] += 1
        checks = "<br>".join(source_link(reference) for reference in entry["checks"]) or "—"
        scripts = "<br>".join(f'<a href="#fixture-{html.escape(name, quote=True)}">{html.escape(name)}</a>' for name in entry["fixtures"]) or "无独立事件脚本"
        gap = entry["gap"] or "已有对应离线检查；此标记不代表最新运行通过，也不证明所有条件组合已覆盖。"
        rows.append(f'''<tr data-status="{status}" data-group="{identifier[0]}">
<th scope="row">{identifier}<small>{GROUPS[identifier[0]]}</small></th>
<td>{html.escape(situation)}<details><summary>预期结果与约束</summary><p>{html.escape(expected)}</p><small>{html.escape(constraint)}</small></details></td>
<td><span class="badge {status}">{LABELS[status]}</span><p>{html.escape(gap)}</p></td>
<td class="evidence">{checks}<hr>{scripts}</td><td>未执行</td><td>未执行</td></tr>''')
    require(referenced_fixtures == set(fixtures), f"脚本未登记到任何场景：{sorted(set(fixtures) - referenced_fixtures)}")
    cards = []
    for name, path in sorted(fixtures.items()):
        metadata = {}
        for line in path.read_text(encoding="utf-8").splitlines()[1:]:
            if not line.strip():
                continue
            if not line.lstrip().startswith("#"):
                break
            match = re.match(r"# (TEST|WHY|USE_CASE|EXPECTED): (.+)", line)
            if match:
                require(match[1] not in metadata, f"重复说明：{name}/{match[1]}")
                metadata[match[1]] = match[2]
        require(set(metadata) == {"TEST", "WHY", "USE_CASE", "EXPECTED"}, f"脚本缺少头部目的说明：{name}")
        related = ", ".join(identifier for identifier, entry in coverage.items() if name in entry["fixtures"])
        cards.append(f'''<article id="fixture-{html.escape(name, quote=True)}"><h3>{html.escape(metadata['TEST'])}</h3>
<p>{source_link('tests/fixtures/' + name)} · {related}</p>
<dl><dt>为什么需要</dt><dd>{html.escape(metadata['WHY'])}</dd><dt>交易场景</dt><dd>{html.escape(metadata['USE_CASE'])}</dd><dt>预期目的</dt><dd>{html.escape(metadata['EXPECTED'])}</dd></dl></article>''')
    summary = "".join(f'<div class="metric {status}"><strong>{counts[status]}</strong>{label}</div>' for status, label in LABELS.items())
    return TEMPLATE.replace("{{TOTAL}}", str(len(scenarios))).replace("{{FIXTURES}}", str(len(fixtures))).replace("{{SUMMARY}}", summary).replace("{{ROWS}}", "\n".join(rows)).replace("{{CARDS}}", "\n".join(cards))


TEMPLATE = '''<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>期权组合套利 · 测试覆盖矩阵</title>
<style>
:root{font-family:system-ui,sans-serif;color:#233045;background:#f4f6fa}body{margin:0;padding:32px;line-height:1.6}main{max-width:1600px;margin:auto}h1{margin:0;font-size:30px}h2{margin-top:32px}a{color:#185c9e}small{display:block;color:#586578}p{margin:8px 0}.notice{border-left:4px solid #836119;padding:12px 18px;background:#fff6df;margin:20px 0}.metrics{display:flex;gap:16px;flex-wrap:wrap}.metric{padding:14px 24px;border-radius:8px;min-width:170px}.metric strong{display:block;font-size:32px}.mapped{background:#dceaf8;color:#164c75}.partial{background:#fff0c7;color:#684b0a}.missing{background:#f9dedf;color:#8a262c}.filters{display:flex;gap:12px;flex-wrap:wrap;margin:24px 0 12px}input,select{padding:9px;font:inherit;border:1px solid #8b96a7;border-radius:4px}input{min-width:280px}.scroll{overflow:auto;background:white;border:1px solid #d9dfe8}table{border-collapse:collapse;width:100%;min-width:1180px}th,td{padding:14px;text-align:left;vertical-align:top;border-bottom:1px solid #d9dfe8}thead th{background:#e8edf5;white-space:nowrap}td:nth-child(2){width:26%}td:nth-child(3){width:27%}td:nth-child(4){width:30%}.badge{display:inline-block;padding:3px 8px;border-radius:5px;font-size:13px;font-weight:600}.evidence{font-size:13px;overflow-wrap:anywhere}hr{border:0;border-top:1px solid #e0e5ed}summary{cursor:pointer;color:#185c9e;margin-top:10px}article{background:white;border:1px solid #d9dfe8;padding:20px;margin:14px 0;border-radius:8px;scroll-margin-top:20px}dt{font-weight:600}dd{margin:0 0 8px}code{background:#e8edf5;padding:3px 6px}footer{margin:28px 0;color:#586578}[hidden]{display:none!important}@media(max-width:600px){body{padding:14px}h1{font-size:24px}input{min-width:0;width:100%}}
</style><main>
<h1>期权组合套利 · 测试覆盖矩阵</h1>
<p>{{TOTAL}} 个验收场景 · {{FIXTURES}} 份可运行事件脚本 · L1离线 / L2 CTP / L3生产独立记录</p>
<div class="notice"><strong>这是证据与缺口地图，不是测试通过率。</strong>“已有L1检查”表示已关联可执行检查；“局部检查”明确列出剩余条件。最新运行结果请看 CTest 日志。2026-11-26热点复查已完成双通道连接及独立行情登录，完整查询与报价仍未完成，<a href="../p2-ctp.md">详见连接证据</a>。新增Q11—Q15覆盖<a href="../market-data.md">高频Level-2行情契约</a>；这里的数据Level-2与验收层次L2不同。真实Level-2数据、L2业务场景和L3均未验收。模拟成交、持仓核对和资金输入不能替代真实接口验收；矩阵不是全部可能场景的穷举。</div>
<div class="metrics">{{SUMMARY}}</div>
<p><a href="../design/03-acceptance-scenarios.md">验收基线与业务规则</a> · <a href="../../tests/coverage.json">结构化证据映射</a> · <a href="#scripts">查看每份脚本的目的</a></p>
<section aria-label="覆盖筛选"><div class="filters">
<label>搜索 <input id="search" type="search" placeholder="场景编号、风险、函数或脚本名称"></label>
<label>模块 <select id="group"><option value="">全部</option><option value="Q">行情与信号</option><option value="O">订单与缺腿</option><option value="R">撤单竞态与账本</option><option value="E">平仓与风险</option><option value="S">恢复与运行边界</option></select></label>
<label>覆盖 <select id="status"><option value="">全部</option><option value="mapped">已有L1检查</option><option value="partial">局部检查 / 有缺口</option><option value="missing">尚未实现</option></select></label>
</div><p id="visible" role="status" aria-live="polite">显示 {{TOTAL}} / {{TOTAL}} 个场景</p></section>
<div class="scroll" tabindex="0" aria-label="测试覆盖矩阵，可横向滚动"><table><thead><tr><th>场景</th><th>输入 / 交易情况</th><th>L1覆盖与缺口</th><th>可执行证据 / 脚本目的</th><th>L2 CTP</th><th>L3生产</th></tr></thead><tbody>{{ROWS}}</tbody></table></div>
<h2>怎样继续扩大矩阵</h2>
<p>每次新增规则，先登记场景编号、输入和明确预期，再关联测试证据。没有证据必须保留缺口；新增脚本必须写明目的并关联场景。生成检查会拒绝遗漏编号、失效测试函数、未登记脚本以及过期页面。</p>
<p>后续按六个维度补充组合：方向（卖合成/买合成）× 阶段（开仓/补腿/持有/平仓/恢复）× 成交（零/部分/全成）× 回报顺序（正常/重复/迟到/丢失/未知）× 行情（阈值上下及相等/不足量/过期/无价）× 账户时段（资金/多组合/今昨仓/强退）。先覆盖每条资金与数量约束的边界，以及撤单期间成交等高风险交互；不能用不适用的全排列代替业务判断。</p>
<p>执行结果应另存版本、环境、运行时间、通过/失败及证据。当前页面只跟踪设计与代码映射；没有把测试函数数量当业务覆盖率，也没有把预期结果当实测结果。</p>
<h2 id="scripts">脚本为什么存在</h2><p>下列说明与实际控制台头部来自同一份事件文件，预期用于说明测试目的。</p>{{CARDS}}
<footer>维护命令：<code>python3 tools/render_test_matrix.py</code>；一致性检查：<code>python3 tools/render_test_matrix.py --check</code>。页面可直接离线打开，不依赖服务器或外部资源。</footer>
</main><script>
const rows = Array.from(document.querySelectorAll('tbody tr'));
const search = document.getElementById('search');
const group = document.getElementById('group');
const status = document.getElementById('status');
function filterRows() {
  const query = search.value.trim().toLowerCase();
  let visible = 0;
  for (const row of rows) {
    row.hidden = Boolean((group.value && row.dataset.group !== group.value) || (status.value && row.dataset.status !== status.value) || (query && !row.textContent.toLowerCase().includes(query)));
    if (!row.hidden) visible += 1;
  }
  document.getElementById('visible').textContent = `显示 ${visible} / ${rows.length} 个场景`;
}
search.addEventListener('input', filterRows);
group.addEventListener('change', filterRows);
status.addEventListener('change', filterRows);
</script></html>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="只检查映射及已生成页面，不修改文件")
    arguments = parser.parse_args()
    rendered = render()
    if arguments.check:
        require(OUTPUT.is_file() and OUTPUT.read_text(encoding="utf-8") == rendered, "矩阵页面过期，请运行 python3 tools/render_test_matrix.py")
        print("测试矩阵：基线编号、证据引用、脚本目的及生成页面一致")
    else:
        OUTPUT.parent.mkdir(parents=True, exist_ok=True)
        OUTPUT.write_text(rendered, encoding="utf-8", newline="\n")
        print(OUTPUT)


if __name__ == "__main__":
    main()
