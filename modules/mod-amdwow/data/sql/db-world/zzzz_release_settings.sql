-- A released server records no fights or arena matches to disk. Set a row to 1 to switch its recorder on.
INSERT INTO `amdwow_setting` (`name`, `value`) VALUES ('arena_log', 0), ('world_death_log', 0)
  ON DUPLICATE KEY UPDATE `value` = 0;
-- A new server gives its bots their builds one every 7 seconds rather than three every 20: same pace, shorter pauses.
INSERT INTO `amdwow_setting` (`name`, `value`) VALUES ('talvar_batch', 1), ('talvar_secs', 7)
  ON DUPLICATE KEY UPDATE `value` = VALUES(`value`);
