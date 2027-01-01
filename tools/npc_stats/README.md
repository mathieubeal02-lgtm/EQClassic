# NPC stats: sources and patches

| Patch | What | Source |
|---|---|---|
| `sql/patches/004_npc_combat_stats.sql` | hp, min/max damage, AC, ATK, Accuracy, avoidance for 19,919 NPCs | Quarm DB (EQMacEmu), `gen_004.sh` |
| `sql/patches/005_npc_era_level_hp.sql` | level and HP clamped to the era capture for 1,231 spawned NPCs | `EQSpawns-showeq-2002.txt` |
| `sql/patches/006_remove_post_trilogy_races.sql` | spawns of races the Trilogy client lacks (Vah Shir 130, races 200+) removed; they crash the client | none in `EQSpawns-showeq-2002.txt` |

`EQSpawns-showeq-2002.txt`: ShowEQ capture of the live servers, 2000-2002 (Kunark/Velious), name /
zone / level range / HP range / race / class / positions for 5,577 NPCs. It is the source Project 1999
cites for NPC HP and levels (the P99 wiki's own stat boxes come from PEQ and are not era-accurate).
Archived at http://web.archive.org/web/20021129210131/http://www.geocities.com/ficticiousname9/.

Validation of 004 against it (8,325 spawned NPCs present in both): HP within 5% of the capture for
91% with Quarm values vs 38% with the original EQClassic values. Quarm is later than Trilogy, so some
NPCs carry Quarm-specific choices (e.g. unkillable level 61 / 2,000,000 HP city NPCs); 005 puts every
spawned NPC found in the capture back inside its captured level/HP range.

Order: dump, 001-003, 004, 005, 006. Regenerating 004 needs the original dump (before 004/005).

## Zones in a later state

The dump has some zones as they were after a revamp. Share of our spawned NPCs that Quarm also has
in the same zone: Sleeper's Tomb 12%, Nurga 16%, Droga 23%, Plane of Mischief 29%, Skyshrine 49%,
The Hole 59% (most other zones are above 85%).

`gen_zone_from_quarm.py <zone> <number>` writes a patch that replaces a zone's spawn points, spawn
groups, entries and path grids with Quarm's (plain rows: applying it needs no Quarm database), keeps
our rows in `*_before_era` tables, and keeps our NPCs, matched by name: nearly all the era's NPCs are
still in our npc_types, only their spawns were replaced. The few we lack are imported with basic
stats, their loot table and a faction list (Sleeper's Tomb: the four warders and The Sleeper).
Patches 013-018: Skyshrine, The Hole, Sleeper's Tomb, Nurga, Droga, Plane of Mischief.
Patches 032 and 033: Cazic-Thule (Quarm keeps the old temple as `cazicthule_old`, third argument) and the
Feerrott. Checked against the ShowEQ capture: its 32 names of the "Lost Temple of CazicThule" are all there,
at its levels.
Patch 034: Eastern Wastes (`WITH_POINTS=329660`: Dobbin Crossaxe, of the Coldain ring quests, whom a script brings in
Quarm). The dump had the armies of its ring war standing there for good (36 Kromrif Death Squad, 21 Tanik Greskil),
84 invisible men of level 60, and 295 points of 716 that spawned nothing. The capture has no zone of Velious: here
Quarm is the only source.
Generate a zone's patch before applying it: the generator reads our tables, and once a patch is in,
the NPCs it imported look like ours (a regenerated patch would no longer carry them).
`test_zone_patch.sh <patch> <zone> <zone id>` applies a patch twice to copies of the tables and counts
what would dangle. It refuses to run when a patch writes a table it does not copy.

`gen_019_post_velious.sh` writes patch 019: the spawn entries of NPCs added to era zones after Velious
(in neither Quarm nor the ShowEQ capture, and standing where Quarm has no spawn point within 15 units;
an era NPC under another name sits on an era point and is kept). Patch 012 did Innothule by hand.

**Two NPC tables.** The zone loads NPCs from `npc_types_without` (`Database::LoadNPCTypes`); `npc_types`
only gives the highest id. A patch that changes NPC data must write both (004 and 005 do; 011 and the
first version of the era patches wrote `npc_types` alone, and 021 copies their values over).

## What NPCs cast

`gen_npc_spells.py <number>` writes patch 026: Quarm's spell list of each spawned NPC (matched by zone and
name), with the lists they inherit from, cut to Velious and to the spells the Trilogy client knows. The
zone gives an NPC without a row the list of its class. How the types are used is in
`NPC::ChooseOffensiveSpell` (Zone/Source/npc.cpp); summoned pets and charming players (types 32 and 4096)
are in the data but not cast.

## What lies on the ground

`gen_ground_spawns.py <number>` writes patch 027: Quarm's ground spawns for our zones and items, up to
Velious. The zone (`Object`, Zone/Source/object.cpp) puts each back `respawn_seconds` after it was taken,
somewhere in its box when it has one.

## Items the servers do not know

The servers load what `items` lists; the loot and merchant lists are of 2008 and name others. `gen_unknown_items.py` writes
patch 042: it sorts, by Quarm, those that a monster or a merchant who spawns carries into later than Velious (rows taken out, odds of
the rest of the list kept), of the period (added to `items`) and unsure (55, left alone). It must read the tables as they were
before the patch.

## Items of the same name

The same lists were made from item names: a monster got every item that bears the name of what it gives. `gen_same_name_items.py`
writes patch 043: it keeps the one that the same monster gives in Quarm, else the one that the world uses there by far (80 lists left
alone), and gives it the weight of the others. Those that nobody would give any more go to their owner, when it spawns here. It runs
after 042 and must read the tables as they were before 043.

The quests have the same trouble: `soltemple/Vira.pl` of the PEQ pack asks for the guides' broom (27172, on no monster) where the
broom of the skeletons of Najena is 16544 (its neighbours in the quest are 16538 to 16547). Correct it in `quests/` of the server.

## What monsters give, and how often

The odds of the loot tables of 2008 come from a formula. `gen_monster_loot.py` writes patch 044: each of our NPCs, matched with Quarm's by
zone, name and level, gets their loot table as it is there, cut to Velious and to the items the servers know; what nobody would give any
more stays with those who gave it, unless it is later than Velious. How a list is rolled (`droplimit`, `mindrop`, `multiplier`) is in
`Zone/Include/LootRolls.h`, tested by `tests/loot_test.cpp`; the default of the new columns is what the server did before. It runs after
043, must read the tables as they were before 044, and reads the quests too (`QUESTS`), for the items they ask for.
In game, `#lootchance` tells the odds of the targeted monster.
