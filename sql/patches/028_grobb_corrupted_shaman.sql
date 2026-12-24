-- 028: no more goblin of Lake Rathetear in a shop of Grobb.
--
-- The spawn group of the merchant Beztopi (52021, at -237,366) gave, one time in two, corrupted_shaman (51141): a
-- level 40 goblin whose number is of Lake Rathetear's series, and whose faction list does not exist. It attacks
-- trolls: it killed bots of level 7 in one spell (263 points) on the way from the zone line to the shops, and took
-- the merchant's place for 20 minutes at a time. It keeps its place in Lake Rathetear (52082).
--
-- To restore: INSERT INTO spawnentry VALUES (52021, 51141, 50, 0); UPDATE spawnentry SET chance = 50 WHERE
-- spawngroupID = 52021 AND npcID = 52021; Idempotent. The zone reads its spawn groups when it boots.

DELETE FROM spawnentry WHERE spawngroupID = 52021 AND npcID = 51141;
UPDATE spawnentry SET chance = 100 WHERE spawngroupID = 52021 AND npcID = 52021;
