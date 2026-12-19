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

function worker() {
  const handlers = {}, output = [];
  const on = name => ({addListener: fn => { handlers[name] = fn; }});
  const tab = {id: 1, windowId: 2, active: true};
  const sender = {id, tab, documentId: 'page', frameId: 0, url: 'https://example.org/video'};
  const chrome = {
    runtime: {id, onMessage: on('message'), connectNative(name) {
      assert.equal(name, 'org.sunshine3d.video');
      return {onDisconnect: on('disconnect'), disconnect() {}, postMessage(msg) { output.push(Array.from(msg)); }};
    }},
    windows: {WINDOW_ID_NONE: -1, get: async windowId => ({id: windowId, focused: true}), onFocusChanged: on('focus')},
    tabs: {get: async () => tab, sendMessage: async () => {}, onActivated: on('activated'),
           onRemoved: on('removed'), onUpdated: on('updated')},
  };
  vm.runInNewContext(read('extension/background.js'), {chrome, setTimeout() {}, clearTimeout() {}});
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
  assert.deepEqual(output.at(-1).slice(2), [0, 1]);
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
  assert.deepEqual(output.at(-1).slice(2), [0, 2]);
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

function page() {
  const {handlers, sender, output} = worker();
  const events = {};
  const listen = (key, fn) => { events[key] = fn; };
  class Video {
    static NETWORK_LOADING = 2;
    static NETWORK_EMPTY = 0;
    networkState = 1;
    paused = true;
    style = {opacity: '1', clipPath: 'none'};
    videoWidth = 640;
    videoHeight = 360;
    readyState = 4;
    checkVisibility() { return true; }
    getBoundingClientRect() { return {left: 20, top: 30, right: 660, bottom: 390, width: 640, height: 360}; }
  }
  const player = new Video();
  let frame, heartbeat, recovery, serial = 0;
  const videos = [player], iframes = [];
  const location = {href: 'https://example.org/video'};
  const document = {
    addEventListener: listen, hasFocus: () => false,
    getElementsByTagName: q => q === 'video' ? videos : q === 'iframe' ? iframes : [],
    querySelectorAll: q => q === 'video' ? videos : iframes,
  };
  const chrome = {runtime: {id, onMessage: {addListener() {}}, sendMessage: async row => handlers.message(row, sender)}};
  vm.runInNewContext(read('extension/content.js'), {
    URL, getComputedStyle: element => element.style,
    chrome, document, window: {devicePixelRatio: 1.5, visualViewport: {scale: 1}, addEventListener: listen,
                               location, navigation: {addEventListener: listen}},
    MutationObserver: class {
      constructor(callback) { this.callback = callback; }
      observe(target, options) {
        if (target === document) events.mutations = this.callback;
        else if (options.attributeFilter.includes('style')) events.layers = this.callback;
      }
      disconnect() { if (events.layers === this.callback) delete events.layers; }
    },
    HTMLVideoElement: Video, innerWidth: 1280, innerHeight: 720,
    ResizeObserver: class {
      constructor(callback) { this.callback = callback; }
      observe(element) { assert.ok(videos.includes(element) || iframes.includes(element)); events.layout = this.callback; }
      disconnect() { delete events.layout; }
    },
    crypto: {getRandomValues: () => [++serial]},
    requestAnimationFrame(fn) { frame = fn; return 1; },
    setInterval(fn) { heartbeat = fn; return 2; }, clearInterval() {},
    setTimeout(fn) { recovery = fn; return 3; }, clearTimeout() { recovery = undefined; },
  });
  return {events, output, player, videos, iframes, location, document, frame: () => frame(), heartbeat: () => heartbeat(),
          retry: () => recovery?.(), hide() { document.hidden = true; events.visibilitychange(); }};
}

test('visible paused player without keyboard focus keeps geometry and releases when hidden', async () => {
  const {events, output, player, frame, heartbeat, hide} = page();
  frame();
  await flush();
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 30, 45, 990, 585]);
  heartbeat();
  await flush();
  assert.deepEqual(output[1].slice(2), output[0].slice(2));
  const event = {target: player, isTrusted: true};
  events.emptied(event);
  await flush();
  assert.deepEqual(output[2].slice(2), [1, 1920, 1080, 1, 2, 0, 2, 30, 45, 990, 585, 30, 45, 990, 585]);
  player.readyState = player.videoWidth = player.videoHeight = 0;
  events.loadstart(event);
  player.getBoundingClientRect = () => ({left: 10, top: 20, right: 650, bottom: 380, width: 640, height: 360});
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [1, 1920, 1080, 1, 2, 0, 2, 15, 30, 975, 570, 15, 30, 975, 570]);
  Object.assign(player, {readyState: 2, videoWidth: 640, videoHeight: 360});
  events.loadeddata(event);
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [1, 1920, 1080, 1, 2, 4, 2, 15, 30, 975, 570, 15, 30, 975, 570]);
  hide();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4]);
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
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 0, 1, 30, 45, 990, 585, 30, 45, 990, 585]);
  events.pagehide();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4]);
  events.focus();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 4]);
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
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 0, 1, 30, 45, 990, 585, 30, 45, 990, 585]);
});

test('a hidden player cannot keep its rectangle while loading', async () => {
  const {events, output, player, frame} = page();
  frame();
  await flush();
  player.checkVisibility = () => false;
  events.loadstart({target: player, isTrusted: true});
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5]);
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
  assert.deepEqual(output[0].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 30, 45, 990, 585]);
  iframes[0].checkVisibility = () => true;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(-4), [30, 45, 990, 585]);
  assert.equal(output.at(-1).length, output[0].length + 4);
});

test('temporary invisibility releases immediately and a paused player recovers without DOM events', async () => {
  const {player, output, frame, heartbeat, retry} = page();
  frame();
  await flush();
  player.checkVisibility = () => false;
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5]);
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

test('nested one-axis clips preserve the full player, intersect client edges and recover in place', async () => {
  const {player, output, frame, heartbeat} = page();
  frame();
  await flush();
  player.parentElement = container(40, 100, 500, 100, 'auto', 'visible');
  player.parentElement.parentElement = container(300, 40, 100, 300, 'visible', 'hidden');
  heartbeat();
  await flush();
  assert.equal(output[1][0], 3);
  assert.deepEqual(output[1].slice(2), [1, 1920, 1080, 1, 2, 3, 1, 30, 45, 990, 585, 63, 63, 807, 507]);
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
  assert.deepEqual(output[0].slice(-8), [-150, 45, 810, 585, 0, 45, 810, 585]);
  player.parentElement = container(700, 30, 100, 100);
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 5]);
  player.parentElement = null;
  retry();
  await flush();
  player.parentElement = container(0, 0, 900, 600);
  player.parentElement.style.clipPath = 'circle(25%)';
  heartbeat();
  await flush();
  assert.deepEqual(output.at(-1).slice(2), [0, 7]);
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
  assert.equal(noFrame.length, 15);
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
  assert.deepEqual(output.at(-1).slice(9), [0, 0, 1920, 1080, 0, 0, 1920, 1080]);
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
