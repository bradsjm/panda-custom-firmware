// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The first-use setup flow of a power product. Steps: language, Wi-Fi, Home Assistant (optional), finish. It has no printer step
 * and saves only Wi-Fi, the broker, and setup_done. The shared wizard supplies the step frame, the language and Wi-Fi steps, and
 * the navigation row; this file supplies the Home Assistant step, the finish step, and the navigation rules. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect } from 'preact/hooks';
import { t } from '../i18n';
import { SETUP_STEPS as STEPS, deviceCfg, deviceState, screen } from '../store';
import { saveCfg } from '../api/http';
import { house, info as infoIc, loaderCircle, wifi } from '../icons';
import { checkHa } from '../lib/haCheck';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { Checks } from '../parts/Note';
import { PasswordInput } from '../parts/PasswordInput';
import { SetupWizard, SumRow, setupGo, wifiResult, type SumResult, type WizardNav, type WizardStep } from '../parts/SetupWizard';

/* The setup state that must live while the user is on another tab: the typed broker fields, their edited flag, the busy flags,
 * the broker result line, and the finish error. */
const host = signal('');
const port = signal('');
const user = signal('');
const pass = signal('');
const dirty = signal(false);
const haBusy = signal(false);
const haMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The elapsed seconds of the broker wait against its deadline, or null outside the wait. */
const haWait = signal<{ n: number; of: number } | null>(null);
/* The broker host and port field errors, shown under their fields. */
const hostErr = signal('');
const portErr = signal('');
const finBusy = signal(false);
const finMsg = signal('');

/* Saves the broker with Home Assistant on, then waits up to 15 s for the broker connection. A timeout shows the broker error. */
async function connectHa(): Promise<void> {
  /* o: the broker settings, or the field that failed. */
  const o = checkHa({ host: host.value, port: port.value, user: user.value, pass: pass.value }, true);
  /* A new check replaces the field errors of the last one. */
  hostErr.value = '';
  portErr.value = '';
  if (!('ha' in o)) {
    /* The error shows under the field that failed, which takes the focus. The status line clears, so it does not repeat it. */
    haMsg.value = { text: '', tone: '' };
    (o.field === 'host' ? hostErr : portErr).value = o.error;
    document.getElementById(o.field === 'host' ? 'psHost' : 'psPort')?.focus();
    return;
  }
  haBusy.value = true;
  haMsg.value = { text: t('ha_connecting'), tone: '' };
  try {
    await saveCfg({ ha: o.ha });
  } catch (e) {
    haBusy.value = false;
    haMsg.value = { text: (e as Error).message, tone: 'bad' };
    refocus('psHaGo');
    return;
  }
  dirty.value = false;
  pass.value = '';
  /* ok: the broker connection is up. */
  let ok = false;
  haWait.value = { n: 0, of: 15 };
  for (let i = 0; i < 15 && !ok; i++) {
    await new Promise(r => setTimeout(r, 1000));
    haWait.value = { n: i + 1, of: 15 };
    ok = !!deviceState.value?.ha.connected;
  }
  haWait.value = null;
  haBusy.value = false;
  haMsg.value = ok ? { text: t('ps_ha_ok'), tone: 'ok' } : { text: `${deviceState.value?.ha.error ? t('ha_line_bad', deviceState.value.ha.error.replace(/\.$/, '')) : t('ha_cant')} ${t('ps_ha_later')}`, tone: 'bad' };
  refocus(ok ? 'psNext' : 'psHaGo');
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
  useEffect(() => {
    if (!c || dirty.value) return;
    host.value = c.ha.host;
    port.value = String(c.ha.port);
    user.value = c.ha.user;
  }, [c]);
  if (!c || !s) return null;
  /* W: the Wi-Fi state; wifiRow: the finish Wi-Fi result; broker: the saved broker address. */
  const W = s.wifi;
  const wifiRow = wifiResult(W, c.wifi.ssid);
  const broker = `${c.ha.host}:${c.ha.port}`;
  /* haRow: the finish broker result: off when Home Assistant is off, because the step is optional; ok while connected; bad with the
   * broker error, which the firmware sends in English, as the Connect result line shows it; warn while it connects. */
  const haRow: SumResult = !c.ha.enabled ? { tone: 'off', text: t('ps_ha_off') }
    : s.ha.connected ? { tone: 'ok', text: t('ha_n_ok_t', broker) }
      : s.ha.error ? { tone: 'bad', text: t('sum_bambu_phase', broker, s.ha.error.replace(/\.$/, '')) }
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
            onInput={() => (dirty.value = true)}
            onSubmit={e => {
              e.preventDefault();
              void connectHa();
            }}
          >
            {/* Each label element holds only its field name, as on the other settings forms; the error sits outside it and describes the
              * field. */}
            <div class="field">
              <label class="lbl" for="psHost">{t('ha_host')}</label>
              <input
                type="text"
                id="psHost"
                inputMode="url"
                autoComplete="off"
                placeholder={t('ha_host_ph')}
                aria-describedby="psHostE"
                aria-invalid={hostErr.value ? 'true' : undefined}
                value={host.value}
                onInput={e => {
                  host.value = e.currentTarget.value;
                  hostErr.value = '';
                }}
              />
              <small class="msg bad" id="psHostE" role="alert">{hostErr.value}</small>
            </div>
            {/* The port error spans the pair under both fields and describes the port field. */}
            <div class="pair">
              <div>
                <label class="lbl" for="psPort">{t('port')}</label>
                <input
                  type="number"
                  id="psPort"
                  min={1}
                  max={65535}
                  aria-describedby="psPortE"
                  aria-invalid={portErr.value ? 'true' : undefined}
                  value={port.value}
                  onInput={e => {
                    port.value = e.currentTarget.value;
                    portErr.value = '';
                  }}
                />
              </div>
              <div><label class="lbl" for="psUser">{t('user')}</label><input type="text" id="psUser" autoComplete="off" value={user.value} onInput={e => (user.value = e.currentTarget.value)} /></div>
              <small class="msg bad" id="psPortE" role="alert">{portErr.value}</small>
            </div>
            {/* The label holds only the field name, so the eye button and the keep hint sit outside it. */}
            <div class="field topline">
              <label class="lbl" for="psPass">{t('password')}</label>
              <PasswordInput
                id="psPass"
                value={pass.value}
                onInput={v => (pass.value = v)}
                autocomplete="new-password"
                placeholder={c.ha.password_set ? t('pw_keep') : ''}
                describedBy={c.ha.password_set ? 'psPassH' : undefined}
              />
              {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved broker password. */}
              {c.ha.password_set ? <small class="hint fieldhint" id="psPassH">{t('pw_keep_h')}</small> : null}
            </div>
            <div class="btns topline">
              <button class="btn primary" type="submit" id="psHaGo" disabled={haBusy.value}>
                {haBusy.value ? <Icon i={loaderCircle} spin /> : null}
                <span>{haBusy.value ? t('connecting') : t('connect')}</span>
              </button>
              {/* The status region speaks the wait start with its time limit, then the result. The counter sits outside it. */}
              <span class={`msg${haMsg.value.tone ? ' ' + haMsg.value.tone : ''}`} role="status">
                {haMsg.value.text}
                {haWait.value ? <span class="vh"> {t('wait_limit', haWait.value.of)}</span> : null}
              </span>
              {haWait.value ? <span class="msg secs" aria-hidden="true">{t('wait_secs', haWait.value.n, haWait.value.of)}</span> : null}
            </div>
            {/* A broker failure shows the documented causes under its status line, collapsed so the failure text and Connect stay first. */}
            {haMsg.value.tone === 'bad' ? <Checks items={[t('chk_ha_addr'), t('chk_ha_run'), t('chk_ha_user'), t('chk_ha_lan')]} /> : null}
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
      wifiMounted={screen.value === 'setup'}
      nextId="psNext"
      nav={nav}
      steps={steps}
    />
  );
}
