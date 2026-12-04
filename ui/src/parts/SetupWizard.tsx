// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The shared first-use setup wizard: the step frame, the language step, the Wi-Fi step, the Back and Next navigation, and the
 * focus handling, the finish summary row, and the skip button. Owner: ui/src/parts. Contract: a family wizard supplies the headings,
 * the Wi-Fi picker mount, the navigation rules of every step, and its own steps from step 3: two on every product (four steps). A
 * one-step family keeps the shorter form (three steps). Every wizard skips an incomplete step with one pattern: the forward button
 * hides and a secondary Continue without <step> button takes its place in the right group, and every finish step lists its results
 * with SumRow. */
import type { ComponentChildren, JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { lang, setLang, t } from '../i18n';
import { SETUP_STEPS, deviceState, screen, setupStep } from '../store';
import type { CoreState, Link } from '../api/types';
import { chevronLeft, chevronRight, circleCheck } from '../icons';
import { wifiErrText } from '../lib/fwError';
import { Icon } from './Icon';
import { Seg } from './Seg';
import { WifiPicker, joiningSsid } from './WifiPicker';

/* Matches the reduced motion preference, so a scroll to the forward button is instant. */
const RM = matchMedia('(prefers-reduced-motion: reduce)');
/* True after a join reached the picked network, until the forward button shows and takes the focus. */
const joinFocus = signal(false);

/* Goes to a setup step, clamped to the steps of the wizard: SETUP_STEPS unless the family wizard has fewer. */
export function setupGo(n: number, total: number = SETUP_STEPS): void {
  setupStep.value = Math.max(1, Math.min(total, n));
}

/* A status dot tone of a finish summary row, from the status semantics: ok is a confirmed good outcome, off is a skipped optional
 * step, warn is incomplete, and bad is failed. */
export type SumTone = 'ok' | 'off' | 'warn' | 'bad';

/* One result of the finish summary. */
export interface SumResult {
  /* The dot tone. A row without a tone states a consequence of other rows, so it shows no dot and no button. */
  tone?: SumTone;
  /* The plain result text. */
  text: string;
}

/* Returns the summary tone of a printer link: live is ok, a lost link or a refused code is bad, and a link on its way is warn. */
export function linkResultTone(l: Link): SumTone {
  if (l === 'live') return 'ok';
  return l === 'offline' || l === 'stale' || l === 'auth_failed' ? 'bad' : 'warn';
}

/* Returns the Wi-Fi result of the finish summary: ok on the saved network, warn without a saved network or before a join result,
 * and bad with the join error. The firmware sends its join error in English, so the row shows the localized text. W: the Wi-Fi
 * state; ssid: the saved network name. */
export function wifiResult(W: CoreState['wifi'], ssid: string): SumResult {
  if (W.connected && !!ssid && W.ssid === ssid) return { tone: 'ok', text: W.ssid };
  if (!ssid) return { tone: 'warn', text: t('wifi_none') };
  if (!W.error) return { tone: 'warn', text: t('sum_wifi_wait', ssid) };
  return { tone: 'bad', text: t('sum_wifi_bad', ssid, wifiErrText(W.error)) };
}

/* One row of the finish summary: its icon, bold label, result, status dot, and a button back to its step. A failed row gets the
 * primary Fix connection and its result in --bad-text; the fail class lets that wider button wrap below the text on a narrow
 * screen. A skipped or incomplete row keeps the small Change button on the label line, so the result text wraps instead of the
 * button. id: the id of the result text, and with a T suffix of the label block that describes the button; step: the step that
 * the button opens. */
export function SumRow({ id, icon, label, row, step }: { id: string; icon: string; label: string; row: SumResult; step: number }): JSX.Element {
  /* bad: the row failed. */
  const bad = row.tone === 'bad';
  return (
    <div class={`row sumrow${bad ? ' fail' : ''}`}>
      <Icon i={icon} />
      <div class="grow" id={`${id}T`}><b>{label}</b><small class={bad ? 'sumbad' : undefined} id={id}>{row.text}</small></div>
      {row.tone ? <span class={`dot ${row.tone}`} aria-hidden="true" /> : null}
      {!row.tone || row.tone === 'ok'
        ? null
        : (
          <button class={bad ? 'btn primary' : 'btn sm'} type="button" aria-describedby={`${id}T`} onClick={() => setupGo(step)}>
            {t(bad ? 'su_fix' : 'change')}
          </button>
        )}
    </div>
  );
}

/* The heading of one wizard step: its number line, title, and optional lead. */
export interface WizardHeading {
  /* The visible title. */
  title: string;
  /* The lead paragraph below the title, when the step has one. */
  lead?: ComponentChildren;
  /* The id of the step number line, when the step has one. */
  stepNoId?: string;
  /* The id of the title, when the step has one. */
  titleId?: string;
  /* The id of the step number line that describes the title, when the step has one. */
  describedBy?: string;
}

/* The forward button of one wizard step. */
export interface WizardNext {
  /* The visible label. */
  label: ComponentChildren;
  /* True when the button hides. */
  hidden?: boolean;
  /* True when the button has the primary weight. */
  primary?: boolean;
  /* True while the action runs, so the button disables. */
  disabled?: boolean;
  /* True when the button shows as a text link, as the finish of a failed setup, so it does not compete with the Fix connection
   * button of the summary. */
  link?: boolean;
  /* Runs on click. */
  onClick: () => void | Promise<void>;
}

/* The secondary button that continues without completing a step. It sits in the place of the hidden forward button. */
export interface WizardSkip {
  /* The id of the button. The consequence hint takes the same id with an H suffix. */
  id: string;
  /* The visible label: Continue without <step>. */
  label: string;
  /* The consequence hint above the navigation row, which describes the button. */
  hint?: string;
  /* Runs on click. */
  onClick: () => void;
}

/* The right end of the navigation row on one step. */
export interface WizardNav {
  /* Extra elements before the skip and forward buttons. */
  extra?: ComponentChildren;
  /* The skip button, while the step is incomplete. */
  skip?: WizardSkip;
  /* The forward button. */
  next: WizardNext;
}

/* One family step from position 3: its heading and its body below the heading. */
export interface WizardStep {
  /* The heading of the step. */
  heading: WizardHeading;
  /* The body below the heading. */
  body: ComponentChildren;
}

/* The props of the shared wizard. */
export interface SetupWizardProps {
  /* The name of the step container data attribute without its data prefix: step or pstep. */
  stepMark: 'step' | 'pstep';
  /* Returns the id of the heading that labels the section on one step. */
  labelledBy: (step: number) => string;
  /* The heading of the shared language step. */
  language: WizardHeading;
  /* The heading of the shared Wi-Fi step. */
  wifi: WizardHeading;
  /* The wrapper id of the current-network note, when the family markup has one. */
  wifiNowId?: string;
  /* The wrapper id of the Wi-Fi picker, when the family markup has one. */
  wifiBoxId?: string;
  /* True when the Wi-Fi picker mounts now. */
  wifiMounted: boolean;
  /* Runs after a join reaches the picked network, before the shared focus moves to the forward button. */
  onJoined?: () => void;
  /* The id of the forward button. */
  nextId: string;
  /* The id of the Back button, when the family markup has one. */
  backId?: string;
  /* Returns the navigation of one step. */
  nav: (step: number) => WizardNav;
  /* The family steps from position 3: two on a light or power product, one on a heater product. */
  steps: [WizardStep] | [WizardStep, WizardStep];
}

/* Renders one step container with the step data attribute of the family. */
function StepBox({ mark, n, hidden, children }: { mark: 'step' | 'pstep'; n: number; hidden: boolean; children: ComponentChildren }): JSX.Element {
  return mark === 'step'
    ? <div data-step={n} hidden={hidden}>{children}</div>
    : <div data-pstep={n} hidden={hidden}>{children}</div>;
}

/* Renders the heading of one step and its body. */
function StepFrame({ n, total, heading, children }: { n: number; total: number; heading: WizardHeading; children: ComponentChildren }): JSX.Element {
  /* noId: the id of the step text, which describes the heading: the caller's id, else one per step, so every wizard announces the
   * step with its heading. */
  const noId = heading.stepNoId ?? `wzStepNo${n}`;
  return (
    <>
      {/* The step text, then a segmented track with the steps so far filled. The text already names the step, so the track is
        * hidden from screen readers. */}
      <div class="stepline">
        <p class="stepno" id={noId}>{t('step_of', n, total)}</p>
        <span class="stepbar" aria-hidden="true">{Array.from({ length: total }, (_, i) => <i key={i} data-on={i < n ? '' : undefined} />)}</span>
      </div>
      <h1 id={heading.titleId} tabIndex={-1} aria-describedby={heading.describedBy ?? noId}>{heading.title}</h1>
      {heading.lead == null ? null : <p class="lead">{heading.lead}</p>}
      {children}
    </>
  );
}

/* The shared setup wizard. */
export function SetupWizard(props: SetupWizardProps): JSX.Element {
  /* step: the shown step; total: the step count, two shared steps and the family steps; W: the Wi-Fi state. */
  const step = setupStep.value;
  const total = 2 + props.steps.length;
  const W = deviceState.value?.wifi;
  /* shown: the step that the title focus last followed. */
  const shown = useRef(step);
  useEffect(() => {
    /* moved: true when the step changed while setup was already showing. Opening setup does not take the focus. */
    const moved = shown.current !== step && screen.value === 'setup';
    shown.current = step;
    if (!moved) return;
    /* h: the title of the shown step. */
    const h = document.querySelector(`[data-${props.stepMark}="${step}"] h1`) as HTMLElement | null;
    h?.focus();
    scrollTo(0, 0);
  }, [step]);
  /* current: the navigation of the shown step; nextShows: true when its forward button shows. */
  const current = props.nav(step);
  const nextShows = !current.next.hidden;
  /* After a successful join, the forward button takes the focus once it shows, and scrolls into view. */
  useEffect(() => {
    if (!joinFocus.value) return;
    /* A join result from a step that the user already left moves no focus. */
    if (step !== 2) {
      joinFocus.value = false;
      return;
    }
    if (!nextShows) return;
    joinFocus.value = false;
    requestAnimationFrame(() => {
      /* next: the forward button of the navigation row. */
      const next = document.getElementById(props.nextId);
      if (!next) return;
      next.focus({ preventScroll: true });
      next.scrollIntoView({ block: 'nearest', behavior: RM.matches ? 'instant' : 'smooth' });
    });
  }, [joinFocus.value, nextShows, step]);
  /* Tells the wizard that a join reached the picked network, then runs the family callback. */
  function joined(): void {
    joinFocus.value = true;
    props.onJoined?.();
  }
  /* note: the current-network note, which the family may wrap in a fixed id. */
  const note = W?.connected && !joiningSsid.su.value
    ? (
      <div class="note ok" role="status">
        <Icon i={circleCheck} />
        <div><p><b>{t('wifi_now', W.ssid)}</b></p><p>{t('wifi_now_p', W.ip)}</p></div>
      </div>
    )
    : null;
  /* picker: the Wi-Fi picker when it mounts now. */
  const picker = props.wifiMounted ? <WifiPicker id="su" onJoined={joined} /> : null;
  /* extra: the extra actions of the shown step; skip: its skip button; skipH: the id of the skip consequence hint. */
  const extra = current.extra == null ? null : current.extra;
  const skip = current.skip;
  const skipH = skip?.hint ? `${skip.id}H` : undefined;
  /* forward: the forward button of the shown step, or its text link. */
  const forward = current.next.link
    ? (
      <p class="lnkrow">
        <button class="lnk" type="button" id={props.nextId} hidden={current.next.hidden} disabled={current.next.disabled} onClick={current.next.onClick}>
          {current.next.label}
        </button>
      </p>
    )
    : (
      <button
        class={`btn${current.next.primary ? ' primary' : ''}`}
        type="button"
        id={props.nextId}
        hidden={current.next.hidden}
        disabled={current.next.disabled}
        onClick={current.next.onClick}
      >
        <span>{current.next.label}</span>
        <Icon i={chevronRight} />
      </button>
    );
  return (
    <section class="screen" data-screen="setup" aria-labelledby={props.labelledBy(step)} hidden={screen.value !== 'setup'}>
      <div class="setup">
        <StepBox mark={props.stepMark} n={1} hidden={step !== 1}>
          <StepFrame n={1} total={total} heading={props.language}>
            <Seg class="big2" role="group" aria-label={t('language')}>
              {(['en', 'zh'] as const).map(l => (
                <button
                  key={l}
                  type="button"
                  lang={l}
                  aria-pressed={lang.value === l}
                  onClick={() => setLang(l, true)}
                >
                  {l === 'en' ? 'English' : '中文'}
                </button>
              ))}
            </Seg>
          </StepFrame>
        </StepBox>
        <StepBox mark={props.stepMark} n={2} hidden={step !== 2}>
          <StepFrame n={2} total={total} heading={props.wifi}>
            {props.wifiNowId ? <div id={props.wifiNowId}>{note}</div> : note}
            {props.wifiBoxId ? <div id={props.wifiBoxId}>{picker}</div> : picker}
          </StepFrame>
        </StepBox>
        {props.steps.map((s, i) => (
          <StepBox key={i + 3} mark={props.stepMark} n={i + 3} hidden={step !== i + 3}>
            <StepFrame n={i + 3} total={total} heading={s.heading}>{s.body}</StepFrame>
          </StepBox>
        ))}
        {skip?.hint ? <p class="hint navhint" id={skipH}>{skip.hint}</p> : null}
        <div class="navrow">
          <button class="btn" type="button" id={props.backId} style={{ visibility: step === 1 ? 'hidden' : undefined }} onClick={() => setupGo(step - 1, total)}>
            <Icon i={chevronLeft} /><span>{t('back')}</span>
          </button>
          <div class="navend">
            {extra}
            {skip
              ? (
                <button class="btn" type="button" id={skip.id} aria-describedby={skipH} onClick={skip.onClick}>
                  <span>{skip.label}</span><Icon i={chevronRight} />
                </button>
              )
              : null}
            {forward}
          </div>
        </div>
      </div>
    </section>
  );
}
