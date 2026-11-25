// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The LED strip section of the Device Setup page: LED count, color order with a test, direction, and the current limit, with its own Save. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { ORDERS, type ColorOrder, type LightSettings } from '../api/types';
import { cmd, saveCfg } from '../api/http';
import { t } from '../i18n';
import { arrowLeftRight, blend, hash, loaderCircle } from '../icons';
import { cfg, features } from '../store';
import { Icon } from './Icon';
import { SaveLine } from './SaveLine';
import { toast } from './Toast';
import { Range } from './Range';

/* The strip fields that this section edits. */
type Strip = Pick<LightSettings, 'led_count' | 'color_order' | 'reverse' | 'current_ma'>;

/* The current of one LED at full white in mA: 25 LEDs draw about 1500 mA. */
const MA_PER_LED = 60;

/* Returns the strip fields of the light settings. */
function stripOf(l: LightSettings): Strip {
  return { led_count: l.led_count, color_order: l.color_order, reverse: l.reverse, current_ma: l.current_ma };
}

/* The LED strip panel. It follows the live settings until the user edits a field.
 * onPending: receives true while a strip change waits or a save or color test runs, and false after, so the Device settings page
 * keeps the LED strip group open while the section has work in progress. */
export function StripSettings({ onPending }: { onPending: (pending: boolean) => void }): JSX.Element | null {
  /* ed: the edited fields, or null to follow the saved settings; busy: the button that runs. */
  const [ed, setEd] = useState<Strip | null>(null);
  const [busy, setBusy] = useState<'' | 'save' | 'test'>('');
  /* c: the settings document; saved: its strip fields; v: the fields that show; dirty: v differs from saved. */
  const c = cfg.value;
  const saved = c ? stripOf(c.light) : null;
  const v = ed ?? saved;
  const dirty = !!ed && !!saved && JSON.stringify(ed) !== JSON.stringify(saved);
  useEffect(() => {
    if (ed && saved && !dirty) setEd(null);
  }, [dirty]);
  /* pending: true while a strip change waits or a save or color test runs. The page hears each change of it. */
  const pending = dirty || busy !== '';
  useEffect(() => {
    onPending(pending);
  }, [pending]);
  if (!v) return null;
  /* ring: true on a ring product; leds: the product LED count from docs/API.md, 12 on the ring product and 25 on the bar. */
  const ring = features.value.ring;
  const leds = ring ? 12 : 25;
  /* edit: changes one field. */
  const edit = (p: Partial<Strip>): void => setEd({ ...v, ...p });
  /* store: saves the edited fields and follows the saved settings again. */
  const store = async (): Promise<void> => {
    await saveCfg({ light: v });
    setEd(null);
  };
  return (
    <div class="panel" id="stripPanel">
      <div class="row">
        <Icon i={hash} />
        <div class="grow"><b id="ledL">{t('led_count')}</b><small>{t('led_count_hint', leds)}</small></div>
        <div class="stepper" role="group" aria-labelledby="ledL">
          <button type="button" data-led="-1" aria-label={t('led_fewer')} title={t('led_fewer')} disabled={v.led_count <= 1} onClick={() => edit({ led_count: Math.max(1, v.led_count - 1) })}>−</button>
          <output aria-live="polite" data-led-out>{v.led_count}</output>
          <button type="button" data-led="1" aria-label={t('led_more')} title={t('led_more')} disabled={v.led_count >= 100} onClick={() => edit({ led_count: Math.min(100, v.led_count + 1) })}>+</button>
        </div>
      </div>
      <div class="row">
        <Icon i={blend} />
        <div class="grow"><b id="orderL">{t('order')}</b><small>{t('order_hint')}</small></div>
        <div class="ctlpair">
          <select id="order" aria-labelledby="orderL" value={v.color_order} onChange={e => edit({ color_order: e.currentTarget.value as ColorOrder })}>
            {ORDERS.map(o => <option key={o} value={o}>{o}</option>)}
          </select>
          <button
            type="button"
            class="btn"
            id="orderTest"
            disabled={!!busy}
            title={t('order_test_h')}
            onClick={async () => {
              /* Saves the edited strip first, so the test uses the order and count shown. */
              setBusy('test');
              try {
                if (dirty) await store();
                await cmd('color_test');
              } catch (err) {
                toast((err as Error).message);
              }
              setBusy('');
            }}
          >
            {busy === 'test' ? <Icon i={loaderCircle} spin /> : null}<span>{t('order_test')}</span>
          </button>
        </div>
      </div>
      <div class="row">
        <Icon i={arrowLeftRight} />
        <div class="grow"><b id="revL">{t('reverse')}</b><small>{t('reverse_hint')}</small></div>
        <input type="checkbox" role="switch" id="rev" aria-labelledby="revL" checked={v.reverse} onChange={e => edit({ reverse: e.currentTarget.checked })} />
      </div>
      <label class="field topline">
        {/* The slider takes its name from the label word, its spoken value from aria-valuetext, and its description from the hint. */}
        <span><span id="curL">{t('current')}</span> <output id="curOut" aria-hidden="true">{v.current_ma} mA</output></span>
        <Range min={100} max={1200} step="50" id="cur" value={v.current_ma} aria-labelledby="curL" aria-valuetext={`${v.current_ma} mA`} aria-describedby="curH" onInput={e => edit({ current_ma: +e.currentTarget.value })} />
        <small class="hint fieldhint" id="curH">{t('current_hint', v.led_count, v.led_count * MA_PER_LED)}</small>
      </label>
      {/* The hint names waiting strip changes only, because the Test button saves the strip too and carries its own tooltip.
        * Discard moves the focus to the first enabled LED count button, because the Discard button hides. */}
      <SaveLine
        id="strip"
        changed={dirty}
        busy={busy === 'save'}
        disabled={busy === 'test'}
        hint="strip_unsaved"
        onSave={async () => {
          setBusy('save');
          try {
            await store();
            toast(t('saved'));
          } catch (err) {
            toast((err as Error).message);
          }
          setBusy('');
        }}
        onDiscard={() => {
          setEd(null);
          document.querySelector<HTMLButtonElement>('#stripPanel .stepper button:not(:disabled)')?.focus();
        }}
      />
    </div>
  );
}
