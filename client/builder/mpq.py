#!/usr/bin/env python3
"""Reads files out of the MPQ archives of a 3.3.5a game client, and has the hash and cipher tables the patch writer needs.
Only what the client's data tables use: format 1 and 2, zlib, bzip2 and PKWARE ("implode") compression, no encrypted files.
The "explode" part follows blast.c by Mark Adler (zlib contrib/blast, zlib licence), rewritten in Python."""
import bz2, struct, zlib

CT = [0] * 0x500
_seed = 0x00100001
for _i in range(0x100):
    for _j in range(5):
        _seed = (_seed * 125 + 3) % 0x2AAAAB
        _a = (_seed & 0xFFFF) << 16
        _seed = (_seed * 125 + 3) % 0x2AAAAB
        CT[_i + _j * 0x100] = _a | (_seed & 0xFFFF)


def hs(text, kind):
    """The MPQ string hash. kind: 0 hash-table position, 1 and 2 the two name checks, 3 a cipher key."""
    s1, s2 = 0x7FED7FED, 0xEEEEEEEE
    for c in text.upper().replace('/', '\\').encode('latin-1'):
        s1 = (CT[(kind << 8) + c] ^ (s1 + s2)) & 0xFFFFFFFF
        s2 = (c + s1 + s2 + (s2 << 5) + 3) & 0xFFFFFFFF
    return s1


def decrypt(data, key):
    out = bytearray(data)
    s2 = 0xEEEEEEEE
    for i in range(len(data) // 4):
        s2 = (s2 + CT[0x400 + (key & 0xFF)]) & 0xFFFFFFFF
        v, = struct.unpack_from('<I', data, i * 4)
        v = (v ^ ((key + s2) & 0xFFFFFFFF)) & 0xFFFFFFFF
        struct.pack_into('<I', out, i * 4, v)
        key = ((((~key) << 0x15) + 0x11111111) | (key >> 0x0B)) & 0xFFFFFFFF
        s2 = (v + s2 + (s2 << 5) + 3) & 0xFFFFFFFF
    return bytes(out)


def _huffman(rep):
    lengths = []
    for r in rep:
        lengths += [r & 15] * ((r >> 4) + 1)
    count = [0] * 14
    for n in lengths:
        count[n] += 1
    offs = [0] * 14
    for n in range(1, 13):
        offs[n + 1] = offs[n] + count[n]
    symbol = [0] * len(lengths)
    for sym, n in enumerate(lengths):
        if n:
            symbol[offs[n]] = sym
            offs[n] += 1
    return count, symbol


_LIT = _huffman([11, 124, 8, 7, 28, 7, 188, 13, 76, 4, 10, 8, 12, 10, 12, 10, 8, 23, 8, 9, 7, 6, 7, 8, 7, 6, 55, 8, 23, 24,
                 12, 11, 7, 9, 11, 12, 6, 7, 22, 5, 7, 24, 6, 11, 9, 6, 7, 22, 7, 11, 38, 7, 9, 8, 25, 11, 8, 11, 9, 12, 8,
                 12, 5, 38, 5, 38, 5, 11, 7, 5, 6, 21, 6, 10, 53, 8, 7, 24, 10, 27, 44, 253, 253, 253, 252, 252, 252, 13,
                 12, 45, 12, 45, 12, 61, 12, 45, 44, 173])
_LEN = _huffman([2, 35, 36, 53, 38, 23])
_DIST = _huffman([2, 20, 53, 230, 247, 151, 248])
_BASE = [3, 2, 4, 5, 6, 7, 8, 9, 10, 12, 16, 24, 40, 72, 136, 264]
_EXTRA = [0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8]


def explode(data):
    pos, buf, have = 0, 0, 0

    def bits(n):
        nonlocal pos, buf, have
        while have < n:
            buf |= data[pos] << have
            pos += 1
            have += 8
        v = buf & ((1 << n) - 1)
        buf >>= n
        have -= n
        return v

    def decode(table):
        count, symbol = table
        code = first = index = 0
        for n in range(1, 14):
            code |= bits(1) ^ 1
            c = count[n]
            if code < first + c:
                return symbol[index + code - first]
            index += c
            first = (first + c) << 1
            code <<= 1
        raise ValueError('bad compressed data')

    coded, window = bits(8), bits(8)
    if coded > 1 or not 4 <= window <= 6:
        raise ValueError('bad compressed data')
    out = bytearray()
    while True:
        if bits(1):
            s = decode(_LEN)
            length = _BASE[s] + bits(_EXTRA[s])
            if length == 519:
                return bytes(out)
            low = 2 if length == 2 else window
            dist = (decode(_DIST) << low) + bits(low) + 1
            if dist > len(out):
                raise ValueError('bad compressed data')
            for _ in range(length):
                out.append(out[-dist])
        else:
            out.append(decode(_LIT) if coded else bits(8))


def _unpack(chunk, size, flags):
    """One sector (or a whole single-unit file). A chunk as long as its content was stored raw."""
    if len(chunk) >= size:
        return chunk[:size]
    if flags & 0x100:
        return explode(chunk)
    method, body = chunk[0], chunk[1:]
    if method & ~0x1A:
        raise ValueError('compression 0x%02x is not supported' % method)
    if method & 0x10:
        body = bz2.decompress(body)
    if method & 0x08:
        body = explode(body)
    if method & 0x02:
        body = zlib.decompress(body)
    return body


class MPQ:
    def __init__(self, path):
        self.f = open(path, 'rb')
        base = 0
        while True:
            self.f.seek(base)
            head = self.f.read(44)
            if len(head) < 32:
                raise ValueError(path + ': not an MPQ archive')
            if head[:4] == b'MPQ\x1a':
                break
            base += 512
        self.base = base
        _, _, _, version, shift, ht, bt, hn, bn = struct.unpack_from('<4sIIHHIIII', head)
        self.sector = 512 << shift
        hi_table = 0
        if version >= 1 and len(head) >= 44:
            hi_table, ht_hi, bt_hi = struct.unpack_from('<QHH', head, 32)
            ht |= ht_hi << 32
            bt |= bt_hi << 32
        self.hashes = self._table(ht, hn, '(hash table)')
        self.blocks = self._table(bt, bn, '(block table)')
        self.high = None
        if hi_table:
            self.f.seek(base + hi_table)
            self.high = struct.unpack('<%dH' % bn, self.f.read(2 * bn))

    def _table(self, offset, count, name):
        self.f.seek(self.base + offset)
        raw = decrypt(self.f.read(16 * count), hs(name, 3))
        return [struct.unpack_from('<IIII', raw, i * 16) for i in range(len(raw) // 16)]

    def _find(self, name):
        n = len(self.hashes)
        a, b = hs(name, 1), hs(name, 2)
        start = hs(name, 0) % n
        found = None
        for k in range(n):
            ha, hb, locale, index = self.hashes[(start + k) % n]
            if index == 0xFFFFFFFF:
                break
            if ha == a and hb == b and index < len(self.blocks):
                if found is None or (locale & 0xFFFF) == 0:
                    found = index
                if (locale & 0xFFFF) == 0:
                    break
        return found

    def read(self, name):
        """The file's content, or None if this archive does not have it."""
        i = self._find(name)
        if i is None:
            return None
        offset, csize, size, flags = self.blocks[i]
        if not flags & 0x80000000 or flags & 0x02000000:
            return None
        if flags & 0x00010000:
            raise ValueError(name + ': encrypted files are not supported')
        if self.high:
            offset |= self.high[i] << 32
        self.f.seek(self.base + offset)
        data = self.f.read(csize)
        if size == 0:
            return b''
        packed = flags & 0x300
        if not packed:
            return data[:size]
        if flags & 0x01000000:
            return _unpack(data, size, flags)
        n = (size + self.sector - 1) // self.sector
        offs = struct.unpack_from('<%dI' % (n + 1), data)
        out = bytearray()
        for k in range(n):
            out += _unpack(data[offs[k]:offs[k + 1]], min(self.sector, size - k * self.sector), flags)
        return bytes(out)
