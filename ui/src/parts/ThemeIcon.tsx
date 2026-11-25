// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The icon of the appearance button: one SVG that morphs between a sun and a moon, a variation of the morphing sun-to-moon pattern
 * of codefronts.com (MIT). The eight rays retract along their length one after another, a mask circle slides in to bite a crescent
 * out of the disc, the disc grows, and the icon turns 25 degrees (style.css .thm). It shows the appearance that the button switches
 * to: the moon in the light appearance, the sun in the dark one. It is drawn in the text color and stays hidden from screen readers;
 * the button carries the name. */
import type { JSX } from 'preact';

/* The ray ends on the 24 unit box: from 7.5 to 10 units out from the center, every 45 degrees from the top. */
const RAYS = Array.from({ length: 8 }, (_, i) => {
  /* a: the ray angle in radians; c, s: its direction. */
  const a = (i * Math.PI) / 4, c = Math.sin(a), s = -Math.cos(a);
  return [12 + 10 * c, 12 + 10 * s, 12 + 7.5 * c, 12 + 7.5 * s].map(v => +v.toFixed(2));
});

/* The appearance icon. moon: true to show the moon, false to show the sun. */
export function ThemeIcon({ moon }: { moon: boolean }): JSX.Element {
  return (
    <svg class="ic thm" viewBox="0 0 24 24" aria-hidden="true" data-moon={moon ? '' : undefined}>
      <defs>
        {/* The mask shapes take no stroke: the icon stroke they would inherit leaves a gray ghost of the bite on the disc. */}
        <mask id="thmCut">
          <rect width="24" height="24" fill="#fff" stroke="none" />
          <circle class="tbite" cx="15.5" cy="8.5" r="5" fill="#000" stroke="none" />
        </mask>
      </defs>
      <g class="tdisc"><circle cx="12" cy="12" r="4.5" mask="url(#thmCut)" /></g>
      {/* Each ray starts at its outer end, so it retracts toward the disc; the delay staggers the rays around the disc. */}
      {RAYS.map(([x1, y1, x2, y2], i) => <line key={i} class="tray" x1={x1} y1={y1} x2={x2} y2={y2} style={{ transitionDelay: `${i * 30}ms` }} />)}
    </svg>
  );
}
