-- AMDWoW, version 1: Realm name, welcome message, server announcement, general commands and small changes to the database itself.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
REPLACE INTO `amdwow_setting` (`name`,`value`) VALUES
('bones_s',120);
REPLACE INTO `command` (`name`,`help`) VALUES
('st','Syntax: .st\n\nReturns you to your faction hub (AMDWoW mall).');
COMMIT;
