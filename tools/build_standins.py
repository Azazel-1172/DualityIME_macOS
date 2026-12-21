"""Build data/standin_readings.txt (and data/LICENSE-MOE-dict.txt) from the Ministry of Education's 《重編國語辭典修訂本》
(CC BY-ND 3.0 TW; its text database, downloaded and extracted outside the repo - nothing of it is kept here but the pairs
below and its usage note, which its licence asks to keep in full).

    py -3 -I tools/build_standins.py <folder with the extracted dict_revised_*.xlsx> [out dir, default data]

A pair is a character's reading that stands in for another character (#106: 那 ㄋㄚˇ for 哪 - the dictionary scored 那間
under ㄋㄚˇ-ㄐㄧㄢ as under ㄋㄚˋ-ㄐㄧㄢ and it beat 哪 + 間): a reading that is not the character's first in the dictionary,
whose definition is only 同「X」 / 通「X」 with X read so first ("same": 桔 ㄐㄩˊ for 橘), or whose first sense is the first
sense of a character whose first reading it is ("first-sense": 那 ㄋㄚˇ 「表示疑問」 = 哪). Lines: character, reading, the
character it stands in for - as the dictionary has them. Read by tools/build_lexicon.py (the words reading a character so
are lowered) and by both engines (their pair term carries the reading's share: engine/lexicon.py _shared_readings).
"""
import glob
import os
import re
import sys

import openpyxl

SAME = re.compile(r"^(?:\[[^\]]+\])?\s*(?:同|通)「(.)」。?$")
TAG = re.compile(r"\[[^\]]+\]")
ATTRIBUTION = "中華民國教育部（Ministry of Education, R.O.C.）。《重編國語辭典修訂本》（版本編號：{version}）網址：http://dict.revised.moe.edu.tw/"
# (the dictionary's usage note, reviseddict_10312.pdf on its download page, as it is: kept in full with what is taken
# from it, as its 二、使用者承諾事項 asks)
USAGE_NOTE = """《重編國語辭典修訂本》公眾授權使用說明

一、授權方式及範圍
(一) 教育部《重編國語辭典修訂本》係受國際著作權公約與中華民國著作權法保護
之著作。
(二) 教育部《重編國語辭典修訂本》採用「創用CC－姓名標示－禁止改作 臺灣
3.0 版授權條款」釋出。此授權條款的內容詳見網址：
http://creativecommons.org/licenses/by-nd/3.0/tw/legalcode
(三) 「姓名標示」部分請標示如下：
中華民國教育部（Ministry of Education, R.O.C.）。《重編國語辭典修訂本》（版
本編號：         ）網址：http://dict.revised.moe.edu.tw/
(四) 額外授權聲明：
依本著作權利人中華民國教育部（Ministry of Education, R.O.C.）之聲明，任何
使用者皆得依照「創用CC－姓名標示－禁止改作 臺灣3.0 版授權條款」的規
定，使用《重編國語辭典修訂本》之資料與素材。使用者對於《重編國語辭典
修訂本》個別條目的詞目、部首、筆畫、字形、音讀及釋義等內容不得為任何
修改，或轉為簡化字。惟依教育部所提供對照表內容作字碼改換，或不涉及更
改《重編國語辭典修訂本》個別條目所有內容之調整行為，可不被認定構成上
述禁止修改條款之拘束範圍。

二、使用者承諾事項
使用者利用教育部公眾授權之《重編國語辭典修訂本》資料與素材，無論再
散布與否，都必須完整保留本使用說明，並確認資料版本訊息；如發現原始內容
錯誤或遺漏，應同意無償提供完整資訊予教育部於研究及修訂之參考。

三、停止提供
其有下列情形之一者，教育部得隨時停止提供《重編國語辭典修訂本》資料
與素材，民眾不得向教育部請求任何賠償或補償，教育部亦不負任何賠償或補償
之責任：
(一) 因政策變更或其他正當事由，致教育部認為繼續提供資料供民眾使用，已不符
合公共利益之要求。
(二) 教育部公開之資料與素材有侵害第三人智慧財產權、隱私權或其他權利之疑
慮。
"""


def first_sense(text):
    """The definition's first sense: its part-of-speech tags, numbering and examples (如：…) left out."""
    text = (text or "").replace("_x000D_", "")
    for line in text.splitlines():
        line = TAG.sub("", line).strip()
        line = re.sub(r"^\d+\.", "", line).strip()
        if line:
            return re.split(r"如：|《|〈", line)[0].strip("。 ")
    return ""


def pairs(xlsx):
    """[(character, reading, the character it stands in for)] in the dictionary's order."""
    rows = openpyxl.load_workbook(xlsx, read_only=True).active.iter_rows(values_only=True)
    col = {h: i for i, h in enumerate(next(rows))}
    entries = []  # (character, reading, its place among the character's readings, definition)
    for row in rows:
        word, reading = row[col["字詞名"]], row[col["注音一式"]]
        if word and reading and len(word) == 1:
            entries.append((word, reading.strip(), int(row[col["多音排序"]] or 0), row[col["釋義"]] or ""))
    first = {(c, r) for c, r, o, _ in entries if o <= 1}
    main_of = {}  # (reading, first sense) -> characters whose first reading it is
    for c, r, o, text in entries:
        if o <= 1:
            main_of.setdefault((r, first_sense(text)), set()).add(c)
    out = []
    for c, r, o, text in entries:
        if o <= 1:
            continue
        flat = TAG.sub("", text.replace("_x000D_", "")).strip()
        m = SAME.match(flat.replace("\n", ""))
        if m and (m.group(1), r) in first:
            out.append((c, r, m.group(1)))
            continue
        sense = first_sense(text)
        others = main_of.get((r, sense), set()) - {c}
        if sense and others:
            out.append((c, r, "".join(sorted(others))))
    return out


def main(argv):
    sys.stdout.reconfigure(encoding="utf-8")
    folder = argv[0]
    out_dir = argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")
    xlsx = [p for p in glob.glob(os.path.join(folder, "dict_revised_*.xlsx")) if "欄位" not in os.path.basename(p)][0]
    version = re.sub(r"^dict_revised_|\.xlsx$", "", os.path.basename(xlsx))
    found = pairs(xlsx)
    with open(os.path.join(out_dir, "standin_readings.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("# A character's reading that stands in for another character (#106; tools/build_standins.py from the dictionary\n"
                "# below: a reading not the character's first, defined only as 同「X」/通「X」 or with X's first sense).\n"
                f"# Source: {ATTRIBUTION.format(version=version)}\n"
                "# CC BY-ND 3.0 TW - its usage note in full: LICENSE-MOE-dict.txt\n"
                "# character<TAB>reading<TAB>the character it stands in for\n")
        for c, r, x in found:
            f.write(f"{c}\t{r}\t{x}\n")
    with open(os.path.join(out_dir, "LICENSE-MOE-dict.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("standin_readings.txt (character readings that stand in for another character) is taken from:\n\n"
                f"{ATTRIBUTION.format(version=version)}\n\n"
                "Licence: Creative Commons Attribution-NoDerivs 3.0 Taiwan (CC BY-ND 3.0 TW),\n"
                "http://creativecommons.org/licenses/by-nd/3.0/tw/legalcode\n\n"
                "The dictionary's usage note, in full as it asks:\n\n" + USAGE_NOTE)
    print(f"{len(found)} pairs (version {version}) -> {out_dir}")


if __name__ == "__main__":
    main(sys.argv[1:])
