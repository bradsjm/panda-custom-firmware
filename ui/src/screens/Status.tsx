/* The Status page: the notes, the big state panel, the printer rows, and the lifecycle diagram. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useState } from 'preact/hooks';
import { lang, t } from '../i18n';
import { adv, bound, cfg, linkDevSection, features, idleMusic, logAdd, manualMode, musicMode, printerSet, screen, setupStep, st } from '../store';
import { cmd, saveCfg } from '../api/http';
import {
  cable, circleAlert, circleCheck, clock, flame, house, layers, lightbulb, loaderCircle, lock, power, printer, radioReceiver,
  refreshCw, search, thermometer, triangleAlert, wifiOff, x,
} from '../icons';
import { lastUpdate, fmtLeft, modelName } from '../lib/format';
import { connText, linkWord, type ConnText } from '../lib/conn';
import { Icon } from '../parts/Icon';
import { Lifecycle } from '../parts/Lifecycle';
import { Checks, Note } from '../parts/Note';
import { PowerSwitch } from '../parts/PowerSwitch';
import { toast } from '../parts/Toast';
import { pickState } from './PrinterLights';
import { isPrinterSource, type Link, type Phase, type PrinterState, type Source } from '../api/types';

/* Text of the last "Printer moved" event that arrived while the page was open. */
const moved = signal('');

/* Opens the Light data source group of Device settings: a link calls it on click before it navigates to #device. */
const toSrc = (e: MouseEvent): void => linkDevSection(e, 'grpSrc');

/* Returns the link word of a Bambu printer without Advanced: it names a direct or a shared path but not the relay address. */
function plainLink(P: PrinterState, link: Link): string {
  if (link !== 'live') return linkWord(P, link, true);
  return P.relay === 'follow' ? t('l_live_via_any') : linkWord(P, link, true);
}

/* The Connection row: how this device gets printer data, with a link to the followed device and a link to the Light data source
 * settings. The link name says what changes. An empty detail shows no detail line. */
function ConnRow({ c }: { c: Pick<ConnText, 'icon' | 'spin' | 'pre' | 'ip' | 'post' | 'detail'> }): JSX.Element {
  return (
    <div class="row nowrow connrow" id="connRow">
      <Icon i={c.icon} spin={c.spin} />
      <div class="grow">
        <span class="nowlbl">{t('connection')}</span>
        <span class="nowline"><b id="connTitle">{c.pre}{c.ip ? <a href={`http://${c.ip}/`}>{c.ip}</a> : null}{c.post}</b></span>
        {c.detail ? <small id="connDetail">{c.detail}</small> : null}
      </div>
      <a class="btn sm" href="#device" aria-label={t('chg_conn')} title={t('chg_conn')} onClick={toSrc}>{t('change')}</a>
    </div>
  );
}

/* One temperature fact, or nothing when the value is unknown. */
function Temp({ icon, label, v, tg }: { icon: string; label: string; v: number | null; tg: number | null }): JSX.Element | null {
  if (v === null) return null;
  return (
    <div>
      <dt><Icon i={icon} />{label}</dt>
      <dd>{Math.round(v)} °C{tg !== null ? <span>{t('target', Math.round(tg))}</span> : null}</dd>
    </div>
  );
}

/* The big state panel. */
function Hero({ src, link }: { src: Source; link: Link }): JSX.Element {
  /* s: the state document; P: its printer part; ph: the phase; pct: the progress. */
  const s = st.value!;
  const P: PrinterState = s.printer;
  const ph: Phase = P.phase;
  const pct = P.progress;
  if (src === 'none' || src === 'ddp') {
    /* rx: true with the DDP receiver; file, why: the source line and the explanation, which depend on the source and the stream. */
    const rx = src === 'ddp';
    const file = rx ? 'h_ddp_file' : musicMode.value ? 'h_music_file' : 'h_manual_file';
    const why = rx ? (s.light.stream ? 'now_stream_w' : 'now_between_streams_w') : musicMode.value ? 'h_music_p' : 'h_manual_p';
    return (
      <div id="hero" class="panel hero">
        <p class="file">{t(file)}</p>
        <div class="hero-row"><h2>{t(s.light.power ? 'h_manual_on' : 'h_manual_off')}</h2></div>
        <p style={{ color: 'var(--text-2)' }}>{t(why)}</p>
        <div class="btns" style={{ padding: '16px 0 0' }}>
          <a class="btn primary" href="#lights"><Icon i={lightbulb} />{t('h_change_light')}</a>
          <a class="btn" href="#setup" onClick={() => (setupStep.value = 3)}><Icon i={printer} />{t('h_connect')}</a>
        </div>
      </div>
    );
  }
  if (src === 'bambu' && !bound.value) {
    return (
      <div id="hero" class="panel empty">
        <Icon i={printer} />
        <h2>{t('h_none_t')}</h2>
        <p>{t('h_none_p')}</p>
        <a class="btn primary" href="#setup" onClick={() => (setupStep.value = 3)}><Icon i={search} />{t('h_none_go')}</a>
      </div>
    );
  }
  /* known: true when a phase is known; old: the last-known prefix; showJob: progress applies; facts: the fact blocks. */
  const known = ph !== 'unknown';
  const old = link !== 'live' && known ? t('last_known') + ' · ' : '';
  const showJob = ph === 'printing' || ph === 'paused';
  /* sub: the phase line under the state word. */
  const sub: Record<Phase, string> = {
    printing: P.job || '',
    preparing: [P.stage_text || t('sub_prep'), P.job || ''].filter(Boolean).join(' · '),
    paused: [P.layer !== null ? t('sub_paused_at', P.layer) : t('ph_paused'), P.job || ''].filter(Boolean).join(' · '),
    finished: t('sub_finished'),
    idle: t('sub_idle'),
    failed: t('sub_failed'),
    /* A live link waits for its first report; a problem link shows the magenta problem light (pd_light.c); other links show the Idle light. */
    unknown: link === 'live' ? t('sub_unknown') : link === 'offline' || link === 'auth_failed' || link === 'stale' ? t('sub_unknown_problem') : t('sub_unknown_off'),
  };
  /* line: the plain text under the state word. */
  const line = P.error
    ? old + (P.print_error ? t('sub_err_code', P.print_error.toString(16).toUpperCase().padStart(8, '0')) : t('sub_err'))
    : old + (sub[ph] || '');
  /* facts: the fact blocks markup. */
  const facts: JSX.Element[] = [];
  if (showJob && P.layer !== null) {
    facts.push(
      <div key="layer">
        <dt><Icon i={layers} />{t('layer')}</dt>
        <dd>{P.layer}{P.total_layers ? <span>{t('of_n', P.total_layers)}</span> : null}</dd>
      </div>,
    );
  }
  if (showJob && P.remaining_min !== null) {
    /* end: the clock time when the print ends. The hour has no leading zero ("1:54 AM"), so the line fits one line of a fact column. */
    const end = new Date(Date.now() + P.remaining_min * 60000).toLocaleTimeString(lang.value === 'zh' ? 'zh-CN' : [], { hour: 'numeric', minute: '2-digit' });
    facts.push(
      <div key="left">
        <dt><Icon i={clock} />{t('time_left')}</dt>
        <dd>{fmtLeft(P.remaining_min)}<span>{t('done_at', end)}</span></dd>
      </div>,
    );
  }
  if (P.nozzle !== null) facts.push(<Temp key="nozzle" icon={flame} label={t('nozzle')} v={P.nozzle} tg={P.nozzle_target} />);
  if (P.bed !== null) facts.push(<Temp key="bed" icon={thermometer} label={t('bed')} v={P.bed} tg={P.bed_target} />);
  return (
    <div id="hero" class="panel hero">
      <p class="file">{line}</p>
      <div class="hero-row">
        <h2>{P.error ? t('ph_attention') : t(`ph_${ph}`)}</h2>
        {showJob && pct !== null
          ? <p class="pct">{pct}<small>%</small></p>
          : ph === 'finished' ? <p class="pct">100<small>%</small></p> : null}
      </div>
      {showJob && pct !== null
        ? <div class="track" role="progressbar" aria-label={t('progress')} aria-valuemin={0} aria-valuemax={100} aria-valuenow={pct}><span style={{ '--p': `${pct}%` }} /></div>
        : null}
      {P.warning && !P.error ? <p class="warnchip" style={{ 'margin-top': '12px' }}><Icon i={triangleAlert} />{t('warning')}</p> : null}
      {facts.length ? <dl class="facts">{facts}</dl> : null}
    </div>
  );
}

/* The Try again button of the offline note. */
function Retry(): JSX.Element {
  /* busy: true while the command runs. */
  const [busy, setBusy] = useState(false);
  return (
    <button
      class="btn sm"
      type="button"
      disabled={busy}
      onClick={async () => {
        setBusy(true);
        try {
          await cmd('refresh');
          toast(t('retry_sent'));
        } catch (err) {
          toast((err as Error).message);
        }
        setBusy(false);
      }}
    >
      <Icon i={refreshCw} />{busy ? t('trying') : t('retry')}
    </button>
  );
}

/* The Status page. */
export function Status(): JSX.Element | null {
  /* code: the new access code in the auth_failed note; saving: true while it is saved. */
  const [code, setCode] = useState('');
  const [saving, setSaving] = useState(false);
  useEffect(() => {
    const a = logAdd.value;
    if (!a || a.add === null) return;
    /* m: the newest "Printer moved" event in the new events. */
    const m = a.add.filter(x => /^Printer moved to /.test(x.msg)).pop();
    if (!m) return;
    moved.value = m.msg;
    if (screen.value !== 'status') toast(m.msg);
  }, [logAdd.value]);
  /* s, c: the state and settings documents. */
  const s = st.value, c = cfg.value;
  if (!s || !c) return null;
  /* P: the printer state; src: the data source; link: the link word; viaHA: HA source; name: the printer name; ps: a printer source. */
  const P = s.printer, src = c.source, link = P.link, viaHA = src === 'ha';
  const name = P.name || c.printer.name || t('your_printer');
  const ps = isPrinterSource(src);
  /* relayed: a bound Bambu printer, whose data path depends on the sharing role. */
  const relayed = src === 'bambu' && bound.value;
  /* tone: the printer dot class. */
  const tone = ({ live: 'ok', connecting: '', waiting: '', stale: 'warn', offline: 'warn', auth_failed: 'bad', off: '' } as Record<Link, string>)[link] ?? '';
  /* now: the state the bar follows, when the data is live and the bar follows the printer; pct: the progress of that state. */
  const now = link === 'live' && !manualMode.value && !musicMode.value ? s.light.state : '';
  const pct = now && (P.phase === 'printing' || P.phase === 'paused') && P.progress !== null ? P.progress : -1;
  /* full: the Connection row of a bound Bambu printer with the sharing role, the addresses, and the signal, or null.
   * cn: the shown row. It is full with Advanced, and without Advanced only the link word and the last update. */
  const full = relayed ? connText(P, true, P.ip || c.printer.ip, 'status') : null;
  const cn = full && !adv.value ? { ...full, pre: `${plainLink(P, link)} · ${lastUpdate(P.age_s)}`, ip: '', post: '', detail: '' } : full;
  /* dupLink: the Connection row already names the link (the plain link word, or with Advanced the live path), so the Printer row
   * drops its link value and keeps only the dot. A failed link with Advanced keeps the value, because the row then names the role. */
  const dupLink = !!cn && (!adv.value || link === 'live');
  /* model: the printer model by its product name, left out when the printer name already contains it, so the model shows once. */
  const model0 = modelName(P.model || c.printer.model);
  const model = model0 && !name.toLowerCase().includes(model0.toLowerCase()) ? model0 : '';
  /* edit: the lifecycle nodes link to their editor only when the Customize printer lights page exists, as on the Lights page. */
  const edit = printerSet.value;
  return (
    <section class="screen" data-screen="status" aria-labelledby="h-status" hidden={screen.value !== 'status'}>
      <h1 id="h-status" class="vh">{t('nav_status')}</h1>
      <div id="movedNote">
        {moved.value && src === 'bambu'
          ? (
            <div class="note ok" role="status">
              <Icon i={circleCheck} />
              <div><p><b>{moved.value}</b></p><p>{t('moved_p')}</p></div>
              <button class="iconbtn dismiss" type="button" aria-label={t('dismiss')} title={t('dismiss')} onClick={() => (moved.value = '')}>
                <Icon i={x} />
              </button>
            </div>
          )
          : null}
      </div>
      <div id="pNote">
        {src === 'ha' && !c.ha.enabled
          ? <Note tone="warn" icon={circleAlert} title={t('n_ha_off_t')} body={t('n_ha_off_p')}>
            <div class="btns"><a class="btn sm" href="#ha">{t('nav_ha')}</a></div>
          </Note>
          : viaHA || (src === 'bambu' && bound.value)
            ? link === 'auth_failed'
              ? (
                <Note tone="bad" icon={lock} title={t('n_code_t')} body={t('n_code_p')}>
                  <form
                    class="btns"
                    style={{ 'padding-left': '0' }}
                    noValidate
                    onSubmit={async e => {
                      e.preventDefault();
                      /* v: the trimmed code. */
                      const v = code.trim();
                      if (v.length !== 8) {
                        toast(t('code_len'));
                        return;
                      }
                      setSaving(true);
                      try {
                        await saveCfg({ printer: { access_code: v } });
                        toast(t('code_saved'));
                      } catch (err) {
                        toast((err as Error).message);
                      }
                      setSaving(false);
                    }}
                  >
                    <input
                      type="text"
                      class="mono"
                      maxLength={8}
                      autoComplete="off"
                      placeholder={t('code_new')}
                      aria-label={t('code_new')}
                      style={{ 'max-width': '200px' }}
                      value={code}
                      onInput={e => setCode(e.currentTarget.value)}
                    />
                    <button class="btn sm primary" type="submit" disabled={saving}>{t('code_save')}</button>
                  </form>
                  {/* The direct printer link lists the documented causes of a refused code after the code form. */}
                  {src === 'bambu' ? <Checks items={[t('chk_code_new'), t('chk_lan')]} /> : null}
                </Note>
              )
              : link === 'offline' || link === 'stale'
                ? viaHA
                  ? (
                    <Note tone="warn" icon={wifiOff} title={t('n_ha_nostat_t')} body={t('n_ha_nostat_p', lastUpdate(P.age_s, true))}>
                      <div class="btns"><a class="btn sm" href="#ha">{t('nav_ha')}</a></div>
                    </Note>
                  )
                  : (
                    /* The body keeps the last update and the bar light; the checks after the actions list the causes, with the address
                     * check only for a fixed address. */
                    <Note tone="warn" icon={wifiOff} title={t('n_off_t', name)} body={t('n_off_p', lastUpdate(P.age_s, true))}>
                      <div class="btns">
                        <Retry />
                        <a class="btn sm" href="#device" onClick={toSrc}>{t('pr_settings')}</a>
                      </div>
                      <Checks items={[t('chk_pr_on'), c.printer.auto_address ? '' : t('n_off_fixed'), t('chk_lan')]} />
                    </Note>
                  )
                : link === 'connecting' || link === 'waiting'
                  ? relayed && P.relay === 'direct' && link === 'waiting'
                    /* The relay is connected and waits for the full report; its followers keep their last data meanwhile. */
                    ? <div class="note info" role="status"><Icon i={loaderCircle} spin /><div><p><b>{t('n_wait_full_t', name)}</b></p><p>{t('n_wait_full_p')}</p></div></div>
                    : <div class="note info" role="status"><Icon i={loaderCircle} spin /><div><p><b>{viaHA ? t('n_conn_ha') : link === 'waiting' ? t('l_waiting') : t('n_conn', name)}</b></p></div></div>
                  : null
            : null}
      </div>
      <Hero src={src} link={link} />
      {/* The light power switch sits directly under the hero in its own panel, named by the light, so the printer group holds only
        * printer facts. A ring product names its main light the ring; with a logo, the hint says that the logo has its own switch. */}
      <div class="group" id="powerGroup">
        <div class="panel">
          <div class="row">
            <Icon i={power} />
            <div class="grow"><b>{t(features.value.ring ? 'ring' : 'light_bar')}</b><small>{t(features.value.logo ? 'ring_power_hint' : 'power_hint')}</small></div>
            <PowerSwitch label={features.value.ring ? t('ring_on') : undefined} />
          </div>
        </div>
      </div>
      {/* The printer group comes before the lifecycle, so a phone shows the printer and the connection without a scroll past the
        * tall vertical spine. One order serves every width. */}
      <div class="group">
        <h2>{t('printer')}</h2>
        <div class="panel">
          <div class="row">
            <Icon i={viaHA ? house : src === 'ddp' ? radioReceiver : src === 'none' ? lightbulb : printer} />
            <div class="grow">
              <b>{!ps || (src === 'bambu' && !bound.value) ? t('no_printer') : name}</b>
              <small>{src === 'ddp' ? t('pm_ddp') : src === 'none' ? t(musicMode.value ? 'pm_music' : 'pm_manual') : viaHA ? t('pm_ha') : !bound.value ? t('pm_setup') : [model, P.ip || c.printer.ip].filter(Boolean).join(' · ')}</small>
            </div>
            <span class={`dot ${ps ? tone : ''}`} />
            {/* The address of a followed relay shows only with Advanced. A link value that the Connection row repeats is left out. */}
            {dupLink
              ? null
              : <span class="val">{!ps ? t('l_unused') : src === 'bambu' && !bound.value ? t('l_none') : viaHA && link === 'offline' ? t('lh_offline') : src === 'bambu' && !adv.value ? plainLink(P, link) : linkWord(P, link, src === 'bambu')}</span>}
          </div>
          {/* A bound Bambu printer and Home Assistant show the data path always; the other sources keep the Advanced source row. */}
          {cn
            ? (
              <>
                <ConnRow c={cn} />
                {/* With Advanced the leader rule is one click away and stays collapsed, so the row stays short. */}
                {adv.value
                  ? (
                    <details class="how" id="connRule">
                      <summary>{t('cn_lead_more')}</summary>
                      <p class="hint">{t('cn_lead_hint')}</p>
                    </details>
                  )
                  : null}
              </>
            )
            : viaHA
              ? <ConnRow c={{ icon: house, spin: false, pre: t('cn_ha_t'), ip: '', post: '', detail: lastUpdate(P.age_s, true) }} />
              : (
                <div class="row" data-adv-only>
                  <Icon i={cable} />
                  <div class="grow">
                    <b>{t('src_title')}</b>
                    <small>{!ps ? t(`src_${src}`) : `${t(`src_${src}`)} · ${lastUpdate(P.age_s)}`}</small>
                  </div>
                  {/* The link opens the Light data source group, and its name says what changes. */}
                  <a class="btn sm" href="#device" aria-label={t('chg_src')} title={t('chg_src')} onClick={toSrc}>{t('change')}</a>
                </div>
              )}
        </div>
      </div>
      <div class="group" data-needs-printer hidden={!ps}>
        <h2>{t('life_title')}</h2>
        <div class="panel">
          {/* Linked nodes are links, not list items, so the diagram is a group then. */}
          <div class="lifewrap">
            <div class="life" role={edit ? 'group' : 'list'} aria-label={t('life_title')}>
              <Lifecycle prof={c.light.states} music={idleMusic.value ? c.light.music : undefined} now={now} pct={pct} edit={edit ? pickState : undefined} />
            </div>
          </div>
          <p class="hint lifenote">{t(edit ? 'life_note_l' : 'life_note_s')}</p>
        </div>
      </div>
    </section>
  );
}
