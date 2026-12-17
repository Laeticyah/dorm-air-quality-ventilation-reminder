"""Device-local sample analysis. All periods are half-open, in Unix seconds."""
from statistics import fmean

GASES = ('aq_index', 'mq136_aq', 'mq137_aq', 'mq2_aq')
FIELDS = (*GASES, 'temp', 'humi')
STEP = 5
WINDOW = 300
MIN_SLOTS = 36


def slots(db, device_id, start, end):
    # Keep reception coverage separate from usable sensor values. Column names
    # come only from FIELDS, never the request. Give each time slot equal weight.
    valid = "sensor_status='OK' AND flag NOT IN ('SENSOR_ERR','SENSOR_ERROR','ERROR')"
    columns = []
    for name in FIELDS:
        bounds = f'{name} >= 0' if name in GASES else ('humi BETWEEN 0 AND 100' if name == 'humi' else 'temp BETWEEN -40 AND 80')
        columns.append(f'AVG(CASE WHEN {valid} AND {bounds} THEN {name} END) AS {name}')
    return db.execute(f'''SELECT (ts-?)/{STEP} AS slot, {','.join(columns)}
        FROM reading WHERE device_id=? AND ts>=? AND ts<? GROUP BY slot ORDER BY slot''',
        (start, device_id, start, end))


def values(rows, name):
    return [r[name] for r in rows if r[name] is not None]


def compare(before, after, name):
    left, right = values(before, name), values(after, name)
    a = fmean(left) if len(left) >= MIN_SLOTS else None
    b = fmean(right) if len(right) >= MIN_SLOTS else None
    delta = b - a if a is not None and b is not None else None
    pct = round(100 * delta / a, 1) if name in GASES and a and delta is not None else None
    return {'before': a, 'after': b, 'delta': delta, 'change_pct': pct,
            'before_count': len(left), 'after_count': len(right)}


def trends(db, device_id, now):
    buckets = [[] for _ in range(30)]
    for row in slots(db, device_id, now-1800, now):
        buckets[row['slot'] * STEP // 60].append(row)
    before = sum(buckets[-10:-5], [])
    after = sum(buckets[-5:], [])
    metrics = {}
    for name in GASES:
        metric = compare(before, after, name)
        metric['series'] = [fmean(v) if (v := values(bucket, name)) else None for bucket in buckets]
        metrics[name] = metric
    return {'device_id': device_id, 'as_of': now, 'metrics': metrics}


def ventilation(db, event, now):
    end = event['ended_at']
    if end is None:
        return {'status': 'active', 'metrics': {}}
    if now < end + WINDOW:
        return {'status': 'pending', 'ready_at': end + WINDOW, 'metrics': {}}
    start, device = event['started_at'], event['device_id']
    before = list(slots(db, device, start-WINDOW, start))
    after = list(slots(db, device, end, end+WINDOW))
    metrics = {name: compare(before, after, name) for name in FIELDS}
    ready = any(metrics[name]['delta'] is not None for name in GASES)
    return {'status': 'ready' if ready else 'insufficient', 'metrics': metrics}


def quality(db, device_id, hours, now):
    expected = hours * 3600 // STEP
    rows = list(slots(db, device_id, now-hours*3600, now))
    previous = -1
    gap = 0
    for row in rows:
        gap = max(gap, row['slot'] - previous - 1)
        previous = row['slot']
    gap = max(gap, expected - previous - 1)
    metrics = {}
    for name in FIELDS:
        data = values(rows, name)
        metrics[name] = {'avg': fmean(data) if data else None, 'min': min(data, default=None),
                         'max': max(data, default=None), 'valid': len(data)}
    return {'device_id': device_id, 'hours': hours, 'as_of': now, 'expected': expected,
            'occupied': len(rows), 'max_gap_seconds': gap * STEP, 'metrics': metrics}
