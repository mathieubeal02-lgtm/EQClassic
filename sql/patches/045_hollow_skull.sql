-- The Hollow Skull (Yiz Pon, West Karana): the quest could not be done. What was missing:
--   1. the Splitpaw assassin who carries the skull (17013): level 15, 396 hp, hits 2-32, as in Quarm; standing of the other gnolls of the
--      clan (997), as the players noted it;
--   2. a way for the zone to know him: it only loads the creatures of its spawn groups, so quest::spawn2 did nothing. He is in the group of
--      Yiz Pon (189703) with a chance of 0: loaded, never drawn. Yiz_Pon.pl calls him;
--   3. the recipe of the Jeweled Skull (13987): Ruby Pendant (13985, Kurrpok) and Large Ruby (13986, Lynuga) in the Hollow Skull. Trade skill
--      75: it cannot fail.
-- With runtime/quests: qey2hh1/Yiz_Pon.pl, qey2hh1/a_Splitpaw_assassin.pl, freportw/Hyrill_Pon.pl.
-- Left as it is: the server does not take the container, the empty skull stays in the bag.
-- Creatures are read when a zone starts, recipes at each combine. Idempotent. After 044.
CREATE TEMPORARY TABLE assassin AS SELECT * FROM npc_types_without WHERE id = 17023;	-- a gnoll of the clan, same level
UPDATE assassin SET id = 12179, name = 'a_Splitpaw_assassin', class = 1, hp = 396, mindmg = 2, maxdmg = 32, AC = 46, npc_spells_id = 0,
  merchant_id = 0, npc_faction_id = 997, loottable_id = 6012179;
DELETE FROM npc_types_without WHERE id = 12179;
INSERT INTO npc_types_without SELECT * FROM assassin;
DROP TEMPORARY TABLE assassin;

REPLACE INTO spawnentry (spawngroupID, npcID, chance) VALUES (189703, 12179, 0);

REPLACE INTO loottable (id, name, mincash, maxcash, avgcoin) VALUES (6012179, 'a_Splitpaw_assassin', 0, 0, 0);
REPLACE INTO loottable_entries (loottable_id, lootdrop_id, multiplier, probability, droplimit, mindrop) VALUES (6012179, 6012179, 1, 100, 1, 0);
REPLACE INTO lootdrop (id, name) VALUES (6012179, 'a_Splitpaw_assassin');
REPLACE INTO lootdrop_entries (lootdrop_id, item_id, item_charges, equip_item, chance, multiplier) VALUES (6012179, 17013, 1, 0, 100, 1);

DELETE FROM tradeskill_recipe_entries WHERE recipe_id = 9843;
REPLACE INTO tradeskill_recipe (id, name, tradeskill, skillneeded, trivial) VALUES (9843, 'Jeweled Skull', 75, 0, 0);
INSERT INTO tradeskill_recipe_entries (recipe_id, item_id, successcount, failcount, componentcount, iscontainer) VALUES
  (9843, 13985, 0, 0, 1, 0), (9843, 13986, 0, 0, 1, 0), (9843, 13987, 1, 0, 0, 0), (9843, 17013, 0, 0, 0, 1);
