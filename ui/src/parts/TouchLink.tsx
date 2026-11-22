// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Panda Touch panel of the Power page: link state, channels, pairing, unpairing, and the channel priority. It mounts only with the
 * touch capability, whatever the link state. */
import type { JSX } from 'preact';
import { t } from '../i18n';
import { saveCfg } from '../api/http';
import { tablet, triangleAlert, unplug, wifi } from '../icons';
import { fmtAgo } from '../lib/format';
import { useCommands } from '../lib/power';
import { powerCfg, powerState } from '../store';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Checks, Note } from './Note';
import { Msg } from './Protection';
import { toast } from './Toast';

/* The status dot tone of each link state. */
const TONE: Record<string, string> = { linked: 'ok', lost: 'bad', binding: 'warn', hello: 'warn' };

/* The Panda Touch panel. */
export function TouchLink(): JSX.Element | null {
  /* ps, pc: the power state and settings; C: the command runner. */
  const ps = powerState.value, pc = powerCfg.value;
  const C = useCommands(JSON.stringify(ps?.power.touch ?? null));
  if (!ps || !pc) return null;
  /* T: the Touch state; pri: the saved channel priority. */
  const T = ps.power.touch, pri = pc.pwr.touch.link_priority;
  /* http: true when only HTTP reaches the Touch: ESP-NOW is not linked, but an HTTP contact came within 180 s. A pairing window
   * keeps its own label, because the label is the only sign of an open window on another browser. */
  const http = T.reachable && T.state !== 'linked' && T.state !== 'binding';
  /* rx: the age of the last message on the channel that the label names; meta: the age and channel line. */
  const rx = http ? T.http_last_s : T.last_rx_s;
  const meta = [t('tc_rx', fmtAgo(rx === null ? null : Math.round(rx))), t('tc_ch', T.channel ?? '-', T.wifi_channel ?? '-')].join(' · ');
  /* Saves the channel priority. */
  const setPri = async (v: 'wifi' | 'touch'): Promise<void> => {
    try {
      await saveCfg({ pwr: { touch: { link_priority: v } } });
    } catch (e) {
      toast((e as Error).message);
    }
  };
  return (
    <div class="group">
      <h2>{t('tc_title')}</h2>
      {/* A conflict states its effect under the saved priority, then its documented cause: no access point of the saved network on
        * the Touch channel (products/pwr/DESIGN.md 8.3). It shows only while HTTP does not reach the Touch either. */}
      {T.channel_conflict && !T.reachable
        ? (
          <Note tone="warn" icon={triangleAlert} title={t('tc_conflict')} body={t(pri === 'wifi' ? 'tc_conflict_wifi' : 'tc_conflict_touch')}>
            <Checks items={[t('chk_tc_ap')]} />
          </Note>
        )
        : null}
      {T.persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('tc_persist')} />}
      <div class="panel">
        <div class="row">
          <Icon i={tablet} />
          {/* A Touch that only HTTP reaches reads as connected over Wi-Fi, with the linked tone. */}
          <div class="grow"><b>{t(http ? 'tc_http' : `tc_${T.state}`)}</b><small>{meta}</small>{T.error ? <small class="msg bad">{T.error}</small> : null}</div>
          <span class={`dot ${http ? 'ok' : TONE[T.state] ?? ''}`} />
        </div>
        {/* A lost link names its fix, which is the Pair action that follows: no frame came for 10 s, or the Touch moved. HTTP contact
          * hides it, because the Touch still works. */}
        {T.state === 'lost' && !T.reachable ? <p class="hint pad">{t('tc_lost_h')}</p> : null}
        <div class="btns topline">
          <button class="btn sm primary" type="button" disabled={C.busy.bind} onClick={() => { void C.run('bind', 'touch_bind_start', undefined, false, t('tc_bind_ok')); }}>
            <Icon i={tablet} /><span>{t('tc_bind')}</span>
          </button>
          <button
            class="btn sm danger"
            type="button"
            disabled={C.busy.unbind}
            onClick={async () => {
              if (await ask(t('tc_unbind_t'), [t('tc_unbind_p')], t('tc_unbind'), true)) await C.run('unbind', 'touch_unbind');
            }}
          >
            <Icon i={unplug} /><span>{t('tc_unbind')}</span>
          </button>
        </div>
        {/* The documented causes of a lost link follow its action: the Touch is off, or no access point is on its channel. HTTP
          * contact hides them, as it hides the hint. */}
        {T.state === 'lost' && !T.reachable ? <Checks items={[t('chk_tc_on'), t('chk_tc_ap')]} /> : null}
        {/* The bind result shows while the window is open, or as an error; the link state then speaks for itself. */}
        {T.state === 'binding' || C.line.bind?.tone ? <Msg l={C.line.bind} /> : null}
        <Msg l={C.line.unbind} />
        <p class="hint pad">{t('tc_bind_h')}</p>
        <div class="row">
          <Icon i={wifi} />
          <div class="grow"><b>{t('tc_pri')}</b><small>{t(pri === 'wifi' ? 'tc_pri_wifi_h' : 'tc_pri_touch_h')}</small></div>
          <div class="seg" role="group" aria-label={t('tc_pri')}>
            <button type="button" aria-pressed={pri === 'wifi'} onClick={() => { void setPri('wifi'); }}>{t('wifi')}</button>
            <button type="button" aria-pressed={pri === 'touch'} onClick={() => { void setPri('touch'); }}>{t('tc_touch')}</button>
          </div>
        </div>
      </div>
    </div>
  );
}
