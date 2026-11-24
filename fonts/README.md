# System fonts (optional)

Some of the game's text can use the Switch's built-in system font, which is not part of the game files. Without it,
the recomp falls back to a font installed on your PC (Windows: Yu Gothic or MS Gothic, then Arial; Linux: DejaVu Sans, else Noto Sans or Liberation Sans). Most text is drawn
with the game's own fonts from the RomFS and does not change.

For the exact look, put a copy taken from **your own** console here (system titles *FontStandard*,
0100000000000811, and *FontNintendoExtension*, 0100000000000810):

- `nintendo_udsg-r_std_003.bfttf`: the main font (a `.ttf` with the same name, or named `nintendo_udsgr_std_003`,
  works too)
- `nintendo_ext_003.bfttf`: the button symbols (optional)
- Chinese and Korean (optional): `nintendo_udsg-r_org_zh-cn_003.bfttf` and `nintendo_udsg-r_ext_zh-cn_003.bfttf`
  (*FontChineseSimple*, 0100000000000814), `nintendo_udjxh-db_zh-tw_003.bfttf` (*FontChineseTraditional*,
  0100000000000815), `nintendo_udsg-r_ko_003.bfttf` (*FontKorean*, 0100000000000816)

Without those, Chinese and Korean text uses a font of that language installed on your PC (Windows: Microsoft YaHei,
Microsoft JhengHei, Malgun Gothic; Linux: Droid Sans Fallback or WenQuanYi Zen Hei; it has to be a TrueType font,
not Noto Sans CJK). With none of them, most Chinese / Korean characters show as "?".

`LARECOMP_FONT=<file>` overrides the main font (.ttf / .otf / .ttc / .bfttf); `LARECOMP_FONT_ZH_CN`, `LARECOMP_FONT_ZH_TW`
and `LARECOMP_FONT_KO` the Chinese and Korean ones.

These fonts belong to Nintendo: they are kept out of git (`.gitignore`) and must never be shared.
