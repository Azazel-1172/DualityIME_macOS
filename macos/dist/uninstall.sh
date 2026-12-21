#!/bin/sh
# 兩儀輸入法 macOS 版：移除（做的事和 make uninstall 一樣；打字記憶和設定留在 ~/Library/Application Support/DualityIME）
INSTALL_DIR="$HOME/Library/Input Methods"

"$INSTALL_DIR/DualityIME.app/Contents/MacOS/DualityIME" --unregister 2>/dev/null || true
pkill -x DualityIME 2>/dev/null || true
rm -rf "$INSTALL_DIR/DualityIME.app"
rm -rf "/Applications/兩儀輸入法 設定.app" "$HOME/Applications/兩儀輸入法 設定.app"
echo "已移除兩儀輸入法。打字記憶和設定還留在 ~/Library/Application Support/DualityIME"
