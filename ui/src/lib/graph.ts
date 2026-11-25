// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The pure segment builder of the inline SVG graphs, the power graph of the Power page and the heater temperature graph, and the
 * y-axis rule of the power graph. */

/* The lowest y-axis top of the power graph in watts. */
const MIN_TOP = 10;
/* The rounded y-axis tops within one decade, as multiples of the decade. */
const STEPS = [1, 1.5, 2, 3, 4, 5, 6, 8, 10];

/* Returns the y-axis top in watts: the smallest rounded value at least 10% above the highest point, and at least MIN_TOP. */
function graphTop(max: number): number {
  /* want: the lowest value that the top must reach; dec: the decade of that value. */
  const want = Math.max(MIN_TOP, max * 1.1);
  const dec = 10 ** Math.floor(Math.log10(want));
  return dec * (STEPS.find(s => s * dec >= want) ?? 10);
}

/* Returns the y-axis top of the power graph and the limit line to draw. A limit up to 1.5 times the data top stretches the axis
 * to include it and draws its line; a farther limit draws no line, so it cannot flatten the plot. max is the highest point in W. */
export function powerAxis(max: number, limit: number | null): { top: number; line: number | null } {
  /* base: the top of the data alone. */
  const base = graphTop(max);
  return limit !== null && limit > 0 && limit <= base * 1.5 ? { top: graphTop(Math.max(max, limit)), line: limit } : { top: base, line: null };
}

/* Returns the line path and the area path of a point series in a viewBox 100 high. Point i sits at x = x0 + i, so a caller aligns a
 * short series to the right edge with x0 = span - points.length. The y-axis maps bottom to 100 and top to 0; a value below bottom
 * draws at bottom. A null point ends a segment, which draws a gap. A lone point draws a dot from the round cap of its zero-length
 * line. The area closes each segment down to y 100. */
export function segPaths(points: (number | null)[], x0: number, top: number, bottom: number): [string, string] {
  /* line, area: the two paths; seg: the [x, y] points of the open segment; span: the value range, never 0. */
  let line = '', area = '';
  let seg: [number, number][] = [];
  const span = top - bottom || 1;
  /* Closes the open segment and adds it to both paths. */
  const close = (): void => {
    if (!seg.length) return;
    /* xy: the segment as path coordinates. */
    const xy = seg.map(([x, y]) => `${x} ${y}`).join('L');
    line += `M${xy}${seg.length === 1 ? 'h0' : ''}`;
    if (seg.length > 1) area += `M${seg[0][0]} 100L${xy}L${seg[seg.length - 1][0]} 100Z`;
    seg = [];
  };
  points.forEach((v, i) => {
    if (v === null) close();
    else seg.push([x0 + i, +(100 - ((Math.max(bottom, v) - bottom) / span) * 100).toFixed(2)]);
  });
  close();
  return [line, area];
}
