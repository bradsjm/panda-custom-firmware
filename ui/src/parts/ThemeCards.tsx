/* The printer theme cards of the Lights page: one choice, so the cards are a radio group. A click, a tap, Space, or Enter saves the
 * pick at once; the Arrow keys check a card at once and save it after a short rest. */
import { Fragment, type JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import type { LightState, Profile } from '../api/types';
import { t } from '../i18n';
import { THEME_IDS, THEMES, themeOf, type ThemeId } from '../lib/themes';
import { features, screen } from '../store';
import { LedStrip, LightPreview } from './LedStrip';
import { nodeFrame } from './Lifecycle';

/* How long the focus rests on a card after an Arrow key before the pick saves, in milliseconds. */
const REST_MS = 600;
/* The printer states that each card previews, in order: the light between prints, during a print, and on an error. */
const CARD_STATES: readonly LightState[] = ['idle', 'printing', 'error'];
/* The LED count of a card preview strip on a bar product, so the strip fits a two-column phone card. */
const CARD_LEDS = 10;

/* Moves the focus to the card in the Tab order inside root: the checked card, or the first card when no card is checked. */
export function focusThemeTab(root: ParentNode = document): void {
  root.querySelector<HTMLElement>('.themes [role="radio"][tabindex="0"]')?.focus();
}

/* The three state previews of one theme card: a mini strip or a small ring per state, each with the state name. The names repeat
 * what the card name and description already tell a screen reader, so the block is hidden from it. */
function CardStates({ tid }: { tid: ThemeId }): JSX.Element {
  /* ring: true on a ring product, which previews a small ring per state. */
  const ring = features.value.ring;
  return (
    <span class={ring ? 'thst ringst' : 'thst'} aria-hidden="true">
      {CARD_STATES.map(sid => {
        /* frame: the node preview animation of this state in the theme (nodeFrame). */
        const frame = nodeFrame(sid, THEMES[tid].states[sid]);
        return (
          <Fragment key={sid}>
            {ring
              ? <LightPreview class="ringst" frame={frame} />
              : <LedStrip n={CARD_LEDS} class="mini" frame={(tm, pos) => frame(tm, pos, CARD_LEDS)} />}
            <small>{t(`st_${sid}`)}</small>
          </Fragment>
        );
      })}
    </span>
  );
}

/* The four theme cards as a radio group. A card is checked when the given states match its theme; custom states check no card and
 * show a hint. labelledBy is the id of the visible group heading that names the group; without it the group takes the Theme label.
 * Only one card is in the Tab order: the checked card, or the first card when no card is checked. The Arrow keys move the focus to
 * the previous or next card, wrapping at the ends, and check it at once, as native radio buttons do. The pick saves after the focus
 * rests on that card for REST_MS, or at once when the focus leaves the group, the group unmounts, or Space, Enter, a click, or a tap
 * picks a card. A pick of the theme that already matches calls no onPick. onPick takes quiet true only for the save at unmount, when
 * the page has changed and an Undo toast would belong to the old page. */
export function ThemeCards({ states, onPick, labelledBy }: {
  states: Record<LightState, Profile>;
  onPick: (id: ThemeId, quiet?: boolean) => void;
  labelledBy?: string;
}): JSX.Element {
  /* th: the theme that matches the saved states, or "" for custom states. */
  const th = themeOf(states);
  /* pend: the card that an Arrow key checked and that waits for its save, or null; setPend re-renders with it. */
  const [pend, setPend] = useState<ThemeId | null>(null);
  /* pendRef: the waiting card without a render delay, for the focus, timer, and unmount handlers. */
  const pendRef = useRef<ThemeId | null>(null);
  /* timer: the rest timer of the waiting card, or 0. */
  const timer = useRef(0);
  /* latest: the matching theme and onPick of the current render, so a timer or the unmount does not use old values. */
  const latest = useRef({ th, onPick });
  latest.current = { th, onPick };
  /* shown: the checked card: the waiting card, else the theme that matches; tab: the card that the Tab key reaches. */
  const shown: ThemeId | '' = pend ?? th;
  const tab: ThemeId = shown || THEME_IDS[0];
  /* commit: stops the rest timer, clears the waiting card, and saves a pick unless it already matches.
   * A save after the user left the Lights page is quiet, because screens stay mounted and only hide, so no Undo toast follows to the next page. */
  const commit = (id: ThemeId): void => {
    clearTimeout(timer.current);
    timer.current = 0;
    pendRef.current = null;
    setPend(null);
    if (id !== latest.current.th) latest.current.onPick(id, screen.peek() !== 'lights');
  };
  /* The group unmounts with a waiting card only when its Lights tab content is replaced (for example a logo tab switch) inside the rest time; that pick still saves, quietly. */
  useEffect(() => () => {
    /* p: the waiting card at unmount. */
    const p = pendRef.current;
    clearTimeout(timer.current);
    if (p && p !== latest.current.th) latest.current.onPick(p, true);
  }, []);
  /* onKey: moves the focus to the previous or next card for an Arrow key, checks that card, and restarts the rest timer.
   * Other keys keep their default, so Space and Enter click the card. */
  const onKey = (e: KeyboardEvent, tid: ThemeId): void => {
    /* step: -1 for the previous card, 1 for the next card, or 0 for another key. */
    const step = e.key === 'ArrowRight' || e.key === 'ArrowDown' ? 1 : e.key === 'ArrowLeft' || e.key === 'ArrowUp' ? -1 : 0;
    if (!step) return;
    e.preventDefault();
    /* to: the card to move to; group: the radio group of the key event. */
    const to = THEME_IDS[(THEME_IDS.indexOf(tid) + step + THEME_IDS.length) % THEME_IDS.length];
    const group = (e.currentTarget as HTMLElement).parentElement;
    pendRef.current = to;
    setPend(to);
    group?.querySelector<HTMLElement>(`[data-theme="${to}"]`)?.focus();
    clearTimeout(timer.current);
    timer.current = setTimeout(() => commit(to), REST_MS);
  };
  /* onLeave: saves the waiting card at once when the focus leaves the group. A move between cards keeps the timer. */
  const onLeave = (e: FocusEvent): void => {
    /* p: the waiting card. */
    const p = pendRef.current;
    if (p && !(e.currentTarget as HTMLElement).contains(e.relatedTarget as Node | null)) commit(p);
  };
  return (
    <>
      <div
        class="themes"
        role="radiogroup"
        aria-labelledby={labelledBy}
        aria-label={labelledBy ? undefined : t('theme')}
        aria-describedby={shown ? undefined : 'themeCustomH'}
        onFocusOut={onLeave}
      >
        {THEME_IDS.map(tid => (
          <button
            key={tid}
            type="button"
            role="radio"
            class="theme"
            data-theme={tid}
            aria-checked={shown === tid}
            tabIndex={tid === tab ? 0 : -1}
            onClick={() => commit(tid)}
            onKeyDown={e => onKey(e, tid)}
          >
            <CardStates tid={tid} />
            <b>{t(`th_${tid}`)}</b>
            <small>{t(`th_${tid}_n`)}</small>
          </button>
        ))}
      </div>
      {shown ? null : <p class="hint" id="themeCustomH" data-custom-hint style={{ margin: '8px 4px 0' }}>{t('theme_custom')}</p>}
    </>
  );
}
