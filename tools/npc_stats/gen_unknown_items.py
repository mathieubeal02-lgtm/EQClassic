#!/usr/bin/env python3
"""Generates sql/patches/042_unknown_items.sql: the items on monsters and merchants that the servers do not know.

The servers load the items listed in `items` (the period's, ids to 32600). Loot and merchant lists are of 2008 and name others:
nothing drops then, and the merchant shows one item less. Three cases, by the Quarm database (quarm_ref):
  later    not there at all, or there from Luclin on: the rows go
  period   sold or dropped there in a zone of the period: the item is added to `items`
  unsure   there, but nobody has it: left alone
The odds of what remains in a list do not move: a list gives one of its items by weight, so taking rows out of it would make
the others more frequent. The probability of the list goes down by the share of what is taken out.

Reads the tables as they were before the patch. Usage: gen_unknown_items.py > ../../sql/patches/042_unknown_items.sql
"""
import collections
import subprocess
import sys

NEWS = {18239, 18251, 18257, 18258, 18259, 18273, 18274, 18275, 18277}
NEWS_SELLERS = {'Lindie_Rains'}


def rows(sql, db='eqclassic'):
    out = subprocess.run(['mysql', '--skip-ssl', '-ueqc', '-peqc', '-N', '--default-character-set=utf8mb4', db, '-e', sql],
                         capture_output=True, check=True).stdout.decode('utf8', 'replace')
    return [line.split('\t') for line in out.split('\n') if line]


def lines(values, width=150):
    out, line = [], ' '
    for n, v in enumerate(values):
        t = ' %s%s' % (v, ',' if n < len(values) - 1 else '')
        if len(line) + len(t) > width:
            out.append(line)
            line = ' '
        line += t
    return '\n'.join(out + [line])


def quote(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "''") + "'"


known = {int(r[0]) for r in rows("SELECT id FROM items")}
drops = collections.defaultdict(list)	# list -> (item, weight)
for d, i, c in rows("SELECT lootdrop_id, item_id, chance FROM lootdrop_entries"):
    drops[int(d)].append((int(i), int(c)))
sold = [(int(m), int(i)) for m, i in rows("SELECT merchantid, item FROM merchantlist")]
tables = collections.defaultdict(list)	# list -> (loot table, probability)
for t, d, p in rows("SELECT loottable_id, lootdrop_id, probability FROM loottable_entries"):
    tables[int(d)].append((int(t), int(p)))

# who carries a list, among those that spawn
spawned = {int(r[0]) for r in rows("SELECT DISTINCT e.npcID FROM spawnentry e JOIN spawn2 s ON s.spawngroupID = e.spawngroupID")}
npcs, shops = collections.defaultdict(set), set()
for i, n, t, m in rows("SELECT id, name, loottable_id, merchant_id FROM npc_types_without"):
    if int(i) in spawned:
        npcs[int(t)].add(n.strip('#'))
        shops.add(int(m))
carriers = {d: {n for t, _ in tables[d] for n in npcs[t]} for d in drops}
seen = {i for d, l in drops.items() if carriers[d] for i, _ in l} | {i for m, i in sold if m in shops}
unknown = seen - known
ids = ','.join(map(str, sorted(unknown)))

quarm = {int(r[0]): r[1:] for r in rows("SELECT id, min_expansion, Name, lore, price, idfile, filename, norent, maxcharges, itemclass FROM items"
                                        " WHERE id IN (%s)" % ids, 'quarm_ref')}
PERIOD = """ JOIN spawnentry e ON e.npcID = n.id JOIN spawn2 s ON s.spawngroupID = e.spawngroupID JOIN zone z ON z.short_name = s.zone
    WHERE %s IN (""" + ids + ") AND z.expansion <= 2 AND s.min_expansion <= 2"
has = {int(r[0]) for r in rows("SELECT DISTINCT m.item FROM merchantlist m JOIN npc_types n ON n.merchant_id = m.merchantid"
                               + PERIOD % 'm.item' + " AND m.min_expansion <= 2", 'quarm_ref')}
dropped = collections.defaultdict(set)
for i, n in rows("SELECT DISTINCT l.item_id, n.name FROM lootdrop_entries l JOIN loottable_entries t ON t.lootdrop_id = l.lootdrop_id"
                 " JOIN npc_types n ON n.loottable_id = t.loottable_id" + PERIOD % 'l.item_id' + " AND l.min_expansion <= 2", 'quarm_ref'):
    dropped[int(i)].add(n.strip('#').lower())
later = {i for i in unknown if i not in quarm or float(quarm[i][0]) > 2}
period = sorted(i for i in unknown - later if i in has or dropped[i])
unsure = unknown - later - set(period)

# Rows of a period item on somebody who did not have it: newspapers on bandits (those of 2003), and notes put on a monster because
# it carries another one of the same name.
names = {int(r[0]): r[1] for r in rows("SELECT id, Name FROM items_axclassic")}
wrong = []
for d, l in sorted(drops.items()):
    for i, _ in l:
        if i in period and carriers[d] and not {n.lower() for n in carriers[d]} & dropped[i]:
            twin = any(j != i and names.get(j, '').lower().replace('a tat', 'tat') == names[i].lower().replace('a tat', 'tat') for j, _ in l)
            if (i in NEWS and not carriers[d] & NEWS_SELLERS) or twin:
                wrong.append((d, i))

gone = {d: sum(c for i, c in l if i in later or (d, i) in wrong) for d, l in drops.items()}
gone = {d: g for d, g in gone.items() if g or any(i in later for i, _ in drops[d])}
empty, prob, worst = [], collections.defaultdict(list), 0
for d in sorted(gone):
    total, rest = sum(c for _, c in drops[d]), [i for i, _ in drops[d] if i not in later and (d, i) not in wrong]
    if not rest:
        empty.append(d)
        continue
    for t, p in sorted(tables[d]):
        exact = p * (total - gone[d]) / total if total else p
        new = max(1, round(exact)) if exact else 0
        worst = max(worst, abs(new - exact))
        if new != p:
            prob[new].append((t, d))
changed = sorted(x for l in prob.values() for x in l)
nloot, nshop = sum(i in later for l in drops.values() for i, _ in l), sum(i in later for _, i in sold)
print('unknown %d: later %d, period %d, unsure %d; loot rows %d, wrong rows %d, merchant rows %d; lists emptied %d, probabilities %d (rounded by %.2f at most)'
      % (len(unknown), len(later), len(period), len(unsure), nloot, len(wrong), nshop, len(empty), len(changed), worst), file=sys.stderr)

items = []
for i in period:
    _, name, lore, price, model, book, norent, charges, kind = quarm[i]
    items.append('(%d, %s, %s, %s, %s, %s, %d, %s)' % (i, quote(name), quote(lore.lstrip('*')), price, quote(model), quote(book if kind == '2' else ''),
                                                       0 if norent == '0' else 1, charges))
pair = lambda l: ['(%d,%d)' % x for x in l]
print(f"""-- What the loot and merchant lists (of 2008) name and the servers do not know: {len(later)} items later than Velious taken out, {len(period)} of the
-- period added. Generated by tools/npc_stats/gen_unknown_items.py (regenerate rather than edit); how they are told apart is there.
--
--   later    {nloot} loot rows and {nshop} merchant rows. Nothing changes in the game: the servers skipped them, with an error in the
--            log. The odds of the other items of a list are kept: the probability of the list goes down by the share taken out.
--   period   tradesmen's kits and books, the newspapers (their volume 7, whose text is in `books`; ours had the names of November
--            2003), notes and quest pieces. Values from Quarm where items_axclassic has later ones.
--   unsure   {len(unsure)} more, in Quarm but on nobody: left as they are.
--
-- The rows taken out or changed go to *_before_era. To restore:
--   REPLACE INTO lootdrop_entries SELECT * FROM lootdrop_entries_before_era; (and so on)
-- Items are read when the servers start, lists when a monster spawns or a merchant is opened. Idempotent.
CREATE TABLE IF NOT EXISTS lootdrop_entries_before_era LIKE lootdrop_entries;
CREATE TABLE IF NOT EXISTS loottable_entries_before_era LIKE loottable_entries;
CREATE TABLE IF NOT EXISTS merchantlist_before_era LIKE merchantlist;

-- Later items.
CREATE TEMPORARY TABLE later_items (id int PRIMARY KEY);
INSERT INTO later_items VALUES
{lines(['(%d)' % i for i in sorted(later)])};
INSERT IGNORE INTO merchantlist_before_era SELECT * FROM merchantlist WHERE item IN (SELECT id FROM later_items);
DELETE FROM merchantlist WHERE item IN (SELECT id FROM later_items);
INSERT IGNORE INTO lootdrop_entries_before_era SELECT * FROM lootdrop_entries WHERE item_id IN (SELECT id FROM later_items);
DELETE FROM lootdrop_entries WHERE item_id IN (SELECT id FROM later_items);
DROP TEMPORARY TABLE later_items;

-- Items of the period on somebody who did not have them: the newspapers of the bandits, and notes that came with another of the same name.
INSERT IGNORE INTO lootdrop_entries_before_era SELECT * FROM lootdrop_entries WHERE (lootdrop_id, item_id) IN (
{lines(pair(wrong))});
DELETE FROM lootdrop_entries WHERE (lootdrop_id, item_id) IN (
{lines(pair(wrong))});

-- The lists with nothing left ({len(empty)}).
INSERT IGNORE INTO loottable_entries_before_era SELECT * FROM loottable_entries WHERE lootdrop_id IN (
{lines(empty)});
DELETE FROM loottable_entries WHERE lootdrop_id IN (
{lines(empty)});

-- The probability of the others ({len(changed)}).
INSERT IGNORE INTO loottable_entries_before_era SELECT * FROM loottable_entries WHERE (loottable_id, lootdrop_id) IN (
{lines(pair(changed))});""")
for p in sorted(prob):
    print('UPDATE loottable_entries SET probability = %d WHERE (loottable_id, lootdrop_id) IN (\n%s);' % (p, lines(pair(prob[p]))))
print(f"""
-- The items of the period. The servers load from items_axclassic what `items` lists.
CREATE TEMPORARY TABLE period_items (id int PRIMARY KEY, name varchar(64), lore varchar(80), price int, idfile varchar(30), filename varchar(32), norent int, charges int);
INSERT INTO period_items VALUES
  {(',' + chr(10) + '  ').join(items)};
UPDATE items_axclassic a JOIN period_items p ON p.id = a.id
SET a.Name = p.name, a.lore = p.lore, a.price = p.price, a.idfile = p.idfile, a.filename = p.filename, a.norent = p.norent, a.maxcharges = p.charges;
INSERT IGNORE INTO items (id, raw_data) SELECT id, '' FROM period_items;
DROP TEMPORARY TABLE period_items;""")
