-- The servers only load the items whose id is in `items`. 56 of the 135 things a new character can start with are not there, most
-- of them guild letters: the character has the number in the pack, the client gets an empty item. They are in items_axclassic,
-- where the servers read them; `items` just has to list them (its raw_data is not used then).
-- Read when the servers start.
INSERT INTO items (id, raw_data)
SELECT DISTINCT s.itemid, NULL FROM starting_items s JOIN items_axclassic a ON a.id = s.itemid
WHERE s.itemid NOT IN (SELECT id FROM items);
