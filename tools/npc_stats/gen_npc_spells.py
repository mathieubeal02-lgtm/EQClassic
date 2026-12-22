#!/usr/bin/env python3
"""Generates an SQL patch that gives every spawned NPC its own spells, from the Quarm database.

The server read npc_spells, one row per class and level range, with 44 rows: clerics under 20, shamans
of 40-49, wizards of 35-49. No other NPC ever cast. Quarm (quarm_ref, see README.md) has a list per NPC:
a caster's class list or one of its own, the breath of a dragon, the poison of a spider.
Written as plain rows (the patch needs no quarm_ref), in three new tables:
  npc_spell_lists  the spells of each list, its parent list's included, from Classic to Velious;
  npc_spell_procs  what the melee hits of a list's NPCs may set off;
  npc_spell_npcs   the list of each spawned NPC, matched by zone (id / 1000) and name, the closest level
                   first. List 0: of a caster's class, but casts nothing. An NPC without a row has the
                   list of its class, if that is a caster's.
Lists nobody uses are left out, but for the class lists (1-12). Spells the Trilogy client does not have
(runtime/spdat.eff) are dropped.

Usage: gen_npc_spells.py <patch number> > sql/patches/NNN_npc_spells.sql
Environment: EQC_DB_USER, EQC_DB_PASS, EQC_DB_NAME (eqc / eqc / eqclassic), QUARM_DB (quarm_ref).
"""
import os
import subprocess
import sys

USER = os.environ.get('EQC_DB_USER', 'eqc')
PASS = os.environ.get('EQC_DB_PASS', 'eqc')
OURS = os.environ.get('EQC_DB_NAME', 'eqclassic')
QUARM = os.environ.get('QUARM_DB', 'quarm_ref')
SPDAT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime', 'spdat.eff')
VELIOUS = 2
CLASS_LISTS = range(1, 13)
CASTERS = (2, 3, 4, 5, 6, 8, 10, 11, 12, 13, 14, 15)
# nuke, heal, root, buff, escape, pet, lifetap, snare, dot, dispel, in-combat buff, mez, charm, slow, debuff
KNOWN_TYPES = 0x7fff


def rows(sql):
    out = subprocess.run(['mysql', '--skip-ssl', '-u' + USER, '-p' + PASS, '-N', '-B', '--raw', OURS, '-e', sql],
                         capture_output=True, text=True, check=True).stdout
    return [line.split('\t') for line in out.splitlines()]


def client_spells():
    data = open(SPDAT, 'rb').read()
    return {i for i in range(len(data) // 608) if data[i * 608] != 0}


def main():
    number = sys.argv[1]
    known = client_spells()

    parent, procs = {}, {}
    for lid, par, proc, chance in rows("SELECT id, parent_list, attack_proc, proc_chance FROM %s.npc_spells" % QUARM):
        parent[int(lid)] = int(par)
        procs[int(lid)] = (int(proc), int(chance))
    own = {}
    for lid, spell, kind, lo, hi, recast, prio in rows(
            "SELECT npc_spells_id, spellid, type, minlevel, maxlevel, recast_delay, priority FROM %s.npc_spells_entries "
            "WHERE min_expansion <= %d AND (max_expansion < 0 OR max_expansion >= %d) ORDER BY npc_spells_id, id" % (QUARM, VELIOUS, VELIOUS)):
        if int(spell) in known and int(kind) & KNOWN_TYPES and int(lo) <= 65:
            own.setdefault(int(lid), []).append(tuple(int(x) for x in (spell, kind, lo, hi, recast, prio)))

    def entries(lid, depth=0):
        mine = list(own.get(lid, []))
        if parent.get(lid) and depth < 5:
            have = {e[0] for e in mine}
            mine += [e for e in entries(parent[lid], depth + 1) if e[0] not in have]
        return mine

    def proc(lid, depth=0):
        spell, chance = procs.get(lid, (-1, 0))
        if spell <= 0 and parent.get(lid) and depth < 5:
            return proc(parent[lid], depth + 1)
        return (spell, chance) if spell in known and spell > 0 and chance > 0 else None

    candidates, caster = {}, {}
    for nid, lvl, cls, qlist, qlvl in rows(
            "SELECT n.id, n.level, n.class, qn.npc_spells_id, qn.level FROM (SELECT DISTINCT npcID AS id FROM spawnentry) u "
            "JOIN npc_types_without n ON n.id = u.id "
            "JOIN %s.npc_types qn ON qn.id DIV 1000 = n.id DIV 1000 AND REPLACE(LOWER(qn.name), '#', '') = REPLACE(LOWER(n.name), '#', '') "
            "WHERE qn.id < 1000000 ORDER BY n.id, qn.id" % QUARM):
        candidates.setdefault(int(nid), []).append((abs(int(qlvl) - int(lvl)), int(qlist)))
        caster[int(nid)] = int(cls) in CASTERS
    npcs = {}
    for nid, found in candidates.items():
        lid = min(found, key=lambda f: f[0])[1]		# the first of the closest in level
        lid = lid if lid and (entries(lid) or proc(lid)) else 0
        if lid or caster[nid]:
            npcs[nid] = lid
    used = sorted({l for l in npcs.values() if l} | set(CLASS_LISTS))

    w = print
    spells = [(l,) + e for l in used for e in entries(l)]
    proc_rows = [(l,) + proc(l) for l in used if proc(l)]
    casting = sum(1 for l in npcs.values() if l)
    w('-- %s: the spells of the NPCs, from Quarm.' % number)
    w('--')
    w('-- The server knew 44 rows of spells by class and level (npc_spells): clerics under 20, shamans of 40-49 and')
    w('-- wizards of 35-49. No other NPC cast anything, dragons included. %d spawned NPCs get the list the NPC of' % casting)
    w('-- the same zone and name has in Quarm (list 0: %d of a caster class that cast nothing); a caster without a' % (len(npcs) - casting))
    w('-- row falls back on its class (lists 1-12). %d lists, %d spells, %d melee procs, Classic to Velious only.' % (len(used), len(spells), len(proc_rows)))
    w('-- Generated by tools/npc_stats/gen_npc_spells.py (regenerate rather than edit).')
    w('--')
    w('-- type: 1 nuke, 2 heal, 4 root, 8 buff, 16 escape, 32 pet, 64 lifetap, 128 snare, 256 dot, 512 dispel,')
    w('-- 1024 in-combat buff, 2048 mez, 4096 charm, 8192 slow, 16384 debuff. recast: seconds, below 1 = the spell\'s own.')
    w('-- priority 0: cast whenever it is ready.')
    w('--')
    w('-- npc_spells is no longer read. To go back: the previous zone.exe, and drop the three tables. Idempotent.')
    w('')
    w('DROP TABLE IF EXISTS npc_spell_lists, npc_spell_procs, npc_spell_npcs;')
    w('CREATE TABLE npc_spell_lists (list_id INT NOT NULL, spell_id SMALLINT UNSIGNED NOT NULL, type INT NOT NULL,')
    w('  min_level TINYINT UNSIGNED NOT NULL, max_level TINYINT UNSIGNED NOT NULL, recast INT NOT NULL, priority SMALLINT NOT NULL,')
    w('  KEY (list_id)) ENGINE=InnoDB;')
    w('CREATE TABLE npc_spell_procs (list_id INT NOT NULL PRIMARY KEY, spell_id SMALLINT UNSIGNED NOT NULL, chance TINYINT UNSIGNED NOT NULL) ENGINE=InnoDB;')
    w('CREATE TABLE npc_spell_npcs (npc_id INT NOT NULL PRIMARY KEY, list_id INT NOT NULL) ENGINE=InnoDB;')
    for table, data in (('npc_spell_lists', spells), ('npc_spell_procs', proc_rows), ('npc_spell_npcs', sorted(npcs.items()))):
        for i in range(0, len(data), 500):
            w('')
            w('INSERT INTO %s VALUES' % table)
            w(',\n'.join(','.join('(' + ','.join(map(str, r)) + ')' for r in data[j:j + 10]) for j in range(i, min(i + 500, len(data)), 10)) + ';')
    print('%d NPCs with a list, %d casters without; %d lists, %d spells, %d procs' % (casting, len(npcs) - casting, len(used), len(spells), len(proc_rows)), file=sys.stderr)


if __name__ == '__main__':
    main()
