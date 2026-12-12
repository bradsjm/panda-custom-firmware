// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A preview strip that paints one animation frame without re-rendering the page. */
import type { CSSProperties, JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import type { Fx } from '../api/types';
import { addPainter, mkClock, paint, paintRing, visible, type RGB } from '../lib/fx';
import { cfg, features } from '../store';

/* A strip of n LEDs. frame returns the colors for one time in seconds; pos turns a speed and an effect into this strip's continuous effect position.
 * ring draws the LEDs as a closed ring, pixel 0 at the top and clockwise, or anti-clockwise with the reverse setting. */
export function LedStrip({ n, frame, class: cls, style, ring }: {
  n: number;
  frame: (tm: number, pos: (speed: number, fx?: Fx) => number) => RGB[];
  class?: string;
  style?: CSSProperties;
  ring?: { reverse: boolean };
}): JSX.Element {
  /* ref: the strip element; latest: the frame function and ring layout of the current render; clock: this strip's speed clock, kept across renders. */
  const ref = useRef<HTMLSpanElement>(null);
  const latest = useRef({ frame, ring });
  latest.current = { frame, ring };
  const [clock] = useState(mkClock);
  useEffect(() => {
    const el = ref.current; /**< The mounted preview strip. */
    if (!el) return;
    let inView = false; /**< Wait for the first observation before painting. */
    /* Cache visibility outside the animation loop. A positive threshold distinguishes touching the viewport edge from showing pixels. */
    const observer = typeof IntersectionObserver === 'function' ? new IntersectionObserver(entries => {
      inView = entries[entries.length - 1].intersectionRatio > 0;
    }, { threshold: Number.EPSILON }) : null;
    observer?.observe(el);
    const stop = addPainter(tm => { /**< Remove this painter on unmount. */
      if (observer ? !inView : !visible(el)) return;
      const f = latest.current.frame(tm, (speed, fx) => clock(tm, speed, fx)); /**< Colors at the current animation time. */
      const r = latest.current.ring; /**< Ring layout, or undefined for a straight strip. */
      if (r) paintRing(el, f, r.reverse);
      else paint(el, f);
    });
    return () => {
      observer?.disconnect();
      stop();
    };
  }, []);
  return <span class={cls} ref={ref} style={style} aria-hidden="true">{Array.from({ length: n }, (_, i) => <i key={i} />)}</span>;
}

/* A preview of the product's main LEDs: a ring of the product LED count on a ring product, or a 20-LED strip on a bar product.
 * frame returns the colors for one time in seconds and the LED count. class adds to the ring or mini class of the drawn form. */
export function LightPreview({ frame, class: cls }: {
  frame: (tm: number, pos: (speed: number, fx?: Fx) => number, n: number) => RGB[];
  class: string;
}): JSX.Element {
  /* ring: true on a ring product; n: the LED count of the product; rev: true when the ring runs anti-clockwise. */
  const ring = features.value.ring;
  const n = ring ? cfg.value?.light.led_count || 12 : 20;
  const rev = !!cfg.value?.light.reverse;
  return ring
    ? <LedStrip key="ring" n={n} class={`ring ${cls}`} ring={{ reverse: rev }} frame={(tm, pos) => frame(tm, pos, n)} />
    : <LedStrip key="bar" n={20} class={`mini ${cls}`} frame={(tm, pos) => frame(tm, pos, 20)} />;
}
