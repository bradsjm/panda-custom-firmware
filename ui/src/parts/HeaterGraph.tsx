// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The heater temperature graph (UI contract 4): chamber, element, and target lines, heater and blower bands, a zoom choice, and a
 * summary table. It owns its points: it loads GET /api/heater/history, appends heater.point of each state document, fills gaps by
 * backfill, and clears on a boot id change. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { get } from '../api/http';
import type { HeaterHistory } from '../api/types';
import { segPaths } from '../lib/graph';
import { addPoint, duty, HIST_MAX, mergeHist, yAxis, type Hist } from '../lib/heater';
import { heaterState, prefs, reach } from '../store';
import { fmtC } from './HeaterBits';
import { Seg } from './Seg';

/* The zoom windows in points, one per second. */
const WINDOWS = [120, 300, 600];
/* The zoom label keys. */
const WKEYS = ['hg_2m', 'hg_5m', 'hg_10m'] as const;

/* The graph group. */
export function HeaterGraph(): JSX.Element {
  /* hist: the held points; win: the window in points. */
  const [hist, setHist] = useState<Hist>({ boot: null, pts: [] });
  const [win, setWin] = useState(() => (WINDOWS.includes(prefs.get('hgraph', 600)) ? prefs.get('hgraph', 600) : 600));
  /* ref: the newest history for the async loaders; busy: a loader runs. */
  const ref = useRef(hist);
  ref.current = hist;
  const busy = useRef(false);
  /* Loads history after a sequence until it reaches the newest state sequence or holds HIST_MAX points. */
  const load = async (after: number | null): Promise<void> => {
    if (busy.current) return;
    busy.current = true;
    try {
      /* cur: the cursor; n: the pages read. */
      let cur = after, n = 0;
      while (n++ < HIST_MAX / 120) {
        /* d: one page. */
        const d = await get<HeaterHistory>(`/api/heater/history?limit=120${cur === null ? '' : `&after=${cur}`}`);
        if (!Array.isArray(d.points)) break;
        setHist(h => mergeHist(h, d.boot_id, d.points));
        /* top: the newest state sequence. */
        const top = heaterState.peek()?.heater.seq ?? 0;
        if (!d.points.length || d.next >= top || d.next === cur) break;
        cur = d.next;
      }
    } catch {
      /* No history: the graph continues with the live points. */
    } finally {
      busy.current = false;
    }
  };
  /* h: the heater state. */
  const h = heaterState.value?.heater;
  useEffect(() => {
    /* last: the newest held sequence before the screen shows. */
    const last = ref.current.pts.length ? ref.current.pts[ref.current.pts.length - 1].s : null;
    void load(last === null ? Math.max(0, (heaterState.peek()?.heater.seq ?? 0) - HIST_MAX) : last);
    /* Backfills when the tab shows again. */
    const onVis = (): void => {
      if (document.visibilityState !== 'visible') return;
      /* p: the held points. */
      const p = ref.current.pts;
      void load(p.length ? p[p.length - 1].s : null);
    };
    document.addEventListener('visibilitychange', onVis);
    return () => document.removeEventListener('visibilitychange', onVis);
  }, []);
  useEffect(() => {
    if (!h?.point || !reach.peek()) return;
    /* r: the history with the point and the backfill cursor. */
    const r = addPoint(ref.current, h.boot_id, h.point);
    if (r.h !== ref.current) setHist(r.h);
    if (r.fill === -1) void load(Math.max(0, h.point.s - HIST_MAX));
    else if (r.fill !== null) void load(r.fill);
  }, [h?.point?.s, h?.boot_id]);
  useEffect(() => {
    /* p: the held points. */
    const p = ref.current.pts;
    if (reach.value && p.length) void load(p[p.length - 1].s);
  }, [reach.value]);
  /* pts: the points in the window; vis: the valid temperatures; ch, el, tg: the series; ok: the valid chamber or element points. */
  const pts = hist.pts.slice(-win);
  const ch = pts.map(p => p.c), el = pts.map(p => p.e), tg = pts.map(p => p.t);
  const vis = [...ch, ...el, ...tg].filter((v): v is number => v !== null);
  const ok = pts.filter(p => p.c !== null || p.e !== null).length;
  const [bot, top] = yAxis(vis);
  /* x0: the x of the oldest point, so the newest sits at the right edge. */
  const x0 = win - pts.length;
  /* Returns one line path. */
  const line = (s: (number | null)[]): string => segPaths(s, x0, top, bot)[0];
  /* stat: the now, minimum, and maximum cells of a series. */
  const stat = (s: (number | null)[]): string[] => {
    /* v: the valid values. */
    const v = s.filter((x): x is number => x !== null);
    return v.length ? [fmtC(s[s.length - 1]), fmtC(Math.min(...v)), fmtC(Math.max(...v))] : [t('unavail'), t('unavail'), t('unavail')];
  };
  /* wname: the window name; last: the newest point; dutyHB: the heater and blower share. */
  const wname = t(WKEYS[WINDOWS.indexOf(win)]);
  const last = pts[pts.length - 1];
  const [dh, db] = duty(pts);
  /* gy: the y of each 10 °C grid line. */
  const gy: number[] = [];
  for (let v = bot; v <= top; v += 10) gy.push(100 - ((v - bot) / (top - bot)) * 100);
  /* band: the rectangles of one output bit. */
  const band = (bit: number): JSX.Element[] => pts.flatMap((p, i) => (p.f & bit ? [<rect key={i} x={x0 + i} y="0" width="1" height="1" />] : []));
  /* Picks a window and stores it. */
  const pick = (w: number): void => {
    setWin(w);
    prefs.set('hgraph', w);
  };
  return (
    <section class="hgrp">
      <h2 id="hgT" tabIndex={-1}>
        {t('hg_title')}
        <Seg tag="span" role="group" aria-label={t('hg_zoom')}>
          {WINDOWS.map((w, i) => <button key={w} type="button" aria-pressed={win === w} onClick={() => pick(w)}>{t(WKEYS[i])}</button>)}
        </Seg>
      </h2>
      <div class="panel hg">
        <ul class="hleg">
          <li><svg aria-hidden="true" viewBox="0 0 24 8"><path class="lc" d="M0 4H24" /></svg>{t('hg_ch')}</li>
          <li><svg aria-hidden="true" viewBox="0 0 24 8"><path class="le" d="M0 4H24" /></svg>{t('hg_el')}</li>
          <li><svg aria-hidden="true" viewBox="0 0 24 8"><path class="lt" d="M0 4H24" /></svg>{t('hg_tg')}</li>
        </ul>
        <span class="gtop">{top} °C</span>
        <div class="plot" role="img" aria-label={t('hg_name', wname, fmtC(last?.c), fmtC(last?.e))}>
          <svg class="p" viewBox={`0 0 ${win} 100`} preserveAspectRatio="none" aria-hidden="true">
            {gy.map(y => <path key={y} class="gl" d={`M0 ${y.toFixed(2)}H${win}`} />)}
            <path class="lt" d={line(tg)} />
            <path class="le" d={line(el)} />
            <path class="lc" d={line(ch)} />
          </svg>
          {ok < 2 ? <span class="gempty">{t('hg_empty')}</span> : null}
        </div>
        <span class="gbot">{bot} °C</span>
        <div class="hband"><span>{t('hg_heat')}</span><svg class="bh" viewBox={`0 0 ${win} 1`} preserveAspectRatio="none" aria-hidden="true">{band(1)}</svg></div>
        <div class="hband"><span>{t('hg_air')}</span><svg class="bb" viewBox={`0 0 ${win} 1`} preserveAspectRatio="none" aria-hidden="true">{band(2)}</svg></div>
        <span class="gx"><span>{t('hg_ago', wname)}</span><span>{t('now')}</span></span>
        <table class="hgtab">
          <caption class="vh">{t('hg_cap', wname)}</caption>
          <thead><tr><th scope="col"><span class="vh">{t('hg_title')}</span></th><th scope="col">{t('now')}</th><th scope="col">{t('hg_min')}</th><th scope="col">{t('hg_max')}</th></tr></thead>
          <tbody>
            {([['hg_ch', ch], ['hg_el', el], ['hg_tg', tg]] as const).map(([k, s]) => (
              <tr key={k}><th scope="row">{t(k)}</th>{stat(s).map((v, i) => <td key={i}>{v}</td>)}</tr>
            ))}
          </tbody>
        </table>
        <p class="hint" style={{ 'margin-top': '8px' }}>{t('hg_duty', dh, db)}</p>
      </div>
    </section>
  );
}
