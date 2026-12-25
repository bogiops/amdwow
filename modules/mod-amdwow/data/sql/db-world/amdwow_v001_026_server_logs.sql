-- AMDWoW, version 1: Switches for the fight and death logs the server can write.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
REPLACE INTO `amdwow_setting` (`name`,`value`) VALUES
('arena_log',1),
('duel_log',0),
('log_keep_days',0);
COMMIT;
