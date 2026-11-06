/* Radio choices for the printer-data source, shared by Device and Setup. */
import type { JSX } from 'preact';
import { t } from '../i18n';
import { house, lightbulb, printer, radioReceiver } from '../icons';
import { Icon } from './Icon';
import type { Source } from '../api/types';

/* The four choices in picker order, with their icon. */
const CHOICES: { k: Source; icon: string }[] = [
  { k: 'bambu', icon: printer },
  { k: 'ha', icon: house },
  { k: 'ddp', icon: radioReceiver },
  { k: 'none', icon: lightbulb },
];

/* The source picker fieldset. onPick runs with the picked value.
 * only: the choices to show, in picker order; all four when absent. Setup splits the choices into two fieldsets with one radio name,
 * so the radios stay one group. labelledBy: the id of a visible element that names the fieldset in place of the hidden legend. */
export function SourcePicker({ name, value, onPick, only, labelledBy }: {
  name: string;
  value: Source | '';
  onPick: (v: Source) => void;
  only?: Source[];
  labelledBy?: string;
}): JSX.Element {
  return (
    <fieldset class="srcs" aria-labelledby={labelledBy}>
      {labelledBy ? null : <legend class="vh">{t('src_legend')}</legend>}
      {CHOICES.filter(({ k }) => !only || only.includes(k)).map(({ k, icon }) => (
        <label key={k} class="choice">
          <input type="radio" name={name} value={k} checked={value === k} onChange={() => onPick(k)} />
          <Icon i={icon} />
          <span class="grow">
            {/* The recommended tag is a small chip after the name, so it does not read as a second parenthetical group.
             * A no-break space joins the chip to the last word of the name, and the chip stays an inline box (style.css .rec), so the
             * chip never drops to a line of its own when the name and the chip are wider than the row, as at 375px. */}
            <b>{t(`src_${k}`)}{k === 'bambu' ? <>{'\u00a0'}<span class="rec">{t('recommended')}</span></> : null}</b>
            <small>{t(`src_${k}_n`)}</small>
          </span>
        </label>
      ))}
    </fieldset>
  );
}
