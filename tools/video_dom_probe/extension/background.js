// Only forward bounded integer arrays from the active top-level document.
// No URL, tab title, source, playback data or image leaves the browser.
const host = 'org.sunshine3d.video';
let port, owner, idle, reconnectAfter = 0, sequence = 0, accepted = 0;
// A delayed hide or failed focus check from one document must never cancel
// a pending sample from the incoming document.
const pending = new Map();

function release(reason) {
  owner = undefined;
  if (port) {
    // Revoke immediately but keep the process warm across a quick tab switch.
    port.postMessage([3, Date.now(), 0, reason]);
    clearTimeout(idle);
    idle = setTimeout(() => {
      port?.disconnect();
      port = undefined;
    }, 2000);
  }
}

function send(report, sender, at) {
  if (Date.now() < reconnectAfter) return;
  clearTimeout(idle);
  if (!port) {
    const connection = chrome.runtime.connectNative(host);
    port = connection;
    connection.onDisconnect.addListener(() => {
      const error = chrome.runtime.lastError;
      if (connection !== port) return;
      port = undefined;
      owner = undefined;
      reconnectAfter = Date.now() + 5000;
      if (error) console.warn('Sunshine 3D native bridge unavailable', error.message);
    });
  }
  owner = {tab: sender.tab.id, window: sender.tab.windowId, document: sender.documentId};
  port.postMessage([3, at, ...report]);
}

chrome.runtime.onMessage.addListener((report, sender) => {
  if (sender.id !== chrome.runtime.id || !sender.tab || sender.frameId !== 0 ||
      !sender.documentId || !/^https?:\/\//.test(sender.url || '') || !Array.isArray(report)) return;
  const doc = sender.documentId;
  if (!report.length || (report.length === 1 && Number.isInteger(report[0]) && report[0] >= 4 && report[0] <= 10)) {
    if (pending.get(doc)?.tab === sender.tab.id) pending.delete(doc);
    if (owner?.tab === sender.tab.id && owner.document === doc) release(report[0] || 4);
    return;
  }
  if (report.length < 15 || report.length > 244 || !Number.isInteger(report[3])) return;
  const frameFields = report.length - 4 - report[3] * 11;
  if ((sender.documentLifecycle && sender.documentLifecycle !== 'active') ||
      report[3] < 1 || report[3] > 16 || frameFields < 0 || frameFields > 64 || frameFields % 4 ||
      !report.every(n => Number.isSafeInteger(n) && Math.abs(n) <= 2147483647)) return;
  const ticket = ++sequence;
  const at = Date.now();
  pending.set(doc, {ticket, tab: sender.tab.id, window: sender.tab.windowId});
  Promise.all([chrome.windows.get(sender.tab.windowId), chrome.tabs.get(sender.tab.id)])
    .then(([win, tab]) => {
      if (pending.get(doc)?.ticket !== ticket || ticket <= accepted ||
          Date.now() - at > 250 || !win.focused || !tab.active ||
          tab.windowId !== win.id || tab.discarded) return;
      accepted = ticket;
      send(report, sender, at);
    }).catch(() => {}).finally(() => {
      if (pending.get(doc)?.ticket === ticket) pending.delete(doc);
    });
});

function request(tabId, retry = true) {
  chrome.tabs.sendMessage(tabId, 'sample', {frameId: 0}).catch(() => {
    // A just-activated document may still be installing its listener.
    if (retry) setTimeout(() => request(tabId, false), 100);
  });
}
chrome.tabs.onActivated.addListener(({tabId, windowId}) => {
  for (const [doc, item] of pending) {
    if (item.window === windowId && item.tab !== tabId) pending.delete(doc);
  }
  if (owner?.window === windowId && owner.tab !== tabId) release(1);
  request(tabId);
  // WinEvents can retire the first report just after tab activation.
  setTimeout(() => request(tabId, false), 80);
});
chrome.windows.onFocusChanged.addListener(windowId => {
  for (const [doc, item] of pending) {
    if (item.window !== windowId) pending.delete(doc);
  }
  if (owner && owner.window !== windowId) release(2);
  if (windowId !== chrome.windows.WINDOW_ID_NONE) {
    chrome.tabs.query({windowId, active: true}).then(tabs => {
      if (tabs.length) request(tabs[0].id);
    }).catch(() => {});
  }
});
chrome.tabs.onRemoved.addListener(tabId => {
  for (const [doc, item] of pending) {
    if (item.tab === tabId) pending.delete(doc);
  }
  if (owner?.tab === tabId) release(3);
});
chrome.tabs.onUpdated.addListener((tabId, change) => {
  // Same-document navigation also reports "loading". The outgoing document
  // releases on pagehide and the active document rechecks its live bounds.
  if (change.status === 'loading' || change.status === 'complete') request(tabId);
});
