# 兩儀輸入法 macOS 版：工作規則

這個 repo 是 [kenny824319/DualityIME](https://github.com/kenny824319/DualityIME)（Windows 版，簡稱上游）的 macOS 版本。完整說明在 `macos/README.md`，先讀它。

## 不可違反

1. **這個 repo 裡沒有任何 Windows 程式碼。** 不加 Win32／TSF／COM／MSVC 專用的程式、`.ps1`／`.cmd`／`.bat`／C#、`os.name == "nt"` 分支、`%APPDATA%` 路徑。上游的 Windows 部分只在 `../DualityIME` 裡參考，不複製過來。
2. **同步來的檔案不手改。** `macos/sync/upstream.lock.json` 列出的檔案（`engine/`、`cpp/engine/`、`cpp/tools/trace.cpp`、`data/`、`tests/`、`tools/`…）由 `make sync` 產生；`.claude/settings.json` 的 hook 會擋下對它們的 Edit／Write。要改行為：
   - 是轉換的問題 → 改 `macos/sync/sync_upstream.py`（`RULES`、`TRANSFORMS`、`CRT_RENAMES`、`PY_REPLACE`），在 `macos/tests/test_sync.py` 加測試，再 `make sync`
   - 是 macOS 平台層 → 改 `macos/engine/platform.h`、`files.cpp`
   - 是引擎本身的錯 → 那是上游的程式碼：告訴使用者，請他回報給上游，不要在這裡分岔
3. **測試不碰使用者真正的資料**（`~/Library/Application Support/DualityIME`）：用暫存資料夾，或 `DUALITYIME_USER_DIR`。

## 移植上游前端的改動

`make sync` 的報告列出 `to port by hand` 時，照 `macos/README.md`「人工移植」的對應表，在 macOS 檔案做同樣的改動：

- `macos/ime/frontend.cpp` 對應 `cpp/tip/text_service.cpp`、`macos/engine/host.cpp` 對應 `cpp/server/engine_main.cpp`、`macos/ime/panels.mm` 對應 `cpp/tip/ui.cpp`：保持上游的函式名稱、順序與註解，改動才對得起來
- 上游新增設定（`engine/config.py` 的 `DEFAULTS`）時：加進 `macos/apps/userdata.h` 的 `config_defaults`（設定頁才存得進去），常用的也加進 `macos/ime/controller.mm` 的輸入選單
- 上游改 `installer/src/Settings.cs`、`Lookup.cs` → `macos/apps/settings.mm`、`lookup.mm`；改到 `settings/ui`（照搬進來）的 Windows 專用部分 → `macos/apps/mac.js` 的清單
- 改完一定跑 `make e2e`（上游的實機測試案例經 macOS 前端跑一遍）

## 檢查

- `make check`：建置、`make test`（Python 引擎與同步工具的單元測試）、`make compare`（Python／C++ 引擎逐鍵比對）、`make e2e`
- 改到視窗時 `make preview`，看 `macos/build/preview/*.png`
- 輸入法本身（InputMethodKit）只能裝起來實際打字驗證：`make install` 會改使用者的輸入法設定，先問過使用者。第一次裝要使用者自己到系統設定加進輸入方式（macOS 不讓程式代勞）；不要直接執行 `macos/build/DualityIME.app`（LaunchServices 會多登記一份同 ID 的，系統設定就列不出它）
- `make live`：同一批按鍵腳本經裝好的輸入法打進真的文字框（記憶用暫存資料夾）。要螢幕解鎖，跑的時候會搶走鍵盤焦點幾分鐘，所以也先問過使用者；改到 `controller.mm`、`panels.mm`、`main.mm` 之後跑

## 環境

- 只用 Xcode 命令列工具（clang++、unifdef、codesign），沒有 Xcode、CMake
- numpy 是 x86_64 版時，Python 測試用 `arch -x86_64 python3`（Makefile 自動判斷）
