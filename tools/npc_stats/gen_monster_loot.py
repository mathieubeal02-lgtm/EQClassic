#!/usr/bin/env python3
"""Generates sql/patches/044_monster_loot.sql: what each monster gives, and how often, as in the Quarm database (quarm_ref).

The loot tables of 2008 name the right items, mostly, but their odds come from a formula: lists at 25, 29, 31 or 58 %, one item of each,
all alike. An orc centurion gave a Crushbone Belt once in forty; there, where the odds were counted on real kills, once in four.

  who       our NPCs, matched with Quarm's by zone and name ('#' and trailing '_' ignored), the closest in level; those that stand in the
            zone there before those a script brings. Where several fit (four shadowed men, each with another weapon), ours gives what they
            give on average, by how many there are. An NPC we do not find, or that has no loot table there, keeps what it has.
  what      their lists as they are (fields: Zone/Include/LootRolls.h), cut to Velious and to the items the servers know. Notes and books
            that only those lists name are added to the items. Coin too.
  kept      an item that nobody would give any more stays with those who gave it, at the odds it had, unless it is later than Velious
            (Quarm gives it from Luclin on only) and no quest asks for it. So nothing of the period leaves the game.

Our tables and lists of before stay in the database, unused: restoring is giving the NPCs their old number back.

Reads the tables as they were before the patch. Usage: [QUESTS=<the servers' quests folder>] gen_monster_loot.py > ../../sql/patches/044_monster_loot.sql
"""
import collections
import glob
import os
import re
import sys

from gen_common import lines, quote, rows

Q = 'quarm_ref'
OWN = 1000000		# Quarm's numbers from there on are its own instances and additions
NEW = 5000000		# our number for its table or list: this + its number
MIXED, COPY, KEPT = NEW + 800000, NEW + 910000, NEW + 950000
QUESTS = os.environ.get('QUESTS', os.path.expanduser('~/eqc-server/quests'))
ELSEWHERE = {'cazicthule': 'cazicthule_old'}	# the zone as it was before its revamp
# Items that Quarm's lists of the period give and the servers do not know: documents whose text is in `books`, and three things.
ADDED = [17019, 17082, 18047, 18069, 18214, 18216, 18217, 18220, 18223, 18224, 18226, 18227, 18228, 18264, 18265, 18266, 18268, 18269,
         18270, 18271, 18317, 18822, 21964]


def plain(name):
    return name.replace('#', '').lower().strip('_')


def period(a):
    return ("(%s.min_expansion <= 2 AND (%s.max_expansion < 0 OR %s.max_expansion >= 2)" % (a, a, a)
            + (" AND (%s.content_flags IS NULL OR %s.content_flags = '')" % (a, a)) + ")")


def num(x):
    return ('%.3f' % x).rstrip('0').rstrip('.')


# ---- who is where
def people(db, table):
    return {int(r[0]): (r[1], int(r[2]), int(r[3])) for r in rows("SELECT id, name, level, loottable_id FROM %s" % table, db)}


def places(npcs, db, entries='1', points='1'):
    groups, at = collections.defaultdict(list), collections.defaultdict(collections.Counter)
    for g, n, c in rows("SELECT spawngroupID, npcID, chance FROM spawnentry e WHERE " + entries, db):
        groups[int(g)].append((int(n), float(c)))
    for z, g in rows("SELECT zone, spawngroupID FROM spawn2 s WHERE " + points, db):
        total = sum(c for _, c in groups[int(g)]) or 1
        for n, c in groups[int(g)]:
            if n in npcs:
                at[n][z] += c / total
    return at


ours, theirs = people('eqclassic', 'npc_types_without'), people(Q, 'npc_types')
here, there = places(ours, 'eqclassic'), places(theirs, Q, period('e'), period('s'))
zones = {int(r[0]): r[1] for r in rows("SELECT zoneidnumber, short_name FROM zone_ids")}
qzones = {int(r[0]): r[1] for r in rows("SELECT zoneidnumber, short_name FROM zone", Q)}
world = {z for at in here.values() for z in at}	# the zones of the period (Quarm's own column says Luclin for Sebilis and Guk)
count = {i: sum(z.values()) for i, z in here.items()}
count = collections.defaultdict(float, count)
named = collections.defaultdict(list)
for i, (n, _, _) in theirs.items():
    for z in set(there[i]) or {qzones.get(i // 1000)}:
        named[z, plain(n)].append(i)

# ---- what Quarm gives
known = {int(r[0]) for r in rows("SELECT id FROM items")} | set(ADDED)
coin = {int(r[0]): tuple(map(int, r[1:])) for r in rows("SELECT id, mincash, maxcash, avgcoin FROM loottable l WHERE " + period('l'), Q)}
fine = {int(r[0]) for r in rows("SELECT id FROM lootdrop d WHERE " + period('d'), Q)}
lists, whole = collections.defaultdict(list), collections.defaultdict(list)	# list -> (item, chance, times, charges, worn); with the items we do not know
for d, i, c, m, h, e in rows("SELECT lootdrop_id, item_id, chance, multiplier, item_charges, equip_item FROM lootdrop_entries e"
                             " WHERE chance > 0 AND " + period('e') + " ORDER BY lootdrop_id, item_id", Q):
    if int(d) in fine:
        whole[int(d)].append((int(i), float(c), max(1, int(m)), int(h), int(e)))
        if int(i) in known:
            lists[int(d)].append(whole[int(d)][-1])
contents = collections.defaultdict(list)	# table -> (list, multiplier, probability, droplimit, mindrop, multiplier_min)
for r in rows("SELECT loottable_id, lootdrop_id, multiplier, probability, droplimit, mindrop, multiplier_min FROM loottable_entries"
              " ORDER BY loottable_id, lootdrop_id", Q):
    t, d, m, p, limit, least, sure = map(int, r)
    if t in coin and lists[d] and m and p:
        if not limit and not least or len(whole[d]) == len(lists[d]):
            share = 1
        else:		# a list drawn from, less the items we do not know: what remains comes as often as before
            def drawn(l):
                none = 1
                for x in l:
                    none *= 1 - min(x[1], 100) / 100
                return least + (max(limit, least) - least) * (1 - none)
            share = drawn(whole[d]) * sum(x[1] for x in lists[d]) / sum(x[1] for x in whole[d]) / drawn(lists[d])
        contents[t].append((d, m, min(p, 100) * share, limit, least, min(sure, m)))


def given(l, limit, least):
    """Going through a list once: item -> how many, on average."""
    got = collections.Counter()
    if not limit and not least:
        for i, c, m, _, _ in l:
            got[i] += m * min(c, 100) / 100
        return got
    none, total = 1, sum(x[1] for x in l)
    for x in l:
        none *= 1 - min(x[1], 100) / 100
    draws = least + (max(limit, least) - least) * (1 - none)
    for i, c, m, _, _ in l:
        got[i] += draws * c / total * (1 + (m - 1) * min(c, 100) / 100)
    return got


gives = {}
for t in coin:
    gives[t] = collections.Counter()
    for d, m, p, limit, least, sure in contents[t]:
        for i, x in given(lists[d], limit, least).items():
            gives[t][i] += (sure + (m - sure) * p / 100) * x

# ---- what ours give
old, weights = collections.defaultdict(collections.Counter), collections.defaultdict(list)
for d, i, c in rows("SELECT lootdrop_id, item_id, chance FROM lootdrop_entries"):
    weights[int(d)].append((int(i), float(c)))
exist = {int(r[0]) for r in rows("SELECT id FROM loottable")}
for t, d, m, p in rows("SELECT loottable_id, lootdrop_id, multiplier, probability FROM loottable_entries"):
    total = sum(c for _, c in weights[int(d)])
    for i, c in weights[int(d)]:
        if total and i in known and int(t) in exist:
            old[int(t)][i] += int(m) * min(float(p), 100) / 100 * c / total

# ---- who becomes whom: our NPC -> ((Quarm's table, share), ...)
becomes = {}
for i, (name, level, _) in ours.items():
    for z in [z for z, _ in here[i].most_common()] or [zones.get(i // 1000)]:	# nowhere: a script brings it
        if z not in world:
            continue
        z = ELSEWHERE.get(z, z)
        fit = [x for x in named.get((z, plain(name)), []) if theirs[x][2] in coin]
        if any(theirs[x][2] < OWN for x in fit):
            fit = [x for x in fit if theirs[x][2] < OWN]
        if not fit:
            continue
        def gap(x):
            return abs(theirs[x][1] - level)
        standing = [x for x in fit if there[x][z]]
        if standing and min(map(gap, standing)) <= min(map(gap, fit)) + 5:
            fit = standing
        close, share = min(map(gap, fit)), collections.Counter()
        for x in fit:
            if gap(x) == close:
                share[theirs[x][2]] += there[x][z] or 1e-9
        total = sum(share.values())
        share = {t: s / total for t, s in share.items() if s / total >= .02}
        total = sum(share.values())
        becomes[i] = tuple(sorted((t, round(s / total, 4)) for t, s in share.items()))
        break

# ---- what nobody would give any more
before, after = collections.Counter(), collections.Counter()
for i, n in count.items():
    for k, x in old[ours[i][2]].items() if i in ours else ():
        before[k] += n * x
    for t, s in becomes.get(i, ()):
        for k, x in gives[t].items():
            after[k] += n * s * x
    if i in ours and i not in becomes:
        for k, x in old[ours[i][2]].items():
            after[k] += n * x
lost = {k for k in before if not after[k]}
ids = ','.join(map(str, sorted(lost)))
begins = {int(r[0]): float(r[1]) for r in rows("SELECT id, min_expansion FROM items WHERE id IN (%s)" % ids, Q)}
since = collections.defaultdict(set)	# item -> the expansions from which on Quarm's people give it
for i, n, e in rows("SELECT l.item_id, n.id, GREATEST(l.min_expansion, d.min_expansion) FROM lootdrop_entries l JOIN lootdrop d ON d.id = l.lootdrop_id"
                    " JOIN loottable_entries t ON t.lootdrop_id = l.lootdrop_id JOIN npc_types n ON n.loottable_id = t.loottable_id"
                    " WHERE l.item_id IN (%s)" % ids, Q):
    for z in set(there[int(n)]) or {qzones.get(int(n) // 1000)}:
        if z and not re.search('[0-9]$|instanced', z):
            since[int(i)].add(max(float(e), 0 if z in world or z in ELSEWHERE.values() else 3))
asked = set()
for path in glob.glob(QUESTS + '/**/*.p[lm]', recursive=True):
    for line in open(path, encoding='latin1'):
        if 'check_handin' in line or 'itemcount' in line:
            asked |= {int(x) for x in re.findall(r'(\d{4,5})\s*=>', line) + re.findall(r'itemcount\{"?(\d{4,5})"?\}', line)}
if not asked:
    sys.exit('no quest found in ' + QUESTS)
later = {k for k in lost if k not in begins or begins[k] > 2 or (since[k] and min(since[k]) > 2)}
keep = lost - (later - asked)

# ---- the rows
tables, entries, used, extra, numbers = {}, [], {}, {}, {}	# tables: key -> number; used: our list -> Quarm's; extra: our list -> {item: odds}
npcs = []


def copy_of(d, taken):
    """Our number for Quarm's list d, another one each time the same table needs it again."""
    n = 0
    while True:
        if (d, n) not in numbers:
            numbers[d, n] = NEW + d if not n and d < OWN else COPY + sum(v >= COPY for v in numbers.values())
            used[numbers[d, n]] = d
        if numbers[d, n] not in taken:
            return numbers[d, n]
        n += 1


kept_lists = {}
for i in sorted(becomes):
    rest = tuple(sorted((k, round(min(100, x * 100), 3)) for k, x in old[ours[i][2]].items() if k in keep and x >= .00001
                        and not any(gives[t][k] for t, _ in becomes[i])))
    key = becomes[i], rest
    if key not in tables:
        parts = becomes[i]
        t = NEW + parts[0][0] if len(parts) == 1 and not rest and parts[0][0] < OWN else MIXED + len(tables)
        low, high = min(coin[q][0] for q, _ in parts), max(coin[q][1] for q, _ in parts)
        average = sum(s * (a if low_ < a < high_ else (low_ + high_) / 2) for q, s in parts for low_, high_, a in [coin[q]])
        tables[key] = (t, low, high, coin[parts[0][0]][2] if len(parts) == 1 else round(average))
        rolls = collections.Counter()
        for q, s in parts:
            for d, m, p, limit, least, sure in contents[q]:
                if sure and p < 100:
                    rolls[d, sure, limit, least] += 100 * s
                    m -= sure
                if m:
                    rolls[d, m, limit, least] += p * s
        taken = set()
        for (d, m, limit, least), p in sorted(rolls.items()):
            n = copy_of(d, taken)
            taken.add(n)
            entries.append((t, n, m, num(min(p, 100)), limit, least))
        if rest:
            n = kept_lists.setdefault(rest, KEPT + len(kept_lists))
            extra[n] = rest
            entries.append((t, n, 1, '100', 0, 0))
    npcs.append((i, tables[key][0]))
loot = [(n, i, num(c), m, h, e) for n, d in sorted(used.items()) for i, c, m, h, e in lists[d] if num(c) != '0']
loot += [(n, i, num(c), 1, 1, 0) for n, l in sorted(extra.items()) for i, c in l]

names = {int(r[0]): r[1] for r in rows("SELECT id, Name FROM items_axclassic")}
points = sum(count[i] for i in becomes)
for what, l in ('kept', keep), ('gone, later than Velious', lost - keep):
    print('%s %d: %s' % (what, len(l), ', '.join('%s (%d)' % (names.get(k), k) for k in sorted(l))), file=sys.stderr)
total = sum(count.values())
facts = dict(npcs=len([i for i in becomes if count[i]]), all=len(npcs), points=round(points), total=round(total), tables=len(tables),
             mixed=sum(len(k[0]) > 1 for k in tables), lists=len(used), kept=len(keep), gone=len(lost - keep),
             before=sum(before.values()) / total, after=(sum(after.values()) + sum(before[k] for k in keep)) / total,
             new=len([k for k in after if after[k] and not before[k]]))
print(facts, 'entries', len(entries), 'rows', len(loot), 'copies', sum(n >= COPY for n in used), file=sys.stderr)

added = []
for i, name, lore, price, model, book, kind, norent, charges in rows(
        "SELECT id, Name, lore, price, idfile, filename, itemclass, norent, maxcharges FROM items WHERE id IN (%s) ORDER BY id" % ','.join(map(str, ADDED)), Q):
    added.append('(%s, %s, %s, %s, %s, %s, %d, %s)' % (i, quote(name), quote(lore.lstrip('*')), price, quote(model), quote(book if kind == '2' else ''),
                                                      norent != '0', charges))


def insert(table, columns, values):
    """Several statements: one of a megabyte is too long for some servers."""
    step = 20000
    for k in range(0, len(values), step):
        print('INSERT INTO %s (%s) VALUES\n%s;' % (table, columns, lines(values[k:k + step])))


print("""-- What each monster gives, and how often: {npcs} NPCs, {points} of our {total} spawn points.
-- Generated by tools/npc_stats/gen_monster_loot.py (regenerate rather than edit); who is matched with whom, and how, is there.
--
-- The odds of our loot tables (2008) came from a formula, all alike. They are now those of the Quarm database: a Crushbone Belt once in
-- four orc centurions, not once in forty; a kill gives {after:.2f} item on average, was {before:.2f}.
--   {tables} loot tables and {lists} lists. {mixed} tables are the average of several monsters of the same name there.
--   {new} items that nobody gave are given.
--   {kept} items that nobody would give any more stay with those who gave them, at the odds they had.
--   {gone} go: pieces of the newbie armor quests, and others that Quarm gives from Luclin on.
--
-- The lists need the zone server that comes with this patch: two new columns say how a list is rolled (Zone/Include/LootRolls.h). Their
-- default is what the server always did, so the other lists do not change; an older zone server reads the new ones wrong (one item of each
-- for sure, by weight). Apply, then restart the zones with the new zone.exe.
--
-- Our tables and lists of before stay, unused; npc_loottable_before_044 has the old numbers. To restore:
--   UPDATE npc_types_without n JOIN npc_loottable_before_044 b ON b.id = n.id SET n.loottable_id = b.loottable_id;
-- Lists are read when a monster spawns, items when the servers start. Idempotent. After 043.
ALTER TABLE loottable MODIFY avgcoin int unsigned NOT NULL DEFAULT 0;
ALTER TABLE loottable_entries MODIFY probability float NOT NULL DEFAULT 100;
ALTER TABLE loottable_entries ADD COLUMN IF NOT EXISTS droplimit tinyint unsigned NOT NULL DEFAULT 1, ADD COLUMN IF NOT EXISTS mindrop tinyint unsigned NOT NULL DEFAULT 1;
ALTER TABLE lootdrop_entries MODIFY chance float NOT NULL DEFAULT 1;
ALTER TABLE lootdrop_entries ADD COLUMN IF NOT EXISTS multiplier tinyint unsigned NOT NULL DEFAULT 1;
""".format(**facts))
print('DELETE FROM loottable WHERE id BETWEEN %d AND %d;' % (NEW, NEW + 999999))
print('DELETE FROM loottable_entries WHERE loottable_id BETWEEN %d AND %d;' % (NEW, NEW + 999999))
print('DELETE FROM lootdrop WHERE id BETWEEN %d AND %d;' % (NEW, NEW + 999999))
print('DELETE FROM lootdrop_entries WHERE lootdrop_id BETWEEN %d AND %d;' % (NEW, NEW + 999999))
print('\n-- The tables, with their coin: %d + the number there; from %d on, averages and tables with kept items.' % (NEW, MIXED))
print("CREATE TEMPORARY TABLE new_tables (id int unsigned PRIMARY KEY, mincash int unsigned, maxcash int unsigned, avgcoin int unsigned);")
insert('new_tables', 'id, mincash, maxcash, avgcoin', ['(%d,%d,%d,%d)' % t for t in sorted(tables.values())])
print("INSERT INTO loottable (id, name, mincash, maxcash, avgcoin) SELECT id, CONCAT('044 ', id), mincash, maxcash, avgcoin FROM new_tables;\nDROP TEMPORARY TABLE new_tables;")
print('\n-- Their lists.')
plainest = [e for e in entries if e[2:4] == (1, '100')]
insert('loottable_entries', 'loottable_id, lootdrop_id, droplimit, mindrop', ['(%d,%d,%d,%d)' % (e[0], e[1], e[4], e[5]) for e in plainest])
insert('loottable_entries', 'loottable_id, lootdrop_id, multiplier, probability, droplimit, mindrop', ['(%d,%d,%d,%s,%d,%d)' % e for e in entries if e[2:4] != (1, '100')])
print('\n-- What is in the lists: percent. Worn or held, then not, then those that come several times or in stacks.')
for worn in 1, 0:
    insert('lootdrop_entries', 'lootdrop_id, item_id, chance, equip_item' if worn else 'lootdrop_id, item_id, chance',
           ['(%d,%d,%s%s)' % (n, i, c, ',1' if worn else '') for n, i, c, m, h, e in loot if (m, h, min(e, 1)) == (1, 1, worn)])
insert('lootdrop_entries', 'lootdrop_id, item_id, chance, multiplier, item_charges, equip_item', ['(%d,%d,%s,%d,%d,%d)' % x for x in loot if x[3:5] != (1, 1)])
print("INSERT INTO lootdrop (id, name) SELECT DISTINCT lootdrop_id, CONCAT('044 ', lootdrop_id) FROM lootdrop_entries WHERE lootdrop_id BETWEEN %d AND %d;" % (NEW, NEW + 999999))
print('\n-- The items that only those lists name. The servers load from items_axclassic what `items` lists.')
print("CREATE TEMPORARY TABLE period_items (id int PRIMARY KEY, name varchar(64), lore varchar(80), price int, idfile varchar(30), filename varchar(32), norent int, charges int);")
print('INSERT INTO period_items VALUES\n  ' + ',\n  '.join(added) + ';')
print("""UPDATE items_axclassic a JOIN period_items p ON p.id = a.id
SET a.Name = p.name, a.lore = p.lore, a.price = p.price, a.idfile = p.idfile, a.filename = p.filename, a.norent = p.norent, a.maxcharges = p.charges;
INSERT IGNORE INTO items (id, raw_data) SELECT id, '' FROM period_items;
DROP TEMPORARY TABLE period_items;

-- Who gets which table.
CREATE TABLE IF NOT EXISTS npc_loottable_before_044 (id int unsigned PRIMARY KEY, loottable_id int unsigned NOT NULL);
CREATE TEMPORARY TABLE new_loot (id int unsigned PRIMARY KEY, loottable_id int unsigned NOT NULL);""")
insert('new_loot', 'id, loottable_id', ['(%d,%d)' % x for x in npcs])
print("""INSERT IGNORE INTO npc_loottable_before_044 SELECT n.id, n.loottable_id FROM npc_types_without n JOIN new_loot l ON l.id = n.id;
UPDATE npc_types_without n JOIN new_loot l ON l.id = n.id SET n.loottable_id = l.loottable_id;
UPDATE npc_types n JOIN new_loot l ON l.id = n.id SET n.loottable_id = l.loottable_id;
DROP TEMPORARY TABLE new_loot;""")
