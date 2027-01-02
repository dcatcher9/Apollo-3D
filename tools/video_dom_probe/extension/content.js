// Top frame only. Keep the element ID stable and rotate the clip ID on load.
(() => {
  const randomId = () => (crypto.getRandomValues(new Uint32Array(1))[0] & 0x7fffffff) || 1;
  const documentId = randomId();
  const identities = new WeakMap();
  // A preload can reach HAVE_ENOUGH_DATA while Chromium still paints the
  // poster. Even a seek to zero clears it without creating a played range.
  const posterDismissed = new WeakSet();
  // V5/V6 reserve zero for unknown bounds. Keep a known empty picture in
  // the candidate list so a smaller advert cannot win during a scroll.
  const emptyPicture = [-1, -1, -1, -1];
  const cause = {initial: 1, load: 2, route: 3, source: 4, buffering: 5};
  let lastMedia = 0;
  function nextMedia() {
    lastMedia = lastMedia ? lastMedia % 2147483647 + 1 : randomId();
    return lastMedia;
  }
  let timer, frame, fullscreenRetry, active = false, offscreen = false, hiddenPage = false, previous = '';
  let recovery, attempts = 0;
  const retryDelays = [50, 120, 250, 500, 1000];
  const videos = document.getElementsByTagName('video');
  const frames = document.getElementsByTagName('iframe');
  // Match extension_protocol.h. An out-of-range report would be discarded
  // by the bridge and leave the previous crop live until its timeout.
  const coordinateLimit = 65536;
  const maxVideoNodes = 128;
  // loadstart can fire before the site has laid out the player. Observe only
  // the currently sampled set so detached elements never keep a page active.
  const sizes = new ResizeObserver(schedule);
  const layers = new MutationObserver(schedule);
  const layerNodes = new Set();
  let watched = [], watchedFrames = [];
  function resetLayers() {
    sizes.disconnect();
    layers.disconnect();
    layerNodes.clear();
    watched = [];
    watchedFrames = [];
  }
  const layersChanged = () => (videos.length <= maxVideoNodes ? videos.length : 0) !== watched.length ||
    watched.some((video, i) => video !== videos[i]) ||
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
    if (source && state.source && source !== state.source) posterDismissed.delete(video);
    if (source) state.source = source;
    state.route = currentRoute;
    return state;
  }

  const area = r => Math.max(0, r.right - r.left) * Math.max(0, r.bottom - r.top);
  const visibility = {checkOpacity: true, checkVisibilityCSS: true};

  function axisAligned(style) {
    if ((style.rotate && style.rotate !== 'none') || (style.perspective && style.perspective !== 'none') ||
        (style.scale && style.scale.includes('-'))) return false;
    if (!style.transform || style.transform === 'none') return true;
    const matrix = new DOMMatrixReadOnly(style.transform);
    return matrix.is2D && !matrix.b && !matrix.c && matrix.a > 0 && matrix.d > 0;
  }

  // Chromium resolves object-position to percentage and pixel offsets. An
  // edge-relative value like "right 8px" can serialize as calc(100% - 8px).
  function offset(value, space) {
    const simple = /^(-?[\d.]+)(%|px)$/.exec(value);
    if (simple) return Number(simple[1]) * (simple[2] === '%' ? space / 100 : 1);
    const calc = /^calc\((-?[\d.]+)% ([+-]) ([\d.]+)px\)$/.exec(value);
    if (calc) return Number(calc[1]) * space / 100 + Number(calc[2] + calc[3]);
    return NaN;
  }

  // Fit the decoded video in the *unclipped content box*. Scrolling only
  // intersects this result, never scales or re-centres the picture.
  function pictureBox(video, rect, visible, px) {
    const style = getComputedStyle(video);
    if (!visible.aligned || !axisAligned(style) || (style.clipPath && style.clipPath !== 'none') ||
        (style.objectViewBox && style.objectViewBox !== 'none')) return null;
    const inset = side => parseFloat(style['border' + side + 'Width']) + parseFloat(style['padding' + side]);
    const left = inset('Left'), top = inset('Top');
    const horizontal = left + inset('Right'), vertical = top + inset('Bottom');
    const borderBox = style.boxSizing === 'border-box';
    const w = parseFloat(style.width) - (borderBox ? horizontal : 0);
    const h = parseFloat(style.height) - (borderBox ? vertical : 0);
    if (!(w > 0 && h > 0 && video.videoWidth > 0 && video.videoHeight > 0)) return null;
    const sx = rect.width / (w + horizontal), sy = rect.height / (h + vertical);
    const x = rect.left + left * sx, y = rect.top + top * sy;
    const fx = w / video.videoWidth, fy = h / video.videoHeight;
    let scale;
    switch (style.objectFit) {
      case 'contain': scale = Math.min(fx, fy); break;
      case 'cover': scale = Math.max(fx, fy); break;
      case 'none': scale = 1; break;
      case 'scale-down': scale = Math.min(1, fx, fy); break;
      case 'fill': break;
      default: return null;
    }
    const width = scale === undefined ? w : video.videoWidth * scale;
    const height = scale === undefined ? h : video.videoHeight * scale;
    const position = style.objectPosition.match(/calc\([^()]*\)|\S+/g);
    if (position?.length !== 2) return null;
    const u = x + offset(position[0], w - width) * sx;
    const v = y + offset(position[1], h - height) * sy;
    if (!Number.isFinite(u) || !Number.isFinite(v)) return null;
    // Chromium snaps the video layer's origin and extent separately. Rounding
    // the far edge instead can admit one extra row or column of the matte.
    const l = px(Math.max(visible.left, x, u)), t = px(Math.max(visible.top, y, v));
    const r = Math.min(px(Math.min(visible.right, x + w * sx)), px(u) + px(width * sx));
    const b = Math.min(px(Math.min(visible.bottom, y + h * sy)), px(v) + px(height * sy));
    return r > l && b > t ? [l, t, r, b] : emptyPicture;
  }

  // Intersect in CSS pixels before rounding. The client box excludes borders
  // and scrollbars. A transform which tilts the clip has no exact rectangle.
  function visibleBox(element, rect) {
    let aligned = true;
    let left = Math.max(0, rect.left), top = Math.max(0, rect.top);
    let right = Math.min(innerWidth, rect.right), bottom = Math.min(innerHeight, rect.bottom);
    // The fullscreen subtree is painted in the top layer. Ancestors above
    // its root can still report their old windowed overflow boxes.
    const stop = document.fullscreenElement?.parentElement;
    for (let parent = element.parentElement; parent && parent !== stop && parent !== document.documentElement; parent = parent.parentElement) {
      const style = getComputedStyle(parent);
      if (style.display === 'contents') continue;
      aligned &&= axisAligned(style);
      if (style.clipPath && style.clipPath !== 'none') return null;
      // Paint containment clips both axes even when overflow is visible.
      // content-visibility:auto also applies paint containment when shown.
      const paint = /\b(paint|content|strict)\b/.test(style.contain) || style.contentVisibility === 'auto';
      const clipX = paint || style.overflowX !== 'visible', clipY = paint || style.overflowY !== 'visible';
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
    return {left, top, right, bottom, aligned};
  }

  // Require the same layer above the target at every point. A collection
  // of separate buttons, captions or hover controls is never a full cover.
  function coveredBy(hit, element, box, eligible) {
    const center = hit((box.left + box.right) / 2, (box.top + box.bottom) / 2);
    const end = center.indexOf(element);
    if (end <= 0) return false;
    const covering = center.slice(0, end).filter(eligible);
    if (!covering.length) return false;
    const dx = Math.min(1, (box.right - box.left) / 2);
    const dy = Math.min(1, (box.bottom - box.top) / 2);
    const inFront = (x, y) => {
      const stack = hit(x, y);
      const index = stack.indexOf(element);
      if (index <= 0) return false;
      for (let i = covering.length - 1; i >= 0; --i) {
        const layer = stack.indexOf(covering[i]);
        if (layer < 0 || layer >= index) covering.splice(i, 1);
      }
      return covering.length > 0;
    };
    return inFront(box.left + dx, box.top + dy) && inFront(box.right - dx, box.top + dy) &&
           inFront(box.left + dx, box.bottom - dy) && inFront(box.right - dx, box.bottom - dy);
  }

  function opaqueLayer(element, rectangular) {
    for (let node = element; node && node !== document.fullscreenElement?.parentElement; node = node.parentElement) {
      const style = getComputedStyle(node);
      if (style.opacity !== '1' || style.clipPath !== 'none' ||
          (style.maskImage && style.maskImage !== 'none') ||
          (style.filter && style.filter !== 'none') ||
          (style.mixBlendMode && style.mixBlendMode !== 'normal')) return false;
      if (rectangular && (!axisAligned(style) || style.clip !== 'auto' || style.borderRadius !== '0px')) return false;
    }
    return true;
  }

  // A tab can keep the outgoing video mounted underneath its replacement.
  function behindPlayer(hit, element, box, players) {
    const covering = players.filter(({video, visible, ready}) => video !== element && ready &&
      visible.left <= box.left && visible.top <= box.top &&
      visible.right >= box.right && visible.bottom >= box.bottom);
    return covering.length > 0 && coveredBy(hit, element, box, node =>
      covering.some(({video}) => video === node) && opaqueLayer(node, false));
  }

  // Hit tests alone also find transparent control surfaces. Require a single
  // opaque rectangular HTML background spanning the visible picture. Chromium
  // serializes ordinary fully opaque sRGB as rgb(), alpha colors as rgba().
  function behindOpaqueBox(hit, element, box) {
    return coveredBy(hit, element, box, node => {
      if (node.namespaceURI !== 'http://www.w3.org/1999/xhtml' || node.localName === 'iframe' ||
          node instanceof HTMLVideoElement || node.contains(element)) return false;
      const rect = node.getBoundingClientRect();
      if (rect.left > box.left || rect.top > box.top || rect.right < box.right || rect.bottom < box.bottom) return false;
      const style = getComputedStyle(node);
      if (style.visibility !== 'visible' || style.backgroundClip !== 'border-box' ||
          !/^rgb\(\d+, \d+, \d+\)$/.test(style.backgroundColor) ||
          node.getClientRects().length !== 1 || !opaqueLayer(node, true)) return false;
      const visible = visibleBox(node, rect);
      return visible && visible.left <= box.left && visible.top <= box.top &&
             visible.right >= box.right && visible.bottom >= box.bottom;
    });
  }

  // A frame behind the player can protrude past one edge. Subtract only a
  // proven occluded overlap whose remainder is a single rectangle. Ambiguous
  // stacks and complex remainders keep the entire constraint for native ranking.
  function exposedFrame(hit, iframe, box, players) {
    if (behindPlayer(hit, iframe, box, players)) return null;
    if (players.length !== 1) return box;
    const {visible, ready, rect} = players[0];
    if (!ready || area(box) >= area(rect)) return box;
    const overlap = {
      left: Math.max(visible.left, box.left), top: Math.max(visible.top, box.top),
      right: Math.min(visible.right, box.right), bottom: Math.min(visible.bottom, box.bottom),
    };
    if (!area(overlap) || area(overlap) === area(box)) return box;
    const edges = ['left', 'right', 'top', 'bottom'].filter(edge => box[edge] !== overlap[edge]);
    if (edges.length !== 1 || !behindPlayer(hit, iframe, overlap, players)) return box;
    const opposite = {left: 'right', right: 'left', top: 'bottom', bottom: 'top'};
    return {...box, [opposite[edges[0]]]: overlap[edges[0]]};
  }

  function sample() {
    // A visible player may lose keyboard focus. The worker checks that its
    // tab is active and only the original window may continue unfocused.
    if (hiddenPage || document.hidden) return [4];
    if (window.visualViewport?.scale !== 1) return [8];
    const scale = window.devicePixelRatio;
    const px = value => Math.round(value * scale);
    const result = [documentId, px(innerWidth), px(innerHeight), 0];
    if (layersChanged()) {
      resetLayers();
      watched = videos.length <= maxVideoNodes ? Array.from(videos) : [];
      watchedFrames = Array.prototype.slice.call(frames, 0, 16);
      for (const video of watched) sizes.observe(video);
      // A single hidden player can appear when an ancestor changes class,
      // even after the last retry. Other layers may change stacking order.
      if (watched.length && watched.length <= 16) {
        for (const iframe of watchedFrames) sizes.observe(iframe);
        for (const element of [...watched, ...watchedFrames]) {
          for (let node = element; node && !layerNodes.has(node); node = node.parentElement) layerNodes.add(node);
        }
        for (const node of layerNodes) layers.observe(node, {attributeFilter: ['style', 'class', 'hidden']});
      }
    }
    if (!videos.length) return [5];
    if (videos.length > maxVideoNodes) return [9];
    if (!(result[1] > 0 && result[1] <= coordinateLimit && result[2] > 0 && result[2] <= coordinateLimit)) return [7];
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
      if (!metadata && video.networkState !== HTMLVideoElement.NETWORK_LOADING) {
        if (video.networkState === HTMLVideoElement.NETWORK_EMPTY && !video.currentSrc && !video.srcObject && !video.src) continue;
        if (!identities.has(video)) return [10];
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
    // Multiple layers often share one box. Cache only within this layout
    // sample. Bound hit tests even when every iframe ends up being omitted.
    // Missing evidence keeps the iframe as a constraint for native ranking.
    const stacks = new Map();
    let limit = 5 * 2 * candidates.length; // full player and fitted picture
    const hit = (x, y) => {
      const key = x + ',' + y;
      if (stacks.has(key)) return stacks.get(key);
      if (!document.elementsFromPoint || stacks.size >= limit) return [];
      const stack = document.elementsFromPoint(x, y);
      stacks.set(key, stack);
      return stack;
    };
    const players = candidates.length < 2 ? candidates :
      candidates.filter(({video, visible}) => !behindPlayer(hit, video, visible, candidates));
    result[3] = players.length;
    for (const {video, visible, rect, state, ready, buffering} of players) {
      const bounds = [px(rect.left), px(rect.top), px(rect.right), px(rect.bottom)];
      if (!bounds.every(value => Math.abs(value) <= coordinateLimit)) return [7];
      if (ready) {
        state.reportedReady = true;
        state.readyMedia = state.media;
        state.readySource = video.srcObject || video.currentSrc;
      } else if (!buffering) {
        state.readyMedia = undefined;
        state.readySource = undefined;
      }
      // A player can be inserted after it was already paused or sought off-page.
      const poster = video.paused && video.getAttribute('poster')?.trim() &&
        !posterDismissed.has(video) && !video.played.length &&
        !(ready && !video.seeking && video.currentTime > 0);
      let picture = poster ? emptyPicture : ready || buffering ? pictureBox(video, rect, visible, px) : null;
      if (picture !== emptyPicture) {
        const box = picture ? {left: picture[0] / scale, top: picture[1] / scale,
                               right: picture[2] / scale, bottom: picture[3] / scale} : visible;
        // Keep ranking and the heartbeat alive. Releasing the document here
        // would let accessibility immediately reselect the hidden player.
        if (behindOpaqueBox(hit, video, box)) picture = emptyPicture;
      }
      result.push(state.player, ready || buffering ? state.media : 0, buffering ? cause.buffering : state.cause,
                  ...bounds,
                  px(visible.left), px(visible.top), px(visible.right), px(visible.bottom),
                  ...(picture ?? [0, 0, 0, 0]));
    }
    if (!result[3]) return [5];
    // Send only the visible boxes. The native helper ranks the videos once
    // and checks the winning rectangle against possible embedded players.
    limit = stacks.size + 5 * 16;
    const reported = new Set();
    // A verified client contains a viewport within rounding tolerance.
    // On busy pages avoid spending the frame budget on rectangles below
    // even the smallest possible native five-percent minimum.
    const minArea = Math.max(0, result[1] - 4) * Math.max(0, result[2] - 4) / 20;
    for (const iframe of frames) {
      if (fullscreen && !fullscreen.contains(iframe)) continue;
      const rect = iframe.getBoundingClientRect();
      if (rect.right <= 0 || rect.bottom <= 0 ||
          rect.left >= innerWidth || rect.top >= innerHeight || !iframe.checkVisibility(visibility)) continue;
      const box = visibleBox(iframe, rect);
      if (!box) return [7];
      if (!area(box) || px(box.left) >= px(box.right) || px(box.top) >= px(box.bottom)) continue;
      if (frames.length > 16 && (px(box.right) - px(box.left)) * (px(box.bottom) - px(box.top)) < minArea) continue;
      const exposed = exposedFrame(hit, iframe, box, players);
      if (!exposed || px(exposed.left) >= px(exposed.right) || px(exposed.top) >= px(exposed.bottom) ||
          behindOpaqueBox(hit, iframe, exposed)) continue;
      const bounds = [px(exposed.left), px(exposed.top), px(exposed.right), px(exposed.bottom)];
      const key = bounds.join(',');
      if (reported.has(key)) continue;
      reported.add(key);
      if (reported.size > 16) return [9];
      result.push(...bounds);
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
    // After a fully scrolled-out player, a hide or another rejection must
    // end the worker's brief document binding even though no crop remains.
    if (!visible && !active && (!offscreen || report[0] === 5)) return;
    if (!heartbeat && key === previous) return;
    active = visible;
    offscreen = !visible && report[0] === 5;
    previous = key;
    chrome.runtime.sendMessage(visible ? {version: 5, report} : report).catch(() => {});
    clearInterval(timer);
    if (active) timer = setInterval(() => update(true), 250);
  }

  function schedule() {
    if (!frame) frame = requestAnimationFrame(() => {
      frame = 0;
      update();
    });
  }

  // Hover can reveal a dormant player through CSS alone. Its controls may
  // receive the pointer, so listen above them. Coalesce crossings between
  // controls and reuse the bounded retries if the reveal takes a few frames.
  let lastHover = -Infinity;
  document.addEventListener('pointerover', event => {
    if (!event.isTrusted || active || hiddenPage || document.hidden || !watched.length ||
        event.timeStamp - lastHover < 250) return;
    lastHover = event.timeStamp;
    schedule();
  }, {capture: true, passive: true});

  // A site can insert a preloaded player or swap two paused players with
  // no media events. Coalesce DOM changes into one sample per display frame.
  const changes = new MutationObserver(records => {
    if (hiddenPage || document.hidden || (!watched.length && !videos.length)) return;
    // Reparenting a player or its container can leave both element lists
    // unchanged. Rebind the style observers to its new clipping ancestors.
    if (layerNodes.size && records.some(record => record.removedNodes?.length &&
        Array.prototype.some.call(record.removedNodes, node => layerNodes.has(node)))) {
      resetLayers();
      schedule();
      return;
    }
    if (layersChanged() ||
        records.some(record => record.type === 'attributes' &&
          (record.target instanceof HTMLVideoElement || record.target.localName === 'source'))) schedule();
  });
  changes.observe(document, {subtree: true, childList: true, attributes: true, attributeFilter: ['src', 'poster']});
  // A pinch can end without resizing the layout viewport or player.
  window.visualViewport?.addEventListener('resize', schedule);
  window.navigation?.addEventListener('currententrychange', () => update());
  document.addEventListener('fullscreenchange', () => {
    // Renderer and Win32 client sizes can settle on different ticks.
    update(true);
    schedule();
    clearTimeout(fullscreenRetry);
    fullscreenRetry = setTimeout(() => update(true), 80);
  }, true);
  for (const name of ['pause', 'resize', 'durationchange',
                       'popstate', 'hashchange', 'DOMContentLoaded', 'scroll', 'transitionend', 'animationend']) {
    window.addEventListener(name, schedule, {capture: true, passive: true});
  }
  for (const name of ['loadstart', 'emptied']) {
    document.addEventListener(name, event => {
      if (event.isTrusted && event.target instanceof HTMLVideoElement) {
        posterDismissed.delete(event.target);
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
  for (const name of ['waiting', 'seeking', 'seeked', 'play', 'loadedmetadata', 'loadeddata', 'canplay', 'playing', 'error']) {
    document.addEventListener(name, event => {
      if (!event.isTrusted || !(event.target instanceof HTMLVideoElement)) return;
      if (name === 'play' || name === 'playing' || name === 'seeked') posterDismissed.add(event.target);
      const state = identities.get(event.target);
      if (state && ['loadeddata', 'canplay', 'playing'].includes(name) && event.target.readyState >= 2) state.awaitingData = false;
      update();
    }, true);
  }
  window.addEventListener('pagehide', () => {
    hiddenPage = true;
    resetLayers();
    update();
  });
  window.addEventListener('pageshow', () => {
    hiddenPage = false;
    update(true);
  });
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) resetLayers();
    update(true);
  });
  window.addEventListener('focus', () => update(true));
  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    if (message === 'sample') {
      update(true);
      respond(true);
    }
  });
  schedule();
})();
