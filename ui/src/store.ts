// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* UI state for the whole page: browser preferences, the device documents, and the current screen. */
import { computed, effect, signal } from '@preact/signals';
import { FXS, STATUS_FXS, isPrinterSource, type DeviceSettings, type DeviceState, type Features, type Fx, type Info, type LightState, type LogEvent } from './api/types';
import { isHeaterCfg, isHeaterState, isLightCfg, isLightState, isPowerCfg, isPowerState, resolveCaps, resolveFamily } from './lib/capabilities';

/* Browser storage for UI preferences only: theme, selected state, language. Device settings live on the device. */
export const prefs = {
  /* Reads one stored value, or the default when absent or blocked. */
  get<T>(k: string, d: T): T {
    try {
      const v = localStorage.getItem('ps-' + k);
      return v === null ? d : (JSON.parse(v) as T);
    } catch {
      return d;
    }
  },
  /* Writes one value. Captive portals may block storage, which is fine. */
  set(k: string, v: unknown): void {
    try {
      localStorage.setItem('ps-' + k, JSON.stringify(v));
    } catch {
      /* storage blocked */
    }
  },
};

/* Settings document of either family from GET /api/settings, without credentials. The only owner of the raw settings. */
export const deviceCfg = signal<DeviceSettings | null>(null);
/* Latest state document of either family from the WebSocket or GET /api/state. The only owner of the raw state. */
export const deviceState = signal<DeviceState | null>(null);
/* The light settings view, or null when the document is not a light document. */
export const cfg = computed(() => (isLightCfg(deviceCfg.value) ? deviceCfg.value : null));
/* The light state view, or null when the document is not a light document. */
export const st = computed(() => (isLightState(deviceState.value) ? deviceState.value : null));
/* The power settings view, or null when the document is not a power document. */
export const powerCfg = computed(() => (isPowerCfg(deviceCfg.value) ? deviceCfg.value : null));
/* The power state view, or null when the document is not a power document. */
export const powerState = computed(() => (isPowerState(deviceState.value) ? deviceState.value : null));
/* The heater settings view, or null when the document is not a heater document. */
export const heaterCfg = computed(() => (isHeaterCfg(deviceCfg.value) ? deviceCfg.value : null));
/* The heater state view, or null when the document is not a heater document. */
export const heaterState = computed(() => (isHeaterState(deviceState.value) ? deviceState.value : null));
/* Firmware identity from GET /api/info. */
export const info = signal<Info | null>(null);
/* The resolved product family. It decides the routes and which screens mount. */
export const family = computed(() => resolveFamily(info.value?.features, !!info.value, deviceCfg.value, deviceState.value));
/* True when a power product reports the Panda Touch link capability. */
export const hasTouch = computed(() => family.value === 'power' && !!resolveCaps(info.value?.features)?.touch);
/* The capabilities of a Panda Status, used before /api/info arrives and for a firmware without the features field. */
const STATUS_FEATURES: Features = { audio: true, logo: false, ring: false, diagnostics: false };
/* The product capabilities from /api/info. */
export const features = computed((): Features => ({ ...STATUS_FEATURES, ...info.value?.features }));
/* The product name from /api/info, or "" before it arrives. */
export const productName = computed(() => info.value?.product ?? '');
/* The known effects of the main LEDs from /api/info in wire order, or the Panda Status set without a list. */
export const mainFxs = computed((): Fx[] => {
  /* l: the effect names that the device reports. */
  const l: readonly string[] = info.value?.effects ?? STATUS_FXS;
  return FXS.filter(k => l.includes(k));
});
/* The known effects of the logo light from /api/info in wire order, empty without a logo. */
export const logoFxs = computed((): Fx[] => {
  /* l: the effect names that the device reports. */
  const l: readonly string[] = info.value?.logo_effects ?? [];
  return FXS.filter(k => l.includes(k));
});
/* Event log copy: newest sequence number and the events, oldest first. */
export const log = signal<{ seq: number; ev: LogEvent[] }>({ seq: 0, ev: [] });
/* The events of the newest log message, or null when it replaced the whole log. */
export const logAdd = signal<{ n: number; add: LogEvent[] | null } | null>(null);
/* False while the device does not answer. */
export const reach = signal(true);
/* The time in ms of the last state document, or 0 before the first one. The offline notice shows its age. */
export const seenAt = signal(0);
/* True once settings and state have arrived. */
export const ready = signal(false);

/* The page that shows. "plights" is the Printer lights tab. "power" is the home of a power product. "heater" is the home of a heater
 * product and "printer" its Printer page. */
export type Screen = 'status' | 'lights' | 'plights' | 'ha' | 'device' | 'setup' | 'power' | 'heater' | 'printer';
/* The page that shows now. */
export const screen = signal<Screen>('status');
/* The setup step to show, set by navigation links and startup recovery. */
export const setupStep = signal(1);
/* The Device settings group heading id to open next, set by a link on another page before it navigates to #device; Device settings opens that group, scrolls to it, focuses its heading, and clears the value. */
export const devSection = signal<string | null>(null);
/* Requests a Device settings group for a plain primary click only, so a click that opens a new tab or window leaves no request behind in this tab. */
export function linkDevSection(e: MouseEvent, id: string): void {
  if (e.button === 0 && !e.metaKey && !e.ctrlKey && !e.shiftKey && !e.altKey) devSection.value = id;
}
/* Number of setup steps. The LED count and color order are firmware defaults, so setup does not ask for them. */
export const SETUP_STEPS = 4;

/* The chosen theme mode. */
export type Scheme = 'system' | 'light' | 'dark';
/* The theme mode stored in the browser, if it is a valid one. */
const savedScheme = prefs.get<string | null>('scheme', null);
/* The theme mode: system by default, override in browser storage. */
export const scheme = signal<Scheme>(savedScheme === 'light' || savedScheme === 'dark' ? savedScheme : 'system');
/* Media query for a dark system theme. */
const sysDark = matchMedia('(prefers-color-scheme: dark)');
/* The current system theme preference. */
export const sysDarkMode = signal(sysDark.matches);
/* Follow system theme changes even in web views that only support addListener. */
const onDark = (e: MediaQueryListEvent): void => { sysDarkMode.value = e.matches; };
if (typeof sysDark.addEventListener === 'function') sysDark.addEventListener('change', onDark);
else sysDark.addListener(onDark);
/* True when the page shows the dark theme. */
export const isDark = computed(() => (scheme.value === 'system' ? sysDarkMode.value : scheme.value === 'dark'));
/* Sets the theme mode. */
export function setScheme(v: Scheme): void {
  if (v === 'system') {
    try {
      localStorage.removeItem('ps-scheme');
    } catch {
      /* storage blocked */
    }
  } else prefs.set('scheme', v);
  scheme.value = v;
}
/* Switches to the opposite of the theme that shows now. */
export function toggleScheme(): void {
  /* d: the theme to switch to. */
  const d: Scheme = isDark.value ? 'light' : 'dark';
  setScheme((d === 'dark') === sysDark.matches ? 'system' : d);
}

/* True with a printer source (bambu or ha). The bar then always shows printer status (light.mode printer). */
export const connected = computed(() => !!cfg.value && isPrinterSource(cfg.value.source));
/* True with the DDP receiver source. The bar then shows received frames, and the custom color between streams. */
export const receiver = computed(() => cfg.value?.source === 'ddp');
/* True when the bar reacts to the microphone full time. Music mode exists only with source none. */
export const musicMode = computed(() => features.value.audio && cfg.value?.source === 'none' && cfg.value.light.mode === 'music');
/* True when printer mode plays music while the printer is idle with live data. It needs a printer source and idle_music on. */
export const idleMusic = computed(() => features.value.audio && connected.value && !!cfg.value?.light.idle_music);
/* True when the bar shows the custom color (the manual profile). It exists without a printer source: the default with none, and between streams with ddp. */
export const manualMode = computed(() => !!cfg.value && !connected.value && !musicMode.value);
/* True when a direct printer is bound. */
export const bound = computed(() => !!cfg.value && !!(cfg.value.printer.serial || cfg.value.printer.ip));
/* True when a printer is configured: the Bambu source with a bound serial, or the Home Assistant source. It shows the Printer lights tab and the Printer status choice. */
export const printerSet = computed(() => {
  /* c: the settings document. */
  const c = cfg.value;
  return !!c && (c.source === 'ha' || (c.source === 'bambu' && !!c.printer.serial));
});
/* True while this page uploads a firmware image, so Now showing can name the update. The state document has no OTA field. */
export const otaRun = signal(false);
/* Running device preview of the light state document: the shown state and the time it ends in wall milliseconds, or null. Each new
 * state document sets the end again from its seconds left. */
export const pv = computed((): { state: LightState; until: number } | null => {
  /* n: the preview of the state document, or null. */
  const n = st.value?.light.preview;
  return n ? { state: n.state, until: Date.now() + n.left_s * 1000 } : null;
});
/* Whole seconds until the device preview ends, or 0 without a preview. The effect below counts it down. */
export const pvLeft = signal(0);
/* Counts pvLeft down twice a second while a preview runs, from its absolute end, and stops with the preview. */
effect(() => {
  /* p: the running preview, or null. */
  const p = pv.value;
  if (!p) {
    pvLeft.value = 0;
    return undefined;
  }
  /* tick: sets the whole seconds left from the end time; id: the countdown timer. */
  const tick = (): void => {
    pvLeft.value = Math.max(0, Math.ceil((p.until - Date.now()) / 1000));
  };
  tick();
  const id = setInterval(tick, 500);
  return () => clearInterval(id);
});

/* Publishes the rendered height of an element as a root CSS custom property in px and keeps it current. Returns the cleanup.
 * style.css reads these properties for the scroll padding, so a focused control does not land under a sticky or fixed bar.
 * A hidden element measures 0. Without ResizeObserver the CSS fallback heights apply. */
export function trackHeight(el: Element, name: string): () => void {
  /* root: the inline style of the page root, which every rule inherits from. */
  const root = document.documentElement.style;
  if (typeof ResizeObserver === 'undefined') return () => undefined;
  /* ro: reports each change of the element box, also the change to 0 when it hides. */
  const ro = new ResizeObserver(() => root.setProperty(name, `${el.getBoundingClientRect().height}px`));
  ro.observe(el);
  return () => {
    ro.disconnect();
    root.removeProperty(name);
  };
}
