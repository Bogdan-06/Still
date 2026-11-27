#pragma once

namespace still {
// The guard only reports whether discarding this document is safe enough to consider.
// Native audio, permission, navigation, and download checks still apply.
inline constexpr wchar_t sleep_guard[] = LR"JS(
(() => {
  'use strict';
  let risky = false;
  const mark = () => {
    if (risky) return;
    risky = true;
    try { chrome.webview.postMessage('still.protect'); } catch {}
  };
  const selector = 'input,select,textarea,form,[contenteditable]:not([contenteditable="false"]),iframe,frame,object,embed,audio,video,canvas';
  const query = Document.prototype.querySelector;
  for (const name of ['input','change','beforeinput','compositionstart','drop','paste','submit',
                       'pointerdown','keydown','playing','dragexit']) {
    addEventListener(name, mark, {capture: true, passive: true});
  }
  const rtc = globalThis.RTCPeerConnection;
  if (rtc) {
    try {
      const protectedRtc = new Proxy(rtc, {construct(target, args, newTarget) {
        mark(); return Reflect.construct(target, args, newTarget);
      }});
      globalThis.RTCPeerConnection = protectedRtc;
      if (globalThis.webkitRTCPeerConnection === rtc) globalThis.webkitRTCPeerConnection = protectedRtc;
    } catch { mark(); }
  }
  Object.defineProperty(globalThis, '__stillMaySleep', {
    configurable: false, writable: false,
    value: () => {
      if (!risky && query.call(document, selector)) mark();
      return !risky && document.readyState === 'complete';
    }
  });
})();
)JS";
} // namespace still
