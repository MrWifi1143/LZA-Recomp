#!/usr/bin/env python3
"""Regenerate missions_za.tsv and missions_pla.tsv (team shared missions) from the games' data with Legends Studio's CLI.

    python3 gen_tables.py [--za ROMFS] [--pla ROMFS] [--cli PATH] [--out DIR] [--fresh]

Read-only on the games: the CLI is only asked to describe / cat files. CLI output is cached in <out>/_work while it runs and
deleted at the end (it holds game text / files) unless --keep-work; --fresh ignores an old cache. No game text goes into the tables: ids, label names / hashes, numbers, positions, enum words only.
"""
import argparse, concurrent.futures as cf, hashlib, json, os, re, struct, subprocess, sys

AP = argparse.ArgumentParser()
AP.add_argument('--cli', default=os.environ.get('LEGENDS_STUDIO_CLI', 'legends-studio-cli'))
AP.add_argument('--za', default=os.environ.get('ZA_ROMFS', 'extracted/romfs'))
AP.add_argument('--pla', default=os.environ.get('PLA_ROMFS', 'extracted/romfs'))
AP.add_argument('--out', default=os.path.dirname(os.path.abspath(__file__)))
AP.add_argument('--fresh', action='store_true')
AP.add_argument('--keep-work', action='store_true', help='keep <out>/_work (CLI output cache: holds game text and files)')
AP.add_argument('--only', choices=['za', 'pla'])
ARGS = AP.parse_args()
WORK = os.path.join(ARGS.out, '_work')
os.makedirs(WORK, exist_ok=True)


def cli(romfs, *args, cache=True):
    """The CLI's stdout for these arguments (cached by argument list)."""
    key = hashlib.sha1(json.dumps([romfs] + list(args)).encode()).hexdigest()[:16]
    p = os.path.join(WORK, 'cli_' + key + '.txt')
    if cache and not ARGS.fresh and os.path.exists(p):
        return open(p, encoding='utf8', errors='replace').read()
    r = subprocess.run([ARGS.cli, romfs] + list(args), capture_output=True, cwd=WORK, timeout=600)
    out = r.stdout.decode('utf8', 'replace')
    with open(p, 'w', encoding='utf8') as f:
        f.write(out)
    return out


def cli_cat(romfs, path):
    """A game file's bytes (CLI cat into the work folder)."""
    dst = os.path.join(WORK, path.replace('/', '_'))
    if ARGS.fresh or not os.path.exists(dst):
        subprocess.run([ARGS.cli, romfs, 'cat', path, dst], capture_output=True, cwd=WORK, timeout=600)
    return open(dst, 'rb').read()


def pmap(fn, items, n=8):
    with cf.ThreadPoolExecutor(n) as ex:
        return list(ex.map(fn, items))


def fnv64(s):
    h = 0xcbf29ce484222645
    for c in s.encode():
        h = ((h ^ c) * 0x100000001b3) & 0xffffffffffffffff
    return h


EMPTY = fnv64('')


# ---------------------------------------------------------------------------------------------------------------------
# FlatBuffer reading (schema-less: field index -> offset)

class T:
    def __init__(s, b, o):
        s.b, s.o = b, o
        vt = o - struct.unpack_from('<i', b, o)[0]
        n = (struct.unpack_from('<H', b, vt)[0] - 4) // 2
        s.fs = [struct.unpack_from('<H', b, vt + 4 + 2 * i)[0] for i in range(n)]

    def has(s, i): return i < len(s.fs) and s.fs[i] != 0
    def p(s, i): return s.o + s.fs[i]
    def u32(s, i): return struct.unpack_from('<I', s.b, s.p(i))[0] if s.has(i) else None
    def u8(s, i): return s.b[s.p(i)] if s.has(i) else None
    def u64(s, i): return struct.unpack_from('<Q', s.b, s.p(i))[0] if s.has(i) else None

    def _ref(s, i): return s.p(i) + struct.unpack_from('<I', s.b, s.p(i))[0]

    def str(s, i):
        if not s.has(i): return None
        r = s._ref(i)
        return s.b[r + 4:r + 4 + struct.unpack_from('<I', s.b, r)[0]].decode('utf8')

    def tab(s, i): return T(s.b, s._ref(i)) if s.has(i) else None

    def vec(s, i):
        if not s.has(i): return None
        r = s._ref(i)
        n = struct.unpack_from('<I', s.b, r)[0]
        return [T(s.b, r + 4 + 4 * k + struct.unpack_from('<I', s.b, r + 4 + 4 * k)[0]) for k in range(n)]

    def svec(s, i):
        if not s.has(i): return None
        r = s._ref(i)
        out = []
        for k in range(struct.unpack_from('<I', s.b, r)[0]):
            e = r + 4 + 4 * k
            q = e + struct.unpack_from('<I', s.b, e)[0]
            out.append(s.b[q + 4:q + 4 + struct.unpack_from('<I', s.b, q)[0]].decode('utf8'))
        return out

    def u32vec(s, i):
        if not s.has(i): return None
        r = s._ref(i)
        return [struct.unpack_from('<I', s.b, r + 4 + 4 * k)[0] for k in range(struct.unpack_from('<I', s.b, r)[0])]


def root(b): return T(b, struct.unpack_from('<I', b, 0)[0])


def fmt_pos(p):
    return ('-', '-', '-') if p is None else tuple('%.1f' % v for v in p)


# =====================================================================================================================
# Legends: Z-A
# =====================================================================================================================

ZA_KINDS = {1: 'talk', 2: 'arrive', 3: 'door', 4: 'examine', 5: 'walk', 10: 'after', 12: 'win_trainer', 13: 'lose_trainer',
            20: 'win_boss', 21: 'lose_boss', 33: 'win_wild', 34: 'lose_wild', 59: 'win_last', 60: 'lose_last', 64: 'catch'}
ZA_WIN = {12, 20, 33, 59}
OWN_NUM = [0]
ZA_FLAVOR_CMDS = {3, 31, 32, 33, 46, 51, 61, 83, 28, 30, 6, 73}  # (says, HUD, sound, weather, position, continue point...)


def za_quests():
    """The 4 quest bins: [(category, quest dict)] (same reading as kit/qfb2.py)."""
    out = []
    for cat in ('main', 'sub', 'dlc', 'momiji'):
        b = cli_cat(ARGS.za, 'ik_event/bin/quest/%s_quest.bin' % cat)
        for q in root(b).vec(0):
            d = {'id': q.str(0), 'work': q.str(5), 'title': q.str(6), 'category': q.u32(7), 'rewards': [], 'stages': []}
            for r in q.vec(10) or []:
                d['rewards'].append((r.u32(0), r.svec(1) or []))
            for s in q.vec(12) or []:
                st = {'progress': s.u32(0), 'done': za_groups(s, 2), 'label': None, 'markers': []}
                pu = s.tab(3)
                if pu:
                    st['label'] = pu.str(0)
                    for m in pu.vec(1) or []:
                        st['markers'].append((m.str(0), m.str(1)))
                d['stages'].append(st)
            out.append((cat, d))
    return out


def za_groups(t, f):
    """[group [(name, op, [params])]] (all groups must hold; one cond of a group)."""
    gs = []
    for g in t.vec(f) or []:
        gs.append([(c.str(0), c.u32(1) or 0, c.svec(2) or []) for c in g.vec(0) or []])
    return gs


def za_cmds(t, f):
    return [(c.u32(0) or 0, [x for x in (c.svec(1) or [])]) for c in t.vec(f) or []]


def za_triggers(quests):
    """Every trigger file of the game: its hash found among the file list by the names the game builds (as Studio does)."""
    listing = cli(ARGS.za, 'ls')
    hashes, named = set(), []
    for line in listing.splitlines():
        if line.startswith('#'):
            hashes.add(int(line[1:], 16))
        elif line.startswith('ik_event/bin/trigger/') and line.endswith('.bin'):
            named.append(line)
    tp = 'ik_event/bin/trigger/'
    cands = []
    for _, q in quests:
        for k in ('sub', 'dlc', 'main', 'momiji'):
            cands.append(tp + '%s/trigger_%s.bin' % (k, q['id']))
    for n in range(100):
        cands += [tp + 'main/trigger_main_%02d.bin' % n, tp + 'dlc/trigger_dlc_%02d.bin' % n]
    for k in ('trainer_battle', 'wild_battle', 'boss_battle', 'last_battle'):
        for n in range(1000):
            for f in ('%d', '%02d', '%03d', '%04d'):
                cands.append(tp + ('%s/trigger_%s_' + f + '.bin') % (k, k, n))
    for a in ('t1', 't2', 't3', 't4', 't1_last_battle', 'zone', 'a01', 'a02', 'a03', 'a04', 'a05', 'd01', 'd02'):
        cands.append(tp + 'map/trigger_map_%s.bin' % a)
    paths = sorted(set([p for p in cands if fnv64(p) in hashes] + named))
    trigs = []
    for p, b in zip(paths, pmap(lambda p: cli_cat(ARGS.za, p), paths)):
        if len(b) < 8:
            continue
        file = p.rsplit('/', 1)[1][:-4]
        for i, e in enumerate(root(b).vec(0) or []):
            body = e.tab(0)
            if body is None:
                continue
            t = {'file': file, 'entry': i, 'kind': body.u32(0) or 0, 'targets': body.svec(1) or [], 'rules': []}
            for r in body.vec(2) or []:
                cs = []
                for lst in r.vec(1) or []:
                    cs += za_cmds(lst, 0)
                t['rules'].append({'groups': za_groups(r, 0), 'cmds': cs, 'trig': t})
            trigs.append(t)
    return paths, trigs


def za_phases():
    out = []
    for p in ('ik_event/bin/phase/phase.bin', 'ik_event/bin/phase/dlc_phase.bin'):
        b = cli_cat(ARGS.za, p)
        for t in root(b).vec(0) or []:
            out.append({'number': t.u32(0), 'groups': za_groups(t, 1), 'cmds': za_cmds(t, 2)})
    return out


def za_zone_pos(names):
    """pos_ zone -> (map, (x, y, z)) via `zaevents zones <name>` (its first place)."""
    def one(n):
        txt = cli(ARGS.za, 'zaevents', 'zones', n)
        for line in txt.splitlines():
            m = re.match(r'^(\S+)\s+(\S+)\s+.*?\bat (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)\s+size', line)
            if m and m.group(1) == n:
                return n, (m.group(2), tuple(float(m.group(i)) for i in (3, 4, 5)))
        return n, None
    return dict(pmap(one, sorted(names)))


def cond_ok(op, a, ps):
    """op (1 ==, 2 !=, 3 <, 4 <=, 5 >, 6 >=, 7/8 in [lo, hi]) of value a against the params ps."""
    try:
        a, v = int(a), [int(x) for x in ps if x != '']
    except ValueError:
        return None
    if op in (7, 8) and len(v) >= 2:
        return v[0] <= a <= v[1]
    if not v:
        return None
    b = v[0]
    return {1: a == b, 2: a != b, 3: a < b, 4: a <= b, 5: a > b, 6: a >= b}.get(op)


def za_rule_work_match(rule, work, value):
    """True when the rule's conditions name the work and none of its groups fails on it for that value (a group fails
    when all its alternatives are conditions on the work and none holds)."""
    named = False
    for g in rule['groups']:
        res = [cond_ok(op, value, ps[1:]) if n == 'work_condition' and len(ps) >= 2 and ps[0] == work else None for (n, op, ps) in g]
        if any(r is not None for r in res):
            if all(r is False for r in res):
                return False
            named |= any(r and op != 2 for r, (n, op, ps) in zip(res, g))  # (a "!= 255" alone doesn't make it this stage's)
    return named


def za_rule_flags_read(rule):
    return [ps[0] for g in rule['groups'] for (n, op, ps) in g if n == 'flag_condition' and ps]


def za_flag_ok(name, own):
    """A flag a shared step may set: an event's own flag of this quest, or a temp flag."""
    if name.startswith('TEMP_') or any(name.startswith('flag_' + p) for p in own):
        return True
    m = re.search(r'sub(?:quest)?_?0*(\d+)', name, re.I)  # (flag_pos_subquest043_..., quest-local flags)
    return bool(m and own and int(m.group(1)) == OWN_NUM[0])


def za_own_prefixes(qid):
    m = re.match(r'sub_0*(\d+)$', qid)
    if m:
        n = int(m.group(1))
        return ['Ev_sub_%03d_' % n, 'Ev_sub_%d_' % n, 'Ev_sub%03d' % n]
    return []


def za_classify(cat, q, st, idx):
    """kind, share, note for one stage."""
    W, P = q['work'], st['progress']
    flags, other = [], []
    for g in st['done']:
        for (n, op, ps) in g:
            if n == 'flag_condition' and op == 1 and ps:
                flags.append(ps[0])
            elif n != 'force_condition':
                other.append(n)
    if cat == 'momiji' or (not flags and other):
        names = ' '.join(other)
        if re.search(r'capture|encyclopedia|evolution|fossil', names):
            return 'CATCH', 'own-state'
        if re.search(r'battle_wins|crystal_destroyed', names):
            return 'DEFEAT', 'own-state'
        if re.search(r'wild_zone|round_trip|bench|cafe', names):
            return 'REACH', 'own-state'
        return 'OTHER', 'own-state'
    if not flags:
        return 'OTHER', 'no done condition'
    events = [f[5:] for f in flags if f.startswith('flag_')]
    if len(flags) > 1 or other:
        return 'OTHER', 'composite'
    # backward: the rules running the done event (or setting its flag), through "after the event" links
    chain, kinds, seen = [], set(), set()
    todo = list(events)
    by_phase = False
    depth = 0
    while todo and depth < 5:
        nxt = []
        for e in todo:
            if e in seen:
                continue
            seen.add(e)
            by_phase |= e in ZA_PHASE_RUNS
            for r in ZA_RUNS.get(e, []):
                chain.append(r)
                t = r['trig']
                kinds.add(t['kind'])
                if t['kind'] == 10 and t['targets']:
                    nxt.append(t['targets'][0])
        todo, depth = nxt, depth + 1
    backward = bool(chain)
    # forward: the rules that hold at this stage (their work condition) and the "after the event" rules they lead to
    fwd = [r for r in ZA_RULES if za_rule_work_match(r, W, P) and any(c[0] not in ZA_FLAVOR_CMDS for c in r['cmds'])]
    fkinds = set(r['trig']['kind'] for r in fwd)
    todo, seen2, depth = list(fwd), set(), 0
    while todo and depth < 5:
        nxt = []
        for r in todo:
            for (cid, ps) in r['cmds']:
                if cid == 22 and ps and ps[0] not in seen2:
                    seen2.add(ps[0])
                    for r2 in ZA_AFTER.get(ps[0], []):
                        fwd.append(r2)
                        nxt.append(r2)
        todo, depth = nxt, depth + 1
    fcmds = set(c[0] for r in fwd for c in r['cmds'])
    bcmds = set(c[0] for r in chain for c in r['cmds'])
    if backward:
        k, c, note = kinds, bcmds, 'run by trigger'
    elif fwd:
        k, c, note = fkinds | set(r['trig']['kind'] for r in fwd), fcmds, 'battle end / not run by trigger'
    elif by_phase:
        return 'CUTSCENE', 'run by phase'
    else:
        return 'OTHER', 'done event not run by any trigger or phase'
    if 64 in k:
        kind = 'CATCH'
    elif k & ZA_WIN or c & {23, 53}:
        kind = 'DEFEAT'
    elif 4 in k or 76 in k:  # (76: a field move used on a quest gimmick object)
        kind = 'COLLECT'
    elif 5 in k:
        kind = 'REACH'
    elif 1 in k:
        kind = 'TALK'
    elif k & {2, 3, 10, 38, 47}:
        kind = 'CUTSCENE'
    else:
        kind = 'OTHER'
    if not backward and kind == 'TALK' and not (c & {23, 53}):
        note = 'guess: done event not run by trigger'
    st['_chain'] = chain + fwd
    return kind, note


def za_share(cat, q, st, kind):
    """1 when a teammate may be credited for this step (rules in the task / README), with the reason when 0."""
    if cat != 'sub':
        return 0, 'not a side mission'
    if st['progress'] < 10:
        return 0, 'offer (not taken yet)'
    if kind not in ('DEFEAT', 'CATCH', 'REACH', 'COLLECT'):
        return 0, 'kind'
    own = za_own_prefixes(q['id'])
    OWN_NUM[0] = int(re.sub(r'\D', '', q['id']) or -1)
    for r in st.get('_chain', []):
        for (cid, ps) in r['cmds']:
            if cid in (25, 26, 10):
                return 0, 'item/pokemon %d' % cid
            if cid in (58, 91):
                return 0, 'story'
            if cid in (9, 92, 93) and ps and ps[0] != q['work'] and not ps[0].startswith('TEMP_'):
                return 0, 'work ' + ps[0]
            if cid == 8 and ps and not za_flag_ok(ps[0], own):
                return 0, 'flag ' + ps[0]
            if cid in (65, 123) and ps and ps[0] != q['id']:
                return 0, 'other quest'
    return 1, ''


def za_main():
    global ZA_RUNS, ZA_AFTER, ZA_RULES, ZA_PHASE_RUNS
    quests = za_quests()
    _, trigs = za_triggers(quests)
    phases = za_phases()
    ZA_RULES = [r for t in trigs for r in t['rules']]
    ZA_RUNS, ZA_AFTER = {}, {}
    for t in trigs:
        for r in t['rules']:
            for (cid, ps) in r['cmds']:
                if cid == 22 and ps:
                    ZA_RUNS.setdefault(ps[0], []).append(r)
                if cid == 8 and ps and ps[0].startswith('flag_') and (len(ps) < 2 or ps[1].upper() != 'FALSE'):
                    ZA_RUNS.setdefault(ps[0][5:], []).append(r)
        if t['kind'] == 10 and t['targets']:
            ZA_AFTER.setdefault(t['targets'][0], []).extend(t['rules'])
    ZA_PHASE_RUNS = set(ps[0] for p in phases for (cid, ps) in p['cmds'] if cid == 22 and ps)
    zones = set(m[1] for _, q in quests for st in q['stages'] for m in st['markers'][:1] if m[1] and m[1].startswith('pos_'))
    zpos = za_zone_pos(zones)
    rows, notes = [], []
    for cat, q in quests:
        sts = q['stages']
        for i, st in enumerate(sts):
            if st['progress'] == 255:
                continue
            nxt = 255
            for s2 in sts[i + 1:]:
                if s2['progress'] > st['progress']:
                    nxt = s2['progress']
                    break
            kind, note = za_classify(cat, q, st, i)
            share, why = za_share(cat, q, st, kind)
            mk = st['markers'][0] if st['markers'] else (None, None)
            pos = None
            if mk[1] and mk[1].startswith('pos_') and zpos.get(mk[1]):
                pos = zpos[mk[1]][1]
            last = all(s2['progress'] == 255 or s2['progress'] <= st['progress'] for s2 in sts[i + 1:])
            rw = '-'
            if last and q['rewards']:
                parts = []
                for (k, ps) in q['rewards']:
                    if k == 1 and ps: parts.append('money:%s' % ps[0])
                    elif k == 2 and len(ps) >= 2: parts.append('item:%sx%s' % (ps[0], ps[1]))
                    elif k == 6 and ps: parts.append('momiji:%s' % ps[0])
                    else: parts.append('kind%d:%s' % (k, '/'.join(ps)))
                rw = ';'.join(parts)
            x, y, z = fmt_pos(pos)
            rows.append([q['id'], q['work'] or '-', cat, str(st['progress']), str(nxt), kind, str(share), st['label'] or '-',
                         q['title'] or '-', mk[0] or '-', mk[1] or '-', x, y, z, rw])
            notes.append((q['id'], st['progress'], kind, share, note, why))
            takes = any(cid in (26, 10) for r in st.get('_chain', []) for (cid, _) in r['cmds'])
            rows[-1].append('1' if takes else '0')
    return later_takes(rows, notes, 0, 3, 6), notes


def later_takes(rows, notes, c_id, c_stage, c_share):
    """2026-12-06: a step is never shared when a LATER step of the same mission takes an item or a Pokemon (turn-ins):
    the step skipped by the credit may be the one whose event gave it (event scripts aren't scanned: e.g. Z-A
    sub_0003's ring). The marker column each row got last ('1' / '0') is dropped here."""
    out = []
    for i, r in enumerate(rows):
        takes_later = any(o[-1] == '1' and o[c_id] == r[c_id] and int(o[c_stage]) > int(r[c_stage]) for o in rows)
        r2 = r[:-1]
        if takes_later and r2[c_share] == '1':
            r2[c_share] = '0'
            n = list(notes[i])
            n[5] = 'a later step takes an item / Pokemon'
            notes[i] = tuple(n)
        out.append(r2)
    return out


# =====================================================================================================================
# Legends: Arceus
# =====================================================================================================================

PLA_KINDS = [  # (the CLI's trigger wording -> what starts it)
    ("this script has run", 'script'), ("you talk to", 'talk'), ("you enter the zone", 'zone'), ("you stay in the zone", 'zone'),
    ("you're in the area", 'inarea'), ("you arrive in", 'arrive'), ("you pick a Pokemon for", 'pick'), ("you examine", 'examine'),
    ("you beat the trainer", 'win'), ("you win the event battle with", 'win'), ("you finish the Noble battle", 'win'),
    ("you win the battle", 'win'), ("you lose", 'lose'), ("you catch the event Pokemon", 'catchev'), ("you catch", 'catch'),
    ("you go through the door", 'door')]
PLA_KIND_WORD = {'win': 'DEFEAT', 'catch': 'CATCH', 'catchev': 'CATCH', 'examine': 'COLLECT', 'zone': 'REACH', 'inarea': 'REACH',
                 'talk': 'TALK', 'pick': 'TALK', 'arrive': 'CUTSCENE', 'door': 'CUTSCENE', 'lose': 'OTHER', 'script': 'OTHER'}
PLA_PRIO = ['CATCH', 'DEFEAT', 'COLLECT', 'REACH', 'TALK', 'CUTSCENE', 'OTHER']


def pla_parse_trigger(s):
    """'When you ... (conds): a; b' -> {kind, where, conds, actions}."""
    s = s[len('When '):]
    kind = 'other'
    for ph, k in PLA_KINDS:
        if s.startswith(ph):
            kind, s = k, s[len(ph):]
            break
    if kind == 'script':
        s = s[1:].lstrip()  # (": Ev_x (conds): actions")
    # the where / conditions part ends at the first ": " outside parentheses
    depth, cut = 0, -1
    for i, ch in enumerate(s):
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        elif ch == ':' and depth == 0 and s[i + 1:i + 2] == ' ':
            cut = i
            break
    head, acts = (s[:cut], s[cut + 2:]) if cut >= 0 else (s, '')
    conds = ''
    m = re.search(r'\((.*)\)\s*$', head)
    if m:
        conds, head = m.group(1), head[:m.start()]
    return {'kind': kind, 'where': head.strip(), 'conds': conds, 'actions': [a.strip() for a in acts.split('; ') if a.strip()]}


def pla_load():
    names = {}
    for line in cli(ARGS.pla, 'quests').splitlines():
        m = re.match(r'^(\S+)\s+#\d+', line)
        if m:
            names[fnv64(m.group(1))] = m.group(1)
    full = cli(ARGS.pla, 'quests', 'all')
    blocks, cur = {}, None
    for line in full.splitlines():
        m = re.match(r'^(\S+)\s+#\d+\s', line)
        if m and m.group(1) in names.values():
            cur = blocks.setdefault(m.group(1), {'text': [], 'triggers': []})
            continue
        if cur is None:
            continue
        if line.startswith('  trigger: '):
            cur['triggers'].append(pla_parse_trigger(line[len('  trigger: '):]))
        else:
            cur['text'].append(line)
    quests = []
    for cat in ('main', 'sub'):
        b = cli_cat(ARGS.pla, 'bin/event/event_progress/quest_list_%s.bin' % cat)
        for q in root(b).vec(0) or []:
            name = names.get(q.u64(1), '#%016x' % (q.u64(1) or 0))
            vals = q.u32vec(8) or []
            obj = [t.u64(0) for t in q.vec(11) or []]
            mk = [(t.u64(0), t.u64(1)) for t in q.vec(12) or []]
            rws = []
            for k, t in enumerate(q.vec(6) or []):
                rws.append((t.u64(0), t.svec(1) or []))
            blk = blocks.get(name, {'text': [], 'triggers': []})
            txt = '\n'.join(blk['text'])
            mnames = re.findall(r'^  stage +\d+:.*?\| marker (\S+) in (\S+)\s*$', txt, re.M | re.S)
            quests.append({'name': name, 'cat': cat, 'title': q.u64(4), 'values': vals, 'obj': obj, 'markers': mk,
                           'marker_names': mnames, 'rewards': rws, 'triggers': blk['triggers'],
                           'stage_text': re.findall(r'^  stage +(\d+): (.*?) \| outline', txt, re.M | re.S)})
    return quests


def pla_positions(areas):
    """area -> {name: (x, y, z)}: its pos_ zones (`zones <area>`) and its objects (`level <area> _`: NPC placements)."""
    def one(area):
        d = {}
        for line in cli(ARGS.pla, 'level', area, '_').splitlines():
            m = re.match(r'^  (\S+)\s+\S+\s+at\s+(-?[\d.]+)\s+(-?[\d.]+)\s+(-?[\d.]+)', line)
            if m and m.group(1) not in d:
                d[m.group(1)] = tuple(float(m.group(i)) for i in (2, 3, 4))
        zt = cli(ARGS.pla, 'zones', area).splitlines()
        for i, line in enumerate(zt):
            m = re.match(r'^zone (\S+)', line)
            if m and i + 1 < len(zt):
                m2 = re.match(r'^\s+at (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)', zt[i + 1])
                if m2:
                    d.setdefault(m.group(1), tuple(float(m2.group(k)) for k in (1, 2, 3)))
        return area, d
    return dict(pmap(one, sorted(areas), 4))


PLA_ITEM_ADD, PLA_MONEY_ADD = fnv64('item_add'), fnv64('money_add')


def pla_req_range(conds, name):
    """(lo, hi) of 'request <name> a[ - b]' in a trigger's conditions, None when it names no value of it."""
    m = re.search(r'request %s (\d+)(?: - (\d+))?' % re.escape(name), conds)
    if not m:
        return None
    lo = int(m.group(1))
    return lo, int(m.group(2)) if m.group(2) else lo


def pla_moves(t, name):
    """The progress changes the trigger's actions make to the request: [('set', v) | ('end',) | ('adv',) | ('start',)]."""
    out = []
    for a in t['actions']:
        m = re.match(r"sets the request's progress %s (\d+)" % re.escape(name), a)
        if m: out.append(('set', int(m.group(1))))
        elif re.match(r'completes the request %s\b' % re.escape(name), a): out.append(('end',))
        elif re.match(r'advances the request %s$' % re.escape(name), a): out.append(('adv',))
        elif re.match(r'starts the request %s\b' % re.escape(name), a): out.append(('start',))
    return out


def pla_bad_action(a, q):
    """Why an action makes a step unshareable ('' when it doesn't)."""
    num = re.sub(r'\D', '', q['name'])
    own = re.compile(r'SUB_?0*%s(?!\d)' % (num.lstrip('0') or '0'), re.I)
    m = re.match(r'(sets|clears) flag (\S+)', a)
    if m:
        f = m.group(2)
        if f.startswith('FSYS_CLOTH_LINEUP') or f.endswith('_CLEAR_NPC_TALK'):
            return ''  # (shop lineup / the client's after-talk: cosmetic)
        if f.startswith(('FSYS_', 'FMAP_')) and not own.search(f):
            return 'world flag ' + f
        if f.startswith(('FSYS_', 'FMAP_')):
            return '' if f.startswith('FMAP_') else 'world flag ' + f
        return ''
    m = re.match(r'(?:sets|adds to) (\S+) ', a)
    if m and not a.startswith(('sets the ', 'sets flag')):
        w = m.group(1)
        if w.startswith(('WPHA_STORY', 'WSYS_')) or (w.startswith('WPHA_') and not own.search(w)):
            return 'world work ' + w
        return ''
    if re.match(r'(gives the item|takes the item|removes the item|takes the Pokemon|takes the shown|gives the Pokemon|evolves the shown|asks for a Pokemon)', a):
        return 'item/pokemon'
    if re.match(r'(starts|completes|advances) the request (\S+)', a) and not re.match(r'\S+ the request %s\b' % re.escape(q['name']), a):
        return 'other request'
    if re.match(r"sets the request's progress (\S+)", a) and not re.match(r"sets the request's progress %s\b" % re.escape(q['name']), a):
        return 'other request'
    if re.match(r'(rolls the mass outbreaks|starts a space-time distortion|unlocks)', a):
        return 'world ' + a.split()[0]
    return ''


def pla_verb_guess(text):
    """Kind from the objective's wording (English, read at generation time only): the fallback when no trigger names
    the step's value (main requests are moved by story triggers)."""
    t = text.lower()
    for k, ws in (('CATCH', ('catch',)), ('DEFEAT', ('defeat', 'battle', 'calm', 'quell', 'beat ')),
                  ('COLLECT', ('collect', 'gather', 'find ', 'look for', 'search', 'investigate', 'examine', 'obtain')),
                  ('REACH', ('go to', 'make your way', 'head ', 'travel', 'return to', 'visit', 'reach', 'meet')),
                  ('TALK', ('speak', 'talk', 'report', 'show ', 'ask ', 'tell '))):
        if any(w in t for w in ws):
            return k
    return 'OTHER'


def pla_main():
    quests = pla_load()
    areas = set()
    for q in quests:
        for (_, a) in q['marker_names']:
            if not a.startswith('#'):
                areas.add(a)
    pos = pla_positions(areas)
    rows, notes = [], []
    for q in quests:
        name, vals = q['name'], q['values']
        idx = [i for i, v in enumerate(vals) if v not in (0, 255)]
        nxt = {}
        for i in idx:
            later = [v for v in vals[i + 1:] if v > vals[i]]
            nxt[vals[i]] = min(later) if later else 255
        steps = sorted(set(vals[i] for i in idx))
        # each stage's moving triggers
        movers = {v: [] for v in steps}
        runs_by = {}
        for t in q['triggers']:
            for a in t['actions']:
                m = re.match(r'runs (Ev\S+)', a)
                if m: runs_by.setdefault(m.group(1), []).append(t)
        for t in q['triggers']:
            rr = pla_req_range(t['conds'], name)
            inr = [v for v in steps if rr and rr[0] <= v <= rr[1]]
            for mv in pla_moves(t, name):
                if mv[0] == 'set':
                    src = [v for v in (inr if rr else steps) if nxt[v] == mv[1]] or [v for v in inr if v < mv[1]]
                elif mv[0] == 'end':
                    src = inr if rr else ([v for v in steps if nxt[v] == 255][-1:])
                elif mv[0] == 'start':
                    src = [v for v in steps if v < 10]
                else:
                    src = inr
                for v in src:
                    if t not in movers[v]:
                        movers[v].append(t)
        texts = dict((int(v), s) for v, s in q['stage_text'])
        last = max([v for v in steps if nxt[v] == 255] or [0])
        for k, v in enumerate(vals):
            if v in (0, 255) or v not in movers:
                continue
            ts = movers[v]
            kinds = []
            for t in ts:
                kd = t['kind']
                if kd == 'script':  # (what ran the script)
                    ev = t['where'].split()[0] if t['where'] else ''
                    kd = next((o['kind'] for o in runs_by.get(ev, []) if o['kind'] != 'script'), 'script')
                kinds.append(kd)
            words = [PLA_KIND_WORD.get(kd, 'OTHER') for kd in kinds]
            note = ''
            gated = [t for t in ts if pla_req_range(t['conds'], name)]
            if not ts and v < 10:
                kind, note = 'TALK', 'offered (request board / client)'
            elif not ts or (q['cat'] == 'main' and not gated):  # (main: story-gated triggers, no step value to tie them to)
                kind, note = pla_verb_guess(texts.get(v, '')), 'guess: objective wording (no trigger names this value)'
            else:
                kind = min(words, key=PLA_PRIO.index)
                if kind == 'OTHER':
                    g = pla_verb_guess(texts.get(v, ''))
                    if g != 'OTHER':
                        kind, note = g, 'guess: trigger kind ' + '/'.join(sorted(set(kinds)))
            share, why = 1, ''
            if q['cat'] != 'sub' or not name.startswith('sub_'):
                share, why = 0, 'main'
            elif v < 10:
                share, why = 0, 'offer (not taken yet)'
            elif kind not in ('DEFEAT', 'CATCH', 'REACH', 'COLLECT') or note.startswith('guess'):
                share, why = 0, 'kind'
            elif 'catchev' in kinds:
                share, why = 0, 'event pokemon'
            else:
                for t in ts:
                    for a in t['actions']:
                        b = pla_bad_action(a, q)
                        if b and not b.startswith('world unlocks'):
                            share, why = 0, b
                            break
                    if not share:
                        break
            mk = q['marker_names'][k] if k < len(q['marker_names']) else None
            tgt, area = mk if mk else ('#%016x' % q['markers'][k][0], '#%016x' % q['markers'][k][1]) if k < len(q['markers']) else ('-', '-')
            if tgt == '#%016x' % EMPTY: tgt = '-'
            if area == '#%016x' % EMPTY: area = '-'
            p = pos.get(area, {}).get(tgt)
            rw = '-'
            if v == last:
                parts = []
                for (kd, args) in q['rewards']:
                    if kd == PLA_ITEM_ADD and len(args) >= 2: parts.append('item:%sx%s' % (args[0], args[1]))
                    elif kd == PLA_MONEY_ADD and args: parts.append('money:%s' % args[0])
                rw = ';'.join(parts) or '-'
            x, y, z = fmt_pos(p)
            oh = q['obj'][k] if k < len(q['obj']) else None
            rows.append([name, q['cat'], str(v), str(nxt[v]), kind, str(share),
                         '-' if not oh or oh == EMPTY else '%016x' % oh, '%016x' % (q['title'] or 0), area, tgt, x, y, z, rw])
            notes.append((name, v, kind, share, note, why, '/'.join(kinds)))
            takes = any(re.match(r'(takes the item|removes the item|takes the Pokemon|takes the shown|asks for a Pokemon)', a)
                        for t in ts for a in t['actions'])
            rows[-1].append('1' if takes else '0')
    return later_takes(rows, notes, 0, 2, 5), notes


def write_tsv(path, header, comments, rows):
    with open(path, 'w', encoding='utf8', newline='\n') as f:
        for c in comments:
            f.write('# ' + c + '\n')
        f.write('\t'.join(header) + '\n')
        for r in rows:
            f.write('\t'.join(r) + '\n')


def write_notes(path, notes):
    with open(path, 'w', encoding='utf8') as f:
        f.write('# id\tstage\tkind\tshare\thow the kind was found\twhy share is 0\ttrigger kinds (Arceus)\n')
        for n in notes:
            f.write('\t'.join(str(x) for x in n) + '\n')


if __name__ == '__main__':
    if ARGS.only != 'pla':
        rows, notes = za_main()
        write_tsv(os.path.join(ARGS.out, 'missions_za.tsv'),
                  ['quest_id', 'work', 'category', 'stage', 'next', 'kind', 'share', 'purpose_label', 'title_label',
                   'marker_map', 'marker_target', 'x', 'y', 'z', 'rewards'],
                  ['Legends Z-A missions per stage (gen_tables.py; see README.txt). No game text: labels, ids, numbers only.'], rows)
        write_notes(os.path.join(ARGS.out, 'notes_za.tsv'), notes)
        print('za: %d rows, %d share=1' % (len(rows), sum(r[6] == '1' for r in rows)))
    if ARGS.only != 'za':
        rows, notes = pla_main()
        write_tsv(os.path.join(ARGS.out, 'missions_pla.tsv'),
                  ['name', 'category', 'stage', 'next', 'kind', 'share', 'objective_hash', 'title_hash', 'area', 'target',
                   'x', 'y', 'z', 'rewards'],
                  ['Legends Arceus requests per stage (gen_tables.py; see README.txt). Hashes = FNV-1a 64 label hashes (questlist_*.tbl).'], rows)
        write_notes(os.path.join(ARGS.out, 'notes_pla.tsv'), notes)
        print('pla: %d rows, %d share=1' % (len(rows), sum(r[5] == '1' for r in rows)))
    if not ARGS.keep_work:
        import shutil
        shutil.rmtree(WORK, ignore_errors=True)
