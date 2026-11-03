/* The LED strip section of the Device Setup page: LED count, color order with a test, direction, and the current limit, with its own Save. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { ORDERS, type ColorOrder, type LightSettings } from '../api/types';
import { cmd, saveCfg } from '../api/http';
import { t } from '../i18n';
import { arrowLeftRight, blend, hash, loaderCircle, save, undo2 } from '../icons';
import { cfg } from '../store';
import { Icon } from './Icon';
import { toast } from './Toast';

/* The strip fields that this section edits. */
type Strip = Pick<LightSettings, 'led_count' | 'color_order' | 'reverse' | 'current_ma'>;

/* Returns the strip fields of the light settings. */
function stripOf(l: LightSettings): Strip {
  return { led_count: l.led_count, color_order: l.color_order, reverse: l.reverse, current_ma: l.current_ma };
}

/* The LED strip panel. It follows the live settings until the user edits a field. */
export function StripSettings(): JSX.Element | null {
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
  if (!v) return null;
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
        <div class="grow"><b id="ledL">{t('led_count')}</b><small>{t('led_count_hint')}</small></div>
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
        <span><span>{t('current')}</span> <output id="curOut">{v.current_ma} mA</output></span>
        <input type="range" min="100" max="1200" step="50" id="cur" value={v.current_ma} onInput={e => edit({ current_ma: +e.currentTarget.value })} />
        <small class="hint fieldhint">{t('current_hint')}</small>
      </label>
      <div class="btns topline">
        <button
          class="btn sm primary"
          type="button"
          id="stripSave"
          disabled={!dirty || !!busy}
          onClick={async () => {
            setBusy('save');
            try {
              await store();
              toast(t('saved'));
            } catch (err) {
              toast((err as Error).message);
            }
            setBusy('');
          }}
        >
          <Icon i={busy === 'save' ? loaderCircle : save} spin={busy === 'save'} /><span>{t('save')}</span>
        </button>
        {dirty
          ? <button class="btn sm" type="button" id="stripDiscard" onClick={() => setEd(null)}><Icon i={undo2} /><span>{t('discard')}</span></button>
          : null}
        <span class="hint">{t(dirty ? 'strip_unsaved' : 'order_test_h')}</span>
      </div>
    </div>
  );
}
