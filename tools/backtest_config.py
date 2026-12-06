"""离线撮合配置：文件提供完整参数，显式命令行参数优先，归档最终生效值。"""
from decimal import Decimal

KEYS = ('latency_ms', 'loss_weight')


def validate(values):
    """先验证文件，再验证覆盖值，不能用命令行掩盖拼错或损坏的配置。"""
    if set(values) != set(KEYS):
        raise ValueError('回测配置必须提供latency_ms和loss_weight两项参数')
    latency = values['latency_ms']
    weight = values['loss_weight']
    if not latency.is_finite() or latency != latency.to_integral_value() or not 1 <= latency <= 5000:
        raise ValueError('latency_ms须为1—5000的整数毫秒')
    if not weight.is_finite() or not 0 <= weight <= 100:
        raise ValueError('loss_weight须为0—100的有限数值')


def load_backtest(path, latency_ms=None, loss_weight=None):
    """读取用户指定或默认文件；缺失、未知、重复键和非法范围均拒绝启动。"""
    values = {}
    for raw in path.read_text(encoding='utf-8-sig').splitlines():
        text = raw.split('#', 1)[0].strip()
        if not text:
            continue
        key, separator, number = text.partition('=')
        key = key.strip()
        if not separator or key not in KEYS or key in values:
            raise ValueError(f'未知、重复或格式错误的回测配置：{key}')
        values[key] = Decimal(number.strip())
    validate(values)
    for key, override in [('latency_ms', latency_ms), ('loss_weight', loss_weight)]:
        if override is not None:
            values[key] = Decimal(str(override))
    validate(values)
    return dict(latency_ms=int(values['latency_ms']), loss_weight=float(values['loss_weight']))


def save_backtest(path, values):
    """命令行覆盖也写入快照，避免报告看起来使用了原文件中的旧值。"""
    path.write_text(''.join(f'{key}={values[key]}\n' for key in KEYS), encoding='utf8')
