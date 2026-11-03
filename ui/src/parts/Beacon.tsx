/* The Beacon: the drawn light bar from state.light.frame, its glow, the caption, and the pills under it. */
import type { JSX } from 'preact';
import { computed, signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { t } from '../i18n';
import { SETUP_STEPS, cfg, idleMusic, manualMode, musicMode, reach, screen, setupStep, st } from '../store';
import { cmd } from '../api/http';
import { loaderCircle } from '../icons';
import { paint, parseFrame, rgb, sc, type RGB } from '../lib/fx';
import { fxName } from '../lib/format';
import { Icon } from './Icon';
import { toast } from './Toast';
import { TEMP_FXS, type LightState } from '../api/types';

/* Running device preview: the shown state and the time it ends, or null. */
export const pv = signal<{ state: LightState; until: number } | null>(null);
/* Whole seconds until the preview ends. */
const pvLeft = signal(0);

/* Caption under the bar: the bold and the plain text, or null before the first documents arrive. */
const caption = computed((): { a: string; b: string } | null => {
  /* s, c: the state and settings documents; L: the light part of the state; a, b: the bold and the plain text. */
  const s = st.value, c = cfg.value;
  if (!s || !c) return null;
  const L = s.light;
  let a: string, b: string;
  if (screen.value === 'setup') {
    a = t('cap_setup');
    b = t('step_of', setupStep.value, SETUP_STEPS);
  } else if (L.color_test) {
    a = t('cap_test');
    b = t('cap_test_fx');
  } else if (!L.power) {
    a = t('cap_off');
    b = t('cap_off_fx');
  } else if (L.standby) {
    a = t('cap_standby');
    b = t('cap_standby_fx');
  } else if (L.preview) {
    a = t(`st_${L.preview.state}`);
    b = fxName(c.light.states[L.preview.state]?.effect ?? 'static');
  } else if (manualMode.value) {
    a = t('cap_manual');
    b = fxName(c.light.manual.effect);
  } else if (
    (musicMode.value && !(c.source !== 'none' && s.printer.link === 'live' && L.state === 'error')) ||
    (idleMusic.value && (s.printer.link !== 'live' || s.printer.phase === 'unknown' || L.state === 'idle'))
  ) {
    /* Music mode shows the music light unless a live printer error takes over. Idle music shows it for the idle and no-data lights, while light.state stays idle. */
    a = t('cap_music');
    b = t(`mfx_${c.light.music.effect}`);
  } else {
    /* p: the profile of the shown state. */
    const p = c.light.states[L.state];
    a = t(`st_${L.state}`);
    b = fxName(p?.effect ?? 'static') + (p?.fill && L.state === 'printing' && !TEMP_FXS.includes(p.effect) ? t('cap_fill') : '') + (L.finish_hold ? t('cap_hold') : '');
  }
  return { a, b };
});

/* Draws one frame of the device bar and sets the page glow to its average color. */
function drawBar(el: HTMLElement): void {
  /* s, c: the state and settings documents; f: the frame colors; a: their average; m: the brightest channel of the average. */
  const s = st.value, c = cfg.value;
  let f: RGB[] = parseFrame(s?.light.frame);
  if (!f.length) f = Array.from({ length: (c && c.light.led_count) || 25 }, () => [0, 0, 0] as RGB);
  /* Lit LEDs look bright in a room, so the drawing lifts dim values. */
  paint(el, f.map(col => {
    const mx = Math.max(...col);
    return mx ? sc(col, (76 + 0.7 * mx) / mx) : col;
  }));
  const a = [0, 1, 2].map(k => f.reduce((sum, col) => sum + col[k], 0) / f.length) as RGB;
  const m = Math.max(...a, 1);
  document.documentElement.style.setProperty('--glow', m < 6 ? 'transparent' : rgb(sc(a, Math.min(1, 255 / m))));
}

/* The drawn bar with its caption, the connection pill, and the preview pill. */
export function Beacon(): JSX.Element {
  /* ref: the drawn strip element; cap: the caption texts; p: the running preview. */
  const ref = useRef<HTMLDivElement>(null);
  const cap = caption.value;
  const p = pv.value;
  useEffect(() => {
    const el = ref.current;
    if (el) drawBar(el);
    const s = st.value;
    if (!s) return;
    /* n: the preview from the state, or null. */
    const n = s.light.preview;
    pv.value = n ? { state: n.state, until: Date.now() + n.left_s * 1000 } : null;
  }, [st.value]);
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
  return (
    <div class="beacon">
      <div class="housing" aria-hidden="true"><div class="strip" id="live" ref={ref} /></div>
      <div class="cap" aria-live="polite">
        <span class="vh">{t('cap_now')}</span>
        <b id="capState">{cap?.a}</b><span id="capFx">{cap?.b}</span>
        <span class="connpill" id="connPill" hidden={reach.value}>
          <Icon i={loaderCircle} spin />
          <span>{t('conn_lost')}</span>
        </span>
        <span class="pinpill" id="pinPill" hidden={!p || screen.value === 'setup'}>
          <span id="pinTxt">{p ? t('cap_preview', t(`st_${p.state}`), pvLeft.value) : ''}</span>
          <button type="button" id="pinStop" onClick={() => cmd('preview_stop').catch(e => toast((e as Error).message))}>
            {t('stop')}
          </button>
        </span>
      </div>
    </div>
  );
}
