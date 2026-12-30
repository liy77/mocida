// Touch scrolling for composed views: a finger that starts on a button, a card
// or a text field still scrolls the area under it, and a flick keeps gliding.
const SLOP = 8;          // travel before a press becomes a scroll
const FRICTION = 0.9965; // share of the speed kept each millisecond
const SLOWEST = 0.03;    // px/ms at which a glide ends
const FASTEST = 5;
const WINDOW = 100;      // ms of recent travel that set the speed of a flick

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
 * Follows one finger. `scroll(x, y, dy)` moves the content under (x, y) by dy
 * and returns false when nothing moved. `begin(target)` cancels the press.
 */
export function createTouchScroll({scroll, begin = () => {}, frame = requestAnimationFrame, cancel = cancelAnimationFrame, glide = true}) {
  let touch = null, pending = 0, carry = 0, tick = 0, speed = 0, last = 0, anchor = [0, 0];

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
      const dt = Math.min(50, Math.max(0, now - last));
      last = now;
      pending += speed * dt;
      speed *= FRICTION ** dt;
      if (Math.abs(speed) < SLOWEST || !flush()) { stop(); return; }
      tick = frame(run);
    } else flush();
  };

  return {
    /** Returns true when this press only caught a glide and must not click. */
    down(id, x, y, time, target) {
      const caught = speed !== 0;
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
      flush();
      const [t0, y0] = trail[0], [t1, y1] = trail[trail.length - 1];
      if (glide && !cancelled && t1 > t0 && time - t1 < WINDOW) {
        const v = Math.max(-FASTEST, Math.min(FASTEST, (y0 - y1) / (t1 - t0)));
        if (Math.abs(v) > 0.25) { speed = v; last = time; tick = frame(run); }
      }
      return true;
    },
    stop() { touch = null; stop(); },
  };
}
