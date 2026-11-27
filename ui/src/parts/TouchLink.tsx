// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Panda Touch panel of the Panda Touch group of Settings (PowerDeviceSettings.tsx): link state, the age of the last message,
 * pairing, and unpairing, and the link summary of the Power status row and the Settings group. It mounts only with the touch
 * capability, whatever the link state. The link follows the Wi-Fi channel, so no channel-priority choice is offered, and the
 * panel shows no channel numbers: the conflict notice names the fix. */
import type { JSX } from 'preact';
import { useEffect } from 'preact/hooks';
import type { PowerSnap } from '../api/types';
import { t } from '../i18n';
import { tablet, triangleAlert, unplug } from '../icons';
import { fmtAgo } from '../lib/format';
import { useCommands } from '../lib/power';
import { powerState } from '../store';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Checks, Note } from './Note';
import { Msg } from './Protection';

/* The status dot tone of each link state. */
const TONE: Record<string, '' | 'ok' | 'warn' | 'bad'> = { linked: 'ok', lost: 'bad', binding: 'warn', hello: 'warn' };

/* Returns the link state word, the age of the last message (empty while no Touch is paired), and the dot tone. A Touch that only
 * HTTP reaches (ESP-NOW not linked, an HTTP contact within 180 s) reads as connected over Wi-Fi, with the linked tone. A pairing
 * window keeps its own word, because the word is the only sign of an open window on another browser. */
export function touchSummary(T: PowerSnap['touch']): { word: string; meta: string; tone: '' | 'ok' | 'warn' | 'bad' } {
  /* http: only HTTP reaches the Touch; rx: the age of the last message on the channel that the word names. */
  const http = T.reachable && T.state !== 'linked' && T.state !== 'binding';
  const rx = http ? T.http_last_s : T.last_rx_s;
  return {
    word: t(http ? 'tc_http' : `tc_${T.state}`),
    meta: T.state === 'disabled' && !http ? '' : t('tc_rx', fmtAgo(rx === null ? null : Math.round(rx))),
    tone: http ? 'ok' : TONE[T.state] ?? '',
  };
}

/* The Panda Touch panel. onPending: reports true while a pairing window is open, a Touch command runs, or one failed, so Settings
 * keeps the group open. */
export function TouchLink({ onPending }: { onPending: (on: boolean) => void }): JSX.Element | null {
  /* ps: the power state; C: the command runner. */
  const ps = powerState.value;
  const C = useCommands(JSON.stringify(ps?.power.touch ?? null));
  /* pend: a pairing window is open, or a Touch command runs or failed. */
  const pend = ps?.power.touch.state === 'binding' || !!C.busy.bind || !!C.busy.unbind || !!C.line.bind?.tone || !!C.line.unbind?.tone;
  useEffect(() => {
    onPending(pend);
  }, [pend]);
  if (!ps) return null;
  /* T: the Touch state; s: its word, the age of its last message, and its dot tone. */
  const T = ps.power.touch;
  const s = touchSummary(T);
  return (
    <>
      {/* A conflict states its cause and its fix: the Touch link works only on the Wi-Fi channel. It shows only while HTTP
        * does not reach the Touch either. */}
      {T.channel_conflict && !T.reachable
        ? (
          <Note tone="warn" icon={triangleAlert} title={t('tc_conflict')} body={t('tc_conflict_why')}>
            <Checks items={[t('chk_tc_ap')]} />
          </Note>
        )
        : null}
      {T.persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('tc_persist')} />}
      <div class="panel">
        <div class="row">
          <Icon i={tablet} />
          <div class="grow"><b>{s.word}</b>{s.meta ? <small>{s.meta}</small> : null}{T.error ? <small class="msg bad">{T.error}</small> : null}</div>
          <span class={`dot ${s.tone}`} />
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
      </div>
    </>
  );
}
