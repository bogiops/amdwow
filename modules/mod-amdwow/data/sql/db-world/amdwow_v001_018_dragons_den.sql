-- AMDWoW, version 1: Dragon's Den (Ragefire Chasm): bosses, mobs, Shadow Blood Souls and other loot.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
UPDATE `creature_template` SET `detection_range`=88,`DamageModifier`=16938,`HealthModifier`=163.92 WHERE `entry` IN (11318);
UPDATE `creature_template` SET `detection_range`=88,`DamageModifier`=16938,`HealthModifier`=163.92 WHERE `entry` IN (11323);
UPDATE `creature_template` SET `detection_range`=88,`DamageModifier`=18212,`HealthModifier`=163.92 WHERE `entry` IN (11319);
UPDATE `creature_template` SET `detection_range`=88,`DamageModifier`=18212,`HealthModifier`=163.92 WHERE `entry` IN (11322);
UPDATE `creature_template` SET `detection_range`=88.5,`DamageModifier`=17767,`HealthModifier`=163.92 WHERE `entry` IN (11320);
UPDATE `creature_template` SET `detection_range`=88,`DamageModifier`=23108,`HealthModifier`=163.92 WHERE `entry` IN (11324);
UPDATE `creature_template` SET `detection_range`=86,`DamageModifier`=44160,`HealthModifier`=112359.55 WHERE `entry` IN (11517);
UPDATE `creature_template` SET `detection_range`=86,`DamageModifier`=44160,`HealthModifier`=112359.55 WHERE `entry` IN (11519);
UPDATE `creature_template` SET `detection_range`=86,`DamageModifier`=60174,`HealthModifier`=130293.16 WHERE `entry` IN (11518);
UPDATE `creature_template` SET `maxlevel`=13,`detection_range`=89,`DamageModifier`=18681,`HealthModifier`=163.92 WHERE `entry` IN (11321);
UPDATE `creature_template` SET `minlevel`=83,`maxlevel`=83,`exp`=2,`rank`=3,`DamageModifier`=7174,`mingold`=3000000,`maxgold`=5000000,`HealthModifier`=43026.2 WHERE `entry` IN (11520);
REPLACE INTO `creature_loot_template` (`Entry`,`Item`,`Reference`,`Chance`,`GroupId`,`MinCount`,`MaxCount`,`Comment`) VALUES
(11318,3100000,0,25,0,1,1,'Dragon\'s Den trash Ragefire Trogg: 1 Shadow Blood Soul 25%'),
(11319,3100000,0,25,0,1,1,'Dragon\'s Den trash Ragefire Shaman: 1 Shadow Blood Soul 25%'),
(11320,3100000,0,25,0,1,1,'Dragon\'s Den trash Earthborer: 1 Shadow Blood Soul 25%'),
(11321,3100000,0,25,0,1,1,'Dragon\'s Den trash Molten Elemental: 1 Shadow Blood Soul 25%'),
(11322,3100000,0,25,0,1,1,'Dragon\'s Den trash Searing Blade Cultist: 1 Shadow Blood Soul 25%'),
(11323,3100000,0,25,0,1,1,'Dragon\'s Den trash Searing Blade Enforcer: 1 Shadow Blood Soul 25%'),
(11324,3100000,0,25,0,1,1,'Dragon\'s Den trash Searing Blade Warlock: 1 Shadow Blood Soul 25%'),
(11517,3100000,0,100,0,3,3,'Dragon\'s Den mini boss: 3 Shadow Blood Souls'),
(11518,3100000,0,100,0,3,3,'Dragon\'s Den mini boss: 3 Shadow Blood Souls'),
(11519,3100000,0,100,0,3,3,'Dragon\'s Den mini boss: 3 Shadow Blood Souls'),
(11520,34242,34242,100,0,2,2,'Dragon\'s Den end boss: 2 ICC25 pieces'),
(11520,924046,0,1,0,1,1,'Dragon\'s Den end boss: Christmas Badg tabard 1%'),
(11520,3100000,0,100,0,1,1,'Dragon\'s Den boss Taragaman the Hungerer: 1 Shadow Blood Soul'),
(11520,9400475,9400475,50,0,1,1,'');
COMMIT;
