-- The gnoll courier (17030, Blackburrow, level 30) walks across the entrance of a cave made for levels 3 to 12 and belongs
-- to no faction: it minds its own business, and EQMacEmu gives it none either. Its list 8327 has 0 as primary faction, and
-- without one this server goes by race: a gnoll scowls at everybody, so it killed whoever came in, three level 5 bots in
-- 12 seconds. Beta Neutral (18) is indifferent to all. The list is found by the NPC's name and is its alone.
UPDATE npc_faction SET primaryfaction = 18 WHERE id = 8327 AND primaryfaction = 0;
