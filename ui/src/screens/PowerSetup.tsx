// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The first-use setup flow of a power product. Steps: language, Wi-Fi, Home Assistant (optional), finish. It has no printer step
 * and saves only Wi-Fi, the broker, and setup_done. The shared wizard supplies the step frame, the language and Wi-Fi steps, and
 * the navigation row; this file supplies the Home Assistant step, the finish step, and the navigation rules. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { t } from '../i18n';
import { SETUP_STEPS as STEPS, deviceCfg, deviceState } from '../store';
import { saveCfg } from '../api/http';
import { house, info as infoIc, wifi } from '../icons';
import { useDraft } from '../lib/draft';
import { haErrText } from '../lib/fwError';
import { checkHa } from '../lib/haCheck';
import { BrokerFields, ConnectRow, brokerFail, brokerVals, waitUntil, type BrokerErr, type BrokerVals, type Line, type Wait } from '../parts/HaBroker';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { SetupWizard, SumRow, setupGo, wifiResult, type SumResult, type WizardNav, type WizardStep } from '../parts/SetupWizard';

/* The setup state that must live while the user is on another tab: the busy flags, the broker field errors, the broker result
 * line, the broker wait, and the finish error. The typed broker fields are a draft (lib/draft.ts). */
const haBusy = signal(false);
const haMsg = signal<Line>({ text: () => '', tone: '' });
/* The elapsed seconds of the broker wait against its deadline, or null outside the wait. */
const haWait = signal<Wait | null>(null);
/* The broker host and port field errors, shown under their fields. */
const haErr = signal<BrokerErr>({ host: '', port: '' });
const finBusy = signal(false);
const finMsg = signal('');

/* Saves the broker with Home Assistant on, then waits up to 15 s for the broker connection. A timeout shows the broker error.
 * v: the typed broker values; done: drops the draft after the save, which also clears the typed password. */
async function connectHa(v: BrokerVals, done: () => void): Promise<void> {
  /* o: the broker settings, or the field that failed. */
  const o = checkHa(v, true);
  /* A new check replaces the field errors of the last one. */
  haErr.value = { host: '', port: '' };
  if (!('ha' in o)) {
    /* The error shows under the field that failed, which takes the focus. The status line clears, so it does not repeat it. */
    haMsg.value = { text: () => '', tone: '' };
    haErr.value = { host: o.field === 'host' ? o.error : '', port: o.field === 'port' ? o.error : '' };
    document.getElementById(o.field === 'host' ? 'psHost' : 'psPort')?.focus();
    return;
  }
  haBusy.value = true;
  haMsg.value = { text: () => t('ha_connecting'), tone: '' };
  try {
    await saveCfg({ ha: o.ha });
  } catch (e) {
    haBusy.value = false;
    /* msg: the request error of the failed save. */
    const msg = (e as Error).message;
    haMsg.value = { text: () => msg, tone: 'bad' };
    refocus('psGo');
    return;
  }
  done();
  /* ok: the broker connection is up; herr: the broker error at the end of the wait. */
  const ok = await waitUntil(15, () => !!deviceState.value?.ha.connected, w => (haWait.value = w));
  const herr = deviceState.value?.ha.error;
  haBusy.value = false;
  haMsg.value = ok ? { text: () => t('ps_ha_ok'), tone: 'ok' } : { text: () => `${brokerFail(herr)} ${t('ps_ha_later')}`, tone: 'bad' };
  refocus(ok ? 'psNext' : 'psGo');
}

/* Gives the focus back after Connect: the busy button was disabled, so the focus fell to the page body. A success moves it to
 * Next and a failure to Connect, as the light setup does after a bind; a focus that the user moved elsewhere stays. */
function refocus(id: string): void {
  requestAnimationFrame(() => {
    if (document.activeElement === document.body) document.getElementById(id)?.focus();
  });
}

/* The setup page of a power product. */
export function PowerSetup(): JSX.Element | null {
  /* c, s: the core settings and state documents. */
  const c = deviceCfg.value, s = deviceState.value;
  if (!c || !s) return null;
  /* dr: the draft of the broker fields. */
  const dr = useDraft('psHa', brokerVals(c));
  /* W: the Wi-Fi state; wifiRow: the finish Wi-Fi result; broker: the saved broker address. */
  const W = s.wifi;
  const wifiRow = wifiResult(W, c.wifi.ssid);
  const broker = `${c.ha.host}:${c.ha.port}`;
  /* haRow: the finish broker result: off when Home Assistant is off, because the step is optional; ok while connected; bad with the
   * broker error in the UI words, as the Connect result line and the light setup show it; warn while it connects. */
  const haRow: SumResult = !c.ha.enabled ? { tone: 'off', text: t('ps_ha_off') }
    : s.ha.connected ? { tone: 'ok', text: t('ha_n_ok_t', broker) }
      : s.ha.error ? { tone: 'bad', text: t('sum_bambu_phase', broker, haErrText(s.ha.error)) }
        : { tone: 'warn', text: t('ps_ha_wait') };
  /* done: no finish row is incomplete or failed; failed: a finish row failed, so its Fix connection leads and Finish turns into a
   * text link. */
  const done = [wifiRow, haRow].every(r => r.tone === 'ok' || r.tone === 'off');
  const failed = wifiRow.tone === 'bad' || haRow.tone === 'bad';
  /* nav: the navigation of one setup step. The power rules hide Next and offer Continue without Wi-Fi or Continue without Home
   * Assistant while that step is incomplete, label the finish step ps_finish, and save setup_done on the finish step. */
  const nav = (n: number): WizardNav => ({
    skip: n === 2 && wifiRow.tone !== 'ok' ? { id: 'psSkipWifi', label: t('su_skip_wifi'), hint: t('su_wifi_later_h'), onClick: () => setupGo(3) }
      : n === 3 && !s.ha.connected ? { id: 'psSkipHa', label: t('ps_skip_ha'), onClick: () => setupGo(4) }
        : undefined,
    next: {
      label: finBusy.value ? t('saving') : n === STEPS ? t('ps_finish') : t('next'),
      hidden: (n === 2 && wifiRow.tone !== 'ok') || (n === 3 && !s.ha.connected),
      link: n === STEPS && failed,
      primary: true,
      disabled: finBusy.value,
      onClick: async () => {
        if (n < STEPS) {
          setupGo(n + 1);
          return;
        }
        finBusy.value = true;
        finMsg.value = '';
        try {
          await saveCfg({ device: { setup_done: true } });
          location.hash = '#power';
        } catch (e) {
          finMsg.value = (e as Error).message;
        }
        finBusy.value = false;
      },
    },
  });
  /* steps: the two power steps, the broker and the finish summary. */
  const steps: [WizardStep, WizardStep] = [
    {
      heading: { title: t('nav_ha'), lead: t('ps_ha_lead') },
      body: (
        <>
          <form
            class="panel"
            id="psHaForm"
            noValidate
            onSubmit={e => {
              e.preventDefault();
              void connectHa(dr.d, dr.reset);
            }}
          >
            <BrokerFields
              idp="ps"
              v={dr.d}
              set={dr.set}
              err={haErr.value}
              clearErr={f => (haErr.value = { ...haErr.value, [f]: '' })}
              passSet={c.ha.password_set}
            />
            <ConnectRow idp="ps" busy={haBusy.value} primary line={haMsg.value} wait={haWait.value} />
          </form>
        </>
      ),
    },
    {
      heading: {
        title: t(done ? 'su4_title' : 'su4_title_bad'),
        lead: <>{failed ? <>{t('sum_lead_bad')} </> : null}{t('su4_open')} <HostLink />{W.connected && W.ip ? <> · <a class="mono" href={`http://${W.ip}/`}>{`http://${W.ip}/`}</a></> : null}</>,
      },
      body: (
        <>
          <div class="panel">
            <SumRow id="psSumWifi" icon={wifi} label={t('wifi')} row={wifiRow} step={2} />
            <SumRow id="psSumHa" icon={house} label={t('nav_ha')} row={haRow} step={3} />
          </div>
          {W.ap_on && W.connected
            ? (
              <div class="note info" style={{ 'margin-top': '16px' }}>
                <Icon i={infoIc} />
                <div><p>{t('ps_ap_p', W.ip)}</p></div>
              </div>
            )
            : null}
          <p class="msg bad" role="alert" style={{ 'margin-top': '12px' }}>{finMsg.value}</p>
        </>
      ),
    },
  ];
  return (
    <SetupWizard
      stepMark="pstep"
      labelledBy={() => 'h-psetup'}
      language={{ titleId: 'h-psetup', title: t('su1_title') }}
      wifi={{ title: t('su2_title'), lead: t('ps_wifi_lead') }}
      nextId="psNext"
      nav={nav}
      steps={steps}
    />
  );
}
