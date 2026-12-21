"""Checks that the C++ engine gives exactly the same results as the Python one.

    python tools/compare.py [count] [seed] [--tier plus|max <file>] [--jobs N] [--exe <sz_trace>] [--cases N]

Types the same key scripts into both (tools/trace.py and cpp's sz_trace):
hand-written cases plus `count` random ones (sentences from the dictionary,
English words, punctuation, numbers, candidate picks, Tab, undo, Caps Lock,
the symbol keyboard and random keys), and compares the state after every key.
--tier: every setting with that 選字模型 tier (lm_model plus or max, its 64 characters where a setting has none)
reading that model file (a version 2 file, #41: engine/lm_next.py), both engines (C++ on a copy of data/ with it
as lm_plus.bin or lm_max.bin): the tier by its own name, so with its own parameters (#58's REFINE; 2026-11-21 a
--lm-plus run of max's file compared plus's for 13 hours).
--jobs: settings compared at once, each in a process of its own with its own temporary folder (the same cases, seed
and checks; each setting starts from fresh files either way); default half the processors, at most one a setting.
--jobs 1 runs them one after another in this process. With --jobs each sz_trace's model may use half the processors
shared by the settings at once (DUALITYIME_LM_THREADS, #59), one thread at least. --exe: another build's sz_trace
for the C++ side.
--cases N: a sample before a run of hours (CLAUDE.md Workflow 2): the first N hand-written cases and no random ones
(a count above 0 with it stops: random cases are a long run, started through tools/longrun.py - 2026-11-25 `--cases 15`
still ran 2000 random cases on 15 settings for 78 minutes). (2026-11-21: plus and max made a setting take hours - max
about 7 - and one after another the 13 settings took 13-20 hours.) main() itself always runs them in turn: callers
that set CONFIGS, CASES, TIER, DATA or EXE first keep what they set.
Build the C++ side first: cpp\\build.cmd
"""
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
sys.stdout.reconfigure(encoding="utf-8")

from engine.lexicon import Lexicon, load_english  # noqa: E402
from engine.zhuyin import reading_to_keys  # noqa: E402

EXE = os.path.join(ROOT, "macos", "build", "sz_trace")

CASES = [
    # #60, first on a fresh state: 項 typed without its tone, settled after the swap of 因 was decided, picked (the
    # 10th): 因 back. Later cases teach 因該, and there it never swaps (#45). {RESET} after it: with 注音自動校正 off the
    # list does not open and Enter sends the text - its context must not reach the 接續前文選字 case next (#46)
    # (照 typed before anything is sent: a setting with a zh_fragments.json hints 建 from it at once - the memories are read
    # at start in both engines; {RESET}: the fresh state again)
    "5l4{RESET}up e9 vu;g4ru042l354h3h42k7ru,6eji3{HOME}{RIGHT}{RIGHT}" + "{DOWN}" * 10 + "{ENTER}{RESET}",
    # #53 (second to fifteenth: --cases 15 runs them): the caret before a mark, ↓ lists its row; a pick swaps it, a
    # bracket's partner follows; at the end its row too (#96); a mark in no row (<, the symbol keyboard's ●) nothing; the swap
    # stays through typing and Backspace; a mark typed right before a swapped one stays a mark (findings #108, full
    # width), or before a pick from the replacement bar (#115); brackets pair by kind (#109); a mark with no row of its
    # own lists every row holding it (#110, #113: … back to ……); each width lists its own width (? its half-width row, ( none,
    # \ none either, findings #182: the user 2026-11-26). {RESET} after them: what they send is no context for
    # the cases after
    "su3{^^}{LEFT}{DOWN}2{LEFT}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}", "su3,cl3{LEFT}{UP}{ENTER}{ENTER}",
    "su3{^,}{LEFT}{DOWN}{DOWN}{ENTER}{ENTER}", "su3,cl3{LEFT}{LEFT}{DOWN}2{ENTER}", "su3{^.}{LEFT}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}",
    "ji3[su3cl3.]{HOME}{RIGHT}{DOWN}2{ENTER}", "su3{^[}cl3:){^]}{HOME}{RIGHT}{DOWN}2{ENTER}",
    "su3{^[}cl3{LEFT}{LEFT}{DOWN}4{LEFT}{DOWN}2{ENTER}",
    "su3{^[}cl3{^[}ji3{^]}{^]}{HOME}{RIGHT}{DOWN}2{ENTER}", "su3{^[}cl3{LEFT}{LEFT}{DOWN}3{ENTER}",
    # (#96, the twelfth: at the end right after a mark, ↓ lists its row and the caret stays at the end - full and half
    # width, after English, a bracket with its partner, the last of two marks, spaces after the mark looked past; a
    # character or a space after one as before)
    "su3{^,}{DOWN}{ESC}{ENTER}su3{^,}{DOWN}2cl3{ENTER}su3cl3?{DOWN}2{ENTER}ok?{DOWN}2{ENTER}"
    "su3{^[}cl3{^?}{^]}{DOWN}2{ENTER}su3{^,}  {DOWN}2{BACK}{ENTER}su3cl3 {DOWN}2{ENTER}su3cl3{DOWN}{ESC}{ENTER}"
    # (undo_commit: the last word's list, not the mark's, findings #234 - also after 簡體輸出 is toggled, #235 - and
    # the mark's row stays through the toggle)
    "su3cl3{^.}{ENTER}{UNDO}{SC}{SC}{ESC}su3cl3{^.}{DOWN}{SC}{SC}{ESC}tw.{DOWN}1{ENTER}"
    # (#97: Tab right after an opening bracket closes it, the caret between; nested; half-width ( after English; with
    # nothing typed Ctrl + a mark and a key with a Chinese mark stay, @ goes out)
    "su3{^[}{TAB}cl3{ENTER}su3{^[}cl3{^{}{TAB}{ENTER}{^[}{TAB}5j4up {ENTER}print({TAB}{ENTER}[{TAB}{ENTER}"
    "@{^,}{DOWN}2{ENTER}?{ENTER}"
    # (findings #253-#255: Backspace right after Tab takes the closing bracket back; a pair inside the pair Tab closed;
    # the closing bracket typed before Tab's moves past it)
    "su3{^[}{TAB}{BACK}{BACK}{ENTER}{^[}{TAB}cl3{^{}{TAB}{ENTER}({TAB}){ENTER}{^[}{TAB}cl3{^]}su3{ENTER}"
    # (#103: c. + space is 齁, alone and after Chinese; a word of one character in the personal dictionary under a
    # reading the dictionary scores obscure makes it a syllable: 噘 ㄐㄩㄝ, alone and after English, findings #284;
    # 注音自動校正 leaves it - 噘點 not 缺點, findings #288; initials with dots stay English, alone and right after a
    # tone key - findings #361, #363)
    "c. {ENTER}cl3c. {ENTER}rm, {ENTER}abcrm, {ENTER}rm, 2u03{ENTER}a.b.c. d{ENTER}a.b. {ENTER}ji3a.b.c. d{ENTER}"
    # (findings #367: 人是, 事 picked, is 人事; #107 Ctrl+V while typing: one line at the caret - between the quotes typed
    # one after another - several lines sending what is before the caret, Backspace in what was pasted, 120 characters
    # (past MAX_RAW: the oldest part sent) and 501 (sent as lines are))
    "bp6g4{DOWN}2{ENTER}1u3bj6gji \"\"{PASTE:我想打這樣}{ENTER}su3cl3{LEFT}{PASTE:a\\nb}{ENTER}su3cl3{PASTE:a\\nb}{ENTER}"
    "su3{PASTE:abc}{BACK}{ENTER}su3cl3{PASTE:" + "x" * 120 + "}cl3{ENTER}su3cl3{LEFT}{PASTE:" + "y" * 501 + "}{ENTER}"
    # (findings #370-#371: nothing pasted learned as English - user.json compared; the caret after the head sent)
    "su3{PASTE:please ask the kubernetes admin at john.doe@example.com}{ENTER}su3{PASTE:please ask the kubernetes}{ENTER}"
    "su3cl3{HOME}{PASTE:x\\ny}ji3{ENTER}su3cl3cl3cl3cl3{LEFT}{LEFT}{LEFT}{LEFT}{PASTE:a\\nb}j3{ENTER}"
    # (findings #376: several lines go in as one cell - taken back, one Backspace takes it all; #377: config typed and
    # .json pasted learns nothing)
    "su3cl3{PASTE:a\\nb}{UNDO}{ESC}{BACK}{ENTER}su3config{PASTE:.json}{ENTER}su3config{PASTE:.json}{ENTER}"
    # (#80: 2-4 characters sent twice come first in Tab's hint - 好辣, then 好 and Tab; a character picked away forgets
    # them; a word picked once comes at once - the hint is in every key's line)
    "cl3x84{ENTER}cl3x84{ENTER}cl3{TAB}{ENTER}cl3x84{DOWN}3{ENTER}cl3{ENTER}fm06xu4{HOME}{DOWN}2{ENTER}fm06{DOWN}1{ENTER}"
    # (findings #378: gj picked as Chinese before 今天 forgets nothing after it; #379: 今天 + 晚 over a word matching 天;
    # #380: 彎 + 抹角 not hinted, 拐彎 + 抹角 is - zh_fragments.json compared at the end)
    "rup wu0 {ENTER}rup wu0 {ENTER}gj {HOME}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}gj rup wu0 {HOME}{DOWN}3{ENTER}"
    "rup wu0 j03g;4{ENTER}rup wu0 j03g;4{ENTER}wu0 {DOWN}2{ENTER}{ENTER}rup wu0 {TAB}{ENTER}"
    "ej93j0 ai4rul3{ENTER}ej93j0 ai4rul3{ENTER}j0 {DOWN}2{ENTER}{TAB}{ENTER}ej93j0 {TAB}{ENTER}"
    # (#112, in the settings with 標點跟著前面的字 on: a mark after Chinese, English, digits, past a space; joined to
    # English on both sides; at the start what was sent last, unknown after {CL}; a send taken back; 中日混打's side)
    "su3?{ENTER}hello?{ENTER}3,{ENTER}su3 ?{ENTER}su3,{ENTER}su3,cl3{ENTER}a@b.com{ENTER}https://a.com/b{ENTER}1,000{ENTER}"
    "hello, world{ENTER}hello{ENTER}?{ENTER}su3{ENTER}!{ENTER}?{ENTER}{CL}?{ENTER}hello{ENTER}su3{ENTER}{UNDO}{ESC}{ESC}"
    "?{ENTER}watasiha,{ENTER}watasiha?{ENTER}su3[{ENTER}"
    # (findings #388-#392: a closing bracket as its opening one, Tab's one stepped over; marks alone skipped; 注音文 picked and
    # sent; main.c joined; the Japanese candidates of a mark; joined when the word after it was typed with its space, not
    # when a space follows the mark: youtube.com + space was youtube。com with 英文後面全形)
    "su3(hello){ENTER}su3({TAB}hello){ENTER}hello ({TAB}su3){ENTER}su3~?{ENTER}main.c{ENTER}"
    "youtube.com {ENTER}hello.world {ENTER}https://x.com {ENTER}main.c {ENTER}done. {ENTER}ok, ji3{ENTER}"
    "hello{ENTER}cl{DOWN}1?{ENTER}"
    "watasiha.{DOWN}{ESC}{ENTER}"
    # (#98: 是 picked in 測試 of 你當時測試可以的嗎 twice - kept with 時 and 可 - then typed again; 當時 sent, 測試可以 typed:
    # 時 still its left neighbour; 你好 alone with 你郝 seeded in some settings)
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{ENTER}{ENTER}"
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{ENTER}{ENTER}su32; g6hk4g4dk3u32k7a8 {ENTER}"
    "su32; g6{ENTER}hk4g4dk3u3{ENTER}{CL}hk4g4dk3u3{ENTER}su3cl3{ENTER}"
    # (#98 E3, the user 2026-11-30: 試 picked back forgets 測是 there; 霆 of a name picked in two different neighbours
    # stays there - 聽說陳冠廷來了 unchanged - and in a third makes 冠霆 a word everywhere)
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}"
    "{ENTER}{ENTER}su32; g6hk4g4dk3u32k7a8 {ENTER}"
    "ji35l3tp6ej04wu/6{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}6{ENTER}tp6ej04wu/6gji cl3{HOME}{RIGHT}{RIGHT}{DOWN}1{ENTER}"
    "wu/ gji tp6ej04wu/6x96xk7{ENTER}fu/3jp4tp6ej04wu/6y94a87{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}3{ENTER}"
    "wu/ gji tp6ej04wu/6x96xk7{ENTER}"
    # (findings #399: 霆 picked away where it was picked once - that place forgotten with the word; #398: 測是 learned
    # again, its right neighbour 可 picked - kept, and its memory: shown again after)
    "ji35l3tp6ej04wu/6{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{ENTER}{ENTER}wu/ gji tp6ej04wu/6x96xk7{ENTER}"
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{ENTER}{ENTER}"
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "su32; g6hk4g4dk3u32k7a8 {ENTER}"
    # (findings #404: 可 picked beside it, then 試 picked back on it in the same input - forgotten all the same)
    "su32; g6hk4g4dk3u32k7a8 {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{ENTER}"
    "{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}su32; g6hk4g4dk3u32k7a8 {ENTER}"
    # (#99 E'', the user 2026-12-01: with 再做 4 and 在做 1 in the memory (SEEDED_USER: the seed_user setting) 正在做 and
    # 我正在做 are not 政再做 / 我正再做; 我再做 and 再做 as learned; 沒前文 with 前文 learned one way only, also beside
    # 再做／在做 in one run (findings #413: each word asked about its own reading); 你在做什麼 with 你再 learned (findings #412:
    # it reaches 再做／在做 from the left), 你再說一次 as learned; 現在做事 with 現在做 learned (findings #414: it ends inside
    # 做事); 不再做事, 我再做事 with 再做事 learned one way, starting there (findings #416: it keeps its bonus)
    "5/4y94yji4{ENTER}ji35/4y94yji4{ENTER}ji3y94yji4{ENTER}y94yji4{ENTER}ao6fu06jp6{ENTER}"
    "ao6fu06jp6y94yji4{ENTER}5/4y94yji4ao6fu06jp6{ENTER}"
    "cl3 s84su3y94yji4gp6ai7{ENTER}su3y94yji4gp6ai7{ENTER}su3y94gji u h4{ENTER}vu04y94yji4g4{ENTER}ji3vu04y94yji4g4{ENTER}ji3y94yji4g4{ENTER}"
    "1j4y94yji4g4{ENTER}"
    # (#113, the user 2026-12-01: with 加 picked 5 times in the memory 家裡, 我在家裡 are not 加里; 加油 as before)
    "ru8 xu3{ENTER}ji3y94ru8 xu3{ENTER}ru8 u.6{ENTER}"
    # (findings #258, #259: a ] in English inside 「」, an inner 』 before 」; the same bracket again inside the pair)
    "{^[}{TAB}a[1]{ENTER}{^[}{TAB}cl3{^{}su3]{ENTER}print({TAB}len({TAB}{ENTER}{^[}{TAB}{^[}{TAB}{ENTER}{RESET}",
    "su3<{LEFT}{DOWN}{ENTER}", "su3`f{LEFT}{DOWN}{ENTER}?cl3{LEFT}{LEFT}{DOWN}2{ENTER}(\\{LEFT}{DOWN}2{ENTER}{ENTER}",
    # (the fifteenth goes on after its {RESET} with 中日混打's keys, #36 - so --cases 15 types them; English in the other
    # settings): a Japanese sentence, Chinese then Japanese, a mark after Japanese, a Japanese 文節 picked from ↓ then
    # more typed, Backspace in it, a pending n sent; numbers and capitals as typed (findings #162, #169), also inside
    # Japanese (#172), the caret inside a Japanese piece and mid-syllable (#164, #173), a pick kept when a long sentence
    # sends its start (#165)
    "su3{^,}{LEFT}{DOWN}2{END}cl3{BACK}{ENTER}{RESET}"
    "kyouhaiitenki{ENTER}ji3rup wu0 fm4konbini{ENTER}kyou,{ENTER}kyou{^.}{DOWN}2{ENTER}{ENTER}"  # (#96 after Japanese)
    "watasi[{TAB}kore]{ENTER}watasi[{TAB}kon]{ENTER}watasi[{TAB}kore3]{ENTER}watasi[{TAB}kor]{ENTER}"
    "watasi[{TAB}Tokyo]{ENTER}watasi[{TAB}kore ]{ENTER}watasi[{TAB}iPhone]{ENTER}watasi[{TAB}kinouTokyo]{ENTER}"
    "watasi[{TAB}korez[sorez]{ENTER}watasi[{TAB}kore{RIGHT}su3su3{LEFT}{LEFT}{LEFT}]{ENTER}"
    "watasi[{TAB}kore{RIGHT}su3su3{LEFT}{LEFT}{DOWN}{DOWN}{ENTER}{END}{LEFT}{LEFT}{LEFT}]{ENTER}"
    # (findings #272: at exactly MAX_RAW keys the ] taken back sends nothing)
    + "ji3cl3" * 13 + "u4u4watasi[{TAB}kore{RIGHT}ji3ji3{LEFT}{DOWN}{DOWN}{ENTER}{END}{LEFT}{LEFT}{LEFT}]{ENTER}"
    # (findings #273: the key that stays - z] is 』 - at the limit: the head goes out after it)
    + "ji3cl3" * 13 + "u4u4atasi[{TAB}korez{RIGHT}ji3ji3{END}{LEFT}{LEFT}{LEFT}]{ENTER}"
    "watasi[{TAB}{ENTER}"  # (#97 findings #246: [ right after romaji, Tab closes it)
    # (findings #248-#250: a lone [ in 中日混打 takes no Tab; Ctrl + [ does; 標點記憶's 『 after Japanese was sent)
    "[{TAB}kore{ENTER}su3[{TAB}kore{ENTER}{^[}{TAB}kore{ENTER}[{TAB}jazz{ENTER}kyou{ENTER}[{TAB}cl3{ENTER}"
    "hasi{DOWN}{DOWN}{ENTER}wo{ENTER}"
    "kyouk{BACK}{ENTER}kon{ENTER}ji33.5{ENTER}su32026-11-26{ENTER}Tokyo{ENTER}watasiha20sai{ENTER}3jini{ENTER}"
    "a1,000{ENTER}kyouTokyo{ENTER}kyouhaiitenki{LEFT}x{ENTER}kyoukonn{LEFT}{LEFT}{DOWN}{ENTER}{ENTER}"
    "kyouhaiitenki{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}x{ENTER}kyouhaiitenkin{LEFT}{LEFT}{ENTER}"
    "ji3arigatou,{CTRL_BACK}{CTRL_BACK}{ENTER}"  # (#86: kana stops Ctrl+Backspace, then it is Backspace)
    # (plan 7: the custom words - alone, inside a longer word, a reading the dictionary lacks - and 選字學習: 箸 picked
    # for はし, typed again; picked back; undone)
    "yui{ENTER}yuigon{ENTER}fatora{ENTER}hasi{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}hasi{ENTER}hasiwo{ENTER}"
    "hasi{DOWN}{DOWN}{ENTER}{ENTER}hasi{ENTER}hasi{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}{UNDO}{ESC}hasi{ENTER}"
    # (one reading, two custom words: ↓ lists both first, the one picked among them typed next; a pick in a sentence)
    "uturu{DOWN}{DOWN}{ENTER}{ENTER}uturu{ENTER}hasiwowataru{ENTER}"
    "ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3ji3"
    "hasi{DOWN}{DOWN}{ENTER}su3cl3su3cl3{ENTER}"
    # (plan 6: the Japanese hint taken with Tab, after Chinese and alone; a phrase sent twice predicted first - ja_phrases)
    "ji3arig{TAB}{ENTER}tabe{TAB}{ENTER}yorosikune{ENTER}yorosikune{ENTER}yoro{TAB}{ENTER}"
    "ji3tabe{TAB}{LEFT}{DOWN}{ENTER}{ENTER}ji3tabe{TAB}su3{LEFT}{LEFT}{DOWN}{ENTER}{ENTER}ji3tabe{TAB}k{DOWN}{ENTER}{ENTER}{RESET}",
    # 符號鍵盤自訂 (#69, sixteenth to twentieth: --cases 20 runs them; the setting with custom_symbols types from
    # SYMBOLS, the others from the built-in pages): a key, a page of one's own first, `` its ` key, Tab through the pages
    # shown (數學 hidden), an empty key typing nothing, an emoji key whole, Enter at the arrows' cursor; a symbol picked
    # with nothing typed held in the text being typed, swapped with ↓, Backspace taking one back (#82, Issue #11)
    "`a{ENTER}", "`{TAB}a{TAB}{ENTER}", "``{ENTER}", "`{TAB}{TAB}{TAB}8{ENTER}",
    "su3`s{ESC}`d{ENTER}`{DOWN}{RIGHT}{ENTER}{ENTER}{RESET}`,{LEFT}{DOWN}2{ENTER}{ENTER}`g`a{BACK}{ENTER}{RESET}"
    # 標點記憶 (#83): 「 swapped for 『 and sent twice - Ctrl + [, [ and the keyboard's 「 then type 『, Ctrl + ] 』; picked
    # back twice, 「 again; a pair swapped together counts once
    "su3{^[}{LEFT}{DOWN}2{ENTER}{ENTER}su3{^[}cl3{^]}{HOME}{RIGHT}{DOWN}2{ENTER}{ENTER}su3{^[}cl3{^]}{ENTER}"
    "su3[cl3]{ENTER}`g{ENTER}"
    # (中日混打's Japanese side - Ctrl + a mark after romaji, swapped there, a mark after Japanese ending in ？ and one
    # alone after it - neither holds nor learns, findings #186, #189; English in the other settings)
    "watasiha{^[}{LEFT}{DOWN}2{ENTER}{ENTER}watasiha?{ENTER}{^[}watasisu3{ENTER}{^[}"
    "su3{^[}{LEFT}{DOWN}2{ENTER}{ENTER}su3{^[}{LEFT}{DOWN}2{ENTER}{ENTER}su3{^[}{ENTER}{RESET}",
    # 英文補字 (#40, twenty-first to twenty-sixth: --cases 26 runs them): a word past data/english.txt from
    # english_complete.txt, right after Chinese (我accel), a prefix the everyday list answers, in capitals; a remembered
    # word right after Chinese where the reading splits it (acc + ㄍㄠ: memory looked up only "el")
    "accel{TAB}{ENTER}", "ji3accel{TAB}{ENTER}", "acc{TAB}{ENTER}", "Accelerat{TAB}{ENTER}",
    "{CAPS}accel{CAPS}{TAB}{ENTER}", "ji3accelgor{ENTER}ji3accelgor{ENTER}ji3accel{TAB}{ENTER}{RESET}",
    # 在 and 再 (#24, twenty-seventh to thirtieth: --cases 30 runs them; with 長句選字加強 each tier's rule): 再去看電影 with
    # no text before it, 在 written right staying, 下輩子不一定能再遇見 (refine's 再 at the end), and a pick of 在 kept
    "{CL}y94fm4d042u04u/3{ENTER}", "{CL}w8 y94vm,6vul42j6gj {ENTER}ji3y94ru8 d04gj {ENTER}",
    "{CL}vu841o4y71j4u 2u/4s/6y94m4ru04{ENTER}", "{CL}y94fm4d042u04u/3{HOME}{DOWN}{DOWN}{ENTER}{ENTER}{RESET}",
    # a digit key after an English word starting a syllable (#75, thirty-first to thirty-third: --cases 33 runs them):
    # 用tab補 and 用google找; win10 的, iphone15 很貴, tab1, MP5k (a capital before: a code) stay English
    "m/4tab1j3y4{ENTER}m/4google5l3{ENTER}", "win102k7{ENTER}iphone15cp3ejo4{ENTER}tab1{ENTER}",
    "MP5k {ENTER}g3m/4tab12k7{ENTER}{RESET}",
    # Ctrl+Backspace (#86, thirty-fourth: --cases 34 runs it): English back to the Chinese, words and spaces, a mark, unfinished zhuyin, the caret in the
    # middle (the text after stays), a Chinese character before the caret (as Backspace), a pick before the cut kept,
    # the symbol keyboard open (as Backspace), all of it English
    "ji3ul4m/4python{CTRL_BACK}{ENTER}ji3m/4hello world{CTRL_BACK}{ENTER}cl3,python{CTRL_BACK}{ENTER}"
    "ji3ul4gj{CTRL_BACK}{ENTER}t python su3cl3{LEFT}{LEFT}{CTRL_BACK}{ENTER}ji3ul4m/4{CTRL_BACK}{ENTER}"
    "ji3ul4{LEFT}{DOWN}2{END}python{CTRL_BACK}{ENTER}ji3`{CTRL_BACK}{ENTER}python{CTRL_BACK}{CTRL_BACK}x{ENTER}"
    # (a pick after the caret stays, also after a joined mark: findings #206)
    "t python su3cl3{LEFT}{LEFT}{DOWN}2{END}{LEFT}{LEFT}{CTRL_BACK}{ENTER}"
    "su3cl3{^,}su3cl3{LEFT}{LEFT}{DOWN}2{END}{LEFT}{LEFT}{CTRL_BACK}{ENTER}",
    # 接續前文選字 (#37): 我們先去吃飯 sent, then ㄗㄞˋ去看電影 read after it; after {CL} (the caret moved) and after
    # English at the buffer's start, without it; three sentences in a row; undo puts the context back
    "ji3ap7vu0 fm4t z04{ENTER}y94fm4d042u04u/3{ENTER}ji3ap7vu0 fm4t z04{ENTER}{CL}y94fm4d042u04u/3{ENTER}",
    "ji3ap7vu0 fm4t z04{ENTER}ok y94fm4d042u04u/3{ENTER}ji3ap7{ENTER}ji3ap7vu0 {ENTER}y94fm4{ENTER}",
    "ji3ap7vu0 fm4t z04{ENTER}y94fm4{ENTER}{UNDO}{ESC}{ESC}y94fm4d042u04u/3{ENTER}",
    # (a 映射詞彙 sent is read too: zqx -> 先回家洗澡, then ㄗㄞˋ去看電影 gives 再; without it 在)
    "{CL}zqx{DOWN}1y94fm4d042u04u/3{ENTER}",
    # (a comma typed after a sentence sent waits in the buffer (, is ㄝ too): the Chinese after it still reads the context)
    "{CL}vu0 cjo6ru8 vu3yl3{ENTER},y94fm4d042u04u/3{ENTER}{CL},y94fm4d042u04u/3{ENTER}",
    # #42: the Chinese after English, digits or punctuation reads the Chinese before it in the buffer (and what was sent):
    # the example (辨識成), two English gaps, a comma between, a buffer starting with English after a sentence sent,
    # a pick in the first run read by the second
    "{CL}ji356ru, 5k4u;4283cjo41o4Github1u04g4t/6tj/6zj4a87{ENTER}",
    "{CL}ji3m/4Githubck6Gitlab1u3rul4{ENTER}",
    # #47: 不對 over 部隊 when picked clearly more (the import_memory setting), 專業 kept with 頁 picked often, 妳 made
    # 妳說 with 妳 picked for good; 不 / 一 typed in their own tone (這樣不對, 辦不到, 一起)
    "{CL}1j42jo4{ENTER}{CL}su3u62u/41u3ji35j0 u,4{ENTER}{CL}2u4n0 u,4{ENTER}{CL}vu,4vu,7su3gji {ENTER}",
    "{CL}5k4u;41j42jo4{ENTER}{CL}1041j42l4{ENTER}{CL}ji3ap7u fu3y.3{ENTER}",
    # #41: a run ending in digits out of order that became a number, then a run after it (the order check reads the
    # number's mark with what follows it: 824 ok two runs of letters and digits, 824 one)
    "{CL}ji3ap7y.3824 ok ji3ap7y.3824{ENTER}{CL}ji3ap7y.3824 ji3ap7y.3824{ENTER}",
    "{CL}ji3m/4Qwen3-1.7B cl3{ENTER}ji3ap7y.3824{ENTER}",
    "{CL}ji3ap7vu0 fm4t z04,y94fm4{ENTER}",
    "{CL}ji3ap7vu0 fm4t z04{ENTER}Githuby94fm4{ENTER}",
    "{CL}g4ok y94fm4{HOME}{DOWN}2{ENTER}",
    # #42: English cut short then zhuyin kept apart in the split (Session能), not digits split into zhuyin (1994年,
    # 85大樓 stays), a symbol key first (IL-6在), gpt4 and mp3 as before, English the user picked kept whole (si3 from
    # the bar, u,4 picked as typed in sugatau,4)
    "{CL}ul4fm,41l3ru, vu84x96Sessions/6gjp4xu4d9 z8 {ENTER}",
    "{CL}1994su06{ENTER}85284x.6{ENTER}IL-6y94{ENTER}gpt4 {ENTER}mp3g4{ENTER}",
    "{CL}si3cl3{HOME}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}{ENTER}sugatau,4au04{LEFT}{LEFT}{LEFT}{LEFT}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}{LEFT}{ENTER}",
    # 簡體輸出 (#32; every setting types them, the last one in Simplified mode): 軟體's Mainland word picked twice
    # (then by itself), picked back; 位元組 shown as the shorter 字節, the caret over it and a key taken back;
    # 光驅 (a Mainland word, in the dictionary too since #79), 導出, 影片
    "bj03wu3{DOWN}1{ENTER}bj03wu3{DOWN}1{ENTER}bj03wu3{ENTER}bj03wu3{DOWN}2{ENTER}bj03wu3{ENTER}",
    "jo4m06yj3{DOWN}1{LEFT}{RIGHT}{BACK}{ENTER}jo4m06yj3{DOWN}1{ENTER}",
    "ej; fm {ENTER}2l3tj {ENTER}u/3qu04{ENTER}",
    # ...switched while typing and with the list open, and back (the setting is saved: every case ends as it began)
    "bj03wu3{SC}{DOWN}{SC}{ENTER}{ENTER}bj03wu3{SC}{ENTER}{SC}",
    # (review 2026-11-14) 光驅 picked, then switched while typing: no pick of it left, nothing of it learned;
    # ↑ at the end of 字節 (位元組); a sentence long enough to send its older part, 軟件 picked in it and after it
    "ej; fm cp3cl3{HOME}{DOWN}3{HOME}{DOWN}1{SC}{ENTER}{SC}ej; fm {ENTER}",
    "jo4m06yj3{DOWN}1{UP}{ESC}{ENTER}",
    # (review 2026-11-14) another 好 picked in one mode, a third in the other, back: the Traditional pick is the
    # latest (Simplified mode's own entry for it goes)
    "cp3{DOWN}2{ENTER}{SC}cp3{DOWN}3{ENTER}{SC}cp3{ENTER}",
    # ...picked twice in one mode, once in the other and taken back at once: nothing of either taken after all
    "cp3{DOWN}3{ENTER}cp3{DOWN}3{ENTER}{SC}cp3{DOWN}3{ENTER}{UNDO}{ESC}{ESC}{SC}cp3{ENTER}",
    "bj03wu3{DOWN}1" + "cp3cl3" * 6 + "bj03wu3{DOWN}1" + "cp3cl3" * 12 + "{ENTER}",
    # (before any pick of 試: with one, 試試 comes without the model too)
    "ji3y94u h4g4g4{ENTER}",  # 我再一次試試: 試試 only with 長句選字加強 (逝世 without)
    # (first: the presses counted are those of a list nothing has reordered yet)
    # a pick inside a word of the dictionary that leaves none (去世 -> 去試): a word the second time
    # (試 is the 11th of the list, the 2nd once picked); 世 picked back (the 9th, then the 3rd) forgets
    # it, and it is learned again as the first time
    "".join("fm4g4u vu84{LEFT}{LEFT}{LEFT}" + "{DOWN}" * n + "{ENTER}{ENTER}fm4g4u vu84{ENTER}" for n in (11, 2, 9, 2, 2, 3))
    + "yj3zj4fm4g4xk7{ENTER}",
    # 注音自動校正 with the sentence around it: a tone left out (5k邊: 這邊), a punctuation key out of
    # order (;e: 剛), a key next to the right one spelling a word (現役 -> 信義, 你老 -> 你好), and 現 picked
    # back twice (31st in the list): as typed from then on
    "5k1u0 {ENTER}e;e; {ENTER}e; ;e {ENTER},u3{ENTER}su3xl3a87{ENTER}w961o3g4vu04u4fm {ENTER}",
    # ...ㄣ and ㄥ mixed up (#38): 因該 -> 應該, 星情 -> 心情, in a sentence, and 因為 typed right; ↓ on the swapped one
    "up e9 {ENTER}vu/ fu/6{ENTER}ji3up e9 fm4{ENTER}up jo4{ENTER}up e9 {HOME}{DOWN}{ESC}{ESC}",
    # ...a character picked on the swapped one, then ㄅㄢˋ typed (the swap undone by the sentence): the pick stays
    "up e9 {HOME}{DOWN}6{END}104{ENTER}",
    # ...one the dictionary favours swapping by far, the model sure it is 因該 (#60: not swapped where the model is on)
    "up e9 vu;4g4ru042l354h3h42k7ru,6eji3{ENTER}",
    # ...a pick after a swap judges it again with the character picked (#60: 項 picked, 因 back where it was swapped),
    # more typed after it; a pick the swap stands (耀); the swapped syllable picked itself (應); the pick deleted with its
    # syllables and these typed again
    "up e9 vu;4g4ru042l354h3h42k7ru,6eji3{HOME}{RIGHT}{RIGHT}{DOWN}7{END}2k7{ENTER}",
    "ji3up e9 ul4fm4{HOME}{RIGHT}{RIGHT}{RIGHT}{DOWN}3{ENTER}", "ji3up e9 ul4fm4{HOME}{RIGHT}{DOWN}5{ENTER}",
    "up e9 vu;4g4ru042l354h3h42k7ru,6eji3{HOME}{RIGHT}{RIGHT}{DOWN}7{END}" + "{BACK}" * 10 +
    "vu;4g4ru042l354h3h42k7ru,6eji3{ENTER}",
    # ...the swapped syllable picked itself (英 for ㄧㄥ), more typed after it; a pick that breaks the word a swap made
    # (信義區, 區 picked otherwise); a pick from the bar, no pick (信義fm); a pick next to a swap with one before it
    # (修正的, 地 picked: 正 stays) - code-reviewer 2026-11-22
    "ji3up e9 ul4fm4{HOME}{RIGHT}{DOWN}6{END}2k7{ENTER}",
    "w961o3g4vu04u4fm {HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}2{ENTER}",
    "w961o3g4vu04u4fm {LEFT}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}",
    "vu. 5p42k7h6cjo4cjo41o4vu4wj/3ru45j4{HOME}{RIGHT}{RIGHT}{DOWN}{DOWN}{ENTER}{ENTER}",
    # ...a word picked half outside the window (彷徨); a swap undone, then the character back (仔, 載), more typed; a pick
    # before the word is whole (聯, then 盟) - code-reviewer's second look
    "ji3up e9 ul4q;6cj;6{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}2{ENTER}",
    "5p4y94vu84y931u/4{HOME}{RIGHT}{RIGHT}{RIGHT}{DOWN}2{HOME}{RIGHT}{RIGHT}{RIGHT}{DOWN}1{END}e/ vu/ {ENTER}",
    "xu4bj6up vm/6xu06{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}2{END}a/6{ENTER}",
    # ...a swap undone (項), then the character shown before picked (向): the swap back (findings #31)
    "up e9 vu;4g4ru042l354h3h42k7ru,6eji3{HOME}{RIGHT}{RIGHT}{DOWN}7{HOME}{RIGHT}{RIGHT}{DOWN}5{ENTER}",
    # ...a pick far off first (裹 for 果), then one near the swap (項): the first one's keeping lets 應 go
    "up e9 vu;4g4ru042l354h3h42k7ru,6eji3{HOME}" + "{RIGHT}" * 11 + "{DOWN}2{HOME}{RIGHT}{RIGHT}{DOWN}7{ENTER}",
    # ...a pick taking away the word the swap leaned on (好嘛, 嗎); 項 typed without its tone: the first case
    "su3xl3a87{HOME}{RIGHT}{RIGHT}{DOWN}1{ENTER}",
    ("w961o3g4vu04u4fm {HOME}{RIGHT}{RIGHT}{RIGHT}" + "{DOWN}" * 31 + "{ENTER}{ENTER}") * 2 + "w961o3g4vu04u4fm {ENTER}",
    "ok hi go su ios 5k ", "5ke; {HOME}{DOWN}3{END}e; 1u0 {ENTER}",  # (浙 picked for 5k: kept as more comes)
    # a word across the phrase sent last (怎麼 sent, then 辦: not 半), and 長句選字加強 keeping cohesive
    # words whole (新舊, 選字, 有件事倒是) but not two common characters (我在 for 我再看看)
    "yk3ai7{ENTER}104{ENTER}1j4xu3vu;3yk3ai7{ENTER}104{ENTER}",
    "1j6ul4sj/4gk6ai7vup ru.4rul31p3{ENTER}vm03y4{ENTER}ji3y94vm03y4{ENTER}ji3y94d04d04{ENTER}",
    "xu/4j94u.3ru04g42l4g4ul4su3qu/6ej u vu84{ENTER}",
    # digits out of order at the end of a run. 817 is a number in AUTOCORRECT's keys.json (picked back
    # twice), so with that file these lines go the "picked twice" way and never ask the model; they
    # still compare the cases around it: Chinese or a syllable being typed after it (817個, 817e),
    # English after it, a number the model says no to (電話是824)
    "ji3ap7y.3817{ENTER}ji3ap7y.3817 ok{ENTER}nj04xk7817{ENTER}hello ji3ap7y.3817{ENTER}",
    "z;6ru0 cl4a83g4817{ENTER}2u04cj84g4824{ENTER}ql3xk7817 km{ENTER}",
    "ji3ap7y.3817ek7{ENTER}ji3ap7y.3817e{BACK}{ENTER}ji3ap7y.38172jo4817{ENTER}",
    # the model's answer itself, with 814 (not in keys.json): 趕快把 and 你先爸 come from the model;
    # 我們走814個814 asks after 個, not after 我們走罷個
    "e03dj94814{ENTER}su3vu0 814{ENTER}ji3ap7y.3814ek7814{ENTER}ji3ap7y.3814xk7814{ENTER}",
    # a 1-2 letter word after English that starts a common word is zhuyin (B 因為, 為 typed ㄨㄟˊ too,
    # thank 一個); one that starts a less common one stays English (look up 此操作, look up 還是)
    "cl3 B up jo6su3g4{ENTER}", "hello up jo4{ENTER}", "thank u ek4{ENTER}", "look up h3hl yji4{ENTER}",
    "look up c96g4{ENTER}", "hello up jo6",
    # (another tone of a tone put back: 哲 third in ↓ at 這邊, then 遮 further down; kept, then learned)
    "5k1u0 {HOME}{DOWN}3{ENTER}{ENTER}5k1u0 {ENTER}vu8y94{HOME}" + "{DOWN}" * 23 + "{ENTER}{ENTER}vu8y94{ENTER}",
    "u.vu/6{HOME}{DOWN}2{ENTER}u.vu/6{ENTER}",  # (有 picked at 遊行: 有形, the rest with the new tone)
    # (no punctuation key reordered before digits after English, but after Chinese; no tone put back right after English; a tone that
    # makes a word of the personal dictionary: 哲宇; ;e back as typed from the end of the list, twice)
    "no.2 ch.2 ji3.24{ENTER}v3.2 su3.2 {ENTER}you are 3.2 {ENTER}su5k1u0 ji35k1u0 {ENTER}5km3{ENTER}",
    # (#61: a pick at a key next to the right one stays when more is typed - du3, which AUTOCORRECT's keys.json does not
    # teach, 擬 picked, third whatever was learned: 我擬一個, 3.3.0 我禮儀個; a guess still leans on a syllable typed out
    # of order (du3lc3 你好), on 校正記憶
    # (si3, taught there: si3xi3 你裡) and on a key typed twice (謝謝你) - findings #76 #77, #80)
    "ji3du3{DOWN}{DOWN}{DOWN}{ENTER}u6ek4{ENTER}du3lc3{ENTER}si3xi3{ENTER}vu,4vu,,4du3{ENTER}",
    "ji3du3{DOWN}{ENTER}u6ek4{ENTER}",  # (#61: the guess picked as shown kept, 我你一個 - when 你 is first in the list)
    # (findings #81-#83, #86, #87: 我你都; 814.2 as typed - 814 untaught by keys.json, digits out of order, 3.3.0 814都;
    # du3;e 你剛; ;e du3 剛你)
    "ji3du3.2 {ENTER}814.2 {ENTER}ji3814.2 {ENTER}du3;e {ENTER};e du3{ENTER}",
    # (#62: a rare short word after English starts a word with one of the tones other: el + ㄒㄧㄥ 高興; Kung fu stays as
    # it was, 七世 / 七是)
    "Codex el vu/ {ENTER}Kung fu g4xl3q/6u.3{ENTER}",
    ("su3;e {HOME}{RIGHT}" + "{DOWN}" * 35 + "{ENTER}{ENTER}") * 2 + "su3;e {ENTER}",
    ("e;e; {HOME}" + "{DOWN}" * 36 + "{ENTER}{ENTER}") * 2 + "e;e; {ENTER}",  # (e; back as typed, last of 36, twice)
    # 匹配 typed ㄆㄧ ㄆㄟˋ (ㄆㄧˇ in the dictionary): 注音自動校正 leaves ㄆㄟˋ (not 批判); 匹 picked: 匹配 learned
    "qu qo4{ENTER}qu qo4{HOME}{DOWN}2{ENTER}qu qo4{ENTER}",
    # a pick beside a character on its own, no word (重 + 繪): half a pick of the pair, a word the second time
    "cjo4{DOWN}1{ENTER}cjo4{DOWN}1{ENTER}y42u/4tj/6cjo4{DOWN}5{ENTER}y42u/4tj/6cjo4{DOWN}5{ENTER}"
    "y42u/4tj/6cjo4{ENTER}tj/6cjo4{HOME}{DOWN}2{ENTER}",
    # words the dictionary has with other tones (下載 is ㄗㄞˇ there): learned from a pick, and back
    "vu84y94{DOWN}3{ENTER}vu84y94{ENTER}vu84y94{DOWN}1{ENTER}vu84y94{ENTER}",
    "ji3vu84y94{DOWN}3{ENTER}vu84y94{ENTER}", "s83vu, {HOME}{DOWN}3{ENTER}s83vu, {ENTER}",
    # ... forgotten when picked back (巴西 -> 八西), and none beside a pick that makes a word (打工|作)
    "18 vu7{HOME}{DOWN}3{ENTER}18 vu7{HOME}{DOWN}3{ENTER}18 vu7{ENTER}", "283ej/ yji {HOME}{RIGHT}{DOWN}2{ENTER}ej/ yji {ENTER}",
    # 注音自動校正 and its memories (keys.json in AUTOCORRECT): a pick kept when 813 is picked as 把,
    # a learned reading not in an address, 代碼記憶 back as before
    "u.3813ek7cl3{LEFT}{DOWN}2{HOME}{RIGHT}{DOWN}1{ENTER}", "abc@si3.com si3{ENTER}", "mp3{DOWN}1{ENTER}mp3{ENTER}",
    "claude{ENTER}claude{ENTER}cla{TAB}", "Claude{ENTER}Claude{ENTER}cla{TAB}{ENTER}Cla{TAB}",
    "claude claude{ENTER}cla", "ji3claude{ENTER}ji3claude{ENTER}ji3cla{TAB}",
    "abcc12345678@example.com{ENTER}gmai", "gpt4 python3 don't{ENTER}gpt4 python3 don't{ENTER}don",
    "{CAPS}cla{CAPS}{TAB}", "claud{TAB}",
    # (a next character whose reading is the dictionary's only inside its word: the rest of the word)
    "ej93j0 {TAB}{ENTER}ej93j0 {TAB}{BACK}{ENTER}",
    "kaz{TAB}", "kazuma ", "su3kazuma{ENTER}", "KAZ{TAB}", "dd{DOWN}1", "1j8{HOME}{UP}{ENTER}{ENTER}1j8{DOWN}1", "cc{HOME}{UP}{ENTER}{ENTER}su3cc{DOWN}{ENTER}", "1j84{HOME}{UP}{ENTER}", "hello{HOME}{UP}", "ok{HOME}{UP}", "lol{HOME}{UP}", "187", "ji318", "2026 ", "5j", "OK{HOME}{UP}", "dd{HOME}{UP}",
    # an unfinished syllable back to its keys where it shows as zhuyin (preview zhuyin: ↓ and the bar have su,
    # this once: su is ㄋㄧ again after it); the other previews offer ㄋㄧ only
    "su{DOWN}2{ENTER}su3su{DOWN}", "su{HOME}{UP}{ENTER}{ENTER}su3su{ENTER}", "t{HOME}{UP}{ENTER}su3t{DOWN}{ESC}{ENTER}",
    "a{HOME}{UP}{ENTER}{ENTER}su3a{HOME}{RIGHT}{UP}{ENTER}{ENTER}", "{CAPS}su{CAPS}{HOME}{UP}{ENTER}{ENTER}",
    # (keys with a digit are no code of 代碼記憶 after two such picks: 1j is ㄅㄨ still; a punctuation key
    # after Chinese is offered neither way)
    "1j{DOWN}2{ENTER}1j{DOWN}2{ENTER}1j{ENTER}su31j{HOME}{RIGHT}{UP}{ENTER}{ENTER}1j{ENTER}su3cl3,{LEFT}{UP}{ESC}{DOWN}{ESC}{ENTER}",
    # keys put back as English from the bar (gj of 輸), then the syllable picked back from the bar: forgotten
    # (輸入 came out gj 入 for good); the bar's label trying the pick out forgets nothing
    "gj {HOME}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}gj bj4{HOME}{UP}{RIGHT}{ENTER}{ENTER}gj bj4{ENTER}gj {HOME}{UP}{ENTER}{ENTER}",
    "gj {HOME}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}gj bj4{HOME}{UP}{ENTER}{ENTER}gj bj4{ENTER}",
    "vup {HOME}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}{ENTER}vup ej/ s/6{HOME}{UP}{RIGHT}{ENTER}{ENTER}vup ej/ s/6{ENTER}vup {ENTER}",
    "vup {HOME}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}{ENTER}vup {HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}vup {ENTER}",
    # (an English word with keys right after it: gjbj4 is gj入, gj, - its own keys are the word forgotten)
    "gj {HOME}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}gjbj4{HOME}{UP}{ENTER}{ENTER}gjbj4{ENTER}gj {ENTER}",
    "gj {HOME}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}gj,{HOME}{UP}{ENTER}{ENTER}gj bj4{ENTER}",
    # 齊 picked before 一個 (typed ㄍㄜˋ, the dictionary's is ㄍㄜ˙) three times: no 齊一個 (星期一個 stays)
    ("ji3gji fu6u ek4xk7{HOME}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}" * 3) + "vu/ fu6u ek4{ENTER}",
    "su3{^,}cl3{^.}", "{^?}{^[}hello{^]}{^a}{^-}", "hello``", "hello`1", "abc~", "su3`{ESC}",
    # Ctrl + a mark and the symbol keyboard join the text being typed (#52): at the caret, Backspace right after takes
    # it back, the bar offers nothing on it, the words before it can still be picked (and are learned with Enter)
    "su3cl3{LEFT}{^,}ji3{ENTER}", "su3{^,}{BACK}cl3{ENTER}", "su3{^,}cl3{LEFT}{LEFT}{UP}{DOWN}{ESC}{ENTER}",
    "su3{^,}{HOME}{DOWN}{DOWN}{ENTER}{ENTER}su3{ENTER}", "hello{^,}world{^.}{ENTER}", "1234{^,}5{^,}{^.}{ENTER}",
    "ji3`{RIGHT} su3`f{ENTER}", "su3cl3{LEFT}`f{ENTER}", "vu0 cjo6ru8 vu3yl3{^,}y94fm4d042u04u/3{^.}{ENTER}",
    "gj{^,}bj4{ENTER}", "su3{^,}{ESC}cl3{ENTER}", "su3{^,}{HOME}{DOWN}2{ENTER}su3{ENTER}",
    "ji3ap7vu0 fm4t z04{^,}{LEFT}{LEFT}{LEFT}{DOWN}2{END}y94fm4d042u04u/3{ENTER}", "su3`f{BACK}cl3{ENTER}",
    "hello`{RIGHT} kazu{TAB}{ENTER}", "hello`{RIGHT} fu6u", "su3cl3{HOME}{DOWN}{^,}cl3{ENTER}",
    # (a pick after the caret stays, one across the mark is let go: /code-review)
    "ji3cl3{LEFT}{DOWN}2{HOME}{RIGHT}{^,}{ENTER}", "ji3ap7vu0 fm4t z04{LEFT}{LEFT}{DOWN}2{END}{LEFT}{^,}{ENTER}",
    "ji3ap7vu0 fm4t z04{LEFT}{LEFT}{DOWN}6{END}{LEFT}{^,}{ENTER}",
    # (the picks follow their keys: before the mark 一 turns English; what Tab replaced comes back only from before the
    # mark - code-reviewer)
    "theisu45k45k4{END}{LEFT}{LEFT}{DOWN}2{HOME}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{^,}{ENTER}",
    "n ul4{HOME}{DOWN}1{END}{TAB}{HOME}{RIGHT}{^,}{END}{BACK}{ENTER}",
    "n ul4{HOME}{DOWN}1{END}{TAB}{^,}{BACK}{BACK}{ENTER}",
    # (taking the mark out keeps the picks after it; 簡體輸出's picks follow their keys; a , before it is a mark - code-reviewer)
    "ji3cl3{LEFT}{DOWN}2{HOME}{RIGHT}{^,}{BACK}{ENTER}", "ji3cl3{LEFT}{DOWN}2{HOME}{RIGHT}{^,}{LEFT}{DEL}{ENTER}",
    "ji3ap7vu0 fm4t z04{LEFT}{LEFT}{DOWN}2{HOME}{RIGHT}{RIGHT}{^,}{BACK}{ENTER}",
    "{SC}su3bj03wu3{DOWN}1{HOME}{RIGHT}{^,}{ENTER}{SC}", "ji3,{^.}{ENTER}", "ji3cl3.{^?}{ENTER}", "ji3,`f{ENTER}",
    "ji3{ENTER},{^.}{ENTER}", "ji3{^,},{ENTER}", "ji3{^,},{^.}{ENTER}", "ji3`f,{ENTER}", "ji3`{RIGHT} ,{ENTER}",
    "ji3`1,{ENTER}", "hello`=,{ENTER}", "ji3`=,{ENTER}", "ji3`-.{ENTER}", "ji3=,{ENTER}",
    "g4{DOWN}{RIGHT}{RIGHT}{DOWN}{LEFT}{UP}{LEFT}{ESC}{ESC}", "g4{DOWN}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{PGDN}{PGUP}2",
    "u4{DOWN}{RIGHT}{PGDN}{PGDN}{PGDN}{PGDN}{PGDN}{PGDN}{PGDN}{RIGHT}{ENTER}{ENTER}", "fu,6{DOWN}{RIGHT}{RIGHT}{ENTER}",
    "/continue{ENTER}/continue{ENTER}/con{TAB}{ENTER}", "/usr/bin{ENTER}/usr/bin{ENTER}/us", "//comment{ENTER}",
    "hello {ENTER}a{LEFT}{UP}{ENTER}{ENTER}", "su{LEFT}{LEFT}{UP}{ENTER}{ENTER}", "sugata{LEFT}{UP}", "up{LEFT}{LEFT}{UP}{RIGHT}{ENTER}",
    "vu04{DOWN}3{ENTER}y94{DOWN}1{ENTER}vu04y94{ENTER}", "j4{DOWN}2{ENTER}cjo4{DOWN}1{ENTER}su3j4cjo4{ENTER}",
    "u {DOWN}5{ENTER}u {DOWN}5{ENTER}u d9 g3{ENTER}u ",
    "su3{DOWN}2{ENTER}su3{DOWN}2{ENTER}su3{DOWN}2{ENTER}vu,4vu,7su3{ENTER}su3gji {ENTER}ji394su3{ENTER}",
    "w8 {DOWN}2{ENTER}w8 {DOWN}2{ENTER}w8 {DOWN}2{ENTER}ji3ep w8 gji {ENTER}",
    "github.com/anthropics{ENTER}github.com/anthropics{ENTER}anth", "code.py okay? I love claude.{ENTER}",
    "su3cl3", "ji3ap7", "m/4googlen. ", "googlen. ", "done. ", "m/4done. {DOWN}1", "claudezp vu ",
    "claudefm4", "python3", "gpt4", "slack ", "104", "10{DOWN}4", "18 ", "18{ENTER}", "su3,", "su3,{ENTER}",
    "w96{TAB}{TAB}", "w96{RIGHT}", "internati{TAB}", "abc@example.com ", "abc{TAB}", "{CAPS}su3{CAPS}",
    "{CAPS}usb{CAPS} ", "`1", "`{TAB}{DOWN}{ENTER}", "~", "su3~cl3", "{FW}~{FW}", "y4u.6{ENTER}vu04vu;4{ENTER}ji3y4u.6{ENTER}", "su3{LEFT}{DOWN}2", "su3cl3{HOME}{DOWN}{DOWN}{ENTER}",
    "up {UNDO}", "up {DOWN}1", "look up ", "ssu3", "us3", "su3{BACK}", "su3cl3{BACK}{BACK}", "{#1}{#2}",
    "su3{#5}", "1", "1{DOWN}1", "Python寫", "su3 cl3!", "a\"b", "{FW}abc {FW}", "su3[", "{LB}", "you are 18",
    "ji3 m/4 google n. vu04", "ru,4ru,4", "5j/ ej/4 5j/ ej/4 ", "su3{DOWN}{PGDN}{PGUP}{DOWN}{DOWN}{ENTER}",
    "0 5j; pime103", "0 5j; pime103{LEFT}{DOWN}2", "0 5j; pime103{LEFT}{LEFT}{LEFT}{RIGHT}{RIGHT}{DOWN}1",
    "room104{LEFT}{DOWN}1", "m/4pime{#1}{#0}{#3}{DOWN}1", "m/4hello{DOWN}", "m/4pime103{DOWN}2{DOWN}1{DOWN}2{DOWN}{ESC}", "look up {DOWN}2{DOWN}1", "m/4pime103{DOWN}{PGDN}{DOWN}{DOWN}{DOWN}{ENTER}{LEFT}{LEFT}{DOWN}{ESC}{END}{DOWN}2{DOWN}",
    # (#68: Space picks nothing in the list, the grid or the bar; Esc takes back one box: the grid, then the list, then
    # the text; 快速填入 back to the symbol keyboard)
    "su3{DOWN}{DOWN} {ENTER}", "g4{DOWN}{RIGHT}{RIGHT} {ESC}{ESC}{ESC}", "ji3cl3{LEFT}{UP} {ESC}{ENTER}",
    "ji3` {ESC}q{ENTER}",
    "m/4pime103{DOWN}{PGDN}4", "m/4pime103{DOWN}{PGDN}4{LEFT}{LEFT}{DOWN}2", "m/4pime103{DOWN}{PGDN}4{DOWN}2{ENTER}",
    "m/4pime103{DOWN}2{DOWN}{PGDN}4{LEFT}{LEFT}{DOWN}2{DOWN}{PGDN}4",
    "m/4pime103{DOWN}2{LEFT}{LEFT}{DOWN}1", "m/4pime103{DOWN}2{LEFT}{BACK}", "m/4pime103{HOME}{DEL}a{RIGHT}{RIGHT}b",
    "su3cl3hello{LEFT}{LEFT}{BACK}x{END}{DOWN}", "abc def{HOME}{RIGHT}{DEL}{DEL}{LEFT}{DOWN}", "room104{LEFT}{LEFT}{LEFT}{DOWN}1", "pythong4", "hellog4", "workg4", "dog4", "fingersu ", "google,ji3",
    "python.ji3", "python3ji3", "e-mailji3", "well-knownji3", "user'sji3", "asdfji3", "2024", "ssu3", "gpt4",
    "su3cl3{LEFT}{UP}{RIGHT}{ENTER}", "su3cl3{LEFT}{UP}{ENTER}{UP}{ENTER}", "up {LEFT}{UP}{RIGHT}{RIGHT}{ENTER}",
    "m/4pime103{LEFT}{UP}{RIGHT}{ENTER}{UP}{ENTER}", "ji3187{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}su3", "youtube2; 5j/ ", "sugatau,4au04", "code-rev{TAB}", "code-revi{TAB} ", "user/pro{TAB}", "file_nam{TAB}", "e-mai{TAB}", "abc.inf{TAB}", "sugatau,4au04{LEFT}{LEFT}{LEFT}{UP}{ENTER}{ENTER}", "sugatau,4au04{LEFT}{LEFT}{LEFT}{LEFT}{UP}{RIGHT}{ENTER}", "pime103{LEFT}{LEFT}{UP}{ENTER}", "googlen. {LEFT}{LEFT}{LEFT}{UP}{ENTER}x", "hellou,4world {LEFT}{LEFT}{LEFT}{LEFT}{LEFT}{LEFT}{LEFT}{LEFT}{UP}{ENTER}", "rup wu0 u,4au04{LEFT}{LEFT}su3", "su3cl3{LEFT}ji3", "gogle {LEFT}{LEFT}{LEFT}{LEFT}o", "rup wu0 hk4g4g6yji4u,4au04{LEFT}{LEFT}{LEFT}{LEFT}{DOWN}{ENTER}x", "rup wu0 hk4g4g6yji4u,4au04{LEFT}{LEFT}{LEFT}{LEFT}{DOWN}3x", "sugatau,4au04{LEFT}{LEFT}{LEFT}{LEFT}{UP}{RIGHT}{ENTER}", "hellou,4", "1,000", "ji3,4", "[", "'su3", "=su3", "?", "(su3)", "su3[", "su3cl3ji3m/4google2; 5j/ 56vu/6setup.exea87?su3cl3ji3m/4google2; 5j/ 56vu/6setup.exea87?su3cl3ji3m/4google2; 5j/ 56vu/6setup.exea87?su3cl3ji3m/4google2; 5j/ 56vu/6setup.exea87?", "google2; 5j/ {LEFT}{LEFT}{LEFT}{LEFT}{UP}{ENTER}", "win10, ji3", "done; ", "python3; ", "ji3187{UP}{ESC}su3", "ji3187{UP}{RIGHT}x", "dog4{UP}1", "pime103{UP}{RIGHT} ", "su3cl3{LEFT}{LEFT}{DOWN}2", "su3cl3{LEFT}{UP}{LEFT}{ESC}{RIGHT}x",
    "1j4{DOWN}1{ENTER}1j4{DOWN}1{ENTER}1j4{DOWN}1{ENTER}1j4{DOWN}1{ENTER}1j4y.4{ENTER}1j4zp4{ENTER}",
    "1j42jo4{HOME}{DOWN}1{ENTER}1j42jo4{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}1j42jo4{ENTER}g3{DOWN}2{ENTER}d9 g3{HOME}{DOWN}2{ENTER}",
        "ej/ g4{DOWN}{ENTER}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}", "g4g6{DOWN}{ENTER}{ENTER}", "ej/ g4{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}",
    "rup wu0 {DOWN}{DOWN}{ENTER}{BACK}gj3{ENTER}", "rup wu0 {DOWN}{DOWN}{ENTER}{BACK}y3{ENTER}", "u4rup wu0 wu0 fu4{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{ENTER}{ENTER}",
    "gp6ak7{DOWN}{DOWN}{ENTER}{ENTER}gp6ak7{ENTER}", "rup wu0 {DOWN}{DOWN}{DOWN}{ENTER}{UNDO}{ESC}{ESC}", "1j42jo4{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{DOWN}{DOWN}{ENTER}{ENTER}1j42jo4{ENTER}",
    "rup wu0 {DOWN}{ENTER}{ENTER}rup wu0 {ENTER}", "1j42jo4{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}1j42jo4{ENTER}", "rup wu0 wu0 fu4{LEFT}{LEFT}{DOWN}{ENTER}{ENTER}",
    "su3cl3{DOWN}{DOWN}{ENTER}{ENTER}su3cl3{ENTER}", "rup wu0 wu0 fu4{HOME}{RIGHT}{DOWN}{DOWN}{ENTER}{ENTER}rup wu0 {ENTER}",
    "1j42jo4{HOME}{DOWN}1{ENTER}1j42jo4{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}{UNDO}{ESC}{ESC}1j42jo4{ENTER}",
    "m/4pime103{LEFT}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}{HOME}{RIGHT}{UP}{ENTER}", "m/4{#1}{#0}{#4}{DOWN}2", "ji3abc12345678@example.com ", "0 5j; pime103{HOME}{DOWN}{ESC}{END}{LEFT}{LEFT}{DOWN}",
    # typing memory: an e-mail typed once is offered (a URL is not); one letter put back as typed is not learned
    "qwmail@example.com{ENTER}qwm{TAB}{ENTER}", "https://example.com/abc {ENTER}htt{TAB}",
    "ji3{ENTER}t {HOME}{UP}{RIGHT}{ENTER}{ENTER}ji3{ENTER}t ",
    # numpad keys with the caret moved back: in at the caret
    "ji3u.3ek7{LEFT}{#1}{#0}{ENTER}", "abcd{LEFT}{LEFT}{#5}{BACK}{#6}{RIGHT}{#7}{ENTER}",
    "rup wu0 u,4au04{LEFT}{LEFT}{#3}{DOWN}", "ji3u.3ek7{HOME}{#9}{END}{#8}{LEFT}{LEFT}{BACK}{ENTER}",
    "ji3187{UP}{#5}{ENTER}", "ji3187{LEFT}{UP}{#5}{ENTER}",
    # an English word sent twice is English when the keys are all of it (mochi + 5p: mochi真)
    "mochi {ENTER}rup wu0 2k7mochi5p 2k7a06cl3t {ENTER}mochi {ENTER}rup wu0 2k7mochi5p 2k7a06cl3t {ENTER}",
    "Mochi {ENTER}Mochi {ENTER}mochi1o4{ENTER}mochia1o4{ENTER}", "mochi {ENTER}mochi {ENTER}mochi5p {LEFT}{UP}{ESC}{DOWN}",
    # ...and left alone by 注音自動校正 (↓: no 數 碩 蟀 for gjie), and no 注音文 on ↑
    "gjie{DOWN}{ESC}{ESC}gjie {ENTER}gjie {ENTER}gjie{DOWN}{ESC}{UP}{ESC}{ESC}",
    # ...sent the second time in the head of a long sentence: the picks after it stay on their keys
    "mochi {ENTER}mochi rup wu0 ji3cl3 mochi5p 2k7a06cl3t {LEFT}{LEFT}{DOWN}2" + "ji3cl3 " * 16 + "{ENTER}",
    # capitals, then zhuyin in lower case (PQC功能, UI上), a word going on in lower case (PDFs)
    "PQCej/ s/6{ENTER}UIg;4{ENTER}PDFs{ENTER}PDFsu3{ENTER}ji3ap7UIg;4{ENTER}",
    # ...an acronym that is no English word, then a first tone of letters alone, a tone digit, a syllable that
    # starts with a digit key (AMI新功能, AMI三個, API包括); a syllable of digits alone is a model's number
    "AMIvup ej/ s/6{ENTER}AIvup ej/ s/6{ENTER}AMIn0 ek4{ENTER}API1l dji4{ENTER}AMI5j/ jp6{ENTER}OK5 2l4xk7{ENTER}",
    "PS5 {ENTER}V8 {ENTER}COVID19 {ENTER}SQLite {ENTER}NVMe {ENTER}PDFtk {ENTER}JSONify {ENTER}IPsec {ENTER}UIgj {ENTER}",
    # a term that ends in one lower-case letter, or a digit and a letter, stays as typed; PS5 是
    "RNAi {ENTER}SQLi {ENTER}DeFi {ENTER}USDt {ENTER}dBu {ENTER}mmHg g4{ENTER}MP5k {ENTER}D2l {ENTER}ji3RNAi {ENTER}"
    "PS5 g4{ENTER}PS5 2k7{ENTER}APIu ek4{ENTER}API1l {ENTER}AMIu u;4{ENTER}AMIu 2u03{ENTER}dBu u;4{ENTER}USDt 2k7{ENTER}",
    # a capital right after an operator, then a syllable of one letter (A+B一樣, #30); Xu 樣 as typed
    "A+Bu u;42k7ej/ s/6{ENTER}A=Bu u;4{ENTER}A/Bu u;4{ENTER}A+Bu {ENTER}Xu u;4{ENTER}A+B1l dji4{ENTER}",
    # a syllable only the personal dictionary has: of a word of one character (蹦 ㄅㄧㄤˋ, 掰 ㄅㄞ˙ = 197)
    # it is typed, and 注音自動校正 knows it (1i;4); of a longer word only (the ㄅㄧㄤˇ of 電餅, the ㄉㄞ˙ of
    # 呆呆 = 297) it is one inside that word (after its syllables before it; the first, before its next
    # one: 餅噹), and elsewhere its keys stay as typed (有297個, 我1u;3); not finished yet too (電 + eu;)
    "29 297{ENTER}u.3297ek7{ENTER}297{ENTER}room 297{ENTER}296297{ENTER}29 {ENTER}297{ENTER}ep su3gji 29 297au/6wu0 {ENTER}",
    "1u;32; {ENTER}2841u;32u04{ENTER}2841u;3{ENTER}2u04eu;{ENTER}2u04eu;3cl3{ENTER}ji3eu;3{ENTER}eu;3{ENTER}",
    # (numbers after English though they are the word's keys; a word of three not typed to its end; ↓ after
    # such a syllable lists its word)
    "you are 29 297{ENTER}room 29 297{ENTER}ok 29 297cl3{ENTER}2841u;{ENTER}2841u;3{DOWN}{ESC}{ENTER}29 297{DOWN}{ESC}{ENTER}"
    "29 297{DOWN}{ENTER}{ENTER}2u041u;3{DOWN}{DOWN}{ENTER}{ENTER}su329 297{LEFT}{DOWN}{ESC}{ENTER}",
    "29 297{HOME}{UP}{ESC}{DOWN}{ESC}{RIGHT}{UP}{ESC}{DOWN}{ESC}{END}{BACK}{ENTER}29 297{LEFT}{BACK}{END}{ENTER}"
    "2u041u;3{LEFT}{UP}{ENTER}{ENTER}2u041u;3{HOME}{DEL}{ENTER}",
    "ji31u;4{ENTER}g41u;4xk7{ENTER}ji31i;4{ENTER}197{ENTER}u.3197ek7{ENTER}room 197{ENTER}",
    "2u041u;3{ENTER}ji3ap71u;3cl3{ENTER}1u;3{DOWN}{ESC}{ENTER}1i;3cl3{ENTER}"
    "ji3ap71u;3cl3{LEFT}{LEFT}{LEFT}{RIGHT}{UP}{ESC}{RIGHT}{BACK}{END}{ENTER}ji31u;3" + "ji3cl3 " * 22 + "{ENTER}",
    # a name picked right again and again (made-up ones, the first character a family name: 葉冠霆): the first
    # and the last picked with one between them (half of the name, a word the second time), typed again, after
    # other words; the second sentence taken back ({UNDO}: what it taught too)
    ("u,4ej04wu/6{END}{DOWN}" + "{DOWN}" * 5 + "{ENTER}{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}") * 2
    + "u,4ej04wu/6{ENTER}ji35l3u,4ej04wu/6{ENTER}u,4ej04wu/6gji cl3{ENTER}",
    "u,4ej04wu/6{END}{DOWN}{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "u,4ej04wu/6{END}{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{ENTER}{ENTER}{UNDO}{ESC}{ESC}u,4ej04wu/6{ENTER}",
    # ... the same picks where the first character is no family name (瀋家叡): the characters and the pairs
    # only; 林祤辰, where a pick changes the character after it
    "gp3ru8 bjo4{HOME}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "gp3ru8 bjo4{HOME}{RIGHT}{RIGHT}{DOWN}{ENTER}{HOME}{DOWN}{ENTER}{ENTER}gp3ru8 bjo4{ENTER}ji35l3gp3ru8 bjo4{ENTER}",
    "xup6m3tp6{HOME}{RIGHT}" + "{DOWN}" * 27 + "{ENTER}{ENTER}xup6m3tp6{HOME}{RIGHT}" + "{DOWN}" * 8 + "{ENTER}{ENTER}"
    "xup6m3tp6{HOME}{RIGHT}{RIGHT}" + "{DOWN}" * 7 + "{ENTER}{ENTER}xup6m3tp6{HOME}{RIGHT}{RIGHT}{DOWN}{ENTER}{ENTER}"
    "xup6m3tp6{ENTER}ji35l3xup6m3tp6{ENTER}",
    "xup6m3tp6{HOME}{RIGHT}{RIGHT}" + "{DOWN}" * 7 + "{ENTER}{HOME}{RIGHT}" + "{DOWN}" * 27 + "{ENTER}{ENTER}"
    "xup6m3tp6{ENTER}ji35l3xup6m3tp6{ENTER}",
    # 霆 picked twice in 蔣冠廷: 冠霆 is a word then, and with it the 蔣 just sent would read 獎 from then on
    # (長句選字加強 on): 蔣冠霆 is learned as it was sent, and comes by itself the third time
    "ru;3ej04wu/6{HOME}{RIGHT}{RIGHT}" + "{DOWN}" * 6 + "{ENTER}{ENTER}ru;3ej04wu/6{HOME}{RIGHT}{RIGHT}{DOWN}{ENTER}{ENTER}"
    "ru;3ej04wu/6{ENTER}ji35l3ru;3ej04wu/6{ENTER}ru;3ej04wu/6g4{ENTER}",
    # ... the first and the last of six picked (no word of six), every character picked (a word at once),
    # the name corrected back (forgotten)
    "gp3ru8 bjo4gp3ru8 bjo4{END}{LEFT}{DOWN}{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "gp3ru8 bjo4{HOME}{RIGHT}{DOWN}{DOWN}{ENTER}{HOME}{DOWN}{DOWN}{ENTER}{END}{LEFT}{DOWN}{DOWN}{ENTER}{ENTER}"
    "gp3ru8 bjo4{HOME}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}gp3ru8 bjo4{ENTER}",
    # 自訂詞彙 (#13): typed to its start - letters and digits 1, Chinese characters 2, 3 in all - the Tab hint is the
    # rest of the word whole and Tab writes it as written there; keys compared, not what is shown; the most taken
    # with Tab first (taken twice below: PQC功能 before PQC技法的ABC功能 from then on); typed whole it stays as typed
    "PQC{TAB}{ENTER}pqc{TAB}{ENTER}PQ{TAB}{ENTER}AIej/ {TAB}{ENTER}8 Q{TAB}{ENTER}5Gg.3{TAB}{ENTER}284ej3{TAB}{ENTER}",
    "PQCru4{TAB}{ENTER}PQCx{TAB}{ENTER}ji3ap7PQC{TAB}{ENTER}PQC{TAB}{BACK}{BACK}{ENTER}xPQC{TAB}{ENTER}",
    "PQCej/ s/6{ENTER}PQCej/ s/6{ENTER}PQC{DOWN}{ESC}{TAB}{ENTER}pqcej/ s/6{ENTER}New{TAB}{ENTER}qm8 {TAB}{ENTER}",
    "kaz{TAB}{ENTER}KAZ{TAB}{ENTER}{CAPS}kaz{TAB}{CAPS}{ENTER}{CAPS}pqc{TAB}{CAPS}{ENTER}iph{TAB}{ENTER}",
    "q9 vmp {TAB}{ENTER}284{TAB}{ENTER}284ej3{HOME}{RIGHT}{DOWN}{DOWN}{ENTER}{TAB}{ENTER}",
    # ...over a character picked or 注音 taken from the bar in what is typed: written as it is all the same
    "PQCru4{DOWN}{DOWN}{DOWN}{ENTER}{TAB}{ENTER}PQCru4{LEFT}{UP}{ENTER}{END}{TAB}{ENTER}"
    "pqc{HOME}{UP}{ENTER}{END}{TAB}{ENTER}aiej/ {DOWN}{DOWN}{ENTER}{TAB}{ENTER}",
    # a word whose 注音 is none (？ from 框選查詢) is no hint
    "ji3ap7{TAB}{ENTER}tp6{TAB}{ENTER}",
    # characters' names (#14): a part of one shown as written (艾連 picked over 愛憐) leads to the rest with Tab,
    # remembered the next time; Tab and Backspace; 竈門 -> 炭治郎; letters (蒙其 -> ·D·魯夫); 我愛 of 我愛羅 and 時光 (a
    # word of the dictionary) lead to none; the whole name picked from the list gets its ·, and the list ends
    # with the names a part starts
    "94xu06{HOME}{DOWN}{DOWN}{ENTER}{END}{TAB}{ENTER}94xu06{TAB}{ENTER}94xu06{TAB}{BACK}{BACK}{BACK}2k7{ENTER}",
    "yl4ap6{TAB}{ENTER}a/6fu6{HOME}{DOWN}{ENTER}{END}{TAB}{ENTER}ji394{TAB}{ENTER}g6ej; {TAB}{ENTER}",
    "94xu06u,4d83{HOME}{DOWN}{ENTER}{ENTER}94xu06{HOME}" + "{DOWN}" * 48 + "{ENTER}{ENTER}g6ej; {HOME}{UP}{ENTER}",
    # (review 2026-11-13) the whole name picked keeps what follows as shown (艾連·葉卡和三立, not 河); typed over
    # a · (洛琪希米格路迪亞 + Tab, 艾連葉 picked as 艾連·葉卡): every · written; the bar at a · offers nothing
    "94xu06u,4d83ck6n0 xu4{HOME}{DOWN}{ENTER}{ENTER}xji4fu6vu au3ek6xj42u6u83{TAB}{ENTER}"
    "94xu06u,4{HOME}" + "{DOWN}" * 45 + "{ENTER}{ENTER}94xu06{TAB}{LEFT}{LEFT}{LEFT}{UP}{ENTER}{ENTER}",
    # ...and any start of 2+ characters of a name in the list, people's too (我愛 -> 我愛羅, 田馥 -> 田馥甄)
    "ji394{HOME}" + "{DOWN}" * 40 + "{ENTER}{ENTER}wu06zj4{HOME}" + "{DOWN}" * 30 + "{ENTER}{ENTER}",
    # the candidate list's keys and arrows (#23; 1234qweras and a grid in the last settings): a key picks its place,
    # keys not in the set do nothing, the grid's arrows across rows and pages
    "u4{DOWN}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}{DOWN}{DOWN}{UP}{LEFT}{ENTER}u4{DOWN}{PGDN}s{ENTER}"
    "u4{DOWN}Q5z{ESC}{ENTER}u4{DOWN}{RIGHT}{RIGHT}{LEFT}w{ENTER}",
    # 快速填入 (#21): ` then Space opens it, ↑↓ Enter send one, letters and digits narrow it (whatever the case),
    # Backspace, Esc; while typing (sent with what was typed); moved in the symbol keyboard, Space is a symbol
    "` {DOWN}{DOWN}{UP}{DOWN}{ENTER}` em{ENTER}` NAME2{ENTER}` x{BACK}{BACK}{BACK}` {ESC}{ENTER}"
    "ji3` {ENTER}ji3` {ESC}{ENTER}`{RIGHT} `1` z{ENTER}"
    # (a numpad digit narrows it, also while typing; Ctrl + a mark closes it)
    "ji3` em{#1}{ENTER}` {^,}ji3` {^.}",
    # the particles of everyday talk, and the keys next to them
    "cl3xji7{ENTER}2jo4u,7{ENTER}c9 su3cl3{ENTER}i7 97 o7 core i7 {ENTER}",
    # (#47) 不 / 一 typed in their own tone: the next character from the words the dictionary writes with the changed
    # one (不是), two changed in one word (一年一度, 天不怕地不怕), three homophones picked 8 / 3 / 1 times (imported)
    "1j4{TAB}{ENTER}u {TAB}{ENTER}u su06u 2j4{ENTER}wu0 1j4q842u41j4q84{ENTER}g4m/4{ENTER}g4m/4{DOWN}{ENTER}",
    # the symbol keyboard (#49): Enter the cursor's symbol, Space a space (first: 快速填入), Backspace; with
    # 符號鍵盤選完不關 it stays open (text being typed first, Backspace deleting from it), Esc closes it
    # (Esc after the first Backspace: in the stay-open setting it leaves the keyboard open - code-reviewer)
    "`as{RIGHT}{ENTER} f{ESC}` {ESC}`{BACK}{ESC}ji3`{BACK}a s{ESC}su3`{RIGHT}{RIGHT} {ESC}su3j`{BACK}a{ESC}",
    # (#51) a syllable 注音自動校正 swapped: what the keys typed among its characters by the sentence (寄 6th), other tones too
    "ji3ru0320 ru4ek7u.6ru04{LEFT}{LEFT}{LEFT}{LEFT}{DOWN}6{ENTER}5k1u0 {HOME}{DOWN}{PGDN}{PGDN}2{ENTER}w961o3g4vu04u4fm "
    "{HOME}{RIGHT}{RIGHT}{RIGHT}{DOWN}{PGDN}4{ENTER}",
    # (#42) the character usually right after an English word (data/after_english.txt: T恤, CP值; with a space between
    # as usual), the bar's 值 for CP56 picked twice (CP56 alone is CP值 from then on; not CP567 nor cp56), then put
    # back as typed twice (CP56 again; keys.json has CP→56); not inside an address or before a capital (www.CP56.com,
    # CP56X; . / as ㄡ ㄥ are no address: 又CP值); 續 picked after T: once T恤 still, twice the table is left out for that syllable (T續)
    "Tvm4 T vm4 ji3buy5k4Tvm4{ENTER}CP56cp3el {ENTER}CP56{HOME}{RIGHT}{RIGHT}{UP}{ENTER}{ENTER}"
    "CP56{HOME}{RIGHT}{RIGHT}{UP}{ENTER}{ENTER}CP56{ENTER}CP567{ENTER}cp56{ENTER}www.CP56.com {ENTER}CP56X{ENTER}u.4CP56{ENTER}"
    "Tvm4{DOWN}1{ENTER}Tvm4{ENTER}Tvm4{DOWN}1{ENTER}Tvm4{ENTER}"
    "CP56{HOME}{RIGHT}{RIGHT}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}CP56{HOME}{RIGHT}{RIGHT}{UP}{RIGHT}{RIGHT}{ENTER}{ENTER}"
    "CP56{ENTER}",
    # (#54) a remembered address completed in the case typed, the one that starts as typed first; Chinese gets Chinese
    # hints (居 + a06, a06 alone), a remembered address's start is English (a063), a063e is not (蠻3個)
    "A06312345@example.org{ENTER}a063{TAB}{ENTER}A063{TAB}{ENTER}a063{TAB}{ENTER}rm a06{TAB}{ENTER}a063ek7{ENTER}"
    "a06{TAB}{ENTER}",
    # (#54) two that differ after the part typed: the one that starts as typed, even used less (school 3, Abcd...example
    # 2: Abc is example); a numpad digit is no text's start (我1蠻3); the A typed with Caps Lock counts as shown (example)
    "Abcd1234@example.com{ENTER}Abcd1234@example.com{ENTER}abcd1234@example.net{ENTER}abcd1234@example.net{ENTER}"
    "abcd1234@example.net{ENTER}Abc{TAB}{ENTER}abc{TAB}{ENTER}A06312345@example.org{ENTER}ji3{#1}a063{ENTER}"
    "{CAPS}a{CAPS}bc{TAB}{ENTER}",
    # (#52) a word starts after a mark typed after Chinese (Ctrl + :, the , key): the address's start is English, its
    # completion offered; Chinese after it is Chinese (我：蠻); not after a mark inside English (abc.蠻3)
    "A06312345@example.org{ENTER}ji3{^:}a063{TAB}{ENTER}ji3,a063{TAB}{ENTER}ji3{^:}a06{TAB}{ENTER}abc.a063{TAB}{ENTER}"
    "ji3{^,}{^:}a063{ENTER}",
    # (#57) a syllable picked from the bar keeps the character the bar showed: 我 after it (又gp赤我, it came out 又gp斥我);
    # deleting it ends the keep (又gt4我); typing before it too, like a pick from the list; a word the syllables after it
    # make with it comes (the user 2026-11-19, B: 又gp業 + 面 is 又gp頁面, 面 deleted: 又gp業; 又gp赤 + 膀 is 又gp翅膀)
    "u.4gpt4{LEFT}{LEFT}{UP}{ENTER}{END}ji3{ENTER}u.4gpt4{LEFT}{LEFT}{UP}{ENTER}{END}{BACK}{BACK}t4ji3{ENTER}"
    "u.4gpt4{LEFT}{LEFT}{UP}{ENTER}{HOME}ji3{END}ji3{ENTER}u.4gpu,4{LEFT}{LEFT}{LEFT}{UP}{ENTER}{END}au04{BACK}u04{BACK}"
    "au04{ENTER}u.4gpt4{LEFT}{LEFT}{UP}{ENTER}{END}1;3ji3{ENTER}",
    # (#57) a pick after the word took it looks at what is shown: 頁 stays (麵 for 面: 又gp頁麵; the bar's a驗: 又gp頁a驗)
    "u.4gpu,4{LEFT}{LEFT}{LEFT}{UP}{ENTER}{END}au04{DOWN}{RIGHT}{ENTER}{ENTER}"
    "u.4gpu,4{LEFT}{LEFT}{LEFT}{UP}{ENTER}{END}au04{LEFT}{UP}{RIGHT}{ENTER}{ENTER}"
    # (...only a character written alone there: 咖 of 咖哩 is no ㄍㄚ alone, a pick for ㄌㄧˇ brings 嘎 back, no zhuyin)
    "u.4gpe8 {LEFT}{LEFT}{LEFT}{UP}{ENTER}{END}xu3{DOWN}{RIGHT}{ENTER}{ENTER}",
    # (#105) a pick joining characters on their own into a word of the dictionary is learned (選｜自, 字 picked: 選字 from
    # then on; 自 picked back once: what is written without it, forgotten at once); any length (定影業, 液 picked: 定影液);
    # a half pick still kept is renewed when sent as the memory had it
    "vm03y4{LEFT}{DOWN}2{ENTER}vm03y4{ENTER}vm03y4{LEFT}{DOWN}2{ENTER}vm03y4{ENTER}"
    "2u/4u/3u,4{LEFT}{DOWN}5{ENTER}2u/4u/3u,4{ENTER}1j3y4{LEFT}{DOWN}2{ENTER}1j3y4{ENTER}",
    # (#104) ㄉ picked right after 好 is learned with it (好ㄉ under ㄏㄠˇ-~ㄉ): 好2 + space reads as 好ㄉ from then on, 好2
    # without the space as ever; ↓ there picks the 2 back and forgets it; 2 + space offers ㄉ with ↓, and 2 alone does once ㄉ
    # was picked before; from the bar after a space the space goes with it; letters (好x + space: 好ㄌ) and punctuation keys
    # (好, + space: 好ㄝ) the same; a rare one (ㄓ, 好5 + space read as 之) after three picks
    "cl32{DOWN}5cl32{ENTER}cl32 {ENTER}cl32 {DOWN}1{ENTER}cl32 {ENTER}2 {DOWN}12{DOWN}1"
    "cl32 {LEFT}{UP}{ENTER}{ENTER}cl32 {ENTER}2 {LEFT}{LEFT}{UP}{ENTER}{ENTER}"
    "cl3x{DOWN}5cl3x {ENTER}cl3x{ENTER}cl3x {DOWN}1{ENTER}cl3a {DOWN}1cl3a {ENTER}"
    "cl3,{LEFT}{UP}{ENTER}{ENTER}cl3, {ENTER}cl3, {DOWN}1{ENTER}"
    "cl35 {LEFT}{UP}{ENTER}{ENTER}cl35 {ENTER}cl35 {LEFT}{UP}{ENTER}{ENTER}cl35 {LEFT}{UP}{ENTER}{ENTER}cl35 {ENTER}"
    "cl35 {DOWN}1{ENTER}cl35 {ENTER}",
    # (#104 findings #327 #328 #329: ↓ ㄉ at the end of 好2 我好2 learns once the 好2 before it went out as shown; picked
    # back, the 好ㄉ before it stays and it is forgotten when sent - not if deleted first or left with Esc; 好ㄚ learned, a
    # character picked for 我 stays when the 好ㄚ after it goes back, and the bar's label on it is what the pick gives)
    "cl32 ji3cl32{DOWN}5cl32 ji3cl32 {DOWN}1{ENTER}cl32 {ENTER}cl32{DOWN}5cl32 {DOWN}1{BACK}{BACK}{ENTER}"
    "cl32 {DOWN}1{ESC}{ESC}cl32 {ENTER}cl38{DOWN}5cl38 ji3{DOWN}2cl38 {DOWN}1{ENTER}cl38{DOWN}5cl38 ji3{LEFT}{LEFT}{UP}"
    "{ENTER}{ENTER}cl38 {ENTER}",
    # (#104 自訂詞彙: 很好ㄉ after 很好 only, 我ㄏㄏ from cc + space, the rare 共ㄓ at once; picked back, the keys this once)
    "cp3cl32 {ENTER}cl32 {ENTER}ji3cc {ENTER}ji3cc{ENTER}ej/45 {ENTER}ej/45 {DOWN}1{ENTER}ej/45 {ENTER}cp3cl32 {LEFT}{UP}{ENTER}{ENTER}cp3cl32 ji3cc ej/45 {ENTER}",
    # (#104 findings #331 #332: typed before a learned 好ㄉ it reads on (好好ㄉ) and stays learned; 個人詞庫's 醬ㄗ writes 醬)
    "cl32{DOWN}5cl32 {LEFT}cl3{ENTER}cl32 {ENTER}ru;4y {ENTER}ru;4{ENTER}",
    # (#97, the user 2026-11-29: a closing key right after its opening bracket - the caret between, the closing key again
    # past it; "" too; nested; Backspace right after takes it back; not right after as ever; from the symbol keyboard)
    "cl3[]ji3]{ENTER}cl3(){ENTER}cl3\"\"ji3\"{ENTER}cl3[[]]]{ENTER}cl3[]{BACK}{ENTER}cl3[ji3]{ENTER}cl3`g`hji3{ENTER}cl3`t`y{ENTER}",
    # (#97 findings #334 #335 #341 and Backspace between a pair (the user 2026-11-29): \"\" after romaji (中日混打),
    # [] then [ ] inside, (len( Tab edited then ) ), Backspace in an empty pair and on an inner opener)
    "\"\"kore\"{ENTER}watasi\"\"kore\"{ENTER}cl3[][]ji3{ENTER}cl3(len({TAB}x{BACK}));{ENTER}cl3[]{BACK}{ENTER}cl3[][{BACK}{BACK}{ENTER}",
    # (#104 findings #336 #340 and 注音 written for the whole word: 醬ㄗ's 醬 goes with the word deleted, stays with a pick;
    # AMI新功能 (AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ) by Tab, 你ㄋ (ㄋㄧˇㄋ) read at once)
    "ru;4y {BACK}xji4{ENTER}ru;4y {DOWN}1{ENTER}AMI{TAB}{ENTER}su3s {ENTER}",
    # (#97 findings #346 #350: Backspace in an empty pair after romaji (中日混打) takes only the pair - nothing typed in it,
    # a key typed and deleted, a key left -, and with the symbol keyboard kept open (符號鍵盤選完不關))
    "watasi[{TAB}{BACK}{ENTER}watasi[{TAB}k{BACK}{BACK}{ENTER}watasi[{TAB}kore{BACK}{ENTER}kore watasi[{TAB}{BACK}{ENTER}cl3`gh{BACK}{ESC}{ENTER}",
    # (findings #339 #349 #347 #348: 「→『 remembered, then the ] key before Ctrl+]'s 」 after 我 (中日混打); a pick before
    # 醬ㄗ leaves 醬 to the word - 落 typed for its ㄗ: 降落; 他ㄚ written ㄊㄚ and 西ㄚ written ㄒㄧ ㄚ read at once)
    "su3{^[}{LEFT}{DOWN}2{ENTER}su3{^[}{LEFT}{DOWN}2{ENTER}kore{^]}{LEFT}ji3]{ENTER}su3ru;4y {HOME}{DOWN}2{END}{BACK}xji4{ENTER}w8 8 {ENTER}vu 8 {ENTER}ru8 8 {ENTER}",
    # (#108: a run of one syllable set apart by spaces or marks counts a pick in full once picked STRONG_PICKS times
    # (findings #362) - 唉 picked 5 times where 埃 is shown (a pick of what is shown counts nothing: findings #365), then
    # 唉 恨拳頭, 唉,恨, 恨拳頭 唉 and 唉 OK (English at the edge); (唉) alone, 埃 OK 我 (Chinese beyond the English) and
    # 埃OK (English right after it) as without it; {RESET}: the picks stay here)
    "9  cp4{HOME}{DOWN}4{ENTER}" + "9  cp4{HOME}{DOWN}1{ENTER}" * 4 + "9  cp4fm06w.6{ENTER}9 ,cp4{ENTER}(9 ){ENTER}"
    "cp4fm06w.6 9 {ENTER}9  OK{ENTER}9  OK ji3{ENTER}9 OK{ENTER}{RESET}",
    # (#104 findings #427 #428: 標點記憶 ，→、 then 好ㄝ learned and Japanese sent (中日混打) - the , after 好 is on the Chinese
    # side, so ↓ on 好, + space offers 、 where 標點跟著前面的字 makes it ， (the last 中日混打 setting) and the pick gives
    # what it offers, not the key as typed, sent as remembered (標點記憶 used today); #429: picked back then swapped from
    # its row, one pick from its default; #430: a character typed before a mark swapped from its row leaves 好ㄝ learned;
    # then ， picked twice)
    "su3{^,}{LEFT}{DOWN}2{ENTER}su3{^,}{LEFT}{DOWN}2{ENTER}cl3,{LEFT}{UP}{ENTER}{ENTER}watasi{ENTER}cl3, {DOWN}1{ENTER}"
    "cl3,{LEFT}{UP}{ENTER}{ENTER}cl3, {DOWN}1{DOWN}2{ENTER}cl3,{LEFT}{UP}{ENTER}{ENTER}ji3, {DOWN}2{LEFT}{LEFT}cl3{ENTER}"
    "cl3, {ENTER}su3{^,}{LEFT}{DOWN}2{ENTER}su3{^,}{LEFT}{DOWN}2{ENTER}",
    # (#115: a key next to one of a syllable's pressed with it - 注音自動校正 on: 你好 before or after the c of ㄏ and inside
    # the syllable, 我x老師 kept as typed (the gate of 2026-12-03: 我好 and 我老 no word), a digit (有4個), a space and English left as typed, nothing beside it; ↓ on it
    # and a pick, Backspace into it; with the setting off, as typed)
    "su3xcl3{ENTER}su3cxl3{ENTER}su3ckl3{ENTER}ji3xcl3g {ENTER}u.34ek7{ENTER}su34cl3{ENTER}su3 cl3{ENTER}"
    "su3xcl3 excel{ENTER}xcl3{ENTER}su3xcl3{DOWN}{DOWN}{ENTER}su3xcl3{LEFT}{BACK}{ENTER}ji3xcl3g {LEFT}{DOWN}2{ENTER}"
    # (findings #438 before the gate of 2026-12-03: 看a片 put back as typed twice, then typed again - since the gate 看a片
    # is not guessed, so these keys type it as typed; the put-back path is 大x海's, below)
    "d04aqu04{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}"
    "d04aqu04{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}d04aqu04{ENTER}",
    # (#115 findings #440: 郝 picked on xcl3 - nothing picked before it, so 郝 is second in ↓ - then g + space: 你郝師)
    "su3xcl3{DOWN}{DOWN}{ENTER}g {ENTER}",
    # (#115 the gate the user chose 2026-12-03: 大x海 eaten, letters typed on purpose kept, nothing right after English,
    # no reading out of order - findings #439, #443; 大x海 put back as typed twice, findings #438)
    "284xc93{ENTER}d04aqu04{ENTER}ji3g4bvu/6{ENTER}cp3qw06{ENTER}ji3lpsu3{ENTER}ji3pasu3{ENTER}ji3olsu3{ENTER}"
    "d04d04w8 2k7alexaq96au/6{ENTER}",
    # (#115 round five: a key next to the right one before a key left out - 我g學, and 我ai學 whose aiv reads ㄇㄛ - not
    # guessed; English typed on before a Type I; 大x海 put back as typed twice then typed again, findings #438)
    "ji3gvm,6{ENTER}ji3aivm,6{ENTER}m/4aivm,6{ENTER}ji3apvm,6{ENTER}ji3si3ckl3{ENTER}testckl3su3cl3{ENTER}"
    "284xc93{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}284xc93{DOWN}{DOWN}{DOWN}{DOWN}{DOWN}{ENTER}{ENTER}284xc93{ENTER}",
    # (#115 c_en, the user's choice 2026-12-03: two letters in the English list before a syllable never guessed -
    # 我uil4, 我apl6; others only with a word - 我ai以 stays; uppercase letters too)
    "ji3uil4{ENTER}ji3apl6{ENTER}ji3aiu3{ENTER}ji3aiu4{ENTER}ji3UIl4{ENTER}ji3apl6xu4{ENTER}",
]

PUNCT = list(",.;?!:\"'[]()<>-_=+/\\|@#$%^&*")


def readings_pool(lexicon):
    """Common phrases with their readings."""
    pool = []
    for reading, lst in lexicon.entries.items():
        for phrase, score in lst[:2]:
            if score > -5.5 and len(phrase) == reading.count("-") + 1:
                pool.append(reading.split("-"))
    return pool


def random_case(rng, pool, english):
    parts = []
    for _ in range(rng.randint(1, 7)):
        r = rng.random()
        if r < 0.55:
            parts.append("".join(reading_to_keys(s) for s in rng.choice(pool)))
        elif r < 0.68:
            w = rng.choice(english)
            if rng.random() < 0.2:
                w = w.capitalize()
            parts.append(w + (" " if rng.random() < 0.6 else ""))
        elif r < 0.73:
            parts.append(rng.choice(PUNCT))
        elif r < 0.77:
            parts.append(str(rng.randint(0, 3000)) + rng.choice(["", " ", "."]))
        elif r < 0.85:
            parts.append(rng.choice(["{DOWN}", "{DOWN}{DOWN}", "{UP}"]) + rng.choice(["1", "2", "3", " ", "{ENTER}",
                                                                                 "{ESC}", "{RIGHT}2", "{PGDN}1"]))
        elif r < 0.89:
            parts.append(rng.choice(["{TAB}", "{RIGHT}", "{LEFT}", "{HOME}", "{END}", "{BACK}", "{STAB}", "{DEL}", "{CTRL_BACK}",
                                     "{LEFT}{UP}{ENTER}", "{LEFT}{UP}{RIGHT}{ENTER}", "{UP}{RIGHT}{ENTER}", "{UP}{RIGHT}{RIGHT}{RIGHT} ", "{LEFT}{LEFT}{UP}{RIGHT}{RIGHT} "]))
        elif r < 0.91:
            parts.append(rng.choice(["{ENTER}{UNDO}", "{ENTER}", "{ESC}", "{CAPS}", "{FW}", "{RESET}",
                                     "addr{DOWN}1", "sig", "su3cl3{DOWN}", "ㄏㄨㄚˊ", "ji3w96j0 {DOWN}1", "w96j0 2k7{DOWN}", "dp32k6ru {DOWN}1", "kfc{DOWN}",
                                     "si3cl3a87", "cl3817", "su3xl3a87{LEFT}{LEFT}{DOWN}", "u.3813ek7",
                                     "si3{DOWN}1", "817{DOWN}{END}{ENTER}", "rup qu0 {LEFT}{DOWN}",
                                     "mp3{DOWN}1", "ps4{LEFT}{UP}{RIGHT}{RIGHT}{RIGHT}{ENTER}", "h264g4{LEFT}{LEFT}{UP}{ENTER}"]))
        elif r < 0.93:
            parts.append("`" + rng.choice(["1", "q", "{TAB}x", "{DOWN}{RIGHT} ", "{ESC}", "{PGUP}{ENTER}"]))
        elif r < 0.95:
            parts.append("{#" + rng.choice("0123456789+-*/.") + "}")
        else:
            keys = "".join(rng.choice("abcdefghijklmnopqrstuvwxyz1234567890,./;- ") for _ in range(rng.randint(1, 8)))
            parts.append(keys)
    return "".join(parts)


# settings tried in turn (the user's own dictionary is there for all of them)
CONFIGS = [
    {},
    {"autocorrect": True, "preview": "zhuyin", "punctuation": "full", "space": "full"},
    {"full_width": True, "completion": False, "remember_words": False, "cand_per_row": 9},
    {"import_memory": 1,  # a backup restored (備份與還原): IMPORTED is merged before typing
     "symbols_stay_open": True},  # (符號鍵盤選完不關, #49: not a config of its own - /code-review; not with the one
                                  # alone with full-width marks and spaces: keys after an open keyboard are symbols)
    {"autocorrect": True},  # 注音自動校正
    {"long_sentence": False},  # 長句選字加強 off ({} above: on, the default)
    {"long_sentence": False, "autocorrect": True,  # 注音自動校正 with the dictionary alone (#60: a pick undoing a swap)
     "punct_follow": True},  # (標點跟著前面的字, #112: its widths as they come - full after Chinese, half after English)
    {"cand_keys": "1234qweras", "cand_layout": "grid",  # other candidate keys, a grid (#23)
     "no_quick_fill": True,  # (not a setting: no quick_fill.json, so 快速填入 lists its samples, #33)
     "custom_symbols": True},  # (not a setting: SYMBOLS as symbols.json, 符號鍵盤自訂 #69)
    {"simplified": True},  # 簡體輸出 (#32): shown and sent in Simplified characters, its memory in user_simplified.json
    {"seed_user": 1,  # (not a setting: SEEDED_USER as user.json before typing) 記憶清單 (#65): rows deleted while the
     "autocorrect": True,  # engine was off go when it starts - each kind once; typing after shows them gone
     "forget_list": [{"id": 1, "kind": "pick", "key": "ㄋㄧˇ", "value": "妳"},
                     {"id": 2, "kind": "word", "key": "python", "value": ""},
                     {"id": 3, "kind": "email", "key": "a@example.com", "value": ""},
                     {"id": 4, "kind": "correction", "key": "si3", "value": "ㄋㄧˇ"},
                     {"id": 5, "kind": "english", "key": "mp3", "value": ""},
                     {"id": 6, "kind": "bogus", "key": "x", "value": ""},
                     {"id": 7, "kind": "ja_pick", "key": "はし", "value": "箸"},  # (ja_pick: #36 plan 7)
                     {"id": 8, "kind": "zh_fragment", "key": "ㄏㄠˇ-ㄌㄚˋ", "value": "好辣"},  # (#80)
                     {"id": 9, "kind": "context", "key": "ㄘㄜˋ-ㄕˋ|時可", "value": "測是"}, "garbage"]},  # (#98)
    {"lm_context": False,  # 接續前文選字 off ({} above: on, the default; #37)
     "punct_follow": True, "punct_after_zh": "half", "punct_after_en": "full"},  # (#112 the other way round: a@b.com stays)
    {"ja_mixed": True},  # (not a setting: 中日混打, #36 - the letters read as romaji and shown as Japanese)
    {"ja_mixed": True, "ja_lm": False},  # (...with the Japanese 長句選字加強 off: no rescoring, #36 plan 7)
    {"ja_mixed": True, "ja_lm_context": False, "punct_follow": True, "punct_after_ja": "half"},  # (...and its 參考剛送出的字 off: no Japanese sent before, #89)  # (#112: 、。？！ as , . ? !)
    # 選字模型 (#41), each tier twice (the spec: its default and 接續前文選字 off); its default here reads 64 characters,
    # plus with 注音自動校正 on too, so the order check reads 64 as well (a tier without its file uses light's model)
    {"lm_model": "plus", "lm_context_len_plus": 64, "autocorrect": True},
    {"lm_model": "plus", "lm_context": False},
    {"lm_model": "max", "lm_context_len_max": 64},
    {"lm_model": "max", "lm_context": False},
]
DICTIONARY = {
    "words": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["史芸", "ㄕˇㄩㄣˊ"], ["好", "ㄏㄠˇ"], ["ㄎㄎ", ""], ["Kazuma", ""],
              ["很好ㄉ", "ㄏㄣˇ ㄏㄠˇ"], ["我ㄏㄏ", "ㄨㄛˇ"], ["共ㄓ", "ㄍㄨㄥˋ"], ["醬ㄗ", "ㄐㄧㄤˋ"],  # (#104: Chinese + 注音文)
              ["AMI新功能", "AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ"], ["你ㄋ", "ㄋㄧˇㄋ"],  # (#104: 注音 written for the whole word)
              ["他ㄚ", "ㄊㄚ"], ["西ㄚ", "ㄒㄧ ㄚ"],  # (#104 findings #348: of 他 alone; a first-tone syllable, a space)
              ["家ㄚ", "ㄐㄧㄚㄚ"],  # (findings #354: the whole word with no space - no syllable ㄐㄧㄚㄚ, so 家 is ㄐㄧㄚ)
              ["哲宇", "ㄓㄜˊ ㄩˇ"], ["蹦", "ㄅㄧㄤˋ"], ["電餅", "ㄉㄧㄢˋ ㄅㄧㄤˇ"], ["掰", "ㄅㄞ˙"],
              ["呆呆", "ㄉㄞ ㄉㄞ˙"], ["餅噹", "ㄅㄧㄤˇ ㄉㄤ"], ["大餅店", "ㄉㄚˋ ㄅㄧㄤˇ ㄉㄧㄢˋ"], ["電講", "ㄉㄧㄢˋ ㄍㄧㄤˇ"],
              ["PQC技法的ABC功能", "ㄐㄧˋ ㄈㄚˇ ㄉㄜ˙ ㄍㄨㄥ ㄋㄥˊ"], ["PQC功能", "ㄍㄨㄥ ㄋㄥˊ"], ["AI功能", "ㄍㄨㄥ ㄋㄥˊ"],
              ["阿Q精神", "ㄚ ㄐㄧㄥ ㄕㄣˊ"], ["5G手機", "ㄕㄡˇ ㄐㄧ"], ["大谷翔平", "ㄉㄚˋ ㄍㄨˇ ㄒㄧㄤˊ ㄆㄧㄥˊ"],
              ["New York披薩", "ㄆㄧ ㄙㄚˋ"], ["iPhone15", ""], ["拍胸脯保證", "ㄆㄞ ㄒㄩㄥ ㄆㄨˇ ㄅㄠˇ ㄓㄥˋ"],
              ["陳㐀", "ㄔㄣˊ ？"], ["我們㐀", "ㄨㄛˇ ㄇㄣ˙ ？"],  # (框選查詢 writes ？ for a character it has no reading of)
              ["噘", "ㄐㄩㄝ"]],  # (#103: a reading the dictionary scores below the personal dictionary's, findings #284)
    "shortcuts": [["addr", "台北市信義區"], ["sig", "祝 順心"], ["cl3", "你好嗎"], ["台灣", "Taiwan"], ["KFC", "肯德基"],
                  ["zqx", "先回家洗澡"], ["tw.", "台灣"]],  # (zqx: 接續前文選字 reads a 映射詞彙 sent, #37; tw.: a
    # code ending in a mark comes before the mark's row at the end, findings #236)
}

# 快速填入 (quick_fill.json, #21): ` then Space lists them
QUICK_FILL = {"format": 1, "items": [["sample@example.com", "email"], ["王小明", "name1"], ["John", "name2"],
                                    ["(*'∀')~♥", "em1"], ["感謝您的幫忙", "tks"]]}

# 校正記憶 and 代碼記憶 (keys.json), for every setting: si3 is 你, 817 and qu0  as typed (注音自動校正 on);
# mp3 English (on or off); an "eten" part is read by neither and dropped
# (used 10 days before the tools' day 20000: under FORGET_DAYS, so they count as ever, and #78 renews what is used)
AUTOCORRECT = {"format": 1, "standard": {"picks": {"si3": {"ㄋㄧˇ": 3}, "817": {"": 2}, "qu0 ": {"": 2}, "mp3": {"en": 2}},
                                         "used": {"si3": {"ㄋㄧˇ": 19990}, "817": {"": 19990}, "qu0 ": {"": 19990},
                                                  "mp3": {"en": 19990}}},
               "eten": {"picks": {"cl3": {"": 5}}, "used": {"cl3": {"": 20000}}}}

# (字 and 像 written for good: repick may not put them into 自由, 現象 - variant_is_written, VARIANT_PAIR)
IMPORTED = {"phrases": {"ㄊㄞˊ-ㄨㄢ": {"臺灣": 30}, "ㄋㄧˇ-ㄏㄠˇ": {"妳好": 12}, "ㄗˋ": {"字": 7}, "ㄒㄧㄤˋ": {"像": 8},
                        # (#47: 不對 picked clearly more than 部隊; 頁 picked often, 妳 for good)
                        "ㄅㄨˋ-ㄉㄨㄟˋ": {"不對": 4, "部隊": 1}, "ㄧㄝˋ": {"頁": 5, "夜": 1}, "ㄋㄧˇ": {"妳": 10},
                        "ㄕˋ-ㄩㄥˋ": {"適用": 8, "是用": 3, "試用": 1}},
            "english": ["up", "t"],
            "words": {"python": 5}, "emails": {"kazumasan@example.com": 3},
            # 簡體輸出's own memory (#32): merged into user_simplified.json (compared below)
            "simplified": {"format": 1, "phrases": {"ㄖㄨㄢˇ-ㄊㄧˇ": {"軟體": 2}},
                           "used": {"phrases": {"ㄖㄨㄢˇ-ㄊㄧˇ": {"軟體": 20000}}},
                           "replacements": {"影片": {"視頻": 3}}, "replacements_used": {"影片": {"視頻": 20000}}},
            # 日文選字學習 (findings #210): はし picked later in the backup (箸 replaces 橋 here), かえる later here (帰る stays)
            "ja_picks": {"format": 1, "picks": {"はし": {"箸": 1}, "かえる": {"変える": 1}},
                         "used": {"はし": {"箸": 19995}, "かえる": {"変える": 19990}}},
            # #80's fragments (findings #386): 好辣 counted more in the backup, 神經 only there
            "zh_fragments": {"format": 1, "picks": {"ㄏㄠˇ-ㄌㄚˋ": {"好辣": 4}, "ㄕㄣˊ-ㄐㄧㄥ": {"神經": 2}},
                             "used": {"ㄏㄠˇ-ㄌㄚˋ": {"好辣": 19990}, "ㄕㄣˊ-ㄐㄧㄥ": {"神經": 19998}}},
            # #98's spellings with their neighbours: 測是 counted more in the backup, 去試 only there
            "context": {"format": 1, "picks": {"ㄘㄜˋ-ㄕˋ|時可": {"測是": 4}, "ㄑㄩˋ-ㄕˋ|^一": {"去試": 2}},
                        "used": {"ㄘㄜˋ-ㄕˋ|時可": {"測是": 19990}, "ㄑㄩˋ-ㄕˋ|^一": {"去試": 19998}}}}
# (...and what this computer had picked, the import_memory setting's ja_picks.json)
JA_PICKS_HERE = {"format": 1, "picks": {"はし": {"橋": 1}, "かえる": {"帰る": 1}},
                 "used": {"はし": {"橋": 19990}, "かえる": {"帰る": 19995}}}
# #80's fragments for the forget_list setting (its row deletes 好辣: 好 hints 像 again) and the import_memory one (the
# backup's merged in) - findings #386: the C++ engine's two ways compared through the file
ZH_FRAGMENTS_HERE = {"format": 1, "picks": {"ㄏㄠˇ-ㄌㄚˋ": {"好辣": 3}, "ㄓㄠˋ-ㄐㄧㄢˋ-ㄧˋ": {"照建議": 2}},
                     "used": {"ㄏㄠˇ-ㄌㄚˋ": {"好辣": 19995}, "ㄓㄠˋ-ㄐㄧㄢˋ-ㄧˋ": {"照建議": 19999}}}
# #98's spellings with their neighbours, for the same settings and the lm_context one (findings #397: read at start)
CONTEXT_HERE = {"format": 1, "picks": {"ㄘㄜˋ-ㄕˋ|時可": {"測是": 2}, "ㄋㄧˇ-ㄏㄠˇ|^$": {"你郝": 3}},
                "used": {"ㄘㄜˋ-ㄕˋ|時可": {"測是": 19998}, "ㄋㄧˇ-ㄏㄠˇ|^$": {"你郝": 19999}}}


# 記憶清單 (#65): the memory the forget_list setting deletes from (user.json; keys.json is AUTOCORRECT as always)
# 標點記憶 (#83) for every setting: 「 types 『 from the start, whatever the hand cases swap (fifty picks: their swaps back
# do not undo it), so 中日混打's Japanese side - where it must not hold, findings #186, #189, #191 - is compared with it on;
# used 10 days before the tools' day: renewed when used (#78)
PUNCT_MEMORY = {"format": 1, "picks": {"「": {"『": 50}}, "used": {"「": {"『": 19990}}}
# 日文自訂詞彙 (#36 plan 7) for every setting: ゆい typed alone is 優衣, ふぁとら (no such reading in the dictionary) 華寅
JA_WORDS = {"format": 1, "words": [["優衣", "ゆい"], ["華寅", "ふぁとら"], ["写る", "うつる"], ["鬱る", "うつる"]]}  # (one reading, two words: 鬱る far down the dictionary's list)

SEEDED_USER = {"phrases": {"ㄋㄧˇ": {"妳": 10}, "ㄕˋ-ㄩㄥˋ": {"適用": 8},
                           "ㄗㄞˋ-ㄗㄨㄛˋ": {"再做": 4, "在做": 1}, "ㄑㄧㄢˊ-ㄨㄣˊ": {"前文": 1},  # (#99 E'': two writings)
                           "ㄋㄧˇ-ㄗㄞˋ": {"你再": 1}, "ㄕㄣˊ-ㄇㄛ˙": {"什麼": 19},  # (findings #412: 你再 from the left)
                           "ㄒㄧㄢˋ-ㄗㄞˋ-ㄗㄨㄛˋ": {"現在做": 1}, "ㄗㄞˋ-ㄗㄨㄛˋ-ㄕˋ": {"再做事": 3},  # (findings #414, #416:
                           # from the left over the split ㄗㄞˋ of 現在｜做事; one way, starting at that of 不再｜作是)
                           "ㄒㄧㄢˋ-ㄗㄞˋ": {"見再": 3}, "ㄒㄧㄢˋ-ㄗㄞˋ-ㄗㄨㄛˋ-ㄕˋ": {"見再做是": 1},  # (findings #415: 見再做是
                           # inherits 見再's part)
                           "ㄐㄧㄚ": {"加": 5}},  # (#113: 加 picked, 家裡 not 加里)
               "english": ["mp3", "up"],
               "words": {"python": 5, "refactor": 3}, "emails": {"kazumasan@example.com": 3, "a@example.com": 1},
               "forgot": 0, "forgot_emails": 0,
               "used": {"phrases": {"ㄋㄧˇ": {"妳": 19990}, "ㄕˋ-ㄩㄥˋ": {"適用": 19990},  # (#78: as AUTOCORRECT's)
                                    "ㄗㄞˋ-ㄗㄨㄛˋ": {"再做": 19990, "在做": 19990}, "ㄑㄧㄢˊ-ㄨㄣˊ": {"前文": 19990},
                                    "ㄋㄧˇ-ㄗㄞˋ": {"你再": 19990}, "ㄕㄣˊ-ㄇㄛ˙": {"什麼": 19990},
                                    "ㄒㄧㄢˋ-ㄗㄞˋ-ㄗㄨㄛˋ": {"現在做": 19990}, "ㄗㄞˋ-ㄗㄨㄛˋ-ㄕˋ": {"再做事": 19990},
                                    "ㄒㄧㄢˋ-ㄗㄞˋ": {"見再": 19990}, "ㄒㄧㄢˋ-ㄗㄞˋ-ㄗㄨㄛˋ-ㄕˋ": {"見再做是": 19990},
                                    "ㄐㄧㄚ": {"加": 19990}},
                        "words": {"python": 20000, "refactor": 20000},
                        "emails": {"kazumasan@example.com": 20000, "a@example.com": 20000}}}


def _symbol_keys(changes, page=None):
    from engine import symbols
    keys = list(symbols.PAGES[page][1]) if page is not None else [""] * len(symbols.KEYS)
    for key, symbol in changes.items():
        keys[symbols.KEYS.index(key)] = symbol
    return keys


# 符號鍵盤自訂 (#69): symbols.json of the custom_symbols setting - a page of one's own first (emoji with joiners,
# modifiers, a flag, a keycap; most keys empty), 一般 with a key changed and two swapped, 數學 hidden, 特殊
SYMBOLS = {"format": 1, "pages": [
    {"builtin": None, "name": "表情 :)", "hidden": False,
     "keys": _symbol_keys({"`": "♪", "a": "😀", "s": "", "d": "👩‍💻", "f": "❤️", "q": "🇹🇼", "w": "1️⃣", "e": "👍🏽",
                           "1": "é"})},
    {"builtin": 0, "name": "一般", "hidden": False, "keys": _symbol_keys({"a": "★", "q": "（", "w": "《"}, 0)},
    {"builtin": 1, "name": "數學", "hidden": True, "keys": _symbol_keys({}, 1)},
    {"builtin": 2, "name": "特殊", "hidden": False, "keys": _symbol_keys({}, 2)}]}


def run(cmd):
    return subprocess.run(cmd, capture_output=True, check=True).stdout.decode("utf-8").split("\n")


# #95: the seconds each engine took in compare() - the reference engine (trace.py) and the C++ one (sz_trace) - added up
# for the setting being run; main() prints them on a "time:" line before the "same:" one, main_jobs reads them back
SPENT = {"python": 0.0, "c++": 0.0}


def time_line(i, python, cpp):
    """The line a setting's run prints about its time (#95): main_jobs reads it back with read_time."""
    return f"time: setting {i} python {python:.1f} s, c++ {cpp:.1f} s"


def read_time(lines):
    """(python, c++) seconds from a setting's output (#95), or None when it printed none."""
    for line in lines:
        m = re.match(r"time: setting \d+ python ([\d.]+) s, c\+\+ ([\d.]+) s$", line.strip())
        if m:
            return float(m.group(1)), float(m.group(2))
    return None


def time_table(rows, configs):
    """#95: each setting's time, the slowest first - rows: (setting, its whole process's seconds, (python, c++) or
    None). Printed before the "same:" line (which stays the last), so the full check's record shows it."""
    out = ["time per setting (slowest first; total = the setting's whole run, python = trace.py, c++ = sz_trace):"]
    for i, total, sides in sorted(rows, key=lambda r: -r[1]):
        both = f"python {sides[0]:8.1f} s  c++ {sides[1]:8.1f} s" if sides else "python        ? s  c++        ? s"
        out.append(f"  {i:>2}  total {total:8.1f} s  {both}  {configs[i]}")
    return "\n".join(out)


TIER = None  # (--tier: (tier, the model file); the C++ side's data folder then)
DATA = os.path.join(ROOT, "data")


def compare(cases, config, tmp):
    script = os.path.join(tmp, "script.txt")
    with open(script, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(cases) + "\n")
    for side in ("py", "cpp"):  # each its own files: 全形 on/off is saved in config.json
        os.makedirs(os.path.join(tmp, side), exist_ok=True)
        for name in ("user.json", "keys.json", "custom_picks.json", "user_simplified.json", "forgot.json", "punct.json",
                     "ja_phrases.json", "ja_picks.json", "zh_fragments.json", "context.json"):
            if os.path.exists(os.path.join(tmp, side, name)):
                os.remove(os.path.join(tmp, side, name))
        settings = {k: v for k, v in config.items() if k not in ("no_quick_fill", "seed_user", "custom_symbols")}
        files = [("config.json", settings), ("dictionary.json", DICTIONARY)]
        if config.get("seed_user"):
            files.append(("user.json", SEEDED_USER))
        if config.get("seed_user") or config.get("import_memory") or config.get("lm_context") is False:
            files.append(("zh_fragments.json", ZH_FRAGMENTS_HERE))
            files.append(("context.json", CONTEXT_HERE))
        if config.get("custom_symbols"):
            files.append(("symbols.json", SYMBOLS))
        elif os.path.exists(os.path.join(tmp, side, "symbols.json")):  # (an earlier setting's)
            os.remove(os.path.join(tmp, side, "symbols.json"))
        if config.get("no_quick_fill"):
            if os.path.exists(os.path.join(tmp, side, "quick_fill.json")):  # (an earlier setting's)
                os.remove(os.path.join(tmp, side, "quick_fill.json"))
        else:
            files.append(("quick_fill.json", QUICK_FILL))
        if config.get("import_memory"):
            files.append(("import-memory.json", IMPORTED))
            files.append(("ja_picks.json", JA_PICKS_HERE))
        files.append(("keys.json", AUTOCORRECT))
        files.append(("punct.json", PUNCT_MEMORY))
        files.append(("ja_dictionary.json", JA_WORDS))
        for name, data in files:
            with open(os.path.join(tmp, side, name), "w", encoding="utf-8") as f:
                json.dump(data, f, ensure_ascii=False)
    began = time.perf_counter()
    py = run([sys.executable, os.path.join(ROOT, "tools", "trace.py"), os.path.join(tmp, "py", "user.json"), script,
              os.path.join(tmp, "py", "config.json")] + (["--tier", *TIER] if TIER else []))
    middle = time.perf_counter()
    cc = run([EXE, DATA, os.path.join(tmp, "cpp", "user.json"), script,
              os.path.join(tmp, "cpp", "config.json")])
    SPENT["python"] += middle - began
    SPENT["c++"] += time.perf_counter() - middle
    case, keys = None, 0
    for i, (a, b) in enumerate(zip(py, cc)):
        if a.startswith("# "):
            case = a[2:]
        else:
            keys += 1
        if a != b:
            print(f"DIFFERENT with {config} in case {case!r} (line {i + 1}):")
            print("  python:", a.replace("\x1f", " / "))
            print("  c++   :", b.replace("\x1f", " / "))
            sys.exit(1)
    if len(py) != len(cc):
        sys.exit(f"DIFFERENT number of lines: python {len(py)}, c++ {len(cc)}")
    # both learned the same things, 校正記憶 and 代碼記憶 too (keys.json) - a file neither wrote (a sample of a few
    # hand-written cases, --cases, may learn nothing) is the same on both sides, one only one side wrote is not
    for name in ("user.json", "keys.json", "punct.json", "ja_phrases.json", "ja_picks.json",
                 "zh_fragments.json", "context.json"):  # (#83, 日文 plans 6, 7, #80, #98)
        learned = []
        for side in ("py", "cpp"):
            path = os.path.join(tmp, side, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8") as f:
                    learned.append(json.load(f))
            else:
                learned.append(None)
        if learned[0] != learned[1]:
            sys.exit(f"DIFFERENT {name} with {config}")
    # (自訂詞彙 taken with Tab counted the same: custom_picks.json, written once a word is taken)
    picks = []
    for side in ("py", "cpp"):
        path = os.path.join(tmp, side, "custom_picks.json")
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                picks.append(json.load(f))
        else:
            picks.append(None)
    if picks[0] != picks[1]:
        sys.exit(f"DIFFERENT custom_picks.json with {config}")
    simp = []  # 簡體輸出's own memory (#32)
    for side in ("py", "cpp"):
        path = os.path.join(tmp, side, "user_simplified.json")
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                simp.append(json.load(f))
        else:
            simp.append(None)
    if simp[0] != simp[1]:
        sys.exit(f"DIFFERENT user_simplified.json with {config}")
    forgot = []  # 記憶清單 (#65): the last deletion applied, the same on both sides
    for side in ("py", "cpp"):
        path = os.path.join(tmp, side, "forgot.json")
        forgot.append(json.load(open(path, encoding="utf-8")) if os.path.exists(path) else None)
    if forgot[0] != forgot[1]:
        sys.exit(f"DIFFERENT forgot.json with {config}")
    return keys


def compare_frames():
    """自訂外觀's photo frames and places (#35): the DLL's sums (cpp/tip/photo_frame.h, through sz_trace --frames and
    --places) give tests/photo_frames.json and tests/photo_places.json, as settings/ui/frame.js does
    (tests/test_photo_frame.py)."""
    with open(os.path.join(ROOT, "tests", "photo_frames.json"), encoding="utf-8") as f:
        table = json.load(f)
    lines = "".join(f"{r['window']} {r['keys']} {r['per_line']} {r['font']}\n" for r in table)
    out = subprocess.run([EXE, "--frames"], input=lines.encode(), capture_output=True, check=True).stdout.decode().split()
    for i, r in enumerate(table):
        got = (float(out[2 * i]), float(out[2 * i + 1]))
        if got != (r["w"], r["h"]):
            sys.exit(f"photo frame differs: {r} -> {got}")
    # where the photo goes (sz_trace --places, tests/photo_places.json)
    with open(os.path.join(ROOT, "tests", "photo_places.json"), encoding="utf-8") as f:
        places = json.load(f)
    lines = "".join(" ".join(str(v) for v in (*r["frame"], r["zoom"], r["x"], r["y"], *r["window"], *r["photo"])) + "\n"
                    for r in places)
    out = subprocess.run([EXE, "--places"], input=lines.encode(), capture_output=True, check=True).stdout.decode().split()
    for i, r in enumerate(places):
        got = [float(v) for v in out[4 * i:4 * i + 4]]
        if any(abs(g - want) > 1e-4 for g, want in zip(got, r["place"])):
            sys.exit(f"photo place differs: {r} -> {got}")
    return len(table) + len(places)


def tier_configs(tier):
    """compare.py's settings, each on one 選字模型 tier by its own name (--tier)."""
    return [{f"lm_context_len_{tier}": 64, **c, "lm_model": tier} for c in CONFIGS]


def main(count=2000, seed=1, only=None):
    """only: the index of one setting, alone and without the photo frames (main_jobs' processes)."""
    global DATA
    if not os.path.exists(EXE):
        sys.exit(f"build the C++ engine first: {EXE} not found")
    configs = CONFIGS
    lm_dir = None
    if TIER:
        tier, model = TIER
        # (every setting on the tier: its 64 characters where a setting has none, long_sentence as the setting)
        configs = tier_configs(tier)
    if only is not None:
        configs = [configs[only]]
    if TIER:
        lm_dir = tempfile.TemporaryDirectory()
        DATA = os.path.join(lm_dir.name, "data")
        shutil.copytree(os.path.join(ROOT, "data"), DATA)
        shutil.copyfile(model, os.path.join(DATA, f"lm_{tier}.bin"))
    frames = compare_frames() if only is None else 0
    lexicon = Lexicon()
    ranks = load_english()
    english = sorted(ranks, key=ranks.get)[:3000]
    pool = readings_pool(lexicon)
    total, cases_run = 0, 0
    with tempfile.TemporaryDirectory() as tmp:
        for k, config in enumerate(configs):
            rng = random.Random(seed)
            cases = CASES + [random_case(rng, pool, english) for _ in range(count)]
            SPENT.update({"python": 0.0, "c++": 0.0})
            total += compare(cases, config, tmp)
            cases_run += len(cases)
            print(time_line(only if only is not None else k, SPENT["python"], SPENT["c++"]))  # (#95)
    print(f"same: {cases_run} cases, {total} keys, {len(configs)} settings, {frames} photo frames"
          + (f", 選字模型 {TIER[0]} {os.path.basename(TIER[1])}" if TIER else ""))
    if lm_dir:
        lm_dir.cleanup()


def worker_args(count, seed, i):
    """The command line of setting i's own process (main_jobs): this one's random cases and its hand-written ones by
    --hand - by --cases they would be a sample with no random cases (findings #122: tests/test_compare_args.py reads
    these back)."""
    return ([str(count), str(seed), "--only", str(i)] + (["--tier", *TIER] if TIER else [])
            + ["--exe", EXE, "--hand", str(len(CASES))])


def main_jobs(count, seed, jobs):
    """main()'s settings at once, jobs at a time, each `compare.py count seed --only i` in a process of its own; the
    first that is not "same" stops the rest and is printed. The same summary line as main()."""
    if not os.path.exists(EXE):
        sys.exit(f"build the C++ engine first: {EXE} not found")
    n = len(CONFIGS)
    frames = compare_frames()
    procs, failed = {}, []
    lock = threading.Lock()  # (a process is started, or all are stopped, never both at once)
    # (the children's temporary folders - with --tier a copy of data/ each - inside one of ours, removed at the end:
    # a child stopped by taskkill cleans up nothing itself)
    root = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
    env = dict(os.environ, PYTHONIOENCODING="utf-8", TEMP=root.name, TMP=root.name)
    # (#59: sz_trace spreads a large batch over a few threads, as the engine does; the settings at once share half the
    # processors between them - the user's rule for these runs - at least one thread each, unless one was set)
    env.setdefault("DUALITYIME_LM_THREADS", str(max(1, min(4, ((os.cpu_count() or 2) // 2) // max(1, min(jobs, n))))))

    def one(i):
        cmd = [sys.executable, os.path.abspath(__file__)] + worker_args(count, seed, i)
        with lock:
            if failed:
                return i, None, "", 0.0
            began = time.perf_counter()
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
            procs[i] = p
        out = p.communicate()[0].decode("utf-8", "replace")
        return i, p.returncode, out, time.perf_counter() - began

    cases_run, total, times = 0, 0, []
    with ThreadPoolExecutor(max(1, min(jobs, n))) as pool:
        futures = [pool.submit(one, i) for i in range(n)]
        for fut in as_completed(futures):
            i, code, out, seconds = fut.result()
            last = [line for line in out.splitlines() if line.strip()]
            if code == 0 and last and last[-1].startswith("same: "):
                words = last[-1].split()
                cases_run += int(words[1])
                total += int(words[3])
                times.append((i, seconds, read_time(last)))  # (#95)
                continue
            with lock:
                failed.append((i, code, out))
                for f in futures:
                    f.cancel()
                for p in procs.values():
                    if p.poll() is None:  # (with what it started: trace.py, sz_trace - a child outlives its parent)
                        p.kill()
            break
    root.cleanup()
    if failed:
        i, code, out = failed[0]
        print(out.rstrip())
        sys.exit(f"setting {i} {CONFIGS[i] if not TIER else tier_configs(TIER[0])[i]} stopped (exit {code})")
    print(time_table(times, CONFIGS if not TIER else tier_configs(TIER[0])))  # (#95)
    print(f"same: {cases_run} cases, {total} keys, {n} settings, {frames} photo frames"
          + (f", 選字模型 {TIER[0]} {os.path.basename(TIER[1])}" if TIER else ""))


def parse_args(args):
    """The command line as values (tests/test_compare_args.py): count and seed of the random cases, how many
    hand-written cases (None: all), only, jobs (None: the default), exe and tier (None: as set). --cases N is a sample:
    the first N hand-written cases and no random ones - the guard lets compare.py run outside tools/longrun.py only
    with it (CLAUDE.md Workflow 2; 2026-11-25 `--cases 15` still ran 2000 random cases on 15 settings for 78 minutes);
    a count above 0 with it stops. --hand N (main_jobs' processes): the first N hand-written cases, the count beside."""
    args = list(args)
    out: dict = {"tier": None, "cases": None, "exe": None, "only": None, "jobs": None}
    sample = "--cases" in args
    if "--lm-plus" in args:
        sys.exit("--lm-plus is gone: use --tier plus|max <file> (every setting then runs as that tier, with its own parameters; --lm-plus ran any file as plus)")
    if "--tier" in args:
        i = args.index("--tier")
        if args[i + 1] not in ("plus", "max"):
            sys.exit(f"--tier plus|max <file>, not {args[i + 1]}")
        out["tier"] = (args[i + 1], os.path.abspath(args[i + 2]))
        # (the file must record that tier: both engines would otherwise run light's model as "no file" and print same
        # for a measurement of the wrong tier - 2026-12-04, engine/lm.py load_file, cpp LanguageModel::get)
        from engine import lm
        try:
            lm.load_file(out["tier"][1], out["tier"][0])
        except (OSError, ValueError) as e:
            sys.exit(f"--tier {args[i + 1]} {args[i + 2]}: {e}")
        del args[i:i + 3]
    for flag in ("--cases", "--hand"):
        if flag in args:
            i = args.index(flag)
            out["cases"] = int(args[i + 1])
            del args[i:i + 2]
    if "--exe" in args:
        i = args.index("--exe")
        out["exe"] = os.path.abspath(args[i + 1])
        del args[i:i + 2]
    if "--only" in args:
        i = args.index("--only")
        out["only"] = int(args[i + 1])
        del args[i:i + 2]
    if "--jobs" in args:
        i = args.index("--jobs")
        out["jobs"] = int(args[i + 1])
        del args[i:i + 2]
    nums = [int(a) for a in args[:2]]
    if sample and nums and nums[0]:
        sys.exit("--cases runs the first N hand-written cases only, no random ones (a sample, started without "
                 "tools/longrun.py): for random cases leave --cases out and start the run through tools/longrun.py "
                 "(CLAUDE.md Workflow 2)")
    out["count"] = 0 if sample else nums[0] if nums else 2000
    out["seed"] = nums[1] if len(nums) > 1 else 1
    return out


if __name__ == "__main__":
    a = parse_args(sys.argv[1:])
    if a["tier"]:
        TIER = a["tier"]
    if a["cases"] is not None:
        CASES = CASES[:a["cases"]]
    if a["exe"]:
        EXE = a["exe"]
    jobs = a["jobs"] if a["jobs"] is not None else max(1, (os.cpu_count() or 2) // 2)
    if a["only"] is not None or jobs <= 1:
        main(a["count"], a["seed"], only=a["only"])
    else:
        main_jobs(a["count"], a["seed"], jobs)
