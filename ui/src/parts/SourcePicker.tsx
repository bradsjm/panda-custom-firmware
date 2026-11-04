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

/* The source picker fieldset. onPick runs with the picked value. */
export function SourcePicker({ name, value, onPick }: {
  name: string;
  value: Source | '';
  onPick: (v: Source) => void;
}): JSX.Element {
  return (
    <fieldset class="srcs">
      <legend class="vh">{t('src_legend')}</legend>
      {CHOICES.map(({ k, icon }) => (
        <label key={k} class="choice">
          <input type="radio" name={name} value={k} checked={value === k} onChange={() => onPick(k)} />
          <Icon i={icon} />
          <span class="grow">
            <b>{t(`src_${k}`)}{k === 'bambu' ? <>{' '}<span class="rec">{t('recommended')}</span></> : null}</b>
            <small>{t(`src_${k}_n`)}</small>
          </span>
        </label>
      ))}
    </fieldset>
  );
}
