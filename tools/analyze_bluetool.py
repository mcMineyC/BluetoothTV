#!/usr/bin/env python3
"""Offline analysis of the BlueTool / BTServer Mach-O binaries from the Apple TV 3.

  analyze_bluetool.py --bluetool BlueTool [--btserver BTServer] [--out out]

Writes into <out>/:
  hcd/blob_NN_<fileoff>.hcd   Broadcom patchram blobs found by record-chain scan
  hcd_blobs.csv               one row per blob (offset, vmaddr, size, records, launch addr, sha1)
  hcd_names.csv               the *.hcd name strings and any pointer refs to them
  BlueTool.strings.txt        printable strings (>=5 chars) with file offsets
  BlueTool.help.txt           strings around the command help text (command names/flags)
  BTServer.interesting.txt    sbc/avdtp/a2dp/sink related strings

Best effort. Offsets are file offsets of the thin armv7 slice. HCD record format
assumed (standard Broadcom): [opcode lo][0xFC][len][data], chain starts with
2E FC 00 or 4C FC, ends with 4E FC 04 <launch addr>.
"""
import argparse
import collections
import csv
import hashlib
import os
import re
import struct
import sys

ARM = 12


class Img:
    def __init__(self, path):
        raw = open(path, 'rb').read()
        self.note = 'thin'
        if raw[:4] == b'\xca\xfe\xba\xbe':
            n = struct.unpack('>I', raw[4:8])[0]
            archs = [struct.unpack('>5I', raw[8 + 20 * i:28 + 20 * i]) for i in range(n)]
            pick = (next((a for a in archs if a[0] == ARM and a[1] == 9), None)
                    or next((a for a in archs if a[0] == ARM), archs[0]))
            raw = raw[pick[2]:pick[2] + pick[3]]
            self.note = 'fat, sliced cpu %d/%d (offsets are slice-relative)' % (pick[0], pick[1])
        if raw[:4] != b'\xce\xfa\xed\xfe':
            sys.exit('%s: not a 32-bit little-endian Mach-O (magic %s)' % (path, raw[:4].hex()))
        self.d = raw
        self.path = path
        self.segs = []
        ncmds = struct.unpack('<I', raw[16:20])[0]
        off = 28
        for _ in range(ncmds):
            cmd, size = struct.unpack('<II', raw[off:off + 8])
            if cmd == 1:  # LC_SEGMENT
                name = raw[off + 8:off + 24].rstrip(b'\0').decode('ascii', 'replace')
                vmaddr, vmsize, fileoff, filesize = struct.unpack('<4I', raw[off + 24:off + 40])
                if filesize:
                    self.segs.append((name, vmaddr, vmsize, fileoff, filesize))
            off += size

    def off2va(self, off):
        for _, va, _, fo, fsz in self.segs:
            if fo <= off < fo + fsz:
                return va + off - fo
        return None


def dump_strings(img, path, minlen=5):
    n = 0
    with open(path, 'w') as f:
        for m in re.finditer(rb'[\x20-\x7e]{%d,}' % minlen, img.d):
            f.write('%08x %s\n' % (m.start(), m.group().decode('ascii')))
            n += 1
    return n


def dump_help(img, path):
    """Strings near the BlueTool command/option help text."""
    d = img.d
    anchors = [m.start() for m in re.finditer(rb'Cold Reset', d)]
    seen = set()
    with open(path, 'w') as f:
        for a in anchors:
            lo, hi = max(0, a - 8192), min(len(d), a + 8192)
            f.write('#### window around %08x\n' % a)
            for m in re.finditer(rb'[\x20-\x7e\t\n]{3,}', d[lo:hi]):
                o = lo + m.start()
                if o in seen:
                    continue
                seen.add(o)
                f.write('%08x %s\n' % (o, m.group().decode('ascii').rstrip('\n').replace('\n', '\\n')))
    return len(anchors)


def scan_hcd(d):
    chains = []
    last_end = 0
    n = len(d)
    for m in re.finditer(rb'[\x2e\x4c]\xfc', d):
        i = m.start()
        if i < last_end:
            continue
        q, recs, done = i, 0, False
        while q + 3 <= n and d[q + 1] == 0xfc:
            op, ln = d[q], d[q + 2]
            if q + 3 + ln > n:
                break
            q += 3 + ln
            recs += 1
            if op == 0x4e:
                done = (ln == 4)
                break
        if done and recs >= 5:
            chains.append((i, q))
            last_end = q
    return chains


def describe(img, i, q):
    d = img.d
    p, recs, wrote = i, 0, 0
    lo, hi = None, 0
    while p < q:
        op, ln = d[p], d[p + 2]
        if op == 0x4c and ln >= 4:
            a = struct.unpack('<I', d[p + 3:p + 7])[0]
            lo = a if lo is None else min(lo, a)
            hi = max(hi, a + ln - 4)
            wrote += ln - 4
        recs += 1
        p += 3 + ln
    return dict(
        off=i, va=img.off2va(i), size=q - i, records=recs, ram_bytes=wrote,
        ram_lo=lo, ram_hi=hi,
        launch=struct.unpack('<I', d[q - 4:q])[0],
        first=d[i:i + 3].hex(), sha1=hashlib.sha1(d[i:q]).hexdigest())


def analyze_bluetool(img, out):
    d = img.d
    os.makedirs(os.path.join(out, 'hcd'), exist_ok=True)
    print('BlueTool: %d bytes, %s' % (len(d), img.note))
    for name, va, vsz, fo, fsz in img.segs:
        print('  segment %-12s va=%#010x vmsize=%#x fileoff=%#x filesize=%#x' % (name, va, vsz, fo, fsz))
    print('strings: %d -> BlueTool.strings.txt' % dump_strings(img, os.path.join(out, 'BlueTool.strings.txt')))
    print('help windows: %d -> BlueTool.help.txt' % dump_help(img, os.path.join(out, 'BlueTool.help.txt')))

    chains = scan_hcd(d)
    blobs, seen = [], {}
    for n, (i, q) in enumerate(chains):
        info = describe(img, i, q)
        info['idx'] = n
        info['dup_of'] = seen.setdefault(info['sha1'], n) if info['sha1'] in seen else ''
        seen.setdefault(info['sha1'], n)
        open(os.path.join(out, 'hcd', 'blob_%02d_%08x.hcd' % (n, i)), 'wb').write(d[i:q])
        blobs.append(info)
    cols = ['idx', 'off', 'va', 'size', 'records', 'ram_bytes', 'ram_lo', 'ram_hi', 'launch', 'first', 'sha1', 'dup_of']
    with open(os.path.join(out, 'hcd_blobs.csv'), 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(cols)
        for b in blobs:
            w.writerow([('%#x' % b[c]) if c in ('off', 'va', 'ram_lo', 'ram_hi', 'launch') and b[c] is not None else b[c] for c in cols])
    uniq = len(set(b['sha1'] for b in blobs))
    print('HCD blobs: %d found (%d unique) -> hcd/ + hcd_blobs.csv' % (len(blobs), uniq))
    if not blobs:
        print('  none: firmware is probably compressed/obfuscated, or record format differs.')
        print('  next step: Ghidra on BlueTool, look at the code referencing the .hcd name table.')
    for b in blobs[:60]:
        print('  #%02d off=%#08x size=%6d recs=%4d ram=%#x..%#x launch=%#x%s' % (
            b['idx'], b['off'], b['size'], b['records'], b['ram_lo'] or 0, b['ram_hi'], b['launch'],
            (' dup of #%d' % b['dup_of']) if b['dup_of'] != '' else ''))

    # name table + pointer refs
    names = [(m.start(), m.group().decode('ascii')) for m in re.finditer(rb'[\x20-\x7e]*\.hcd', d)]
    ranges = [(b['idx'], b['va'], b['va'] + b['size']) for b in blobs if b['va'] is not None]

    def label(word):
        for idx, lo, hi in ranges:
            if lo <= word < hi:
                return 'blob%d+%#x' % (idx, word - lo) if word != lo else 'BLOB%d' % idx
        return '%08x' % word

    rows, ref_offs = [], []
    for noff, name in names:
        va = img.off2va(noff)
        if va is None:
            rows.append([name, '%#x' % noff, '', '', '', ''])
            continue
        pat = struct.pack('<I', va)
        found, s = [], 0
        while True:
            r = d.find(pat, s)
            if r < 0:
                break
            s = r + 1
            if r % 4 == 0:
                found.append(r)
        for r in found:
            ref_offs.append(r)
            ctx = ''
            guess = ''
            if r >= 16:
                words = struct.unpack('<8I', (d + b'\0' * 32)[r - 16:r + 16])
                ctx = ' '.join(label(w) for w in words)
                guess = ','.join(label(w) for w in words if label(w).startswith('BLOB'))
            rows.append([name, '%#x' % noff, '%#x' % va, '%#x' % r, ctx, guess])
        if not found:
            rows.append([name, '%#x' % noff, '%#x' % va, '', '', ''])
    with open(os.path.join(out, 'hcd_names.csv'), 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(['name', 'name_off', 'name_va', 'ref_off', 'ctx_words(ref-16..ref+12)', 'blob_guess'])
        w.writerows(rows)
    with_ref = len(set(r[0] for r in rows if r[3]))
    print('.hcd names: %d, with absolute-pointer refs: %d -> hcd_names.csv' % (len(names), with_ref))
    if len(ref_offs) > 2:
        ref_offs.sort()
        strides = collections.Counter(b - a for a, b in zip(ref_offs, ref_offs[1:]))
        print('  most common ref stride (struct size guess): %s' % strides.most_common(3))
    elif names and not with_ref:
        print('  no absolute pointers to names: table is probably PC-relative. Use Ghidra.')
    mine = [n for _, n in names if 'BCM4334' in n]
    print('BCM4334 names (likely this unit): %s' % (mine or 'none, check hcd_names.csv'))


KEYS = ['sbc', 'avdtp', 'a2dp', 'sink', 'endpoint', 'decode', 'codec', 'jitter', 'avctp', 'avrcp']


def analyze_btserver(img, out):
    d = img.d
    rx = re.compile(rb'[\x20-\x7e]{4,}')
    kx = re.compile('|'.join(KEYS), re.I)
    counts = collections.Counter()
    hits = []
    for m in rx.finditer(d):
        s = m.group().decode('ascii')
        found = set(k.lower() for k in kx.findall(s))
        if found:
            hits.append((m.start(), s))
            counts.update(found)
    with open(os.path.join(out, 'BTServer.interesting.txt'), 'w') as f:
        for o, s in hits:
            f.write('%08x %s\n' % (o, s))
    print('BTServer: %d bytes, %s' % (len(d), img.note))
    print('  keyword string counts: %s' % dict(counts))
    sbc = [s for _, s in hits if re.search('sbc', s, re.I)]
    print('  SBC strings: %d. decoder-looking: %s' % (
        len(sbc), [s for s in sbc if re.search('dec', s, re.I)][:10] or 'none'))
    print('  -> BTServer.interesting.txt')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bluetool', required=True)
    ap.add_argument('--btserver')
    ap.add_argument('--out', default='out')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    analyze_bluetool(Img(a.bluetool), a.out)
    if a.btserver and os.path.exists(a.btserver):
        analyze_btserver(Img(a.btserver), a.out)


if __name__ == '__main__':
    main()
