# 兩儀輸入法 macOS 版 開發說明

給開發者看的：專案怎麼分工、怎麼建置與測試、怎麼追上 Windows 版（上游）的更新\
使用說明在 [`README.md`](../README.md)

## 架構

```
Windows 版（上游，../DualityIME）                  這個 repo（macOS）
──────────────────────────────────                  ──────────────────────────────────────────────
engine/ cpp/engine/ data/ tests/ tools/ ...  ──make sync──▶  同路徑：轉換後的副本（不手改）
cpp/tip/        TSF 輸入法 DLL                ··人工移植··▶  macos/ime/      InputMethodKit 輸入法
cpp/server/     引擎程式＋named pipe          ··人工移植··▶  macos/engine/host.*（同一個程序裡）
settings/ui/     設定頁（網頁）            ──make sync──▶  同路徑，照搬；macos/apps/ 的設定 App 顯示它
installer/src/Settings.cs、Lookup.cs          ··人工移植··▶  macos/apps/settings.mm、lookup.mm
installer/ third_party/webview2/              ✗ 不帶進來（Windows 專用）
```

- **選字引擎**是上游的 C++ 版（`cpp/engine/`，日文的 `ja_*` 也在內），經 `make sync` 轉換：Windows／MSVC／x86 的 `#if` 分支拿掉、MSVC 的寬字元 C 函式換成 `macos/engine/platform.h` 的、寬字串裡的反斜線路徑換成斜線、`json.cpp` 的三個檔案函式由 `macos/engine/files.cpp`（POSIX）提供、`ja_bigram.cpp` 自己的讀檔函式（`CreateFileW`）換成 C runtime 的
- **工具程式**：`sz_trace`（`cpp/tools/trace.cpp`：兩個引擎比對、動圖解碼 `--anim`）、`sz_ja`、`sz_jasession`（`ja_tool.cpp`、`ja_session_test.cpp`：日文的比對與測試），轉換時 `wmain` 改由 `main` 呼叫、動圖的 sha1 改用 CommonCrypto
- **Python 版引擎**（`engine/`）是 C++ 版的標準答案：`make compare` 把同一批按鍵餵給兩邊逐鍵比對
- **輸入法本體**：macOS 的輸入法是一個程序服務所有程式（InputMethodKit），所以引擎直接放在輸入法程序裡，每個文字框一個 Composer（Windows 版是每個程式載入 DLL、透過 named pipe 連到引擎程式）
  - `macos/engine/host.*`：上游 `cpp/server/engine_main.cpp` 的請求與回覆（`handle`、`state`），逐行對應
  - `macos/ime/frontend.*`：上游 `cpp/tip/text_service.cpp` 的按鍵判斷與組字，逐函式對應；和系統之間只隔著 `ImeClient`（文字框）與 `ImeView`（視窗）兩個介面，所以能不裝輸入法直接測
  - `macos/ime/panels.*`：上游 `cpp/tip/ui.cpp`、`appearance.cpp` 的視窗（候選字、替換列、補字提示、注音提示、符號鍵盤、快速填入、中／英提示、自訂外觀），尺寸與位置的算法照上游，用 AppKit 畫
  - `macos/common/anim_image.mm`：自訂外觀的動圖（GIF、APNG），上游 `cpp/common/anim_image.cpp` 的移植：標頭照搬（`cpp/common/anim_image.h`），GIF 自己讀（WIC 換成手寫的 LZW 解碼），APNG 每格用 ImageIO 解碼，合成、延遲與 `frame_at` 照上游，所以每一格和 Windows 版一樣（`tests/test_anim_image.py` 經 `sz_trace --anim` 和 Pillow 比對）
  - `macos/ime/controller.mm`：InputMethodKit 的控制器（按鍵轉換、組字文字、輸入選單裡的設定），`main.mm`：程序進入點與註冊輸入法
    - 詞庫在程序啟動後於背景載入（這台約 0.8 秒）；這段時間按的鍵等它載完，最多等到按鍵後 2.5 秒（上游 #92 `engine_client.cpp` 的 `kStartWaitMs`），等不到就交給程式、10 秒內不再等
    - 上游打字中按 Ctrl＋V 由引擎貼上（#107），macOS 的貼上是 ⌘V：`frontend.cpp` `paste_key` 認 ⌘V，剪貼簿由 `ImeClient::clipboard_text`（NSPasteboard）讀；多行文字在終端機與 VS Code 系列（`embeds_terminal`）照舊交給程式
- **兩支輔助 App**（`macos/apps/`，裝在輸入法的 `Contents/SharedSupport`）
  - `settings.mm`：設定視窗。WKWebView 顯示上游的設定頁（`settings/ui`，`make sync` 照搬），網頁的請求由 `Settings.cs` Backend 的移植處理（設定、個人詞庫、快速填入、自訂外觀的照片、備份）；自訂外觀的動圖（#118）：GIF、APNG 用輸入法自己的解碼器（`anim_image.mm`，ImageIO 合成 GIF 的透明區塊與 APNG 的預設圖和 Windows 不同）取每一格，WebP 用 ImageIO，需要縮小時寫成 APNG（ImageIO）；上游所有格合起來超過 64MB 就拒收，macOS 版再縮小到放得下為止（長邊最小 160）；視窗大小記在 NSUserDefaults（`SettingsWidth`、`SettingsHeight`，#90）；`mac.js` 先於網頁載入：提供網頁用的 WebView2 訊息介面（`window.chrome.webview`），並藏掉 Windows 專用的列、改寫幾句說明
  - `lookup.mm`：框選查詢（`Lookup.cs` 的移植）。輸入法在連按兩下 Control 時，把文字框裡選取的文字交給它
  - `userdata.h`：兩者共用的使用者資料夾、JSON、注音（`data/lexicon.txt`）與詞庫規則
- **「應用程式」裡的「兩儀輸入法 設定」**（`macos/apps/launcher.mm`）：Windows 版開始功能表的「兩儀輸入法設定」捷徑。`make install` 把它放進 `/Applications`（不能寫入時放 `~/Applications`），Launchpad、Spotlight、Finder 都找得到；它只打開裝好的輸入法裡的設定視窗就結束（設定 App 要留在輸入法的 `SharedSupport` 才找得到詞庫與模型）
- **App 圖示**：`make_icon --app` 把 `icons/中英混打.svg` 照原色畫成 macOS 圓角方形的 `.icns`（和 Windows 版的 `installer/app.ico` 同一張圖），設定視窗與「兩儀輸入法 設定」共用；選單列圖示是同一份 svg 畫的單色樣板圖
- 使用者資料在 `~/Library/Application Support/DualityIME`，檔案和格式與 Windows 版（`%APPDATA%\DualityIME`）相同

## 檔案

| 位置 | 來源 | 內容 |
|---|---|---|
| `engine/` `cpp/engine/` `cpp/tip/photo_frame.h` `cpp/common/anim_image.h` `cpp/tools/trace.cpp` `ja_tool.cpp` `ja_session_test.cpp` | 上游（轉換） | 選字引擎（Python、C++，含日文）、照片框的算法、動圖的介面、兩個引擎比對用的 `sz_trace`、日文的 `sz_ja`、`sz_jasession` |
| `cpp/tools/*.txt` `cpp/tools/*.json` | 上游（`.txt` 轉換） | 實機測試的按鍵腳本與它們的設定、記憶、詞庫（`make e2e`、`make live` 跑） |
| `data/` `tests/` `tools/` `icons/中英混打.svg` `VERSION` | 上游（`.py` 轉換） | 詞庫與模型、引擎測試、資料與評估工具、選單列圖示的原稿、版本號 |
| `macos/` | macOS | 輸入法本體、平台層、同步工具、測試 |
| `Makefile` `README.md` `CLAUDE.md` `.gitignore` `.gitattributes` `.claude/` | macOS | 建置、使用說明、開發規則 |

上游的檔案由 `make sync` 寫入，**不手改**（下次同步會被蓋掉，`make sync` 也會因此停下）：哪些檔案是同步來的記在 `macos/sync/upstream.lock.json`\
要改它們的行為，就改轉換規則（`macos/sync/sync_upstream.py`）或 macOS 這邊的檔案

### 只留下 macOS 用得到的

- **不帶進來**：只有 Windows 用得到的東西：TSF 輸入法、引擎程式、安裝程式、設定程式、WebView2、PowerShell／.cmd、只有 Windows 能跑的測試與按鍵腳本（遊戲偵測、和別的 Windows 輸入法對打）、語言列的其他圖示（日文模式的也是）、卡住的鍵的共用紀錄（`key_record`：Windows 收不到放開的鍵，#73）、視窗截圖工具（`ui_shot.cpp`，macOS 用 `make preview`）；上游測試裡檢查這些檔案的測試也拿掉，整個檔案都在檢查 Windows 設定程式或安裝檔的（`test_backup_covers`、`test_config_defaults`、`test_installer_lists`、`test_settings_preview`）由 `macos/tests/test_helpers.py` 對 `settings.mm`、`userdata.h` 做同樣的檢查
- **裝進 `DualityIME.app` 的**只有輸入法程式、`Info.plist`、圖示、`data/`（詞庫、模型、OpenCC 表與授權），和 `Contents/SharedSupport` 裡的設定視窗與框選查詢（設定 App 帶著 `settings/ui` 與 `mac.js`）；另外只有「應用程式」裡打開設定視窗的「兩儀輸入法 設定」
- **留在 repo、但輸入法執行時用不到**：Python 版引擎與測試（`make test`、`make compare` 用），和上游建詞庫、訓練模型、評估用的工具（`tools/`，跨平台；輸入法只用 `data/` 裡建好的結果）
- **刻意留著的 Windows 字眼只在說明裡**：共用程式碼的註解保持上游原樣（例如「PowerShell 可能加 BOM」），同步時才不會每次都有差異；`cpp/tools/tsf_test.txt` 有 6 行是 macOS 不會發生的情境（沒有文字框、密碼框、Ctrl 同時按著別的鍵），`make e2e` 會略過並列出

## 建置與測試

只需要 Xcode 命令列工具（`xcode-select --install`），不需要 Xcode、CMake

| 指令 | 作用 |
|---|---|
| `make` | 建置輸入法 `macos/build/DualityIME.app` 和 `sz_trace`、`sz_ja`、`sz_jasession` |
| `make install` / `make uninstall` | 裝到 / 移出 `~/Library/Input Methods`，連同「應用程式」裡的「兩儀輸入法 設定」（`APPS_DIR=` 換位置）。第一次要自己到系統設定加進輸入方式（macOS 不讓程式代勞；`--register` 會照實說有沒有在清單裡） |
| `make check` | `make test`、`make compare`、`make e2e`、`make places` |
| `make test` | 上游帶進來的所有單元測試（`tests/`：兩個引擎、日文、動圖、資料與模型工具），和 macOS 的（`macos/tests`：同步工具、設定視窗與框選查詢） |
| `make compare` | `tools/compare.py`：Python 和 C++ 引擎逐鍵比對（`COMPARE="300 7"` 改案例數與種子） |
| `make e2e` | 上游的實機測試案例（`cpp/tools/*.txt`）經 macOS 前端打進模擬的文字框（`E2E="-v cpp/tools/tsf_test.txt"` 只跑一個檔、列出每行） |
| `make live` | 同一批案例經**裝好的輸入法**打進真的文字框（`NSTextView`），中間是 macOS 的 InputMethodKit：要先 `make install`、螢幕解鎖；`LIVE="-v cpp/tools/tsf_test.txt"` 只跑一個檔，`LIVE=--plain` 只檢查測試視窗本身 |
| `make preview` | 把各個視窗畫成圖（淺色、深色）放在 `macos/build/preview/` |
| `make ARCHS="arm64 x86_64"` | 通用二進位（Intel Mac 也能跑）；沒指定時照這台 Mac 的晶片建置（用 `hw.optional.arm64` 判斷，在 Rosetta 開的終端機裡也認得出 Apple 晶片） |
| `make dist` | 給別台 Mac 的安裝包：在 `macos/build/universal` 建通用二進位（Apple 晶片和 Intel），連同 `macos/dist` 的 `install.sh`、`uninstall.sh`、`安裝說明.txt` 壓成 `macos/build/dist/DualityIME-版本-macOS.zip`（ad-hoc 簽章、沒有公證，`install.sh` 拿掉隔離標記） |

- 測試用暫存資料夾，不會碰到 `~/Library/Application Support/DualityIME`；直接跑輸入法程式時可以用 `DUALITYIME_USER_DIR`、`DUALITYIME_DATA_DIR` 指到別的資料夾
- `make live`（`macos/tests/live.mm`）：`make e2e` 只測前端，這個測裝好的輸入法本身：它的程序、`controller.mm` 怎麼讀 macOS 送來的按鍵、組字與送出的文字、旁邊的視窗。每個檔案都重新啟動輸入法，並給它暫存的記憶資料夾（`DUALITYIME_USER_DIR`），開一個測試視窗、選用兩儀輸入法，照鍵盤送按鍵的方式逐行打；打完切回原本的輸入方式，最後確認使用者的打字記憶沒被動到
  - 輸入法沒處理的按鍵，在測試視窗裡和 `make e2e` 的模擬文字框一樣（像 Windows 的文字框：Home／上移到行首、End／下移到行尾，Esc 和快速鍵不做事，不自動大寫、換引號、預測文字）；`LIVE=--plain` 不經輸入法檢查這一點
  - 螢幕鎖定、或有程式開著安全輸入（密碼框、終端機的「安全鍵盤輸入」）時，macOS 會關掉輸入法：`make live` 會說明原因後停下。跑的時候測試視窗會搶走鍵盤焦點幾分鐘，這段時間不要打字
  - 按鍵要用 `CGEvent` 建出來、而且不設字元（字元由 macOS 照 ABC 配置算）：只用 `NSEvent` 拼出來的、或另外設了字元的按鍵事件，InputMethodKit 會直接交給 App、不經過輸入法
  - imm32 的檔案在這裡略過：NSTextView 一定讓輸入法讀得到游標前的文字（InputMethodKit 自己從文字框取，不經過可以覆寫的方法），做不出「不告訴輸入法」的 App；`make e2e` 有測
- 長句選字加強的測試需要 numpy：Apple 晶片上如果 numpy 是 x86_64 版（`python3 -c "import numpy"` 失敗），Makefile 會自動改用 `arch -x86_64 python3`；也可以 `make test PYTHON=...` 指定
- `make compare` 全部跑完（390 個手寫案例＋30 個隨機案例 × 14 組設定）約 50 分鐘，最強模型那組的 Python 端最慢；平常先用 `make compare COMPARE="30 1 --cases 20"`（幾分鐘）
- 2026-11-26 在 Apple 晶片上的結果：`make test` 引擎測試 839 個（818 個通過；19 個略過：要 torch 或上游本來就略過；2 個是上游標明的已知選字錯誤 `expectedFailure`），同步工具測試 26 個通過；`make compare` 14 組設定 5,880 個案例、154,503 鍵逐鍵相同；`make e2e` 28 個檔案 453 個通過（6 個是 macOS 沒有的情境）；每鍵延遲中位數 0.6–0.7 ms（輕量到最強模型）
- 同步到上游 3.3.1（develop `6a1366e`，2026-12-03）後：`make test` 上游的單元測試 1,198 個（1,174 個通過；22 個略過；2 個上游標明的已知選字錯誤），macOS 的 49 個通過；`make e2e` 42 個檔案 589 個通過（13 個是 macOS 沒有的情境：沒有文字框、密碼框、Ctrl 同時按著別的鍵、Windows 卡住的鍵）
- `make install` 後（2026-11-27）：`make live` 28 個檔案 452 個通過（7 個略過：6 個 macOS 沒有的情境、imm32 的 1 個）；`LIVE=--plain` 9 個通過；裝好的程式 0.45 秒載入詞庫
- 第一次裝時遇過的：macOS 12 以後 `TISEnableInputSource` 對第三方輸入法什麼都不做（回傳成功），只能由使用者在系統設定加入；同一個 bundle ID 在 LaunchServices 登記了好幾份（`macos/build` 那份被執行過、之前版本的殘留）時，系統設定的清單裡不會出現它，`make install` 因此會把 `macos/build` 那份移出 LaunchServices；清掉之後還要登出再登入一次清單才出現
- 輸入法當掉時：當機報告在 `~/Library/Logs/DiagnosticReports/Retired/DualityIME-*.ips`，當掉前在做什麼看 `/usr/bin/log show --predicate 'processID == <報告裡的 pid>'`（InputMethodKit 每次向 App 問位置、送字都有一行）。2026-11-27～12-02 當掉 18 次都是同一個原因：App 要輸入法交出文字（`commitComposition:`，例如 Chrome）後，視窗收起來了，「稍後再問一次位置」卻還在排隊，拿舊的文字去問 App，InputMethodKit 丟出例外，主執行緒上的 block 沒接住就結束了整個輸入法（macOS 隨即切回 ABC）。現在收起視窗時取消排隊中的再問、向 App 問位置與處理按鍵時接住例外（`controller.mm` `ask_app`），失敗只記在系統紀錄（`DualityIME: ... failed`）

## 追上 Windows 版（同步）

```sh
git -C ../DualityIME pull      # 上游拉到最新（../DualityIME 是原作者 repo 的 clone）
make sync                      # 轉換成 macOS 版；SYNC="--dry-run" 只看會改什麼
make check                     # 建置、測試、比對
```

`make sync` 讀 `../DualityIME` 目前 checkout 的那個 commit（只讀 commit 裡的內容，不讀未提交的修改；`SYNC="--ref origin/main"` 指定別的），把每個檔案依 `RULES` 分成四類：

- **take**：照搬（`data/`、`VERSION`、測試資料…）
- **convert**：轉換後放進來（C++ 引擎、`sz_trace`、所有 `.py`、按鍵腳本的選項）
- **drop**：Windows 專用，不帶進來（TSF 輸入法、引擎程式、安裝程式、設定程式、PowerShell／.cmd、只有 Windows 能跑的按鍵腳本、語言列的其他圖示…）
- **mac**：這邊有自己的版本（`README.md`、`Makefile`、`.claude/`…），不動

轉換後會檢查帶進來的每個檔案裡**沒有 Windows 程式碼**（Windows 的標頭、型別、API、MSVC 函式、`os.name == "nt"`、PowerShell、`%APPDATA%`、讀沒帶進來的 Windows 檔案的程式、只有 Windows 能跑的按鍵腳本…，註解不算）；有的話什麼都不寫、列出檔案與行號後停下\
它也會列出上游這次的 commit、拿掉的測試（讀 Windows 檔案的），以及 **需要人工移植** 的上游改動

### 同步停下來時

| 訊息 | 原因 | 處理 |
|---|---|---|
| `upstream files no rule sorts` | 上游新增了檔案，不知道該帶進來還是不要 | 在 `sync_upstream.py` 的 `RULES` 加一條 |
| `Windows code would be left` | 上游在要帶進來的檔案裡加了新的 Windows 寫法 | 在 `TRANSFORMS` 加轉換（例如新的 MSVC 函式加進 `CRT_RENAMES`、在 `platform.h`／`files.cpp` 實作），或那個檔案本來就不該帶進來（例如只有 Windows 能跑的按鍵腳本）就在 `RULES` 加一條 drop |
| `changed here by hand` | 有人手改了同步來的檔案 | 把改動移到轉換規則或 macOS 檔案，再同步（`SYNC=--force` 直接覆蓋） |
| `does not contain the last synced` | 指定的 commit 比上次同步的舊、或在別的分支 | 確認 `--ref`；真的要就 `SYNC=--force` |

改完轉換規則後跑 `make test`（`macos/tests/test_sync.py` 有每種轉換的測試）

### 人工移植

同步報告的 `to port by hand` 列出上游改到、而 macOS 版有對應實作的檔案：

| 上游 | macOS | 內容 |
|---|---|---|
| `cpp/tip/text_service.cpp`、`.h` | `macos/ime/frontend.cpp`、`.h` | 按鍵、組字、要顯示什麼 |
| `cpp/tip/ui.cpp`、`.h`、`appearance.*` | `macos/ime/panels.mm`、`.h` | 視窗、自訂外觀 |
| `cpp/common/anim_image.cpp` | `macos/common/anim_image.mm` | 動圖的解碼（標頭 `anim_image.h` 照搬） |
| `cpp/server/engine_main.cpp` | `macos/engine/host.cpp` | 引擎的請求與回覆（新的 `op`、回覆裡新的欄位） |
| `cpp/tip/langbar.cpp` | `macos/ime/controller.mm` | 輸入選單裡的設定（上游新增設定時，常用的加一項） |
| `installer/src/Settings.cs` | `macos/apps/settings.mm` | 設定頁的請求（新的 `op`、設定的預設值也在 `userdata.h`） |
| `installer/src/Lookup.cs` | `macos/apps/lookup.mm` | 框選查詢 |
| `settings/ui/*`（照搬進來） | `macos/apps/mac.js` | 上游改到 Windows 專用的列或說明時，更新要藏或改寫的清單（`make test` 的 `test_helpers.py` 會檢查畫面上不剩 Windows 字樣） |
| `cpp/tools/tsf_test.cpp`、`e2e.ps1`、`tools/e2e_all.ps1` | `macos/tests/keyscript.h` | 實機測試的按鍵語法與選項（`make e2e`、`make live` 共用；不認得的選項會停下） |
| `README.md`、`docs/development.md` | `README.md`、`macos/README.md` | 說明文件 |

做法：`git -C ../DualityIME diff <上次> <這次> -- <檔案>`（報告裡有完整指令）看上游改了什麼，在對應的 macOS 檔案做同樣的改動，再 `make e2e`：上游新增的實機測試案例會自動跑到 macOS 前端上（裝起來後 `make live` 跑到真的文字框裡）\
macOS 的這幾個檔案刻意保留上游的函式名稱、順序與註解，對照起來比較快

## 與 Windows 版行為上的差異

- 中／英模式所有文字框共用（Windows 是每個程式各自的），切換到這個輸入法時套用「開啟時的模式」
- 文字框失去焦點時（切到別的程式或別的欄位），打到一半的字照畫面上的樣子送出（macOS 的組字不能留在背景的程式裡）
- macOS 的鍵盤事件只帶修飾鍵：Control＋標點無法得知是否同時按著別的鍵（上游的 `{^^,}` 案例在 macOS 略過）
- Caps Lock 開著時 Shift＋字母在 macOS 打出大寫，Windows 打出小寫：送進引擎前照 Windows 的方式轉換（引擎用它判斷「一定是英文」）
- 輸入法用 ABC 配置讀按鍵（大千注音依按鍵位置），不管使用者打英文用的是哪個配置
- 視窗的位置照上游 `place_ui`：終端機（Terminal、iTerm2…）只告訴開頭那一格，其餘照「中文、注音兩格，英數一格」推算；回報「游標到行尾」的過寬位置用左緣（上游給 IMM32 程式的）；只給每個字開頭的程式（Chrome、VS Code）用字距推算最後一個字，推不準時補字提示放到字的下方，並稍後再問一次位置（上游等 App 的 `OnLayoutChange`，macOS 沒有這種通知）。新打的字還問不到位置時，提示留在上次的位置，不退回文字開頭：VS Code 的終端機要到下一個按鍵才回報新字的位置，而且回報的是它自己隱藏的輸入框裡的位置（字型和畫面上不同，又會往左捲），比第一個字還左邊的位置不採用
- 框選查詢的選取文字由輸入法向文字框要（InputMethodKit），不需要權限，但只在能打字的地方有；Windows 版用 UI Automation，網頁內文也選得到
- 設定頁（上游的網頁）在 mac 上由 `mac.js` 調整：Windows 專用的列不顯示；視窗放大或全螢幕時內容跟著變寬（最多 1200）並置中（上游固定 880 寬、靠左，Windows 版全螢幕時右邊整片空著）；繁簡切換快捷鍵不接受 Control＋F1～F8（macOS 預設的鍵盤操作快速鍵，系統會先攔走：預設的 Ctrl+F1 在 mac 上要換一組）
- 中／英、全形的提示框不會跟著游標移動（Windows 版跟著系統游標；macOS 沒有可以讀的系統游標）
- 熱鍵（#32 繁簡切換、#36 日文）：上游的 Control＋F1～F8（預設 Ctrl+F1、Ctrl+F2、Ctrl+F6／F7／F8）在 macOS 是系統的「鍵盤操作」快速鍵，系統會先攔走，所以讀成 ⌘＋同一個 F 鍵（`frontend.cpp` `parse_hotkey`；設定頁顯示成 ⌘：`settings.mm` `as_on_macos`、`mac.js`；`make e2e`、`make live` 也把案例裡的 `{^F1}`～`{^F8}` 打成 ⌘＋F）。設定頁也接受 ⌘＋F1～F12（Win+F2 的寫法），不接受 ⌘＋字母（各程式的快速鍵）。Windows 版匯出的設定照這樣用，不必改（使用者 2026-12-03）
- 日文（#36）：中文／日文、中日混打／純日文、假名鎖定也可以從選單列的輸入選單切換（Windows 版用工作列的按鈕與右鍵選單），選單會勾選目前的模式與假名鎖定（Windows 版的工作列圖示會換成日文、片假名的圖示）。F6～F8（轉換假名）在 mac 鍵盤上若是媒體鍵要同時按 fn
- 符號鍵盤自訂（#69）：頁籤名稱與按鍵上的 emoji 由 AppKit 的字型備援直接畫成彩色（Windows 版另外用 Direct2D 畫）
- 「訊息提示」視窗（#73：Windows 收不到放開的鍵時，在游標旁提示「Insert 沒有放開」）與卡住的鍵的共用紀錄都沒有：macOS 的按鍵事件不會漏掉放開；自訂外觀也就不列「訊息提示」（`mac.js`）
- 遊戲模式、Java 視窗的特別通知（macOS 的 Java 程式照一般方式回報位置）、密碼框判斷（macOS 在密碼框會自動關掉輸入法）、設定頁的「設為預設輸入法」與解除安裝（`make uninstall`）都不需要

## 還沒移植

- 舊版（智慧輸入 2.x）備份檔的轉換：設定視窗會請使用者先在 Windows 用 3.x 匯出
- 框選查詢在不能輸入的文字上（需要「輔助使用」權限讀選取的文字）
- 安裝檔（`.pkg`）、程式碼簽章與公證、自動更新
