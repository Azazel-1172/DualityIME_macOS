// The settings page (upstream's settings/ui, brought in by make sync as it is) in macOS's window
// (macos/apps/settings.mm), run before the page's own scripts. It gives the page what it talks to Windows' WebView2
// through - window.chrome.webview: postMessage, and replies as "message" events - here to settings.mm; and as the
// page draws itself, leaves out what is Windows' only and words a few lines for macOS.
// When upstream changes settings/ui, make sync lists it under "to port by hand": check the lists below then (a row
// renamed upstream comes back here, shown as Windows' - it does nothing harmful).
"use strict";
(() => {
  const listeners = [];
  window.chrome = window.chrome || {};
  window.chrome.webview = {
    postMessage: (m) => window.webkit.messageHandlers.dime.postMessage(JSON.stringify(m)),
    addEventListener: (type, f) => { if (type === "message") listeners.push(f); },
    removeEventListener: (type, f) => {
      const i = listeners.indexOf(f);
      if (i >= 0) listeners.splice(i, 1);
    },
  };
  // settings.mm's replies: {id, ok, result, error}, as WebView2 hands the page a message
  window.__dimeReply = (m) => { for (const f of listeners.slice()) f({ data: m }); };

  // Windows' only: the rows (their titles), the help topics and the questions left out
  const ROWS = new Set([
    "設為預設輸入法",           // Windows' default input method (macOS: the order of the input sources)
    "遊戲中 Shift 交給遊戲",     // Windows' game detection
    "解除安裝兩儀輸入法",       // the Windows uninstaller (macOS: make uninstall)
  ]);
  const TOPICS = new Set(["遊戲中 Shift 交給遊戲"]);
  const QUESTIONS = new Set(["玩遊戲時按鍵被輸入法攔截怎麼辦？", "遊戲聊天框打不出中文？"]);
  // what is said otherwise on macOS
  const WORDS = [
    ["前往 Windows 設定", "前往系統設定"],
    ["請檢查工作列的輸入法圖示", "請檢查選單列的輸入法圖示"],
    ["（或用滑鼠左鍵點擊圖示）", "（或點選單列的圖示，選「中英混打」）"],
    ["預設外觀會自動跟隨 Windows 系統的主題模式", "預設外觀會自動跟隨 macOS 的外觀（淺色／深色）"],
    ["Windows 系統", "macOS"],
    // (macOS's own keys: Control+F1 to F8 move the keyboard focus - the input method never gets them; upstream's Ctrl+F1
    // to F8 are ⌘ + the same F key here: frontend.cpp parse_hotkey, settings.mm as_on_macos)
    ["開啟後，程式中相同組合的快捷鍵會失效。",
     "開啟後，程式中相同組合的快捷鍵會失效。mac 上 Control＋F1～F8 是系統的鍵盤操作快速鍵，所以用 ⌘＋F 鍵（例如 ⌘＋F2）。"],
    ["Ctrl + F1", "⌘ + F1"], ["Ctrl + F2", "⌘ + F2"], ["Ctrl + F6", "⌘ + F6"], ["Ctrl + F7", "⌘ + F7"],
    ["Ctrl + F8", "⌘ + F8"],
    ["Win+", "⌘+"],  // (a key box: the setting as the page writes it)
    // 日文 (#36): the menu bar's input menu ticks the kana lock (no taskbar icon here); it switches too
    ["；工作列的圖示也會變成片假名。", "；選單列的輸入選單也會勾選「只打片假名」。"],
    ["開啟後，程式中的 F6、F7、F8 在打日文時會失效。",
     "開啟後，程式中的 F6、F7、F8 在打日文時會失效。mac 鍵盤的 F6～F8 若是媒體鍵，要同時按 fn。"],
    ["模式提示、訊息提示、", "模式提示、"],  // (no 訊息提示 here: see LOOK_WINDOWS below)
  ];

  // a wide window (full screen): the page grows with it as far as it still reads well (a row's title and its switch
  // not too far apart), in the middle of the room left - upstream's stays 880 wide at the left, the rest empty
  document.addEventListener("DOMContentLoaded", () => {
    // 自訂外觀's 訊息提示 (#73): a box for keys Windows keeps held ("Insert 沒有放開") - none on macOS, so no look for it
    if (typeof LOOK_WINDOWS !== "undefined") {
      const i = LOOK_WINDOWS.findIndex(([key]) => key === "notice");
      if (i >= 0) LOOK_WINDOWS.splice(i, 1);
    }
    const style = document.createElement("style");
    style.textContent = "#main .page { max-width: clamp(880px, 72vw, 1200px); margin-inline: auto; }";
    document.head.appendChild(style);
  });

  function reword(node) {
    let t = node.nodeValue;
    if (!t) return;
    for (const [from, to] of WORDS) if (t.includes(from) && !t.includes(to)) t = t.split(from).join(to);
    if (t !== node.nodeValue) node.nodeValue = t;
  }

  function tidy(root) {
    if (!(root instanceof Element)) {
      if (root.nodeType === Node.TEXT_NODE) reword(root);
      return;
    }
    if (root.matches(".row") && ROWS.has(root.querySelector(".row-title")?.textContent.trim())) return root.remove();
    for (const title of root.querySelectorAll(".row-title"))
      if (ROWS.has(title.textContent.trim())) title.closest(".row")?.remove();
    for (const title of root.querySelectorAll(".topic-title"))
      if (TOPICS.has(title.textContent.trim())) title.closest(".topic")?.remove();
    for (const q of root.querySelectorAll("details.faq > summary"))
      if (QUESTIONS.has(q.textContent.trim())) q.parentElement.remove();
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
    for (let n = walker.nextNode(); n; n = walker.nextNode()) reword(n);
  }

  new MutationObserver((changes) => {
    for (const c of changes) {
      if (c.type === "characterData") reword(c.target);
      else for (const n of c.addedNodes) tidy(n);
    }
  }).observe(document, { childList: true, subtree: true, characterData: true });
})();
