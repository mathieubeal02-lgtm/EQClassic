-- The level of the effect of 77 weapons and 30 worn items, and 38 "one per character" marks, lost or changed in items_axclassic
-- (2008): `items`, what the original servers sent, and the Quarm database agree against it. The servers read them since
-- Database::ItemFromAxclassicRow() loads these effects. A weapon at level 0 went off for anybody: Narandi's Lance asks for 55.
-- Read when the servers start. Idempotent.

-- Weapons: the level under which they do nothing (byte 217 of the original item).
UPDATE items_axclassic a JOIN items i ON i.id = a.id SET a.proclevel = ORD(SUBSTRING(i.raw_data, 218, 1)), a.proclevel2 = ORD(SUBSTRING(i.raw_data, 218, 1))
WHERE a.id IN (
  1738, 2509, 2580, 2699, 3583, 5714, 5776, 5798, 5835, 5842, 7822, 8227, 8495, 8899, 8903, 8906, 20087, 21797, 21866, 22580, 22886, 22985, 23497,
  24645, 24647, 24697, 24724, 24726, 24734, 25210, 26039, 26213, 26587, 26599, 26808, 26809, 26819, 26839, 26848, 26849, 26860, 26861, 27315, 27320,
  27321, 27322, 27323, 27324, 27325, 27326, 27327, 27328, 27641, 27898, 27899, 27921, 27936, 27953, 28399, 29433, 29434, 29435, 29436, 29437, 29438,
  29439, 29440, 29441, 29442, 29443, 29444, 30071, 30530, 30539, 31224, 31232, 31241);

-- Worn items: the level their spell is cast at.
UPDATE items_axclassic a JOIN items i ON i.id = a.id SET a.wornlevel = ORD(SUBSTRING(i.raw_data, 218, 1)), a.wornlevel2 = ORD(SUBSTRING(i.raw_data, 218, 1))
WHERE a.id IN (
  1204, 2388, 2611, 3162, 4504, 4561, 5316, 7459, 8364, 9631, 9812, 10313, 10909, 11052, 14735, 14751, 16889, 22816, 24629, 25086, 25194, 26749,
  27314, 28515, 28805, 28918, 30531, 30541, 31470, 31744);

-- One per character (a star before the text of the original item): the first spells of a newcomer, the lambent stones...
UPDATE items_axclassic SET loregroup = -1 WHERE id IN (
  7052, 7271, 7272, 7397, 8330, 9979, 9985, 9986, 9993, 9994, 10000, 10195, 10521, 11164, 11901, 12210, 12221, 12398, 12811, 12845, 12948, 13336,
  19534, 19720, 20455, 25225, 26617, 28250, 30855, 31751, 31783, 31831, 31961, 31962, 31963, 31964);
-- Not one per character.
UPDATE items_axclassic SET loregroup = 0 WHERE id IN (
  15087, 19895);
