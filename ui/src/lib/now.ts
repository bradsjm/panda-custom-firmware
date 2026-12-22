// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* What the light bar shows now and why, from the state document and the settings. The order follows choose_plan in pd_light_logic.c:
 * power off, standby, firmware update, color test, live printer error, preview, then the light that the settings choose. The state
 * document does not report the boot check, so it is missing here.
 * With source none the bar shows the custom color or Music. With ddp it shows the received stream, or the custom color between streams.
 * With a printer source it always shows printer status: a link problem shows the problem light, missing data shows the
 * no-data light, and Between prints Music replaces only the Idle light. */
import { computed } from '@preact/signals';
import { isPrinterSource, TEMP_FXS, type Link } from '../api/types';
import { t } from '../i18n';
import { cfg, idleMusic, musicMode, otaRun, pvLeft, st } from '../store';
import { fxName } from './format';

/* The source that drives the bar: an override (update, test, off, standby, preview), a DDP stream, a printer link problem, or the light that the settings choose. */
export type NowKind = 'off' | 'standby' | 'ota' | 'test' | 'preview' | 'error' | 'hold' | 'stream' | 'problem' | 'state' | 'nodata' | 'manual' | 'music' | 'idle_music';

/* The printer link states that show the printer problem light. */
const PROBLEM_LINKS: readonly Link[] = ['offline', 'auth_failed', 'stale'];

/* One Now showing answer: the kind, the bold name, the effect, the reason, and whether a Stop action applies. */
export interface NowShowing {
  /* The source that drives the bar. */
  kind: NowKind;
  /* The bold name, such as a state name, Custom color, or Music. */
  title: string;
  /* The effect name and its details, or empty. */
  detail: string;
  /* One short sentence that tells why the bar shows this, or empty when the title says it all. */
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
  /* P: the printer part of the state. */
  const P = s.printer;
  /* one: builds an answer without a Stop action. */
  const one = (kind: NowKind, title: string, detail: string, why: string): NowShowing => ({ kind, title, detail, why, stop: false });
  if (!L.power) return one('off', t('cap_off'), t('cap_off_fx'), t('now_off_w'));
  if (L.standby) return one('standby', t('cap_standby'), '', t('cap_standby_fx'));
  if (otaRun.value) return one('ota', t('now_ota'), '', t('now_ota_w'));
  if (L.color_test) return { ...one('test', t('cap_test'), t('cap_test_fx'), t('now_test_w')), stop: true };
  /* The live error flag decides, because L.state names the previewed state during a preview. */
  if (isPrinterSource(c.source) && P.link === 'live' && P.error) return one('error', t('st_error'), fxName(c.light.states.error.effect), t('now_error_w'));
  if (L.preview) {
    /* p: the previewed state. */
    const p = L.preview.state;
    return { ...one('preview', t(`st_${p}`), fxName(c.light.states[p]?.effect ?? 'static'), t('now_preview_w', pvLeft.value)), stop: true };
  }
  if (c.source === 'none') {
    return musicMode.value
      ? one('music', t('show_music'), t(`mfx_${c.light.music?.effect ?? 'pulse'}`), '')
      : one('manual', t('show_manual'), fxName(c.light.manual.effect), '');
  }
  if (c.source === 'ddp') {
    return L.stream
      ? one('stream', t('now_stream'), '', t('now_stream_w'))
      : one('manual', t('show_manual'), fxName(c.light.manual.effect), t('now_between_streams_w'));
  }
  /* live: true with fresh printer data. */
  const live = P.link === 'live' && P.phase !== 'unknown';
  /* p: the profile of the shown state; fx: its effect with the fill note. */
  const p = c.light.states[L.state];
  const fx = fxName(p?.effect ?? 'static') + (p?.fill && L.state === 'printing' && !TEMP_FXS.includes(p.effect) ? t('cap_fill') : '');
  /* A retained hold flag does not count with a non-live link: the firmware then shows the problem or no-data light as Idle. */
  if (P.link === 'live' && L.state === 'finished') {
    if (c.light.finish_until_next) return one('hold', t('st_finished'), fx, t('now_hold_next_w'));
    /* h: the hold time; hd: its duration words, in hours for whole hours. */
    const h = c.light.finish_hold_min;
    const hd = h >= 60 && h % 60 === 0 ? t(h === 60 ? 'hour1' : 'hours', h / 60) : t('min', h);
    return one('hold', t('st_finished'), fx, t('now_hold_w', hd));
  }
  /* lk: the printer link state, which names the reason of the problem light. */
  const lk = P.link;
  if (PROBLEM_LINKS.includes(lk)) {
    return one('problem', t('now_problem'), t('now_problem_fx'), t('now_problem_w', t(c.source === 'ha' && lk === 'offline' ? 'lh_offline' : `l_${lk}`)));
  }
  if (!live) return one('nodata', t(`st_${L.state}`), fx, t('now_nodata_w'));
  if (idleMusic.value && L.state === 'idle') return one('idle_music', t('now_idle_music'), t(`mfx_${c.light.music?.effect ?? 'pulse'}`), t('now_idle_music_w'));
  return one('state', t(`st_${L.state}`), fx, '');
});
