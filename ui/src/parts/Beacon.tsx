// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Beacon: the drawn light bar from state.light.frame, its glow, the caption, and the pills under it.
 * When the device shows a settings profile, the Beacon animates that profile locally at 30 fps with the preview engine.
 * It draws the device frame for streams, music, the color test, power off, standby, OTA, and the other non-profile lights.
 * A ring product draws the ring and its logo light beside the caption instead of the bar. */
import type { JSX } from 'preact';
import { computed } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import type { LightState, Profile, Settings, State } from '../api/types';
import { t } from '../i18n';
import { cfg, features, info, pv, pvLeft, reach, screen, st, trackHeight } from '../store';
import { cmd } from '../api/http';
import { check, circleAlert, loaderCircle } from '../icons';
import { autoState } from '../lib/autoLight';
import { addPainter, effSpeed, fxFrame, lift, liveTemp, mkClock, paint, paintRing, parseFrame, rgb, sc, visible, type RGB } from '../lib/fx';
import { nowShowing, type NowShowing } from '../lib/now';
import { Icon } from './Icon';
import { toast } from './Toast';

/* Caption under the bar: the bold and the plain text from Now showing, or "Setup wizard" in setup, or null before the first
 * documents arrive. The setup caption has no step number, because the step number shows above the setup title. */
const caption = computed((): { a: string; b: string } | null => {
  if (screen.value === 'setup' && st.value) return { a: t('cap_setup'), b: '' };
  /* n: what the bar shows now. */
  const n = nowShowing.value;
  return n ? { a: n.title, b: n.detail } : null;
});

/* Returns the profile that the Beacon animates locally, or null when the device frame is the source. */
function localProfile(n: NowShowing | null, s: State | null, c: Settings | null): Profile | null {
  if (!n || !s || !c) return null;
  switch (n.kind) {
    case 'preview': return s.light.preview ? c.light.states[s.light.preview.state] : null;
    case 'state':
    case 'hold':
    case 'error': return c.light.states[s.light.state];
    case 'manual': return c.light.manual;
    default: return null;
  }
}

/* Returns the glow strength for the master brightness: brightness / 100 with a 0.25 floor while the power is on, so the glow stays
 * visible at low brightness. With the power off it is 1, because the dark frame already clears the glow. The power comes from the
 * live state, because the power command changes it there seconds before the settings document follows. */
function glowK(s: State | null, c: Settings | null): number {
  /* on: the live power state, or the saved one before the first state message. */
  const on = s ? s.light.power : !!c?.light.power;
  return c && on ? Math.max(0.25, c.light.brightness / 100) : 1;
}

/* Sets the page glow from the average main color of a frame, at strength alpha. The frame excludes the master
 * brightness, and the drawn LEDs stay lifted, so the glow alpha is what shows the master brightness. */
function setGlow(f: RGB[], alpha: number): void {
  /* a: the average color; m: the brightest channel of the average; g: the average at full value. */
  const a = [0, 1, 2].map(k => f.reduce((sum, col) => sum + col[k], 0) / f.length) as RGB;
  const m = Math.max(...a, 1);
  const g = sc(a, Math.min(1, 255 / m));
  document.documentElement.style.setProperty('--glow', m < 6 ? 'transparent' : alpha < 1 ? `rgb(${g[0]} ${g[1]} ${g[2]} / ${alpha.toFixed(2)})` : rgb(g));
}

/* Draws the logo light from the device logo frame, with dark pixels until the first logo frame arrives. */
function drawLogo(logoEl: HTMLElement | null, s: State | null): void {
  if (!logoEl) return;
  /* lf: the logo frame colors, or the logo pixel count in black. */
  let lf = parseFrame(s?.light.logo_frame);
  if (!lf.length) lf = Array.from({ length: info.value?.logo_count || 4 }, () => [0, 0, 0] as RGB);
  paint(logoEl, lift(lf));
}

/* Draws one frame of the device bar or ring and sets the page glow from the average main color. */
function drawDevice(el: HTMLElement, s: State | null, c: Settings | null, ring: boolean): void {
  /* f: the frame colors, or black LEDs before the first frame arrives. */
  let f = parseFrame(s?.light.frame);
  if (!f.length) f = Array.from({ length: (c && c.light.led_count) || (ring ? 12 : 25) }, () => [0, 0, 0] as RGB);
  if (ring) paintRing(el, lift(f), !!c?.light.reverse);
  else paint(el, lift(f));
  setGlow(f, glowK(s, c));
}

/* The drawn bar with its caption, the connection pill, the save status pill, and the preview pill. */
export function Beacon(): JSX.Element {
  /* ref: the drawn strip or ring element; logoRef: the drawn logo element; clock: the local animation speed clock, kept across renders;
   * glowT: the wall time in milliseconds of the last local glow update; rootRef: the sticky band, whose height sets the top scroll padding. */
  const ref = useRef<HTMLDivElement>(null);
  const logoRef = useRef<HTMLDivElement>(null);
  const [clock] = useState(mkClock);
  const glowT = useRef(0);
  const rootRef = useRef<HTMLDivElement>(null);
  /* pvSay: the one-shot preview announcement in the live caption; pvWas: the preview state of the last announcement, or "". */
  const [pvSay, setPvSay] = useState('');
  const pvWas = useRef('');
  /* stSay: the one-shot announcement of a new Now showing title, or ""; stWas: the title and kind of the last update, so only a
   * change is announced. */
  const [stSay, setStSay] = useState('');
  const stWas = useRef<{ title: string; kind: string }>({ title: '', kind: '' });
  /* cap: the caption texts; p: the running preview; sv: the state of the last at-once save; ring: true when the product draws a ring;
   * logo: true when it also draws a logo light; on: true when the Beacon animates a profile locally. */
  const cap = caption.value;
  const p = pv.value;
  const sv = autoState.value;
  const ring = features.value.ring;
  const logo = features.value.logo;
  const on = !!localProfile(nowShowing.value, st.value, cfg.value);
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
   * The first title, a preview start or end (the preview announcement covers it), and changes on other pages stay silent. A silent
   * change clears the text, so the next announcement is new text even when it repeats an earlier title. */
  useEffect(() => {
    /* was: the title and kind of the last update; here: true on a page that announces the light. */
    const was = stWas.current;
    const here = screen.peek() === 'status' || screen.peek() === 'lights';
    if (nTitle && was.title && nTitle !== was.title) {
      setStSay(here && nKind !== 'preview' && was.kind !== 'preview' ? `${t('cap_now')} ${nTitle}` : '');
    }
    stWas.current = { title: nTitle, kind: nKind };
  }, [nTitle, nKind]);
  useEffect(() => {
    /* el: the drawn main element; s, c: the state and settings documents of this update. */
    const el = ref.current;
    const s = st.value, c = cfg.value;
    if (el && !on) drawDevice(el, s, c, ring);
    drawLogo(logoRef.current, s);
    if (!s) return;
    /* n: the preview from the state, or null. */
    const n = s.light.preview;
    pv.value = n ? { state: n.state, until: Date.now() + n.left_s * 1000 } : null;
  }, [st.value, cfg.value, ring, logo, on]);
  useEffect(() => {
    if (!on) return;
    /* off: unregisters the painter when the kind leaves the profile set or the component unmounts. */
    const off = addPainter(tm => {
      /* el: the drawn element; s, c: the documents read without subscribing; prof: the profile to animate. */
      const el = ref.current;
      const s = st.peek(), c = cfg.peek();
      const prof = localProfile(nowShowing.peek(), s, c);
      if (!el || !s || !c || !prof || !visible(el)) return;
      /* n: the LED count from the settings. */
      const n = c.light.led_count;
      /* pr: the printer snapshot; fan: the printer part-cooling percent with a live link, an approximation on a product
       * whose firmware uses its local fan input; pct: the print progress, or -1. */
      const pr = s.printer;
      const fan = pr.link === 'live' ? pr.fan : null;
      const pct = s.light.state === 'printing' && pr.progress !== null ? pr.progress : -1;
      /* raw: the frame at full profile brightness, like the device frame that this replaces; f: the drawn colors with dim values lifted. */
      const raw = fxFrame({ ...prof, brightness: 100 }, tm, n, pct, clock(tm, effSpeed(prof, fan), prof.effect), liveTemp(pr));
      const f = lift(raw);
      if (ring) paintRing(el, f, !!c.light.reverse);
      else paint(el, f);
      /* wall: the wall time in milliseconds. The glow averages the color at most four times per second to avoid style churn. */
      const wall = Date.now();
      if (wall - glowT.current >= 250) {
        glowT.current = wall;
        setGlow(raw, glowK(s, c));
      }
    });
    return off;
  }, [on, ring]);
  useEffect(() => {
    if (!p) {
      pvLeft.value = 0;
      return;
    }
    /* tick: the whole seconds left, recomputed from the absolute deadline. */
    const tick = (): void => {
      pvLeft.value = Math.max(0, Math.ceil((p.until - Date.now()) / 1000));
    };
    tick();
    const id = setInterval(tick, 500);
    return () => clearInterval(id);
  }, [p]);
  /* capEl: the caption with its pills, shared by the bar and the ring layouts. The shown Now showing text sits outside the live part,
   * so a state change on another page is not announced; the hidden state announcement (stSay) speaks it on Status and Lights. The
   * live part holds the connection pill, the save status, and the one-shot preview and state announcements. The preview pill with
   * its countdown and Stop sits outside it. */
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
          <span class="vh" id="pinSay">{pvSay}</span>
          <span class="vh" id="stateSay">{stSay}</span>
        </div>
      </div>
      <span class="pinpill" id="pinPill" hidden={!p || screen.value === 'setup'}>
        <span id="pinTxt">{p ? t('cap_preview', t(`st_${p.state}`), pvLeft.value) : ''}</span>
        <button type="button" id="pinStop" onClick={() => cmd('preview_stop').catch(e => toast((e as Error).message))}>
          {t('stop')}
        </button>
      </span>
    </div>
  );
  /* The two layouts use their own keys, so a switch remounts the drawing instead of reusing LEDs that paint() added outside Preact.
   * data-local turns off the LED color transition while the local animation runs. */
  if (ring) {
    return (
      <div class="beacon" key="ring" ref={rootRef}>
        <div class="ringrow">
          <div class="ringdev" aria-hidden="true">
            <div class="ringhouse"><div class="ring" id="live" ref={ref} data-local={on ? 'true' : undefined} /></div>
            {logo ? <div class="logohouse"><div class="strip" id="liveLogo" ref={logoRef} /></div> : null}
          </div>
          {capEl}
        </div>
      </div>
    );
  }
  return (
    <div class="beacon" key="bar" ref={rootRef}>
      <div class="housing" aria-hidden="true"><div class="strip" id="live" ref={ref} data-local={on ? 'true' : undefined} /></div>
      {capEl}
    </div>
  );
}
