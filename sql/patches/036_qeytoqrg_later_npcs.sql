-- The Qeynos Hills without what came after Velious.
--
-- Six people of the Jaggedpine passage (EQMacEmu: from Luclin on; none of them in the ShowEQ capture of 2000-2002):
--   325096 Yollis_Jenkins, 325099 Guard_Yalroen, 325100 Guard_Sironan, 325108 Guard_Beris, 325109 Rilca_Leafrunner,
--   347686 #Apprentice_of_Saxuus (level 30).
-- Fourteen points of invisible helpers of level 1 (JPEGnollSpawner, JPETimer, Just_outside, #Utility_Listener...): they carry
-- the scripts of that event, which we do not have; here they only stand there. (347094-347106, 347108.)
--
-- The spawn points go to spawn2_before_era; NPCs, groups and entries stay. To restore:
--   INSERT INTO spawn2 SELECT * FROM spawn2_before_era WHERE zone = 'qeytoqrg';
-- Read when the zone starts. Idempotent.
CREATE TABLE IF NOT EXISTS spawn2_before_era LIKE spawn2;
INSERT IGNORE INTO spawn2_before_era SELECT * FROM spawn2 WHERE zone = 'qeytoqrg'
  AND (id IN (325096, 325099, 325100, 325108, 325109, 347686, 347108) OR id BETWEEN 347094 AND 347106);
DELETE FROM spawn2 WHERE zone = 'qeytoqrg'
  AND (id IN (325096, 325099, 325100, 325108, 325109, 347686, 347108) OR id BETWEEN 347094 AND 347106);
