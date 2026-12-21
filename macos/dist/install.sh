#!/bin/sh
# 兩儀輸入法 macOS 版：從 make dist 的安裝包安裝（做的事和 make install 一樣）
#   打開「終端機」，輸入 bash 加一個空白，把這個檔案拖進視窗，按 Return
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
IME="$HERE/DualityIME.app"
LAUNCHER="$HERE/兩儀輸入法 設定.app"
INSTALL_DIR="$HOME/Library/Input Methods"
if [ -w /Applications ]; then APPS_DIR=/Applications; else APPS_DIR="$HOME/Applications"; fi
LSREGISTER=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister

if [ ! -d "$IME" ] || [ ! -d "$LAUNCHER" ]; then
    echo "找不到 DualityIME.app：請在解壓縮後的資料夾裡執行這個檔案"
    exit 1
fi

# macOS 13.3 以後（引擎寫數字用的 std::to_chars 從 13.3 才有）
ver=$(sw_vers -productVersion)
if ! echo "$ver" | awk -F. '{ exit !($1 > 13 || ($1 == 13 && $2 >= 3)) }'; then
    echo "這台 Mac 是 macOS $ver：兩儀輸入法需要 macOS 13.3 以後"
    exit 1
fi

# 從網路下載的檔案帶有隔離標記；這個安裝包沒有 Apple 公證，不拿掉的話 macOS 會擋下輸入法
xattr -dr com.apple.quarantine "$IME" "$LAUNCHER" 2>/dev/null || true

pkill -x DualityIME 2>/dev/null || true
mkdir -p "$INSTALL_DIR" "$APPS_DIR"
rsync -a --delete "$IME/" "$INSTALL_DIR/DualityIME.app/"
rsync -a --delete "$LAUNCHER/" "$APPS_DIR/兩儀輸入法 設定.app/"
xattr -dr com.apple.quarantine "$INSTALL_DIR/DualityIME.app" "$APPS_DIR/兩儀輸入法 設定.app" 2>/dev/null || true
"$LSREGISTER" -f "$APPS_DIR/兩儀輸入法 設定.app" 2>/dev/null || true
"$INSTALL_DIR/DualityIME.app/Contents/MacOS/DualityIME" --register || true

echo
# 同一個 DualityIME.app 裡有 Apple 晶片和 Intel 兩份程式，macOS 自己挑這台用的（uname -m 在 Rosetta 的終端機裡會說 x86_64）
if [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = "1" ]; then chip="Apple 晶片"; else chip="Intel"; fi
echo "已安裝兩儀輸入法 $(cat "$HERE/VERSION" 2>/dev/null)（$chip）"
echo "第一次安裝：到「系統設定 > 鍵盤 > 文字輸入 > 輸入方式 > 編輯…」，按「＋」，"
echo "在「繁體中文」底下加入「兩儀輸入法」；清單裡找不到時，登出再登入一次再加"
echo "設定視窗：「應用程式」裡的「兩儀輸入法 設定」"
