/* Types for the device API in docs/API.md, limited to the fields that the UI reads. */

/* Light profile names in lifecycle order. */
export const STATES = ['idle', 'preparing', 'heating', 'printing', 'paused', 'finished', 'error'] as const;
/* The printer state that one light profile belongs to. */
export type LightState = typeof STATES[number];
/* Effect names from API.md, in wire order, with the chase effects of the ring product at the end. */
export const FXS = ['static', 'breathing', 'strobe', 'wave', 'marquee', 'color_cycle', 'rainbow', 'temperature', 'thermometer', 'cylon', 'chase', 'twin_chase', 'rainbow_chase'] as const;
/* One light effect. */
export type Fx = typeof FXS[number];
/* The main-string effects of a device whose /api/info has no effects list: the Panda Status set, static to cylon. */
export const STATUS_FXS: readonly Fx[] = FXS.slice(0, FXS.indexOf('cylon') + 1);
/* The effects that draw a temperature bar from a heater reading and ignore the progress fill. */
export const TEMP_FXS: readonly Fx[] = ['temperature', 'thermometer'];
/* Music effect names from API.md, in wire order. */
export const MUSIC_FXS = ['pulse', 'level', 'beat', 'bloom', 'rings', 'flow', 'spark'] as const;
/* One music effect. */
export type MusicFx = typeof MUSIC_FXS[number];
/* Music palette names from API.md: the profile color, a hue step on each beat, or a drifting rainbow. */
export const MUSIC_PALS = ['fixed', 'beat', 'rainbow'] as const;
/* One music palette. */
export type MusicPalette = typeof MUSIC_PALS[number];
/* Light modes from API.md. */
export const MODES = ['printer', 'manual', 'music'] as const;
/* One light mode. */
export type LightMode = typeof MODES[number];
/* Microphone states from API.md: not capturing, capturing, or the codec did not start. It captures in music mode or with idle music on. */
export type MicState = 'off' | 'running' | 'failed';
/* LED channel orders from API.md. */
export const ORDERS = ['GRB', 'RGB', 'BRG', 'RBG', 'GBR', 'BGR'] as const;
/* One LED channel order. */
export type ColorOrder = typeof ORDERS[number];
/* Light data sources in picker order: two printer sources, the DDP receiver, and none. */
export const SOURCES = ['bambu', 'ha', 'ddp', 'none'] as const;
/* One light data source. */
export type Source = typeof SOURCES[number];
/* Returns true when the source connects a printer (bambu or ha). Only these show printer status. */
export const isPrinterSource = (s: Source | '' | undefined): boolean => s === 'bambu' || s === 'ha';
/* UDP port of the DDP receiver, from API.md. */
export const DDP_PORT = 4048;
/* Printer phases from API.md. */
export const PHASES = ['unknown', 'idle', 'preparing', 'printing', 'paused', 'finished', 'failed'] as const;
/* One printer phase. */
export type Phase = typeof PHASES[number];
/* Printer link states from API.md. */
export const LINKS = ['off', 'connecting', 'live', 'stale', 'offline', 'auth_failed', 'waiting'] as const;
/* One printer link state. */
export type Link = typeof LINKS[number];
/* Printer-data sharing roles from API.md: not sharing, listening, claiming, connected, or following another Panda device. */
export const RELAYS = ['off', 'listen', 'claim', 'direct', 'follow'] as const;
/* One sharing role. */
export type Relay = typeof RELAYS[number];
/* Settings groups whose changes the device reports. */
export const GROUPS = ['device', 'wifi', 'source', 'printer', 'ha', 'light'] as const;
/* One settings group name. */
export type Group = typeof GROUPS[number];
/* Signal bar counts. */
export type Signal = 1 | 2 | 3 | 4;

/* One light profile: effect, main color, brightness, speed, fan-driven speed, and the progress fill. */
export interface Profile {
  effect: Fx;
  color: string;
  brightness: number;
  /* The animation speed, 1 to 100. With speed_fan on, it is the slowest speed. */
  speed: number;
  /* True when the speed rises with the printer's part-cooling fan. */
  speed_fan: boolean;
  fill: boolean;
  rest: string;
}

/* The music profile: effect, palette, base color, brightness, release speed, and sensitivity. */
export interface MusicProfile {
  /* The music effect: pulse, level, beat, bloom, rings, flow, or spark. */
  effect: MusicFx;
  /* The base color source: fixed, beat, or rainbow. */
  palette: MusicPalette;
  /* The main color as #rrggbb, and the start hue of the beat and rainbow palettes. A dim glow of it stays without sound. */
  color: string;
  /* The profile brightness, 0 to 100. */
  brightness: number;
  /* The release speed, 1 to 100: how fast the light falls after a sound. */
  speed: number;
  /* The level scale after automatic gain, 1 to 100: 50 is x1. */
  sensitivity: number;
}

/* The light part of the settings document. */
export interface LightSettings {
  power: boolean;
  /* What the bar shows: printer with a printer source; My color (manual) or music with none; manual with ddp. */
  mode: LightMode;
  /* Printer mode with a printer source: true shows the music profile instead of the Idle light. Absent on a product without audio. */
  idle_music?: boolean;
  brightness: number;
  reverse: boolean;
  standby_min: number;
  finish_hold_min: number;
  led_count: number;
  color_order: ColorOrder;
  current_ma: number;
  manual: Profile;
  /* The music profile that music mode and idle music show. Absent on a product without audio. */
  music?: MusicProfile;
  /* The separate logo light. Present only on a product with a logo. */
  logo?: LogoSettings;
  states: Record<LightState, Profile>;
}

/* The logo light settings: its own power, effect, color, brightness, and speed. */
export interface LogoSettings {
  /* True when the logo is on. It does not follow the master power, standby, or the printer state. */
  power: boolean;
  /* The logo effect, one of the logo_effects in /api/info. */
  effect: Fx;
  /* The logo color as #rrggbb. */
  color: string;
  /* The logo brightness, 0 to 100 percent of full scale. */
  brightness: number;
  /* The logo animation speed, 1 to 100. */
  speed: number;
}

/* Settings document from GET /api/settings, without credentials. */
export interface Settings {
  version: number;
  device: { hostname: string; lang: 'en' | 'zh'; setup_done: boolean };
  wifi: {
    ssid: string; ap_mode: 'auto' | 'always' | 'off'; ap_ssid: string; ap_ip: string;
    password_set: boolean; ap_password_set: boolean;
  };
  source: Source;
  printer: {
    name: string; serial: string; ip: string; model: string; auto_address: boolean; access_code_set: boolean;
  };
  ha: { enabled: boolean; host: string; port: number; user: string; discovery: boolean; password_set: boolean };
  light: LightSettings;
}

/* The printer part of the state document. */
export interface PrinterState {
  source: Source;
  link: Link;
  phase: Phase;
  progress: number | null;
  remaining_min: number | null;
  layer: number | null;
  total_layers: number | null;
  nozzle: number | null;
  nozzle_target: number | null;
  bed: number | null;
  bed_target: number | null;
  /* The part-cooling fan in percent, 0 to 100, or null when unknown. Only the Bambu source reports it. */
  fan: number | null;
  stage: number;
  stage_text: string;
  error: boolean;
  warning: boolean;
  print_error: number;
  job: string;
  age_s: number | null;
  name: string;
  model: string;
  serial: string;
  ip: string;
  /* The sharing role: off, listen, claim, direct, or follow. */
  relay: Relay;
  /* The Panda device whose printer data this device shows, or "". */
  relay_ip: string;
  /* The smoothed Wi-Fi signal of the relay that this device follows, in dBm, or null when unknown. Absent on older firmware. */
  relay_rssi?: number | null;
  /* The smoothed Wi-Fi signal of this device, in dBm, or null when unknown. Absent on older firmware. */
  rssi_smooth?: number | null;
}

/* State document from GET /api/state and the WebSocket state message. */
export interface State {
  uptime_s: number;
  printer: PrinterState;
  light: {
    power: boolean;
    standby: boolean;
    state: LightState;
    finish_hold: boolean;
    preview: { state: LightState; left_s: number } | null;
    color_test: boolean;
    /* The microphone state: it captures with the power on in music mode, or in printer mode with idle music on and a printer source.
     * Absent on a product without audio. */
    mic?: MicState;
    /* True while a received DDP frame drives the bar. */
    stream: boolean;
    frame: string;
    /* The logo frame as hex rrggbb per logo pixel, pixel 0 on the left. Present only on a product with a logo. */
    logo_frame?: string;
  };
  wifi: {
    configured: boolean; connected: boolean; ssid: string; ip: string; rssi: number; since_s: number | null;
    error: string; ap_on: boolean; ap_ip: string; ap_ssid: string;
  };
  ha: { enabled: boolean; connected: boolean; error: string; base: string };
  setup_done: boolean;
  log_seq: number;
}

/* One app slot beside the running one. */
interface Slot {
  label: string;
  project: string;
  version: string;
  valid: boolean;
  is_stock: boolean;
}

/* The product capabilities from GET /api/info. */
export interface Features {
  /* True when the device has a microphone, so music mode and idle music exist. */
  audio: boolean;
  /* True when the device has a separate logo light. */
  logo: boolean;
  /* True when the main LEDs form a closed ring: logical pixel 0 at the top, clockwise in the front view, anti-clockwise with reverse. */
  ring: boolean;
  /* True when the diagnostics routes exist. */
  diagnostics: boolean;
}

/* Firmware identity and capabilities from GET /api/info. */
export interface Info {
  /* The product name, such as "Panda Status". */
  product: string;
  version: string;
  project: string;
  build: string;
  idf: string;
  mac: string;
  chip: string;
  running: string;
  inactive: Slot | null;
  /* The product capabilities. An older firmware without it is a Panda Status. */
  features?: Features;
  /* The main-string effect names in wire order. */
  effects?: Fx[];
  /* The logo effect names in wire order, empty without a logo. */
  logo_effects?: Fx[];
  /* The logo pixel count, 0 without a logo. */
  logo_count?: number;
}

/* One event log entry. */
export interface LogEvent {
  t: number;
  level: 'info' | 'warn' | 'error';
  msg: string;
}

/* GET /api/log answer. */
export interface LogDocument {
  seq: number;
  events: LogEvent[];
}

/* One Wi-Fi network from GET /api/wifi/scan. */
export interface WifiNet {
  ssid: string;
  rssi: number;
  secure: boolean;
}
/* GET /api/wifi/scan answer. */
export interface WifiScan {
  busy: boolean;
  networks: WifiNet[];
}
/* One printer from GET /api/printers. */
export interface FoundPrinter {
  serial: string;
  ip: string;
  model: string;
  name: string;
}
/* GET /api/printers answer. */
export interface PrinterScan {
  busy: boolean;
  printers: FoundPrinter[];
}
/* The answer of POST /api/settings. */
export interface SaveAnswer {
  ok: boolean;
  changed?: Group[];
}

/* GET /api/audio answer, limited to the fields that the music level meter reads. */
export interface AudioDoc {
  /* The capture stage: starting, i2c, i2s, codec, idle, running, or failed. */
  stage: string;
  /* The sound level after automatic gain and the noise gate, 0 to 255. */
  level: number;
  /* A counter that increments on each beat. */
  beat_seq: number;
}
