"""Compare nettime.c's time zones with the tz database:
nettime_test zones | python3 tzcheck.py  (Linux, or with the tzdata package)"""
import sys
from datetime import datetime, timezone
from zoneinfo import ZoneInfo
START, END, STEP = 1767225600 - 86400, 2082758400, 1800
got = {}
for l in sys.stdin:
    n, t, m = l.split(); got.setdefault(n, []).append((int(t), int(m)))
bad = 0
for n, g in got.items():
    z = ZoneInfo(n); want = []
    for t in range(START, END, STEP):
        m = int(datetime.fromtimestamp(t, timezone.utc).astimezone(z).utcoffset().total_seconds() // 60)
        if not want or want[-1][1] != m: want.append((t, m))
    if want != g:
        bad += 1; print(n, 'differs first at', next((a, b) for a, b in zip(want + [None], g + [None]) if a != b))
print(len(got), 'zones,', bad, 'wrong')
