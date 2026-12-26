# guest: winwatch.py SECONDS -> samples the front Finder window every 20 ms: "moves_per_s bounds_first bounds_last"
import sys, time
from Quartz import CGWindowListCopyWindowInfo, kCGWindowListOptionOnScreenOnly, kCGNullWindowID
def win():
    for w in CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID):
        if w['kCGWindowOwnerName'] == 'Finder' and w['kCGWindowLayer'] == 0:
            b = w['kCGWindowBounds']; return (int(b['X']), int(b['Y']), int(b['Width']), int(b['Height']))
secs = float(sys.argv[1]); first = last = win(); changes = 0; end = time.time() + secs
while time.time() < end:
    time.sleep(0.004); b = win()
    if b != last: changes += 1; last = b
print("%.1f %s %s" % (changes / secs if secs else 0, ",".join(map(str, first or ())), ",".join(map(str, last or ()))))
