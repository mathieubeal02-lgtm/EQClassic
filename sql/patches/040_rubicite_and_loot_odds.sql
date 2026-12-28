-- The rubicite armor of Cazic-Thule. Patch 032 brought back the zone as it was before its revamp, with the drops of the time; but
-- the twelve pieces had been turned into "Worthless Coin" when the armor left the game, in `items` too. Values from Quarm.
-- The breastplate's aura is spell 949, "Rubicite Aura", in our spells.
CREATE TEMPORARY TABLE rubicite (id int PRIMARY KEY, name varchar(64), ac int, slots int, weight int, price int, icon int, material int, size int, str int, sta int);
INSERT INTO rubicite VALUES
  (11500, 'Rubicite Helm', 12, 4, 35, 2700, 746, 3, 1, 0, 0),
  (11501, 'Rubicite Mask', 7, 8, 8, 2400, 772, 0, 1, 0, 0),
  (11502, 'Rubicite Collar', 8, 32, 24, 1100, 626, 0, 1, 0, 0),
  (11503, 'Rubicite Breastplate', 19, 131072, 60, 4400, 624, 3, 3, 0, 0),
  (11504, 'Rubicite Pauldron', 10, 64, 25, 3200, 798, 0, 1, 5, 0),
  (11505, 'Rubicite Cloak', 10, 256, 30, 3600, 663, 0, 3, 0, 0),
  (11506, 'Rubicite Waistband', 9, 1048576, 24, 2800, 549, 0, 1, 0, 5),
  (11507, 'Rubicite Vambraces', 10, 128, 37, 2600, 622, 3, 1, 0, 0),
  (11508, 'Rubicite Bracers', 9, 1536, 23, 1400, 516, 3, 1, 0, 0),
  (11509, 'Rubicite Gauntlets', 11, 4096, 28, 2300, 531, 3, 1, 0, 0),
  (11510, 'Rubicite Greaves', 12, 262144, 42, 4200, 540, 3, 3, 0, 0),
  (11511, 'Rubicite Boots', 10, 524288, 36, 2700, 524, 3, 2, 0, 0);
UPDATE items_axclassic a JOIN rubicite r ON r.id = a.id
SET a.Name = r.name, a.lore = r.name, a.loregroup = -1, a.itemtype = 10, a.ac = r.ac, a.slots = r.slots, a.weight = r.weight, a.price = r.price, a.icon = r.icon,
    a.idfile = 'IT63', a.material = r.material, a.color = 4288352015, a.size = r.size, a.astr = r.str, a.asta = r.sta, a.magic = 1, a.nodrop = 1, a.norent = 1,
    a.classes = 927,	-- warrior, cleric, paladin, ranger, shadow knight, bard, rogue, shaman
    a.races = 4095;		-- all but iksar
UPDATE items_axclassic SET worneffect = 949, worntype = 2, wornlevel = 45, wornlevel2 = 45 WHERE id = 11503;
DROP TEMPORARY TABLE rubicite;

-- The vambraces, the bracers and the greaves: the three lizards who carry them were in the zone already, with later drops.
DELETE FROM lootdrop_entries WHERE lootdrop_id IN (1248511, 1248512, 1248513);
DELETE FROM lootdrop WHERE id IN (1248511, 1248512, 1248513);
INSERT INTO lootdrop (id, name) VALUES (1248511, 'Tae_Ew_Diviner rubicite'), (1248512, 'Tae_Ew_Templar rubicite'), (1248513, 'Tae_Ew_Archon rubicite');
INSERT INTO lootdrop_entries (lootdrop_id, item_id, item_charges, equip_item, chance) VALUES
  (1248511, 11508, 1, 1, 85), (1248511, 2331, 1, 1, 7), (1248511, 3169, 1, 1, 7),
  (1248512, 11510, 1, 1, 85), (1248512, 2332, 1, 1, 5), (1248512, 3171, 1, 1, 5), (1248512, 10598, 1, 1, 5),
  (1248513, 11507, 1, 1, 85), (1248513, 2345, 1, 1, 7), (1248513, 3168, 1, 1, 7);
DELETE FROM loottable_entries WHERE (loottable_id, lootdrop_id) IN ((556, 2221), (557, 2225), (570, 2277), (556, 1248511), (557, 1248512), (570, 1248513));
INSERT INTO loottable_entries (loottable_id, lootdrop_id, multiplier, probability) VALUES (556, 1248511, 1, 100), (557, 1248512, 1, 100), (570, 1248513, 1, 100);

-- The odds of the loot imported from Quarm (patches 013 to 034: Cazic-Thule, Mischief, Sleeper's Tomb, Droga, Innothule, the
-- Hole). There, `chance` is a percentage and what is missing to 100 is "nothing"; our server always gives one item of the list,
-- by weight. A lizard with five pieces of rubicite at 2% each gave one at every death. The sum of the chances becomes the
-- probability of the list. Without this, the armor above would be everywhere.
UPDATE loottable_entries SET probability = 1 WHERE (loottable_id, lootdrop_id) IN (
  (1094594,7150074), (1095124,7150074), (1097194,7150074));
UPDATE loottable_entries SET probability = 2 WHERE (loottable_id, lootdrop_id) IN (
  (1095885,1023513));
UPDATE loottable_entries SET probability = 5 WHERE (loottable_id, lootdrop_id) IN (
  (1000129,1112819), (1000130,1112819), (1000131,1112819), (1000154,1112819), (1095124,1108877), (1095890,1112822));
UPDATE loottable_entries SET probability = 6 WHERE (loottable_id, lootdrop_id) IN (
  (1095878,1112812), (1095884,1023512), (1095884,1112812), (1095885,1023512), (1095885,1112812), (1095890,1023512), (1095890,1112812));
UPDATE loottable_entries SET probability = 10 WHERE (loottable_id, lootdrop_id) IN (
  (1095124,1108865), (1097407,1248530), (1097408,1248530), (1097409,1248530), (1097410,1248530), (1097411,1248530), (1097412,1248530), (1097413,1248530),
  (1097414,1248530), (1097415,1248530), (1097423,1248530));
UPDATE loottable_entries SET probability = 11 WHERE (loottable_id, lootdrop_id) IN (
  (1092698,1103336));
UPDATE loottable_entries SET probability = 12 WHERE (loottable_id, lootdrop_id) IN (
  (1092698,1103170), (1097224,1115918), (1097224,1116033), (1097407,1106887), (1097409,1106887), (1097410,1106887), (1097411,1106887), (1097412,1106887),
  (1097413,1106887), (1097414,1106887), (1097414,1116444), (1097423,1106887), (1097424,1106887), (1097606,1106887));
UPDATE loottable_entries SET probability = 13 WHERE (loottable_id, lootdrop_id) IN (
  (1092698,1103169));
UPDATE loottable_entries SET probability = 15 WHERE (loottable_id, lootdrop_id) IN (
  (1094594,1100511), (1095124,1105875), (1097224,1100511), (1097411,1105875), (1097411,1105954), (1097414,1105875), (1097415,1105875), (1097423,1100511),
  (1097424,1105875), (1097606,1105875));
UPDATE loottable_entries SET probability = 16 WHERE (loottable_id, lootdrop_id) IN (
  (1095878,1112820), (1095884,1112820), (1095885,1112820), (1095890,1112820), (1097408,1105871), (1097412,1105871), (1097412,1105945), (1097413,1105945),
  (1097414,1105945), (1097415,1105945), (1097424,1105945), (1097606,1105945));
UPDATE loottable_entries SET probability = 17 WHERE (loottable_id, lootdrop_id) IN (
  (1097531,1104285));
UPDATE loottable_entries SET probability = 19 WHERE (loottable_id, lootdrop_id) IN (
  (1097407,1105889));
UPDATE loottable_entries SET probability = 20 WHERE (loottable_id, lootdrop_id) IN (
  (1093113,1116364), (1097410,1105873), (1097413,1105873), (1097423,1105943));
UPDATE loottable_entries SET probability = 22 WHERE (loottable_id, lootdrop_id) IN (
  (1091864,1105878), (1091864,1106034), (1097407,1105869), (1097408,1105997));
UPDATE loottable_entries SET probability = 25 WHERE (loottable_id, lootdrop_id) IN (
  (1091864,1098116), (1097409,1116244));
UPDATE loottable_entries SET probability = 28 WHERE (loottable_id, lootdrop_id) IN (
  (1095890,1112827));
UPDATE loottable_entries SET probability = 29 WHERE (loottable_id, lootdrop_id) IN (
  (1095878,1112821), (1095884,1112821), (1095885,1112821), (1095890,1112821));
UPDATE loottable_entries SET probability = 33 WHERE (loottable_id, lootdrop_id) IN (
  (1093113,1104293));
UPDATE loottable_entries SET probability = 40 WHERE (loottable_id, lootdrop_id) IN (
  (1097424,1116260));
UPDATE loottable_entries SET probability = 68 WHERE (loottable_id, lootdrop_id) IN (
  (1097531,1116370));
UPDATE loottable_entries SET probability = 73 WHERE (loottable_id, lootdrop_id) IN (
  (1095124,1108866));
UPDATE loottable_entries SET probability = 85 WHERE (loottable_id, lootdrop_id) IN (
  (1094594,1108856), (1097531,1116369));
