Team shared missions tables (gen_tables.py regenerates both: `python3 gen_tables.py` ~1 min, Studio CLI + python3 only; per-row reasons in notes_*.tsv).
missions_za.tsv (1051 rows = every (quest, stage) of 520 quests: 223 main, 499 sub, 68 dlc, 261 momiji; 168 share=1: 121 DEFEAT, 31 REACH, 16 COLLECT).
  stage/next = work values (255 after the last); purpose_label/title_label = questlist_*.dat label names; marker = first marker; x y z only for pos_ zones
  with a place (53 rows) - npc_*/mj_* positions are NOT in data here (use the live object position); rewards on the last stage: money/item/momiji.
missions_pla.tsv (533 rows, 149 requests: 151 main rows, 382 sub; 52 share=1: 36 REACH, 7 COLLECT, 7 DEFEAT, 2 CATCH). objective/title_hash = FNV-1a 64
  label hashes ('-' = no objective, stage 1 "offered"); area/target = marker names; xyz = pos_ zone or first NPC placement in the area (419 rows).
kind: Z-A from done flag -> event -> triggers (backward through "after the event"; if no trigger runs the done event = battle-end event, forward from
  the triggers gated on work == stage); Arceus from the triggers that set/complete/advance the request at that value. Priority CATCH>DEFEAT>COLLECT>REACH>TALK>CUTSCENE. share=1: sub/side only, stage >= 10, kind DEFEAT/CATCH/REACH/COLLECT, and no chain command that gives/takes items or Pokemon, sets phase/story/other quests' works, or sets non-own flags
  (Z-A: anything but flag_Ev_<own> / TEMP_ / own-numbered flags; Arceus: FSYS_*/FMAP_*/WSYS_*/WPHA_STORY,
  except FSYS_CLOTH_LINEUP_* and *_CLEAR_NPC_TALK, treated as cosmetic - so Arceus sub_012 40 is share 1); catch-the-event-Pokemon = 0; momiji = 0.
Never shared (2026-12-06): a step of a mission whose LATER step takes an item / Pokemon (event scripts that give items are not scanned - the credited step may be the one that gave it; e.g. Z-A sub_0003).
Guesses: Arceus main kinds (27 requests) from the objective's wording (triggers are story-gated, not tied to a value); Arceus sub_033 10, sub_068 10 and
  sub_261..sub_275 10 (no trigger names the value: wording guess, share 0); Z-A 121 DEFEAT rows whose done event no trigger runs (battle-end event
  assumed from the stage's forward chain, e.g. sub_0003 10, sub_0007 10); Z-A sub_0203 (wording-free guess TALK); Z-A trigger kind 76 (field move on a
  quest gimmick, sub_0031/0045/0052/0105/0149...) mapped to COLLECT; momiji kinds from their counter conditions (all own-state, share 0).
Gaps: event Lua (items given inside events, e.g. the sub_0003 ring) is not scanned - only trigger commands; Z-A composite/OTHER main stages; Arceus "When this script has run" steps whose script is started outside the request's triggers stay OTHER; sub_0122 (sub bin, category 1, DLC-gated) has share 0.
