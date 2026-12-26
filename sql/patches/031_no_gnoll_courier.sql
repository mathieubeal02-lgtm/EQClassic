-- The gnoll courier (17030) is not of our era: EQMacEmu has it from Luclin on (min_expansion 3), as Rilca Leafrunner whose
-- quest it serves, about the passage from Surefall to Jaggedpine, a zone added in the summer of 2002. Its only spawn goes;
-- the NPC stays, indifferent to all (patch 030), for who would want it back.
DELETE s FROM spawn2 s JOIN spawnentry e ON e.spawngroupID = s.spawngroupID WHERE s.id = 330001 AND s.zone = 'blackburrow' AND e.npcID = 17030;
