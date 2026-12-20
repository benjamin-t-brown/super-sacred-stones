import re, sys, collections
pat = re.compile(r'WIDE f=(\d+) b=(\w) lvl=-?\d+ eff=(\d) y=(\d+) side=(-?\d+) gba=(-?\d+)')
for path in sys.argv[1:]:
    rows = [tuple(int(x) if x.lstrip('-').isdigit() else x for x in m.groups()) for m in map(pat.search, open(path, errors='replace')) if m]
    print('==', path.split('/')[-2], len(rows), 'frames')
    print('  branches:', dict(collections.Counter(r[1] for r in rows)))
    trans = collections.Counter()
    for a, b in zip(rows, rows[1:]):
        if a[1] != b[1]: trans[a[1] + '>' + b[1]] += 1
    print('  branch transitions:', dict(trans))
    # abrupt side jumps (>= 40 levels) where the picture did not jump similarly
    jumps = []
    for a, b in zip(rows, rows[1:]):
        if a[4] >= 0 and b[4] >= 0 and abs(a[4] - b[4]) >= 40 and abs(a[5] - b[5]) < abs(a[4] - b[4]) / 2:
            jumps.append((b[0], a[1] + '>' + b[1], a[4], b[4], a[5], b[5], b[2], b[3]))
    print('  abrupt side jumps (picture steady):', len(jumps))
    kinds = collections.Counter((j[1], 'down' if j[3] < j[2] else 'up') for j in jumps)
    print('   by kind:', dict(kinds))
    for j in jumps[:12]:
        print('   f=%d %s side %d->%d gba %d->%d eff=%d y=%d' % j)
    # short dark runs: side ~0 for <= 6 frames between lit frames
    runs = 0; ex = []
    i = 0
    while i < len(rows):
        if rows[i][4] == 0 and i > 0 and rows[i-1][4] > 20:
            j = i
            while j < len(rows) and rows[j][4] == 0: j += 1
            if j < len(rows) and j - i <= 6 and rows[j][4] > 20:
                runs += 1; ex.append((rows[i][0], j - i, rows[i-1][1], rows[i][1], rows[j][1], rows[i][5]))
            i = j
        else:
            i += 1
    print('  short dark side blinks:', runs, ex[:8])
