import {drawChart} from './charts.js';
const $ = s => document.querySelector(s);
const esc = value =>
    String(value ?? '—')
        .replace(/[&<>"']/g, c => ({'&' : '&amp;', '<' : '&lt;', '>' : '&gt;', '"' : '&quot;', "'" : '&#39;'}[c]));
const number = value =>
    value === null || value === undefined ? '—' : Number(value).toLocaleString('zh-CN', {maximumFractionDigits : 2});
const money = value => value === null || value === undefined ? '—' : number(Number(value) / 100);
const percent = value => value === null || value === undefined ? '—' : (Number(value) * 100).toFixed(2) + '%';
const date = value => value ? String(value).replace(/^(\d{4})(\d{2})(\d{2})$/, '$1-$2-$3') : '—';
const dir = value => value === 'sell_synthetic'  ? '卖合成 + 买期货'
                     : value === 'buy_synthetic' ? '买合成 + 卖期货'
                                                 : value;
const reason = value => ({
                            spread : '反向价差达标',
                            repair_spread : '补齐价差不足',
                            manual : '人工退出',
                            schedule : '定时退出',
                            account_risk : '账户风险',
                            opening_timeout : '开仓超时',
                            repair_quotes : '补齐盘口不足',
                            repair_limit : '补齐次数上限',
                            risk_permission : '风险许可撤销',
                            account_stop : '账户停止'
                        })[value] ||
                        value || '—';
const state = {
    view : 'overview',
    runs : [],
    run : null,
    detail : null,
    defaults : null,
    token : '',
    jobs : [],
    live : null,
    orderKind : 'all',
    filter : '',
    page : 0
};
const titles = {
    overview : [ '运行总览', '历史结果、资金状态与核验结论，一处查看。' ],
    positions : [ '组合与持仓', '从组合到三条腿，核对实际数量和退出结果。' ],
    orders : [ '订单与成交', '报单、成交与撤单请求按时间排列，保留各自的含义。' ],
    decisions : [ '决策说明', '查看当时记录的价差、阈值与退出原因。' ],
    capital : [ '资金与风险', '保证金、可用资金、融资利息和估值分开显示。' ],
    replay : [ '配置与回放', '修改参数，启动独立历史任务；原始配置与报告保留。' ],
    live : [ '策略控制', '操作由策略核心执行，网页受理不等于成交或归零。' ]
};
async function api(path, body) {
    const response = await fetch(path, {
        headers : body ? {'Content-Type' : 'application/json', 'X-Control-Token' : state.token} : {},
        method : body ? 'POST' : 'GET',
        body : body ? JSON.stringify(body) : undefined
    });
    const data = await response.json();
    if (!response.ok)
        throw Error(data.error || '请求失败');
    return data;
}
function error(e) {
    $('#error').textContent = e.message || String(e);
    $('#error').hidden = false;
}
function toast(text) {
    const e = document.createElement('div');
    e.className = 'notification';
    e.textContent = text;
    document.body.append(e);
    setTimeout(() => e.remove(), 3500);
}
function card(title, body, aside = '') {
    return `<section class="card"><div class="card-head"><h2>${title}</h2>${aside}</div>${body}</section>`;
}
function metric(label, value, note = '', tone = '') {
    return `<div class="metric"><div class="label">${label}</div><div class="value ${tone}">${
        value}</div><div class="note">${note}</div></div>`;
}
function badge(text, warn = false) {
    return `<span class="badge ${warn ? 'amber' : ''}">${esc(text)}</span>`;
}
function facts(pairs) {
    return `<dl class="facts">${pairs.map(([ a, b ]) => `<dt>${a}</dt><dd>${b}</dd>`).join('')}</dl>`;
}
function rawTable(headers, rows) {
    return `<div class="table-wrap"><table><thead><tr>${
        headers.map(s => `<th>${s}</th>`).join('')}</tr></thead><tbody>${
        rows.length ? rows.map(row => `<tr>${row.map(c => `<td>${c}</td>`).join('')}</tr>`).join('')
                    : `<tr><td colspan="${headers.length}" class="empty">暂无记录</td></tr>`}</tbody></table></div>`;
}
function reportLinks() {
    return (state.detail?.links || [])
        .map(name => `<a class="text-link" target="_blank" rel="noopener" href="/reports/${state.run}/${
                 encodeURIComponent(name)}">${({
                 'report.html' : '完整报告',
                 'spread-interactive.html' : '交互价差图',
                 'price-comparison.html' : '期货与合成价格',
                 'spread-candles.html' : '价差K线'
             })[name]} ↗</a>`)
        .join('　');
}
function symbol(id) {
    return esc(state.detail.symbols[String(id)] || `合约 #${id}`);
}
function fundsChart(id = 'funds-chart', available = false) {
    const d = state.detail;
    setTimeout(() => {
        const root = document.getElementById(id);
        if (!root)
            return;
        const redraw = () => {
            const lines = [];
            if (document.getElementById(id + '-eq').checked)
                lines.push({key : 'equity_cents', label : '账户权益', color : '#125b9b'});
            if (document.getElementById(id + '-av').checked)
                lines.push({key : 'available_cents', label : '可用资金', color : '#b75c06', dash : '6 4'});
            drawChart(root, d.curve, lines);
        };
        document.getElementById(id + '-eq').onchange = redraw;
        document.getElementById(id + '-av').onchange = redraw;
        redraw();
    }, 0);
    return `<div class="card-body"><div class="legend"><label><input id="${
        id}-eq" type="checkbox" checked><b></b>账户权益</label><label><input id="${id}-av" type="checkbox" ${
        available ? 'checked' : ''}><b class="dash"></b>可用资金</label></div><div class="chart" id="${
        id}"></div><div class="caption">历史资金快照 · 单位：元 · 分桶保留权益极值，悬停查看具体时刻</div></div>`;
}
function overview() {
    const d = state.detail, s = d.summary, c = d.capital, m = d.metrics;
    return `<div class="metrics">${
        metric('账户净损益 · 含浮动', money(c.net_pnl_cents), '扣除已发生费用与融资利息',
               c.net_pnl_cents >= 0
                   ? 'positive'
                   : 'negative')}${metric('已实现净损益', money(m.net_realized_cents), '不含未平仓浮盈浮亏')}${
        metric('已平 / 总周期',
               `${d.cycles.rows.filter(r => r.flat_verified === '1').length} <small>/ ${s.cycles ?? '—'}</small>`,
               `期末 ${s.active ?? '—'} 组活动组合`)}${
        metric('对账检查点', d.reconciliation.checkpoints ?? '—',
               d.reconciliation.status === 'passed' ? '逐笔核对一致' : '当前报告未提供独立检查点')}</div>
<div class="grid">${card('账户权益走势', fundsChart(), badge(`${date(d.config.start)} → ${date(d.config.end)}`))}${
        card('运行与核验', `<div class="card-body">${facts([
                 [ '运行环境', badge('历史模拟') ],
                 [ '执行状态', badge(s.execution_stopped ? '已停机' : '回放结束', s.execution_stopped) ],
                 [ '期末活动组合', `${s.active ?? '—'} 组` ],
                 [ '期末在途委托', d.reconciliation.ending_active_orders ?? '未提供' ],
                 [ '资金独立核验', esc(d.capital_check.fee_interest_margin_check === 'passed' ? '已通过' : '未提供') ],
                 [
                     '完整流程状态',
                     esc(d.config.state === 'completed_and_independently_checked' ? '已完成独立核验' : '查看原报告')
                 ]
             ])}<div class="notice ${s.active ? 'warn' : ''}">${
                               s.active ? '期末仍有持仓。对账一致说明两份账一致，不表示已经平仓。'
                                        : '期末状态请结合成交、持仓和对账记录核对。'}</div></div>`)}</div>
${
        card('本次运行参数', `<div class="card-body">${facts([
                 [ '报价深度 / 到达延迟', `${s.quote_depth ?? '—'} 档 / ${number(s.latency_ms)} ms` ],
                 [
                     '开仓 / 平仓阈值', `${number(d.config.strategy_policy?.open_threshold_points)} / ${
                                            number(d.config.strategy_policy?.exit_threshold_points)} 点`
                 ],
                 [
                     '本金 / 借款年利率',
                     `${money(c.initial_cents)} 元 / ${percent(d.config.capital_policy?.annual_rate)}`
                 ],
                 [ '报单 / 撤单请求 / 成交回报', `${s.orders ?? '—'} / ${s.cancels ?? '—'} / ${s.fill_events ?? '—'}` ]
             ])}${reportLinks()}</div>`)}`;
}
function positions() {
    const d = state.detail;
    const legs =
        d.positions.rows.map(r => [symbol(r.instrument), Number(r.quantity) > 0 ? '多头' : '空头',
                                   esc(Math.abs(Number(r.quantity))), money(r.cost_cents), badge('期末持仓', true)]);
    const cycles = d.cycles.rows.map(
        r => [`<button class="row-link" data-cycle="${esc(r.session)}">周期 ${esc(r.session)} ↗</button>`,
              esc(r.strike), esc(dir(r.direction)), esc(r.units || 1),
              `${date(r.open_day)}<span class="sub">${esc(r.open_time)}</span>`,
              r.flat_verified === '1' ? `${date(r.close_day)}<span class="sub">${esc(r.close_time)}</span>` : '未平仓',
              esc(reason(r.exit_reason)), money(r.realized_gross_cents),
              badge(r.flat_verified === '1' ? '已核对归零' : '仍持仓 / 未完成', r.flat_verified !== '1')]);
    return card('期末三腿持仓', rawTable([ '合约', '方向', '手数', '剩余持仓成本（元）', '状态' ], legs)) +
           card('组合周期', rawTable(
                                [
                                    '周期', '行权价', '方向', '份数', '开仓时间', '平仓时间', '退出原因',
                                    '已实现毛收益（元）', '状态'
                                ],
                                cycles)) +
           `<div class="notice">持仓成本不是保证金。周期毛收益未扣除费用与利息；可在资金页核对账户净损益。</div>`;
}
function orderRows() {
    const d = state.detail;
    let rows = [];
    if (state.orderKind !== 'fills')
        rows.push(...d.orders.rows.map(
            r => ({...r, type : r.action === 'cancel' ? '撤单请求' : '报单', price : r.limit_points})));
    if (state.orderKind !== 'orders')
        rows.push(...d.fills.rows.map(r => ({...r, type : '成交', price : r.price_points})));
    return rows
        .sort((a, b) => String(a.day).localeCompare(String(b.day)) || String(a.time).localeCompare(String(b.time)) ||
                        String(a.type).localeCompare(String(b.type)))
        .filter(r => state.filter.startsWith('周期:')
                         ? String(r.session) === state.filter.slice(3)
                         : !state.filter ||
                               `${r.session} ${r.reference} ${d.symbols[r.instrument] || ''} ${r.type}`.includes(
                                   state.filter));
}
function orders() {
    const rows = orderRows(), start = state.page * 80, page = rows.slice(start, start + 80);
    const body = rawTable(
        [ '历史时间', '周期', '事件', '合约', '买卖 / 开平', '手数', '价格（点）', '委托编号' ],
        page.map(r => [`${date(r.day)}<span class="sub">${esc(r.time)}</span>`, esc(r.session),
                       badge(r.type, r.type === '撤单请求'), r.action === 'cancel' ? '—' : symbol(r.instrument),
                       r.action === 'cancel' ? '—'
                                             : `${r.side === 'buy' ? '买' : '卖'} / ${
                                                   r.offset === '0'   ? '开仓'
                                                   : r.offset === '1' ? '平今'
                                                                      : '平昨'}`,
                       esc(r.quantity), r.action === 'cancel' ? '—' : number(r.price), esc(r.reference)]));
    return card(
        '委托与成交时间线',
        `<div class="toolbar"><div class="segmented">${
                [[ 'all', '全部事件' ], [ 'orders', '报单 / 撤单' ], [ 'fills', '成交' ]]
                    .map(
                        ([ k, v ]) =>
                            `<button data-kind="${k}" class="${state.orderKind === k ? 'selected' : ''}">${v}</button>`)
                    .join(
                        '')}</div><input id="order-search" aria-label="筛选订单" placeholder="筛选合约、周期或委托编号" value="${
            esc(state.filter)}"></div>${body}<div class="pager"><span>${rows.length} 条 · 第 ${
            state.page + 1} 页</span><button class="secondary" data-page="-1" ${
            !state.page ? 'disabled' : ''}>上一页</button><button class="secondary" data-page="1" ${
            start + 80 >= rows.length
                ? 'disabled'
                : ''}>下一页</button></div><div class="scroll-note">报单是提交记录，撤单请求不是撤单完成；状态以独立回报与对账为准。${
            state.detail.orders.truncated || state.detail.fills.truncated
                ? '数据较多，当前载入各流水最近6000条；完整记录见报告。'
                : ''}</div>`);
}
function decisions() {
    const d = state.detail,
          kind = [ '开仓检查', '平仓检查', '补齐检查', '补齐报单', '退出决策', '阈值调整', '资金入场', '资金减仓' ];
    const rows = d.decisions.rows.map(
        r => [`${date(r.day)}<span class="sub">${esc(r.time)}</span>`, esc(r.session),
              esc(kind[Number(r.kind)] || r.kind), esc(dir(r.direction)),
              r.issue === 'valid' ? number(r.line_points) : '—', number(r.threshold_points),
              ![0, 1, 2].includes(Number(r.kind)) ? badge('不适用')
              : r.issue === 'valid'
                  ? badge(Number(r.line_points) >= Number(r.threshold_points) ? '价差达到阈值' : '价差未达到阈值')
                  : badge(({missing : '缺少有效盘口', stale : '盘口陈旧', depth : '深度不足'})[r.issue] || r.issue,
                          true),
              esc(reason(r.reason))]);
    return card(
               '双向价差与判断依据',
               `<div class="card-body"><div class="formula">Line1 = K + Call卖出均价 − Put买入均价 − Future买入均价<br>Line2 = Future卖出均价 − K − Call买入均价 + Put卖出均价</div><p class="caption">均价按本次可见深度及目标数量计算。点差达到门槛还须通过数量、资金、时效与订单状态检查。这里显示当时保留下来的决策记录，不重新推算或补造未记录的“不开仓原因”。</p>${
                   reportLinks()}</div>`) +
           card('决策记录',
                rawTable([ '时间', '周期', '决策类型', '方向', '实际价差', '门槛', '价差检查', '退出原因' ], rows));
}
// 资金拆账直接取原资金快照；名义成本、保证金与可用资金不互相替代。
function endingCapital() {
    const last = state.detail.curve.at(-1) || {};
    return card(
        '期末资金占用', `<div class="card-body">${facts([
            [ '保证金占用', money(last.margin_cents) + ' 元' ], [ '委托冻结', money(last.frozen_cents) + ' 元' ],
            [ '可用资金', money(last.available_cents) + ' 元' ],
            [ '压力情景可用资金', money(last.stress_available_cents) + ' 元' ]
        ])}</div>`);
}
function capital() {
    const d = state.detail, c = d.capital, m = d.metrics;
    return `<div class="metrics">${metric('期末账户权益', money(c.ending_equity_cents), '已包含期末估值')}${
               metric('最高实际资金占用率', percent(c.maximum_utilization), '保证金与冻结占资金比率')}${
               metric('最高压力占用率', percent(c.maximum_stress_utilization), '模型压力情景，非实际占用')}${
               metric('已计提借款利息', money(c.interest_cents), '包含空仓及非交易时段')}</div>` +
           card('资金曲线', fundsChart('capital-chart', true)) + endingCapital() +
           `<div class="grid">${
               card('账户收益拆分', `<div class="card-body">${facts([
                        [ '已实现毛收益', money(d.summary.realized_gross_cents) + ' 元' ],
                        [ '已发生费用', money(c.fee_cents) + ' 元' ], [ '融资利息', money(c.interest_cents) + ' 元' ],
                        [ '不含浮动的净损益', money(m.net_realized_cents) + ' 元' ],
                        [
                            '期末浮动损益', c.net_pnl_cents !== undefined && m.net_realized_cents !== undefined
                                                ? money(c.net_pnl_cents - m.net_realized_cents) + ' 元'
                                                : '—'
                        ],
                        [ '含浮动的净损益', money(c.net_pnl_cents) + ' 元' ]
                    ])}</div>`)}${
               card(
                   '风险与统计口径', `<div class="card-body">${facts([
                       [ '最低可用资金', money(c.minimum_available_cents) + ' 元' ],
                       [ '资金风险退出次数', c.risk_exit_triggers ?? '—' ], [ '账户收益率', percent(m.account_return) ],
                       [ '简单年化', percent(m.annualized_account_return) ], [ '日收益夏普', number(m.sharpe) ],
                       [ '日末陈旧估值天数', m.stale_day_count ?? '—' ]
                   ])}<div class="notice warn">短样本年化不是收益预测。单侧或数量不足的报价可用于指示估值，但不代表全部仓位能按该价格平掉。</div></div>`)}</div>` +
           card('独立对账记录',
                rawTable(
                    [ '日期 / 时间', '阶段', '周期', '委托 / 成交', '在途', '持仓总手数', '账户权益（元）', '结论' ],
                    d.reconciliations.rows.map(
                        r => [`${date(r.day)} ${esc(r.time)}`,
                              esc(r.stage === 'startup'       ? '启动'
                                  : r.stage === 'end_of_data' ? '期末'
                                                              : '持仓 / 归零'),
                              esc(r.session), `${esc(r.orders)} / ${esc(r.trades)}`, esc(r.active_orders),
                              esc(r.position_lots), money(r.equity_cents),
                              badge(r.status === 'passed' ? '一致' : r.status, r.status !== 'passed')])));
}
const fields = [
    [ 'open_points', '开仓点差（点）', '0.1' ], [ 'exit_points', '平仓点差（点）', '0.1' ],
    [ 'repair_points', '补齐点差（点）', '0.1' ], [ 'depth', '可见 / 可交易档数', '1' ],
    [ 'units', '每批最多份数', '1' ], [ 'initial_yuan', '账户本金（元）', '0.01' ],
    [ 'borrowed_yuan', '其中借款（元）', '0.01' ], [ 'rate_percent', '借款年利率（%）', '0.01' ],
    [ 'latency_us', '到达延迟（微秒）', '1' ], [ 'loss_weight', '损失权重', '0.1' ], [ 'seed', '固定随机种子', '1' ]
];
function replay() {
    const defaults = state.defaults;
    let values = defaults.values;
    try {
        const draft = JSON.parse(localStorage.getItem('parity-draft'));
        if (draft?.dataset === defaults.dataset)
            values = {...values, ...draft.values};
    } catch {
    }
    const dateSelect = (key, label) =>
        `<div class="field"><label for="field-${key}">${label}</label><select name="${key}" id="field-${key}">${
            defaults.days
                .map(day => `<option value="${day}" ${day === values[key] ? 'selected' : ''}>${date(day)}</option>`)
                .join('')}</select></div>`;
    return card(
               '新建历史回放',
               `<form id="replay-form"><div class="form-section"><h3>01　数据与区间</h3><div class="caption">数据集：${
                   esc(defaults.dataset)} · ${defaults.days.length} 个交易日</div><div class="form-grid">${
                   dateSelect('start', '开始日期')}${
                   dateSelect(
                       'end',
                       '结束日期')}</div></div><div class="form-section"><h3>02　策略、资金与撮合参数</h3><div class="form-grid">${
                   fields
                       .map(([ key, label, step ]) => `<div class="field"><label for="field-${key}">${
                                label}</label><input required type="number" step="${step}" name="${key}" id="field-${
                                key}" value="${esc(values[key])}"></div>`)
                       .join(
                           '')}</div><div class="notice">本表采用全天固定平仓目标，不定时强平，保留原资金风险与异常退出。点差／资金修改仅作用于本次新任务。1ms = 1000微秒。</div><div id="interest-preview" class="caption"></div>${
                   defaults.dynamic
                       ? '<div class="notice warn">当前启动模板带滚动规则表，本版暂不允许从简洁表单启动，请使用匹配规则表的命令行。</div>'
                       : ''}</div><div class="form-actions"><span class="hint">每次生成独立配置、运行记录和报告</span><button type="button" class="secondary" id="save-draft">保存配置</button><button type="submit" class="primary" ${
                   !defaults.binary_ready || defaults.dynamic ? 'disabled' : ''}>▷ 启动历史回放</button></div></form>`,
               badge('仅模拟市场')) +
           card('任务记录', '<div id="job-list"></div>');
}
const jobNames = {
    queued : '准备中',
    running : '运行中',
    stopping : '停止中',
    completed : '核验完成',
    failed : '失败',
    canceled : '已停止',
    unknown : '状态未知',
    timed_out : '已超时'
};
function renderJobs() {
    const root = $('#job-list');
    if (!root)
        return;
    root.innerHTML =
        state.jobs.length
            ? state.jobs
                  .map(job => `<div class="job"><div class="job-header"><div class="job-name">${esc(job.id)}　${
                           badge(jobNames[job.status] || job.status, job.status !== 'completed')}</div>${
                               ['queued', 'running'].includes(job.status)
                                   ? `<button class="secondary" data-stop="${esc(job.id)}">停止回放</button>`
                                   : ''}</div><p>${esc(job.message)}</p><p>${date(job.parameters.start)} → ${
                           date(job.parameters.end)} · 开 ${esc(job.parameters.open_points)} / 平 ${
                           esc(job.parameters.exit_points)} · 本金 ${number(job.parameters.initial_yuan)} 元 · 延迟 ${
                           number(job.parameters.latency_us)} μs</p>${
                               ['queued', 'running', 'stopping'].includes(job.status)
                                   ? '<div class="progress-line"><span></span></div>'
                                   : ''}<details><summary>运行日志</summary><pre>${
                           esc((job.lines || []).join('\n') || '等待日志…')}</pre></details></div>`)
                  .join('')
            : '<div class="empty">尚未从工作台启动回放。上方设置参数即可开始。</div>';
    root.querySelectorAll('[data-stop]')
        .forEach(b => b.onclick = () =>
                     confirmAction('停止历史回放', '只终止这次模拟任务，保留未完成结果；这不是实盘撤单或平仓。', false,
                                   () => api(`/api/jobs/${b.dataset.stop}/stop`, {})));
}
function live() {
    return `<div id="live-content"></div>`;
}
function renderLive() {
    const root = $('#live-content');
    if (!root)
        return;
    const s = state.live || {}, ready = s.connected && s.ready;
    const actions = [
        [ 'pause', '暂停策略', '进入观察模式：行情、回报和资金更新继续，停止自动报单、撤单和风险减仓。' ],
        [ 'resume', '继续策略', '根据当前行情、委托和持仓继续执行，仍须通过资金、行情和对账检查。' ],
        [ 'cancel', '撤销在途委托', '撤销当前在途委托。迟到成交仍须处理，策略可能按规则补报。' ],
        [ 'exit', '退出持仓组合', '停止新开并由核心处理撤单及平仓；独立对账归零后才算完成。' ]
    ];
    root.innerHTML = `<div class="connection"><strong>${esc(s.message || '读取策略状态…')}</strong>${
        badge(s.connected ? '通道在线' : '未连接', !s.connected)}${
        s.mode
            ? badge(s.mode)
            : ''}</div><div class="notice warn">操作对象是当前绑定的独立策略进程，不是上方历史报告。第一版接入统一启动器现有公共测试运行模式；生产账户自动交易尚未开放。管理服务与策略须显式绑定同一管理目录。</div><div class="metrics">${
        metric('策略实例', s.epoch ? String(s.epoch).slice(-8) : '—', '实例变化后旧操作会被拒绝')}${
        metric('新开仓开关',
               s.paused ? '已暂停'
               : ready  ? '允许'
                        : '未就绪',
               '恢复不绕过风险门禁')}${
        metric('当前三腿持仓', s.positions ? esc(s.positions.join(' / ')) : '—', '按核心已收到的独立成交累计')}${
        metric('当前在途委托', s.active_orders ?? '—', s.connected ? '状态持续刷新' : '状态未知时禁止发操作')}</div>${
        card('人工控制',
             `<div class="card-body"><div class="action-grid">${
                 actions
                     .map(([ a, t, d ]) => `<div class="action-tile"><h3>${t}</h3><p>${d}</p><button class="${
                              a === 'exit'
                                  ? 'danger'
                                  : 'secondary'}" data-command="${a}" ${!ready ? 'disabled' : ''}>${t}</button></div>`)
                     .join('')}</div></div>`)}${
        card(
            '操作回执',
            rawTable(
                [ '时间', '操作', '原因', '状态', '说明' ],
                (s.commands || [])
                    .map(
                        c =>
                            [esc(c.created), esc(actions.find(a => a[0] === c.action)?.[1] || c.action), esc(c.reason),
                             badge(
                                 ({
                                     submitted : '已提交',
                                     executing : '执行中',
                                     completed : '已完成',
                                     rejected :
                                         '已拒绝',
                                     failed :
                                         '失败',
                                     unknown :
                                         '状态未知'
                                 })[c.status] ||
                                     c.status,
                                 c.status !==
                                     'completed'),
                             esc(c.message ||
                                 '等待核心回执')])))}<div class="notice">页面显示“已提交”只代表写入控制通道；“退出完成”必须由策略独立对账确认。断线或状态超过3秒未更新时，不把历史回执冒充当前成功。</div>`;
    root.querySelectorAll('[data-command]').forEach(b => b.onclick = () => {
        const action = actions.find(a => a[0] === b.dataset.command), epoch = s.epoch, cycle = s.cycle;
        confirmAction(action[1], action[2], true,
                      reason => api('/api/live/command',
                                    {action : action[0], epoch, cycle, reason, request_id : crypto.randomUUID()}));
    });
}
function confirmAction(title, description, needsReason, callback) {
    $('#confirm-title').textContent = title;
    $('#confirm-description').textContent = description;
    $('#command-reason').hidden = !needsReason;
    $('label[for="command-reason"]').hidden = !needsReason;
    $('#command-reason').value = '';
    $('#confirm-dialog').showModal();
    $('#confirm-action').onclick = async e => {
        e.preventDefault();
        const reason = $('#command-reason').value.trim();
        if (needsReason && !reason) {
            $('#command-reason').focus();
            return;
        }
        $('#confirm-action').disabled = true;
        try {
            await callback(reason);
            $('#confirm-dialog').close();
            toast('请求已受理，请查看执行状态');
            await poll();
        } catch (e) {
            $('#confirm-dialog').close();
            error(e);
        } finally {
            $('#confirm-action').disabled = false;
        }
    };
}
function bind() {
    document.querySelectorAll('[data-cycle]').forEach(b => b.onclick = () => {
        state.filter = '周期:' + b.dataset.cycle;
        state.page = 0;
        show('orders');
    });
    document.querySelectorAll('[data-kind]').forEach(b => b.onclick = () => {
        state.orderKind = b.dataset.kind;
        state.page = 0;
        render();
    });
    document.querySelectorAll('[data-page]').forEach(b => b.onclick = () => {
        state.page += Number(b.dataset.page);
        render();
    });
    if ($('#order-search'))
        $('#order-search').onchange = e => {
            state.filter = e.target.value;
            state.page = 0;
            render();
        };
    const form = $('#replay-form');
    if (form) {
        const collect = () => Object.fromEntries(new FormData(form));
        form.onsubmit = e => {
            e.preventDefault();
            const values = collect();
            confirmAction('启动历史回放',
                          `${date(values.start)} 至 ${date(values.end)}，本金 ${
                              number(values.initial_yuan)} 元。仅模拟交易，使用独立配置和结果目录。`,
                          false, () => api('/api/jobs', {request_id : crypto.randomUUID(), parameters : values}));
        };
        $('#save-draft').onclick = () => {
            localStorage.setItem('parity-draft',
                                 JSON.stringify({dataset : state.defaults.dataset, values : collect()}));
            toast('配置已保存，下次启动时使用');
        };
        const interest = () => {
            const v = collect();
            $('#interest-preview').textContent = `按当前借款和年利率，365天口径日利息约 ${
                number(Number(v.borrowed_yuan) * Number(v.rate_percent) / 100 / 365)} 元。`;
        };
        form.oninput = interest;
        interest();
        renderJobs();
    }
    if (state.view === 'live')
        renderLive();
}
function render() {
    const hasData = !['replay', 'live'].includes(state.view);
    $('#run-picker').hidden = !hasData;
    $('#content').innerHTML = hasData && !state.detail
                                  ? '<div class="empty">暂无结果。可在配置与回放页面启动任务。</div>'
                                  : ({overview, positions, orders, decisions, capital, replay, live})[state.view]();
    bind();
}
function show(view) {
    state.view = view;
    $('#crumb').textContent = $('#heading').textContent = titles[view][0];
    $('#subtitle').textContent = titles[view][1];
    document.querySelectorAll('#nav button').forEach(b => b.classList.toggle('active', b.dataset.view === view));
    render();
}
function picker() {
    const selected = state.run;
    $('#run-select').innerHTML = state.runs
                                     .map(r => `<option value="${r.id}" ${selected === r.id ? 'selected' : ''}>${
                                              esc(date(r.start) + ' → ' + date(r.end) + ' · ' + r.title)}</option>`)
                                     .join('');
}
async function selectRun(id) {
    state.run = id;
    state.filter = '';
    state.page = 0;
    state.detail = null;
    $('#content').innerHTML = '<div class="empty">正在读取结果与资金快照…</div>';
    const request = id;
    try {
        const detail = await api('/api/runs/' + id);
        if (state.run !== request)
            return;
        state.detail = detail;
        $('#report-link').href = '/reports/' + id + '/report.html';
        $('#report-link').hidden = !detail.links.includes('report.html');
        render();
    } catch (e) {
        error(e);
    }
}
async function poll() {
    try {
        const [jobs, liveData] = await Promise.all([ api('/api/jobs'), api('/api/live') ]);
        const newlyComplete = jobs.some(j => j.status === 'completed' &&
                                             !state.jobs.some(old => old.id === j.id && old.status === 'completed'));
        state.jobs = jobs;
        state.live = liveData;
        renderJobs();
        renderLive();
        $('#service').textContent = '管理服务在线';
        if (newlyComplete) {
            state.runs = await api('/api/refresh', {});
            picker();
            toast('回放已完成，结果目录已更新');
        }
    } catch (e) {
        $('#service').textContent = '连接中断 · 状态可能陈旧';
        if (state.live) {
            state.live.connected = false;
            state.live.ready = false;
            state.live.message = '管理服务连接中断';
            renderLive();
        }
    }
}
$('#nav').onclick = e => {
    const button = e.target.closest('[data-view]');
    if (button)
        show(button.dataset.view);
};
$('#run-select').onchange = e => selectRun(e.target.value);
$('#refresh').onclick = async () => {
    try {
        $('#error').hidden = true;
        state.runs = await api('/api/refresh', {});
        picker();
        if (state.run && state.runs.some(r => r.id === state.run))
            await selectRun(state.run);
        else if (state.runs.length)
            await selectRun(state.runs[0].id);
        await poll();
        toast('已刷新结果');
    } catch (e) {
        error(e);
    }
};
try {
    const boot = await api('/api/bootstrap');
    state.token = boot.token;
    state.runs = boot.runs;
    state.defaults = boot.defaults;
    state.run =
        state.runs.find(r => r.title === '2026-05-11-to-15-historical-market-verified')?.id || state.runs[0]?.id;
    picker();
    if (state.run)
        await selectRun(state.run);
    else
        render();
    await poll();
    setInterval(poll, 2000);
} catch (e) {
    error(e);
    $('#content').innerHTML = '<div class="empty">管理服务未就绪，请检查启动日志后刷新页面。</div>';
}
