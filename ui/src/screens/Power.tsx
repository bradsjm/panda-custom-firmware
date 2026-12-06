// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Power page of a power product, in task order: the protection notices, then the console (the energy flow map docked on the
 * hero with the state word, the power in W, and the load bar), then Auto power-off with the countdown and Usage (current, energy,
 * the 60 s power graph, Reset energy), then the Protection and Panda Touch status rows that open their Settings groups. Emergency
 * off is the header stop (PowerStop.tsx). The flow map shows only the reported state: a node never changes from an HTTP answer
 * alone. */
import type { JSX } from 'preact';
import { t, type Key } from '../i18n';
import { circleAlert, power as powerIc, rotateCcw, tablet, triangleAlert, zap } from '../icons';
import { alertName, fmtDur, fmtVal, loadLevel, useCommands, wattsText } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { hasTouch, powerCfg, powerState, reach } from '../store';
import { AutoOff } from '../parts/AutoOff';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { MeterGraph } from '../parts/MeterGraph';
import { Checks, Note } from '../parts/Note';
import { PowerFlow } from '../parts/PowerFlow';
import { Msg, protSummary } from '../parts/Protection';
import { StatusRow } from '../parts/StatusRow';
import { touchSummary } from '../parts/TouchLink';

/* The name key of each protection check that a trip reports (products/pwr/API.md, "Trip and profile"). */
const TRIP: Record<string, Key> = { P1: 'trip_p1', P1b: 'trip_p1b', P2: 'trip_p2', P4: 'trip_p4', P7: 'trip_p7', P8: 'trip_p8' };
/* The documented causes of each trip check, for the What to check list. P4, P7, and P8 have no cause to check. */
const TRIP_CHK: Record<string, Key[]> = { P1: ['chk_trip_p1'], P1b: ['chk_trip_p1b', 'chk_trip_heater'], P2: ['chk_trip_p2'] };

/* The Power page. */
export function Power(): JSX.Element | null {
  /* ps, pc: the power state and settings; p: the power snapshot; C: the command runner. */
  const ps = powerState.value, pc = powerCfg.value;
  const p = ps?.power;
  const C = useCommands(JSON.stringify(p ?? null));
  if (!p || !pc) return null;
  /* M: the meter; P: the protection state; on: true while the device answers, so the values are live. */
  const M = p.meter, P = p.protect;
  const on = reach.value;
  /* Requests an AC output level. Switching on during a lockout first asks, because it clears the trip and energizes the output. */
  const relay = async (to: boolean): Promise<void> => {
    if (to && P.lockout && !await ask(t('pw_on_trip_t'), [t('pw_on_trip_p')], t('pw_on_trip_yes'), true)) return;
    await C.run('relay', 'relay_set', { on: to });
  };
  /* T: the latched trip; tn: the check name; up: the device run time at the trip, or null when unknown; val: the value with its
   * unit, or null; trip: the trip line, which leaves out an unknown value or run time; tchk: the documented causes of the check. */
  const T = P.trip;
  const tn = T ? (TRIP[T.check] ? t(TRIP[T.check]) : T.check) : '';
  const up = T?.uptime_s == null ? null : fmtDur(Math.round(T.uptime_s));
  const val = T?.value == null ? null : `${T.value} ${T.unit === 'none' ? '' : T.unit}`.trim();
  const trip = !T ? ''
    : val === null ? (up === null ? t('pw_trip_p0', tn) : t('pw_trip_pn', tn, up))
      : up === null ? t('pw_trip_pv', tn, val) : t('pw_trip_p', tn, val, up);
  const tchk = T ? (TRIP_CHK[T.check] ?? []) : [];
  /* L: the load bar against the lowest configured limit, or null without a reading or a limit; s: the Touch summary. */
  const L = loadLevel(M.power_w, [pc.pwr.protect.limit_w, pc.pwr.protect.sustained_w]);
  const s = touchSummary(p.touch);
  return (
    <section class="screen" data-screen="power" aria-labelledby="h-pw">
      <h1 id="h-pw" class="vh">{t('nav_power')}</h1>
      {P.lockout
        ? (
          <Note tone="bad" icon={circleAlert} title={t('pw_trip_t')} body={trip || undefined}>
            {/* Switch on takes the AC output path of the flow map, so the confirmation that clears the trip shows first. */}
            <div class="btns">
              <button class="btn sm" type="button" disabled={!!C.busy.relay} onClick={() => void relay(true)}>
                <Icon i={powerIc} /><span>{t('pw_on_trip_yes')}</span>
              </button>
            </div>
            {tchk.length ? <Checks items={tchk.map(k => t(k))} /> : null}
          </Note>
        )
        : null}
      {P.alerts.map(a => <Note key={a} tone="bad" icon={triangleAlert} title={alertName(a)} body={a === 'welded_relay' || a === 'meter_fail' ? t(`al_${a}_p`) : undefined} />)}
      {P.persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_trip_persist')} />}
      {p.relay_persist_ok ? null : <Note tone="warn" icon={triangleAlert} title={t('pw_relay_persist')} />}
      {/* The console: the energy flow map docked on the hero, as one object. */}
      <div class="console">
        <PowerFlow p={p} busy={C.busy} onRelay={() => void relay(!p.relay)} onUsb={() => void C.run('usb', 'usb1_set', { on: !p.usb1 })} />
        <div class="panel hero pwhero" data-stale={on ? undefined : ''}>
          <Msg l={C.line.relay} />
          <Msg l={C.line.usb} />
          {/* The freshness line shows only while a reading is stale; fresh readings are the normal state. */}
          {M.valid ? null : <p class="file">{t('m_invalid', fmtAgo(M.age_s))}</p>}
          <div class="hero-row">
            <h2>{on ? '' : `${t('last_known')} · `}{t(P.lockout ? 'pw_trip_t' : p.relay ? 'pw_hero_on' : 'pw_hero_off')}</h2>
            <p class="pct">{M.power_w === null ? '--' : <>{wattsText(M.power_w)}<small>W</small></>}</p>
          </div>
          {L
            ? (
              <>
                <div class="pload" aria-hidden="true"><span data-tone={L.tone || undefined} style={{ '--p': `${L.fill}%` }} /><i /></div>
                <p class="hint">{t('pw_load', L.pct, L.ref)}</p>
              </>
            )
            : null}
        </div>
      </div>
      {/* From 900px Auto power-off and Usage sit in two columns. */}
      <div class="hcols">
        <AutoOff />
        <div class="group">
          <h2>{t('pw_usage')}</h2>
          <div class="panel pwuse">
            <dl class="facts">
              <div><dt>{t('m_a')}</dt><dd>{fmtVal(M.current_a, 3, 'A')}</dd></div>
              <div><dt>{t('m_kwh')}</dt><dd>{fmtVal(M.energy_kwh, 3, 'kWh')}</dd></div>
            </dl>
            {M.energy_kwh === null ? <p class="hint">{t('en_null')}</p> : null}
            <MeterGraph limit={L ? L.ref : null} />
            <div class="btns pwbtns">
              <button
                class="btn sm"
                type="button"
                disabled={C.busy.en}
                onClick={async () => {
                  if (await ask(t('en_reset_t'), [], t('en_reset'), true)) await C.run('en', 'energy_reset');
                }}
              >
                <Icon i={rotateCcw} /><span>{t('en_reset')}</span>
              </button>
            </div>
            <Msg l={C.line.en} />
          </div>
        </div>
      </div>
      {/* The status rows: each states a setup and opens the Settings group that changes it. */}
      <div class="group">
        <div class="panel">
          <StatusRow icon={zap} title={t('pr_title')} value={protSummary(pc.pwr.protect, P.lockout)} href="#device" group="grpPProt" />
          {hasTouch.value
            ? <StatusRow icon={tablet} title={t('tc_title')} value={[s.word, s.meta].filter(Boolean).join(' · ')} tone={s.tone} href="#device" group="grpPTouch" />
            : null}
        </div>
      </div>
    </section>
  );
}
