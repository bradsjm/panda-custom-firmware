/* The Home Assistant page: the connection note, the broker form, the printer-status automation, and the entities. */
import type { JSX, TargetedSubmitEvent } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t } from '../i18n';
import { cfg, features, screen, st } from '../store';
import { saveCfg } from '../api/http';
import { isPrinterSource, type Settings, type State } from '../api/types';
import { cable, circleAlert, circleCheck, eyeOff, house, info, loaderCircle, tag } from '../icons';
import { lastUpdate, fmtLeft } from '../lib/format';
import { checkHa } from '../lib/haCheck';
import { Automation, Topic } from '../parts/Automation';
import { Icon } from '../parts/Icon';
import { Note } from '../parts/Note';
import { PasswordInput } from '../parts/PasswordInput';
import { toast } from '../parts/Toast';

/* Kinds of entities that Home Assistant discovery creates. */
type EntKind = 'light' | 'select' | 'number' | 'switch' | 'sensor';
/* Names of the entities that Home Assistant discovery creates. */
type EntName = 'e_light' | 'e_mode' | 'e_idle_music' | 'e_speed' | 'e_logo' | 'e_logo_speed' | 'e_standby' | 'e_reverse' | 'e_pstate' | 'e_progress' | 'e_remaining' | 'e_stage';
/* The status line under the Save button: text and tone. */
type Msg = { text: string; tone: '' | 'ok' | 'bad' };

/* Entities that HA discovery creates (API.md), with a function that returns the current value.
 * only limits an entity to the standalone bar (source none) or to a bar with a printer source. The DDP receiver has neither.
 * need limits an entity to a product with audio or with a logo light. */
const ENTS: { kind: EntKind; name: EntName; only?: 'standalone' | 'connected'; need?: 'audio' | 'logo'; value: (s: State, c: Settings) => string | number }[] = [
  { kind: 'light', name: 'e_light', value: (s, c) => (s.light.power ? `${t('on')} · ${c.light.brightness}%` : t('off')) },
  { kind: 'select', name: 'e_mode', only: 'standalone', need: 'audio', value: (_s, c) => t(c.light.mode === 'music' ? 'mode_music' : 'mode_manual') },
  { kind: 'switch', name: 'e_idle_music', only: 'connected', need: 'audio', value: (_s, c) => t(c.light.idle_music ? 'on' : 'off') },
  { kind: 'number', name: 'e_speed', value: (_s, c) => (c.light.mode === 'music' && c.light.music ? c.light.music.speed : c.light.manual.speed) },
  { kind: 'light', name: 'e_logo', need: 'logo', value: (_s, c) => (c.light.logo?.power ? `${t('on')} · ${c.light.logo.brightness}%` : t('off')) },
  { kind: 'number', name: 'e_logo_speed', need: 'logo', value: (_s, c) => c.light.logo?.speed ?? t('unknown') },
  { kind: 'number', name: 'e_standby', value: (_s, c) => (c.light.standby_min ? t('min', c.light.standby_min) : t('never')) },
  { kind: 'switch', name: 'e_reverse', value: (_s, c) => t(c.light.reverse ? 'on' : 'off') },
  { kind: 'sensor', name: 'e_pstate', value: s => t(`ph_${s.printer.phase}`) },
  { kind: 'sensor', name: 'e_progress', value: s => (s.printer.progress === null ? t('unknown') : s.printer.progress + ' %') },
  { kind: 'sensor', name: 'e_remaining', value: s => (s.printer.remaining_min === null ? t('unknown') : fmtLeft(s.printer.remaining_min)) },
  { kind: 'sensor', name: 'e_stage', value: s => s.printer.stage_text || t('unknown') },
];

/* The Home Assistant page. */
export function HomeAssistant(): JSX.Element | null {
  /* en: the enable switch; disc: the discovery switch; host, port, user, pass: the broker fields. */
  const [en, setEn] = useState(false);
  const [disc, setDisc] = useState(false);
  const [host, setHost] = useState('');
  const [port, setPort] = useState('');
  const [user, setUser] = useState('');
  const [pass, setPass] = useState('');
  /* dirty: true after an edit, so a settings reload does not overwrite it; busy: true while the save runs. */
  const [dirty, setDirty] = useState(false);
  const [busy, setBusy] = useState(false);
  /* hostErr: the inline host error; portBad: true when the port is marked invalid; m: the status line. */
  const [hostErr, setHostErr] = useState('');
  const [portBad, setPortBad] = useState(false);
  const [m, setM] = useState<Msg>({ text: '', tone: '' });
  /* hostRef, portRef: the fields that get focus after an error. */
  const hostRef = useRef<HTMLInputElement>(null);
  const portRef = useRef<HTMLInputElement>(null);

  /* Fills the HA form from the settings. The caller skips it while the user edits the form. */
  function fill(): void {
    /* c: the settings document. */
    const c = cfg.value;
    if (!c) return;
    setEn(c.ha.enabled);
    setHost(c.ha.host);
    setPort(String(c.ha.port));
    setUser(c.ha.user);
    setPass('');
    setDisc(c.ha.discovery);
  }

  useEffect(() => {
    if (cfg.value && !dirty) fill();
  }, [cfg.value]);

  /* Saves the broker settings. */
  async function save(e: TargetedSubmitEvent<HTMLFormElement>): Promise<void> {
    e.preventDefault();
    /* r: the check answer. */
    const r = checkHa({ host, port, user, pass }, en);
    if ('field' in r && r.field === 'host') {
      setHostErr(r.error);
      hostRef.current?.focus();
      return;
    }
    if (en) setHostErr('');
    if ('field' in r) {
      toast(t('port_bad'));
      setPortBad(true);
      portRef.current?.focus();
      return;
    }
    setPortBad(false);
    setBusy(true);
    try {
      await saveCfg({ ha: { ...r.ha, discovery: disc } });
      setDirty(false);
      fill();
      setM({ text: t(r.ha.enabled ? 'ha_saved_on' : 'saved'), tone: 'ok' });
    } catch (err) {
      setM({ text: (err as Error).message, tone: 'bad' });
    }
    setBusy(false);
  }

  /* s, c: the state and settings documents. */
  const s = st.value, c = cfg.value;
  if (!s || !c) return null;
  /* broker: the broker address with port; age: the age of the last printer status; srcText: the source line. */
  const broker = `${c.ha.host}:${c.ha.port}`;
  const age = s.printer.link === 'live' ? lastUpdate(s.printer.age_s) : t('lh_offline');
  const srcText = t(c.source === 'ha' ? 'ha_src_used' : c.source === 'bambu' ? 'ha_src_bambu' : c.source === 'ddp' ? 'ha_src_ddp' : 'ha_src_none');
  /* ents: the entities that discovery creates for this source and product: the mode select only with none, the idle music switch
   * only with a printer source, both only with audio, and the logo entities only with a logo light. */
  const ents = ENTS.filter(e => (!e.only || (e.only === 'standalone' ? c.source === 'none' : isPrinterSource(c.source)))
    && (!e.need || features.value[e.need]));
  return (
    <section class="screen" data-screen="ha" aria-labelledby="h-ha" hidden={screen.value !== 'ha'}>
      <h1 id="h-ha">{t('nav_ha')}</h1>
      <div id="haNote">
        {!c.ha.enabled
          ? (
            <div class="note info">
              <Icon i={info} />
              <div><p><b>{t('ha_n_off_t')}</b></p><p>{t('ha_n_off_p')}</p></div>
            </div>
          )
          : s.ha.connected
            ? <Note tone="ok" icon={circleCheck} title={t('ha_n_ok_t', broker)} body={c.ha.discovery ? t('ha_n_ok_p', ents.length) : t('ha_n_ok_nodisc')} />
            : s.ha.error
              ? <Note tone="bad" icon={circleAlert} title={t('ha_n_bad_t')} body={`${s.ha.error.replace(/\.$/, '')}. ${t('ha_n_bad_p')}`} />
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
          onInput={() => setDirty(true)}
          onChange={() => setDirty(true)}
          onSubmit={save}
        >
          <div class="row">
            <Icon i={house} />
            <div class="grow"><b id="haEnL">{t('ha_enable')}</b><small>{t('ha_enable_hint')}</small></div>
            <input
              type="checkbox"
              role="switch"
              id="haEn"
              aria-labelledby="haEnL"
              checked={en}
              onChange={e => setEn(e.currentTarget.checked)}
            />
          </div>
          <label class="field" style={{ 'border-top': '1px solid var(--line)' }}>
            <span>{t('ha_host')}</span>
            <input
              type="text"
              id="haHost"
              inputMode="url"
              autoComplete="off"
              placeholder={t('ha_host_ph')}
              aria-describedby="haHostE"
              aria-invalid={hostErr ? 'true' : undefined}
              ref={hostRef}
              value={host}
              onInput={e => setHost(e.currentTarget.value)}
            />
            <small class="msg bad" id="haHostE" role="alert">{hostErr}</small>
          </label>
          <div class="pair">
            <label>
              <span class="lbl">{t('port')}</span>
              <input
                type="number"
                id="haPort"
                min={1}
                max={65535}
                aria-invalid={portBad ? 'true' : undefined}
                ref={portRef}
                value={port}
                onInput={e => setPort(e.currentTarget.value)}
              />
            </label>
            <label>
              <span class="lbl">{t('user')}</span>
              <input type="text" id="haUser" autoComplete="off" value={user} onInput={e => setUser(e.currentTarget.value)} />
            </label>
          </div>
          <label class="field" style={{ 'border-top': '1px solid var(--line)' }}>
            <span>{t('password')}</span>
            <PasswordInput
              id="haPass"
              autocomplete="new-password"
              placeholder={c.ha.password_set ? t('pw_keep') : ''}
              value={pass}
              onInput={setPass}
            />
          </label>
          <div class="row">
            <div class="grow"><b id="haDiscL">{t('ha_disc')}</b><small>{t('ha_disc_hint')}</small></div>
            <input
              type="checkbox"
              role="switch"
              id="haDisc"
              aria-labelledby="haDiscL"
              checked={disc}
              onChange={e => setDisc(e.currentTarget.checked)}
            />
          </div>
          <div class="row" data-adv-only="">
            <Icon i={tag} />
            <div class="grow"><b>{t('ha_base')}</b><small class="mono" id="haBase">{s.ha.base || t('unknown')}</small></div>
          </div>
          <div class="row" data-adv-only="" id="haSrcRow" hidden={c.source === 'ha'}>
            <Icon i={cable} />
            <div class="grow"><b>{t('ha_src_title')}</b><small id="haSrcTxt">{srcText}</small></div>
            <a class="btn sm" href="#device">{t('change')}</a>
          </div>
          <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
            <button class="btn primary" type="submit" id="haSave" disabled={busy}>
              {busy ? <Icon i={loaderCircle} spin /> : null}
              <span>{busy ? t('saving') : t('save')}</span>
            </button>
            <span class={'msg' + (m.tone ? ' ' + m.tone : '')} id="haMsg" role="status">{m.text}</span>
          </div>
        </form>
      </div>
      <div class="group" id="haInput" hidden={c.source !== 'ha'}>
        <h2>{t('ha_src_title')}</h2>
        <div class="panel">
          <p class="helptext">{t('ha_src_help')}</p>
          <div class="row">
            <div class="grow"><b>{t('topic')}</b><Topic /></div>
            <span class="val" id="haAge">{age}</span>
          </div>
          <Automation />
        </div>
      </div>
      <div class="group">
        <h2>{t('ha_sees')}</h2>
        <div class="panel" id="haEnts">
          {c.ha.discovery
            ? (
              <ul class="ents">
                {ents.map(e => (
                  <li key={e.name}>
                    <span class="kind">{t(`k_${e.kind}`)}</span>
                    {/* A ring product names its main light the ring; without audio the effect speed applies to custom color only. */}
                    <b>{t(e.name === 'e_light' && features.value.ring ? 'ring' : e.name)}</b>
                    <span class="v">{s.ha.connected ? e.value(s, c) : ''}</span>
                    <span class="hint">{t(e.name === 'e_speed' && !features.value.audio ? 'e_speed_h_manual' : `${e.name}_h`)}</span>
                  </li>
                ))}
              </ul>
            )
            : (
              <div class="empty" style={{ 'padding': '24px' }}>
                <Icon i={eyeOff} />
                <h2 style={{ 'font-size': '18px' }}>{t('disc_off_t')}</h2>
                <p style={{ 'margin-bottom': '0' }}>{t('disc_off_p')}</p>
              </div>
            )}
        </div>
      </div>
    </section>
  );
}
