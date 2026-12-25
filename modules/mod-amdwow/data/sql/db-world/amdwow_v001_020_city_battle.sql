-- AMDWoW, version 1: City Battle flag and commands, and the settings for PvP out in the world.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
DELETE FROM `spell_script_names` WHERE (`spell_id`,`ScriptName`) IN ((21651,'spell_amdwow_citybattle_open'));
UPDATE `game_graveyard` SET `x`=16226.2,`y`=16257,`z`=13.7 WHERE `ID` IN (589);
REPLACE INTO `amdwow_bot_spot` (`name`,`map`,`x`,`y`,`z`,`radius`,`target`,`pvp`,`patrol`) VALUES
('wpvp_city_battle',1,-6200.27,-3902.9,-60.2815,25,15,1,0),
('wpvp_gm_island',1,16306,16246,23.5,40,20,1,0),
('wpvp_gurubashi',0,-13202.9,276.8,21.86,8,25,1,8);
REPLACE INTO `amdwow_citybattle_flag` (`id`,`x`,`y`,`z`,`o`) VALUES
(1,-6200.27,-3902.9,-60.2815,3.12981);
REPLACE INTO `amdwow_hub_zone` (`spot`,`zone`,`sort`,`x`,`y`,`radius`,`weight`) VALUES
('wpvp_city_battle','edge1',2,-6060,-3900,15,1),
('wpvp_city_battle','edge2',3,-6330,-3900,15,1),
('wpvp_city_battle','edge3',4,-6195,-4035,15,1),
('wpvp_city_battle','edge4',5,-6195,-3765,15,1),
('wpvp_city_battle','edge5',6,-6090,-4000,15,1),
('wpvp_city_battle','edge6',7,-6300,-3810,15,1),
('wpvp_city_battle','edge7',8,-6290,-4000,15,1),
('wpvp_city_battle','edge8',9,-6100,-3800,15,1),
('wpvp_city_battle','flag',1,-6195,-3905,25,24);
REPLACE INTO `amdwow_setting` (`name`,`value`) VALUES
('wpvp_hub_radius',120),
('wpvp_peaceful',35),
('wpvp_raid',1),
('wpvp_raid_len',15),
('wpvp_raid_max',40),
('wpvp_raid_min',20),
('wpvp_raid_size',20);
REPLACE INTO `command` (`name`,`security`,`help`) VALUES
('cb end',2,'Syntax: .cb end\nEnds the CityBattle now; the faction holding the flag wins.'),
('cb flaghere',2,'Syntax: .cb flaghere\nThe CityBattle flag stands where you stand from now on.'),
('cb start',2,'Syntax: .cb start\nStarts the CityBattle countdown (1 minute).'),
('cb',0,'Syntax: .cb\nShows the CityBattle state or when the next one starts.');
REPLACE INTO `gameobject_template` (`entry`,`type`,`displayId`,`name`,`Data1`,`Data2`,`Data4`,`Data8`,`VerifiedBuild`) VALUES
(900300,1,6271,'Banner',1479,3000,1,1,12340),
(900301,1,6251,'Alliance Banner',1479,3000,1,1,12340),
(900302,1,6253,'Horde Banner',1479,3000,1,1,12340),
(900303,1,6252,'Contested Banner',1479,3000,1,1,12340),
(900304,1,6254,'Contested Banner',1479,3000,1,1,12340);
INSERT INTO `spell_script_names` (`spell_id`,`ScriptName`) VALUES
(21651,'spell_amdwow_citybattle_open');
COMMIT;
