"""策略参数的用户入口；仅解析已知键，输出报告中可复现的完整配置。"""
from decimal import Decimal

KEYS = (
    'quote_depth', 'open_threshold_points', 'repair_threshold_points',
    'exit_threshold_points', 'exit_1030_points', 'exit_1330_points', 'exit_1430_points',
)


def load_strategy(path, quote_depth=None):
    values = {}
    for raw in path.read_text(encoding='utf-8-sig').splitlines():
        text = raw.split('#', 1)[0].strip()
        if not text:
            continue
        key, separator, value = text.partition('=')
        key = key.strip()
        if not separator or key not in KEYS or key in values:
            raise ValueError(f'未知、重复或格式错误的策略配置：{key}')
        number = Decimal(value.strip())
        if not number.is_finite() or number * 10 != (number * 10).to_integral_value() or abs(number) > 100000000:
            raise ValueError(f'策略参数必须是有效的0.1点整数倍：{key}')
        values[key] = number
    if set(values) != set(KEYS):
        raise ValueError('策略配置必须提供全部7项参数')
    if values['quote_depth'] not in range(1, 6):
        raise ValueError('quote_depth必须是1到5的整数')
    if min(values['open_threshold_points'], values['repair_threshold_points']) < 0:
        raise ValueError('开仓和补腿阈值不能为负数')
    if quote_depth is not None:
        values['quote_depth'] = Decimal(quote_depth)
    return {key: int(value) if key == 'quote_depth' else float(value) for key, value in values.items()}


def save_strategy(path, values):
    """保存生效值，而非只复制原文件；命令行深度覆盖也必须留痕。"""
    path.write_text(''.join(f'{key}={values[key]}\n' for key in KEYS), encoding='utf-8')
