-- One guild letter for a new character: that of the city and the deity chosen. The dump had lost both, so a human cleric was
-- given the six letters of the clerics of Qeynos and Freeport (thirteen things for eight slots).
-- Who gets what comes from the dump itself: starting_items_new (deityid, zoneid), start_zones (which deities start where), and
-- for the letters of the Bloodsabers and of the Dismal Rage their text (books: QEYEvil..., FREEvil..., AKAE...).
-- Read by Database::SetStartingItems (Common/Include/StartingItems.h). Apply it BEFORE starting the World server that reads it;
-- an older one ignores the new columns.
ALTER TABLE starting_items
  ADD COLUMN IF NOT EXISTS deity int(11) NOT NULL DEFAULT 0 COMMENT '0 all, 207 the followers of Karana only, -201 all but those of Bertoxxulous',
  ADD COLUMN IF NOT EXISTS city varchar(16) NOT NULL DEFAULT '' COMMENT 'empty: any; qeynos, freeport or kelethin for humans and half-elves',
  ADD COLUMN IF NOT EXISTS charges tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT 'how many of a stack';

-- Bread and milk: five of each, as World gave to whatever was in the first two slots (for a human, the candle and the milk).
UPDATE starting_items SET charges = 5 WHERE itemid IN (9990, 9991);

-- One deity only: the temples of Qeynos, Freeport and Erudin, Paineel, and the followers of Bertoxxulous and Innoruuk.
UPDATE starting_items SET deity = 201 WHERE race = 1  AND itemid IN (9982, 18706, 18716, 18721, 18850, 18851, 18852, 18853);
UPDATE starting_items SET deity = 206 WHERE race = 1  AND itemid IN (18742, 18743, 18744, 18854, 18855, 18856);
UPDATE starting_items SET deity = 207 WHERE race IN (1, 7) AND itemid IN (18710, 18715);
UPDATE starting_items SET deity = 212 WHERE race IN (1, 7) AND itemid IN (18711, 18714);
UPDATE starting_items SET deity = 208 WHERE race IN (1, 7) AND itemid IN (18735, 18737);
UPDATE starting_items SET deity = 204 WHERE race IN (1, 7) AND itemid IN (18736, 18738);
UPDATE starting_items SET deity = 215 WHERE race = 7  AND itemid = 18781;
UPDATE starting_items SET deity = 203 WHERE race = 3  AND itemid IN (6378, 18017, 18018, 18019);
UPDATE starting_items SET deity = 209 WHERE race = 3  AND itemid IN (18724, 18725);
UPDATE starting_items SET deity = 210 WHERE race = 3  AND itemid IN (18723, 18726);
UPDATE starting_items SET deity = 201 WHERE race = 12 AND itemid IN (18434, 18702, 18703, 18704, 18705, 18759, 18769, 18771);

-- Everybody but them.
UPDATE starting_items SET deity = -201 WHERE race = 1  AND itemid IN (9979, 18707, 18718, 18719, 18720);
UPDATE starting_items SET deity = -206 WHERE race = 1  AND itemid IN (18739, 18740, 18741);
UPDATE starting_items SET deity = -203 WHERE race = 3  AND itemid = 9979;
UPDATE starting_items SET deity = -201 WHERE race = 12 AND itemid IN (18770, 18772, 18773, 18774, 18775, 18776);

-- The city, for those who can choose one: warriors, rangers, druids, monks, bards, rogues, wizards, magicians, enchanters.
UPDATE starting_items SET city = 'qeynos'   WHERE race IN (1, 7) AND itemid IN (18707, 18708, 18709, 18712, 18713, 18717, 18718, 18719, 18720);
UPDATE starting_items SET city = 'freeport' WHERE race IN (1, 7) AND itemid IN (18739, 18740, 18741, 18745, 18746, 18747, 18748);
UPDATE starting_items SET city = 'kelethin' WHERE race = 7 AND itemid IN (18782, 18783, 18784, 18785, 18786);

-- Two letters whose text is in the dump but not the item: those of the enchanters of the Bloodsabers and of the wizards of
-- the Dark Reflection. Made from the letter their magicians get.
CREATE TEMPORARY TABLE letter AS SELECT * FROM items_axclassic WHERE id IN (18850, 18702);
UPDATE letter SET filename = 'QEYEvilENC1', lore = 'Bloodsabers Enchanter Note', id = 18851 WHERE id = 18850;
UPDATE letter SET filename = 'AKAEWizGM1', lore = 'Dark Reflection Wizard Summons', id = 18704 WHERE id = 18702;
INSERT INTO items_axclassic SELECT * FROM letter WHERE id NOT IN (SELECT id FROM items_axclassic);
DROP TEMPORARY TABLE letter;
