// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Beacon: the sticky band of the drawn light bar with its caption and the pills under it, on the Lights, Customize printer
 * lights, and Setup pages (BAND), and the device drawing that the band and the Status console share (useLightDrawing).
 * When the device shows a settings profile, the drawing animates that profile locally at 30 fps with the preview engine.
 * It draws the device frame for streams, music, the color test, power off, standby, OTA, and the other non-profile lights.
 * A ring product draws the ring and its logo light beside the caption instead of the bar. The band also sets the page glow, also
 * while it hides, so the light dot of the header brand stays current on every page. */
import type { JSX, RefObject } from 'preact';
import { computed } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { isThemeFx, type LightState, type Profile, type Settings, type State } from '../api/types';
import { t } from '../i18n';
import { cfg, features, info, pv, reach, screen, st, trackHeight, type Screen } from '../store';
import { check, circleAlert, loaderCircle } from '../icons';
import { autoState } from '../lib/autoLight';
import { addPainter, effSpeed, fxFrame, lift, liveTemp, mkClock, NO_TEMP, paint, paintRing, parseFrame, rgb, RM, sc, visible, type RGB } from '../lib/fx';
import { nowShowing, type NowShowing } from '../lib/now';
import { Icon } from './Icon';
import { OverridePill } from './Override';

/* The pages that show the sticky band: the light is the subject of their edits. Status draws the device in its console instead, and
 * the other pages show no drawing. */
export const BAND: readonly Screen[] = ['lights', 'plights', 'setup'];

/* Caption under the bar: the bold and the plain text from Now showing, or "Setup wizard" in setup, or null before the first
 * documents arrive. The setup caption has no step number, because the step number shows above the setup title. */
const caption = computed((): { a: string; b: string } | null => {
  if (screen.value === 'setup' && st.value) return { a: t('cap_setup'), b: '' };
  /* n: what the bar shows now. */
  const n = nowShowing.value;
  return n ? { a: n.title, b: n.detail } : null;
});

/* Returns the profile that the Beacon animates locally with its printer state, or null when the device frame is the source. The custom
 * color has no state. */
function localProfile(n: NowShowing | null, s: State | null, c: Settings | null): { prof: Profile; state?: LightState } | null {
  if (!n || !s || !c) return null;
  if (n.kind === 'manual') return { prof: c.light.manual };
  /* state: the printer state whose light shows, or undefined for another light. */
  const state = n.kind === 'preview' ? s.light.preview?.state
    : n.kind === 'state' || n.kind === 'hold' ? s.light.state
      : n.kind === 'error' ? 'error' : undefined;
  return state ? { prof: c.light.states[state], state } : null;
}

/* Returns the glow strength for the master brightness: brightness / 100 with a 0.25 floor while the power is on, so the glow stays
 * visible at low brightness. With the power off it is 1, because the dark frame already clears the glow. The power comes from the
 * live state, because the power command changes it there seconds before the settings document follows. */
function glowK(s: State | null, c: Settings | null): number {
  /* on: the live power state, or the saved one before the first state message. */
  const on = s ? s.light.power : !!c?.light.power;
  return c && on ? Math.max(0.25, c.light.brightness / 100) : 1;
}

/* Sets the page glow and the header dot color from the average main color of a frame. The glow has strength alpha: the frame
 * excludes the master brightness, and the drawn LEDs stay lifted, so the glow alpha is what shows the master brightness. The dot
 * takes the opaque hue at full value, so a dim light keeps a readable color there, and a dark frame leaves the unlit lens. */
function setGlow(f: RGB[], alpha: number): void {
  /* a: the average color; m: the brightest channel of the average; g: the average at full value. */
  const a = [0, 1, 2].map(k => f.reduce((sum, col) => sum + col[k], 0) / f.length) as RGB;
  const m = Math.max(...a, 1);
  /* root: the inline style of the page root, which holds both colors. */
  const root = document.documentElement.style;
  const g = sc(a, Math.min(1, 255 / m));
  root.setProperty('--lit', Math.max(...a) < 1 ? 'transparent' : rgb(sc(a, 255 / m)));
  root.setProperty('--glow', m < 6 ? 'transparent' : alpha < 1 ? `rgb(${g[0]} ${g[1]} ${g[2]} / ${alpha.toFixed(2)})` : rgb(g));
}

/* Draws the logo light from the device logo frame, with dark pixels until the first logo frame arrives. */
function drawLogo(logoEl: HTMLElement | null, s: State | null): void {
  if (!logoEl) return;
  /* lf: the logo frame colors, or the logo pixel count in black. */
  let lf = parseFrame(s?.light.logo_frame);
  if (!lf.length) lf = Array.from({ length: info.value?.logo_count || 4 }, () => [0, 0, 0] as RGB);
  paint(logoEl, lift(lf));
}

/* Draws one frame of the device bar or ring and, with glow, sets the page glow from the average main color. */
function drawDevice(el: HTMLElement, s: State | null, c: Settings | null, ring: boolean, glow: boolean): void {
  /* f: the frame colors, or black LEDs before the first frame arrives. */
  let f = parseFrame(s?.light.frame);
  if (!f.length) f = Array.from({ length: (c && c.light.led_count) || (ring ? 12 : 25) }, () => [0, 0, 0] as RGB);
  if (ring) paintRing(el, lift(f), !!c?.light.reverse);
  else paint(el, lift(f));
  if (glow) setGlow(f, glowK(s, c));
}

/* Draws the device bar or ring into ref and the logo light into logoRef: the device frame, or the local animation of the shown
 * settings profile. With glow it also sets the page glow, at most four times per second during the local animation, also while
 * the drawing hides, so the header dot stays current. Returns true while the drawing animates a profile locally. */
export function useLightDrawing(ref: RefObject<HTMLDivElement | null>, logoRef: RefObject<HTMLDivElement | null>, glow: boolean): boolean {
  /* clock: the local animation speed clock, kept across renders; glowT: the wall time in milliseconds of the last local glow update. */
  const [clock] = useState(mkClock);
  const glowT = useRef(0);
  /* shown: the state light that the drawing showed last, and the animation time when it began. A light that already showed when the
   * page opened began before it, so its one-shot part does not play. */
  const shown = useRef({ key: '', at: -Infinity });
  /* ring, logo: the product draws a ring and a logo light; on: the drawing animates a profile locally. */
  const ring = features.value.ring;
  const logo = features.value.logo;
  const on = !!localProfile(nowShowing.value, st.value, cfg.value);
  useEffect(() => {
    /* el: the drawn main element; s, c: the state and settings documents of this update. */
    const el = ref.current;
    const s = st.value, c = cfg.value;
    if (el && !on) drawDevice(el, s, c, ring, glow);
    drawLogo(logoRef.current, s);
  }, [st.value, cfg.value, ring, logo, on, glow]);
  useEffect(() => {
    if (!on) return;
    /* off: unregisters the painter when the kind leaves the profile set or the component unmounts. */
    const off = addPainter(tm => {
      /* el: the drawn element; s, c: the documents read without subscribing; now: what the light shows; prof, state: the profile to
       * animate and its printer state; wall: the wall time in milliseconds; vis: the drawing shows; due: a glow update is due, at most four times per second to avoid style churn. */
      const el = ref.current;
      const s = st.peek(), c = cfg.peek();
      const now = nowShowing.peek();
      const local = localProfile(now, s, c);
      const wall = Date.now();
      if (!el || !s || !c || !local) return;
      const { prof, state } = local;
      /* key: the shown state light. A device preview of a state counts as another light than the state itself. */
      const key = `${now?.kind === 'preview'}-${state}`;
      if (key !== shown.current.key) shown.current = { key, at: shown.current.key && !RM.matches ? tm : -Infinity };
      const vis = visible(el);
      const due = glow && wall - glowT.current >= 250;
      if (!vis && !due) return;
      /* n: the LED count from the settings. */
      const n = c.light.led_count;
      /* pr: the printer snapshot; fan: the printer part-cooling percent with a live link, an approximation on a product
       * whose firmware uses its local fan input; pct: the print progress, or -1. */
      const pr = s.printer;
      const fan = pr.link === 'live' ? pr.fan : null;
      const pct = pr.link === 'live' && (state === 'printing' || state === 'paused') && pr.progress !== null ? pr.progress : -1;
      /* rev: the ring direction, unset on a bar; raw: the frame at full profile brightness, like the device frame that this replaces.
       * Without live temperatures a heater effect shows no sample, because the drawing stands for the device. */
      const rev = { reverse: !!c.light.reverse };
      const raw = fxFrame({ ...prof, brightness: 100 }, tm, n, pct, clock(tm, effSpeed(prof, fan), prof.effect), liveTemp(pr) ?? NO_TEMP,
        { state, ring: ring ? rev : undefined, age: tm - shown.current.at });
      if (vis) {
        /* f: the drawn colors with dim values lifted. The theme effects and dual_heat keep their dark unfilled part dark. */
        const f = isThemeFx(prof.effect) || prof.effect === 'dual_heat' ? raw : lift(raw);
        if (ring) paintRing(el, f, rev.reverse);
        else paint(el, f);
      }
      if (due) {
        glowT.current = wall;
        setGlow(raw, glowK(s, c));
      }
    });
    return off;
  }, [on, ring, glow]);
  return on;
}

/* The sticky band: the drawn bar with its caption, the connection pill, the save status pill, and the preview pill, shown on the
 * BAND pages, and the hidden announcements of the light, which speak on every page that announces them. */
export function Beacon(): JSX.Element {
  /* ref: the drawn strip or ring element; logoRef: the drawn logo element; rootRef: the sticky band, whose height sets the top scroll
   * padding. */
  const ref = useRef<HTMLDivElement>(null);
  const logoRef = useRef<HTMLDivElement>(null);
  const rootRef = useRef<HTMLDivElement>(null);
  /* pvSay: the one-shot preview announcement in the live caption; pvWas: the preview state of the last announcement, or "". */
  const [pvSay, setPvSay] = useState('');
  const pvWas = useRef('');
  /* stSay: the one-shot announcement of a new Now showing title, or ""; stWas: the title and kind of the last update, so only a
   * change is announced. */
  const [stSay, setStSay] = useState('');
  const stWas = useRef<{ title: string; kind: string }>({ title: '', kind: '' });
  /* cap: the caption texts; p: the preview that the light shows, not one behind a live error; sv: the state of the last at-once save; ring: true when the product draws a ring;
   * logo: true when it also draws a logo light; on: true when the band animates a profile locally; band: the band shows. */
  const cap = caption.value;
  const p = nowShowing.value?.kind === 'preview' ? pv.value : null;
  const sv = autoState.value;
  const ring = features.value.ring;
  const logo = features.value.logo;
  const on = useLightDrawing(ref, logoRef, true);
  const band = BAND.includes(screen.value);
  /* pvKey: the previewed state while the preview pill shows, or "". It changes only when a preview starts, stops, or switches state. */
  const pvKey: LightState | '' = p && screen.value !== 'setup' ? p.state : '';
  /* Publishes the band height as --beacon-h. The bar and the ring layouts remount the band, so the ring flag restarts it. */
  useEffect(() => (rootRef.current ? trackHeight(rootRef.current, '--beacon-h') : undefined), [ring]);
  /* Announces the preview start once and its end once. The countdown in the pill stays outside the live region. */
  useEffect(() => {
    /* until: the end of the running preview in wall milliseconds. */
    const until = pv.peek()?.until ?? 0;
    if (pvKey) setPvSay(t('pv_started', t(`st_${pvKey}`), Math.max(0, Math.ceil((until - Date.now()) / 1000))));
    else if (pvWas.current) setPvSay(t('pv_ended'));
    pvWas.current = pvKey;
  }, [pvKey]);
  /* nTitle, nKind: the Now showing title (a state name or another source) and its kind, which trigger the state announcement. */
  const nTitle = nowShowing.value?.title ?? '';
  const nKind = nowShowing.value?.kind ?? '';
  /* Announces a new Now showing title, without the effect, only on Status and Lights, where the light is the subject of the page.
   * The first title, a preview start or end (the preview announcement covers it, except when an error takes over), and changes on other pages stay silent. A silent
   * change clears the text, so the next announcement is new text even when it repeats an earlier title. */
  useEffect(() => {
    /* was: the title and kind of the last update; here: true on a page that announces the light. */
    const was = stWas.current;
    const here = screen.peek() === 'status' || screen.peek() === 'lights';
    if (nTitle && was.title && (nTitle !== was.title || (nKind === 'error' && was.kind === 'preview'))) {
      setStSay(here && nKind !== 'preview' && (was.kind !== 'preview' || nKind === 'error') ? `${t('cap_now')} ${nTitle}` : '');
    }
    stWas.current = { title: nTitle, kind: nKind };
  }, [nTitle, nKind]);
  /* capEl: the caption with its pills, shared by the bar and the ring layouts. The shown Now showing text sits outside the live part,
   * so a state change on another page is not announced; the hidden state announcement (stSay) speaks it on Status and Lights. The
   * live part holds the connection pill and the save status. The preview pill with its countdown and Stop sits outside it. */
  const capEl = (
    <div class="cap">
      <div class="capmain">
        <span class="vh">{t('cap_now')}</span>
        {/* The plain caption text. It is absent when empty, so the flex gap adds no space after the bold text. */}
        <b id="capState">{cap?.a}</b>{cap?.b ? <span id="capFx">{cap.b}</span> : null}
        <div class="caplive" aria-live="polite">
          <span class="connpill" id="connPill" hidden={reach.value}>
            <Icon i={loaderCircle} spin />
            <span>{t('conn_lost')}</span>
          </span>
          {/* The at-once save status of the Lights page: saving, saved, or not saved. */}
          <span class="savepill" id="savePill" data-state={sv} hidden={sv === 'idle' || screen.value === 'setup'}>
            <Icon i={sv === 'saving' ? loaderCircle : sv === 'failed' ? circleAlert : check} spin={sv === 'saving'} />
            <span>{t(sv === 'saving' ? 'saving' : sv === 'failed' ? 'auto_not_saved' : 'saved')}</span>
          </span>
        </div>
      </div>
      {p && screen.value !== 'setup' ? <OverridePill id="pin" /> : null}
    </div>
  );
  /* say: the one-shot preview and state announcements, outside the band, so they speak also while the band hides (on Status). */
  const say = <div class="vh" aria-live="polite"><span id="pinSay">{pvSay}</span><span id="stateSay">{stSay}</span></div>;
  /* The two layouts use their own keys, so a switch remounts the drawing instead of reusing LEDs that paint() added outside Preact.
   * data-local turns off the LED color transition while the local animation runs. The band hides outside the BAND pages; its drawing
   * keeps the page glow current there. */
  if (ring) {
    return (
      <>
        <div class="beacon" key="ring" ref={rootRef} hidden={!band}>
          <div class="ringrow">
            <div class="ringdev" aria-hidden="true">
              <div class="ringhouse"><div class="ring" id="live" ref={ref} data-local={on ? 'true' : undefined} /></div>
              {logo ? <div class="logohouse"><div class="strip biqu" id="liveLogo" ref={logoRef} /></div> : null}
            </div>
            {capEl}
          </div>
        </div>
        {say}
      </>
    );
  }
  return (
    <>
      <div class="beacon" key="bar" ref={rootRef} hidden={!band}>
        <div class="housing" aria-hidden="true"><div class="strip" id="live" ref={ref} data-local={on ? 'true' : undefined} /></div>
        {capEl}
      </div>
      {say}
    </>
  );
}
