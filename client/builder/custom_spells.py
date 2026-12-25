SPELLS = [
    dict(id=100200, clone=22988,
         set={95: 180, 80: 1399, 110: 4,
              96: 55, 81: 19, 111: 127,
              97: 65, 82: 29, 112: 0},
         name="Illidan's Wisdom",
         desc="Consumed by the wisdom of Illidan: 1400 spell power bonus versus Demons. 20% bonus chance to hit with spells, 30% spell haste.",
         auradesc="Spell power increased by 1400 versus Demons, chance to hit with spells increased by 20%, spell haste increased by 30%."),
]

SPELL_EDITS = {sid: {10: (0x800, 0)} for sid in (23737, 23768, 23767)}
