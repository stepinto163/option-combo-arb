"""容量压力配置与独立源盘口重建；不改变延迟、概率权重及随机数算法。"""
from decimal import Decimal


def load_depth_stress(path):
    """只接受完整的单项配置；未指定文件严格等价于原始100%盘口。"""
    if path is None:
        return 100
    values = {}
    for raw in path.read_text(encoding='utf-8-sig').splitlines():
        line = raw.split('#', 1)[0].strip()
        if not line:
            continue
        key, separator, text = line.partition('=')
        key = key.strip()
        if not separator or key != 'retained_percent' or key in values:
            raise ValueError('容量压力配置只允许唯一的retained_percent')
        value = Decimal(text.strip())
        if not value.is_finite() or not 1 <= value <= 100 or value != int(value):
            raise ValueError('retained_percent必须是1—100的整数百分比')
        values[key] = int(value)
    if not values:
        raise ValueError('容量压力配置缺少retained_percent')
    return values['retained_percent']


def stressed_row(row, retained_percent):
    """独立从原始CSV重建盘口；整数手数向下取整，不通过补1手制造流动性。"""
    if retained_percent == 100:
        return row
    result = row.copy()
    for side in ('bid', 'ask'):
        surviving = []
        for level in range(1, 6):
            quantity = int(row[f'{side}_volume_{level}']) * retained_percent // 100
            if quantity:
                surviving.append((row[f'{side}_price_{level}'], quantity))
        for level in range(1, 6):
            price, quantity = surviving[level - 1] if level <= len(surviving) else ('0', 0)
            # 空侧只保留指示估值；成交和行情有效性必须同时检查数量。
            if not surviving and level == 1:
                price = row[f'{side}_price_1']
            result[f'{side}_price_{level}'] = str(price)
            result[f'{side}_volume_{level}'] = str(quantity)
    return result
