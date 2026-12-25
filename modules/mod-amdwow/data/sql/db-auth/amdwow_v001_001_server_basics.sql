-- AMDWoW, version 1: Realm name, welcome message, server announcement, general commands and small changes to the database itself.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
UPDATE `motd` SET `text`='[Bread]Welcome to join us.you must down our MQP PATCH in the web http://amdwow.com and if you have no talent points you must find the NPC\'WOW HELPER TRAINER\'and chick reset talent points' WHERE `realmid` IN (-1);
UPDATE `realmlist` SET `name`='3.3.5Four-5000%ATTRIBUTES',`icon`=1,`population`=2 WHERE `id` IN (1);
REPLACE INTO `autobroadcast` (`realmid`,`id`,`text`) VALUES
(-1,1,'new mpq patch out pls download again from amdwow.com');
COMMIT;
