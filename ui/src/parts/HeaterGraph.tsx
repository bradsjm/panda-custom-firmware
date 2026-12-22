// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The heater temperature history and its graph (UI contract 4). useHeaterHistory owns the points of the Heater page: it loads GET
 * /api/heater/history, appends heater.point of each state document, fills gaps by backfill, and clears on a boot id change. The page
 * calls it once and passes the points to the thermostat card and to HeaterGraph, which draws the chamber, element, and target lines
 * with a name at each line end, the heater and filter fan bands, a zoom choice, and a table under Details. Heater build only. */
import type { JSX } from 'preact';
import { useEffect, useLayoutEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { get } from '../api/http';
import type { HeaterHistory } from '../api/types';
import { segPaths } from '../lib/graph';
import { addPoint, bandPath, duty, gapPath, HIST_MAX, mergeHist, missRuns, plotY, spreadLabels, yAxis, type Hist } from '../lib/heater';
import { heaterState, prefs, reach } from '../store';
import { fmtC } from './HeaterBits';
import { Seg } from './Seg';

/* The zoom windows in points, one per second. */
const WINDOWS = [120, 300, 600];
/* The zoom label keys. */
const WKEYS = ['hg_2m', 'hg_5m', 'hg_10m'] as const;
/* The points of one history page. */
const PAGE = 120;
/* The smallest distance of two line names in percent of the plot height: 16px of the 160px plot. */
const LABEL_GAP = 10;

/* Returns the cursor of a full history window that ends at the newest state sequence. */
const fullFrom = (): number => Math.max(0, (heaterState.peek()?.heater.seq ?? 0) - HIST_MAX);

/* The temperature history of the Heater page. Contract: one request runs at a time. A load that arrives meanwhile waits: the waiting
 * load keeps the earliest cursor of its boot, and a new boot replaces it. A page of another boot, or after the page closed, is
 * dropped. A failed load leaves its gap, and the waiting load still runs. */
export function useHeaterHistory(): Hist {
  /* hist: the held points for the render; ref: the same points for the async loader, always the newest. */
  const [hist, setHist] = useState<Hist>({ boot: null, pts: [] });
  const ref = useRef(hist);
  /* job: the waiting load, or null; busy: the loader runs; dead: the page closed. */
  const job = useRef<{ boot: number; after: number } | null>(null);
  const busy = useRef(false);
  const dead = useRef(false);
  /* Holds new points. */
  const put = (n: Hist): void => {
    ref.current = n;
    setHist(n);
  };
  /* Runs the waiting loads one after the other. */
  const work = async (): Promise<void> => {
    if (busy.current) return;
    busy.current = true;
    while (job.current && !dead.current) {
      /* boot: the boot of this load; cur: its cursor. */
      const { boot, after } = job.current;
      let cur = after;
      job.current = null;
      try {
        for (let n = 0; n < HIST_MAX / PAGE; n++) {
          /* d: one page. */
          const d = await get<HeaterHistory>(`/api/heater/history?limit=${PAGE}&after=${cur}`);
          /* now: the newest heater state, which names the current boot. */
          const now = heaterState.peek()?.heater;
          if (dead.current || !Array.isArray(d.points) || d.boot_id !== boot || now?.boot_id !== boot) break;
          put(mergeHist(ref.current, boot, d.points));
          if (!d.points.length || d.next >= now.seq || d.next === cur) break;
          cur = d.next;
        }
      } catch {
        /* No history: the graph continues with the live points. */
      }
    }
    busy.current = false;
  };
  /* Asks for the points after a sequence of the current boot. */
  const load = (after: number): void => {
    /* boot: the current boot; w: the waiting load. */
    const boot = heaterState.peek()?.heater.boot_id, w = job.current;
    if (dead.current || boot === undefined) return;
    job.current = { boot, after: w?.boot === boot ? Math.min(w.after, after) : after };
    void work();
  };
  /* Asks for everything since the first missing second, or since the newest point. */
  const refill = (): void => {
    /* p: the held points; m: the first missing one. */
    const p = ref.current.pts, m = p.find(x => x.missing);
    if (ref.current.boot !== heaterState.peek()?.heater.boot_id || !p.length) load(fullFrom());
    else load(m ? m.s - 1 : p[p.length - 1].s);
  };
  /* h: the heater state. */
  const h = heaterState.value?.heater;
  useEffect(() => {
    dead.current = false;
    /* Backfills when the tab shows again. */
    const onVis = (): void => {
      if (document.visibilityState === 'visible') refill();
    };
    document.addEventListener('visibilitychange', onVis);
    return () => {
      dead.current = true;
      document.removeEventListener('visibilitychange', onVis);
    };
  }, []);
  /* The new point joins before the paint, so the trend that compares the history with the state never blinks. */
  useLayoutEffect(() => {
    if (!h || !reach.peek()) return;
    if (!h.point) {
      if (ref.current.boot !== null && ref.current.boot !== h.boot_id) put({ boot: h.boot_id, pts: [] });
      return;
    }
    /* r: the history with the point and the backfill cursor; -1 asks for a full load, which the boot effect starts. */
    const r = addPoint(ref.current, h.boot_id, h.point);
    if (r.h !== ref.current) put(r.h);
    if (r.fill !== null && r.fill !== -1) load(r.fill);
  }, [h?.point?.s, h?.boot_id]);
  /* Loads a full window for the first heater state and after each restart of the device. */
  useEffect(() => {
    if (h) load(fullFrom());
  }, [h?.boot_id]);
  /* Backfills after an outage. up: the device answered at the last render. */
  const up = useRef(reach.value);
  useEffect(() => {
    if (reach.value && !up.current) refill();
    up.current = reach.value;
  }, [reach.value]);
  return hist;
}

/* The graph group. hist: the held points. */
export function HeaterGraph({ hist }: { hist: Hist }): JSX.Element {
  /* win: the window in points. */
  const [win, setWin] = useState(() => (WINDOWS.includes(prefs.get('hgraph', 600)) ? prefs.get('hgraph', 600) : 600));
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
  /* ends: the series with a value: its name key, its line class, and the y of its newest value, none while the plot is empty; ly: the
   * y of each name. */
  const ends = ok < 2 ? [] : ([['hg_ch', 'lc', ch], ['hg_el', 'le', el], ['hg_tg', 'lt', tg]] as const).flatMap(([k, cls, s]) => {
    /* v: the newest value. */
    const v = s.filter(x => x !== null).pop();
    return v == null ? [] : [{ k, cls, y: plotY(v, top, bot) }];
  });
  const ly = spreadLabels(ends.map(e => e.y), LABEL_GAP);
  /* wname: the window name; last: the newest point; dc: the heater and filter fan share, or null. */
  const wname = t(WKEYS[WINDOWS.indexOf(win)]);
  const last = pts[pts.length - 1];
  const dc = duty(pts);
  /* miss: the hatched marks of the seconds without readings. */
  const miss = missRuns(pts).map(([i, n]) => <i key={i} class="hmiss" style={{ left: `${((x0 + i) * 100) / win}%`, width: `${(n * 100) / win}%` }} />);
  /* gy: the y of each 10 °C grid line. */
  const gy: number[] = [];
  for (let v = bot; v <= top; v += 10) gy.push(plotY(v, top, bot));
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
        {/* The left column holds the plot, the bands, and the time axis on one time scale; the right column holds the line names. */}
        <div class="hgp">
          <span class="gtop">{top} °C</span>
          <div class="plot" role="img" aria-label={t('hg_name', wname, fmtC(last?.c), fmtC(last?.e))}>
            {miss}
            <svg class="p" viewBox={`0 0 ${win} 100`} preserveAspectRatio="none" aria-hidden="true">
              {gy.map(y => <path key={y} class="gl" d={`M0 ${y.toFixed(2)}H${win}`} />)}
              <path class="lg" d={gapPath(ch, tg, x0, top, bot)} />
              <path class="lt" d={line(tg)} />
              <path class="le" d={line(el)} />
              <path class="lc" d={line(ch)} />
            </svg>
            {ok < 2 ? <span class="gempty">{t('hg_empty')}</span> : null}
          </div>
          {/* The line names. A stroke in the look of its line joins each name to its line end, also when a close name moved it. */}
          <div class="hlab" aria-hidden="true">
            <svg viewBox="0 0 16 100" preserveAspectRatio="none">
              {ends.map((e, i) => <path key={e.k} class={e.cls} d={`M1 ${e.y}L15 ${ly[i].toFixed(2)}`} />)}
            </svg>
            {ends.map((e, i) => <span key={e.k} style={{ top: `${ly[i].toFixed(2)}%` }}>{t(e.k)}</span>)}
          </div>
          <span class="gbot">{bot} °C</span>
          {([['hg_heat', 'bh', 1], ['hg_air', 'bb', 2]] as const).map(([k, cls, bit]) => (
            <div class="hband" key={k}>
              <p><span>{t(k)}</span><span>{dc ? t('hg_on', dc[bit - 1]) : t('hg_none')}</span></p>
              <div class="htrk" aria-hidden="true">
                {miss}
                <svg class={cls} viewBox={`0 0 ${win} 1`} preserveAspectRatio="none"><path d={bandPath(pts, bit, x0)} /></svg>
              </div>
            </div>
          ))}
          <span class="gx"><span>{t('hg_ago', wname)}</span>{miss.length ? <span class="hmk"><i class="hmiss" aria-hidden="true" />{t('hg_none')}</span> : null}<span>{t('now')}</span></span>
        </div>
        <details class="hgd">
          <summary>{t('hg_details')}</summary>
          <table class="hgtab">
            <caption class="vh">{t('hg_cap', wname)}</caption>
            <thead><tr><th scope="col"><span class="vh">{t('hg_title')}</span></th><th scope="col">{t('now')}</th><th scope="col">{t('hg_min')}</th><th scope="col">{t('hg_max')}</th></tr></thead>
            <tbody>
              {([['hg_ch', ch], ['hg_el', el], ['hg_tg', tg]] as const).map(([k, s]) => (
                <tr key={k}><th scope="row">{t(k)}</th>{stat(s).map((v, i) => <td key={i}>{v}</td>)}</tr>
              ))}
            </tbody>
          </table>
        </details>
      </div>
    </section>
  );
}
