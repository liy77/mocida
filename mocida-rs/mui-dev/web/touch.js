// Touch scrolling for composed views: a finger that starts on a button, a card
// or a text field still scrolls the area under it, and a flick keeps gliding.
const SLOP = 8;          // travel before a press becomes a scroll
const FRICTION = 0.9975; // share of the speed kept each millisecond
const SLOWEST = 0.03;    // px/ms at which a glide ends
const CAUGHT = 0.15;     // px/ms above which a press only stops the glide
const FASTEST = 6;
const WINDOW = 100;      // ms of recent travel that set the speed of a flick
const DECAY = -Math.log(FRICTION);

/** Targets whose own drag keeps the gesture. */
export function keepsTouch(el, focused) {
  if (!el) return true;
  const action = el.dataset?.action;
  if (action === 'slider' || action === 'segments') return true;
  if (action === 'drag') return !el.hasAttribute?.('aria-label');
  if (action) return false;
  if (el.tagName === 'INPUT') return el.type === 'range' || el === focused;
  return true;
}

/**
 * Backing pixels per CSS pixel. Phones and tablets draw shapes at up to 2x:
 * their text stays in the DOM at full sharpness, and 3x would more than double
 * the pixels painted and uploaded on every scrolled frame.
 */
export function backingDensity(ratio, coarse = false) {
  const r = ratio > 0 ? ratio : 1;
  return coarse ? Math.min(r, 2) : r;
}

/**
 * Rebuilds the labels of a frame. A row [first, count, dy, clipped] reuses
 * `count` held labels from `first`, moved down by `dy`.
 */
export function unfoldLabels(held, rows) {
  const out = [];
  for (const row of rows) {
    if (typeof row[0] !== 'number') { out.push(row); continue; }
    const [first, count, dy, clipped] = row;
    for (let k = first; k < first + count; k++) {
      const old = held[k];
      if (!old) throw Error('MocidaUI: labels out of step with the runtime');
      if (!dy) { out.push(old); continue; }
      const l = old.slice();
      l[2] += dy;
      if (clipped && l.length > 7) l[10] += dy;
      out.push(l);
    }
  }
  return out;
}

/**
 * Follows one finger. `scroll(x, y, dy)` moves the content under (x, y) by dy
 * and returns false when nothing moved. `begin(target)` cancels the press.
 */
export function createTouchScroll({scroll, begin = () => {}, frame = requestAnimationFrame, cancel = cancelAnimationFrame, glide = true}) {
  let touch = null, pending = 0, carry = 0, tick = 0, speed = 0, last = null, anchor = [0, 0];

  const flush = () => {
    carry += pending;
    pending = 0;
    const step = Math.trunc(carry);
    if (!step) return true;
    carry -= step;
    return scroll(anchor[0], anchor[1], step) !== false;
  };
  const stop = () => { if (tick) cancel(tick); tick = 0; speed = 0; pending = 0; carry = 0; };
  const run = (now) => {
    tick = 0;
    if (speed) {
      // The first frame after release carries what the finger left behind.
      const dt = last === null ? 16 : Math.min(50, Math.max(0, now - last));
      last = now;
      // Exact travel over the interval, so uneven frames cover the same distance.
      const kept = Math.exp(-DECAY * dt);
      pending += speed * (1 - kept) / DECAY;
      speed *= kept;
      if (Math.abs(speed) < SLOWEST || !flush()) { stop(); return; }
      tick = frame(run);
    } else flush();
  };

  return {
    /** Returns true when this press only caught a glide and must not click. */
    down(id, x, y, time, target) {
      const caught = Math.abs(speed) > CAUGHT;
      stop();
      touch = {id, x, y, at: y, target, moving: caught, trail: [[time, y]]};
      anchor = [x, y];
      return caught;
    },
    /** Returns true while the finger scrolls. */
    move(id, x, y, time) {
      if (!touch || touch.id !== id) return false;
      if (!touch.moving) {
        const dx = Math.abs(x - touch.x), dy = Math.abs(y - touch.y);
        if (Math.max(dx, dy) < SLOP) return false;
        if (dx > dy) { touch = null; return false; }
        touch.moving = true;
        touch.at = y;
        begin(touch.target);
      }
      pending += touch.at - y;
      touch.at = y;
      touch.trail.push([time, y]);
      while (touch.trail.length > 2 && time - touch.trail[0][0] > WINDOW) touch.trail.shift();
      if (!tick) tick = frame(run);
      return true;
    },
    up(id, time, cancelled = false) {
      if (!touch || touch.id !== id) return false;
      const {moving, trail} = touch;
      touch = null;
      if (!moving) return false;
      if (tick) { cancel(tick); tick = 0; }
      const [t0, y0] = trail[0], [t1, y1] = trail[trail.length - 1];
      if (glide && !cancelled && t1 > t0 && time - t1 < WINDOW) {
        const v = Math.max(-FASTEST, Math.min(FASTEST, (y0 - y1) / (t1 - t0)));
        // One frame per refresh: the rest of the drag goes with the glide.
        if (Math.abs(v) > 0.25) { speed = v; last = null; tick = frame(run); return true; }
      }
      flush();
      return true;
    },
    /** Whether a finger drags the content or a glide runs. */
    get active() { return speed !== 0 || !!touch?.moving; },
    stop() { touch = null; stop(); },
  };
}

const TILE = 256;  // CSS pixels of content on one canvas; sheets begin on the same grid
const REST = 160;  // ms without scrolling after which the runtime hears where the page is

/**
 * Whether a view at `y` needs the next sheet. `at` is [number, x, y, w, h,
 * offset, max, top, height, margin].
 */
export function needsSheet(at, y) {
  const [, , , , h, , max, top, height, margin] = at;
  return (top > 0 && y - top < margin - 2) || (top + height < max + h && top + height - (y + h) < margin - 2);
}

/** The tiles of a sheet that must be painted again, as [tile, from, to] in backing rows of the tile. */
export function staleTiles(sheet, was, rows) {
  const top = Math.round(sheet.at[7] * sheet.width / sheet.at[3]);
  const first = Math.floor(top / rows), last = Math.ceil((top + sheet.height) / rows);
  const whole = !was || !sheet.dirty || sheet.tick !== was.tick + 1 || was.at[0] !== sheet.at[0] ||
    was.width !== sheet.width || (was.at[7] !== sheet.at[7] && !sheet.shift);
  const out = [];
  for (let t = first; t < last; t++) {
    if (whole) { out.push([t, 0, rows]); continue; }
    let from = rows, to = 0;
    for (const [, y, , v] of sheet.dirty) {
      const a = Math.max(0, top + y - t * rows), b = Math.min(rows, top + y + v - t * rows);
      if (b > a) { from = Math.min(from, a); to = Math.max(to, b); }
    }
    if (to > from) out.push([t, from, to]);
  }
  return out;
}

/**
 * A Scroll the browser scrolls by itself. `box` scrolls `content`, which holds
 * tiles of pixels, scenes, labels and targets in the coordinates of the content.
 * `follow(y)` tells the runtime where the view is; `moving()` hears each step.
 */
export function createSheet({heap, follow, moving = () => {}, doc = document, makeImage = (w, h) => new ImageData(w, h),
  later = setTimeout, never = clearTimeout, now = () => performance.now(), frame = null}) {
  const make = (tag, cls) => { const el = doc.createElement(tag); el.className = cls; return el; };
  const box = make('div', 'scroller'), content = make('div', 'content');
  const tiles = make('div', 'tiles'), scenes = make('div', 'scenes'), labels = make('div', 'words'), targets = make('div', 'targets');
  tiles.setAttribute('aria-hidden', 'true');
  content.append(tiles, scenes, labels, targets);
  box.append(content);
  const shown = new Map(), spare = [];
  let sheet = null, image = null, pixels = null, rest = 0, asked = false, movedAt = -Infinity;
  // Tiles away from the view that wait for a later frame, as tile -> [from, to].
  const owed = new Map();
  let soon = false;

  const offset = () => sheet ? Math.max(0, Math.min(sheet.at[6], box.scrollTop)) : 0;
  const tell = () => {
    never(rest); rest = 0;
    if (!sheet) return;
    const y = offset();
    if (Math.abs(y - sheet.at[5]) < 1 && !needsSheet(sheet.at, y)) return;
    asked = true;
    try { follow(y); } finally { asked = false; }
  };
  box.addEventListener('scroll', () => {
    if (!sheet) return;
    const y = offset();
    if (owed.size) pay(false);
    if (Math.abs(y - sheet.at[5]) < 1) return;
    movedAt = now();
    moving();
    if (needsSheet(sheet.at, y)) { tell(); return; }
    never(rest);
    rest = later(tell, REST);
  }, {passive: true});

  function drop(t) {
    owed.delete(t);
    const tile = shown.get(t);
    shown.delete(t);
    tile.el.remove();
    spare.push(tile);
  }
  function paint(next, was) {
    const {width, height} = next, k = width / next.at[3], rows = Math.round(TILE * k);
    if (!image || image.width !== width || image.height !== rows) {
      for (const t of [...shown.keys()]) drop(t);
      for (const tile of spare) tile.el.width = tile.el.height = 0;
      spare.length = 0;
      image = makeImage(width, rows);
      pixels = new Uint32Array(image.data.buffer, image.data.byteOffset, width * rows);
      was = null;
    }
    if (was && was.tick === next.tick) return;
    const top = Math.round(next.at[7] * k);
    const first = Math.floor(top / rows), last = Math.ceil((top + height) / rows);
    for (const t of [...shown.keys()]) if (t < first || t >= last) drop(t);
    for (const t of [...owed.keys()]) if (t < first || t >= last) owed.delete(t);
    const stale = staleTiles(next, was, rows);
    for (let t = first; t < last; t++) if (!shown.has(t)) stale.push([t, 0, rows]);
    for (const [t, a, b] of stale) {
      const o = owed.get(t);
      owed.set(t, o ? [Math.min(a, o[0]), Math.max(b, o[1])] : [a, b]);
    }
    pay(false);
  }
  // Paints the owed tiles near the view, and with `more` one of the others.
  // Without `frame` every tile is painted at once.
  function pay(more) {
    if (!sheet || !owed.size) return;
    const y = offset(), h = sheet.at[4];
    const away = (t) => Math.max(0, y - (t + 1) * TILE, t * TILE - (y + h));
    const due = [];
    let other = null;
    for (const t of owed.keys()) {
      if (!frame || away(t) < TILE) due.push(t);
      else if (more && (other === null || away(t) < away(other))) other = t;
    }
    if (other !== null) due.push(other);
    if (due.length) draw(sheet, due);
    if (owed.size && !soon) { soon = true; frame(() => { soon = false; pay(true); }); }
  }
  function draw(next, due) {
    const {width, height} = next, k = width / next.at[3], rows = Math.round(TILE * k);
    const top = Math.round(next.at[7] * k);
    const src = new Uint32Array(heap(), next.pixels, width * height);
    for (const t of due) {
      const [from, to] = owed.get(t);
      owed.delete(t);
      let tile = shown.get(t);
      if (!tile) {
        tile = spare.pop();
        if (!tile) {
          const el = make('canvas', 'tile');
          el.width = width; el.height = rows;
          el.style.width = next.at[3] + 'px'; el.style.height = TILE + 'px';
          tile = {el, ctx: el.getContext('2d')};
        }
        tile.el.style.top = t * TILE + 'px';
        tiles.append(tile.el);
        shown.set(t, tile);
      }
      const a = Math.max(from, top - t * rows), b = Math.min(to, top + height - t * rows);
      if (b <= a) continue;
      for (let i = a * width, j = (t * rows + a - top) * width, end = b * width; i < end; i++, j++) {
        const p = src[j];
        pixels[i] = (p & 0xff00ff00) | ((p & 0xff) << 16) | ((p >>> 16) & 0xff);
      }
      tile.ctx.putImageData(image, 0, 0, 0, a, width, b - a);
    }
  }

  return {
    box, scenes, labels, targets,
    get active() { return !!sheet; },
    get at() { return sheet?.at || null; },
    get offset() { return offset(); },
    /** Whether the page moved a moment ago. */
    get moving() { return now() - movedAt < REST; },
    /** Shows the sheet of a frame. The box must be in the document. */
    show(next) {
      const was = sheet, at = next.at;
      sheet = next;
      const fresh = !was || was.at[0] !== at[0];
      if (!was || [1, 2, 3, 4].some((i) => was.at[i] !== at[i])) {
        Object.assign(box.style, {left: at[1] + 'px', top: at[2] + 'px', width: at[3] + 'px', height: at[4] + 'px'});
        content.style.width = at[3] + 'px';
      }
      if (!was || was.at[6] !== at[6] || was.at[4] !== at[4]) content.style.height = Math.ceil(at[6] + at[4]) + 'px';
      // The browser owns the place while it scrolls. Only a new page, or a move
      // the runtime made by itself, sets it from here.
      if (fresh || (!asked && Math.abs(at[5] - was.at[5]) >= 1 && Math.abs(at[5] - offset()) >= 1 && Math.abs(at[5] - Math.min(was.at[5], at[6])) >= 1)) {
        box.scrollTop = at[5];
      }
      if (fresh) { for (const t of [...shown.keys()]) drop(t); owed.clear(); }
      paint(next, fresh ? null : was);
    },
    /** Lets the runtime know where the view is before it handles input. */
    sync: tell,
    hide() {
      never(rest); rest = 0;
      sheet = null;
      for (const t of [...shown.keys()]) drop(t);
      owed.clear();
    },
    destroy() {
      this.hide();
      for (const tile of spare) tile.el.width = tile.el.height = 0;
      spare.length = 0;
      image = pixels = null;
    },
  };
}
