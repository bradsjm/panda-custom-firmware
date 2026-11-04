/* The Beacon: the drawn light bar from state.light.frame, its glow, the caption, and the pills under it.
 * A ring product draws the ring and its logo light beside the caption instead of the bar. */
import type { JSX } from 'preact';
import { computed } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { t } from '../i18n';
import { SETUP_STEPS, cfg, features, info, pv, pvLeft, reach, screen, setupStep, st } from '../store';
import { cmd } from '../api/http';
import { check, circleAlert, loaderCircle } from '../icons';
import { autoState } from '../lib/autoLight';
import { lift, paint, paintRing, parseFrame, rgb, sc, type RGB } from '../lib/fx';
import { nowShowing } from '../lib/now';
import { Icon } from './Icon';
import { toast } from './Toast';

/* Caption under the bar: the bold and the plain text from Now showing, or the setup step, or null before the first documents arrive. */
const caption = computed((): { a: string; b: string } | null => {
  if (screen.value === 'setup' && st.value) return { a: t('cap_setup'), b: t('step_of', setupStep.value, SETUP_STEPS) };
  /* n: what the bar shows now. */
  const n = nowShowing.value;
  return n ? { a: n.title, b: n.detail } : null;
});

/* Draws one frame of the device bar, or of the ring and the logo, and sets the page glow to the average main color. */
function drawBar(el: HTMLElement, logoEl: HTMLElement | null): void {
  /* s, c: the state and settings documents; f: the frame colors; a: their average; m: the brightest channel of the average. */
  const s = st.value, c = cfg.value;
  let f: RGB[] = parseFrame(s?.light.frame);
  if (!f.length) f = Array.from({ length: (c && c.light.led_count) || (features.value.ring ? 12 : 25) }, () => [0, 0, 0] as RGB);
  if (features.value.ring) paintRing(el, lift(f), !!c?.light.reverse);
  else paint(el, lift(f));
  if (logoEl) {
    /* lf: the logo frame, dark pixels until the first logo frame arrives. */
    let lf = parseFrame(s?.light.logo_frame);
    if (!lf.length) lf = Array.from({ length: info.value?.logo_count || 4 }, () => [0, 0, 0] as RGB);
    paint(logoEl, lift(lf));
  }
  const a = [0, 1, 2].map(k => f.reduce((sum, col) => sum + col[k], 0) / f.length) as RGB;
  const m = Math.max(...a, 1);
  document.documentElement.style.setProperty('--glow', m < 6 ? 'transparent' : rgb(sc(a, Math.min(1, 255 / m))));
}

/* The drawn bar with its caption, the connection pill, the save status pill, and the preview pill. */
export function Beacon(): JSX.Element {
  /* ref: the drawn strip or ring element; logoRef: the drawn logo element; cap: the caption texts; p: the running preview. */
  const ref = useRef<HTMLDivElement>(null);
  const logoRef = useRef<HTMLDivElement>(null);
  const cap = caption.value;
  const p = pv.value;
  /* sv: the state of the last at-once save on the Lights page. */
  const sv = autoState.value;
  /* ring: true when the product draws a ring; logo: true when it also draws the logo light. */
  const ring = features.value.ring;
  const logo = features.value.logo;
  useEffect(() => {
    const el = ref.current;
    if (el) drawBar(el, logoRef.current);
    const s = st.value;
    if (!s) return;
    /* n: the preview from the state, or null. */
    const n = s.light.preview;
    pv.value = n ? { state: n.state, until: Date.now() + n.left_s * 1000 } : null;
  }, [st.value, ring, logo]);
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
  /* capEl: the caption with its pills, shared by the bar and the ring layouts. */
  const capEl = (
    <div class="cap" aria-live="polite">
      <span class="vh">{t('cap_now')}</span>
      <b id="capState">{cap?.a}</b><span id="capFx">{cap?.b}</span>
      <span class="connpill" id="connPill" hidden={reach.value}>
        <Icon i={loaderCircle} spin />
        <span>{t('conn_lost')}</span>
      </span>
      {/* The at-once save status of the Lights page: saving, saved, or not saved. */}
      <span class="savepill" id="savePill" data-state={sv} hidden={sv === 'idle' || screen.value === 'setup'}>
        <Icon i={sv === 'saving' ? loaderCircle : sv === 'failed' ? circleAlert : check} spin={sv === 'saving'} />
        <span>{t(sv === 'saving' ? 'saving' : sv === 'failed' ? 'auto_not_saved' : 'saved')}</span>
      </span>
      <span class="pinpill" id="pinPill" hidden={!p || screen.value === 'setup'}>
        <span id="pinTxt">{p ? t('cap_preview', t(`st_${p.state}`), pvLeft.value) : ''}</span>
        <button type="button" id="pinStop" onClick={() => cmd('preview_stop').catch(e => toast((e as Error).message))}>
          {t('stop')}
        </button>
      </span>
    </div>
  );
  /* The two layouts use their own keys, so a switch remounts the drawing instead of reusing LEDs that paint() added outside Preact. */
  if (ring) {
    return (
      <div class="beacon" key="ring">
        <div class="ringrow">
          <div class="ringdev" aria-hidden="true">
            <div class="ringhouse"><div class="ring" id="live" ref={ref} /></div>
            {logo ? <div class="logohouse"><div class="strip" id="liveLogo" ref={logoRef} /></div> : null}
          </div>
          {capEl}
        </div>
      </div>
    );
  }
  return (
    <div class="beacon" key="bar">
      <div class="housing" aria-hidden="true"><div class="strip" id="live" ref={ref} /></div>
      {capEl}
    </div>
  );
}
