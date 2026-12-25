-- Lieutenant Dagarok (2020, North Qeynos, level 50) is a corrupt guard of Qeynos, not a Bloodsaber. With the
-- Bloodsabers (21) as his faction he scowled at every follower of Karana, 750 below, and killed the young humans who
-- passed within 60 units of him, on the way from the south gates to the Hills. His list 2494 is his alone.
UPDATE npc_faction SET primaryfaction = 53 WHERE id = 2494 AND primaryfaction = 21;
