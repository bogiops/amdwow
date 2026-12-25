-- AMDWoW, version 1: Where new characters begin, what is in their bags and what they wear on the first login.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
UPDATE `item_template` SET `BuyPrice`=9999999 WHERE `entry` IN (21215);
UPDATE `item_template` SET `AllowableRace`=255 WHERE `entry` IN (23192);
UPDATE `playercreateinfo` SET `zone`=1519,`position_x`=-9039.288,`position_y`=455.31033,`position_z`=93.055984,`orientation`=0.3506471 WHERE (`raceMask`,`classMask`) IN ((1,1),(1,2),(1,8),(1,16),(1,128),(1,256),(4,1),(4,2),(4,4),(4,8),(4,16),(64,1),(64,8),(64,128),(64,256));
UPDATE `playercreateinfo` SET `map`=0,`zone`=1519,`position_x`=-9039.288,`position_y`=455.31033,`position_z`=93.055984,`orientation`=0.3506471 WHERE (`raceMask`,`classMask`) IN ((1,32),(4,32),(8,1),(8,4),(8,8),(8,16),(8,32),(8,1024),(64,32),(1024,1),(1024,2),(1024,4),(1024,16),(1024,32),(1024,64),(1024,128));
UPDATE `playercreateinfo` SET `position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((2,1),(2,4),(2,8),(2,64),(2,256),(128,1),(128,4),(128,8),(128,16),(128,64),(128,128));
UPDATE `playercreateinfo` SET `map`=1,`zone`=14,`position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((2,32),(16,1),(16,8),(16,16),(16,32),(16,128),(16,256),(32,32),(128,32),(512,2),(512,4),(512,8),(512,16),(512,32),(512,128),(512,256));
UPDATE `playercreateinfo` SET `zone`=14,`position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((32,1));
UPDATE `playercreateinfo` SET `zone`=14,`position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((32,4));
UPDATE `playercreateinfo` SET `zone`=14,`position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((32,64));
UPDATE `playercreateinfo` SET `zone`=14,`position_x`=1374.397,`position_y`=-4361.235,`position_z`=26.1346,`orientation`=0.153 WHERE (`raceMask`,`classMask`) IN ((32,1024));
REPLACE INTO `item_template` (`entry`,`class`,`subclass`,`name`,`displayid`,`Quality`,`Flags`,`BuyPrice`,`SellPrice`,`ItemLevel`,`maxcount`,`spellid_1`,`bonding`,`description`,`PageText`,`PageMaterial`,`Material`,`ScriptName`,`VerifiedBuild`) VALUES
(900001,0,8,'Gem',32432,3,64,2000000,0,1,1,60625,1,'Point / VIP service magic stone.',0,0,-1,'item_amd_gem',0),
(900002,0,8,'Walkman magic stone',21072,5,64,0,0,1,1,60625,1,'Teleports and services.',0,0,-1,'item_walkman_stone',0),
(900003,0,8,'Demon-Stamina(right-click to use)',35843,3,64,990,247,1,1,23737,1,'',0,0,-1,'',0),
(900004,0,8,'Demon-Damage(right-click to use)',35843,3,64,990,247,1,1,23768,1,'',0,0,-1,'',0),
(900005,0,8,'Demon-Armor(right-click to use)',35843,3,64,990,247,1,1,23767,1,'',0,0,-1,'',0),
(900006,15,5,'Frost Dragon mounts',37425,4,64,50000,0,1,1,18282,0,'Right-click to learn all Frost Wyrm mounts.',0,0,-1,'item_frost_dragon_mounts',NULL),
(920280,15,0,'AMD Guide',4127,1,0,0,0,1,1,0,1,'Welcome to AMDWoW!',900000,2,-1,'',NULL);
REPLACE INTO `npc_vendor` (`entry`,`slot`,`item`,`ExtendedCost`) VALUES
(900045,0,920002,2739),
(900045,1,920003,2739),
(900045,2,3100000,2743);
REPLACE INTO `page_text` (`ID`,`Text`,`NextPageID`,`VerifiedBuild`) VALUES
(900000,'Welcome to AMDWoW!$B$BThank you for joining us. This guide tells you how to get started.$B$BYou start at level 75 with 99 gold. Talk to the WOW HELPER (the Lich King) at your hub: he teleports you to the cities, instances, GM Island and the PvP areas, trains your skills and opens your bank.$B$BThe Fresher Mission NPC beside him gives the new-player quests. Do the LEVEL 70 TASK first.',900001,0),
(900001,'YOUR ITEMS$B$BGem: point and VIP services.$BWalkman magic stone: teleports, your bank, online WP points and your talents, anywhere.$BDemon items: vote for the server to get more.$B$BThe vending machines at the hub sell weapons, armor, bags, pets, mounts and materials. NEW GAMEERS THINGS has free equipment for new players. Visit GM Island for glyphs, gems, enchants and every profession material.',900002,0),
(900002,'PVP AND EVENTS$B$BCity Battle: hold the city flag to win WP points for everyone online on your side.$BKill other players to climb the server killing rank.$B$BVIP members get stronger gear and their own chat colour. Ask a GM in game if you need help.$B$BHave fun!$B- the AMDWoW team',0,0);
REPLACE INTO `playercreateinfo_item` (`raceMask`,`classMask`,`itemid`,`Note`) VALUES
(0,0,6948,'Hearthstone'),
(0,0,900001,'Gem'),
(0,0,900002,'Walkman magic stone'),
(0,0,900003,'Demon-Stamina'),
(0,0,900004,'Demon-Damage'),
(0,0,900005,'Demon-Armor'),
(0,0,920280,'AMD Guide (letter)'),
(0,32,38707,'Runed Soulblade (AMDWoW start, YjZK)'),
(1,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(2,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(4,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(8,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(16,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(32,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(64,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)'),
(128,32,23192,'Tabard of the Scarlet Crusade (AMDWoW start, YjZK 1:23)');
COMMIT;
