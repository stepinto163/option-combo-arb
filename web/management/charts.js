/* 仅对展示点作坐标变换；风险与收益始终使用后端原报告口径。 */
export function drawChart(container, points, lines) {
    container.replaceChildren();
    if (!points.length || !lines.length) {
        container.textContent = '暂无可显示曲线';
        return;
    }
    const ns = 'http://www.w3.org/2000/svg', w = 980, h = 280, l = 72, r = 16, t = 15, b = 37;
    const make = (name, attrs, text) => {
        const e = document.createElementNS(ns, name);
        for (const [k, v] of Object.entries(attrs))
            e.setAttribute(k, v);
        if (text !== undefined)
            e.textContent = text;
        return e;
    };
    const svg = make('svg', {viewBox : `0 0 ${w} ${h}`, role : 'img', 'aria-label' : '资金随历史时间变化曲线'});
    const values = points.flatMap(p => lines.map(s => Number(p[s.key]) / 100));
    let low = Math.min(...values), high = Math.max(...values), margin = Math.max(1, (high - low) * .12);
    low -= margin;
    high += margin;
    const first = points[0].calendar_seconds, last = points.at(-1).calendar_seconds;
    const x = p => l + (p.calendar_seconds - first) / Math.max(1, last - first) * (w - l - r);
    const y = v => h - b - (v - low) / (high - low) * (h - t - b);
    for (let i = 0; i <= 4; i++) {
        const value = low + (high - low) * i / 4, cy = y(value);
        svg.append(make('line', {x1 : l, x2 : w - r, y1 : cy, y2 : cy, stroke : '#e8edf2'}));
        svg.append(make('text', {x : l - 12, y : cy + 4, 'text-anchor' : 'end'}, (value / 10000).toFixed(2) + '万'));
    }
    const stamp = s => new Date(s * 1000).toISOString().slice(5, 16).replace('T', ' ');
    for (let i = 0; i <= 4; i++) {
        const sec = first + (last - first) * i / 4;
        svg.append(make(
            'text',
            {x : l + (w - l - r) * i / 4,
             y : h - 9,
             'text-anchor' : i === 0   ? 'start'
                             : i === 4 ? 'end'
                                       : 'middle'},
            stamp(sec)));
    }
    for (const series of lines) {
        svg.append(make('path', {
            d : points.map((p, i) => `${i ? 'L' : 'M'}${x(p).toFixed(2)},${y(Number(p[series.key]) / 100).toFixed(2)}`)
                    .join(' '),
            fill : 'none',
            stroke : series.color,
            'stroke-width' : 2,
            'stroke-dasharray' : series.dash || ''
        }));
    }
    const cursor = make(
        'line',
        {x1 : 0, x2 : 0, y1 : t, y2 : h - b, stroke : '#526b82', 'stroke-dasharray' : '3 3', visibility : 'hidden'});
    svg.append(cursor);
    container.append(svg);
    const tip = document.createElement('div');
    tip.className = 'tooltip';
    tip.hidden = true;
    container.append(tip);
    svg.addEventListener('pointermove', e => {
        const box = svg.getBoundingClientRect(), px = (e.clientX - box.left) / box.width * w;
        const time = first + (px - l) / (w - l - r) * (last - first);
        let p = points[0];
        for (const row of points)
            if (Math.abs(row.calendar_seconds - time) < Math.abs(p.calendar_seconds - time))
                p = row;
        const cx = x(p);
        cursor.setAttribute('x1', cx);
        cursor.setAttribute('x2', cx);
        cursor.setAttribute('visibility', 'visible');
        tip.hidden = false;
        tip.textContent = stamp(p.calendar_seconds) + '\n' +
                          lines
                              .map(s => s.label + '：' +
                                        (p[s.key] / 100).toLocaleString('zh-CN', {maximumFractionDigits : 2}) + ' 元')
                              .join('\n') +
                          (p.stale ? '\n⚠ 该快照含陈旧估值' : '');
        tip.style.left = Math.min(box.width - 220, Math.max(0, (e.clientX - box.left) + 12)) + 'px';
        tip.style.top = '18px';
    });
    svg.addEventListener('pointerleave', () => {
        tip.hidden = true;
        cursor.setAttribute('visibility', 'hidden');
    });
}
