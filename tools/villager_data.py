# Writes src/villager_data.c: level 1 (novice) villager trades, the job
# sites in the village templates, and where the village "villagers"
# templates put their villager, all from the vanilla 1.21.8 server jar.
#
#   python3 -I tools/villager_data.py [server-1.21.8.jar] > src/villager_data.c
#
# The jar defaults to notchian/versions/1.21.8/server-1.21.8.jar. Needs
# javap (any JDK). The trades come from the bytecode of VillagerTrades'
# TRADES map (the lambda that fills it): a small stack interpreter over
# `javap -c` output. Item and block fields are named by registration order
# (Items and Blocks register in registry order, checked against every
# string the code passes along). Template order follows od_template_names
# in src/ow_data.c (struct-tools/ow_convert.py), which must be current.
import gzip, io, json, os, re, struct, subprocess, sys, tempfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
JAR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'notchian/versions/1.21.8/server-1.21.8.jar')
REPORTS = os.path.join(ROOT, 'notchian/generated/reports/registries.json')

# 1.21.8's obfuscated names: VillagerTrades, VillagerProfession, Items, Blocks
C_TRADES, C_PROF, C_ITEMS, C_BLOCKS = 'cuj', 'cui', 'dcz', 'dqb'
# Listing classes (VillagerTrades$...): EmeraldForItems, ItemsForEmeralds,
# ItemsAndEmeraldsToItems, DyedArmorForEmeralds, EnchantBookForEmeralds,
# EnchantedItemForEmeralds
L_EMERALD_FOR, L_FOR_EMERALDS, L_ITEMS_AND, L_DYED, L_BOOK, L_ENCHANTED = (
    'cuj$b', 'cuj$i', 'cuj$h', 'cuj$a', 'cuj$d', 'cuj$e')

PROFESSIONS = ['none', 'armorer', 'butcher', 'cartographer', 'cleric', 'farmer', 'fisherman', 'fletcher',
               'leatherworker', 'librarian', 'mason', 'nitwit', 'shepherd', 'toolsmith', 'weaponsmith']
# PoiTypes: the job site block of each profession
JOB_BLOCKS = {'blast_furnace': 'armorer', 'smoker': 'butcher', 'cartography_table': 'cartographer',
              'brewing_stand': 'cleric', 'composter': 'farmer', 'barrel': 'fisherman',
              'fletching_table': 'fletcher', 'cauldron': 'leatherworker', 'water_cauldron': 'leatherworker',
              'lava_cauldron': 'leatherworker', 'powder_snow_cauldron': 'leatherworker',
              'lectern': 'librarian', 'stonecutter': 'mason', 'loom': 'shepherd',
              'smithing_table': 'toolsmith', 'grindstone': 'weaponsmith'}

reg = json.load(open(REPORTS))


def reg_order(name):
    e = sorted(reg[name]['entries'].items(), key=lambda kv: kv[1]['protocol_id'])
    return [k.replace('minecraft:', '') for k, _ in e]


assert reg_order('minecraft:villager_profession') == PROFESSIONS
jar = zipfile.ZipFile(JAR)
tmp = tempfile.mkdtemp()
for c in (C_TRADES, C_PROF, C_ITEMS, C_BLOCKS):
    jar.extract(c + '.class', tmp)


def javap(c):
    return subprocess.run(['javap', '-c', '-p', '-cp', tmp, c], check=True, capture_output=True, text=True).stdout


def field_names(text, desc, names):
    # The class's static fields of type desc, in the order <clinit> sets them
    body = text.split('static {};', 1)[1]
    fields, last = {}, None
    for ln in body.splitlines():
        m = re.search(r'// String (\S+)', ln)
        if m:
            last = m.group(1)
        m = re.search(r'putstatic .*// Field (\w+):L%s;' % desc, ln)
        if m:
            k = len(fields)
            if last in names and names[k] != last:
                sys.exit('registration order mismatch at %s: %s vs %s' % (m.group(1), names[k], last))
            fields[m.group(1)] = names[k]
            last = None
    if len(fields) != len(names):
        sys.exit('%d fields of type %s, %d registry entries' % (len(fields), desc, len(names)))
    return fields


items = field_names(javap(C_ITEMS), 'dcr', reg_order('minecraft:item'))
blocks = field_names(javap(C_BLOCKS), 'dpz', reg_order('minecraft:block'))
profs = {}
for m in re.finditer(r'String (\w+)\s*\n.*\n\s*\d+: putstatic .*Field (\w+):Lamd;', javap(C_PROF)):
    profs[m.group(2)] = m.group(1)

# ------------------------------------------------- the TRADES lambda


def nargs(desc):
    a, n, i = desc[1:desc.index(')')], 0, 0
    while i < len(a):
        while a[i] == '[':
            i += 1
        i = a.index(';', i) + 1 if a[i] == 'L' else i + 1
        n += 1
    return n


lines = javap(C_TRADES).splitlines()
start = next(i for i, l in enumerate(lines) if l.strip() == 'private static void a(java.util.HashMap);')
stack, trades = [], {}
for l in lines[start + 2:]:
    m = re.match(r'\s*\d+: (\w+)\s*(.*)', l)
    if not m:
        continue
    op, rest = m.groups()
    if op == 'return':
        break
    if op.startswith('iconst_'):
        stack.append(int(op[7:].replace('m1', '-1')))
    elif op in ('bipush', 'sipush'):
        stack.append(int(rest.split()[0]))
    elif op in ('ldc', 'ldc_w'):
        v = rest.split('//')[1].strip()
        kind, val = v.split(None, 1)
        stack.append(float(val.rstrip('f')) if kind == 'float' else int(val) if kind == 'int' else val)
    elif op == 'getstatic':
        cls, fld = rest.split('Field ')[1].split(':')[0].split('.')
        stack.append(('item', items[fld]) if cls == C_ITEMS else ('item', blocks[fld]) if cls == C_BLOCKS
                     else ('prof', profs[fld]) if cls == C_PROF else ('static', cls + '.' + fld))
    elif op == 'aload_0':
        stack.append('map')
    elif op == 'dup':
        stack.append(stack[-1])
    elif op == 'new':
        stack.append(['new', rest.split('class ')[1]])
    elif op == 'anewarray':
        stack.append([None] * stack.pop())
    elif op == 'aastore':
        v, i, a = stack.pop(), stack.pop(), stack.pop()
        a[i] = v
    elif op == 'pop':
        stack.pop()
    elif op.startswith('invoke'):
        name, desc = rest.split('Method ')[1].split(':', 1)
        n = nargs(desc)
        args = stack[len(stack) - n:]
        del stack[len(stack) - n:]
        if op == 'invokespecial':
            obj = stack.pop()
            obj[:] = ['obj', name.split('.')[0], args]
        elif op == 'invokevirtual':
            recv = stack.pop()
            if name.endswith('HashMap.put'):
                trades[args[0][1]] = args[1]
                stack.append(None)
            elif name.endswith('Builder.put'):
                recv[1].append((args[0], args[1]))
                stack.append(recv)
            elif name.endswith('Builder.build'):
                stack.append(dict(recv[1]))
            else:
                stack.append(('call', name, args))
        elif name == 'java/lang/Integer.valueOf':
            stack.append(args[0])
        elif name.endswith('ImmutableMap.of'):
            stack.append({args[i]: args[i + 1] for i in range(0, len(args), 2)})
        elif name.endswith('ImmutableMap.builder'):
            stack.append(['builder', []])
        elif name == 'a' and 'ImmutableMap' in desc:
            stack.append(args[0])
        elif not desc.endswith(')V'):
            stack.append(('call', name, args))
    else:
        sys.exit('unhandled bytecode: ' + l)


def item_of(v):
    # An Item, a Block (its item has the same name) or new ItemStack(item)
    if isinstance(v, tuple) and v[0] == 'item':
        return v[1]
    if isinstance(v, list) and v[0] == 'obj':
        return item_of(v[2][0])
    raise ValueError(v)


def offer(listing):
    # The MerchantOffer each listing makes (VillagerTrades$*.getOffer):
    # (cost A, count), (cost B, count) or None, (result, count), max uses,
    # villager XP, price multiplier; or a reason it's left out
    cls, a = listing[1], listing[2]
    if cls == L_EMERALD_FOR:
        n = len(a)
        emeralds = a[4] if n == 5 else 1
        return (item_of(a[0]), a[1]), None, ('emerald', emeralds), a[2], a[3], 0.05
    if cls == L_FOR_EMERALDS:
        if len(a) == 4:    # (item, emeralds, count, xp): 12 uses
            return ('emerald', a[1]), None, (item_of(a[0]), a[2]), 12, a[3], 0.05
        if len(a) == 5:    # (item, emeralds, count, uses, xp)
            return ('emerald', a[1]), None, (item_of(a[0]), a[2]), a[3], a[4], 0.05
        return ('emerald', a[1]), None, (item_of(a[0]), a[2]), a[3], a[4], a[5]
    if cls == L_ITEMS_AND:  # (from, count, emeralds, to, count, uses, xp, multiplier)
        return ('emerald', a[2]), (item_of(a[0]), a[1]), (item_of(a[3]), a[4]), a[5], a[6], a[7]
    if cls == L_DYED:       # (item, emeralds[, uses, xp]): 12 uses, 1 XP, 0.2
        uses, xp = (a[2], a[3]) if len(a) == 4 else (12, 1)
        return ('emerald', a[1]), None, (item_of(a[0]), 1), uses, xp, 0.2
    if cls == L_BOOK:
        return 'an enchanted book (no enchantments here)'
    if cls == L_ENCHANTED:
        return 'an enchanted %s (no enchantments here)' % item_of(a[0])
    raise ValueError(listing)

# ------------------------------------------------- village templates


def nbt_read(buf, i, t):
    if t == 1: return struct.unpack_from('>b', buf, i)[0], i + 1
    if t == 2: return struct.unpack_from('>h', buf, i)[0], i + 2
    if t == 3: return struct.unpack_from('>i', buf, i)[0], i + 4
    if t == 4: return struct.unpack_from('>q', buf, i)[0], i + 8
    if t == 5: return struct.unpack_from('>f', buf, i)[0], i + 4
    if t == 6: return struct.unpack_from('>d', buf, i)[0], i + 8
    if t == 7:
        n = struct.unpack_from('>i', buf, i)[0]
        return bytes(buf[i + 4:i + 4 + n]), i + 4 + n
    if t == 8:
        n = struct.unpack_from('>H', buf, i)[0]
        return buf[i + 2:i + 2 + n].decode('utf8', 'replace'), i + 2 + n
    if t == 9:
        et, n = buf[i], struct.unpack_from('>i', buf, i + 1)[0]
        i += 5
        out = []
        for _ in range(n):
            v, i = nbt_read(buf, i, et)
            out.append(v)
        return out, i
    if t == 10:
        d = {}
        while True:
            tt = buf[i]
            i += 1
            if tt == 0:
                return d, i
            n = struct.unpack_from('>H', buf, i)[0]
            name = buf[i + 2:i + 2 + n].decode()
            d[name], i = nbt_read(buf, i + 2 + n, tt)
    if t == 11:
        n = struct.unpack_from('>i', buf, i)[0]
        return list(struct.unpack_from('>%di' % n, buf, i + 4)), i + 4 + 4 * n
    if t == 12:
        n = struct.unpack_from('>i', buf, i)[0]
        return list(struct.unpack_from('>%dq' % n, buf, i + 4)), i + 4 + 8 * n
    raise ValueError(t)


def template(name):
    raw = gzip.decompress(jar.read('data/minecraft/structure/%s.nbt' % name.split(':')[1]))
    return nbt_read(raw, 3 + struct.unpack_from('>H', raw, 1)[0], 10)[0]


src = open(os.path.join(ROOT, 'src/ow_data.c')).read()
tnames = re.findall(r'"([^"]+)"', re.search(r'od_template_names\[OD_NTEMPLATES\] = \{(.*?)\};', src, re.S).group(1))
sites, spawns = [], []
for t, name in enumerate(tnames):
    if ':village/' not in name:
        continue
    d = template(name)
    pal = d['palette'] if 'palette' in d else d['palettes'][0]
    for b in d['blocks']:
        block = pal[b['state']]['Name'].replace('minecraft:', '')
        if block in JOB_BLOCKS:
            sites.append((t, b['pos'], JOB_BLOCKS[block], name))
    if '/villagers/' in name:
        (e,) = d['entities']
        vd = e['nbt']['VillagerData']
        baby = e['nbt'].get('Age', 0) < 0
        prof = vd['profession'].replace('minecraft:', '')
        assert prof in ('none', 'nitwit') and e['nbt']['id'] == 'minecraft:villager'
        spawns.append((t, e['blockPos'], 'VK_BABY' if baby else 'VK_NITWIT' if prof == 'nitwit' else 'VK_UNEMPLOYED', name))
    elif d['entities']:
        assert all('villager' not in e['nbt']['id'] for e in d['entities']), name

# ------------------------------------------------- output

out = []
w = out.append
w('// Generated by tools/villager_data.py from the vanilla 1.21.8 server jar')
w('// (VillagerTrades, the village templates). Do not edit.')
w('#include <stdint.h>')
w('')
w('#include "registries.h"')
w('#include "ow_data.h"')
w('#include "villager_data.h"')
w('')
w('#if OD_NTEMPLATES != %d' % len(tnames))
w('  #error "villager_data.c is out of date with ow_data.c: rerun tools/villager_data.py"')
w('#endif')
w('')
w('// Level 1 offers of each profession, in VillagerTrades order. A novice')
w('// gets two of them, picked at random (Villager.updateTrades).')
w('const VDTrade vd_trades[] = {')
first, rows, skipped = [], 0, []
for p in PROFESSIONS:
    first.append(rows)
    if p not in trades:
        continue
    w('  // %s' % p)
    for listing in trades[p][1]:
        o = offer(listing)
        if isinstance(o, str):
            w('  // (left out: %s)' % o)
            skipped.append('%s: %s' % (p, o))
            continue
        (ai, ac), b, (ri, rc), uses, xp, mult = o
        bi, bc = b if b else (None, 0)
        w('  { I_%s, %d, %s, %d, I_%s, %d, %d, %d, %d },' % (
            ai, ac, 'I_' + bi if bi else '0', bc, ri, rc, uses, xp, round(mult * 100)))
        rows += 1
first.append(rows)
w('};')
w('')
w('// First vd_trades row of each profession (VillagerProfession registry')
w('// order), and one past the last')
w('const uint8_t vd_prof_first[VD_NPROFESSIONS + 1] = { %s };' % ', '.join(map(str, first)))
w('')
w('// Job site blocks in the village templates, by template (od_templates')
w('// index, sorted): template position and profession')
w('const VDSite vd_sites[VD_NSITES] = {')
for t, (x, y, z), p, name in sites:
    w('  { %d, %d, %d, %d, VP_%s }, // %s' % (t, x, y, z, p.upper(), name.split('/')[-1]))
w('};')
w('')
w('// The village "villagers" templates: where their villager stands, and what')
w('// it is (nitwit, baby, or unemployed: it takes a job at a free job site)')
w('const VDSpawn vd_spawns[VD_NSPAWNS] = {')
for t, (x, y, z), k, name in spawns:
    w('  { %d, %d, %d, %d, %s }, // %s' % (t, x, y, z, k, name.replace('minecraft:village/', '')))
w('};')
print('\n'.join(out))
print('// %d trades, %d job sites, %d villager templates; left out: %s' % (rows, len(sites), len(spawns), '; '.join(skipped)), file=sys.stderr)
print('#define VD_NTRADES %d\n#define VD_NSITES %d\n#define VD_NSPAWNS %d' % (rows, len(sites), len(spawns)), file=sys.stderr)
