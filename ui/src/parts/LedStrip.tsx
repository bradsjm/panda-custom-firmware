/* A preview strip that paints one animation frame without re-rendering the page. */
import type { CSSProperties, JSX } from 'preact';
import { useEffect, useRef } from 'preact/hooks';
import { addPainter, paint, visible, type RGB } from '../lib/fx';

/* A strip of n LEDs. frame returns the colors for one time in seconds. */
export function LedStrip({ n, frame, class: cls, style }: {
  n: number;
  frame: (tm: number) => RGB[];
  class?: string;
  style?: CSSProperties;
}): JSX.Element {
  /* ref: the strip element; latest: the frame function of the current render. */
  const ref = useRef<HTMLSpanElement>(null);
  const latest = useRef(frame);
  latest.current = frame;
  useEffect(() => addPainter(tm => {
    /* el: the strip element. */
    const el = ref.current;
    if (el && visible(el)) paint(el, latest.current(tm));
  }), []);
  return <span class={cls} ref={ref} style={style} aria-hidden="true">{Array.from({ length: n }, (_, i) => <i key={i} />)}</span>;
}
