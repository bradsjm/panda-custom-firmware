// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Home Assistant page: the connection note, the broker form, the printer-status automation of a light product, and the entities. */
import type { JSX, TargetedSubmitEvent } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cfg, deviceCfg, deviceState, linkDevSection, powerCfg, st } from '../store';
import { saveCfg } from '../api/http';
import { cable, circleAlert, circleCheck, eyeOff, house, info, loaderCircle, tag } from '../icons';
import { useDraft } from '../lib/draft';
import { lastUpdate } from '../lib/format';
import { haErrText } from '../lib/fwError';
import { checkHa } from '../lib/haCheck';
import { Automation, Topic } from '../parts/Automation';
import { BrokerFields, brokerFail, brokerVals, type BrokerErr } from '../parts/HaBroker';
import { HeaterEnts, LightEnts, PowerEnts, heaterEntN, lightEnts, powerEntN } from '../parts/HaEntities';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { SaveLine } from '../parts/SaveLine';
import { Section } from '../parts/Section';

/* A failed save request on the status line: text and tone. */
type Msg = { text: string; tone: '' | 'ok' | 'bad' };
/* The broker state after a successful save. on: true when the save left Home Assistant on; pre: the broker state key at the save;
 * settled: true once the broker state differs from pre or the settle time has passed, so the line trusts the live state. */
type Track = { on: boolean; pre: string; settled: boolean };

/* Time in ms after a save before the line trusts a broker state that has not changed, for a save that needs no reconnect. */
const SETTLE_MS = 10000;

/* The Home Assistant page. */
export function HomeAssistant(): JSX.Element | null {
  /* busy: true while the save runs; err: the inline host and port errors; m: the status line. */
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState<BrokerErr>({ host: '', port: '' });
  const [m, setM] = useState<Msg>({ text: '', tone: '' });
  /* entsOpen: the collapsed entity list of a power or heater product is open. */
  const [entsOpen, setEntsOpen] = useState(false);
  /* track: the broker state after the last successful save, or null when the line has nothing to follow. */
  const [track, setTrack] = useState<Track | null>(null);
  /* haKey: the broker state as one comparable string. The old state can show for a moment after a save, until the broker task
   * restarts, so the line shows Connecting until this key changes. */
  const haKey = deviceState.value ? `${deviceState.value.ha.connected}|${deviceState.value.ha.error}` : '';
  useEffect(() => {
    if (track && !track.settled && haKey !== track.pre) setTrack({ ...track, settled: true });
  }, [haKey, track]);
  /* Trusts the live broker state after the settle time, for a save that changes nothing the broker task reacts to. */
  useEffect(() => {
    if (!track || track.settled) return;
    /* timer: the settle timer. */
    const timer = setTimeout(() => setTrack(p => (p ? { ...p, settled: true } : p)), SETTLE_MS);
    return () => clearTimeout(timer);
  }, [track]);

  /* Clears the line of the past save on an edit, because it no longer describes the form. */
  function edited(): void {
    setTrack(null);
    if (m.text) setM({ text: '', tone: '' });
  }

  /* Clears the line on a change event of a switch only. A text field also fires change when it loses the focus after an edit; that
   * is no new edit, because its input events already counted, and after a save with the Enter key it cleared the line. */
  function editedChange(e: Event): void {
    if ((e.target as HTMLInputElement).type === 'checkbox') edited();
  }

  /* s, c: the core state and settings documents; ls, lc: the light views; pc: the power settings view. */
  const s = deviceState.value, c = deviceCfg.value;
  const ls = st.value, lc = cfg.value, pc = powerCfg.value;
  if (!s || !c) return null;
  /* dr: the draft of the form: the enable and discovery switches and the broker fields. An empty password keeps the saved one, so
   * only a typed password is a change. */
  const dr = useDraft('ha', { en: c.ha.enabled, disc: c.ha.discovery, ...brokerVals(c) });
  const d = dr.d;

  /* Restores the saved settings into the form, clears its errors, and moves the focus to the first switch, since Discard hides. */
  function discard(): void {
    dr.reset();
    setErr({ host: '', port: '' });
    setM({ text: '', tone: '' });
    setTrack(null);
    document.getElementById('haEn')?.focus();
  }

  /* Saves the broker settings. A field error shows under its field, which takes the focus, and the save stops. */
  async function save(e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> {
    e.preventDefault();
    /* r: the check answer. */
    const r = checkHa(d, d.en);
    setErr({ host: 'field' in r && r.field === 'host' ? r.error : '', port: 'field' in r && r.field === 'port' ? r.error : '' });
    if ('field' in r) {
      document.getElementById(r.field === 'host' ? 'haHost' : 'haPort')?.focus();
      return;
    }
    setBusy(true);
    setM({ text: '', tone: '' });
    /* pre: the broker state key before the save. */
    const pre = haKey;
    try {
      await saveCfg({ ha: { ...r.ha, discovery: d.disc } });
      dr.reset();
      setTrack({ on: r.ha.enabled, pre, settled: false });
    } catch (x) {
      setTrack(null);
      setM({ text: (x as Error).message, tone: 'bad' });
    }
    setBusy(false);
  }
  /* broker: the broker address with port; age: the age of the last printer status; srcText: the source line. */
  const broker = `${c.ha.host}:${c.ha.port}`;
  const age = __PD_FAMILY__ === 'light' && ls ? (ls.printer.link === 'live' ? lastUpdate(ls.printer.age_s) : t('lh_offline')) : '';
  const srcText = __PD_FAMILY__ === 'light' && lc ? t(lc.source === 'ha' ? 'ha_src_used' : lc.source === 'bambu' ? 'ha_src_bambu' : lc.source === 'ddp' ? 'ha_src_ddp' : 'ha_src_none') : '';
  /* line: the status line beside Save. A failed save request shows its error. After a save, the line follows the live broker
   * state: a neutral Connecting line with a spinner, the green Connected line only for a confirmed connection, and the broker
   * error in the bad tone, as the cause and the broker error. A save that turns Home Assistant off shows a neutral Saved line. */
  const line: { text: string; tone: '' | 'ok' | 'bad'; spin: boolean } = m.text
    ? { ...m, spin: false }
    : !track
      ? { text: '', tone: '', spin: false }
      : !track.on
        ? { text: t('ha_saved_off'), tone: '', spin: false }
        : track.settled && s.ha.connected
          ? { text: t('ha_n_ok_t', broker), tone: 'ok', spin: false }
          : track.settled && s.ha.error
            ? { text: brokerFail(s.ha.error), tone: 'bad', spin: false }
            : { text: t('ha_n_conn', broker), tone: '', spin: true };
  /* brokerBad: true when the line shows a broker error after a save, so the What to check list shows under the save line too,
   * next to the cause; a failed save request is no broker problem and gets no list. */
  const brokerBad = !m.text && line.tone === 'bad';
  /* n: the number of discovered entities. */
  const n = __PD_FAMILY__ === 'power' ? powerEntN() : __PD_FAMILY__ === 'heater' ? heaterEntN() : lightEnts().length;
  return (
    <section class="screen" data-screen="ha" aria-labelledby="h-ha">
      <h1 id="h-ha">{t('nav_ha')}</h1>
      <div id="haNote">
        {!c.ha.enabled
          ? (
            <div class="note info">
              <Icon i={info} />
              <div><p><b>{t('ha_n_off_t')}</b></p><p>{t(__PD_FAMILY__ === 'heater' ? 'ha_n_off_p_heater' : __PD_FAMILY__ === 'power' ? 'ha_n_off_p_power' : 'ha_n_off_p')}</p></div>
            </div>
          )
          : s.ha.connected
            ? <Note tone="ok" icon={circleCheck} title={t('ha_n_ok_t', broker)} body={c.ha.discovery ? t(pc ? 'ha_n_ok_pp' : 'ha_n_ok_p', n) : t('ha_n_ok_nodisc')} />
            : s.ha.error
              ? (
                /* An unreachable broker or a refused login shows the broker error in the UI words and a collapsed list of checks. The error is a
                 * phrase without an end mark, as in the setup summary, because a fixed period does not suit every language. */
                <Note tone="bad" icon={circleAlert} title={t('ha_n_bad_t')} body={haErrText(s.ha.error)}>
                  <details class="how" id="haHelp">
                    <summary>{t('chk_t')}</summary>
                    <ul>
                      <li>{t('ha_help_1')}</li>
                      <li>{t('ha_help_2')}</li>
                      <li>{t('ha_help_3')}</li>
                    </ul>
                  </details>
                </Note>
              )
              : (
                <div class="note info" role="status">
                  <Icon i={loaderCircle} spin />
                  <div><p><b>{t('ha_n_conn', broker)}</b></p></div>
                </div>
              )}
      </div>
      <div class="group">
        <h2>{t('ha_conn')}</h2>
        <form
          class="panel"
          id="haForm"
          data-form=""
          noValidate
          onInput={edited}
          onChange={editedChange}
          onSubmit={save}
        >
          <div class="row">
            <Icon i={house} />
            <div class="grow"><b id="haEnL">{t('ha_enable')}</b><small>{t('ha_enable_hint')}</small></div>
            {/* The switch reads the input event, which fires before the form's handler: with the change event alone, the form's
              * render between the two events reset the checked state, so the first click after a save did nothing. It reads the
              * change event too, for a web view that fires no input event on a checkbox. */}
            <input
              type="checkbox"
              role="switch"
              id="haEn"
              aria-labelledby="haEnL"
              checked={d.en}
              onInput={e => dr.set({ en: e.currentTarget.checked })}
              onChange={e => dr.set({ en: e.currentTarget.checked })}
            />
          </div>
          {/* An edit of a field clears its error, as in setup: an error kept after the form returns to the saved values would stay,
            * because Save and Discard then hide. */}
          <BrokerFields idp="ha" v={d} set={dr.set} err={err} clearErr={f => setErr(x => ({ ...x, [f]: '' }))} passSet={c.ha.password_set} top />
          <div class="row">
            <div class="grow"><b id="haDiscL">{t('ha_disc')}</b><small>{t('ha_disc_hint')}</small></div>
            {/* The switch reads the input event for the same reason as the enable switch. */}
            <input
              type="checkbox"
              role="switch"
              id="haDisc"
              aria-labelledby="haDiscL"
              checked={d.disc}
              onInput={e => dr.set({ disc: e.currentTarget.checked })}
              onChange={e => dr.set({ disc: e.currentTarget.checked })}
            />
          </div>
          <div class="row">
            <Icon i={tag} />
            <div class="grow"><b>{t('ha_base')}</b><small class="mono" id="haBase">{s.ha.base || t('unknown')}</small></div>
          </div>
          {__PD_FAMILY__ === 'power' && pc
            ? (
              <div class="row">
                <Icon i={cable} />
                <div class="grow"><b>{t('ha_state_topic')}</b><small class="mono">{s.ha.base ? s.ha.base + '/state' : t('unknown')}</small></div>
              </div>
            )
            : null}
          {__PD_FAMILY__ === 'light'
            ? (
              <div class="row" id="haSrcRow" hidden={!lc || lc.source === 'ha'}>
                <Icon i={cable} />
                <div class="grow"><b>{t('ha_src_title')}</b><small id="haSrcTxt">{srcText}</small></div>
                {/* The link opens the Light data source group of the Device settings page. Its name and tooltip name that group, as the
                  * Change link in the source row of the Status page does. */}
                <a class="btn sm" href="#device" aria-label={t('chg_src')} title={t('chg_src')} onClick={e => linkDevSection(e, 'grpSrc')}>{t('change')}</a>
              </div>
            )
            : null}
          <SaveLine id="ha" changed={dr.dirty} moved={dr.moved} busy={busy} onDiscard={discard}>
            <span class={'msg' + (line.tone ? ' ' + line.tone : '')} id="haMsg" role="status">
              {line.spin ? <Icon i={loaderCircle} spin /> : null}{line.text}
            </span>
          </SaveLine>
          {/* A broker error after a save repeats the checks of the top note under the save line, where the cause shows. The list
            * starts collapsed, so the page never opens two lists at once. */}
          {brokerBad ? <Checks items={[t('ha_help_1'), t('ha_help_2'), t('ha_help_3')]} /> : null}
        </form>
      </div>
      {__PD_FAMILY__ === 'light'
        ? (
          <div class="group" id="haInput" hidden={lc?.source !== 'ha'}>
            <h2>{t('ha_src_title')}</h2>
            <div class="panel">
              <p class="helptext">{t('ha_src_help')}</p>
              <div class="row">
                <div class="grow"><b>{t('topic')}</b>{lc ? <Topic /> : null}</div>
                <span class="val" id="haAge">{age}</span>
              </div>
              {lc ? <Automation /> : null}
            </div>
          </div>
        )
        : null}
      {(__PD_FAMILY__ === 'power' || __PD_FAMILY__ === 'heater') && c.ha.discovery
        ? (
          <Section id="grpEnts" icon={house} title={t('ha_sees')} value={t('ha_ents_n', n)} open={entsOpen} onToggle={(_, o) => setEntsOpen(o)}>
            <div class="panel" id="haEnts">
              {__PD_FAMILY__ === 'power' ? <PowerEnts live={s.ha.connected} /> : null}
              {__PD_FAMILY__ === 'heater' ? <HeaterEnts live={s.ha.connected} /> : null}
            </div>
          </Section>
        )
        : (
          <div class="group">
            <h2>{t('ha_sees')}</h2>
            <div class="panel" id="haEnts">
              {__PD_FAMILY__ === 'light' && c.ha.discovery && ls && lc
                ? <LightEnts live={s.ha.connected} />
                : (
                  <div class="empty" style={{ 'padding': '24px' }}>
                    <Icon i={eyeOff} />
                    <h2 style={{ 'font-size': '18px' }}>{t('disc_off_t')}</h2>
                    <p style={{ 'margin-bottom': '0' }}>{t('disc_off_p')}</p>
                  </div>
                )}
            </div>
          </div>
        )}
    </section>
  );
}
