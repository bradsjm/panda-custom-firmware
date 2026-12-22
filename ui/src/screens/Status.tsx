// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Status page, in task order: the notes, then the console (the drawn light bar or ring with its progress ruler or arc, docked on
 * the state panel with the print facts and the light switch), then the Theme and printer status rows that open Lights and the
 * Light data source settings. Editing the light of each printer state is a Lights task (Customize printer lights). */
import type { JSX } from 'preact';
import { effect, signal } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { lang, t } from '../i18n';
import { bound, cfg, linkDevSection, features, logAdd, manualMode, musicMode, reach, screen, setupStep, st } from '../store';
import { cmd, saveCfg } from '../api/http';
import {
  check, circleAlert, circleCheck, clock, copy, flame, house, layers, lightbulb, loaderCircle, lock, palette, power, printer, radioReceiver,
  moon, refreshCw, search, thermometer, triangleAlert, wifiOff, x,
} from '../icons';
import { autoState, useAutoLight } from '../lib/autoLight';
import { copyShown } from '../lib/copy';
import { useDraft } from '../lib/draft';
import { lastUpdate, fmtLeft, modelName } from '../lib/format';
import { linkTone, linkWord } from '../lib/conn';
import { nowShowing } from '../lib/now';
import { themeOf } from '../lib/themes';
import { useLightDrawing } from '../parts/Beacon';
import { Icon } from '../parts/Icon';
import { Checks, Note } from '../parts/Note';
import { OverridePill } from '../parts/Override';
import { PowerSwitch } from '../parts/PowerSwitch';
import { StatusRow } from '../parts/StatusRow';
import { toast } from '../parts/Toast';
import { isPrinterSource, type Link, type Phase, type PrinterState, type Source } from '../api/types';

/* Text of the last "Printer moved" event. */
const moved = signal('');
/* Keeps the newest "Printer moved" event for the Status note, and shows it as a toast on any other page. It runs at module scope,
 * because the Status page mounts only while it shows. */
effect(() => {
  /* a: the newest log events; m: the newest "Printer moved" event in them. */
  const a = logAdd.value;
  if (!a || a.add === null) return;
  const m = a.add.filter(x => /^Printer moved to /.test(x.msg)).pop();
  if (!m) return;
  moved.value = m.msg;
  if (screen.peek() !== 'status') toast(m.msg);
});

/* Opens the Light data source group of Device settings: a link calls it on click before it navigates to #device. */
const toSrc = (e: MouseEvent): void => linkDevSection(e, 'grpSrc');

/* Minutes without a lower reading after which a bed no longer counts as cooling. */
const FLAT_MIN = 10;

/* The state line of a finished print's bed without a target: Cooling with the start temperature and a bar that shrinks from it, once
 * the reading fell by at least 1 °C, else Heater off. A rise, or 10 minutes without a lower reading, starts again from the current
 * reading. It names no safe temperature. The caller keys it by the print, so another print starts without history. r: the reading. */
function BedCooling({ r }: { r: number }): JSX.Element {
  /* b: the highest reading of this cooling and the lowest one since. */
  const [b, setB] = useState({ from: r, last: r });
  useEffect(() => {
    if (r > b.last) setB({ from: r, last: r });
    else if (r < b.last) setB({ from: b.from, last: r });
  }, [r]);
  useEffect(() => {
    /* id: the timer that ends a cooling without a lower reading. */
    const id = setTimeout(() => setB({ from: b.last, last: b.last }), FLAT_MIN * 60000);
    return () => clearTimeout(id);
  }, [b.last]);
  /* on: the bed cools; the check of r hides the line at once on a rise. */
  const on = r < b.from && r <= b.last;
  return (
    <>
      <span>{on ? t('temp_cool', b.from) : t('temp_off')}</span>
      <i class="tslot">{on ? <i class="tbar cool" aria-hidden="true" style={{ '--p': `${Math.max(0, (r * 100) / b.from)}%` }} /> : null}</i>
    </>
  );
}

/* One temperature fact, or nothing when the value is unknown. live: the reading is current. Only a live reading states what the
 * heater does: off without a target, a bar with the share of the target during heat-up, and a check within 2 °C of the target. A
 * reading above that range shows its numbers only, because the heater cools down or overshoots. cool: the key of the finished print
 * whose bed cooling shows, or absent. */
function Temp({ icon, label, v, tg, live, cool }: { icon: string; label: string; v: number | null; tg: number | null; live: boolean; cool?: string }): JSX.Element | null {
  if (v === null) return null;
  /* r, g: the reading and the target as shown, so the state always agrees with the two numbers. */
  const r = Math.round(v), g = tg === null ? null : Math.round(tg);
  /* on: a live reading with a target above 0; heat: heat-up; at: at the target. */
  const on = live && g !== null && g > 0;
  const heat = on && r < g - 2, at = on && !heat && r <= g + 2;
  return (
    <div>
      <dt><Icon i={icon} />{label}</dt>
      <dd>
        {r} °C
        {g === null
          ? null
          : live && g <= 0
            ? cool !== undefined ? <BedCooling key={cool} r={r} /> : <span>{t('temp_off')}</span>
            : at ? <span class="tat"><Icon i={check} />{t('temp_at', g)}</span> : <span>{t('target', g)}</span>}
        {/* The bar slot keeps its height in every state with a target, so the facts do not move. */}
        {on ? <i class="tslot">{heat ? <i class="tbar" aria-hidden="true" style={{ '--p': `${Math.max(0, Math.min(100, (r * 100) / g))}%` }} /> : null}</i> : null}
      </dd>
    </div>
  );
}

/* The light switches as the footer row of the Status hero: the light named by the product, and the logo light on a product with one,
 * which stays usable while the ring is off. The logo switch saves at once like the Logo tab of Lights, and a refused save reverts it.
 * The row keeps the id of the former power group, so links to it still land here. */
function HeroPower(): JSX.Element {
  /* v: the light settings with a logo change in flight; set: saves one change. */
  const { v, set } = useAutoLight();
  /* logo: the logo settings, absent on a product without a logo light. */
  const logo = features.value.logo ? v?.logo : undefined;
  return (
    <div class="row herofoot" id="powerGroup">
      <Icon i={power} />
      <div class="hsw"><b>{t(features.value.ring ? 'ring' : 'light_bar')}</b><PowerSwitch label={features.value.ring ? t('ring_on') : undefined} /></div>
      {logo
        ? (
          <div class="hsw">
            <b>{t('logo')}</b>
            {autoState.value === 'saving' ? <Icon i={loaderCircle} spin /> : null}
            <input type="checkbox" role="switch" id="stLogo" aria-label={t('logo_on')} checked={logo.power} onChange={e => set({ logo: { power: e.currentTarget.checked } })} />
          </div>
        )
        : null}
    </div>
  );
}

/* One printer code to look up: its label, the code in large monospace, and a Copy button that names the code. */
function CodeRow({ id, label, code, copyLabel }: { id: string; label: string; code: string; copyLabel: string }): JSX.Element {
  /* ref: the code element, which a refused copy selects. */
  const ref = useRef<HTMLElement>(null);
  return (
    <div class="coderow" id={id}>
      <div><small>{label}</small><code ref={ref}>{code}</code></div>
      <button type="button" class="iconbtn" aria-label={copyLabel} title={copyLabel} onClick={() => { void copyShown(code, ref.current, 'copied_code'); }}><Icon i={copy} /></button>
    </div>
  );
}

/* The row between the drawn light and the state panel while another light replaces the printer light: standby with what ends it, or
 * a device preview or color test with its Stop. */
function OutputRow(): JSX.Element | null {
  /* n: what the light shows now. */
  const n = nowShowing.value;
  if (n?.kind !== 'standby' && n?.kind !== 'preview' && n?.kind !== 'test') return null;
  return (
    <div class="panel outrow" id="outRow" data-kind={n.kind} data-stale={reach.value ? undefined : ''}>
      {n.kind === 'standby'
        ? <><Icon i={moon} /><p><b>{n.title}</b> <span>{n.why}</span></p></>
        : <OverridePill id="out" />}
    </div>
  );
}

/* The dark stage of the Status console: the drawn device from the live frame, like the Beacon band. A bar product adds a ruler under
 * the bar with one tick per LED and a marker at the print progress. A ring product draws a large ring with the print progress as an outer arc, and
 * the logo light under it. pct: the print progress of the state the light follows, or -1. The stage repeats the state panel for the
 * eye only, so it is hidden from screen readers. */
function LightStage({ pct }: { pct: number }): JSX.Element {
  /* ref: the drawn strip or ring element; logoRef: the drawn logo element; local: the drawing animates a profile locally. */
  const ref = useRef<HTMLDivElement>(null);
  const logoRef = useRef<HTMLDivElement>(null);
  const local = useLightDrawing(ref, logoRef, false);
  /* f: the product features; c: the settings; n: the LED count. */
  const f = features.value, c = cfg.value;
  const n = c?.light.led_count || 25;
  /* stale: the device does not answer, so the drawing shows the last frame. */
  const stale = reach.value ? undefined : '';
  if (f.ring) {
    return (
      <div class="lstage" key="ring" aria-hidden="true" data-stale={stale}>
        <div class="ringbig">
          {pct >= 0
            ? (
              <svg class="parc" viewBox="0 0 100 100">
                <circle class="pt" cx="50" cy="50" r="48" />
                <circle class="pf" cx="50" cy="50" r="48" stroke-dasharray={`${(pct * 3.016).toFixed(1)} 301.6`} />
              </svg>
            )
            : null}
          <div class="ringhouse big"><div class="ring" ref={ref} data-local={local ? 'true' : undefined} /></div>
        </div>
        {f.logo ? <div class="logohouse"><div class="strip biqu" ref={logoRef} /></div> : null}
      </div>
    );
  }
  return (
    <div class="lstage" key="bar" aria-hidden="true" data-stale={stale}>
      <div class="housing"><div class="strip" ref={ref} data-local={local ? 'true' : undefined} /></div>
      {pct >= 0
        ? <div class="ruler" style={{ '--n': String(n), '--p': `${pct}%` }}><i /></div>
        : null}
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
    /* rx: true with the DDP receiver; file: the source line; why: what the light of the DDP receiver shows, or empty while
     * the switch is off or another light replaces it. */
    const rx = src === 'ddp';
    const file = rx ? 'h_ddp_file' : musicMode.value ? 'h_music_file' : 'h_manual_file';
    const n = nowShowing.value;
    const why = rx && (n?.kind === 'stream' || n?.kind === 'manual') ? n.why : '';
    return (
      <div id="hero" class="panel hero" data-stale={reach.value ? undefined : ''}>
        <p class="file">{t(file)}</p>
        <div class="hero-row"><h2>{t(s.light.power ? 'h_manual_on' : 'h_manual_off')}</h2></div>
        {why ? <p style={{ color: 'var(--text-2)' }}>{why}</p> : null}
        <div class="btns" style={{ padding: '16px 0 0' }}>
          <a class="btn primary" href="#lights"><Icon i={lightbulb} />{t('h_change_light')}</a>
          <a class="btn" href="#setup" onClick={() => (setupStep.value = 3)}><Icon i={printer} />{t('h_connect')}</a>
        </div>
        <HeroPower />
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
        <HeroPower />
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
    finished: P.job || '',
    idle: t('sub_idle'),
    failed: t('sub_failed'),
    /* A live link waits for its first report; a problem link has its printer note, which names the magenta problem light (pd_light.c),
     * so the line stays empty; other links show the Idle light. */
    unknown: link === 'live' ? t('sub_unknown') : link === 'offline' || link === 'auth_failed' || link === 'stale' ? '' : t('sub_unknown_off'),
  };
  /* line: the plain text under the state word. */
  const line = P.error
    ? old + t('sub_err')
    : old + (sub[ph] || '');
  /* stale: the values are last known, because the printer link is not live (the readings can stay without a known phase) or the
   * device does not answer. */
  const stale = link !== 'live' || !reach.value;
  /* past: the last-known prefix of a printer code that is not current. */
  const past = stale ? t('last_known') + ' · ' : '';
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
  if (P.nozzle !== null) facts.push(<Temp key="nozzle" icon={flame} label={t('nozzle')} v={P.nozzle} tg={P.nozzle_target} live={!stale} />);
  if (P.bed !== null) facts.push(<Temp key="bed" icon={thermometer} label={t('bed')} v={P.bed} tg={P.bed_target} live={!stale} cool={ph === 'finished' ? `${src}:${P.job}` : undefined} />);
  /* tone: the color of a live state that waits for the user: an error first, then a pause. A stopped print without an error and a
   * last-known state stay neutral. */
  const tone = stale ? undefined : P.error ? 'bad' : ph === 'paused' ? 'warn' : undefined;
  /* word: the state word. Before the first print state of a link that is not live, it names the link state, because a large Unknown
   * tells nothing; the Home Assistant source names its offline broker link as the printer row does. */
  const word = P.error ? t('ph_attention')
    : known || link === 'live' ? t(`ph_${ph}`)
      : src === 'ha' && link === 'offline' ? t('lh_offline') : linkWord(P, link, src === 'bambu');
  return (
    <div id="hero" class="panel hero" data-stale={stale ? '' : undefined}>
      <div class="stt" data-tone={tone}>
        <p class="file">{line}</p>
        <div class="hero-row">
          <h2>{tone ? <Icon i={tone === 'bad' ? circleAlert : triangleAlert} /> : null}{word}</h2>
          {showJob && pct !== null
            ? <p class="pct">{pct}<small>%</small></p>
            : ph === 'finished' ? <p class="pct">100<small>%</small></p> : null}
        </div>
      </div>
      {P.error && P.print_error
        ? <CodeRow id="errCode" label={past + t('err_code')} code={P.print_error.toString(16).toUpperCase().padStart(8, '0')} copyLabel={t('copy_err')} />
        : null}
      {/* A warning beside an error shows only with its code: the error line already points to the printer screen. */}
      {P.warning && (!P.error || P.warning_code) ? <p class="warnchip"><Icon i={triangleAlert} />{t('warning')}</p> : null}
      {P.warning && P.warning_code ? <CodeRow id="hmsCode" label={past + t('hms_code')} code={P.warning_code} copyLabel={t('copy_hms')} /> : null}
      {facts.length ? <dl class="facts">{facts}</dl> : null}
      <HeroPower />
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
  /* saving: true while the new access code of the auth_failed note is saved. */
  const [saving, setSaving] = useState(false);
  /* codeErr: the length error of the typed access code, cleared on input. */
  const [codeErr, setCodeErr] = useState('');
  /* s, c: the state and settings documents. */
  const s = st.value, c = cfg.value;
  if (!s || !c) return null;
  /* codeDr: the draft of the new access code; the saved code never shows, so the draft starts empty. */
  const codeDr = useDraft('stCode', { code: '' });
  /* P: the printer state; src: the data source; link: the link word; viaHA: HA source; name: the printer name; ps: a printer source. */
  const P = s.printer, src = c.source, link = P.link, viaHA = src === 'ha';
  const name = P.name || c.printer.name || t('your_printer');
  const ps = isPrinterSource(src);
  /* relayed: a bound Bambu printer, whose data path depends on the sharing role. */
  const relayed = src === 'bambu' && bound.value;
  /* tone: the printer dot class. */
  const tone = linkTone(link);
  /* now: the state the bar follows, when the data is live and the bar follows the printer; pct: the progress of that state. */
  const now = link === 'live' && !manualMode.value && !musicMode.value ? s.light.state : '';
  const pct = now && (P.phase === 'printing' || P.phase === 'paused') && P.progress !== null ? P.progress : -1;
  /* model: the printer model by its product name, left out when the printer name already contains it, so the model shows once. */
  const model0 = modelName(P.model || c.printer.model);
  const model = model0 && !name.toLowerCase().includes(model0.toLowerCase()) ? model0 : '';
  /* th: the theme that the printer lights match, or "" for custom lights. */
  const th = themeOf(c.light.states);
  /* pVal: the printer row value: what the light shows without a printer source, the setup prompt without a bound printer, or the
   * link with the model. The Light data source settings hold the data path, the addresses, and the signal. */
  const pVal = src === 'ddp' ? t('src_ddp') : src === 'none' ? t(musicMode.value ? 'pm_music' : 'pm_manual')
    : viaHA ? `${t('pm_ha')} · ${link === 'offline' ? t('lh_offline') : linkWord(P, link, false)}`
      : !bound.value ? t('pm_setup') : [model, linkWord(P, link, true)].filter(Boolean).join(' · ');
  return (
    <section class="screen" data-screen="status" aria-labelledby="h-status">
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
                      const v = codeDr.d.code.trim();
                      if (v.length !== 8) {
                        setCodeErr(t('code_len'));
                        document.getElementById('ncCode')?.focus();
                        return;
                      }
                      setSaving(true);
                      try {
                        await saveCfg({ printer: { access_code: v } });
                        codeDr.reset();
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
                      id="ncCode"
                      value={codeDr.d.code}
                      aria-invalid={codeErr ? 'true' : undefined}
                      aria-describedby="ncCodeE"
                      onInput={e => { codeDr.set({ code: e.currentTarget.value }); setCodeErr(''); }}
                    />
                    <button class="btn sm primary" type="submit" disabled={saving}>{t('code_save')}</button>
                  </form>
                  <span class="msg bad" id="ncCodeE">{codeErr}</span>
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
      {/* The console: the drawn light docked on the state panel, which ends with the light switch as its footer row (HeroPower). */}
      <div class="console">
        <LightStage pct={pct} />
        <OutputRow />
        <Hero src={src} link={link} />
      </div>
      {/* The status rows: the theme of the printer lights opens Lights, and the printer opens the Light data source settings. */}
      <div class="group">
        <div class="panel">
          {ps ? <StatusRow icon={palette} title={t('theme')} value={th ? t(`th_${th}`) : t('th_custom_s')} href="#lights" /> : null}
          <StatusRow
            icon={viaHA ? house : src === 'ddp' ? radioReceiver : src === 'none' ? lightbulb : printer}
            title={!ps || (src === 'bambu' && !bound.value) ? t('no_printer') : name}
            value={pVal}
            tone={ps ? tone : undefined}
            href="#device"
            group="grpSrc"
          />
        </div>
      </div>
    </section>
  );
}
