import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {createHash} from 'node:crypto';
import vm from 'node:vm';

const read = name => readFileSync(new URL('../../tools/video_dom_probe/' + name, import.meta.url), 'utf8');
const manifest = JSON.parse(read('extension/manifest.json'));
const id = createHash('sha256').update(Buffer.from(manifest.key, 'base64')).digest('hex')
  .slice(0, 32).replace(/./g, c => String.fromCharCode(97 + Number.parseInt(c, 16)));

test('unpacked extension, bridge and registration use the same identity', () => {
  assert.ok(read('native_bridge.cpp').includes('chrome-extension://' + id + '/'));
  assert.ok(read('register-browser.ps1').includes(id));
  assert.deepEqual(manifest.permissions, ['nativeMessaging']);
  assert.equal(manifest.content_scripts[0].all_frames, false);
});

function worker(clock = Date) {
  const handlers = {}, output = [];
  const on = name => ({addListener: fn => { handlers[name] = fn; }});
  const tab = {id: 1, windowId: 2, active: true};
  const sender = {id, tab, documentId: 'page', frameId: 0, url: 'https://example.org/video'};
  const chrome = {
    runtime: {id, onMessage: on('message'), connectNative(name) {
      assert.equal(name, 'org.sunshine3d.video');
      return {onDisconnect: on('disconnect'), onMessage: on('reply'), disconnect() {}, postMessage(msg) {
        output.push(Array.from(msg));
        if ((msg[0] === 3 || msg[0] === 5) && msg[2] && !handlers.hold) handlers.reply([msg[2], msg[1], 1]);
      }};
    }},
    windows: {WINDOW_ID_NONE: -1, get: async windowId => ({id: windowId, focused: true}), onFocusChanged: on('focus')},
    tabs: {get: async () => tab, query: async () => [], sendMessage: async () => {}, onActivated: on('activated'),
           onDetached: on('detached'), onRemoved: on('removed'), onUpdated: on('updated')},
  };
  vm.runInNewContext(read('extension/background.js'), {chrome, Date: clock, setTimeout() {}, clearTimeout() {}});
  return {handlers, sender, output, chrome};
}
const flush = () => new Promise(resolve => setImmediate(resolve));

test('worker ignores foreign, embedded, malformed, background and superseded reports', async () => {
  const {handlers, sender, output} = worker();
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  for (const change of [{id: 'other'}, {frameId: 1}, {url: 'file:///test'}]) {
    handlers.message(report, {...sender, ...change});
    await flush();
  }
  handlers.message([...report.slice(0, -1), 'string'], sender);
  await flush();
  sender.tab.active = false;
  handlers.message(report, sender);
  await flush();
  sender.tab.active = true;
  handlers.message(report, sender);
  handlers.message([], sender);
  await flush();
  assert.deepEqual(output, []);
  handlers.message(report, sender);
  await flush();
  assert.deepEqual(output[0].slice(2), report);
  assert.equal(output[0][0], 3);
  handlers.updated(1, {status: 'loading'});
  assert.equal(output.length, 1);
  handlers.activated({tabId: 9, windowId: 2});
  assert.deepEqual(output.at(-1).slice(2), [0, 1, 1]);
});

test('a late release from the previous tab cannot cancel a different pending document', async () => {
  const {handlers, sender, output, chrome} = worker();
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  handlers.message(report, sender);
  await flush();
  const next = {...sender, documentId: 'incoming', tab: {...sender.tab, id: 9}};
  const newer = [2, ...report.slice(1)];
  chrome.tabs.get = async id => id === 9 ? next.tab : {...sender.tab, active: false};
  handlers.message(newer, next);
  handlers.message([4], sender);
  handlers.message(report, sender);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), newer);
  handlers.activated({tabId: 10, windowId: 3});
  handlers.removed(1);
  assert.deepEqual(output.at(-1).slice(2), newer);
  handlers.focus(-1);
  assert.deepEqual(output.at(-1).slice(2), newer);
});

test('changing focus cancels in-flight samples and an unfocused window cannot take over', async () => {
  const {handlers, sender, output, chrome} = worker();
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  handlers.message(report, sender);
  handlers.focus(-1);
  await flush();
  chrome.windows.get = async id => ({id, focused: false});
  handlers.message(report, sender);
  await flush();
  assert.deepEqual(output, []);
});

test('focus leaving during a native claim withdraws that document and rejects its late acknowledgment', async () => {
  for (const focus of [-1, 9]) {
    const {handlers, sender, output, chrome} = worker({now: () => 1000});
    const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
    handlers.hold = true;
    handlers.message(report, sender);
    await flush();
    assert.deepEqual(output.at(-1).slice(2), report);
    handlers.focus(focus);
    handlers.reply([1, 1000, 1]);
    chrome.windows.get = async id => ({id, focused: false});
    handlers.message(report, sender);
    await flush();
    assert.deepEqual(output.at(-1), [3, 1000, 0, 2, 1]);
  }
});

test('continuous scrolling publishes the latest geometry even when tab validation takes several frames', async () => {
  let now = 1000;
  const {handlers, sender, chrome, output} = worker({now: () => now});
  const checks = [];
  chrome.tabs.get = () => new Promise(resolve => checks.push(resolve));
  for (let i = 1; i <= 120; ++i) {
    now += 12;
    handlers.message([1, 1920, 1080, 1, 21, 22, 1, 0, i, 1920, 1080, 0, i, 1920, 1080], sender);
    assert.equal(checks.length, 1);
    if (i % 3) continue;
    checks.shift()(sender.tab);
    await flush();
    assert.equal(output.length, i / 3);
    assert.equal(output.at(-1)[1], now);
    assert.equal(output.at(-1)[10], i);
  }
});

test('coalescing cannot extend a stale check or restore a hidden or unfocused tab', async () => {
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  for (const change of ['expired', 'blur', 'hidden', 'tab', 'detached']) {
    let now = 1000;
    const {handlers, sender, chrome, output} = worker({now: () => now});
    const checks = [];
    chrome.tabs.get = () => new Promise(resolve => checks.push(resolve));
    handlers.message(report, sender);
    now += 200;
    handlers.message(report, sender);
    if (change === 'expired') {
      now += 60;
      handlers.message(report, sender);
    }
    if (change === 'blur') handlers.focus(-1);
    if (change === 'hidden') handlers.message([4], sender);
    if (change === 'tab') handlers.activated({tabId: 7, windowId: 2});
    if (change === 'detached') handlers.detached(1);
    checks.shift()(sender.tab);
    await flush();
    assert.deepEqual(output, [], change);
    if (change === 'expired') {
      assert.equal(checks.length, 1);
      checks.shift()(sender.tab);
      await flush();
      assert.equal(output.length, 1);
      assert.equal(output[0][1], now);
    }
  }
});

test('only the same active document can continue reporting after focus leaves its window', async () => {
  const {handlers, sender, output, chrome} = worker();
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  handlers.message(report, sender);
  await flush();
  handlers.focus(-1);
  chrome.windows.get = async id => ({id, focused: false});
  handlers.message(report, {...sender, documentId: 'other'});
  await flush();
  handlers.message([2, ...report.slice(1)], sender);
  await flush();
  assert.equal(output.length, 1);
  const moved = [...report];
  moved[7] = moved[11] = 20;
  handlers.message(moved, sender);
  await flush();
  assert.equal(output[1][0], 4);
  assert.deepEqual(output[1].slice(2), moved);
  handlers.detached(sender.tab.id);
  handlers.message(report, sender);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 1, 1]);
});

test('a focused video takes priority over the retained player even when its check completes later', async () => {
  const {handlers, sender, output, chrome} = worker();
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  const other = {...sender, documentId: 'second', tab: {...sender.tab, id: 7, windowId: 8}};
  const newer = [2, ...report.slice(1)];
  handlers.message(report, sender);
  await flush();
  handlers.focus(8);
  chrome.windows.get = async id => ({id, focused: id === 8});
  chrome.tabs.get = async id => id === 7 ? other.tab : sender.tab;
  // The focused window has no video yet. It cannot release the other window.
  handlers.message([5], other);
  handlers.message(report, sender);
  await flush();
  assert.equal(output.at(-1)[0], 4);
  assert.deepEqual(output.at(-1).slice(2), report);
  let resume;
  chrome.tabs.get = id => id === 7 ? new Promise(resolve => { resume = resolve; }) : Promise.resolve(sender.tab);
  handlers.message(newer, other);
  handlers.message(report, sender);
  await flush();
  resume(other.tab);
  await flush();
  assert.equal(output.at(-1)[0], 3);
  assert.deepEqual(output.at(-1).slice(2), newer);
  handlers.message(report, sender);
  await flush();
  handlers.message([4], sender);
  assert.deepEqual(output.at(-1).slice(2), newer);
});

test('a rejected or withdrawn sibling cannot take the live player while a native check is pending', async () => {
  let now = 1000;
  const {handlers, sender, output, chrome} = worker({now: () => now});
  const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  const other = {...sender, documentId: 'second', tab: {...sender.tab, id: 7, windowId: 8}};
  const small = [2, 1920, 1080, 1, 21, 22, 1, 0, 0, 120, 68, 0, 0, 120, 68];
  handlers.message(report, sender);
  await flush();
  handlers.focus(8);
  chrome.windows.get = async id => ({id, focused: id === 8});
  chrome.tabs.get = async id => id === 7 ? other.tab : sender.tab;
  handlers.hold = true;
  for (let i = 0; i < 6; ++i) {
    now += 250;
    handlers.message(small, other);
    await flush();
    assert.deepEqual(output.at(-1).slice(2), small);
    handlers.message(report, sender);
    await flush();
    assert.deepEqual(output.at(-1).slice(0, 3), [4, now, 1]);
    handlers.reply([2, now, 0]);
  }
  const full = [2, ...report.slice(1)];
  handlers.message(full, other);
  await flush();
  handlers.message([4], other);
  assert.deepEqual(output.at(-1).slice(2), [0, 4, 2]);
  handlers.reply([2, now, 1]);
  handlers.message(report, sender);
  await flush();
  assert.deepEqual(output.at(-1).slice(0, 3), [4, now, 1]);
  now++;
  handlers.message(full, other);
  await flush();
  handlers.reply([2, now, 1]);
  const count = output.length;
  handlers.message(report, sender);
  await flush();
  handlers.message([4], sender);
  assert.equal(output.length, count);
});

test('a minimized or inactive owner releases while unfocused', async () => {
  for (const reason of ['minimized', 'inactive', 'discarded']) {
    const {handlers, sender, output, chrome} = worker();
    const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
    handlers.message(report, sender);
    await flush();
    handlers.focus(-1);
    chrome.windows.get = async id => ({id, focused: false, state: reason === 'minimized' ? reason : 'normal'});
    sender.tab.active = reason !== 'inactive';
    sender.tab.discarded = reason === 'discarded';
    handlers.message(report, sender);
    await flush();
    assert.deepEqual(output.at(-1).slice(2), [0, 4, 1]);
  }
});

function page({innerWidth = 1280, innerHeight = 720, devicePixelRatio = 1.5} = {}) {
  const {handlers, sender, output, chrome: browser} = worker();
  const events = {};
  const observedLayers = new Set();
  const listen = (key, fn) => { events[key] = fn; };
  class Video {
    static NETWORK_LOADING = 2;
    static NETWORK_EMPTY = 0;
    networkState = 1;
    paused = true;
    played = {length: 0};
    getAttribute(name) { return this[name] ?? null; }
    style = {opacity: '1', clipPath: 'none', objectFit: 'contain', objectPosition: '50% 50%',
      borderTopWidth: '0px', borderBottomWidth: '0px', borderLeftWidth: '0px', borderRightWidth: '0px',
      paddingTop: '0px', paddingBottom: '0px', paddingLeft: '0px', paddingRight: '0px'};
    videoWidth = 640;
    videoHeight = 360;
    readyState = 4;
    checkVisibility() { return true; }
    getBoundingClientRect() { return {left: 20, top: 30, right: 660, bottom: 390, width: 640, height: 360}; }
  }
  const player = new Video();
  let frame, heartbeat, recovery, serial = 0, scheduled = 0;
  const videos = [player], iframes = [];
  const location = {href: 'https://example.org/video'};
  const viewport = {scale: 1, addEventListener: (name, fn) => listen('viewport-' + name, fn)};
  const document = {
    addEventListener: listen, hasFocus: () => false,
    getElementsByTagName: q => q === 'video' ? videos : q === 'iframe' ? iframes : [],
    querySelectorAll: q => q === 'video' ? videos : iframes,
  };
  const chrome = {runtime: {id, onMessage: {addListener() {}}, sendMessage: async row => handlers.message(row, sender)}};
  vm.runInNewContext(read('extension/content.js'), {
    URL, getComputedStyle: element => element instanceof Video ? {
      width: element.getBoundingClientRect().width + 'px', height: element.getBoundingClientRect().height + 'px',
      ...element.style,
    } : element.style,
    chrome, document, window: {devicePixelRatio, visualViewport: viewport, addEventListener: listen,
                               location, navigation: {addEventListener: listen}},
    MutationObserver: class {
      constructor(callback) { this.callback = callback; }
      observe(target, options) {
        if (target === document) events.mutations = this.callback;
        else if (options.attributeFilter.includes('style')) {
          observedLayers.add(target);
          events.layers = this.callback;
        }
      }
      disconnect() {
        if (events.layers === this.callback) {
          observedLayers.clear();
          delete events.layers;
        }
      }
    },
    HTMLVideoElement: Video, innerWidth, innerHeight,
    ResizeObserver: class {
      constructor(callback) { this.callback = callback; }
      observe(element) { assert.ok(videos.includes(element) || iframes.includes(element)); events.layout = this.callback; }
      disconnect() { delete events.layout; }
    },
    crypto: {getRandomValues: () => [++serial]},
    requestAnimationFrame(fn) { frame = fn; return ++scheduled; },
    setInterval(fn) { heartbeat = fn; return 2; }, clearInterval() {},
    setTimeout(fn) { recovery = fn; return 3; }, clearTimeout() { recovery = undefined; },
  });
  return {events, observedLayers, output, player, videos, iframes, location, document, viewport, frame: () => frame(), heartbeat: () => heartbeat(),
          scheduled: () => scheduled, retry() { const tick = recovery; recovery = undefined; tick?.(); },
          blur() { browser.windows.get = async id => ({id, focused: false}); handlers.focus(-1); },
          hide() { document.hidden = true; events.visibilitychange(); }};
}

test('the wide movie picture is fitted before scrolling and keeps its player and clip identity', async () => {
  const {player, frame, output, events, blur} = page({innerWidth: 3840, innerHeight: 2160, devicePixelRatio: 1});
  // Chrome's natural size accounts for this stream's non-square pixels.
  Object.assign(player, {videoWidth: 1921, videoHeight: 824});
  let top = 416;
  player.getBoundingClientRect = () => ({left: 277, top, right: 2811, bottom: top + 1425, width: 2534, height: 1425});
  frame();
  await flush();
  assert.equal(output[0][0], 5);
  assert.deepEqual(output[0].slice(9), [277, 416, 2811, 1841, 277, 416, 2811, 1841, 277, 585, 2811, 1672]);
  blur();
  top = -400;
  events.scroll();
  frame();
  await flush();
  assert.equal(output[1][0], 6);
  assert.deepEqual(output[1].slice(2, 9), output[0].slice(2, 9));
  assert.deepEqual(output[1].slice(9), [277, -400, 2811, 1025, 277, 0, 2811, 1025, 277, 0, 2811, 856]);
});

test('a scroll showing only matte keeps the winner and reports a known empty picture until it returns', async () => {
  const {player, frame, output, heartbeat, blur} = page({innerWidth: 1280, innerHeight: 720, devicePixelRatio: 1});
  Object.assign(player, {videoWidth: 1920, videoHeight: 800});
  let top = -580;
  player.getBoundingClientRect = () => ({left: 0, top, right: 800, bottom: top + 800, width: 800, height: 800});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(13), [0, 0, 800, 220, -1, -1, -1, -1]);
  blur();
  top = -500;
  heartbeat();
  await flush();
  assert.equal(output[1][0], 6);
  assert.deepEqual(output[1].slice(2, 9), output[0].slice(2, 9));
  assert.deepEqual(output[1].slice(13), [0, 0, 800, 300, 0, 0, 800, 66]);
  player.style.objectPosition = '50% 0%';
  heartbeat();
  await flush();
  assert.deepEqual(output[2].slice(-4), [-1, -1, -1, -1]);
});

test('a preloaded poster cannot publish decoded bounds before playback or a trusted seek to zero', async () => {
  for (const signal of ['play', 'seeked']) {
    const {player, frame, output, events, heartbeat} = page();
    const event = {target: player, isTrusted: true};
    player.poster = 'preview.png';
    player.currentSrc = 'blob:movie';
    frame();
    await flush();
    const empty = [-1, -1, -1, -1];
    const visible = [30, 45, 990, 585];
    assert.deepEqual(output[0].slice(-4), empty);
    events[signal]({...event, isTrusted: false});
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), empty);
    player.paused = signal !== 'play';
    events[signal](event);
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), visible);
    assert.equal(output.at(-1)[7], output[0][7]);
    player.paused = true;
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), visible);
    player.readyState = 0;
    events.loadstart(event);
    await flush();
    assert.equal(output.at(-1)[7], 0);
    assert.deepEqual(output.at(-1).slice(-4), empty);
    player.readyState = 4;
    events.loadeddata(event);
    await flush();
    assert.notEqual(output.at(-1)[7], output[0][7]);
    assert.deepEqual(output.at(-1).slice(-4), empty);
    player.poster = '';
    events.mutations([{type: 'attributes', target: player}]);
    frame();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), visible);
  }
});

test('a paused player discovered after playback or a detached seek remains visible with a poster attribute', async () => {
  for (const beforeInsertion of [{played: {length: 1}}, {currentTime: 0.1}]) {
    const {player, frame, output} = page();
    Object.assign(player, beforeInsertion, {poster: 'preview.png'});
    frame();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), [30, 45, 990, 585]);
  }
});

test('fullscreen snaps origin and extent independently when a pillarbox switches to a letterbox', async () => {
  const {player, frame, document, output, events} = page({innerWidth: 3840, innerHeight: 2160, devicePixelRatio: 1});
  player.getBoundingClientRect = () => ({left: 0, top: 0, right: 3840, bottom: 2160, width: 3840, height: 2160});
  document.fullscreenElement = player;
  player.contains = node => node === player;
  Object.assign(player, {videoWidth: 640, videoHeight: 480});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(9), [0, 0, 3840, 2160, 0, 0, 3840, 2160, 480, 0, 3360, 2160]);
  Object.assign(player, {videoWidth: 1921, videoHeight: 824});
  events.resize();
  frame();
  await flush();
  assert.deepEqual(output[1].slice(2, -4), output[0].slice(2, -4));
  assert.deepEqual(output[1].slice(-4), [0, 256, 3840, 1903]);
});

test('fullscreen uses the decoded aspect ratio and updates a pillarbox without a clip change', async () => {
  const {player, frame, document, output, events} = page();
  player.getBoundingClientRect = () => ({left: 0, top: 0, right: 1280, bottom: 720, width: 1280, height: 720});
  document.fullscreenElement = player;
  player.contains = node => node === player;
  Object.assign(player, {videoWidth: 640, videoHeight: 480});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(9), [0, 0, 1920, 1080, 0, 0, 1920, 1080, 240, 0, 1680, 1080]);
  Object.assign(player, {videoWidth: 1920, videoHeight: 824});
  events.resize();
  frame();
  await flush();
  assert.deepEqual(output[1].slice(2, -4), output[0].slice(2, -4));
  assert.deepEqual(output[1].slice(-4), [0, 128, 1920, 952]);
});

test('non-default fit, offset, padding, CSS box sizing and scale keep the picture inside its player', async () => {
  const {player, frame, heartbeat, output} = page();
  Object.assign(player, {videoWidth: 120, videoHeight: 100});
  Object.assign(player.style, {width: '320px', height: '180px', boxSizing: 'border-box',
    borderLeftWidth: '2px', paddingLeft: '8px', paddingTop: '10px', paddingRight: '10px', paddingBottom: '10px'});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(-4), [222, 75, 798, 555]);
  Object.assign(player.style, {boxSizing: 'content-box', width: '300px', height: '160px'});
  for (const [fit, position, want] of [
    ['none', 'calc(100% - 8px) 5px', [576, 90, 936, 390]],
    ['scale-down', '0% 100%', [60, 255, 420, 555]],
    ['cover', '50% 50%', [60, 75, 960, 555]],
    ['fill', '50% 50%', [60, 75, 960, 555]],
    ['contain', '100% 0%', [384, 75, 960, 555]],
    ['contain', 'unsupported 50%', [0, 0, 0, 0]],
  ]) {
    Object.assign(player.style, {objectFit: fit, objectPosition: position});
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), want, fit);
    assert.deepEqual(output.at(-1).slice(2, -4), output[0].slice(2, -4));
  }
  Object.assign(player.style, {objectPosition: '50% 50%', rotate: '15deg'});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [0, 0, 0, 0]);
});

test('the worker checks the picture-aware stride and preserves the competing iframe list', async () => {
  const {handlers, sender, output} = worker();
  const legacy = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
  const updated = [...legacy, 240, 0, 1680, 1080, 0, 0, 110, 110];
  for (const report of [legacy, updated.slice(0, -1), [...updated, 'value', 1, 1, 1]]) {
    handlers.message({version: 5, report}, sender);
    await flush();
  }
  assert.equal(output.length, 0);
  handlers.message({version: 5, report: updated}, sender);
  await flush();
  assert.equal(output[0][0], 5);
  assert.deepEqual(output[0].slice(2), updated);
});

test('a single dormant player is discovered on an ancestor style change without another hover or resize', async () => {
  const {events, observedLayers, output, player, frame, scheduled, retry} = page();
  const parent = {style: {opacity: '0', overflowX: 'visible', overflowY: 'visible'}};
  player.parentElement = parent;
  player.checkVisibility = () => parent.style.opacity === '1';
  frame();
  for (let i = 0; i < 5; ++i) retry();
  assert.equal(output.length, 0);
  assert.ok(observedLayers.has(parent));
  parent.style.opacity = '1';
  events.layers();
  events.layers();
  assert.equal(scheduled(), 2);
  frame();
  await flush();
  assert.equal(output.length, 1);
  assert.deepEqual(output[0].slice(6, 9), [2, 3, 1]);
});

test('pointer entry over controls can reveal an unseen player after its initial retries end', async () => {
  const {events, output, player, frame, scheduled, retry} = page();
  let visible = false, checks = 0;
  player.checkVisibility = () => { ++checks; return visible; };
  frame();
  for (let i = 0; i < 10; ++i) retry();
  assert.equal(checks, 6);
  assert.equal(output.length, 0);
  const over = timeStamp => events.pointerover({isTrusted: true, timeStamp, target: {localName: 'div'}});
  over(2000);
  assert.equal(scheduled(), 2);
  frame();
  for (let t = 2001; t < 2250; ++t) over(t);
  assert.equal(scheduled(), 2);
  for (let i = 0; i < 10; ++i) retry();
  assert.equal(checks, 12);
  // The controls become visible first, followed by the video without a DOM or resize event.
  over(4000);
  frame();
  visible = true;
  retry();
  await flush();
  assert.equal(output.length, 1);
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 30, 45, 990, 585, 30, 45, 990, 585]);
});

test('pointer entry leaves ordinary pages and active or hidden players idle', async () => {
  for (const state of ['empty', 'active', 'hidden', 'untrusted']) {
    const {events, output, player, videos, frame, scheduled, hide} = page();
    if (state === 'empty') videos.length = 0;
    if (state === 'hidden' || state === 'untrusted') player.checkVisibility = () => false;
    frame();
    if (state === 'hidden') hide();
    assert.equal(events.mousemove, undefined);
    assert.equal(events.pointermove, undefined);
    for (const timeStamp of [1000, 2000, 3000]) {
      events.pointerover({isTrusted: state !== 'untrusted', timeStamp});
    }
    await flush();
    assert.equal(scheduled(), 1, state);
    assert.equal(output.length, state === 'active' ? 1 : 0, state);
  }
});

test('visible paused player without keyboard focus keeps geometry and releases when hidden', async () => {
  const {events, output, player, frame, heartbeat, hide} = page();
  frame();
  await flush();
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 30, 45, 990, 585, 30, 45, 990, 585]);
  heartbeat();
  await flush();
  assert.deepEqual(output[1].slice(2), output[0].slice(2));
  const event = {target: player, isTrusted: true};
  events.emptied(event);
  await flush();
  assert.deepEqual(output[2].slice(2), [1, 1920, 1080, 1, 2, 0, 2, 30, 45, 990, 585, 30, 45, 990, 585, 0, 0, 0, 0]);
  player.readyState = player.videoWidth = player.videoHeight = 0;
  events.loadstart(event);
  player.getBoundingClientRect = () => ({left: 10, top: 20, right: 650, bottom: 380, width: 640, height: 360});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [1, 1920, 1080, 1, 2, 0, 2, 15, 30, 975, 570, 15, 30, 975, 570, 0, 0, 0, 0]);
  Object.assign(player, {readyState: 2, videoWidth: 640, videoHeight: 360});
  events.loadeddata(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [1, 1920, 1080, 1, 2, 4, 2, 15, 30, 975, 570, 15, 30, 975, 570, 15, 30, 975, 570]);
  hide();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4, 1]);
});

test('first load reports geometry before metadata and releases on navigation', async () => {
  const {events, output, player, frame} = page();
  player.readyState = player.videoWidth = player.videoHeight = 0;
  frame();
  await flush();
  assert.equal(output.length, 0);
  player.networkState = 2;
  events.loadstart({target: player, isTrusted: true});
  await flush();
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 0, 1, 30, 45, 990, 585, 30, 45, 990, 585, 0, 0, 0, 0]);
  events.pagehide();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4, 1]);
  events.focus();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4, 1]);
  events.pageshow();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), output[0].slice(2));
});

test('a loading player laid out after loadstart is picked up before metadata', async () => {
  const {events, output, player, frame} = page();
  player.networkState = 2;
  player.readyState = player.videoWidth = player.videoHeight = 0;
  player.getBoundingClientRect = () => ({width: 0, height: 0});
  events.loadstart({target: player, isTrusted: true});
  frame();
  await flush();
  assert.equal(output.length, 0);
  delete player.getBoundingClientRect;
  events.layout();
  frame();
  await flush();
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 0, 1, 30, 45, 990, 585, 30, 45, 990, 585, 0, 0, 0, 0]);
});

test('a hidden player cannot keep its rectangle while loading', async () => {
  const {events, output, player, frame} = page();
  frame();
  await flush();
  player.checkVisibility = () => false;
  events.loadstart({target: player, isTrusted: true});
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5, 1]);
});

test('same player rotates its clip on a route, source or stream change without exposing any URL', async () => {
  const {player, output, events, location, frame, heartbeat} = page();
  player.currentSrc = 'blob:local-a';
  frame();
  await flush();
  location.href += '?clip=next';
  events.currententrychange();
  await flush();
  events.currententrychange();
  assert.equal(output.length, 2);
  player.currentSrc = 'blob:local-b';
  events.mutations([{type: 'attributes', target: player}]);
  frame();
  await flush();
  player.srcObject = {};
  heartbeat();
  await flush();
  heartbeat();
  await flush();
  assert.deepEqual(output.map(row => row[7]), [3, 4, 5, 6, 6]);
  assert.ok(output.every(row => row[6] === 2 && row.every(Number.isSafeInteger)));
});

test('a replaced paused player is discovered without play or metadata events', async () => {
  const {player, videos, events, frame, output} = page();
  frame();
  await flush();
  videos[0] = new player.constructor();
  events.mutations([{type: 'childList', addedNodes: [{nodeType: 1, matches: () => true}], removedNodes: []}]);
  frame();
  await flush();
  assert.equal(output.length, 2);
  assert.notEqual(output[0][6], output[1][6]);
  assert.notEqual(output[0][7], output[1][7]);
});

test('hidden previews and empty placeholders do not suppress the visible player', async () => {
  const {player, videos, iframes, output, frame, heartbeat} = page();
  for (let i = 0; i < 18; ++i) videos.push({ ...player, checkVisibility: () => false,
                                           getBoundingClientRect: player.getBoundingClientRect });
  videos.push(Object.assign(new player.constructor(), {networkState: 0, readyState: 0, videoWidth: 0}));
  iframes.push({getBoundingClientRect: player.getBoundingClientRect, checkVisibility: () => false});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 30, 45, 990, 585, 30, 45, 990, 585]);
  iframes[0].checkVisibility = () => true;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [30, 45, 990, 585]);
  assert.equal(output.at(-1).length, output[0].length + 4);
});

test('an emptied player without a source stops claiming a loading rectangle until a new load', async () => {
  const {player, events, frame, output} = page();
  player.currentSrc = 'blob:first';
  frame();
  await flush();
  const event = {target: player, isTrusted: true};
  Object.assign(player, {networkState: 0, readyState: 0, videoWidth: 0, videoHeight: 0, currentSrc: ''});
  events.emptied(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5, 1]);
  player.networkState = 2;
  events.loadstart(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(6, 9), [2, 0, 2]);
  Object.assign(player, {readyState: 2, videoWidth: 640, videoHeight: 360, currentSrc: 'blob:second'});
  events.loadeddata(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(6, 9), [2, 4, 2]);
});

test('moving a dormant player subtree to a new parent rechecks visibility and replaces the watched ancestors', async () => {
  const {player, events, frame, output, scheduled, retry, observedLayers} = page();
  const initial = container(0, 0, 900, 600), next = container(0, 0, 900, 600);
  const wrapper = container(0, 0, 900, 600);
  wrapper.parentElement = initial;
  player.parentElement = wrapper;
  player.checkVisibility = () => wrapper.parentElement === next;
  frame();
  for (let i = 0; i < 6; ++i) retry();
  await flush();
  assert.equal(output.length, 0);
  assert.ok(observedLayers.has(initial));
  const before = scheduled();
  wrapper.parentElement = next;
  events.mutations([{type: 'childList', removedNodes: [wrapper]}, {type: 'childList', addedNodes: [wrapper]}]);
  assert.equal(scheduled(), before + 1);
  frame();
  await flush();
  assert.ok(observedLayers.has(next));
  assert.ok(!observedLayers.has(initial));
  assert.deepEqual(output.at(-1).slice(6, 9), [2, 3, 1]);
});

test('a visual viewport resize restores the player when pinch zoom ends after the last retry', async () => {
  const {viewport, events, frame, output, retry, scheduled} = page();
  frame();
  await flush();
  viewport.scale = 1.2;
  events['viewport-resize']();
  frame();
  for (let i = 0; i < 6; ++i) retry();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 8, 1]);
  const before = scheduled();
  viewport.scale = 1;
  events['viewport-resize']();
  assert.equal(scheduled(), before + 1);
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), output[0].slice(2));
});

test('a page exceeding the video node limit stays idle until its candidate list is bounded again', async () => {
  const {player, events, frame, output, videos, scheduled} = page();
  frame();
  await flush();
  videos.push(...Array(128).fill(player));
  events.mutations([{type: 'childList'}]);
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 9, 1]);
  const before = scheduled();
  events.mutations([{type: 'childList'}]);
  assert.equal(scheduled(), before);
  videos.length = 1;
  events.mutations([{type: 'childList'}]);
  assert.equal(scheduled(), before + 1);
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), output[0].slice(2));
});

test('a player larger than the native geometry limit withdraws the old crop immediately', async () => {
  const {player, frame, heartbeat, output} = page();
  frame();
  await flush();
  player.getBoundingClientRect = () => ({left: -50000, top: 30, right: 660, bottom: 390, width: 50660, height: 360});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 7, 1]);
});

test('temporary invisibility releases immediately and a paused player recovers without DOM events', async () => {
  const {player, output, frame, heartbeat, retry} = page();
  frame();
  await flush();
  player.checkVisibility = () => false;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5, 1]);
  player.checkVisibility = () => true;
  retry();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), output[0].slice(2));
});

test('a ready state transition recovers a lost loadeddata notification', async () => {
  const {player, output, events, frame, heartbeat} = page();
  frame();
  await flush();
  player.readyState = 0;
  events.loadstart({target: player, isTrusted: true});
  await flush();
  player.readyState = 2;
  heartbeat();
  await flush();
  assert.deepEqual(output.map(row => row[7]), [3, 0, 4]);
});

function container(left, top, width, height, overflowX = 'hidden', overflowY = 'hidden') {
  return {
    style: {overflowX, overflowY}, clientLeft: 2, clientTop: 2,
    clientWidth: width - 4, clientHeight: height - 4, offsetWidth: width, offsetHeight: height,
    getBoundingClientRect: () => ({left, top, width, height, right: left + width, bottom: top + height}),
  };
}

test('paint containment clips the fitted picture on both axes even with visible overflow', async () => {
  const {player, frame, output, heartbeat} = page({innerWidth: 1720, innerHeight: 900, devicePixelRatio: 1});
  Object.assign(player, {videoWidth: 1920, videoHeight: 800});
  player.getBoundingClientRect = () => ({left: 840, top: 0, right: 1640, bottom: 800, width: 800, height: 800});
  const parent = player.parentElement = container(838, -2, 804, 304, 'visible', 'visible');
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [840, 233, 1640, 566]);
  for (const contain of ['paint', 'layout paint style', 'strict', 'content', 'none']) {
    Object.assign(parent.style, {contain, contentVisibility: contain === 'none' ? 'auto' : 'visible'});
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(13), [840, 0, 1640, 300, 840, 233, 1640, 300], contain);
  }
  parent.clientWidth = 500;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(13), [840, 0, 1340, 300, 840, 233, 1340, 300]);
});

test('nested one-axis clips preserve the full player, intersect client edges and recover in place', async () => {
  const {player, output, frame, heartbeat} = page();
  frame();
  await flush();
  player.parentElement = container(40, 100, 500, 100, 'auto', 'visible');
  player.parentElement.parentElement = container(300, 40, 100, 300, 'visible', 'hidden');
  heartbeat();
  await flush();
  assert.equal(output[1][0], 5);
  assert.deepEqual(output[1].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 63, 63, 807, 507, 63, 63, 807, 507]);
  player.parentElement = null;
  heartbeat();
  await flush();
  assert.deepEqual(output[2].slice(2), output[0].slice(2));
});

test('offscreen pixels are clipped, while fully hidden or nonrectangular clips cannot retain authority', async () => {
  const {player, output, frame, heartbeat, retry} = page();
  player.getBoundingClientRect = () => ({left: -100, top: 30, right: 540, bottom: 390, width: 640, height: 360});
  frame();
  await flush();
  assert.deepEqual(output[0].slice(-12), [-150, 45, 810, 585, 0, 45, 810, 585, 0, 45, 810, 585]);
  player.parentElement = container(700, 30, 100, 100);
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5, 1]);
  player.parentElement = null;
  retry();
  await flush();
  player.parentElement = container(0, 0, 900, 600);
  player.parentElement.style.clipPath = 'circle(25%)';
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 7, 1]);
});

test('sidebar and clipped iframe bounds accompany the same player for native selection', async () => {
  const {iframes, output, frame, heartbeat} = page();
  const side = {checkVisibility: () => true,
                getBoundingClientRect: () => ({left: 700, top: 30, right: 1100, bottom: 330})};
  iframes.push(side);
  frame();
  await flush();
  assert.equal(output[0][7], 3);
  assert.deepEqual(output[0].slice(-4), [1050, 45, 1650, 495]);
  side.getBoundingClientRect = () => ({left: 600, top: 30, right: 1000, bottom: 330});
  side.parentElement = container(670, 30, 100, 140);
  heartbeat();
  await flush();
  assert.deepEqual(output[1].slice(2, -4), output[0].slice(2, -4));
  assert.deepEqual(output[1].slice(-4), [1008, 48, 1152, 252]);
  side.parentElement = null;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [900, 45, 1500, 495]);
});

function overlay(left = 0, top = 0, width = 1000, height = 700) {
  const node = container(left, top, width, height, 'visible', 'visible');
  Object.assign(node.style, {
    opacity: '1', clip: 'auto', clipPath: 'none', borderRadius: '0px', visibility: 'visible',
    backgroundColor: 'rgb(12, 34, 56)', backgroundClip: 'border-box',
  });
  return Object.assign(node, {namespaceURI: 'http://www.w3.org/1999/xhtml', localName: 'div',
    contains: () => false, getClientRects: () => [node.getBoundingClientRect()]});
}

test('a single opaque box covering the picture withdraws it until a fresh unfocused sample', async () => {
  const {player, document, frame, output, heartbeat, blur} = page();
  player.videoHeight = 240;
  const modal = overlay(20, 90, 640, 240);
  const controls = overlay(300, 150, 80, 80);
  document.elementsFromPoint = () => [player];
  frame();
  await flush();
  const initial = output.at(-1);
  assert.deepEqual(initial.slice(-4), [30, 135, 990, 495]);
  blur();
  document.elementsFromPoint = () => [controls, modal, player];
  heartbeat();
  await flush();
  const covered = output.at(-1);
  assert.equal(covered[0], 6);
  assert.deepEqual(covered.slice(2, -4), initial.slice(2, -4));
  assert.deepEqual(covered.slice(-4), [-1, -1, -1, -1]);
  document.elementsFromPoint = () => [controls, player];
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), initial.slice(2));
});

test('partial controls and uncertain opacity, clipping or paint order do not hide the player', async () => {
  const {player, document, frame, output, heartbeat} = page();
  const layer = overlay(), another = overlay();
  const controls = [overlay(0, 0, 640, 80), overlay(0, 200, 800, 100), overlay(50, 90, 590, 360)];
  frame();
  await flush();
  const baseline = output.at(-1).slice(2);
  for (const stack of [
    () => [...controls, player],
    () => [overlay(21, 30, 639, 360), player],
    () => [layer],
    () => [player, layer],
    x => x < 25 ? [another, player] : [layer, player],
    (x, y) => x > 650 && y > 380 ? [player, layer] : [layer, player],
  ]) {
    document.elementsFromPoint = stack;
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(2), baseline);
  }
  document.elementsFromPoint = () => [layer, player];
  for (const change of [
    {opacity: '0.9'}, {backgroundColor: 'rgba(0, 0, 0, 0.5)'}, {backgroundClip: 'text'},
    {maskImage: 'linear-gradient(red, transparent)'}, {filter: 'opacity(0.2)'}, {borderRadius: '8px'},
    {clipPath: 'circle(30%)'}, {mixBlendMode: 'multiply'}, {rotate: '20deg'},
  ]) {
    layer.style = {...overlay().style, ...change};
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(2), baseline);
  }
  layer.style = overlay().style;
  layer.parentElement = overlay();
  layer.parentElement.style.opacity = '0.8';
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), baseline);
  layer.parentElement = undefined;
  layer.contains = target => target === player;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), baseline);
});

test('a covered loading player drops only a similarly covered iframe from the native constraints', async () => {
  const {player, document, frame, output, heartbeat, iframes} = page();
  const modal = overlay();
  const iframe = {checkVisibility: () => true, getBoundingClientRect: player.getBoundingClientRect};
  iframes.push(iframe);
  Object.assign(player, {readyState: 0, videoWidth: 0, networkState: 2});
  document.elementsFromPoint = () => [modal, iframe, player];
  frame();
  await flush();
  assert.equal(output[0][7], 0);
  assert.equal(output[0].length, 21);
  assert.deepEqual(output[0].slice(-4), [-1, -1, -1, -1]);
  // A visible competing frame must still reach the native verifier.
  document.elementsFromPoint = () => [iframe, modal, player];
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-8), [-1, -1, -1, -1, 30, 45, 990, 585]);
});

test('stacked frames share five hit tests per sample and the next sample sees a replacement', async () => {
  for (const count of [16, 32, 128]) {
    const {player, document, frame, output, heartbeat, iframes} = page();
    const modal = overlay();
    for (let i = 0; i < count; ++i) {
      iframes.push({localName: 'iframe', checkVisibility: () => true, getBoundingClientRect: player.getBoundingClientRect});
    }
    let calls = 0;
    let stack = [modal, ...iframes, player];
    document.elementsFromPoint = () => { ++calls; return stack; };
    frame();
    await flush();
    assert.equal(calls, 5);
    assert.equal(output.at(-1).length, 21);
    assert.deepEqual(output.at(-1).slice(-4), [-1, -1, -1, -1]);
    calls = 0;
    stack = [...iframes, modal, player];
    heartbeat();
    await flush();
    assert.equal(calls, 5);
    assert.deepEqual(output.at(-1).slice(-8), [-1, -1, -1, -1, 30, 45, 990, 585]);
    calls = 0;
    stack = [player, ...iframes];
    heartbeat();
    await flush();
    assert.equal(calls, 5);
    assert.deepEqual(output.at(-1).slice(-4), [30, 45, 990, 585]);
  }
});

test('busy pages bound hit tests before discarding covered frames and keep tiny frames out of the budget', async () => {
  const {player, document, frame, output, heartbeat, iframes} = page();
  frame();
  await flush();
  const baseline = output.at(-1).slice(2);
  let calls = 0;
  document.elementsFromPoint = () => { ++calls; return [player, ...iframes]; };
  for (let i = 0; i < 128; ++i) {
    iframes.push({checkVisibility: () => true, getBoundingClientRect: () => ({left: i, top: 32, right: i + 4, bottom: 38})});
  }
  heartbeat();
  await flush();
  assert.equal(calls, 1);
  assert.deepEqual(output.at(-1).slice(2), baseline);
  calls = 0;
  for (let i = 0; i < 128; ++i) {
    iframes[i].getBoundingClientRect = () => ({left: 20 + i, top: 32, right: 440 + i, bottom: 310});
  }
  heartbeat();
  await flush();
  assert.ok(calls <= 81, calls);
  // More than sixteen distinct, unverified, credible competitors still
  // require a native accessibility scan rather than a partial report.
  assert.deepEqual(output.at(-1).slice(2), [0, 9, 1]);
});

test('the front paused video wins over a playing duplicate, in either DOM order', async () => {
  const {player, videos, document, events, output, frame, heartbeat} = page();
  player.paused = false;
  frame();
  await flush();
  const original = output[0].slice(2);
  const incoming = new player.constructor();
  videos.push(incoming);
  const controls = {};
  document.elementsFromPoint = () => [controls, incoming, player];
  events.mutations([]);
  frame();
  await flush();
  const replacement = output.at(-1).slice(2);
  assert.equal(replacement[3], 1);
  assert.notEqual(replacement[4], original[4]);
  assert.notEqual(replacement[5], original[5]);
  assert.deepEqual(replacement.slice(7), original.slice(7));
  videos.reverse();
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), replacement);
  // A style-only layer swap is reported on the next layout frame.
  document.elementsFromPoint = () => [player, controls, incoming];
  events.layers();
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), original);
});

test('three stacked players resolve to a single consistently frontmost player', async () => {
  const {player, videos, document, output, frame, heartbeat} = page();
  frame();
  await flush();
  const first = output[0].slice(2);
  const middle = new player.constructor(), bottom = new player.constructor();
  videos.unshift(middle, bottom);
  document.elementsFromPoint = () => [player, middle, bottom];
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), first);
});

test('partial coverage, uncertain hit tests, fading or loading videos preserve both candidates', async () => {
  const {player, videos, document, output, frame, heartbeat} = page();
  const front = new player.constructor();
  videos.push(front);
  frame();
  await flush();
  assert.equal(output.at(-1)[5], 2);
  for (const stack of [
    () => [front],
    () => [player],
    (x, y) => x > 600 && y > 380 ? [player, front] : [front, player],
  ]) {
    document.elementsFromPoint = stack;
    heartbeat();
    await flush();
    assert.equal(output.at(-1)[5], 2);
  }
  document.elementsFromPoint = () => [front, player];
  for (const change of [
    {style: {opacity: '0.5', clipPath: 'none'}},
    {style: {opacity: '1', clipPath: 'circle(50%)'}},
    {parentElement: {style: {opacity: '0.7', clipPath: 'none', overflowX: 'visible', overflowY: 'visible'}}},
    {readyState: 1},
    {getBoundingClientRect: () => ({left: 22, top: 30, right: 662, bottom: 390, width: 640, height: 360})},
    {getBoundingClientRect: () => ({left: 660, top: 30, right: 1300, bottom: 390, width: 640, height: 360})},
  ]) {
    const trial = Object.assign(new player.constructor(), change);
    videos[1] = trial;
    document.elementsFromPoint = () => [trial, player];
    heartbeat();
    await flush();
    assert.equal(output.at(-1)[5], 2);
  }
});

test('a potential competing iframe is sent as a constraint without creating a second player', async () => {
  const {iframes, output, frame, heartbeat} = page();
  frame();
  await flush();
  iframes.push({checkVisibility: () => true,
                getBoundingClientRect: () => ({left: 700, top: 0, right: 1280, bottom: 600})});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2, -4), output[0].slice(2));
  assert.deepEqual(output.at(-1).slice(-4), [1050, 0, 1920, 900]);
});

test('only a fully covered iframe behind the video at all sample points can be omitted', async () => {
  const {player, document, iframes, output, frame, heartbeat} = page();
  player.style = {opacity: '1', clipPath: 'none'};
  const iframe = {checkVisibility: () => true, getBoundingClientRect: player.getBoundingClientRect};
  iframes.push(iframe);
  document.elementsFromPoint = () => [player, iframe];
  frame();
  await flush();
  const noFrame = output[0].slice(2);
  assert.equal(noFrame.length, 19);
  for (const stack of [
    () => [iframe, player],
    (x, y) => x > 600 && y > 380 ? [iframe, player] : [player, iframe],
    () => [player],
    () => [iframe],
  ]) {
    document.elementsFromPoint = stack;
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(2, -4), noFrame);
  }
  document.elementsFromPoint = () => [player, iframe];
  player.style.opacity = '0.8';
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2, -4), noFrame);
  player.style.opacity = '1';
  iframe.getBoundingClientRect = () => ({left: 15, top: 30, right: 660, bottom: 390});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2, -4), noFrame);
});

test('a partially hidden iframe keeps its exposed strip only with consistent overlap evidence', async () => {
  const {player, document, iframes, output, frame, heartbeat, events} = page();
  // Lab dimensions in physical pixels. The iframe extends 60 px above the video.
  const box = (x, y, w, h) => ({left: x / 1.5, top: y / 1.5, width: w / 1.5, height: h / 1.5,
    right: (x + w) / 1.5, bottom: (y + h) / 1.5});
  player.getBoundingClientRect = () => box(189, 100, 1528, 855);
  const iframe = {checkVisibility: () => true, getBoundingClientRect: () => box(400, 40, 602, 697)};
  iframes.push(iframe);
  document.elementsFromPoint = () => [player, iframe];
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [400, 40, 1002, 100]);
  document.elementsFromPoint = () => [iframe, player];
  events.layers();
  frame();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [400, 40, 1002, 737]);
  for (const stack of [() => [player],
    (x, y) => y > 485 ? [iframe, player] : [player, iframe]]) {
    document.elementsFromPoint = stack;
    heartbeat();
    await flush();
    assert.deepEqual(output.at(-1).slice(-4), [400, 40, 1002, 737]);
  }
  document.elementsFromPoint = () => [player, iframe];
  player.style.opacity = '0.8';
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [400, 40, 1002, 737]);
});

test('fullscreen ignores the old outer clip and background frames but keeps inner constraints', async () => {
  const {player, videos, iframes, document, output, events, frame} = page();
  const outer = container(18, 28, 644, 364);
  const root = container(0, 0, 1280, 720);
  Object.assign(root, {clientLeft: 0, clientTop: 0, clientWidth: 1280, clientHeight: 720});
  root.parentElement = outer;
  root.contains = element => element === player || element === root;
  player.parentElement = root;
  player.getBoundingClientRect = root.getBoundingClientRect;
  videos.push(new player.constructor());
  iframes.push({checkVisibility: () => true, getBoundingClientRect: root.getBoundingClientRect});
  document.fullscreenElement = root;
  events.fullscreenchange();
  await flush();
  assert.equal(output.at(-1)[5], 1);
  assert.deepEqual(output.at(-1).slice(9), [0, 0, 1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080]);
  root.clientHeight = 600;
  frame();
  await flush();
  assert.equal(output.at(-1).at(-1), 900);
  document.fullscreenElement = undefined;
  events.fullscreenchange();
  await flush();
  assert.deepEqual(output.at(-1).slice(13, 17), [30, 45, 990, 585]);
  assert.deepEqual(output.at(-1).slice(-4), [0, 0, 1920, 1080]);
});

test('only a previously ready same-source clip may report buffering', async () => {
  const {player, output, frame, events, location} = page();
  const event = {target: player, isTrusted: true};
  player.currentSrc = 'blob:one';
  frame();
  await flush();
  const ready = output.at(-1).slice(2);
  player.readyState = 1;
  events.waiting(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(6, 9), [2, 3, 5]);
  player.readyState = 2;
  events.playing(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), ready);
  player.readyState = 1;
  events.waiting(event);
  await flush();
  location.href += '?v=two';
  events.currententrychange();
  await flush();
  assert.deepEqual(output.at(-1).slice(6, 9), [2, 0, 3]);
  player.readyState = 2;
  events.loadeddata(event);
  await flush();
  assert.notEqual(output.at(-1)[7], 3);
});

test('first load, seek, source change and explicit reload cannot use a buffering marker', async () => {
  for (const reason of ['first', 'seek', 'source', 'load', 'unknown']) {
    const {player, output, frame, events} = page();
    player.currentSrc = reason === 'unknown' ? '' : 'blob:one';
    if (reason === 'first') player.readyState = 1;
    frame();
    await flush();
    player.readyState = 1;
    if (reason === 'seek') player.seeking = true;
    if (reason === 'source') player.currentSrc = 'blob:two';
    events[reason === 'load' ? 'loadstart' : 'waiting']({target: player, isTrusted: true});
    await flush();
    assert.equal(output.at(-1)[7], 0, reason);
    assert.notEqual(output.at(-1)[8], 5, reason);
  }
});

test('one load gets one ready identity through late source resolution and URL cleanup', async () => {
  const {location, player, output, events, frame, heartbeat} = page();
  location.href = 'https://example.org/video/?v=A&spm_id_from=share&list=abc&t=6';
  player.networkState = 2;
  player.readyState = 0;
  frame();
  await flush();
  const event = {target: player, isTrusted: true};
  events.loadstart(event);
  player.readyState = 2;
  events.loadeddata(event);
  await flush();
  player.currentSrc = 'blob:source';
  location.href = 'https://example.org/video?list=abc&v=A&utm_source=feed#t=9';
  events.currententrychange();
  heartbeat();
  await flush();
  assert.deepEqual(output.map(row => row[7]), [0, 3, 3]);
  // No time-based grace period may hide a real rapid switch.
  location.href = 'https://example.org/video?list=abc&v=B';
  events.currententrychange();
  await flush();
  player.currentSrc = 'blob:new';
  heartbeat();
  await flush();
  assert.deepEqual(output.map(row => row[7]), [0, 3, 3, 4, 5]);
  assert.deepEqual(output.map(row => row[8]), [1, 1, 1, 3, 4]);
});

test('scrolling up and back sends one player with changing visible bounds and the same clip', async () => {
  const {player, frame, events, output} = page();
  for (const top of [30, -90, -285, -90, 30]) {
    player.getBoundingClientRect = () => ({left: 20, top, right: 660, bottom: top + 360, width: 640, height: 360});
    events.scroll();
    frame();
    await flush();
    assert.deepEqual(output.at(-1).slice(6, 9), [2, 3, 1]);
    assert.deepEqual(output.at(-1).slice(-4), [30, Math.max(0, top * 1.5), 990, Math.round((top + 360) * 1.5)]);
  }
  assert.equal(output.length, 5);
});

test('scrolling a focused video fully offscreen releases it and a fresh visible sample restores the same clip', async () => {
  const {player, frame, events, output} = page();
  for (const top of [30, -400, 30]) {
    player.getBoundingClientRect = () => ({left: 20, top, right: 660, bottom: top + 360, width: 640, height: 360});
    events.scroll();
    frame();
    await flush();
  }
  assert.equal(output.length, 3);
  assert.deepEqual(output[1].slice(2), [0, 5, 1]);
  assert.equal(output[2][0], 5);
  assert.deepEqual(output[2].slice(2), output[0].slice(2));
});

test('an unfocused player can scroll fully out and back with new bounds, but hiding ends that binding', async () => {
  const {player, frame, events, output, blur, hide, retry} = page();
  const scroll = async top => {
    player.getBoundingClientRect = () => ({left: 20, top, right: 660, bottom: top + 360, width: 640, height: 360});
    events.scroll();
    frame();
    await flush();
  };
  await scroll(30);
  blur();
  await scroll(-400);
  retry();
  assert.equal(output.length, 2);
  assert.deepEqual(output[1].slice(2), [0, 5, 1]);
  await scroll(60);
  assert.equal(output[2][0], 6);
  assert.deepEqual(output[2].slice(6, 9), [2, 3, 1]);
  assert.deepEqual(output[2].slice(-4), [30, 90, 990, 630]);
  await scroll(-400);
  hide();
  assert.deepEqual(output.at(-1).slice(2), [0, 4, 1]);
});

test('unfocused scroll recovery expires even if the service worker idle timer has not run', async () => {
  for (const elapsed of [3999, 4000, 6000]) {
    let now = 1000;
    const {handlers, sender, chrome, output} = worker({now: () => now});
    const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
    handlers.message(report, sender);
    await flush();
    chrome.windows.get = async id => ({id, focused: false});
    handlers.message([5], sender);
    now += elapsed;
    handlers.message(report, sender);
    await flush();
    if (elapsed < 4000) assert.equal(output.at(-1)[0], 4);
    else assert.equal(output.length, 2);
    chrome.windows.get = async id => ({id, focused: true});
    handlers.message(report, sender);
    await flush();
    assert.equal(output.at(-1)[0], 3);
    assert.deepEqual(output.at(-1).slice(2), report);
  }
});

test('only a scrolled-out, uninterrupted active document may return without focus', async () => {
  for (const change of [4, 6, 7, 8, 9, 10, 'hidden', 'detached', 'tab', 'removed', 'loading',
                        'inactive', 'newDocument', 'newToken', 'disconnected']) {
    const {handlers, sender, chrome, output} = worker();
    const report = [1, 1920, 1080, 1, 21, 22, 1, 0, 0, 1920, 1080, 0, 0, 1920, 1080];
    handlers.message(report, sender);
    await flush();
    chrome.windows.get = async id => ({id, focused: false});
    handlers.message([typeof change === 'number' ? change : 5], sender);
    if (change === 'hidden') handlers.message([4], sender);
    if (change === 'detached') handlers.detached(1);
    if (change === 'removed') handlers.removed(1);
    if (change === 'tab') handlers.activated({tabId: 9, windowId: 2});
    if (change === 'loading') handlers.updated(1, {status: 'loading'});
    if (change === 'inactive') handlers.message(report, {...sender, documentLifecycle: 'cached'});
    if (change === 'newDocument') handlers.message(report, {...sender, documentId: 'replacement'});
    if (change === 'newToken') handlers.message([2, ...report.slice(1)], sender);
    if (change === 'disconnected') handlers.disconnect();
    await flush();
    handlers.message(report, sender);
    await flush();
    assert.equal(output.filter(row => row[2] !== 0).length, 1, String(change));
  }
});
