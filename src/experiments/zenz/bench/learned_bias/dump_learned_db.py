#!/usr/bin/env python3
# Copyright 2026, Masahito Suzuki.
"""Prints a zen_learning.db (learned_store.proto) without the
generated bindings: the wire format is read directly.

  dump_learned_db.py zen_learning.db
"""
import struct
import sys


def varint(b, i):
    r = s = 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 0x7F) << s
        s += 7
        if not c & 0x80:
            return r, i


def fields(b):
    i = 0
    while i < len(b):
        k, i = varint(b, i)
        f, t = k >> 3, k & 7
        if t == 0:
            v, i = varint(b, i)
        elif t == 1:
            v = struct.unpack('<d', b[i:i + 8])[0]
            i += 8
        elif t == 2:
            n, i = varint(b, i)
            v = b[i:i + n]
            i += n
        elif t == 5:
            v = struct.unpack('<I', b[i:i + 4])[0]
            i += 4
        else:
            raise ValueError('wire type %d' % t)
        yield f, v


KIND = {0: 'NAME', 1: 'DICT', 2: 'ORTHO', 3: 'HOMO'}
data = open(sys.argv[1], 'rb').read()
version = 0
records = []
for f, v in fields(data):
    if f == 1:
        version = v
    elif f == 2:
        records.append(v)
print('version %d records %d' % (version, len(records)))
for r in records:
    rec = {'ctx': []}
    for f, v in fields(r):
        if f == 1: rec['reading'] = v.decode()
        elif f == 2: rec['original'] = v.decode()
        elif f == 3: rec['surface'] = v.decode()
        elif f == 4: rec['kind'] = v
        elif f == 5: rec['trig'] = bool(v)
        elif f == 6: rec['ctx'].append(v)
    print('%s -> %s (orig %s) kind=%s trig=%s' % (
        rec.get('reading', ''), rec.get('surface', ''),
        rec.get('original', ''), KIND.get(rec.get('kind', 0)),
        rec.get('trig', False)))
    for c in rec['ctx']:
        d = {1: '', 2: '', 3: '', 4: 0, 5: 1, 6: 0.0, 7: 0, 8: 0}
        words = 0
        for f, v in fields(c):
            if f == 9:
                words += 1
                continue
            d[f] = v.decode() if f in (1, 2, 3) else v
        print('    left=%r left2=%r right=%r end=%s wins=%d losses=%d '
              'gap=%.2f model=%x words=%d' % (d[1], d[2], d[3], bool(d[4]),
                                               d[5], d[8], d[6], d[7], words))
