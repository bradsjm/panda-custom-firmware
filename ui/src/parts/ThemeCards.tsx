// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer theme cards of the Lights page. Each card is a button that applies its theme preset; the card that matches the printer
 * lights is marked current. When the lights match no theme, a pick first asks before it replaces them. */
import { Fragment, type JSX } from 'preact';
import { effect } from '@preact/signals';
import { useRef } from 'preact/hooks';
import type { LightState, Profile } from '../api/types';
import { t } from '../i18n';
import { THEME_IDS, THEMES, themeOf, type ThemeId } from '../lib/themes';
import { features, screen } from '../store';
import { ask } from './Confirm';
import { LedStrip, LightPreview } from './LedStrip';
import { nodeFrame } from './Lifecycle';

/* The printer states that each card previews, in order: the three states whose colors differ between the themes. */
const CARD_STATES: readonly LightState[] = ['idle', 'preparing', 'printing'];
/* The LED count of a card preview strip on a bar product, so the strip fits a two-column phone card. */
const CARD_LEDS = 10;

/* Moves the focus to a theme card inside root: the current card, or the first card when the printer lights match no theme. */
export function focusThemeCard(root: ParentNode = document): void {
  (root.querySelector<HTMLElement>('.themes [aria-current="true"]') ?? root.querySelector<HTMLElement>('.themes .theme'))?.focus();
}

/* Runs back once the confirm dialog has closed. A card outside an open modal dialog cannot take the focus, and a button answer
 * resolves the question one frame before the dialog closes; an Escape answer resolves after the close. */
function afterDialog(back: () => void): void {
  /* d: the confirm dialog element of Confirm.tsx. */
  const d = document.getElementById('dlg');
  if (d instanceof HTMLDialogElement && d.open) d.addEventListener('close', back, { once: true });
  else back();
}

/* The three state previews of one theme card: a mini strip or a small ring per state, each with the state name. They show at full
 * brightness, so the dim Idle light keeps its colors at this size. The names repeat
 * what the card name and description already tell a screen reader, so the block is hidden from it. */
function CardStates({ tid }: { tid: ThemeId }): JSX.Element {
  /* ring: true on a ring product, which previews a small ring per state. */
  const ring = features.value.ring;
  return (
    <span class={ring ? 'thst ringst' : 'thst'} aria-hidden="true">
      {CARD_STATES.map(sid => {
        /* frame: the node preview animation of this state in the theme (nodeFrame). */
        const frame = nodeFrame(sid, { ...THEMES[tid].states[sid], brightness: 100 });
        return (
          <Fragment key={sid}>
            {ring
              ? <LightPreview class="ringst" frame={frame} />
              : <LedStrip n={CARD_LEDS} class="mini" frame={(tm, pos, age) => frame(tm, pos, CARD_LEDS, age)} />}
            <small>{t(`st_${sid}`)}</small>
          </Fragment>
        );
      })}
    </span>
  );
}

/* The four theme cards as a group of buttons that apply a preset. labelledBy is the id of the visible group heading that names the
 * group; without it the group takes the Theme label. Every card is in the Tab order, and Space, Enter, a click, or a tap picks it.
 * The card whose theme matches the given states carries aria-current; custom states mark no card and show a hint. A pick of the
 * theme that already matches calls no onPick. A pick with matching states calls onPick at once. A pick with custom states opens the
 * confirm dialog first: Cancel or Escape changes nothing, and Replace lights calls onPick. Either answer returns the focus to the card. */
export function ThemeCards({ states, onPick, labelledBy }: {
  states: Record<LightState, Profile>;
  onPick: (id: ThemeId) => void;
  labelledBy?: string;
}): JSX.Element {
  /* th: the theme that matches the saved states, or "" for custom states. */
  const th = themeOf(states);
  /* latest: the matching theme and onPick of the current render, so the answer of the confirm dialog does not use old values. */
  const latest = useRef({ th, onPick });
  latest.current = { th, onPick };
  /* pick: applies the theme of a card, after the confirm dialog when the states are custom. A confirm applies nothing when the page
   * changed at any time while the question was open, even if the user came back to Lights, because the question then belongs to a
   * page view that is gone and its Undo toast would not match the page. */
  const pick = async (tid: ThemeId, card: HTMLElement): Promise<void> => {
    if (tid === latest.current.th) return;
    if (!latest.current.th) {
      /* left: true once the page changes while the question is open; stop: ends that watch when the question resolves. The effect
       * runs once at once with the current screen, which is Lights, so only a later change sets left. */
      let left = false;
      const stop = effect(() => {
        if (screen.value !== 'lights') left = true;
      });
      /* ok: true when the user confirms that the theme replaces the custom lights. */
      const ok = await ask(t('theme_ask_t'), [t('theme_ask_p', t(`th_${tid}`))], t('theme_ask_yes'), true);
      stop();
      afterDialog(() => {
        if (card.isConnected) card.focus();
      });
      if (!ok || left) return;
    }
    latest.current.onPick(tid);
  };
  return (
    <>
      <div
        class="themes"
        role="group"
        aria-labelledby={labelledBy}
        aria-label={labelledBy ? undefined : t('theme')}
        aria-describedby={th ? undefined : 'themeCustomH'}
      >
        {THEME_IDS.map(tid => (
          <button
            key={tid}
            type="button"
            class="theme"
            data-theme={tid}
            aria-current={th === tid ? 'true' : undefined}
            onClick={e => void pick(tid, e.currentTarget)}
          >
            <CardStates tid={tid} />
            <b>{t(`th_${tid}`)}</b>
            <small>{t(`th_${tid}_n`)}</small>
          </button>
        ))}
      </div>
      {th ? null : <p class="hint" id="themeCustomH" data-custom-hint style={{ margin: '8px 4px 0' }}>{t('theme_custom')}</p>}
    </>
  );
}
