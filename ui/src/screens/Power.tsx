// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Power page of a power product, in task order: the protection notices, then the console (the energy flow map docked on the
 * hero with the state word, the power in W, and the load bar), then Auto power-off with the countdown and Usage (current, energy,
 * the 60 s power graph, Reset energy), then the Protection and Panda Touch status rows that open their Settings groups. Emergency
 * off is the header stop (PowerStop.tsx). The flow map shows only the reported state: a node never changes from an HTTP answer
 * alone.
 * Contract of the AC output node: switching off sends relay_set at once only while a fresh reading shows exactly 0 W (freshWatts);
 * with any load or no fresh reading the first press arms the node for 5 s and only a second press sends it. It latches no lockout,
 * unlike Emergency off. Switching on during a lockout asks first and is dropped when the connection, the relay, the lockout, or the
 * trip changes while the question is open. */
import type { JSX } from 'preact';
import { effect } from '@preact/signals';
import { useEffect, useRef, useState } from 'preact/hooks';
import { t, type Key } from '../i18n';
import { circleAlert, power as powerIc, rotateCcw, tablet, triangleAlert, zap } from '../icons';
import type { PowerSnap } from '../api/types';
import { alertName, fmtDur, fmtVal, freshWatts, loadLevel, lowLimit, useCommands, wattsText } from '../lib/power';
import { fmtAgo } from '../lib/format';
import { hasTouch, powerCfg, powerState, reach, seenAt } from '../store';
import { AutoOff } from '../parts/AutoOff';
import { ask } from '../parts/Confirm';
import { Icon } from '../parts/Icon';
import { MeterGraph } from '../parts/MeterGraph';
import { Checks, Note } from '../parts/Note';
import { PowerFlow } from '../parts/PowerFlow';
import { Msg, protSummary } from '../parts/Protection';
import { StatusRow } from '../parts/StatusRow';
import { toast } from '../parts/Toast';
import { touchSummary } from '../parts/TouchLink';

/* The name key of each protection check that a trip reports (products/pwr/API.md, "Trip and profile"). */
const TRIP: Record<string, Key> = { P1: 'trip_p1', P1b: 'trip_p1b', P2: 'trip_p2', P4: 'trip_p4', P7: 'trip_p7', P8: 'trip_p8' };
/* The documented causes of each trip check, for the What to check list. P4, P7, and P8 have no cause to check. */
const TRIP_CHK: Record<string, Key[]> = { P1: ['chk_trip_p1'], P1b: ['chk_trip_p1b', 'chk_trip_heater'], P2: ['chk_trip_p2'] };

/* The time in milliseconds that the first switch-off press of the AC output waits for the second. It is longer than the arm time of
 * Emergency off, because the prompt states the load to read. */
const OFF_ARM_MS = 5000;

/* Returns the identity of the AC output state that a switch request relies on: the relay, the lockout, and the whole trip. */
const acKey = (p: PowerSnap | undefined): string => JSON.stringify(p ? [p.relay, p.protect.lockout, p.protect.trip] : null);

/* The Power page. */
export function Power(): JSX.Element | null {
  /* ps, pc: the power state and settings; p: the power snapshot; C: the command runner of USB1 and Reset energy; A: the runner of the
   * AC output, whose pending line clears only when the relay or the lockout changes, not with each meter reading. */
  const ps = powerState.value, pc = powerCfg.value;
  const p = ps?.power;
  const C = useCommands(JSON.stringify(p ?? null));
  const A = useCommands(JSON.stringify([p?.relay, p?.protect.lockout]));
  /* offUntil: the performance.now() deadline of the second switch-off press, or 0 while not armed; offPrompt: the prompt of the armed
   * node, or ''; timer: the timeout that disarms it. */
  const offUntil = useRef(0);
  const [offPrompt, setOffPrompt] = useState('');
  const timer = useRef(0);
  /* quiet: the performance.now() time until which a press does nothing, because the output changed under an armed node; acBusy: true
   * from an AC output request, with its question, to its answer; alive: false after the page closed. */
  const quiet = useRef(0);
  const acBusy = useRef(false);
  const alive = useRef(true);
  /* Leaves the armed state. */
  const disarm = (): void => {
    clearTimeout(timer.current);
    offUntil.current = 0;
    setOffPrompt('');
  };
  useEffect(() => {
    alive.current = true;
    return () => {
      alive.current = false;
      clearTimeout(timer.current);
      offUntil.current = 0;
    };
  }, []);
  /* A change of the output or the connection disarms at once, before the next render. The rest of the arm time then ignores presses,
   * so a second press that was meant to switch off cannot switch the output on again. */
  useEffect(() => {
    /* last: the output state of the newest document. */
    let last = acKey(powerState.peek()?.power);
    return effect(() => {
      /* key: the output state now; up: the device answers. */
      const key = acKey(powerState.value?.power), up = reach.value;
      if (offUntil.current && (key !== last || !up)) {
        quiet.current = offUntil.current;
        disarm();
      }
      last = key;
    });
  }, []);
  /* While armed, Escape, a press outside the node, and a hidden page disarm it. A touch browser does not focus a tapped button, so
   * the blur of the node alone is not enough. */
  useEffect(() => {
    if (!offPrompt) return;
    /* Disarms on Escape. */
    const onKey = (e: KeyboardEvent): void => { if (e.key === 'Escape') disarm(); };
    /* Disarms on a press outside the node. */
    const onDown = (e: PointerEvent): void => { if (!(e.target as Element | null)?.closest?.('#pwRelay')) disarm(); };
    /* Disarms when the page hides. */
    const onVis = (): void => { if (document.visibilityState !== 'visible') disarm(); };
    document.addEventListener('keydown', onKey);
    document.addEventListener('pointerdown', onDown, true);
    document.addEventListener('visibilitychange', onVis);
    return () => {
      document.removeEventListener('keydown', onKey);
      document.removeEventListener('pointerdown', onDown, true);
      document.removeEventListener('visibilitychange', onVis);
    };
  }, [offPrompt]);
  if (!p || !pc) return null;
  /* M: the meter; P: the protection state; on: true while the device answers, so the values are live. */
  const M = p.meter, P = p.protect;
  const on = reach.value;
  /* Switches the AC output on. During a lockout it first asks, because it clears the trip and energizes the output; any change of
   * the connection or the output state while the question is open drops the request, even when the old state returns. */
  const relayOn = async (): Promise<void> => {
    if (acBusy.current || !reach.peek()) return;
    /* q: the newest snapshot; key: the output state that the request relies on. */
    const q = powerState.peek()?.power;
    if (!q || q.relay) return;
    const key = acKey(q);
    acBusy.current = true;
    try {
      if (q.protect.lockout) {
        /* moved: the connection or the output state changed; stop: ends the watch. */
        let moved = false;
        const stop = effect(() => {
          if (!reach.value || acKey(powerState.value?.power) !== key) moved = true;
        });
        /* yes: the user confirmed. */
        const yes = await ask(t('pw_on_trip_t'), [t('pw_on_trip_p')], t('pw_on_trip_yes'), true);
        stop();
        if (!yes || !alive.current) return;
        if (moved) {
          toast(t('pw_on_moved'));
          return;
        }
      }
      await A.run('relay', 'relay_set', { on: true });
    } finally {
      acBusy.current = false;
    }
  };
  /* Switches the AC output off. */
  const relayOff = async (): Promise<void> => {
    acBusy.current = true;
    try {
      await A.run('relay', 'relay_set', { on: false });
    } finally {
      acBusy.current = false;
    }
  };
  /* Handles a press of the AC output node from the newest state: on, off at once without a load, or the two-press off. */
  const pressAc = (): void => {
    /* q: the newest snapshot; now: the monotonic time; w: the fresh load in W, or null. */
    const q = powerState.peek()?.power;
    const now = performance.now();
    if (!q || !reach.peek() || acBusy.current || now < quiet.current) return;
    if (!q.relay) {
      void relayOn();
      return;
    }
    const w = freshWatts(q.meter, seenAt.peek(), Date.now());
    if (w === 0 || now < offUntil.current) {
      disarm();
      void relayOff();
      return;
    }
    clearTimeout(timer.current);
    offUntil.current = now + OFF_ARM_MS;
    timer.current = window.setTimeout(disarm, OFF_ARM_MS);
    /* A load that rounds to 0.0 W reads as below 0.1 W, because it is not zero. */
    setOffPrompt(w === null ? t('pw_off_unknown') : t('pw_off_load', w < 0.05 ? '<0.1' : wattsText(w)));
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
  /* limits: the configured limits; L: the load bar against the lowest one, or null without a valid reading or a limit; s: the Touch
   * summary. */
  const limits = [pc.pwr.protect.limit_w, pc.pwr.protect.sustained_w];
  const L = loadLevel(M.valid ? M.power_w : null, limits);
  const s = touchSummary(p.touch);
  return (
    <section class="screen" data-screen="power" aria-labelledby="h-pw">
      <h1 id="h-pw" class="vh">{t('nav_power')}</h1>
      {P.lockout
        ? (
          <Note tone="bad" icon={circleAlert} title={t('pw_trip_t')} body={trip || undefined}>
            {/* Switch on takes the AC output path of the flow map, so the confirmation that clears the trip shows first. */}
            <div class="btns">
              <button class="btn sm" type="button" disabled={!!A.busy.relay || !on} onClick={() => void relayOn()}>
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
        <PowerFlow p={p} busy={{ relay: !!A.busy.relay, usb: !!C.busy.usb }} offPrompt={offPrompt} onRelay={pressAc} onRelayBlur={disarm} onUsb={() => void C.run('usb', 'usb1_set', { on: !p.usb1 })} />
        <div class="panel hero pwhero" data-stale={on ? undefined : ''}>
          <Msg l={A.line.relay} />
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
                <p class="hint ploadv"><span>{t('pw_load', L.pct)}</span> <span>{t('pw_limit', L.ref)}</span></p>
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
            <MeterGraph limit={M.power_w === null ? null : lowLimit(limits)} />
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
