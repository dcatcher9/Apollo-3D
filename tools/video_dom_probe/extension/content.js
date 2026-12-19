// Top frame only. Keep the element ID stable and rotate the clip ID on load.
(() => {
  const randomId = () => (crypto.getRandomValues(new Uint32Array(1))[0] & 0x7fffffff) || 1;
  const documentId = randomId();
  const identities = new WeakMap();
  const cause = {initial: 1, load: 2, route: 3, source: 4, buffering: 5};
  let lastMedia = 0;
  function nextMedia() {
    lastMedia = lastMedia ? lastMedia % 2147483647 + 1 : randomId();
    return lastMedia;
  }
  let timer, frame, fullscreenRetry, active = false, hiddenPage = false, previous = '';
  let recovery, attempts = 0;
  const retryDelays = [50, 120, 250, 500, 1000];
  const videos = document.getElementsByTagName('video');
  const frames = document.getElementsByTagName('iframe');
  // loadstart can fire before the site has laid out the player. Observe only
  // the currently sampled set so detached elements never keep a page active.
  const sizes = new ResizeObserver(schedule);
  const layers = new MutationObserver(schedule);
  let watched = [], watchedFrames = [];
  const layersChanged = () => videos.length !== watched.length || watched.some((video, i) => video !== videos[i]) ||
    Math.min(frames.length, 16) !== watchedFrames.length || watchedFrames.some((frame, i) => frame !== frames[i]);

  // These comparisons stay in the isolated content script. The worker only
  // receives opaque integers. Some players reuse the same MediaSource URL.
  let lastHref, route;
  function clipRoute() {
    const href = window.location.href;
    if (href !== lastHref) {
      const url = new URL(href);
      // Player pages often clean share links or add a resume position after
      // loadeddata. Keep clip selectors and hash routes, including rapid changes.
      for (const key of [...url.searchParams.keys()]) {
        if (/^(utm_.*|spm(?:_id_from)?|vd_source|share_source|share_medium|feature|si|pp|t|time_continue|start|end|timestamp|autoplay)$/i.test(key)) {
          url.searchParams.delete(key);
        }
      }
      url.searchParams.sort();
      if (/^#(?:t=|time=|\d+(?:s|m|h)?$)/i.test(url.hash)) url.hash = '';
      url.pathname = url.pathname.replace(/\/+$/, '');
      lastHref = href;
      route = url.href;
    }
    return route;
  }

  function identify(video) {
    const source = video.srcObject || video.currentSrc || video.src;
    const currentRoute = clipRoute();
    let state = identities.get(video);
    if (!state) {
      state = {player: randomId(), media: nextMedia(), cause: cause.initial, awaitingData: false};
      identities.set(video, state);
    } else if (state.reportedReady && !state.awaitingData &&
               ((source && state.source && state.source !== source) || state.route !== currentRoute)) {
      // A direct positive ID change revokes the old mask even for a paused
      // replacement that is already decoded and fires no more media events.
      state.media = nextMedia();
      state.cause = source && state.source && state.source !== source ? cause.source : cause.route;
    }
    // The first resolved currentSrc belongs to the load already observed.
    // A transient empty source is not itself another positive clip identity.
    if (source) state.source = source;
    state.route = currentRoute;
    return state;
  }

  const area = r => Math.max(0, r.right - r.left) * Math.max(0, r.bottom - r.top);
  const visibility = {checkOpacity: true, checkVisibilityCSS: true};

  // Intersect in CSS pixels before rounding. The client box excludes borders
  // and scrollbars. A transform which tilts the clip has no exact rectangle.
  function visibleBox(element, rect) {
    let left = Math.max(0, rect.left), top = Math.max(0, rect.top);
    let right = Math.min(innerWidth, rect.right), bottom = Math.min(innerHeight, rect.bottom);
    // The fullscreen subtree is painted in the top layer. Ancestors above
    // its root can still report their old windowed overflow boxes.
    const stop = document.fullscreenElement?.parentElement;
    for (let parent = element.parentElement; parent && parent !== stop && parent !== document.documentElement; parent = parent.parentElement) {
      const style = getComputedStyle(parent);
      if (style.display === 'contents') continue;
      if (style.clipPath && style.clipPath !== 'none') return null;
      const clipX = style.overflowX !== 'visible', clipY = style.overflowY !== 'visible';
      if (!clipX && !clipY) continue;
      if (style.rotate && style.rotate !== 'none') return null;
      if (style.transform && style.transform !== 'none') {
        const matrix = new DOMMatrixReadOnly(style.transform);
        if (!matrix.is2D || matrix.b || matrix.c || matrix.a <= 0 || matrix.d <= 0) return null;
      }
      const box = parent.getBoundingClientRect();
      if (!parent.offsetWidth || !parent.offsetHeight) return null;
      const sx = box.width / parent.offsetWidth, sy = box.height / parent.offsetHeight;
      if (clipX) {
        const x = box.left + parent.clientLeft * sx;
        left = Math.max(left, x);
        right = Math.min(right, x + parent.clientWidth * sx);
      }
      if (clipY) {
        const y = box.top + parent.clientTop * sy;
        top = Math.max(top, y);
        bottom = Math.min(bottom, y + parent.clientHeight * sy);
      }
    }
    return {left, top, right, bottom};
  }

  // A tab can keep the outgoing video mounted underneath its replacement.
  // Omit only fully covered elements. The native selector still handles
  // ranking, and ties where the browser cannot establish the paint order.
  function behindPlayer(element, box, players) {
    if (!document.elementsFromPoint) return false;
    const covering = players.filter(({video, visible, ready}) => video !== element && ready &&
      visible.left <= box.left && visible.top <= box.top &&
      visible.right >= box.right && visible.bottom >= box.bottom);
    if (!covering.length) return false;
    const dx = Math.min(1, (box.right - box.left) / 2);
    const dy = Math.min(1, (box.bottom - box.top) / 2);
    const inFront = (x, y) => {
      const stack = document.elementsFromPoint(x, y);
      const index = stack.indexOf(element);
      if (index <= 0) return false;
      // The same covering video must precede the target at every point.
      for (let i = covering.length - 1; i >= 0; --i) {
        const layer = stack.indexOf(covering[i].video);
        if (layer < 0 || layer >= index) covering.splice(i, 1);
      }
      return covering.length > 0;
    };
    if (!inFront((box.left + box.right) / 2, (box.top + box.bottom) / 2) ||
        !inFront(box.left + dx, box.top + dy) || !inFront(box.right - dx, box.top + dy) ||
        !inFront(box.left + dx, box.bottom - dy) || !inFront(box.right - dx, box.bottom - dy)) return false;
    return covering.some(({video}) => {
      for (let node = video; node && node !== document.fullscreenElement?.parentElement; node = node.parentElement) {
        const style = getComputedStyle(node);
        if (style.opacity !== '1' || style.clipPath !== 'none' ||
            (style.maskImage && style.maskImage !== 'none') ||
            (style.filter && style.filter !== 'none') ||
            (style.mixBlendMode && style.mixBlendMode !== 'normal')) return false;
      }
      return true;
    });
  }

  // A frame behind the player can protrude past one edge. Subtract only a
  // proven occluded overlap whose remainder is a single rectangle. Ambiguous
  // stacks and complex remainders keep the entire constraint for native ranking.
  function exposedFrame(iframe, box, players) {
    if (behindPlayer(iframe, box, players)) return null;
    if (players.length !== 1) return box;
    const {visible, ready, rect} = players[0];
    if (!ready || area(box) >= area(rect)) return box;
    const overlap = {
      left: Math.max(visible.left, box.left), top: Math.max(visible.top, box.top),
      right: Math.min(visible.right, box.right), bottom: Math.min(visible.bottom, box.bottom),
    };
    if (!area(overlap) || area(overlap) === area(box)) return box;
    const edges = ['left', 'right', 'top', 'bottom'].filter(edge => box[edge] !== overlap[edge]);
    if (edges.length !== 1 || !behindPlayer(iframe, overlap, players)) return box;
    const opposite = {left: 'right', right: 'left', top: 'bottom', bottom: 'top'};
    return {...box, [opposite[edges[0]]]: overlap[edges[0]]};
  }

  function sample() {
    // The address bar and tab strip can own keyboard focus while the video
    // is visible. The worker verifies active tab AND foreground window.
    if (hiddenPage || document.hidden) return [4];
    if (window.visualViewport?.scale !== 1) return [8];
    const scale = window.devicePixelRatio;
    const px = value => Math.round(value * scale);
    const result = [documentId, px(innerWidth), px(innerHeight), 0];
    if (layersChanged()) {
      sizes.disconnect();
      layers.disconnect();
      watched = videos.length <= 128 ? Array.from(videos) : [];
      watchedFrames = Array.prototype.slice.call(frames, 0, 16);
      for (const video of watched) sizes.observe(video);
      // Paused players and embedded overlays can swap stacking order without
      // a playback event. Recheck on the next frame rather than a heartbeat.
      if (watched.length && watched.length <= 16 && (watched.length > 1 || watchedFrames.length)) {
        const nodes = new Set();
        for (const iframe of watchedFrames) sizes.observe(iframe);
        for (const element of [...watched, ...watchedFrames]) {
          for (let node = element; node && !nodes.has(node); node = node.parentElement) nodes.add(node);
        }
        for (const node of nodes) layers.observe(node, {attributeFilter: ['style', 'class', 'hidden']});
      }
    }
    if (!videos.length) return [5];
    if (videos.length > 128) return [9];
    const candidates = [];
    const fullscreen = document.fullscreenElement;
    for (const video of videos) {
      if (fullscreen && !fullscreen.contains(video)) continue;
      const rect = video.getBoundingClientRect();
      if (rect.width < 1 || rect.height < 1 || rect.right <= 0 || rect.bottom <= 0 ||
          rect.left >= innerWidth || rect.top >= innerHeight) continue;
      if (!video.checkVisibility?.(visibility)) continue;
      const visible = visibleBox(video, rect);
      if (!visible) return [7];
      if (!area(visible) || px(visible.left) >= px(visible.right) || px(visible.top) >= px(visible.bottom)) continue;
      const metadata = video.videoWidth && video.videoHeight && video.readyState >= 1;
      // A genuine first load can expose a sized player before metadata.
      // Never promote a dormant, empty video placeholder on the page.
      if (video.error) continue;
      if (!metadata && !identities.has(video) && video.networkState !== HTMLVideoElement.NETWORK_LOADING) {
        if (video.networkState === HTMLVideoElement.NETWORK_EMPTY && !video.currentSrc && !video.srcObject && !video.src) continue;
        return [10];
      }
      if (candidates.length === 16) return [9];
      const state = identify(video);
      if (state.awaitingData) {
        if (!metadata || video.readyState < 2) state.sawGap = true;
        else if (state.sawGap) state.awaitingData = false;
      }
      const ready = metadata && video.readyState >= 2 && !state.awaitingData;
      // Metadata without current data can be a stall. Preserve only the
      // previously reported clip on the same resolved source, never its mask.
      const buffering = metadata && video.readyState === 1 && !video.seeking && !state.awaitingData &&
        state.readyMedia === state.media && !!state.readySource &&
        state.readySource === (video.srcObject || video.currentSrc);
      candidates.push({video, visible, rect, state, ready, buffering});
    }
    const players = candidates.length < 2 ? candidates :
      candidates.filter(({video, visible}) => !behindPlayer(video, visible, candidates));
    result[3] = players.length;
    for (const {video, visible, rect, state, ready, buffering} of players) {
      if (ready) {
        state.reportedReady = true;
        state.readyMedia = state.media;
        state.readySource = video.srcObject || video.currentSrc;
      } else if (!buffering) {
        state.readyMedia = undefined;
        state.readySource = undefined;
      }
      result.push(state.player, ready || buffering ? state.media : 0, buffering ? cause.buffering : state.cause,
                  px(rect.left), px(rect.top), px(rect.right), px(rect.bottom),
                  px(visible.left), px(visible.top), px(visible.right), px(visible.bottom));
    }
    if (!result[3]) return [5];
    // Send only the visible boxes. The native helper ranks the videos once
    // and checks the winning rectangle against possible embedded players.
    let frameCount = 0;
    for (const iframe of frames) {
      if (fullscreen && !fullscreen.contains(iframe)) continue;
      const rect = iframe.getBoundingClientRect();
      if (rect.right <= 0 || rect.bottom <= 0 ||
          rect.left >= innerWidth || rect.top >= innerHeight || !iframe.checkVisibility(visibility)) continue;
      const box = visibleBox(iframe, rect);
      if (!box) return [7];
      if (!area(box) || px(box.left) >= px(box.right) || px(box.top) >= px(box.bottom)) continue;
      const exposed = exposedFrame(iframe, box, players);
      if (!exposed || px(exposed.left) >= px(exposed.right) || px(exposed.top) >= px(exposed.bottom)) continue;
      if (++frameCount > 16) return [9];
      result.push(px(exposed.left), px(exposed.top), px(exposed.right), px(exposed.bottom));
    }
    return result;
  }

  function update(heartbeat = false, retry = false) {
    if (!chrome.runtime?.id) {
      clearInterval(timer);
      clearTimeout(recovery);
      return;
    }
    const report = sample();
    const key = report.join(',');
    const visible = report.length > 1;
    // Transient clipping, opacity or a competing frame can change without
    // resizing the video. Drop authority immediately, then re-read live DOM.
    if (visible || hiddenPage || document.hidden || !watched.length) {
      clearTimeout(recovery);
      recovery = undefined;
      attempts = 0;
    } else if (!recovery) {
      if (!retry) attempts = 0;
      if (attempts < retryDelays.length) {
        recovery = setTimeout(() => {
          recovery = undefined;
          update(false, true);
        }, retryDelays[attempts++]);
      }
    }
    if (!visible && !active) return;
    if (!heartbeat && key === previous) return;
    active = visible;
    previous = key;
    chrome.runtime.sendMessage(report).catch(() => {});
    clearInterval(timer);
    if (active) timer = setInterval(() => update(true), 250);
  }

  function schedule() {
    if (!frame) frame = requestAnimationFrame(() => {
      frame = 0;
      update();
    });
  }

  // A site can insert a preloaded player or swap two paused players with
  // no media events. Coalesce DOM changes into one sample per display frame.
  const changes = new MutationObserver(records => {
    if (hiddenPage || document.hidden || (!watched.length && !videos.length)) return;
    if (layersChanged() ||
        records.some(record => record.type === 'attributes' &&
          (record.target instanceof HTMLVideoElement || record.target.localName === 'source'))) schedule();
  });
  changes.observe(document, {subtree: true, childList: true, attributes: true, attributeFilter: ['src']});
  window.navigation?.addEventListener('currententrychange', () => update());
  document.addEventListener('fullscreenchange', () => {
    // Renderer and Win32 client sizes can settle on different ticks.
    update(true);
    schedule();
    clearTimeout(fullscreenRetry);
    fullscreenRetry = setTimeout(() => update(true), 80);
  }, true);
  for (const name of ['play', 'pause', 'resize', 'durationchange', 'seeked',
                       'popstate', 'hashchange', 'DOMContentLoaded', 'scroll', 'transitionend', 'animationend']) {
    window.addEventListener(name, schedule, {capture: true, passive: true});
  }
  for (const name of ['loadstart', 'emptied']) {
    document.addEventListener(name, event => {
      if (event.isTrusted && event.target instanceof HTMLVideoElement) {
        const state = identities.get(event.target);
        if (state && !state.awaitingData) {
          if (state.reportedReady) {
            state.media = nextMedia();
            state.cause = cause.load;
          }
          state.reportedReady = false;
          state.source = undefined;
          state.awaitingData = true;
          state.sawGap = !event.target.videoWidth || event.target.readyState < 2;
        }
        update();
      }
    }, true);
  }
  for (const name of ['waiting', 'seeking', 'loadedmetadata', 'loadeddata', 'canplay', 'playing', 'error']) {
    document.addEventListener(name, event => {
      if (!event.isTrusted || !(event.target instanceof HTMLVideoElement)) return;
      const state = identities.get(event.target);
      if (state && ['loadeddata', 'canplay', 'playing'].includes(name) && event.target.readyState >= 2) state.awaitingData = false;
      update();
    }, true);
  }
  window.addEventListener('pagehide', () => {
    hiddenPage = true;
    sizes.disconnect();
    layers.disconnect();
    watched = [];
    watchedFrames = [];
    update();
  });
  window.addEventListener('pageshow', () => {
    hiddenPage = false;
    update(true);
  });
  document.addEventListener('visibilitychange', () => update(true));
  window.addEventListener('focus', () => update(true));
  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    if (message === 'sample') {
      update(true);
      respond(true);
    }
  });
  schedule();
})();
