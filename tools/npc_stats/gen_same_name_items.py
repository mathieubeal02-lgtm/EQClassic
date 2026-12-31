#!/usr/bin/env python3
"""Generates sql/patches/043_same_name_items.sql: loot lists that give several items of the same name instead of one.

The loot lists of 2008 were made from item names: where several items share a name, a monster got them all. A skeleton gives
eight kinds of "Bone Chips"; spells and quests take only one of them (13073), and the eight do not stack together.
Which one is right, by the Quarm database (quarm_ref), in this order:
  same monster  those that the monster of this name gives there
  world         else the one that is dropped by, or sold by, at least five times more people than any other (and five at least)
  unsure        else the list is left alone
The wrong ones go and their weight goes to the right one, so nothing else moves: the monster gives "Bone Chips" as often as before.

Some of the wrong ones belong to somebody else who spawns here and does not give them (the three runes of the One Eye were on Droon:
one is Choon's, one Froon's). Those that nobody would give any more go to their owner, as often as in Quarm.

Reads the tables as they were before the patch. Usage: gen_same_name_items.py > ../../sql/patches/043_same_name_items.sql
"""
import collections
import re
import sys

from gen_common import lines, quote, rows


def plain(name):
    return re.sub('[^a-z0-9]', '', re.sub('^(a|an|the) ', '', name.lower()))


NEW = 2000000	# our loot tables and lists: this + the npc, this + the item

known = {int(r[0]) for r in rows("SELECT id FROM items")}
names = {int(i): n for i, n in rows("SELECT id, Name FROM items_axclassic") if int(i) in known}
drops = collections.defaultdict(list)	# list -> (item, weight, worn)
for d, i, c, e in rows("SELECT lootdrop_id, item_id, chance, equip_item FROM lootdrop_entries"):
    drops[int(d)].append((int(i), int(c), int(e)))
tables = collections.defaultdict(set)
for t, d in rows("SELECT loottable_id, lootdrop_id FROM loottable_entries"):
    tables[int(d)].add(int(t))
spawned = {int(r[0]) for r in rows("SELECT DISTINCT e.npcID FROM spawnentry e JOIN spawn2 s ON s.spawngroupID = e.spawngroupID")}
npcs = collections.defaultdict(set)
for i, n, t in rows("SELECT id, name, loottable_id FROM npc_types_without"):
    if int(i) in spawned:
        npcs[int(t)].add(n.strip('#').lower())

# Quarm: who gives what, who sells what
gives, contents, givers, sellers = collections.defaultdict(set), collections.defaultdict(set), collections.defaultdict(set), collections.Counter()
for d, i in rows("SELECT lootdrop_id, item_id FROM lootdrop_entries WHERE min_expansion <= 2 AND item_id < 33000", 'quarm_ref'):
    contents[d].add(int(i))
lists = collections.defaultdict(set)
for t, d in rows("SELECT loottable_id, lootdrop_id FROM loottable_entries", 'quarm_ref'):
    lists[t].add(d)
for n, t in rows("SELECT name, loottable_id FROM npc_types WHERE loottable_id > 0", 'quarm_ref'):
    n = n.strip('#').lower()
    for d in lists[t]:
        gives[n] |= contents[d]
        for i in contents[d]:
            givers[i].add(n)
for (i,) in rows("SELECT m.item FROM merchantlist m JOIN (SELECT DISTINCT merchant_id FROM npc_types WHERE merchant_id > 0) n"
                 " ON n.merchant_id = m.merchantid WHERE m.min_expansion <= 2 AND m.item < 33000", 'quarm_ref'):
    sellers[int(i)] += 1

gone, more, count, examples = [], [], collections.Counter(), collections.Counter()
for d in sorted(drops):
    who = {n for t in tables[d] for n in npcs[t]}
    if not who:
        continue
    same = collections.defaultdict(list)
    for i, c, e in drops[d]:
        if i in names and plain(names[i]):
            same[plain(names[i])].append((i, c, e))
    for group in same.values():
        if len(group) < 2:
            continue
        right, how = {i for i, _, _ in group if any(i in gives[n] for n in who)}, 'monster'
        if not right:
            use = sorted(((len(givers[i]) + sellers[i], i) for i, _, _ in group), reverse=True)
            if use[0][0] >= 5 and use[0][0] >= 5 * use[1][0]:
                right, how = {use[0][1]}, 'world'
        if not right:
            count['unsure'] += 1
            continue
        if len(right) == len(group):
            count['all right'] += 1
            continue
        count[how] += 1
        bad = [x for x in group if x[0] not in right]
        gone += [(d, i) for i, _, _ in bad]
        for i, _, _ in bad:
            examples[names[i]] += 1
        # the weight of the wrong ones, shared among the right ones
        keep = sorted((x for x in group if x[0] in right), key=lambda x: -x[1])
        extra, worn = sum(c for _, c, _ in bad), max(e for _, _, e in group)
        for n, (i, c, e) in enumerate(keep):
            add = extra // len(keep) + (1 if n < extra % len(keep) else 0)
            if c + add > 255:
                sys.exit('list %d item %d: weight %d' % (d, i, c + add))
            if add or worn != e:
                more.append((d, i, c + add, worn))

# Items that nobody gives any more: to whom they belong. Names as they are, with their #: "#a_zombie" is one zombie, not all of them.
def given(without):
    return {i for d in drops if any(npcs[t] for t in tables[d]) for i, _, _ in drops[d] if (d, i) not in without}


lost = given(set()) - given(set(gone)) - {int(r[0]) for r in rows("SELECT item FROM merchantlist")}
here = collections.defaultdict(list)
for i, n, t in rows("SELECT id, name, loottable_id FROM npc_types_without"):
    if int(i) in spawned:
        here[n.lower()].append((int(t), int(i)))
owners, bare = {}, {}	# (loot table, item) -> (percent, name); loot tables to make: number -> (name, npcs)
for i, n, c, p, m, limit, total in rows(
        "SELECT l.item_id, n.name, l.chance, t.probability, t.multiplier, t.droplimit,"
        " (SELECT SUM(x.chance) FROM lootdrop_entries x WHERE x.lootdrop_id = l.lootdrop_id AND x.min_expansion <= 2)"
        " FROM lootdrop_entries l JOIN loottable_entries t ON t.lootdrop_id = l.lootdrop_id JOIN npc_types n ON n.loottable_id = t.loottable_id"
        " WHERE l.min_expansion <= 2 AND l.item_id IN (%s)" % ','.join(map(str, sorted(lost))), 'quarm_ref'):
    odds = float(c) * float(p) * int(m) / (max(100, float(total)) if limit != '0' else 100)
    ours = here[n.lower()]
    without = sorted(npc for t, npc in ours if not t)
    if without:
        bare[NEW + without[0]] = (n, without)
    for t in {t for t, _ in ours if t} | ({NEW + without[0]} if without else set()):
        owners[t, int(i)] = (max(1, min(100, round(odds))), n)
print(dict(count), 'rows out', len(gone), 'weights', len(more), 'most often', examples.most_common(12),
      'lost', len(lost), 'given back', len(owners), sorted((v[1], names[k[1]], v[0]) for k, v in owners.items()), 'new tables', len(bare), file=sys.stderr)
pair = lambda l: ['(%d,%d)' % x[:2] for x in l]
print(f"""-- One item where the loot lists (of 2008, made from names) give several of the same name: {len(gone)} rows out of {count['monster'] + count['world']} lists.
-- Generated by tools/npc_stats/gen_same_name_items.py (regenerate rather than edit); how the right one is found is there.
--
-- The case that shows: a skeleton gives eight kinds of "Bone Chips", and spells and quests take only 13073. The wrong ones go,
-- their weight goes to the right one: the monster gives something of that name as often as before, and nothing else moves.
-- {count['monster']} lists by what the same monster gives in Quarm, {count['world']} by what the world uses there; {count['unsure']} left alone (unsure).
--
-- {len({k[1] for k in owners})} of the wrong ones belong to somebody else who did not give them (heads, runes, scrolls that quests ask for): they go there.
--
-- The rows taken out or changed go to lootdrop_entries_before_names. To restore:
--   REPLACE INTO lootdrop_entries SELECT * FROM lootdrop_entries_before_names;
--   DELETE FROM loottable_entries WHERE lootdrop_id BETWEEN {NEW} AND {NEW + 99999};
--   DELETE FROM lootdrop_entries WHERE lootdrop_id BETWEEN {NEW} AND {NEW + 99999};
--   UPDATE npc_types_without SET loottable_id = 0 WHERE loottable_id BETWEEN {NEW} AND {NEW + 999999};
-- Lists are read when a monster spawns. Idempotent. After 042.
CREATE TABLE IF NOT EXISTS lootdrop_entries_before_names LIKE lootdrop_entries;
CREATE TEMPORARY TABLE same_name (lootdrop_id int unsigned, item_id int, chance tinyint unsigned, equip_item tinyint unsigned, PRIMARY KEY (lootdrop_id, item_id));

-- The right ones, with their new weight.
INSERT INTO same_name VALUES
{lines(['(%d,%d,%d,%d)' % x for x in more])};
INSERT IGNORE INTO lootdrop_entries_before_names SELECT l.* FROM lootdrop_entries l JOIN same_name s USING (lootdrop_id, item_id);
UPDATE lootdrop_entries l JOIN same_name s USING (lootdrop_id, item_id) SET l.chance = s.chance, l.equip_item = s.equip_item;
DELETE FROM same_name;

-- The wrong ones.
INSERT INTO same_name (lootdrop_id, item_id) VALUES
{lines(pair(gone))};
INSERT IGNORE INTO lootdrop_entries_before_names SELECT l.* FROM lootdrop_entries l JOIN same_name s USING (lootdrop_id, item_id);
DELETE l FROM lootdrop_entries l JOIN same_name s USING (lootdrop_id, item_id);
DROP TEMPORARY TABLE same_name;

-- The owners: a list of one item each ({NEW} + the item), and a loot table for those who had none ({NEW} + the monster).
INSERT IGNORE INTO lootdrop (id, name) VALUES
  {(',' + chr(10) + '  ').join('(%d, %s)' % (NEW + i, quote(names[i])) for i in sorted({k[1] for k in owners}))};
INSERT IGNORE INTO lootdrop_entries (lootdrop_id, item_id, item_charges, equip_item, chance) VALUES
{lines(['(%d,%d,1,0,100)' % (NEW + i, i) for i in sorted({k[1] for k in owners})])};
INSERT IGNORE INTO loottable (id, name) VALUES
  {(',' + chr(10) + '  ').join('(%d, %s)' % (t, quote(n)) for t, (n, _) in sorted(bare.items()))};""")
for t, (n, who) in sorted(bare.items()):
    print('UPDATE npc_types_without SET loottable_id = %d WHERE loottable_id = 0 AND id IN (%s);' % (t, ', '.join(map(str, who))))
print('INSERT IGNORE INTO loottable_entries (loottable_id, lootdrop_id, multiplier, probability) VALUES')
print('  ' + ',\n  '.join('(%d, %d, 1, %d)' % (t, NEW + i, p) for (t, i), (p, n) in sorted(owners.items())) + ';')
