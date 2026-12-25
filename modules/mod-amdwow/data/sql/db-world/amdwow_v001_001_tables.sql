-- AMDWoW, version 1: own tables, and stock columns that had to be wider or compared differently.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
CREATE TABLE IF NOT EXISTS `amdwow_bot_guild_name` (
  `sort` int unsigned NOT NULL,
  `name` varchar(24) COLLATE utf8mb4_unicode_ci NOT NULL,
  `team` tinyint unsigned NOT NULL DEFAULT '2',
  `source` varchar(64) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`sort`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_raid_target` (
  `spawn` int unsigned NOT NULL,
  `size` tinyint unsigned NOT NULL DEFAULT '10',
  `weight` tinyint unsigned NOT NULL DEFAULT '1',
  `note` varchar(80) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`spawn`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_setup` (
  `class` tinyint unsigned NOT NULL,
  `tree` tinyint unsigned NOT NULL,
  `kit` tinyint unsigned NOT NULL,
  `slot` tinyint unsigned NOT NULL,
  `item` int unsigned NOT NULL,
  `item_horde` int unsigned NOT NULL COMMENT 'the Horde twin of a piece only the Alliance can wear, else 0',
  `item_not_human` int unsigned NOT NULL COMMENT 'Humans break a stun with Every Man for Himself, everybody else needs this trinket; 0 = same item',
  PRIMARY KEY (`class`,`tree`,`kit`,`slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='World bots: the pieces of each build';
CREATE TABLE IF NOT EXISTS `amdwow_bot_setup_enchant` (
  `class` tinyint unsigned NOT NULL,
  `tree` tinyint unsigned NOT NULL,
  `vip` tinyint unsigned NOT NULL,
  `slot` tinyint unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `enchant` int unsigned NOT NULL,
  PRIMARY KEY (`class`,`tree`,`vip`,`slot`,`kind`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='World bots: the enchants of each build';
CREATE TABLE IF NOT EXISTS `amdwow_bot_setup_gem` (
  `class` tinyint unsigned NOT NULL,
  `tree` tinyint unsigned NOT NULL,
  `kit` tinyint unsigned NOT NULL,
  `fill` int unsigned NOT NULL,
  `penetration` tinyint unsigned NOT NULL,
  `expertise` int NOT NULL,
  `resilience` int NOT NULL,
  `haste_limit` int NOT NULL,
  `over_gem` int unsigned NOT NULL,
  `meta` int unsigned NOT NULL,
  `helpers` varchar(32) NOT NULL COMMENT 'worn with the meta gem',
  `more_helpers` varchar(32) NOT NULL COMMENT 'only while the meta gem does not work',
  PRIMARY KEY (`class`,`tree`,`kit`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='World bots: the gems of each build';
CREATE TABLE IF NOT EXISTS `amdwow_bot_spec` (
  `class` tinyint unsigned NOT NULL,
  `build` tinyint unsigned NOT NULL,
  `share` smallint unsigned NOT NULL,
  `comment` varchar(60) NOT NULL DEFAULT '',
  PRIMARY KEY (`class`,`build`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_spot` (
  `name` varchar(32) NOT NULL,
  `map` smallint unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  `radius` float NOT NULL DEFAULT '15',
  `team` tinyint unsigned NOT NULL DEFAULT '2',
  `target` smallint unsigned NOT NULL DEFAULT '0',
  `min_level` tinyint unsigned NOT NULL DEFAULT '80',
  `pvp` tinyint unsigned NOT NULL DEFAULT '0',
  `go_entry` int unsigned NOT NULL DEFAULT '0',
  `enabled` tinyint unsigned NOT NULL DEFAULT '1',
  `patrol` float NOT NULL DEFAULT '0',
  `comment` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_text` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `key` varchar(32) COLLATE utf8mb4_unicode_ci NOT NULL,
  `text` varchar(255) COLLATE utf8mb4_unicode_ci NOT NULL,
  `weight` int unsigned NOT NULL DEFAULT '1',
  `pers_mask` tinyint unsigned NOT NULL DEFAULT '0',
  `min_vip` tinyint unsigned NOT NULL DEFAULT '0',
  `source` varchar(64) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`id`),
  KEY `key` (`key`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_trade_price` (
  `entry` int unsigned NOT NULL,
  `gold` int unsigned NOT NULL DEFAULT '0',
  `cur_item` int unsigned NOT NULL DEFAULT '0',
  `cur_count` int unsigned NOT NULL DEFAULT '0',
  `note` varchar(80) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_bot_trade_supply` (
  `entry` int unsigned NOT NULL,
  `weight` int unsigned NOT NULL DEFAULT '1',
  `max_count` int unsigned NOT NULL DEFAULT '1',
  `note` varchar(80) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_citybattle_flag` (
  `id` tinyint unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  `o` float NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_damage_tune` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `class` tinyint unsigned NOT NULL DEFAULT '0',
  `spec` tinyint unsigned NOT NULL DEFAULT '3',
  `spell_id` int unsigned NOT NULL DEFAULT '0',
  `kind` varchar(8) COLLATE utf8mb4_general_ci NOT NULL DEFAULT 'all',
  `pct` int NOT NULL DEFAULT '100',
  `note` varchar(255) COLLATE utf8mb4_general_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`id`),
  KEY `class_spec` (`class`,`spec`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_log` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `batch` int unsigned NOT NULL,
  `at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `gm` varchar(32) NOT NULL DEFAULT '',
  `action` varchar(16) NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `guid` int unsigned NOT NULL DEFAULT '0',
  `entry` int unsigned NOT NULL DEFAULT '0',
  `name` varchar(100) NOT NULL DEFAULT '',
  `map` smallint unsigned NOT NULL DEFAULT '0',
  `x` float NOT NULL DEFAULT '0',
  `y` float NOT NULL DEFAULT '0',
  `z` float NOT NULL DEFAULT '0',
  `o` float NOT NULL DEFAULT '0',
  `detail` varchar(255) NOT NULL DEFAULT '',
  `note` varchar(255) NOT NULL DEFAULT '',
  `undone` tinyint unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`id`),
  KEY `batch` (`batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='AMDWoW .hub placement log';
CREATE TABLE IF NOT EXISTS `amdwow_hub_path` (
  `guid` int unsigned NOT NULL,
  `point` int unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  PRIMARY KEY (`guid`,`point`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_creature` (
  `hub_batch` bigint unsigned NOT NULL DEFAULT '0',
  `guid` int unsigned NOT NULL DEFAULT '0' COMMENT 'Global Unique Identifier',
  `id` int unsigned NOT NULL DEFAULT '0' COMMENT 'Creature Identifier',
  `map` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Map Identifier',
  `zoneId` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Zone Identifier',
  `areaId` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Area Identifier',
  `spawnMask` tinyint unsigned NOT NULL DEFAULT '1',
  `phaseMask` int unsigned NOT NULL DEFAULT '1',
  `equipment_id` tinyint NOT NULL DEFAULT '0',
  `position_x` float NOT NULL DEFAULT '0',
  `position_y` float NOT NULL DEFAULT '0',
  `position_z` float NOT NULL DEFAULT '0',
  `orientation` float NOT NULL DEFAULT '0',
  `spawntimesecs` int unsigned NOT NULL DEFAULT '120',
  `wander_distance` float NOT NULL DEFAULT '0',
  `currentwaypoint` int unsigned NOT NULL DEFAULT '0',
  `curhealth` int unsigned NOT NULL DEFAULT '1',
  `curmana` int unsigned NOT NULL DEFAULT '0',
  `MovementType` tinyint unsigned NOT NULL DEFAULT '0',
  `npcflag` int unsigned NOT NULL DEFAULT '0',
  `unit_flags` int unsigned NOT NULL DEFAULT '0',
  `dynamicflags` int unsigned NOT NULL DEFAULT '0',
  `ScriptName` char(64) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci DEFAULT '',
  `VerifiedBuild` int DEFAULT NULL,
  `CreateObject` tinyint unsigned NOT NULL DEFAULT '0',
  `Comment` text CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci,
  KEY `hub_batch` (`hub_batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_creature_addon` (
  `hub_batch` bigint unsigned NOT NULL DEFAULT '0',
  `guid` int unsigned NOT NULL DEFAULT '0',
  `path_id` int unsigned NOT NULL DEFAULT '0',
  `mount` int unsigned NOT NULL DEFAULT '0',
  `bytes1` int unsigned NOT NULL DEFAULT '0',
  `bytes2` int unsigned NOT NULL DEFAULT '0',
  `emote` int unsigned NOT NULL DEFAULT '0',
  `visibilityDistanceType` tinyint unsigned NOT NULL DEFAULT '0',
  `auras` text CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci,
  KEY `hub_batch` (`hub_batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_gameobject` (
  `hub_batch` bigint unsigned NOT NULL DEFAULT '0',
  `guid` int unsigned NOT NULL DEFAULT '0' COMMENT 'Global Unique Identifier',
  `id` int unsigned NOT NULL DEFAULT '0' COMMENT 'Gameobject Identifier',
  `map` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Map Identifier',
  `zoneId` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Zone Identifier',
  `areaId` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'Area Identifier',
  `spawnMask` tinyint unsigned NOT NULL DEFAULT '1',
  `phaseMask` int unsigned NOT NULL DEFAULT '1',
  `position_x` float NOT NULL DEFAULT '0',
  `position_y` float NOT NULL DEFAULT '0',
  `position_z` float NOT NULL DEFAULT '0',
  `orientation` float NOT NULL DEFAULT '0',
  `rotation0` float NOT NULL DEFAULT '0',
  `rotation1` float NOT NULL DEFAULT '0',
  `rotation2` float NOT NULL DEFAULT '0',
  `rotation3` float NOT NULL DEFAULT '0',
  `spawntimesecs` int NOT NULL DEFAULT '0',
  `animprogress` tinyint unsigned NOT NULL DEFAULT '0',
  `state` tinyint unsigned NOT NULL DEFAULT '0',
  `ScriptName` char(64) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci DEFAULT '',
  `VerifiedBuild` int DEFAULT NULL,
  `Comment` text CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci,
  KEY `hub_batch` (`hub_batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_key` (
  `hub_batch` int unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `guid` int unsigned NOT NULL,
  PRIMARY KEY (`hub_batch`,`kind`,`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_path` (
  `hub_batch` bigint unsigned NOT NULL DEFAULT '0',
  `guid` int unsigned NOT NULL,
  `point` int unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  KEY `hub_batch` (`hub_batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_snap_state` (
  `hub_batch` bigint unsigned NOT NULL DEFAULT '0',
  `kind` tinyint unsigned NOT NULL,
  `guid` int unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `map` smallint unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  `o` float NOT NULL,
  `is_new` tinyint unsigned NOT NULL DEFAULT '0',
  `moved` tinyint unsigned NOT NULL DEFAULT '0',
  `removed` tinyint unsigned NOT NULL DEFAULT '0',
  `display` int unsigned NOT NULL DEFAULT '0',
  `scale` float NOT NULL DEFAULT '0',
  `wander` float NOT NULL DEFAULT '-1',
  `path_id` int unsigned NOT NULL DEFAULT '0',
  `pose` tinyint unsigned NOT NULL DEFAULT '0',
  `note` varchar(255) CHARACTER SET utf8mb4 COLLATE utf8mb4_0900_ai_ci NOT NULL DEFAULT '',
  `updated` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  KEY `hub_batch` (`hub_batch`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_hub_spawn` (
  `kind` tinyint unsigned NOT NULL,
  `guid` int unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `map` smallint unsigned NOT NULL,
  `x` float NOT NULL,
  `y` float NOT NULL,
  `z` float NOT NULL,
  `o` float NOT NULL,
  `is_new` tinyint unsigned NOT NULL DEFAULT '0',
  `moved` tinyint unsigned NOT NULL DEFAULT '0',
  `removed` tinyint unsigned NOT NULL DEFAULT '0',
  `display` int unsigned NOT NULL DEFAULT '0',
  `scale` float NOT NULL DEFAULT '0',
  `wander` float NOT NULL DEFAULT '-1',
  `path_id` int unsigned NOT NULL DEFAULT '0',
  `pose` tinyint unsigned NOT NULL DEFAULT '0',
  `note` varchar(255) NOT NULL DEFAULT '',
  `updated` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`kind`,`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='AMDWoW .hub wanted spawn state';
CREATE TABLE IF NOT EXISTS `amdwow_hub_zone` (
  `spot` varchar(32) NOT NULL COMMENT 'amdwow_bot_spot.name of a *_hub spot',
  `zone` varchar(32) NOT NULL,
  `sort` tinyint unsigned NOT NULL DEFAULT '0',
  `x` float NOT NULL,
  `y` float NOT NULL,
  `radius` float NOT NULL,
  `weight` float NOT NULL DEFAULT '1' COMMENT 'x standing points = the zone share of the hub bots',
  `comment` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`spot`,`zone`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_item_stock` (
  `entry` int unsigned NOT NULL,
  `armor` int NOT NULL,
  `dmg_min1` float NOT NULL,
  `dmg_max1` float NOT NULL,
  `stat_type1` tinyint unsigned DEFAULT NULL,
  `stat_value1` int DEFAULT NULL,
  `stat_type2` tinyint unsigned DEFAULT NULL,
  `stat_value2` int DEFAULT NULL,
  `stat_type3` tinyint unsigned DEFAULT NULL,
  `stat_value3` int DEFAULT NULL,
  `stat_type4` tinyint unsigned DEFAULT NULL,
  `stat_value4` int DEFAULT NULL,
  `stat_type5` tinyint unsigned DEFAULT NULL,
  `stat_value5` int DEFAULT NULL,
  `stat_type6` tinyint unsigned DEFAULT NULL,
  `stat_value6` int DEFAULT NULL,
  `stat_type7` tinyint unsigned DEFAULT NULL,
  `stat_value7` int DEFAULT NULL,
  `stat_type8` tinyint unsigned DEFAULT NULL,
  `stat_value8` int DEFAULT NULL,
  `stat_type9` tinyint unsigned DEFAULT NULL,
  `stat_value9` int DEFAULT NULL,
  `stat_type10` tinyint unsigned DEFAULT NULL,
  `stat_value10` int DEFAULT NULL,
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_score_plate` (
  `entry` int unsigned NOT NULL,
  `wp` int unsigned NOT NULL,
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='AMDWoW Score plates: WP per plate sold';
CREATE TABLE IF NOT EXISTS `amdwow_setting` (
  `name` varchar(64) COLLATE utf8mb4_unicode_ci NOT NULL,
  `value` int NOT NULL,
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_t9_base` (
  `entry` int unsigned NOT NULL DEFAULT '0',
  `armor` int unsigned NOT NULL DEFAULT '0',
  `stat_type1` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value1` int NOT NULL DEFAULT '0',
  `stat_type2` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value2` int NOT NULL DEFAULT '0',
  `stat_type3` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value3` int NOT NULL DEFAULT '0',
  `stat_type4` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value4` int NOT NULL DEFAULT '0',
  `stat_type5` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value5` int NOT NULL DEFAULT '0',
  `stat_type6` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value6` int NOT NULL DEFAULT '0',
  `stat_type7` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value7` int NOT NULL DEFAULT '0',
  `stat_type8` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value8` int NOT NULL DEFAULT '0',
  `stat_type9` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value9` int NOT NULL DEFAULT '0',
  `stat_type10` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_value10` int NOT NULL DEFAULT '0'
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
CREATE TABLE IF NOT EXISTS `amdwow_talent_extra` (
  `class` tinyint unsigned NOT NULL,
  `tree` tinyint unsigned NOT NULL COMMENT 'main tree, tab page 0-2',
  `variant` tinyint unsigned NOT NULL DEFAULT '255' COMMENT '255 = all variants of this tree',
  `ord` tinyint unsigned NOT NULL,
  `spell` int unsigned NOT NULL COMMENT 'first-rank talent spell',
  `ranks` tinyint unsigned NOT NULL,
  `comment` varchar(80) NOT NULL DEFAULT '',
  PRIMARY KEY (`class`,`tree`,`variant`,`ord`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
CREATE TABLE IF NOT EXISTS `amdwow_vip_item` (
  `entry` int unsigned NOT NULL,
  `need_vip` tinyint unsigned NOT NULL DEFAULT '0',
  `need_item1` int unsigned NOT NULL DEFAULT '0',
  `need_count1` int unsigned NOT NULL DEFAULT '0',
  `need_item2` int unsigned NOT NULL DEFAULT '0',
  `need_count2` int unsigned NOT NULL DEFAULT '0',
  `need_item3` int unsigned NOT NULL DEFAULT '0',
  `need_count3` int unsigned NOT NULL DEFAULT '0',
  `need_item4` int unsigned NOT NULL DEFAULT '0',
  `need_count4` int unsigned NOT NULL DEFAULT '0',
  `need_item5` int unsigned NOT NULL DEFAULT '0',
  `need_count5` int unsigned NOT NULL DEFAULT '0',
  `need_wp` int unsigned NOT NULL DEFAULT '0',
  `need_honor` int unsigned NOT NULL DEFAULT '0',
  `need_arena` int unsigned NOT NULL DEFAULT '0',
  `source` varchar(255) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
ALTER TABLE `item_template`
  MODIFY COLUMN `description` varchar(1024) COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '';
