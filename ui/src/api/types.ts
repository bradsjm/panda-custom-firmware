// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Types for the device API in docs/API.md, limited to the fields that the UI reads. */

/* Light profile names in lifecycle order. */
export const STATES = ['idle', 'preparing', 'heating', 'printing', 'paused', 'finished', 'error'] as const;
/* The printer state that one light profile belongs to. */
export type LightState = typeof STATES[number];
/* Effect names from API.md, in wire order: the chase effects are for the ring product, and the last three are for the logo only. */
export const FXS = ['static', 'breathing', 'strobe', 'wave', 'marquee', 'color_cycle', 'rainbow', 'temperature', 'thermometer', 'cylon', 'chase', 'twin_chase', 'rainbow_chase',
  'lagoon', 'sunset', 'arcade', 'prism', 'dual_heat', 'match_theme', 'sweep', 'reveal'] as const;
/* One light effect. */
export type Fx = typeof FXS[number];
/* The main-string effects of a device whose /api/info has no effects list: the Panda Status set, static to cylon. */
export const STATUS_FXS: readonly Fx[] = FXS.slice(0, FXS.indexOf('cylon') + 1);
/* The effects that draw heater readings and ignore the progress fill. */
export const TEMP_FXS: readonly Fx[] = ['temperature', 'thermometer', 'dual_heat'];
/* The theme effects. Each one has a fixed palette and its own look per printer state, so it ignores the profile colors. */
export const THEME_FXS = ['lagoon', 'sunset', 'arcade', 'prism'] as const;
/* One theme effect. */
export type ThemeFx = typeof THEME_FXS[number];
/* Returns true for a theme effect. */
export const isThemeFx = (fx: Fx): fx is ThemeFx => (THEME_FXS as readonly Fx[]).includes(fx);
/* Returns true for an effect with fixed colors that ignores the profile color and the rest color. */
export const fixedColors = (fx: Fx): boolean => isThemeFx(fx) || fx === 'dual_heat' || fx === 'match_theme';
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
/* One printer phase from API.md. */
export type Phase = 'unknown' | 'idle' | 'preparing' | 'printing' | 'paused' | 'finished' | 'failed';
/* One printer link state from API.md. */
export type Link = 'off' | 'connecting' | 'live' | 'stale' | 'offline' | 'auth_failed' | 'waiting';
/* One printer-data sharing role from API.md: not sharing, listening, claiming, connected, or following another Panda device. */
export type Relay = 'off' | 'listen' | 'claim' | 'direct' | 'follow';
/* Settings groups whose changes a light device reports. */
export const GROUPS = ['device', 'wifi', 'source', 'printer', 'ha', 'light'] as const;
/* Settings groups whose changes a heater device reports, in the order of its change groups (breath_ext.c). */
export const HGROUPS = ['device', 'wifi', 'source', 'printer', 'ha', 'heater'] as const;
/* One settings change-group name of any family. A power device reports device, wifi, ha, and power (the pwr member). */
export type Group = typeof GROUPS[number] | 'power' | typeof HGROUPS[number];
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
  /* What the bar shows: printer with a printer source; the custom color (manual) or music with none; manual with ddp. */
  mode: LightMode;
  /* Printer mode with a printer source: true shows the music profile instead of the Idle light. Absent on a product without audio. */
  idle_music?: boolean;
  brightness: number;
  reverse: boolean;
  standby_min: number;
  finish_hold_min: number;
  /* True holds the Finished light until the next print; finish_hold_min then has no effect. */
  finish_until_next: boolean;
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
  /* True when the logo is on. It does not follow the master power or standby. */
  power: boolean;
  /* The logo effect, one of the logo_effects in /api/info. */
  effect: Fx;
  /* The logo color as #rrggbb. match_theme ignores it. */
  color: string;
  /* The logo brightness, 0 to 100 percent of full scale. */
  brightness: number;
  /* The logo animation speed, 1 to 100. */
  speed: number;
}

/* The settings members that every product family shares. */
export interface CoreSettings {
  version: number;
  device: { hostname: string; lang: 'en' | 'zh'; setup_done: boolean };
  wifi: {
    ssid: string; ap_mode: 'auto' | 'always' | 'off'; ap_ssid: string; ap_ip: string;
    password_set: boolean; ap_password_set: boolean;
  };
  ha: { enabled: boolean; host: string; port: number; user: string; discovery: boolean; password_set: boolean };
}

/* Settings document of a light product from GET /api/settings, without credentials. */
export interface Settings extends CoreSettings {
  source: Source;
  printer: {
    name: string; serial: string; ip: string; model: string; auto_address: boolean; access_code_set: boolean;
  };
  light: LightSettings;
}

/* The protection settings of a power product. A null limit is off. */
export interface ProtectSettings {
  limit_w: number | null;
  limit_s: number;
  sustained_w: number | null;
  sustained_min: number;
  meter_fail_off: boolean;
}

/* The pwr section of a power settings document (products/pwr/API.md). */
export interface PwrSettings {
  relay_boot: 'off' | 'on' | 'last';
  usb1_follow: boolean;
  auto_off: boolean;
  /* Countdown duration in seconds, 0..4294967295. An explicit write also sets the stored time left. */
  countdown_s: number;
  protect: ProtectSettings;
}

/* Settings document of a power product from GET /api/settings, without credentials. */
export interface PowerSettings extends CoreSettings {
  pwr: PwrSettings;
}

/* One material class code of a heater product (products/breath/API.md, "Frozen enum strings"). */
export type MatCls = 'pla' | 'petg' | 'tpu' | 'abs' | 'asa' | 'pc' | 'pa' | 'other';
/* The heater member of a heater settings document (products/breath/API.md, "Native settings member"). */
export interface HeaterCfg {
  target_c: number;
  filter_trig_c: number;
  heat_trig_c: number;
  dry: { preset: 'pla' | 'petg' | 'custom'; custom_c: number; custom_h: number };
  classes: Record<MatCls, { heat: boolean; target_c: number }>;
  purge_s: number;
  filter_life_h: number;
  off_chamber_c: number;
  off_element_c: number;
}

/* Settings document of a heater product from GET /api/settings, without credentials: the core members, the printer section, and
 * the heater member. */
export interface HeaterSettings extends CoreSettings {
  source: 'bambu' | 'none';
  printer: Settings['printer'];
  heater: HeaterCfg;
}

/* The settings document of any family. */
export type DeviceSettings = Settings | PowerSettings | HeaterSettings;

/* Makes every member of a settings document optional at every depth, for a settings patch. Arrays and values stay whole. */
type Patch<T> = { [K in keyof T]?: T[K] extends readonly unknown[] | string | number | boolean | null ? T[K] : Patch<T[K]> };
/* The write-only secrets of a settings patch. GET /api/settings reports each of them only as a *_set flag. */
interface Secrets {
  wifi: { password: string; ap_password: string };
  ha: { password: string };
  printer: { access_code: string };
}
/* A partial settings document of one family for POST /api/settings, with the write-only secrets. A heater patch may also put the
 * source inside the printer section, the disconnect form of pd_printer_settings_patch_nested. */
export type SettingsPatch = Patch<Settings & Secrets> | Patch<PowerSettings & Omit<Secrets, 'printer'>>
  | Patch<HeaterSettings & Secrets & { printer: { source: HeaterSettings['source'] } }>;

/* The printer members that the light and heater state documents share (docs/API.md, products/breath/API.md). */
export interface PrinterCore {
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
  /* The Bambu stage code, or null when it is unknown. */
  stage: number | null;
  stage_text: string;
  error: boolean;
  warning: boolean;
  /* The HMS code of the live warning, such as 0C00-0100-0003-0001, or null without one. Only a light build reports it. */
  warning_code?: string | null;
  print_error: number;
  job: string;
  age_s: number | null;
  /* The seconds that a requested full report still waits, 0 when none waits. Absent on older firmware. */
  full_wait_s?: number;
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

/* The printer part of a light state document: the shared members and the source, which can be any light source. */
export interface PrinterState extends PrinterCore {
  source: Source;
}

/* The state members that every product family shares. */
export interface CoreState {
  uptime_s: number;
  wifi: {
    configured: boolean; connected: boolean; ssid: string; ip: string; rssi: number; since_s: number | null;
    error: string; ap_on: boolean; ap_ip: string; ap_ssid: string;
  };
  ha: { enabled: boolean; connected: boolean; error: string; base: string };
  setup_done: boolean;
  log_seq: number;
  /* A number that changes with every committed settings change and starts again at 0 after a restart, so the page reloads the
   * settings when it differs from the last one seen. Absent on older firmware. */
  cfg_seq?: number;
}

/* State document of a light product from GET /api/state and the WebSocket state message. */
export interface State extends CoreState {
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
}

/* A latched protection trip. A P4 record that cannot be read and a P7 trip have a null value. */
export interface Trip {
  check: string;
  value: number | null;
  unit: string;
  uptime_s: number | null;
}

/* One auto power-off limit that the Touch sent with cmd 3: c is the limit in whole degrees C (0 to 127), on is the Touch switch of that limit. */
export interface TouchLimit {
  c: number;
  on: boolean;
}

/* The status LED state of a power product, highest priority first in the firmware: trip, alert, ota, bind, hotspot, link_error,
 * relay_on, off (products/pwr/API.md, power.indicator). */
export type PwrIndicator = 'off' | 'relay_on' | 'link_error' | 'hotspot' | 'bind' | 'ota' | 'alert' | 'trip';

/* The power member of a power state document (products/pwr/API.md). Null values are unavailable, never zero. */
export interface PowerSnap {
  relay: boolean;
  usb1: boolean;
  usb1_follow: boolean;
  /* The stored auto power-off gate. The countdown decreases only while it is true. */
  auto_off: boolean;
  /* The presentation word of the raw control: idle for 0, running for 1, paused for 2 or 3. */
  countdown: 'idle' | 'running' | 'paused';
  /* The raw stock countdown control: 0 stop, 1 run, 2 pause, 3 pause by the web interface. */
  countdown_ctl: 0 | 1 | 2 | 3;
  /* True while the countdown decreases: owner ready, auto power-off on, control 1, and no firmware update. */
  countdown_ticking: boolean;
  /* Stored seconds left, including while idle, or null when the owner state is unavailable. */
  countdown_left_s: number | null;
  meter: {
    valid: boolean; age_s: number | null; voltage_v: number | null; current_a: number | null;
    power_w: number | null; energy_kwh: number | null; frequency_hz: number | null;
  };
  /* The Panda Touch link. state, last_rx_s, channel_conflict, and error describe ESP-NOW. reachable is true while ESP-NOW is linked
   * or the last HTTP contact (POST /cmd or GET /get_power) is under 180 s old; http_last_s is the age of that contact, null before
   * the first one since boot. */
  touch: {
    state: 'disabled' | 'binding' | 'hello' | 'linked' | 'lost'; peer: string | null; last_rx_s: number | null;
    channel: number | null; wifi_channel: number | null; channel_conflict: boolean; persist_ok: boolean; error: string;
    reachable: boolean; http_last_s: number | null;
  };
  /* The read-only auto power-off limits of the Touch. Each is null until the Touch sends it with cmd 3 after a restart. */
  touch_limits: { bed: TouchLimit | null; nozzle: TouchLimit | null };
  protect: {
    lockout: boolean; trip: Trip | null; alerts: string[]; persist_ok: boolean;
    profile: { peak_w: number | null; above_limit_s: number; above_sustained_min: number; avg_1m_w: number | null };
  };
  relay_persist_ok: boolean;
  /* The status LED state, which the header dot mirrors. The web state document carries it; the Home Assistant state does not. A
   * firmware before this member omits it, for example an older image that Boot previous firmware starts under an open page. */
  indicator?: PwrIndicator;
}

/* State document of a power product from GET /api/state and the WebSocket state message. */
export interface PowerState extends CoreState {
  power: PowerSnap;
}

/* One temperature channel of a heater product: calibrated and raw °C, validity, age, and the sensor fault. */
export interface HeaterTemp {
  c: number | null;
  raw_c: number | null;
  valid: boolean;
  age_ms: number | null;
  fault: 'open' | 'short' | 'adc' | 'bound' | null;
}
/* One second of graph history: sequence, chamber, element, and target °C or null, and the output bits (1 heater, 2 blower). */
export interface HeaterPoint {
  s: number;
  c: number | null;
  e: number | null;
  t: number | null;
  f: number;
}
/* One panel LED value. */
export type LedVal = 'off' | 'on' | 'blink1' | 'blink2';
/* The operating state of a heater product (products/breath/API.md, "Frozen enum strings"). */
export type HeaterOp = 'off' | 'auto_wait' | 'filter' | 'heating' | 'hold' | 'purge' | 'cooldown' | 'fault' | 'update';
/* The reason of the operating state (products/breath/API.md, "Frozen enum strings"). */
export type HeaterReason = 'none' | 'user' | 'no_printer' | 'link' | 'reconnect' | 'idle' | 'bed_low' | 'rearm' | 'below_heat'
  | 'material_off' | 'material_unknown' | 'old_relay' | 'unconfirmed' | 'job_lock' | 'target_zero' | 'rising' | 'pause' | 'stale'
  | 'error' | 'dry_ready' | 'dry_done' | 'purge' | 'cooldown' | 'update';
/* The condition that blocks heating (products/breath/API.md, "Frozen enum strings"). */
export type HeaterInhibit = 'not_ready' | 'sensor' | 'strap' | 'timer' | 'link' | 'stale' | 'reconnect' | 'pause' | 'error' | 'rearm'
  | 'dry_done' | 'update' | 'material_off' | 'material_unknown' | 'old_relay' | 'unconfirmed' | 'job_lock' | 'target_zero'
  | 'no_printer';
/* A latched heater fault (products/breath/API.md, "Frozen enum strings"). */
export type HeaterFault = 'sensor_open' | 'sensor_short' | 'sensor_adc' | 'stale' | 'lease' | 'driver' | 'owner';
/* The heater member of a heater state document (products/breath/API.md, "Native state document"). */
export interface HeaterSnap {
  mode: 'auto' | 'on' | 'dry' | 'off';
  selected: 'auto' | 'on' | 'dry';
  enabled: boolean;
  op: HeaterOp;
  reason: HeaterReason;
  inhibit: HeaterInhibit | null;
  target: { eff_c: number | null; src: 'shared' | 'class' | 'dry' | 'none'; shared_c: number | null; class_c: number | null };
  chamber: HeaterTemp;
  element: HeaterTemp;
  /** Physical element thermistor pin, or null if calibration could not be read. */
  element_gpio: 0 | 1 | null;
  heater_on: boolean;
  blower_on: boolean;
  dry: { preset: 'pla' | 'petg' | 'custom'; target_c: number; hours: number; running: boolean; left_s: number | null; total_s: number | null };
  purge_left_s: number | null;
  /* Whole seconds left of the fixed 60 s filter fan run after the heater stops, or null when no cooldown runs. */
  cool_left_s: number | null;
  material: { name: string; cls: MatCls; heat: boolean; cls_target_c: number; job: MatCls[]; job_lock: boolean; meta: string };
  filter: { used_h: number | null; left_h: number | null; life_h: number; due: boolean; persist_ok: boolean };
  fault: { code: HeaterFault | null; seq: number | null };
  leds: { auto: LedVal; on: LedVal; dry: LedVal; power: LedVal };
  boot_id: number;
  seq: number;
  point: HeaterPoint | null;
}
/* The validity of one heater-critical printer field. */
export interface FieldState {
  state: 'fresh' | 'stale' | 'missing' | 'unconfirmed';
  age_s: number | null;
}
/* The printer member of a heater state document: the shared printer members, the heater source, and the heater additions. */
export interface HeaterPrinter extends PrinterCore {
  source: HeaterSettings['source'];
  tray: { kind: 'ams' | 'ext' | 'none'; ams: number | null; slot: number | null };
  material: string;
  chamber: number | null;
  relay_rev: number | null;
  fields: { phase: FieldState; bed: FieldState; tray: FieldState; material: FieldState };
}
/* State document of a heater product from GET /api/state and the WebSocket state message. */
export interface HeaterState extends CoreState {
  heater: HeaterSnap;
  printer: HeaterPrinter;
}
/* GET /api/heater/history answer. */
export interface HeaterHistory {
  boot_id: number;
  interval_s: number;
  next: number;
  lost: boolean;
  points: HeaterPoint[];
}
/* One fault record of GET /api/heater/faults. */
export interface FaultEntry {
  seq: number;
  code: HeaterFault;
  boot: number;
  up_s: number;
  mode: HeaterSnap['mode'];
  target_c: number | null;
  ch_c: number | null;
  el_c: number | null;
  ch_ok: boolean;
  el_ok: boolean;
  heat: boolean;
  air: boolean;
}
/* GET /api/heater/faults answer. */
export interface FaultHistory {
  boot_id: number;
  faults: FaultEntry[];
}

/* GET /api/power/history answer of a power product: the active power of the last 60 s, one entry per second (products/pwr/API.md). */
export interface PowerHistory {
  /* The seconds between two entries. Always 1. */
  interval_s: number;
  /* The active power in watts with 0.1 W resolution, or null for a second without a fresh valid reading. 0 to 60 entries,
   * oldest first; the last entry is the newest second. Empty right after boot. */
  power_w: (number | null)[];
}

/* The state document of any family. */
export type DeviceState = State | PowerState | HeaterState;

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
  /* The light family flag. Absent on older light firmware. */
  light?: boolean;
  /* The power family flag. */
  power?: boolean;
  /* True when the Panda Touch link exists. It does not change with the link state. */
  touch?: boolean;
  /* The heater family flag. */
  heater?: boolean;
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

/* The answer of POST /api/command. pending: the command started and continues; a later state shows the result. */
export interface CommandAnswer {
  ok: boolean;
  pending?: boolean;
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
