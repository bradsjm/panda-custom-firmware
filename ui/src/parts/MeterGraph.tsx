/* The power graph of the Meter panel on the Power page: the active power of the last 60 s as an inline SVG line, one point per second.
 * It owns its points. The start points come from GET /api/power/history (products/pwr/API.md); a failed request, such as the 404 of a
 * firmware without the route, starts with no points and shows no error. Each second adds the current power.meter reading: power_w
 * while meter.valid is true and the device answers, else null. A null point draws a gap. The y-axis starts at 0 W; the x-axis covers
 * 60 s, newest at the right. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { get } from '../api/http';
import type { PowerHistory } from '../api/types';
import { fmtVal } from '../lib/power';
import { powerState, reach } from '../store';

/* The number of points, one per second, so also the seconds that the x-axis covers. */
const SPAN = 60;
/* The lowest y-axis top in watts. */
const MIN_TOP = 10;
/* The rounded y-axis tops within one decade, as multiples of the decade. */
const STEPS = [1, 1.5, 2, 3, 4, 5, 6, 8, 10];

/* One point: the active power in watts, or null for a second without a fresh valid reading. */
type Pt = number | null;

/* Returns the y-axis top in watts: the smallest rounded value at least 10% above the highest point, and at least MIN_TOP. */
function graphTop(max: number): number {
  /* want: the lowest value that the top must reach; dec: the decade of that value. */
  const want = Math.max(MIN_TOP, max * 1.1);
  const dec = 10 ** Math.floor(Math.log10(want));
  return dec * (STEPS.find(s => s * dec >= want) ?? 10);
}

/* Returns the line path and the area path of the points in a viewBox of SPAN - 1 by 100. The points align right, so the newest sits
 * at the right edge and a short history leaves the left side empty. A null point ends a segment, which draws a gap. A lone point
 * draws a dot from the round cap of its zero-length line. */
function graphPaths(pts: Pt[], top: number): [string, string] {
  /* line, area: the two paths; seg: the [x, y] points of the open segment. */
  let line = '', area = '';
  let seg: [number, number][] = [];
  /* Closes the open segment and adds it to both paths. */
  const close = (): void => {
    if (!seg.length) return;
    /* xy: the segment as path coordinates. */
    const xy = seg.map(([x, y]) => `${x} ${y}`).join('L');
    line += `M${xy}${seg.length === 1 ? 'h0' : ''}`;
    if (seg.length > 1) area += `M${seg[0][0]} 100L${xy}L${seg[seg.length - 1][0]} 100Z`;
    seg = [];
  };
  pts.forEach((v, i) => {
    if (v === null) close();
    else seg.push([SPAN - pts.length + i, +(100 - (Math.max(0, v) / top) * 100).toFixed(2)]);
  });
  close();
  return [line, area];
}

/* The power graph. It reads the history once on mount and again each time the browser tab shows again, and adds the current reading
 * each second until it unmounts. */
export function MeterGraph(): JSX.Element {
  /* pts: the shown points, oldest first, at most SPAN. */
  const [pts, setPts] = useState<Pt[]>([]);
  useEffect(() => {
    /* gone: true after unmount; req: the number of the newest history request; id: the second timer; last: the time of the last
     * added point in ms. */
    let gone = false, req = 0, id = 0, last = 0;
    /* Adds the current reading, or null while the device does not answer, because the last state is then stale. A timer that fired
     * late, as in a background tab, first adds one null for each second it missed. */
    const tick = (): void => {
      /* now: the time of this tick; n: the seconds since the last point, at least 1; m: the current meter. */
      const now = performance.now();
      const n = Math.min(SPAN, Math.max(1, Math.round((now - last) / 1000)));
      const m = reach.peek() ? powerState.peek()?.power.meter : undefined;
      last = now;
      setPts(p => [...p, ...Array<Pt>(n - 1).fill(null), m?.valid ? m.power_w : null].slice(-SPAN));
    };
    /* Starts the second timer again from now, so the next point follows the history by one second. */
    const restart = (): void => {
      clearInterval(id);
      last = performance.now();
      id = window.setInterval(tick, 1000);
    };
    /* Requests the history and replaces the points with it. Only the newest request applies. A failure keeps the points. */
    const load = (): void => {
      /* r: the number of this request. */
      const r = ++req;
      get<PowerHistory>('/api/power/history').then(
        h => {
          if (gone || r !== req || !Array.isArray(h.power_w)) return;
          setPts(h.power_w.slice(-SPAN).map(v => (typeof v === 'number' && Number.isFinite(v) ? v : null)));
          restart();
        },
        () => {
          /* No history: the graph continues with the live points. */
        },
      );
    };
    /* Requests the history again when the tab shows again, because a hidden tab adds no reliable points. */
    const onVis = (): void => {
      if (document.visibilityState === 'visible') load();
    };
    restart();
    load();
    document.addEventListener('visibilitychange', onVis);
    return () => {
      gone = true;
      clearInterval(id);
      document.removeEventListener('visibilitychange', onVis);
    };
  }, []);
  /* ok: the valid points; top: the y-axis top in watts; line, area: the drawn paths; name: the accessible name with the minimum and
   * maximum of the shown points. */
  const ok = pts.filter((v): v is number => v !== null);
  const top = graphTop(ok.length ? Math.max(...ok) : 0);
  const [line, area] = graphPaths(pts, top);
  const name = ok.length ? t('pw_graph', SPAN, fmtVal(Math.min(...ok), 1, 'W'), fmtVal(Math.max(...ok), 1, 'W')) : t('pw_graph_none', SPAN);
  return (
    <div class="pwgraph" role="img" aria-label={name}>
      <span class="gtop">{top} W</span>
      <svg viewBox={`0 0 ${SPAN - 1} 100`} preserveAspectRatio="none" aria-hidden="true">
        <path class="garea" d={area} />
        <path class="gline" d={line} />
      </svg>
      <span class="gx"><span>{t('age_s', SPAN)}</span><span>{t('now')}</span></span>
    </div>
  );
}
