// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The pure segment builder of the inline SVG graphs: the power graph of the Power page and the heater temperature graph. */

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
