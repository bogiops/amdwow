#!/usr/bin/env python3 -I
"""Builds the client patch patch-<language>-4.MPQ from your own 3.3.5a client: the client's data tables with our items, spells,
gems and icons added (without it our items show a red '?'). Nothing else in the client is changed.
Usage: build_item_patch.py [WoW folder]     without a folder it looks where the program lies and around it."""
import struct, sys, os, shutil, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mpq
from vip_items_dbc import ITEMS_VIP
from extreme_t9_dbc import ITEMS_EXTREME
try:
    from ab_items_dbc import ITEMS_AB
except ImportError:
    ITEMS_AB = []
from christmas_dbc import ITEMS_XMAS
from t10_dbc import ITEMS_T10
from easter_dbc import ITEMS_EASTER
from score_plates_dbc import ITEMS_SCORE
from equipment_show_dbc import ITEMS_EQSHOW, EXTCOST_EQSHOW
from t7_ladder_dbc import ITEMS_T7LADDER
from delivery_dbc import ITEMS_DELIVERY, EXTCOST_DELIVERY
from christmas_gems_dbc import ITEMS_GEMS, GEMPROPS_GEMS, ENCH_GEMS
from zodiac_dbc import ITEMS_ZODIAC
from imperial_enchant_dbc import ENCH_IMPERIAL, VISUALS_IMPERIAL, VISEFF_IMPERIAL
from extreme_t9_ladder_dbc import ITEMS_EXTREME_LADDER
from weapon_cred_dbc import ITEMS_WEAPON_CRED, EXTCOST_WEAPON_CRED
from magic_shirt_dbc import EXTCOST_MAGIC_SHIRT
from vip1_gear_dbc import ITEMS_VIP1_GEAR
from vip3_relics_dbc import ITEMS_VIP3_RELICS
from gold_sword7_dbc import ITEMS_GOLD7
from gold_tier7_dbc import ITEMS_GOLD_T7
from gold_scepter_dbc import ITEMS_GOLD_SCEPTER
from gold_tier89_dbc import ITEMS_GOLD_T89
from custom_spells import SPELLS as SPELLS_CUSTOM, SPELL_EDITS
from ares_line_dbc import ITEMS_ARES
from vip14_dbc import ITEMS_VIP14
from death_rune_sigils_dbc import ITEMS_DEATH_RUNE_SIGILS
from relics_982_dbc import ITEMS_RELICS_982

ITEMS = [
    (900001, 0, 8, -1, -1, 32432, 0, 0),
    (920060, 15, 5, -1, 4, 16208, 0, 0),
    (920061, 15, 5, -1, 4, 16208, 0, 0),
    (920062, 15, 2, -1, -1, 24251, 0, 0),
    (900002, 0, 8, -1, -1, 21072, 0, 0),
    (900003, 0, 8, -1, -1, 35843, 0, 0),
    (900004, 0, 8, -1, -1, 35843, 0, 0),
    (900005, 0, 8, -1, -1, 35843, 0, 0),
    (900006, 15, 5, -1, -1, 37425, 0, 0),
    (920280, 15, 0, -1, -1, 4127, 0, 0),
    (920030, 15, 0, -1, -1, 60746, 0, 0), (920031, 15, 0, -1, -1, 60746, 0, 0), (920032, 15, 0, -1, -1, 60746, 0, 0),
    (920033, 15, 0, -1, -1, 60746, 0, 0), (920034, 15, 0, -1, -1, 60746, 0, 0),
] + ITEMS_DEATH_RUNE_SIGILS + ITEMS_RELICS_982 + ITEMS_VIP + ITEMS_EXTREME + ITEMS_AB + ITEMS_XMAS + ITEMS_T10 + ITEMS_EASTER + ITEMS_SCORE + ITEMS_EQSHOW + ITEMS_GEMS + ITEMS_T7LADDER + ITEMS_DELIVERY + ITEMS_ZODIAC + ITEMS_EXTREME_LADDER + ITEMS_WEAPON_CRED + ITEMS_VIP1_GEAR + ITEMS_VIP3_RELICS + ITEMS_GOLD7 + ITEMS_GOLD_T7 + ITEMS_GOLD_SCEPTER + ITEMS_GOLD_T89 + ITEMS_ARES + ITEMS_VIP14
_OVR = {921908: (921908, 2, 10, -1, 1, 55713, 13, 2), 921912: (921912, 2, 10, -1, 1, 64342, 13, 2)}
ITEMS = [_OVR.get(r[0], r) for r in ITEMS]

def encrypt(data, key):
    out = bytearray(); s2 = 0xEEEEEEEE
    for i in range(len(data)//4):
        s2 = (s2 + mpq.CT[0x400 + (key & 0xFF)]) & 0xFFFFFFFF
        v, = struct.unpack_from('<I', data, i*4)
        out += struct.pack('<I', (v ^ ((key + s2) & 0xFFFFFFFF)) & 0xFFFFFFFF)
        key = ((((~key) << 0x15) + 0x11111111) | (key >> 0x0B)) & 0xFFFFFFFF
        s2 = (v + s2 + (s2 << 5) + 3) & 0xFFFFFFFF
    return bytes(out)

LANGUAGES = ('enGB', 'enUS')


class Problem(Exception):
    """Something the player can put right; the message says how."""


def child(folder, name):
    """folder/name whatever the capitals are (Linux cares, the client does not), or None."""
    try:
        for n in os.listdir(folder):
            if n.lower() == name.lower():
                return os.path.join(folder, n)
    except OSError:
        pass
    return None


def find_language(client):
    """(language folder, language) of a client folder, or None."""
    data = child(client, 'Data')
    for lang in LANGUAGES:
        folder = data and child(data, lang)
        if folder and child(folder, 'locale-%s.MPQ' % lang):
            return folder, lang


def find_client(given):
    if given:
        starts = [given]
    else:
        here = os.path.dirname(os.path.abspath(sys.executable if getattr(sys, 'frozen', False) else __file__))
        starts = [os.getcwd(), here]
    for start in starts:
        folder = os.path.abspath(start)
        for _ in range(4):
            found = find_language(folder)
            if found:
                return (folder,) + found
            folder = os.path.dirname(folder)
    raise Problem('No English 3.3.5a client found (a folder with Data\\enUS or Data\\enGB). '
                  'Put this program into your World of Warcraft folder, or give that folder as the argument.')


def read_dbc(data, name):
    folder, lang = data
    for n in ('patch-%s-3.MPQ', 'patch-%s-2.MPQ', 'patch-%s.MPQ', 'locale-%s.MPQ'):
        path = child(folder, n % lang)
        d = path and mpq.MPQ(path).read(name)
        if d:
            return d
    raise Problem('%s is not in your client\'s archives: it has to be a complete 3.3.5a (build 12340) client.' % name)


def add_rows(dbc, rows, fmt):
    """Appends the rows whose id the stock table lacks; returns (new dbc bytes, records before, records after)."""
    magic, nrec, nfld, rsize, ssize = struct.unpack_from('<4sIIII', dbc, 0)
    assert magic == b'WDBC' and nfld == len(fmt) - 1 and rsize == 4 * nfld, (nfld, rsize)
    recs = dbc[20:20+nrec*rsize]; strings = dbc[20+nrec*rsize:]
    ids = {struct.unpack_from('<I', recs, i*rsize)[0] for i in range(nrec)}
    add = b''.join(struct.pack(fmt, *r) for r in rows if r[0] not in ids)
    n2 = nrec + len(add)//rsize
    return struct.pack('<4sIIII', magic, n2, nfld, rsize, ssize) + recs + add + strings, nrec, n2

def add_rows_named(dbc, rows, name_field):
    """Like add_rows for rows with one string field: rows = [(ints..., name)]; the name goes to the end of the string block."""
    magic, nrec, nfld, rsize, ssize = struct.unpack_from('<4sIIII', dbc, 0)
    assert magic == b'WDBC' and rsize == 4 * nfld
    recs = dbc[20:20+nrec*rsize]; strings = dbc[20+nrec*rsize:20+nrec*rsize+ssize]
    ids = {struct.unpack_from('<I', recs, i*rsize)[0] for i in range(nrec)}
    add = b''
    for ints, name in rows:
        if ints[0] in ids: continue
        assert len(ints) == nfld, (len(ints), nfld)
        r = list(ints); r[name_field] = len(strings); strings += name.encode('utf-8') + b'\0'
        add += struct.pack('<' + 'i' * nfld, *r)
    n2 = nrec + len(add)//rsize
    return struct.pack('<4sIIII', magic, n2, nfld, rsize, len(strings)) + recs + add + strings, nrec, n2

def add_spells(dbc, spells):
    """Appends clones of stock Spell.dbc rows (custom_spells.py): copy row 'clone', new id, field overrides, new name/description strings."""
    magic, nrec, nfld, rsize, ssize = struct.unpack_from('<4sIIII', dbc, 0)
    assert magic == b'WDBC' and nfld == 234 and rsize == 4 * nfld
    recs = dbc[20:20+nrec*rsize]; strings = dbc[20+nrec*rsize:20+nrec*rsize+ssize]
    rows = {struct.unpack_from('<I', recs, i*rsize)[0]: i for i in range(nrec)}
    add = b''
    for sp in spells:
        if sp['id'] in rows: continue
        r = list(struct.unpack_from('<' + 'I' * nfld, recs, rows[sp['clone']] * rsize)); r[0] = sp['id']
        for k, v in sp['set'].items(): r[k] = v & 0xFFFFFFFF
        for k, text in ((136, sp['name']), (170, sp['desc']), (187, sp['auradesc'])):
            r[k] = len(strings); strings += text.encode('utf-8') + b'\0'
        add += struct.pack('<' + 'I' * nfld, *r)
    recs = bytearray(recs)
    for sid, fields in SPELL_EDITS.items():
        i = rows[sid]
        for k, (clr, st) in fields.items():
            o = i * rsize + 4 * k
            v = struct.unpack_from('<I', recs, o)[0]
            struct.pack_into('<I', recs, o, (v & ~clr | st) & 0xFFFFFFFF)
    recs = bytes(recs)
    n2 = nrec + len(add)//rsize
    return struct.pack('<4sIIII', magic, n2, nfld, rsize, len(strings)) + recs + add + strings, nrec, n2

SECTOR = 512 << 3

def pack_file(data):
    """MPQ 'compressed' file: sector offset table, then each 4096-byte sector zlib-compressed (mask byte 0x02),
    or stored raw when compression would not make it smaller (the client and mpq.py read a raw sector by its size)."""
    n = (len(data) + SECTOR - 1) // SECTOR
    secs = []
    for i in range(n):
        raw = data[i * SECTOR:(i + 1) * SECTOR]
        z = b'\x02' + zlib.compress(raw, 9)
        secs.append(z if len(z) < len(raw) else raw)
    offs, pos = [], 4 * (n + 1)
    for c in secs:
        offs.append(pos); pos += len(c)
    offs.append(pos)
    return struct.pack('<%dI' % (n + 1), *offs) + b''.join(secs)

XMAS_ICONS = [(33935, 33998), (34088, 48130), (33576, 13681), (34006, 17112), (33949, 13679), (33575, 47629)]

def set_icons(dbc, pairs):
    """ItemDisplayInfo: copy the inventory icon (field 5, a string-block offset) from donor rows onto target rows."""
    magic, nrec, nfld, rsize, ssize = struct.unpack_from('<4sIIII', dbc, 0)
    out = bytearray(dbc); pos = {struct.unpack_from('<I', dbc, 20 + i*rsize)[0]: 20 + i*rsize for i in range(nrec)}
    for tgt, donor in pairs:
        struct.pack_into('<I', out, pos[tgt] + 5*4, struct.unpack_from('<I', dbc, pos[donor] + 5*4)[0])
    return bytes(out)

def main(given):
    client, folder, lang = find_client(given)
    print('client:', client, '(' + lang + ')')
    data = (folder, lang)
    files = []
    for name, rows, fmt in (('DBFilesClient\\Item.dbc', ITEMS, '<Iiiiiiii'),
                            ('DBFilesClient\\ItemExtendedCost.dbc', EXTCOST_EQSHOW + EXTCOST_DELIVERY + EXTCOST_WEAPON_CRED + EXTCOST_MAGIC_SHIRT, '<' + 'I' * 16)):
        new, a, b = add_rows(read_dbc(data, name), rows, fmt)
        files.append((name, new)); print(name, 'records', a, '->', b)
    new, a, b = add_rows(read_dbc(data, 'DBFilesClient\\GemProperties.dbc'), GEMPROPS_GEMS, '<Iiiii')
    files.append(('DBFilesClient\\GemProperties.dbc', new)); print('GemProperties.dbc records', a, '->', b)
    new, a, b = add_rows_named(read_dbc(data, 'DBFilesClient\\SpellItemEnchantment.dbc'), ENCH_GEMS + ENCH_IMPERIAL, 14)
    files.append(('DBFilesClient\\SpellItemEnchantment.dbc', new)); print('SpellItemEnchantment.dbc records', a, '->', b)
    new, a, b = add_rows(read_dbc(data, 'DBFilesClient\\ItemVisuals.dbc'), VISUALS_IMPERIAL, '<iiiiii')
    files.append(('DBFilesClient\\ItemVisuals.dbc', new)); print('ItemVisuals.dbc records', a, '->', b)
    new, a, b = add_rows_named(read_dbc(data, 'DBFilesClient\\ItemVisualEffects.dbc'), VISEFF_IMPERIAL, 1)
    files.append(('DBFilesClient\\ItemVisualEffects.dbc', new)); print('ItemVisualEffects.dbc records', a, '->', b)
    new, a, b = add_spells(read_dbc(data, 'DBFilesClient\\Spell.dbc'), SPELLS_CUSTOM)
    files.append(('DBFilesClient\\Spell.dbc', new)); print('Spell.dbc records', a, '->', b)
    files.append(('DBFilesClient\\ItemDisplayInfo.dbc', set_icons(read_dbc(data, 'DBFilesClient\\ItemDisplayInfo.dbc'), XMAS_ICONS))); print('ItemDisplayInfo.dbc: Christmas icons', len(XMAS_ICONS))
    HN = 16
    hashes = [(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFF, 0xFFFF, 0xFFFFFFFF)] * HN
    blocks, body, off = [], b'', 32
    for bi, (name, new) in enumerate(files):
        i = mpq.hs(name, 0) % HN
        while hashes[i][4] != 0xFFFFFFFF: i = (i + 1) % HN
        hashes[i] = (mpq.hs(name, 1), mpq.hs(name, 2), 0, 0, bi)
        if RAW:
            blocks.append((off + len(body), len(new), len(new), 0x80000000)); body += new
        else:
            packed = pack_file(new)
            blocks.append((off + len(body), len(packed), len(new), 0x80000200)); body += packed
    ht = b''.join(struct.pack('<IIHHI', *h) for h in hashes)
    bt = b''.join(struct.pack('<IIII', *b) for b in blocks)
    ht_off = 32 + len(body); bt_off = ht_off + len(ht)
    hdr = struct.pack('<4sIIHHIIII', b'MPQ\x1a', 32, bt_off + len(bt), 0, 3, ht_off, bt_off, HN, len(blocks))
    name_out = 'patch-%s-4.MPQ' % lang
    out = child(folder, name_out) or os.path.join(folder, name_out)
    content = hdr + body + encrypt(ht, mpq.hs('(hash table)', 3)) + encrypt(bt, mpq.hs('(block table)', 3))
    open(out + '.new', 'wb').write(content)
    m = mpq.MPQ(out + '.new')
    for name, new in files:
        assert m.read(name) == new, name
    m.f.close()
    if os.path.exists(out) and not os.path.exists(out + '.before-amdwow'):
        os.replace(out, out + '.before-amdwow')
    os.replace(out + '.new', out)
    cache = child(client, 'Cache')
    wdb = cache and child(cache, 'WDB')
    if wdb:
        shutil.rmtree(wdb, ignore_errors=True)
    print('wrote', out)


def run(argv):
    global RAW
    RAW = '--raw' in argv
    args = [a for a in argv if a != '--raw']
    try:
        main(args[0] if args else None)
        print('Done. Start the game.')
        code = 0
    except Problem as e:
        print(e); code = 1
    except PermissionError as e:
        print('Cannot write %s. Close the game and try again; if it is still refused, move the game out of Program Files.' % e.filename)
        code = 1
    except (AssertionError, KeyError, ValueError, struct.error) as e:
        print('Your client\'s files are not the ones of 3.3.5a (build 12340), or are damaged (%s: %s). Nothing was replaced.'
              % (type(e).__name__, e)); code = 1
    except Exception as e:
        print('It did not work (%s: %s). Nothing was replaced.' % (type(e).__name__, e)); code = 1
    if os.name == 'nt' and getattr(sys, 'frozen', False) and sys.stdin and sys.stdin.isatty():
        input('Press Enter to close. ')
    return code


RAW = False
if __name__ == '__main__':
    sys.exit(run(sys.argv[1:]))
