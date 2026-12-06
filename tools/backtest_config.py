"""离线撮合配置：文件提供完整参数，显式命令行参数优先，归档最终生效值。"""
from decimal import Decimal

KEYS = ('latency_ms', 'loss_weight')


def latency_nanoseconds(value):
    """毫秒配置精确到1微秒，验证和时间相加均用整数纳秒，避免长时间戳浮点丢精度。"""
    number = Decimal(str(value))
    if not number.is_finite() or not Decimal('0.001') <= number <= 5000:
        raise ValueError('latency_ms须为0.001—5000毫秒，最小步长0.001毫秒（1微秒）')
    microseconds = number * 1000
    if microseconds != microseconds.to_integral_value():
        raise ValueError('latency_ms必须是0.001毫秒（1微秒）的整数倍')
    return int(microseconds) * 1000


def validate(values):
    """先验证文件，再验证覆盖值，不能用命令行掩盖拼错或损坏的配置。"""
    if set(values) != set(KEYS):
        raise ValueError('回测配置必须提供latency_ms和loss_weight两项参数')
    latency = values['latency_ms']
    weight = values['loss_weight']
    latency_nanoseconds(latency)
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
    latency = values['latency_ms']
    return dict(latency_ms=int(latency) if latency == latency.to_integral_value() else float(latency),
                loss_weight=float(values['loss_weight']))


def save_backtest(path, values):
    """命令行覆盖也写入快照，避免报告看起来使用了原文件中的旧值。"""
    path.write_text(''.join(f'{key}={values[key]}\n' for key in KEYS), encoding='utf8')
