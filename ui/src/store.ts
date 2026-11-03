/* UI state for the whole page: browser preferences, the device documents, and the current screen. */
import { computed, signal } from '@preact/signals';
import type { Info, LogEvent, Settings, State } from './api/types';

/* Browser storage for UI preferences only: theme, Advanced, selected state, language. Device settings live on the device. */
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

/* Settings document from GET /api/settings, without credentials. */
export const cfg = signal<Settings | null>(null);
/* Latest state document from the WebSocket or GET /api/state. */
export const st = signal<State | null>(null);
/* Firmware identity from GET /api/info. */
export const info = signal<Info | null>(null);
/* Event log copy: newest sequence number and the events, oldest first. */
export const log = signal<{ seq: number; ev: LogEvent[] }>({ seq: 0, ev: [] });
/* The events of the newest log message, or null when it replaced the whole log. */
export const logAdd = signal<{ n: number; add: LogEvent[] | null } | null>(null);
/* False while the device does not answer. */
export const reach = signal(true);
/* True once settings and state have arrived. */
export const ready = signal(false);

/* The page that shows. */
export type Screen = 'status' | 'lights' | 'ha' | 'device' | 'setup';
/* The page that shows now. */
export const screen = signal<Screen>('status');
/* The setup step to show, set by navigation links and startup recovery. */
export const setupStep = signal(1);
/* Number of setup steps. The LED count and color order are firmware defaults, so setup does not ask for them. */
export const SETUP_STEPS = 4;

/* Advanced switch: on shows the [data-adv-only] blocks. */
export const adv = signal(prefs.get('adv', false));
/* Turns Advanced on or off and keeps the choice in the browser. */
export function setAdvanced(v: boolean): void {
  adv.value = v;
  prefs.set('adv', v);
}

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
sysDark.addEventListener('change', () => {
  sysDarkMode.value = sysDark.matches;
});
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

/* True when the bar reacts to the microphone. Music mode works with every printer source. */
export const musicMode = computed(() => !!cfg.value && cfg.value.light.mode === 'music');
/* True when printer mode plays music while the printer is idle or sends no data. It needs a printer source and idle_music on. */
export const idleMusic = computed(() => !!cfg.value && cfg.value.light.mode === 'printer' && cfg.value.source !== 'none' && !!cfg.value.light.idle_music);
/* True when the bar shows the manual light instead of printer states. Without a printer source, printer mode shows it too. */
export const manualMode = computed(() => !!cfg.value && !musicMode.value && (cfg.value.source === 'none' || cfg.value.light.mode === 'manual'));
/* True when a direct printer is bound. */
export const bound = computed(() => !!cfg.value && !!(cfg.value.printer.serial || cfg.value.printer.ip));
