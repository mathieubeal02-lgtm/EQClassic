# Database

EQClassic uses one MySQL database (`db.ini` → `[Database]` host/user/pass/database) shared by
login, world and zone.

| File | Content |
|---|---|
| `schema.sql` | Structure only (81 `CREATE TABLE`), extracted from the dump below. Convenient for reading and diffing. |
| `eqclassic_db/` | Git submodule → https://github.com/erfg12/eqclassic_db (one `.sql` per table, ~114 MB, structure + data, MariaDB 10.0 dump). `git submodule update --init` to fetch. |
| `extract_schema.py` | Regenerates `schema.sql` from the submodule. |
| `patches/*.sql` | Apply **after** the dump, in order: `001` missing `boat_passengers`, `002` item blob encoding repair, `003` corrupted sample character, `004` NPC combat stats from Quarm (needed by the melee model, see below), `005`-`006` era fixes, `007` spawn headings on the client's 0-256 scale (3,185 rows were on EQEmu's 0-512 one: those NPCs faced the wrong way), `008` zone points, `009` faction modifiers, `010` Qeynos grid walls, `011` NPC sizes from Quarm, `012` Innothule's Legacy of Ykesha NPCs (Gukta guards) out of the spawns, `013`-`018` the era spawns of Skyshrine, The Hole, Sleeper's Tomb, Nurga, Droga and the Plane of Mischief in place of their later states (generated, see `tools/npc_stats`), `019` the NPCs added to era zones after Velious out of the spawns (undead army, translocators, exterminators...), `020` Siren's Grotto's era spawns, `021` the sizes of 011 and the levels of 013-020 copied to `npc_types_without`, the table the zone loads NPCs from, `022` the special abilities (summon, enrage, immunities) of the NPCs 013-018 imported, `023` Innothule's era spawns: the dump had every NPC of the zone standing still (no grid, no roam range) and its level 11-18 named NPCs always up on newbie points; with the roam boxes of the era data (`zone_roam_boxes`), `024` the empty faction lists of spawned NPCs (2,116 of them: the Bashers of Grobb, merchants, guards...) filled from Quarm (generated, `tools/npc_stats/gen_npc_factions.py`), `025` the run speeds of 193 NPCs (Innothule, Grobb, Plane of Hate, Cazic-Thule...) that were 200 times too high and overflowed the velocity byte sent to the client., `026` the spells of the NPCs, one list per NPC from Quarm (`npc_spell_lists`, `npc_spell_procs`, `npc_spell_npcs`; generated, `tools/npc_stats/gen_npc_spells.py`): the server had 44 rows by class and level (`npc_spells`, no longer read) and most casters never cast, `027` the items lying on the ground of 62 zones (`ground_spawns`; generated from Quarm, `tools/npc_stats/gen_ground_spawns.py`): quest pieces, tradeskill materials, food; the 15 items of `object_new`, which could not be picked up, are removed, `032` and `033` the era spawns of Cazic-Thule (the lizards of level 9 to 38 in place of the temple remade later, level 50 to 62) and of the Feerrott around it, `034` those of Eastern Wastes, without the armies of its ring war standing there for good, `035` the candle new characters start with (it was a lantern of 2004) and one of each starting item, `036` Qeynos Hills without its people and event helpers from after Velious, `037` one guild letter for a new character, that of the city and the deity chosen (to apply before starting the World server that reads the new columns), `038` the names, the models in hand and the prices of the items as they were at Velious (generated, `tools/npc_stats/gen_era_items.py`): `items_axclassic` is of 2008, and the client showed its weapons as something else, `039` the starting items the servers did not load, guild letters for the most part, `040` the rubicite armor of Cazic-Thule, and the odds of the loot imported by 013-034, which gave one item of each list at every death, `041` the levels of the effects of weapons and worn items, and marks "one per character", lost in `items_axclassic` (the servers read them since they load these effects), `042` the 726 items later than Velious out of the loot and merchant lists, where the servers skipped them, and 48 items of the period the servers did not load (tradesmen's kits, newspapers, notes; generated, `tools/npc_stats/gen_unknown_items.py`), `043` one item where a loot list gave several of the same name (eight kinds of "Bone Chips", of which spells and quests take one), and 21 quest pieces back on those who carry them (generated, `tools/npc_stats/gen_same_name_items.py`), `044` what each monster gives and how often, as in Quarm (needs the zone server that comes with it: two new columns say how a list is rolled; generated, `tools/npc_stats/gen_monster_loot.py`), `045` the Hollow Skull (Yiz Pon): the assassin who carries it, and the recipe of the Jeweled Skull (with the scripts of `runtime/quests`). |
| `../LS/Login/loginserver.sql` | Original login schema; the dump above already contains the `login_*` tables. |

## Import

```sh
mysql -u root -p -e "CREATE DATABASE eqclassic CHARACTER SET latin1"
cat sql/eqclassic_db/sql/*.sql | mysql -u root -p eqclassic
cat sql/patches/*.sql        | mysql -u root -p eqclassic
```

or MySQL Workbench → Server → Data Import → "Import from Dump Project Folder" → `sql/eqclassic_db/sql`.

MySQL 8 needs `mysql_native_password` for the server account (the 5.7 client library cannot
use `caching_sha2_password`):

```sql
CREATE USER 'eqc'@'localhost' IDENTIFIED WITH mysql_native_password BY 'eqc';
GRANT ALL ON eqclassic.* TO 'eqc'@'localhost';
```

## Notes

- Mixed engines (47 InnoDB, 34 MyISAM) and charsets (latin1, a few utf8), as dumped.
- `boat_passengers` is used by the code but absent from the dump → `patches/001_boat_passengers.sql`.
  Two queries used `zone_point` (singular) instead of `zone_points`; fixed in `Common/Source/database.cpp`.
- Login accounts: `login.exe` checks `password = SHA(<clear>)`, so create accounts with
  `INSERT INTO login_accounts (name, password) VALUES ('user', SHA1('pass'));`. The in-code
  registration path uses MySQL's `PASSWORD()`, which no longer exists in MySQL 8.
  The world-side `account` row is created automatically on first login (`World/Source/client_process.cpp:415`).
- Several tables look like leftovers (`*_old`, `*_new`, `*_copy`, `*_backup`, `*_test`,
  `tradeskillrecipe` vs `tradeskill_recipe`, `items_axclassic` vs `items`). Which one the
  code reads is in `Common/Source/database.cpp`.

## NPC combat stats (patch 004)

The melee model (`Zone/Include/CombatFormulas.h`, from EQMacEmu/Quarm) and NPC stats must match:
the original dump used its own AC scale (4-8x Quarm's) and lower HP. Patch 004 adds `ATK`,
`Accuracy`, `avoidance` to `npc_types` and `npc_types_without` (the server reads the latter) and sets
hp/min/max damage/AC/ATK/Accuracy/avoidance from the Quarm DB for the 19,919 NPCs matched on
name + zone (id / 1000) + level range (NPC ids differ between the two DBs), AC rescaled for the rest.
Regenerate it with `tools/npc_stats/gen_004.sh` from a newer Quarm dump imported as `quarm_ref`.
