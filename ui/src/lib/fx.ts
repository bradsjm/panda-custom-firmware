// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* LED preview engine for the drawn bar, theme cards, and lifecycle nodes. */
import { TEMP_FXS, type Fx, type Profile, type PrinterState } from '../api/types';

/* One color as red, green, and blue, 0 to 255. */
export type RGB = [number, number, number];

/* Converts "#rrggbb" to [r, g, b]. Exported for the preview brightness floor of Lifecycle.tsx. */
export const hex = (h: string): RGB => [1, 3, 5].map(i => parseInt(String(h).slice(i, i + 2), 16) || 0) as RGB;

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

/* Returns a frame with dim values lifted, because lit LEDs look bright in a room. The drawn device and the live logo preview use it. */
export const lift = (f: RGB[]): RGB[] => f.map(col => {
  /* mx: the brightest channel of this LED. */
  const mx = Math.max(...col);
  return mx ? sc(col, (76 + 0.7 * mx) / mx) : col;
});

/* Returns a CSS rgb() color. */
export const rgb = (c: RGB): string => `rgb(${c[0]} ${c[1]} ${c[2]})`;

/* The temperatures of both heaters that the temperature effects preview with; a value is null when unknown. */
export type Temp = { nozzle: number | null; nozzle_target: number | null; bed: number | null; bed_target: number | null };

/* Returns the live temperatures of both heaters, or undefined without a live printer link. */
export function liveTemp(pr: PrinterState | undefined): Temp | undefined {
  return pr?.link === 'live'
    ? { nozzle: pr.nozzle, nozzle_target: pr.nozzle_target, bed: pr.bed, bed_target: pr.bed_target }
    : undefined;
}

/* Returns true when a temperature value is a known number. */
const knownTemp = (v: number | null): v is number => v !== null && Number.isFinite(v);

/* Returns the temperature bar gradient at position k: hue 172 at the first pixel toward red at the last, on the 256-step wheel. */
const gradColor = (k: number): RGB => hsv((172 / 256) * (1 - k));

/* Returns the wave level of pixel i at the effect position x, 0.25 to 1, moving from the first pixel toward the last. */
const waveLevel = (i: number, n: number, x: number): number => 0.25 + 0.75 * (0.5 + 0.5 * Math.sin(2 * Math.PI * (i / n - x)));

/* Blends color a toward color b by t: 0 gives a and 1 gives b. */
const blend = (a: RGB, b: RGB, t: number): RGB => [
  Math.round(a[0] * (1 - t) + b[0] * t),
  Math.round(a[1] * (1 - t) + b[1] * t),
  Math.round(a[2] * (1 - t) + b[2] * t),
];

/* Returns the demo warm-up: the nozzle from 40 to 220 deg C and the bed from 25 to 60 deg C on one 12 s loop. */
const demoTemp = (t: number): Temp => {
  /* k: the loop position, 0 to 1. */
  const k = (t / 12) % 1;
  return { nozzle: 40 + 180 * k, nozzle_target: 220, bed: 25 + 35 * k, bed_target: 60 };
};

/* Renders the shared temperature bar from its own heater source: a position gradient with a wave, a Q8 boundary, and rest above. */
function tempBar(p: Profile, temp: Temp, x: number, n: number): RGB[] {
  /* bed: true for the bed source; cold: its cold point; fallback: its top without a useful target. */
  const bed = p.effect === 'thermometer';
  const cold = bed ? 25 : 40;
  const fallback = bed ? 120 : 300;
  /* actual, target: the readings of this effect's heater. */
  const actual = bed ? temp.bed : temp.nozzle;
  const target = bed ? temp.bed_target : temp.nozzle_target;
  /* top: the known target above the cold point, otherwise the fallback top. */
  const top = knownTemp(target) && target > cold ? target : fallback;
  /* rest: the unlit color; out: the rendered frame. */
  const rest = hex(p.rest || '#000000');
  const out: RGB[] = [];
  if (!knownTemp(actual)) {
    /* An unknown temperature shows the profile color with the same wave across the whole bar. */
    for (let i = 0; i < n; i++) out.push(sc(hex(p.color || '#ffffff'), waveLevel(i, n, x)));
    return out;
  }
  /* frac: the lit fraction of the bar; lit: the lit length in 1/256 pixel units, at least one pixel. */
  const frac = Math.max(0, Math.min(1, (actual - cold) / (top - cold)));
  const lit = Math.max(256, Math.floor(frac * n * 256));
  /* full: the fully lit pixel count; boundary: the boundary pixel's lit fraction, 0 to 1. */
  const full = lit >> 8;
  const boundary = (lit & 0xff) / 256;
  for (let i = 0; i < n; i++) {
    /* c: the lit gradient color of LED i with its wave. */
    const c = sc(gradColor((i + 0.5) / n), waveLevel(i, n, x));
    if (i < full) out.push(c);
    else if (i === full) out.push(blend(c, rest, 1 - boundary));
    else out.push(rest);
  }
  return out;
}

/* Returns the firmware animation period of a speed in milliseconds, pd_fx_period_ms: 8000 ms at speed 1 down to 500 ms at speed 100
 * on an exponential curve. The rounded formula reproduces every entry of the firmware k_period_ms table. */
export const periodMs = (speed: number): number => Math.round(8000 * (1 / 16) ** ((Math.max(1, Math.min(100, Math.round(speed) || 1)) - 1) / 99));

/* Returns the effect cycles per second of an effect at a speed: one firmware period per lap for the chase effects, the preview rate for the others. */
export const fxRate = (_fx: Fx | undefined, speed: number): number => 1000 / periodMs(speed);

/* The firmware gamma 2.2 table: index is the linear value, value is round(255 * (i/255)^2.2). */
const GAMMA = Array.from({ length: 256 }, (_, i) => Math.round(255 * (i / 255) ** 2.2));

/* Returns the command value whose gamma table entry reaches lin, 0 to 255: the firmware inv_gamma. */
function invGamma(lin: number): number {
  /* cmd: the command value that walks up from black; the last table entry is 255, so the search ends. */
  let cmd = 0;
  while (GAMMA[cmd] < lin) cmd++;
  return cmd;
}

/* Returns the firmware hue-wheel color for a hue 0 to 255: six sectors of 43 steps at full saturation and value. */
function hueRgb(hue: number): RGB {
  /* sector: the wheel sector; up: the rising ramp inside it, 0 to 255; down: the falling ramp. */
  const sector = Math.floor(hue / 43);
  const up = Math.floor(((hue - sector * 43) * 255) / 43);
  const down = 255 - up;
  switch (sector) {
    case 0: return [255, up, 0];
    case 1: return [down, 255, 0];
    case 2: return [0, 255, up];
    case 3: return [0, down, 255];
    case 4: return [up, 0, 255];
    default: return [255, 0, down];
  }
}

/* Returns the chase frame of n pixels at the period phase u, 0 to 1, with the firmware Q8 arithmetic (1/256 pixel), before brightness.
 * The head runs from pixel 0 toward pixel n-1 once per period. Each pixel fades over a tail of max(2, n/3) whole pixels behind
 * the head, through the inverse gamma. twin adds a second head half a lap away; rainbow takes the hue of the phase. */
function chase(base: RGB, u: number, n: number, twin: boolean, rainbow: boolean): RGB[] {
  /* span: the lap length in Q8 units; head: the Q8 head position; L: the tail length in whole pixels; col: the color of every lit pixel. */
  const span = n * 256;
  const head = Math.floor(u * span);
  const L = Math.max(2, Math.floor(n / 3));
  const col = rainbow ? hueRgb(Math.floor(u * 256) & 255) : base;
  /* lvl: the linear level 0 to 255 of pixel i behind a Q8 head h. */
  const lvl = (i: number, h: number): number => {
    /* d: the Q8 distance of pixel i behind the head, 0 to span. */
    const d = (((h - i * 256) % span) + span) % span;
    return d >= L * 256 ? 0 : Math.round(((256 - Math.floor(d / L)) * 255) / 256);
  };
  return Array.from({ length: n }, (_, i) => {
    /* lin: the larger level of the heads. */
    const lin = Math.max(lvl(i, head), twin ? lvl(i, (head + 128 * n) % span) : 0);
    return sc(col, invGamma(lin) / 255);
  });
}

/* Returns the speed that a profile runs at: with speed_fan on and a known fan percent, it rises from speed to 100 with the fan. */
export function effSpeed(p: Profile, fan: number | null | undefined): number {
  /* s: the profile speed, which is the slowest speed; k: the fan percent, clamped to 0 to 100. */
  const s = p.speed || 1;
  if (!p.speed_fan || fan === null || fan === undefined) return s;
  const k = Math.max(0, Math.min(100, fan));
  return Math.round(s + (100 - s) * k / 100);
}

/* A speed clock: returns the effect position for a time in seconds, the speed at that time, and the effect, which picks the rate. */
export type Clock = (tm: number, speed: number, fx?: Fx) => number;

/* Returns a new speed clock. The position grows by the time step times the current rate, so a speed change does not make the effect jump. */
export function mkClock(): Clock {
  /* pos: the effect position, NaN before the first call; last: the time of the last call. */
  let pos = NaN;
  let last = 0;
  return (tm, speed, fx) => {
    /* f: the rate of the effect at the current speed. A first call or a time that goes back (the still frame) starts at tm times the rate. */
    const f = fxRate(fx, speed);
    pos = Number.isNaN(pos) || tm < last ? tm * f : pos + (tm - last) * f;
    last = tm;
    return pos;
  };
}

/* Renders one approximate frame of a profile: n colors at time t, with progress pct (or -1). pos is the effect position from a speed clock; without it, the position is t times the rate of the profile effect and speed. x counts firmware periods for every effect. temp holds the live heater temperatures; without them the temperature effects show a 12 s demo warm-up. */
export function fxFrame(p: Profile, t: number, n: number, pct = -1, pos?: number, temp?: Temp): RGB[] {
  /* out: the frame; base: the main color; b: brightness factor; x: the effect position; fill: progress fill on; lit: lit LED count. */
  const out: RGB[] = [];
  const base = hex(p.color || '#ffffff');
  const b = p.brightness <= 0 ? 0 : 0.3 + 0.7 * p.brightness / 100;
  const x = pos ?? t * fxRate(p.effect, p.speed);
  /* u: the position inside one firmware period, 0 to 1. */
  const u = ((x % 1) + 1) % 1;
  const fill = p.fill && pct >= 0 && !TEMP_FXS.includes(p.effect);
  /* rest: the unlit color; litQ8: the lit length in 1/256 pixel units; full: fully lit pixels; frac: the boundary fraction. */
  const rest = hex(p.rest || '#000000');
  const litQ8 = fill ? Math.floor((n * Math.min(100, Math.max(0, pct)) * 256) / 100) : 0;
  const full = litQ8 >> 8;
  const frac = (litQ8 & 255) / 256;
  /* tempFrame: the temperature bar of this effect, or null for the other effects. */
  const tempFrame = TEMP_FXS.includes(p.effect) ? tempBar(p, temp ?? demoTemp(t), x, n) : null;
  /* chaseFrame: the chase frame at the period phase of x, or null for the other effects. */
  const chaseFrame = p.effect === 'chase' || p.effect === 'twin_chase' || p.effect === 'rainbow_chase'
    ? chase(base, u, n, p.effect === 'twin_chase', p.effect === 'rainbow_chase')
    : null;
  for (let i = 0; i < n; i++) {
    /* c: the color of LED i. */
    let c: RGB;
    if (tempFrame || chaseFrame) {
      c = (tempFrame ?? chaseFrame!)[i];
    } else {
      switch (p.effect) {
        case 'breathing': c = sc(base, 0.5 + 0.5 * Math.sin(2 * Math.PI * u)); break;
        case 'strobe': {
          /* P: the firmware period in milliseconds; F: the flash period, at least 334 ms so the bar never flashes faster than 3 Hz. */
          const P = periodMs(p.speed), F = Math.max(334, P / 6);
          c = (x * P) % F < 60 ? base : [0, 0, 0];
          break;
        }
        case 'wave': c = sc(base, 0.5 + 0.5 * Math.sin(2 * Math.PI * (i / n - u))); break;
        case 'marquee': {
          /* s: the firmware shift inside the six-pixel dash pattern. */
          const s = Math.floor(u * n) % 6;
          c = (i + 6 - s) % 6 < 3 ? base : [0, 0, 0];
          break;
        }
        case 'color_cycle': c = hsv(u); break;
        case 'rainbow': c = hsv((((i / n) - u) % 1 + 1) % 1); break;
        case 'cylon': {
          /* L: last LED index; u: round-trip fraction; s: unfolded head path; h: head position; w: tail length; d: LEDs since the head passed i. */
          const L = n - 1, u = ((x % 1) + 1) % 1, s = u * 2 * L, h = s <= L ? s : 2 * L - s, w = Math.max(1.5, 3 * L / 31);
          const d = s >= 2 * L - i ? s - (2 * L - i) : s >= i ? s - i : s + i;
          c = sc(base, Math.max(1 - Math.abs(h - i), Math.exp(-3 * d / w)) ** (1 / 2.2));
          break;
        }
        default: c = base;
      }
    }
    if (fill) {
      if (i > full) c = rest;
      else if (i === full) c = blend(c, rest, 1 - frac);
    }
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

/* Paints one logical frame onto a ring element: logical pixel 0 at the top, then clockwise in the front view, as the firmware shows
 * the ring. With reverse, the pixels run anti-clockwise from the top. */
export function paintRing(el: HTMLElement, frame: RGB[], reverse: boolean): void {
  /* n: the pixel count; layout: the count and direction that the LED angles were set for. */
  const n = frame.length;
  const layout = `${n}${reverse ? 'r' : ''}`;
  paint(el, frame);
  if (el.dataset.n === layout) return;
  el.dataset.n = layout;
  el.style.setProperty('--n', String(n));
  /* Each LED turns from the top by its share of the lap; CSS turns clockwise for positive angles, so reverse uses negative angles. */
  for (let i = 0; i < n; i++) (el.children[i] as HTMLElement).style.setProperty('--a', `${((reverse ? -360 : 360) * i) / n}deg`);
}

/* The one media query for reduced motion of the whole UI. With it, previews show one still frame and scrolls jump. A preview also
 * reads it to pick a still position that shows the light on. */
export const RM = matchMedia('(prefers-reduced-motion: reduce)');
/* Functions that paint preview strips on each animation tick. */
const painters: ((tm: number) => void)[] = [];
/* Time of the last painted tick. */
let lastT = 0;
/* The requested animation frame, or 0 while the loop stops. */
let frameId = 0;

/* Paints all preview strips at about 30 frames per second. The loop runs only while a painter exists; the browser holds animation
 * frames while the tab is hidden, so a hidden tab paints nothing. */
function loop(ts: number): void {
  frameId = 0;
  if (!painters.length) return;
  if (ts - lastT > 33) {
    lastT = ts;
    /* tm: the time in seconds, or a still time with reduced motion. */
    const tm = RM.matches ? 1.2 : ts / 1000;
    painters.forEach(p => p(tm));
  }
  frameId = requestAnimationFrame(loop);
}

/* Registers a painter, starts the loop when it stopped, and returns a function that removes the painter again. The loop stops at its
 * next frame after the last painter goes. */
export function addPainter(fn: (tm: number) => void): () => void {
  painters.push(fn);
  if (!frameId) frameId = requestAnimationFrame(loop);
  return () => {
    /* i: the index of the painter. */
    const i = painters.indexOf(fn);
    if (i >= 0) painters.splice(i, 1);
  };
}

/* Returns true when an element is on screen in the layout. */
export const visible = (el: HTMLElement): boolean => el.offsetParent !== null;
