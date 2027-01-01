// Only forward bounded integer arrays from the active top-level document.
// No URL, tab title, source, playback data or image leaves the browser.
const host = 'org.sunshine3d.video';
const noVisiblePlayer = 5, suspensionMs = 4000, reportLifetimeMs = 800;
let port, owner, idle, reconnectAfter = 0, sequence = 0, accepted = 0;
// A delayed hide or failed focus check from one document must never cancel
// a pending sample from the incoming document.
const pending = new Map();
// A competing window still needs to pass the helper's actual player and
// viewport checks. Keep the previous document live while the reply travels.
const claims = new Map();

function closeIfIdle(delay = 2000) {
  clearTimeout(idle);
  const connection = port, released = owner;
  idle = setTimeout(() => {
    if (connection !== port || owner !== released) return;
    owner = undefined;
    claims.clear();
    port = undefined;
    connection.disconnect();
  }, delay);
}

function withdrawClaims(matches, reason) {
  for (const [token, claim] of claims) {
    if (!matches(claim)) continue;
    claims.delete(token);
    if (owner?.token !== token) port?.postMessage([3, Date.now(), 0, reason, token]);
    if (port && !owner && !claims.size) closeIfIdle();
  }
}

function release(reason) {
  // Scrolling can move the whole player out of view. Withdraw the geometry
  // immediately and remember only which document may report fresh bounds.
  const token = owner.token;
  const suspend = reason === noVisiblePlayer && !owner.until;
  if (suspend) owner.until = Date.now() + suspensionMs;
  else owner = undefined;
  if (port) {
    port.postMessage([3, Date.now(), 0, reason, token]);
    closeIfIdle(suspend ? suspensionMs : 2000);
  }
}

function send(report, sender, at, focused, version) {
  if (Date.now() < reconnectAfter) return;
  if (!port) {
    const connection = chrome.runtime.connectNative(host);
    port = connection;
    connection.onDisconnect.addListener(() => {
      const error = chrome.runtime.lastError;
      if (connection !== port) return;
      port = undefined;
      owner = undefined;
      claims.clear();
      reconnectAfter = Date.now() + 5000;
      if (error) console.warn('Sunshine 3D native bridge unavailable', error.message);
    });
    connection.onMessage.addListener(reply => {
      if (connection !== port || !Array.isArray(reply) || reply.length !== 3) return;
      const [token, at, ok] = reply;
      const claim = claims.get(token);
      if (!claim || at < claim.first || at > claim.last) return;
      if (at === claim.last) claims.delete(token);
      if (ok !== 1 || Date.now() - at > reportLifetimeMs) return;
      clearTimeout(idle);
      owner = claim;
    });
  }
  const token = report[0];
  if (focused && (!owner || owner.token !== token || owner.document !== sender.documentId || claims.size)) {
    for (const [key, claim] of claims) {
      if (at - claim.last > reportLifetimeMs) claims.delete(key);
    }
    const first = claims.get(token)?.first ?? at;
    claims.set(token, {tab: sender.tab.id, window: sender.tab.windowId, document: sender.documentId, token, first, last: at});
    if (!owner) closeIfIdle();
  } else {
    clearTimeout(idle);
    owner.until = 0;
  }
  // V4/V6 can only refresh a document whose Win32 window the bridge already
  // verified. Never let it claim whichever window now has keyboard focus.
  port.postMessage([focused ? version : version + 1, at, ...report]);
}

chrome.runtime.onMessage.addListener((message, sender) => {
  // Explicitly tag the new stride. Four additional coordinates would
  // otherwise be indistinguishable from one competing iframe.
  const version = message?.version === 5 ? 5 : 3;
  const report = version === 5 ? message.report : message;
  if (sender.id !== chrome.runtime.id || !sender.tab || sender.frameId !== 0 ||
      !sender.documentId || !/^https?:\/\//.test(sender.url || '') || !Array.isArray(report)) return;
  const doc = sender.documentId;
  const inactive = sender.documentLifecycle && sender.documentLifecycle !== 'active';
  if (inactive || !report.length || (report.length === 1 && Number.isInteger(report[0]) && report[0] >= 4 && report[0] <= 10)) {
    if (pending.get(doc)?.tab === sender.tab.id) pending.delete(doc);
    withdrawClaims(claim => claim.tab === sender.tab.id && claim.document === doc, inactive ? 4 : report[0] || 4);
    if (owner?.tab === sender.tab.id && owner.document === doc) release(inactive ? 4 : report[0] || 4);
    return;
  }
  const stride = version === 5 ? 15 : 11;
  if (report.length < 4 + stride || report.length > 4 + 16 * stride + 64 || !Number.isInteger(report[3])) return;
  const frameFields = report.length - 4 - report[3] * stride;
  if (report[3] < 1 || report[3] > 16 || frameFields < 0 || frameFields > 64 || frameFields % 4 ||
      !report.every(n => Number.isSafeInteger(n) && Math.abs(n) <= 2147483647)) return;
  const at = Date.now();
  // During a scroll the next frame can arrive before Chrome answers the
  // previous check. Keep only the newest geometry, without extending the
  // check's deadline or moving it ahead of a newer focused document.
  const previous = pending.get(doc);
  if (previous && previous.tab === sender.tab.id && previous.window === sender.tab.windowId &&
      previous.report[0] === report[0] && at - previous.started <= 250) {
    previous.report = report;
    previous.version = version;
    previous.at = at;
    return;
  }
  const ticket = ++sequence;
  const check = {tab: sender.tab.id, window: sender.tab.windowId, started: at, at, report, version};
  pending.set(doc, check);
  Promise.all([chrome.windows.get(check.window), chrome.tabs.get(check.tab)])
    .then(([win, tab]) => {
      if (pending.get(doc) !== check) return;
      pending.delete(doc);
      if ((win.focused && ticket <= accepted) || Date.now() - check.started > 250 ||
          tab.id !== check.tab || win.id !== check.window) return;
      const current = owner?.tab === tab.id && owner.document === doc && owner.window === win.id;
      if (!tab.active || tab.windowId !== win.id || tab.discarded || win.state === 'minimized') {
        withdrawClaims(claim => claim.tab === tab.id && claim.document === doc, 4);
        if (current) release(4);
        return;
      }
      const sameDocument = current && owner.token === check.report[0];
      if (owner?.until && owner.tab === tab.id && !sameDocument) release(1);
      if (!win.focused && (!sameDocument || (owner.until && Date.now() >= owner.until))) return;
      // A background heartbeat must not cancel an outstanding request from
      // the focused window. A focused player wins on native acceptance.
      if (win.focused) accepted = ticket;
      send(check.report, sender, check.at, win.focused, check.version);
    }).catch(() => {
      if (pending.get(doc) === check) pending.delete(doc);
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
  withdrawClaims(claim => claim.window === windowId && claim.tab !== tabId, 1);
  if (owner?.window === windowId && owner.tab !== tabId) release(1);
  request(tabId);
  // WinEvents can retire the first report just after tab activation.
  setTimeout(() => request(tabId, false), 80);
});
chrome.windows.onFocusChanged.addListener(windowId => {
  for (const [doc, item] of pending) {
    if (item.window !== windowId) pending.delete(doc);
  }
  // The bridge resolves a new HWND on receipt. A sibling browser window
  // can have focus by then, so retire unconfirmed claims on a focus change.
  // A confirmed owner already has a binding and can keep refreshing it.
  withdrawClaims(claim => claim.window !== windowId, 2);
  if (windowId !== chrome.windows.WINDOW_ID_NONE) {
    chrome.tabs.query({windowId, active: true}).then(tabs => {
      if (tabs.length) request(tabs[0].id);
    }).catch(() => {});
  }
});
function forgetTab(tabId, reason) {
  for (const [doc, item] of pending) {
    if (item.tab === tabId) pending.delete(doc);
  }
  withdrawClaims(claim => claim.tab === tabId, reason);
  if (owner?.tab === tabId) release(reason);
}
// A tab moved to another window must establish a fresh HWND binding.
chrome.tabs.onDetached.addListener(tabId => forgetTab(tabId, 1));
chrome.tabs.onRemoved.addListener(tabId => forgetTab(tabId, 3));
chrome.tabs.onUpdated.addListener((tabId, change) => {
  // Same-document navigation also reports "loading". The outgoing document
  // releases on pagehide and the active document rechecks its live bounds.
  if (change.status === 'loading' && owner?.until && owner.tab === tabId) forgetTab(tabId, 1);
  if (change.status === 'loading' || change.status === 'complete') request(tabId);
});
