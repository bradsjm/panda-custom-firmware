/* UI state for the whole page: browser preferences, the device documents, and the current screen. */
import { computed, signal } from '@preact/signals';
import { FXS, STATUS_FXS, isPrinterSource, type Features, type Fx, type Info, type LightState, type LogEvent, type Settings, type State } from './api/types';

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
/* True once settings and state have arrived. */
export const ready = signal(false);

/* The page that shows. "plights" is the Printer lights tab. */
export type Screen = 'status' | 'lights' | 'plights' | 'ha' | 'device' | 'setup';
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

/* True with a printer source (bambu or ha). The bar then always shows printer status (light.mode printer). */
export const connected = computed(() => !!cfg.value && isPrinterSource(cfg.value.source));
/* True with the DDP receiver source. The bar then shows received frames, and My color between streams. */
export const receiver = computed(() => cfg.value?.source === 'ddp');
/* True when the bar reacts to the microphone full time. Music mode exists only with source none. */
export const musicMode = computed(() => features.value.audio && cfg.value?.source === 'none' && cfg.value.light.mode === 'music');
/* True when printer mode plays music while the printer is idle with live data. It needs a printer source and idle_music on. */
export const idleMusic = computed(() => features.value.audio && connected.value && !!cfg.value?.light.idle_music);
/* True when the bar shows My color (the manual profile). It exists without a printer source: the default with none, and between streams with ddp. */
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
/* Running device preview: the shown state and the time it ends, or null. The Beacon sets it from the state document. */
export const pv = signal<{ state: LightState; until: number } | null>(null);
/* Whole seconds until the device preview ends. The Beacon counts it down. */
export const pvLeft = signal(0);
