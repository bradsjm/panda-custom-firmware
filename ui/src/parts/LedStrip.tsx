/* A preview strip that paints one animation frame without re-rendering the page. */
import type { CSSProperties, JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { addPainter, mkClock, paint, visible, type RGB } from '../lib/fx';

/* A strip of n LEDs. frame returns the colors for one time in seconds; pos turns a speed into this strip's continuous effect position. */
export function LedStrip({ n, frame, class: cls, style }: {
  n: number;
  frame: (tm: number, pos: (speed: number) => number) => RGB[];
  class?: string;
  style?: CSSProperties;
}): JSX.Element {
  /* ref: the strip element; latest: the frame function of the current render; clock: this strip's speed clock, kept across renders. */
  const ref = useRef<HTMLSpanElement>(null);
  const latest = useRef(frame);
  latest.current = frame;
  const [clock] = useState(mkClock);
  useEffect(() => addPainter(tm => {
    /* el: the strip element. */
    const el = ref.current;
    if (el && visible(el)) paint(el, latest.current(tm, speed => clock(tm, speed)));
  }), []);
  return <span class={cls} ref={ref} style={style} aria-hidden="true">{Array.from({ length: n }, (_, i) => <i key={i} />)}</span>;
}
