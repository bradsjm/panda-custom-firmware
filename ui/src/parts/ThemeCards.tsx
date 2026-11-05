/* The printer theme cards, shared by the Lights page (saves at once) and the Printer lights tab (changes the draft). */
import type { JSX } from 'preact';
import type { LightState, Profile } from '../api/types';
import { t } from '../i18n';
import { fxFrame } from '../lib/fx';
import { THEME_IDS, THEMES, themeOf, type ThemeId } from '../lib/themes';
import { LightPreview } from './LedStrip';

/* The four theme cards. A card is pressed when the given states match its theme. A hint names custom states. */
export function ThemeCards({ states, onPick }: { states: Record<LightState, Profile>; onPick: (id: ThemeId) => void }): JSX.Element {
  /* th: the theme that matches the states, or "" for custom states. */
  const th = themeOf(states);
  return (
    <>
      <div class="themes" role="group" aria-label={t('theme')}>
        {THEME_IDS.map(tid => (
          <button key={tid} type="button" class="theme" data-theme={tid} aria-pressed={th === tid} onClick={() => onPick(tid)}>
            <LightPreview class="ringcard" frame={(tm, _pos, n) => fxFrame(THEMES[tid].states.printing, tm, n, 60)} />
            <b>{t(`th_${tid}`)}</b>
            <small>{t(`th_${tid}_n`)}</small>
          </button>
        ))}
      </div>
      {th ? null : <p class="hint" data-custom-hint style={{ margin: '8px 4px 0' }}>{t('theme_custom')}</p>}
    </>
  );
}
