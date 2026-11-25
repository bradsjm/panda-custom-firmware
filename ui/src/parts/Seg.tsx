// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The sliding pill of the one-of-n controls: the header tabs, the segmented controls, the Ring and Logo tabs, and the setup language
 * cards. One solid pill sits under the selected item and slides to the next one when the selection changes. The control owns its
 * items and their semantics; this file only places the pill. */
import type { ComponentChildren, HTMLAttributes, JSX, RefObject } from 'preact';
import { useLayoutEffect, useRef } from 'preact/hooks';

/* Places the pill under the item that matches sel, after every render and whenever the control or an item changes size.
 * box: the positioned control; pill: its pill element; sel: the selector of the selected item; deps: values that remount the pill
 * or replace the items. A hidden control (zero width) drops the slide, so the next visible placement jumps; the slide turns on in
 * the frame after a visible placement. Without a selected item the pill has no width. */
export function usePill(box: RefObject<HTMLElement | null>, pill: RefObject<HTMLElement | null>, sel: string, deps: unknown[] = []): void {
  /* place: the placement of the current mount, which the per-render effect calls. */
  const place = useRef<(() => void) | null>(null);
  useLayoutEffect(() => { place.current?.(); });
  useLayoutEffect(() => {
    /* b, p: the control and its pill, absent while the control renders no pill. */
    const b = box.current, p = pill.current;
    if (!b || !p) return undefined;
    /* frame: the pending frame that turns the slide on, or 0. */
    let frame = 0;
    /* Moves the pill to the selected item. */
    const go = (): void => {
      if (!b.offsetWidth) {
        cancelAnimationFrame(frame);
        frame = 0;
        delete p.dataset.on;
        return;
      }
      /* a: the selected item; x, w: its offset and width, both read before the pill is written, so one layout serves both. */
      const a = b.querySelector<HTMLElement>(sel);
      const x = a ? a.offsetLeft : 0, w = a ? a.offsetWidth : 0;
      p.style.left = `${x}px`;
      p.style.width = `${w}px`;
      if (!('on' in p.dataset) && !frame) frame = requestAnimationFrame(() => { frame = 0; p.dataset.on = ''; });
    };
    place.current = go;
    go();
    /* ro: follows the size of the control and of every item, which a language change, a wrap, or a shown panel changes. */
    const ro = typeof ResizeObserver === 'undefined' ? null : new ResizeObserver(go);
    if (ro) {
      ro.observe(b);
      Array.from(b.children).forEach(c => { if (c !== p) ro.observe(c); });
    } else addEventListener('resize', go);
    return () => {
      cancelAnimationFrame(frame);
      place.current = null;
      if (ro) ro.disconnect();
      else removeEventListener('resize', go);
    };
  }, deps);
}

/* A segmented control (.seg) with its sliding pill. The items are the children; sel picks the selected one (a pressed button by
 * default, a selected tab for a tab list). tag: span inside a heading, div elsewhere. The other props go to the control element. */
export function Seg({ tag = 'div', sel = '[aria-pressed=true]', class: cls, children, ...rest }: {
  /** The element of the control: span inside a heading, div elsewhere. */
  tag?: 'div' | 'span';
  /** The selector of the selected item. */
  sel?: string;
  /** Classes added after seg, such as wide. */
  class?: string;
  /** The items: one button per segment. */
  children: ComponentChildren;
} & Omit<HTMLAttributes<HTMLElement>, 'class' | 'children' | 'ref'>): JSX.Element {
  /* box, pill: the control and its pill. The box type fits both tags. */
  const box = useRef<HTMLDivElement & HTMLSpanElement>(null), pill = useRef<HTMLSpanElement>(null);
  usePill(box, pill, sel);
  /* Tag: the element of the control. */
  const Tag = tag;
  return (
    <Tag {...rest} class={cls ? `seg ${cls}` : 'seg'} ref={box}>
      <span class="segpill" ref={pill} aria-hidden="true" />
      {children}
    </Tag>
  );
}
