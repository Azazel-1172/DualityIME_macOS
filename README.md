# 兩儀輸入法 macOS 版

輸入法不用切換就能中英混打的繁體中文注音輸入法（標準大千鍵盤），[兩儀輸入法](https://github.com/kenny824319/DualityIME)的 macOS 版本

整句會看前後文自動選字，選過的字詞會記住\
適用 macOS 13.3 以後（Apple 晶片和 Intel Mac；Intel 版只在 Apple 晶片的 Rosetta 下測過，還沒在真的 Intel Mac 上打字試過）

- 直接打 `我用google搜尋`：英文自動保留，後面的注音照樣轉成中文
- 整句打完再按 Return 送出，不用一個字一個字選
- 打錯字按 ↓ 換字，選過的下次會優先出現
- 打字習慣只存在你的 Mac，不會上傳

選字引擎、詞庫和語言模型都和 Windows 版相同，由 Windows 版原始碼自動轉換而來（見[與 Windows 版的關係](#與-windows-版的關係)）

## 安裝

### 用安裝包（不必建置）

1. 到 [Releases](https://github.com/Azazel-1172/DualityIME_macOS/releases) 下載最新的 **`DualityIME-X.Y.Z-macOS.zip`**（X.Y.Z 是版本號；Apple 晶片和 Intel Mac 共用同一個）
2. 點兩下解壓縮，打開「終端機」（應用程式 > 工具程式），輸入 `bash `（後面有一個空白），把資料夾裡的 `install.sh` 拖進終端機視窗，按 Return
3. 照下面「第一次安裝後」把兩儀輸入法加進輸入方式

- 安裝包沒有經過 Apple 公證，`install.sh` 會拿掉下載檔案的隔離標記，macOS 才不會擋下輸入法；不需要系統管理員密碼
- 更新：下載新版的安裝包再做一次 1、2 步，打字記憶和設定都會保留
- 移除：同樣在終端機執行資料夾裡的 `uninstall.sh`
- 做安裝包：`make dist`（見 [macos/README.md](macos/README.md)）

### 自己建置

只需要 Xcode 的命令列工具，不需要安裝 Xcode

```sh
xcode-select --install          # 第一次：安裝命令列工具
make install                    # 建置並裝到 ~/Library/Input Methods
```

第一次安裝後，到「系統設定 > 鍵盤 > 文字輸入 > 輸入方式 > 編輯…」，按「＋」，在「繁體中文」底下加入「兩儀輸入法」（macOS 只讓使用者自己加入第三方輸入法，`make install` 沒辦法代勞）\
用 `Control + 空白鍵`（或鍵盤上的 🌐 鍵）切換輸入法

- 清單裡找不到「兩儀輸入法」時，登出再登入一次再加（macOS 在登入時才會認得新裝的輸入法）
- 輸入法本身裝在 `~/Library/Input Methods/DualityIME.app`，不需要系統管理員權限；「應用程式」裡會多一個「兩儀輸入法 設定」，用來打開設定視窗（帳號不能寫入 `/Applications` 時放在自己的 `~/Applications`，Launchpad 和 Spotlight 一樣找得到）
- 更新時重新執行 `make install` 就好，打字記憶和設定都會保留

### 移除

```sh
make uninstall
```

學習紀錄、個人詞庫與設定留在 `~/Library/Application Support/DualityIME`，不要了就把這個資料夾刪掉

## 怎麼打字

### 中英混打

直接打就好，不用切換：`hello ` 是英文，`su3cl3` 是「你好」，`pythong4` 是「python是」，`setup.exea87` 是「setup.exe嗎」

- 拼不成注音的字母串自動當成英文；有大寫字母的字（`Python`）一定是英文，大寫後面直接接著打的注音照樣是中文（`PQCej/ s/6` 是「PQC功能」）；字典裡三個字母以上的英文字加空白（`look `、`google `）一定是英文
- 少數同時是英文和注音的字（`up ` 是「因」）：前面是英文（`look up `）就當英文，否則當中文\
  判斷錯了用替換列改（見下方），選過會記住
- 開著 Caps Lock 也照樣分辨中英，英文打出來是大寫；這時按著 Shift 打的字母一定是英文

### 整句送出

中文、英文、標點都留在同一段有底線的文字裡，按 Return 一次送出\
輸入法看整句的前後文選字（例如「可以」後面的 ㄕˋㄕˋ 是「試試」），上一次送出的最後一個詞也會當作前文

### 改字

- **↓ 候選字**：游標移到要改的字前面（在句尾就是最後一個字）按 ↓，列出那裡開頭的詞與單字；再按 ↓ 往下，1–9 直接選\
  在候選字視窗按 → 會展開成多欄；選過的字詞下次會優先出現
- **↑ 替換列**：游標移到某個字前面按 ↑（在句尾就是最後一個字），文字上方出現一排其他寫法，← → 選、Return 確定、Esc 關掉\
  例如「好」（`cl3`）可以換成 `ㄏㄠˇ`（注音文）、`c襖`（前面照打、後面轉中文）、`cl3`（照原本按鍵）
- **逐字編輯**：← → 在中文一次移一個字，在英文、數字一次移一個鍵；Delete（⌫）／Fn＋Delete 刪游標前／後，中間打字會插入；Control＋Delete 刪掉游標前面連著的英文、數字與標點，刪到中文為止（吃python → 吃）
- **⌘V 貼上**：打字打到一半時按 ⌘V，剪貼簿的文字插在游標的位置（Windows 版是 Ctrl＋V）；多行文字貼在終端機（Terminal、VS Code）時照舊交給終端機
- **換標點**：剛打完標點直接按 ↓，或游標移到標點前面按 ↓，換成同一類的標點（逗號換頓號、句號換驚嘆號），全形換全形、半形換半形，括號成對一起換；同一個標點換成另一個兩次之後，之後打那個標點就直接出現換過的

### 數字、注音

- 不是注音的數字（`2026`、`100`）一定是數字；剛好也是注音的看有沒有打聲調：`18` 加空白是「八」，沒打聲調直接按 Return 就是數字
- 數字鍵盤打的一律是數字
- 注音順序不限：`us3` 和 `su3` 都是「你」；還沒打聲調的注音按 ↓，最後一個候選字是注音符號本身
- 在中文後面選過的注音文會記住（`cl32` 選 ㄉ 成「好ㄉ」，之後打 `cl32` 加空白就直接打出）；常見的選一次就記住，少見的要選三次

### Tab 智慧補字

文字後面會用小框顯示最可能的**下一個字**（打「台」顯示「灣」），按 Tab（或在句尾按 →）採用\
你常打的先提示：送出過兩次的中文搭配（打過兩次「照建議」，打到「照建」就提示「議」）；打了左括號按 Tab 補上右括號\
英文字、記住的英文字和 e-mail 會顯示還沒打的部分：常見的英文字（約 7 萬字）沒打過也會提示，打 `accel` 顯示 `eration`

## 日文

在設定視窗「日文」頁打開「日文輸入」才有（預設關閉）。用羅馬字打日文，邊打邊轉成漢字與假名

- **中日混打**：注音照樣打中文，羅馬字轉成日文（`ji3` 再打 `konbini` 是「我コンビニ」）；這個模式不打英文
- **純日文**：只打羅馬字轉日文，平假名、片假名照詞自動決定
- **切換**：`⌘ + F2` 在中文和日文之間切換，回到那邊上次的模式；在日文時單按 Shift 在中日混打和純日文之間切換\
  `⌘ + F6`／`⌘ + F7`／`⌘ + F8` 只打平假名／只打片假名／自動判斷；選單列的輸入選單也可以切換這些，熱鍵都可以在「日文」頁改\
  Windows 版的熱鍵是 Control＋F2 這些，但 Control＋F1～F8 在 Mac 是系統的「鍵盤操作」快速鍵、輸入法收不到，所以 Mac 版用 ⌘（Windows 匯出的設定匯入後也照這樣用）
- **改字**：和中文一樣把游標移到詞前面按 ↓ 選；選過的寫法會記住\
  F6／F7／F8 把游標所在的詞換成平假名／全形片假名／半形片假名（Mac 鍵盤的 F 鍵若是媒體鍵，要同時按 fn）；純日文可以開「空白鍵轉換」
- **預測提示**：游標後方提示最可能的詞，按 Tab 補完
- **自訂詞彙（日文）**：設定視窗「個人詞庫」頁的日文區，存詞和讀音（平假名）
- **框選查詢**：日文輸入打開時也顯示日文讀音與羅馬字打法，可以用日文語音朗讀、加進自訂詞彙（日文）

## 其他功能

- **符號鍵盤**：按 `` ` `` 跳出符號鍵盤（一般／數學／特殊三頁，Tab 換頁、Esc 關閉），按鍵盤上的鍵就打出那個鍵上的符號，也可以用滑鼠點；按住空白處可以拖曳，位置會記住\
  每個鍵的符號、類別與順序可以在設定視窗「外觀」頁的「符號鍵盤內容」自訂，emoji 會畫成彩色
- **快速填入**：打字時按 `` ` `` 再按空白叫出清單，↑ ↓ 選、Return 送出；接著打捷徑的開頭可以縮小清單
- **純英文模式**：單按一下 Shift 切換，再按一下切回中英混打（游標旁會短暫顯示「中」「英」）
- **全形模式**：`Shift + 空白鍵` 切換
- **簡體輸出**：注音照打，送出簡體字（在輸入選單切換；設定頁開「繁簡切換快捷鍵」後按 `⌘ + F1`）
- **標點跟著前面的字**（設定視窗「打字」頁，預設關閉）：中文後面的標點打成全形（`你好，`）、英文和數字後面打成半形（`hello,`），兩邊可以各自選；夾在英文數字中間的（`3.14`、`a@b.com`）一律半形
- **Control＋標點打全形**：中英混打時按住 Control 再按 `, . ; ? [` 這類標點鍵，打出 `，。；？「`；`Control + 1`、`6`、`9`、`0` 打出 `！……（）`
- **注音自動校正**、**長句選字加強**、**參考剛送出的字**、**選字模型**（輕量／加強／最強）：與 Windows 版相同，在輸入選單開關
- **自訂外觀**（設定視窗「外觀」頁）：輸入法的視窗換成自己的顏色或照片，照片可以用 JPG、PNG、GIF、WebP，會動的 GIF、APNG、WebP 也會動（太大的動圖縮小照樣用）；預設跟著 macOS 的淺色／深色模式，選取顏色用系統的強調色
- **記憶清單**：設定視窗「補字與記憶」頁列出目前會影響打字的記憶（選字、前後文、英文字、Email、按鍵、標點、補字、日文、簡體模式），可以搜尋、勾選刪除

### 設定

「應用程式」裡的「兩儀輸入法 設定」（Launchpad、Spotlight 搜「兩儀」也找得到），或選單列的輸入法圖示 →「設定…」，打開設定視窗：和 Windows 版是同一個設定頁（一般、打字、補字與記憶、個人詞庫、外觀、使用說明、常見問題、關於），改了馬上套用。個人詞庫與映射詞彙、快速填入、自訂外觀的顏色與照片、匯出與匯入、清除記憶都在這裡

常用的設定在輸入選單裡也能直接切換（和設定視窗的同名設定是同一個值）：

中英混打／純英文（日文輸入打開時還有中日混打／純日文與假名鎖定）、全形、簡體輸出、注音自動校正、長句選字加強、選字模型、參考剛送出的字、Tab 智慧補字、自動記憶常用英文與 Email、Control＋標點打全形、標點符號全形／半形、打字過程顯示、Shift 切換中英、開啟時的模式、日文輸入、候選字排列與大小、符號鍵盤選完不關

### 框選查詢

在文字框裡選取一段文字，連按兩下 Control：跳出小視窗顯示它的注音（日文輸入打開時還有日文讀音與羅馬字），可以朗讀，或直接加入自訂詞彙、映射詞彙、自訂詞彙（日文）（設定「連按 Ctrl 框選查詢」可以關掉）。選取的文字由輸入法向文字框要，不經過剪貼簿，也不需要「輔助使用」權限；只在打得了字的地方能用（網頁內文這類不能輸入的文字選不到）

### 個人詞庫與快速填入的檔案

設定視窗之外，也可以直接編輯使用者資料夾裡的檔案（輸入選單「打開使用者資料夾」），存檔後下一個按鍵就生效：

- `dictionary.json`：自訂詞彙與映射詞彙
  ```json
  {"words": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["Kazuma", ""]],
   "shortcuts": [["addr", "台北市信義區…"]]}
  ```
- `quick_fill.json`：快速填入（文字、捷徑）
  ```json
  {"format": 1, "items": [["sample@example.com", "email"], ["感謝您的幫忙", "tks"]]}
  ```

格式和 Windows 版相同，Windows 版的這兩個檔案（`%APPDATA%\DualityIME`）可以直接複製過來

## 學習紀錄與隱私

所有學習紀錄、記住的英文字和 e-mail、個人詞庫與設定，都只存在這台 Mac 的 `~/Library/Application Support/DualityIME`，不會上傳；輸入法不連網\
檔案和 Windows 版相同（`user.json`、`keys.json`、`dictionary.json`、`quick_fill.json`、`config.json`）

## 按鍵

| 按鍵                         | 作用                                                                     |
| ---------------------------- | ------------------------------------------------------------------------ |
| 空白、6、3、4、7             | 一～五聲                                                                 |
| Return                       | 送出                                                                     |
| ↓                            | 候選字：游標後那個字開頭的詞與單字，再按 ↓ 往下、1–9 直接選               |
| →（候選字視窗裡）            | 展開成多欄；↑ ↓ ← → 移動、PageDown / PageUp 換 4 欄；在第一欄按 ← 收合    |
| ↓（游標在標點前）            | 換成同一類的標點，括號成對換                                              |
| ↑                            | 叫出文字上方的替換列，← → 選、Return 確定、Esc 關掉                       |
| ← →                          | 移動游標；在句尾按 → 採用補字提示                                         |
| Delete（⌫）／ Fn＋Delete     | 刪游標前 / 後一個                                                         |
| Control + Delete（⌫）        | 刪掉游標前面連著的英文、數字與標點，刪到中文為止                          |
| Esc                          | 關掉最後打開的那個框（候選字、多欄、替換列、符號鍵盤、快速填入）；沒有框時全部取消 |
| Tab                          | 採用文字後面的補字提示                                                    |
| Shift（單按）                | 切換中英混打／純英文（日文時：中日混打／純日文）                          |
| ⌘ + F2                       | 日文輸入打開時：在中文和日文之間切換                                      |
| ⌘ + F6 / F7 / F8             | 日文：只打平假名／只打片假名／自動判斷                                    |
| F6 / F7 / F8                 | 日文：游標所在的詞換成平假名／全形片假名／半形片假名                      |
| ⌘ + F1                       | 繁簡切換（設定頁開「繁簡切換快捷鍵」時）                                  |
| Shift + 空白鍵               | 切換全形／半形                                                            |
| `` ` ``                      | 符號鍵盤（Tab 換頁，Esc 關閉；`` ` `` 連按兩下打出 `` ` ``）              |
| `` ` `` 再按空白             | 快速填入清單                                                              |
| Control + 標點               | 全形標點（`，。；？「`）                                                  |
| 數字鍵盤                     | 一律是數字本身；選字清單打開時，跟上排數字一樣用來選字                    |

⌘ 開頭的快捷鍵交給程式，不會被輸入法攔下；只有上面 ⌘ 加 F 鍵的熱鍵是輸入法的

## 與 Windows 版的關係

這個專案從 [kenny824319/DualityIME](https://github.com/kenny824319/DualityIME) fork 而來，**裡面沒有任何 Windows 程式碼**：

- 選字引擎（`engine/`、`cpp/engine/`）、詞庫與模型（`data/`）、測試與工具由 `make sync` 從 Windows 版原始碼自動轉換而來，和 Windows 版逐鍵比對過結果相同
- 輸入法本體（`macos/`）是 Windows 版 TSF 輸入法的 macOS（InputMethodKit）移植

追上 Windows 版的更新：

```sh
git -C ../DualityIME pull      # 原作者的 repo（放在這個資料夾旁邊）拉到最新
make sync                      # 轉換成 macOS 版
make check                     # 建置、測試、兩個引擎比對、上游的實機測試案例
```

詳細的開發說明在 [`macos/README.md`](macos/README.md)

### 還沒有的功能

- 自動更新、安裝檔（目前用 `make install`）、從設定視窗解除安裝（目前用 `make uninstall`）
- 框選查詢在不能輸入的文字上（網頁內文、PDF）

Windows 才有的功能（遊戲中 Shift 交給遊戲、設為預設輸入法、從智慧輸入升級、PIME）在 macOS 上不適用

## 資料來源與授權

- 詞庫：[McBopomofo 小麥注音](https://github.com/openvanilla/McBopomofo)（MIT，見 `data/LICENSE-McBopomofo.txt`）
- 簡繁轉換表：[OpenCC](https://github.com/BYVoid/OpenCC)（Apache-2.0，見 `data/LICENSE-OpenCC.txt`）
- 前後文統計：[wikipedia-zhtw](https://huggingface.co/datasets/erhwenkuo/wikipedia-zhtw)（CC BY-SA 3.0）與 [CC-100 zh-Hant](https://huggingface.co/datasets/zetavg/CC-100-zh-Hant)
- 長句選字加強的語言模型（`data/lm*.bin`）：兩儀輸入法用上面兩份語料訓練，並以 [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B)（Apache-2.0）為老師蒸餾
- 英文字表：[google-10000-english](https://github.com/first20hours/google-10000-english)（僅供個人、教育用途），另外補上一般字表沒有的電腦用語
- 英文補字字表（`data/english_complete.txt`）：[ESDB](https://github.com/en-wl/wordlist) 的字，依 [Google Books Ngram](https://github.com/hackerb9/gwordlist)（CC BY 3.0）與 [FrequencyWords](https://github.com/hermitdave/FrequencyWords)（CC BY-SA 4.0）的字頻排序，並參考 [LDNOOBW](https://github.com/LDNOOBW/List-of-Dirty-Naughty-Obscene-and-Otherwise-Bad-Words)（CC BY 4.0）去掉不雅字；CC BY-SA 4.0 授權（見 `data/LICENSE-english-complete.txt`）
- 日文辭典、詞類連接成本、文節規則與羅馬字表（`data/ja_*`）：[Mozc](https://github.com/google/mozc)（見 `data/LICENSE-Mozc.txt`）；另外加入 [SudachiDict](https://github.com/WorksApplications/SudachiDict) 的名詞（Apache-2.0，見 `data/LICENSE-SudachiDict.txt` 與 `data/LEGAL-SudachiDict.txt`）與[日文維基百科](https://ja.wikipedia.org/)條目名稱（CC BY-SA 4.0）
- 破音字的替代讀音（`data/standin_readings.txt`，例如「那」唸 ㄋㄚˇ 時同「哪」）：中華民國教育部（Ministry of Education, R.O.C.）。《重編國語辭典修訂本》（版本編號：2015_20260929）網址：http://dict.revised.moe.edu.tw/（創用 CC 姓名標示－禁止改作 3.0 臺灣版，使用說明全文見 `data/LICENSE-MOE-dict.txt`）
- 兩儀輸入法原始碼：[kenny824319/DualityIME](https://github.com/kenny824319/DualityIME)
