/* A preview strip that paints one animation frame without re-rendering the page. */
import type { CSSProperties, JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import type { Fx } from '../api/types';
import { addPainter, mkClock, paint, paintRing, visible, type RGB } from '../lib/fx';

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
  useEffect(() => addPainter(tm => {
    /* el: the strip element; f: the colors of this tick; r: the ring layout, or undefined for a straight strip. */
    const el = ref.current;
    if (!el || !visible(el)) return;
    const f = latest.current.frame(tm, (speed, fx) => clock(tm, speed, fx));
    const r = latest.current.ring;
    if (r) paintRing(el, f, r.reverse);
    else paint(el, f);
  }), []);
  return <span class={cls} ref={ref} style={style} aria-hidden="true">{Array.from({ length: n }, (_, i) => <i key={i} />)}</span>;
}
