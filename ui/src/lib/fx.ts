/* LED preview engine for the drawn bar, theme cards, and lifecycle nodes. */
import { TEMP_FXS, type Profile, type PrinterState } from '../api/types';

/* One color as red, green, and blue, 0 to 255. */
export type RGB = [number, number, number];

/* Converts "#rrggbb" to [r, g, b]. */
const hex = (h: string): RGB => [1, 3, 5].map(i => parseInt(String(h).slice(i, i + 2), 16) || 0) as RGB;

/* Converts hue, saturation, and value (0 to 1) to [r, g, b]. */
const hsv = (h: number, s = 1, v = 1): RGB => {
  /* f: one channel at the hue offset n. */
  const f = (n: number): number => {
    const k = (n + h * 6) % 6;
    return v - v * s * Math.max(0, Math.min(k, 4 - k, 1));
  };
  return [f(5) * 255, f(3) * 255, f(1) * 255];
};

/* Scales a color by a factor. */
export const sc = (c: RGB, k: number): RGB => [Math.round(c[0] * k), Math.round(c[1] * k), Math.round(c[2] * k)];

/* Returns a CSS rgb() color. */
export const rgb = (c: RGB): string => `rgb(${c[0]} ${c[1]} ${c[2]})`;

/* The nozzle temperatures that the temperature effects preview with, or null when unknown. */
export type Temp = { nozzle: number | null; target: number | null };

/* Returns the color of a temperature: blue at 40 deg C, red at 300 deg C, through cyan, green, and yellow. */
const tempColor = (c: number): RGB => hsv((2 / 3) * (1 - Math.max(0, Math.min(1, (c - 40) / 260))));

/* Returns the live nozzle temperatures of the printer, or undefined unless the link is live and the nozzle is known. */
export function liveTemp(pr: PrinterState | undefined): Temp | undefined {
  return pr?.link === 'live' && pr.nozzle !== null ? { nozzle: pr.nozzle, target: pr.nozzle_target } : undefined;
}

/* Returns the animation rate of a speed, 1 to 100, in effect cycles per second, capped at 1 so a strobe never flashes faster than 3 Hz. */
const rate = (speed: number): number => Math.min(1, 0.15 + (speed || 1) / 100 * 0.9);

/* Returns the speed that a profile runs at: with speed_fan on and a known fan percent, it rises from speed to 100 with the fan. */
export function effSpeed(p: Profile, fan: number | null | undefined): number {
  /* s: the profile speed, which is the slowest speed; k: the fan percent, clamped to 0 to 100. */
  const s = p.speed || 1;
  if (!p.speed_fan || fan === null || fan === undefined) return s;
  const k = Math.max(0, Math.min(100, fan));
  return Math.round(s + (100 - s) * k / 100);
}

/* A speed clock: returns the effect position for a time in seconds and the speed at that time. */
export type Clock = (tm: number, speed: number) => number;

/* Returns a new speed clock. The position grows by the time step times the current rate, so a speed change does not make the effect jump. */
export function mkClock(): Clock {
  /* pos: the effect position, NaN before the first call; last: the time of the last call. */
  let pos = NaN;
  let last = 0;
  return (tm, speed) => {
    /* f: the rate at the current speed. A first call or a time that goes back (the still frame) starts at tm times the rate. */
    const f = rate(speed);
    pos = Number.isNaN(pos) || tm < last ? tm * f : pos + (tm - last) * f;
    last = tm;
    return pos;
  };
}

/* Renders one approximate frame of a profile: n colors at time t, with progress pct (or -1). pos is the effect position from a speed clock; without it, the position is t times the rate of the profile speed. temp holds the nozzle temperatures; without them the temperature effects show a 12 s demo warm-up. */
export function fxFrame(p: Profile, t: number, n: number, pct = -1, pos?: number, temp?: Temp): RGB[] {
  /* out: the frame; base: the main color; b: brightness factor; x: the effect position; fill: progress fill on; lit: lit LED count. */
  const out: RGB[] = [];
  const base = hex(p.color || '#ffffff');
  const b = p.brightness <= 0 ? 0 : 0.3 + 0.7 * p.brightness / 100;
  const x = pos ?? t * rate(p.speed);
  const fill = p.fill && pct >= 0 && !TEMP_FXS.includes(p.effect);
  const lit = Math.round(n * pct / 100);
  /* tp: the preview temperatures: the live ones, or a demo warm-up from 40 deg C to 220 deg C on a 12 s loop. */
  const tp: Temp = temp?.nozzle === null || temp === undefined
    ? { nozzle: 40 + 180 * ((t / 12) % 1), target: 220 }
    : temp;
  /* nozzle: the preview nozzle temperature; top: the top of the thermometer scale, the hot point when the target is not useful. */
  const nozzle = tp.nozzle as number;
  const top = tp.target !== null && tp.target > 40 ? tp.target : 300;
  /* frac: the filled fraction of the thermometer bar, 0 at the cold point and 1 at the top. */
  const frac = Math.max(0, Math.min(1, (nozzle - 40) / (top - 40)));
  /* warm: the lit LED count of the thermometer, at least one. */
  const warm = Math.max(1, Math.round(n * frac));
  for (let i = 0; i < n; i++) {
    /* c: the color of LED i. */
    let c: RGB;
    switch (p.effect) {
      case 'breathing': c = sc(base, 0.18 + 0.82 * (0.5 - 0.5 * Math.cos(2 * Math.PI * x))); break;
      case 'strobe': c = ((x * 3) % 1) < 0.5 ? base : [0, 0, 0]; break;
      case 'wave': c = sc(base, 0.15 + 0.85 * (0.5 + 0.5 * Math.sin(2 * Math.PI * (i / n * 1.6 - x)))); break;
      case 'marquee': c = Math.floor(i / 3 - x * 6) % 2 === 0 ? base : sc(base, 0.08); break;
      case 'color_cycle': c = hsv((x * 0.2) % 1); break;
      case 'rainbow': c = hsv(((i / n) + x * 0.25) % 1); break;
      case 'temperature': c = tempColor(nozzle); break;
      case 'thermometer': c = i < warm ? tempColor(40 + (i + 0.5) / n * (top - 40)) : hex(p.rest || '#000000'); break;
      case 'cylon': {
        /* L: last LED index; u: round-trip fraction; s: unfolded head path; h: head position; w: tail length; d: LEDs since the head passed i. */
        const L = n - 1, u = ((x % 1) + 1) % 1, s = u * 2 * L, h = s <= L ? s : 2 * L - s, w = Math.max(1.5, 3 * L / 31);
        const d = s >= 2 * L - i ? s - (2 * L - i) : s >= i ? s - i : s + i;
        c = sc(base, Math.max(1 - Math.abs(h - i), Math.exp(-3 * d / w)) ** (1 / 2.2));
        break;
      }
      default: c = base;
    }
    if (fill && i >= lit) c = hex(p.rest || '#000000');
    out.push(sc(c, b));
  }
  return out;
}

/* Converts the state frame (hex rrggbb per LED) to colors. */
export function parseFrame(s: string | undefined): RGB[] {
  /* out: the decoded colors; str: the frame text. */
  const out: RGB[] = [];
  const str = s || '';
  for (let i = 0; i + 6 <= str.length; i += 6) out.push(hex('#' + str.slice(i, i + 6)));
  return out;
}

/* Fills a strip element with n LED elements. */
function mkStrip(el: HTMLElement, n: number): HTMLElement {
  el.replaceChildren(...Array.from({ length: n }, () => document.createElement('i')));
  return el;
}

/* Paints one frame onto a strip element. */
export function paint(el: HTMLElement, frame: RGB[]): void {
  /* k: the LED elements. */
  const k = el.children;
  if (k.length !== frame.length) mkStrip(el, frame.length);
  for (let i = 0; i < frame.length; i++) (k[i] as HTMLElement).style.setProperty('--c', rgb(frame[i]));
}

/* Media query for reduced motion. With it, previews show one still frame. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');
/* Functions that paint preview strips on each animation tick. */
const painters: ((tm: number) => void)[] = [];
/* Time of the last painted tick. */
let lastT = 0;

/* Paints all preview strips at about 30 frames per second. */
function loop(ts: number): void {
  if (ts - lastT > 33) {
    lastT = ts;
    /* tm: the time in seconds, or a still time with reduced motion. */
    const tm = RM.matches ? 1.2 : ts / 1000;
    painters.forEach(p => p(tm));
  }
  requestAnimationFrame(loop);
}
requestAnimationFrame(loop);

/* Registers a painter and returns a function that removes it again. */
export function addPainter(fn: (tm: number) => void): () => void {
  painters.push(fn);
  return () => {
    /* i: the index of the painter. */
    const i = painters.indexOf(fn);
    if (i >= 0) painters.splice(i, 1);
  };
}

/* Returns true when an element is on screen in the layout. */
export const visible = (el: HTMLElement): boolean => el.offsetParent !== null;
