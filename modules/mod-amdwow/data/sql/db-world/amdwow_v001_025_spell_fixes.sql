-- AMDWoW, version 1: Single spells and talents that behave as on the original server or had a bug.
-- Values are final; don't edit, a later version adds its own files.
SET NAMES utf8mb4;
SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION';
START TRANSACTION;
DELETE FROM `spell_script_names` WHERE (`spell_id`,`ScriptName`) IN ((-47509,'spell_amdwow_divine_aegis'),(-47509,'spell_pri_divine_aegis'),(32748,'spell_amdwow_deadly_throw_interrupt'),(46629,'spell_gen_disabled_above_73'),(63279,'spell_sha_glyph_of_earth_shield'));
UPDATE `spell_proc` SET `SpellFamilyMask0`=20971537,`SpellFamilyMask1`=671219716 WHERE `SpellId` IN (-51459);
UPDATE `spell_proc` SET `ProcFlags`=69972 WHERE `SpellId` IN (49005);
INSERT INTO `spell_script_names` (`spell_id`,`ScriptName`) VALUES
(-47509,'spell_amdwow_divine_aegis'),
(32748,'spell_amdwow_deadly_throw_interrupt');
COMMIT;
