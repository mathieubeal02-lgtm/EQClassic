-- Item 9979 is the candle new characters start with, "A Worn Candle", one per character (lore). `items` (the original data)
-- and EQMacEmu agree on it; `items_axclassic`, which the servers read first, has what the live servers made of that number in
-- 2004: the "Gloomingdeep Lantern" of the tutorial. The only item of that name. Light 1 (a candle; a torch is 2) is that of
-- `items`; EQMacEmu has 9.
-- Read when the servers start.
UPDATE items_axclassic SET Name = 'A Worn Candle', lore = '*A Worn Candle', icon = 1127, idfile = '0', light = 1
 WHERE id = 9979 AND Name = 'Gloomingdeep Lantern';

-- The dump lost the deity of each line of starting_items, so a human was given the same thing up to 15 times. One of each.
DELETE a FROM starting_items a JOIN starting_items b
    ON b.race = a.race AND b.class = a.class AND b.itemid = a.itemid AND b.gm = a.gm AND b.id < a.id;
