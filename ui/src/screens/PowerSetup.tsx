/* The first-use setup flow of a power product. Steps: language, Wi-Fi, Home Assistant (optional), finish. It has no printer step
 * and saves only Wi-Fi, the broker, and setup_done. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import { SETUP_STEPS as STEPS, deviceCfg, deviceState, screen, setupStep } from '../store';
import { saveCfg } from '../api/http';
import { chevronLeft, chevronRight, circleCheck, house, info as infoIc, loaderCircle, wifi } from '../icons';
import { checkHa } from '../lib/haCheck';
import { HostLink } from '../parts/HostLink';
import { Icon } from '../parts/Icon';
import { PasswordInput } from '../parts/PasswordInput';
import { WifiPicker, joiningSsid } from '../parts/WifiPicker';

/* The setup state that must live while the user is on another tab: the typed broker fields, their edited flag, the busy flags,
 * the broker result line, the saved flags, and the finish error. */
const host = signal('');
const port = signal('');
const user = signal('');
const pass = signal('');
const dirty = signal(false);
const haBusy = signal(false);
const haMsg = signal<{ text: string; tone: '' | 'ok' | 'bad' }>({ text: '', tone: '' });
/* The broker host and port field errors, shown under their fields. */
const hostErr = signal('');
const portErr = signal('');
const wifiSaved = signal(false);
const finBusy = signal(false);
const finMsg = signal('');
/* The reduced-motion query: a focus scroll is instant with it. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');

/* Goes to a setup step, clamped to the four steps. */
function suGo(n: number): void {
  setupStep.value = Math.max(1, Math.min(STEPS, n));
}

/* Marks the Wi-Fi as saved after a join reaches the picked network, then moves the focus to Next and scrolls it into view, as the
 * light setup does. A join result from a step that the user already left moves no focus. */
function joined(): void {
  wifiSaved.value = true;
  if (setupStep.value !== 2) return;
  requestAnimationFrame(() => {
    /* next: the forward button of the navigation row. */
    const next = document.getElementById('psNext');
    if (!next) return;
    next.focus({ preventScroll: true });
    next.scrollIntoView({ block: 'nearest', behavior: RM.matches ? 'instant' : 'smooth' });
  });
}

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
  for (let i = 0; i < 15 && !ok; i++) {
    await new Promise(r => setTimeout(r, 1000));
    ok = !!deviceState.value?.ha.connected;
  }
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
  /* step: the shown step; c, s: the core settings and state documents; shown: the step that the title focus last followed. */
  const step = setupStep.value;
  const c = deviceCfg.value, s = deviceState.value;
  const shown = useRef(step);
  useEffect(() => {
    /* moved: true when the step changed while setup was already showing. Opening setup does not take the focus. */
    const moved = shown.current !== step && screen.value === 'setup';
    shown.current = step;
    if (!moved) return;
    (document.querySelector(`[data-pstep="${step}"] h1`) as HTMLElement | null)?.focus();
    scrollTo(0, 0);
  }, [step]);
  useEffect(() => {
    if (!c || dirty.value) return;
    host.value = c.ha.host;
    port.value = String(c.ha.port);
    user.value = c.ha.user;
  }, [c]);
  if (!c || !s) return null;
  /* W: the Wi-Fi state; haText: the broker summary. */
  const W = s.wifi;
  const haText = !c.ha.enabled ? t('ps_ha_off') : s.ha.connected ? t('ha_n_ok_t', `${c.ha.host}:${c.ha.port}`) : t('ps_ha_wait');
  /* next: the label of the forward button. */
  const next = step === STEPS ? 'ps_finish' : (step === 2 && !W.configured && !wifiSaved.value) || (step === 3 && !s.ha.connected) ? 'skip' : 'next';
  /* stepno: the step line of every step. */
  const stepno = <p class="stepno">{t('step_of', step, STEPS)}</p>;
  return (
    <section class="screen" data-screen="setup" aria-labelledby="h-psetup" hidden={screen.value !== 'setup'}>
      <div class="setup">
        <div data-pstep="1" hidden={step !== 1}>
          {stepno}
          <h1 id="h-psetup" tabIndex={-1}>{t('su1_title')}</h1>
          <div class="big2" role="group" aria-label={t('language')}>
            {(['en', 'zh'] as const).map(l => (
              <button key={l} type="button" lang={l} aria-pressed={lang.value === l} onClick={() => { setLang(l, true); setTimeout(() => suGo(2), 250); }}>
                {l === 'en' ? 'English' : '中文'}
              </button>
            ))}
          </div>
        </div>
        <div data-pstep="2" hidden={step !== 2}>
          {stepno}
          <h1 tabIndex={-1}>{t('su2_title')}</h1>
          <p class="lead">{t('ps_wifi_lead')}</p>
          {W.connected && !joiningSsid.su.value
            ? (
              <div class="note ok" role="status">
                <Icon i={circleCheck} />
                <div><p><b>{t('wifi_now', W.ssid)}</b></p><p>{t('wifi_now_p', W.ip)}</p></div>
              </div>
            )
            : null}
          {screen.value === 'setup' ? <WifiPicker id="su" onJoined={joined} /> : null}
        </div>
        <div data-pstep="3" hidden={step !== 3}>
          {stepno}
          <h1 tabIndex={-1}>{t('nav_ha')}</h1>
          <p class="lead">{t('ps_ha_lead')}</p>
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
              <span class={`msg${haMsg.value.tone ? ' ' + haMsg.value.tone : ''}`} role="status">{haMsg.value.text}</span>
            </div>
          </form>
        </div>
        <div data-pstep="4" hidden={step !== 4}>
          {stepno}
          <h1 tabIndex={-1}>{t('su4_title')}</h1>
          <p class="lead">{t('su4_open')} <HostLink /></p>
          <div class="panel">
            <div class="row"><Icon i={wifi} /><div class="grow">{t('wifi')}</div><span class="val">{W.connected ? W.ssid : c.wifi.ssid || t('wifi_none')}</span></div>
            <div class="row"><Icon i={house} /><div class="grow">{t('nav_ha')}</div><span class="val">{haText}</span></div>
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
        </div>
        <div class="navrow">
          <button class="btn" type="button" style={{ visibility: step === 1 ? 'hidden' : undefined }} onClick={() => suGo(step - 1)}>
            <Icon i={chevronLeft} /><span>{t('back')}</span>
          </button>
          <button
            class="btn primary"
            type="button"
            id="psNext"
            disabled={finBusy.value}
            onClick={async () => {
              if (step < STEPS) {
                suGo(step + 1);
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
            }}
          >
            <span>{finBusy.value ? t('saving') : t(next)}</span>
            <Icon i={chevronRight} />
          </button>
        </div>
      </div>
    </section>
  );
}
