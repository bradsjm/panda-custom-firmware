/* What the light bar shows now and why, from the state document and the settings, in the firmware precedence order.
 * Without a printer source the bar shows My color or Music. With one it always shows printer status, where Between prints
 * Music replaces only the idle and no-data lights. */
import { computed } from '@preact/signals';
import { TEMP_FXS } from '../api/types';
import { t } from '../i18n';
import { cfg, idleMusic, musicMode, otaRun, pvLeft, st } from '../store';
import { fxName } from './format';

/* The source that drives the bar: an override (update, test, off, standby, preview) or the light that the settings choose. */
export type NowKind = 'off' | 'standby' | 'ota' | 'test' | 'preview' | 'error' | 'hold' | 'state' | 'nodata' | 'manual' | 'music' | 'idle_music';

/* One Now showing answer: the kind, the bold name, the effect, the reason, and whether a Stop action applies. */
export interface NowShowing {
  /* The source that drives the bar. */
  kind: NowKind;
  /* The bold name, such as a state name, My color, or Music. */
  title: string;
  /* The effect name and its details, or empty. */
  detail: string;
  /* One short sentence that tells why the bar shows this. */
  why: string;
  /* True when preview_stop ends it: a preview or the color test. */
  stop: boolean;
}

/* The current Now showing answer, or null before the first documents arrive. */
export const nowShowing = computed((): NowShowing | null => {
  /* s, c: the state and settings documents; L: the light part of the state. */
  const s = st.value, c = cfg.value;
  if (!s || !c) return null;
  const L = s.light;
  /* one: builds an answer without a Stop action. */
  const one = (kind: NowKind, title: string, detail: string, why: string): NowShowing => ({ kind, title, detail, why, stop: false });
  if (otaRun.value) return one('ota', t('now_ota'), '', t('now_ota_w'));
  if (L.color_test) return { ...one('test', t('cap_test'), t('cap_test_fx'), t('now_test_w')), stop: true };
  if (!L.power) return one('off', t('cap_off'), t('cap_off_fx'), t('now_off_w'));
  if (L.standby) return one('standby', t('cap_standby'), '', t('cap_standby_fx'));
  if (L.preview) {
    /* p: the previewed state. */
    const p = L.preview.state;
    return { ...one('preview', t(`st_${p}`), fxName(c.light.states[p]?.effect ?? 'static'), t('now_preview_w', pvLeft.value)), stop: true };
  }
  if (c.source === 'none') {
    return musicMode.value
      ? one('music', t('show_music'), t(`mfx_${c.light.music.effect}`), t('now_music_w'))
      : one('manual', t('show_manual'), fxName(c.light.manual.effect), t('now_manual_w'));
  }
  /* live: true with fresh printer data. */
  const live = s.printer.link === 'live' && s.printer.phase !== 'unknown';
  if (live && L.state === 'error') return one('error', t('st_error'), fxName(c.light.states.error.effect), t('now_error_w'));
  if (idleMusic.value && (!live || L.state === 'idle')) return one('idle_music', t('now_idle_music'), t(`mfx_${c.light.music.effect}`), t('now_idle_music_w'));
  /* p: the profile of the shown state; fx: its effect with the fill note. */
  const p = c.light.states[L.state];
  const fx = fxName(p?.effect ?? 'static') + (p?.fill && L.state === 'printing' && !TEMP_FXS.includes(p.effect) ? t('cap_fill') : '');
  if (L.finish_hold) {
    /* h: the hold time; hd: its duration words, in hours for whole hours. */
    const h = c.light.finish_hold_min;
    const hd = h >= 60 && h % 60 === 0 ? t(h === 60 ? 'hour1' : 'hours', h / 60) : t('min', h);
    return one('hold', t('st_finished'), fx, t('now_hold_w', hd));
  }
  if (!live) return one('nodata', t(`st_${L.state}`), fx, t('now_nodata_w'));
  return one('state', t(`st_${L.state}`), fx, t('now_state_w'));
});
