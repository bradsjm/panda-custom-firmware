/* The print lifecycle diagram: a read-only list on Status and a state picker on Lights. */
import type { JSX } from 'preact';
import { STATES, type LightState, type Profile } from '../api/types';
import { t } from '../i18n';
import { effSpeed, fxFrame, liveTemp, type RGB } from '../lib/fx';
import { fxName } from '../lib/format';
import { st } from '../store';
import { pv } from './Beacon';
import { LedStrip } from './LedStrip';

/* Branch lines: a side branch on phones, a fork on wide panels. */
const FORK = (
  <>
    <svg class="fork narrow" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M0 25H100M50 25V75H100" /></svg>
    <svg class="fork wide" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M50 0V50M25 50H75M25 50V100M75 50V100" /></svg>
  </>
);

/* One lifecycle node. pick renders a button that calls onPick. */
function Node({ id, prof, now, pick, sel, onPick, pct }: {
  id: LightState;
  prof: Record<LightState, Profile>;
  now: LightState | '';
  pick?: boolean;
  sel?: LightState;
  onPick?: (s: LightState) => void;
  pct: number;
}) {
  /* c: the profile; isNow: true for the current state; pinned: a preview runs for it; prog: the progress fill markup. */
  const c = prof[id];
  const isNow = now === id;
  const pinned = pv.value?.state === id;
  const prog = id === 'printing' && pct >= 0 ? <span class="prog" style={{ '--p': `${pct}%` }} aria-hidden="true" /> : null;
  /* frame: the mini strip animation for this state, at the speed the bar would use with the live part-cooling fan and the live temperatures. */
  const frame = (tm: number, pos: (speed: number) => number): RGB[] => {
    /* pr: the printer state, read on each tick. */
    const pr = st.peek()?.printer;
    /* fan: the part-cooling fan percent, which only a live link reports. */
    const fan = pr?.link === 'live' ? pr.fan : null;
    return fxFrame(c, tm, 20, id === 'printing' ? 60 : -1, pos(effSpeed(c, fan)), liveTemp(pr));
  };
  /* inner: the node content, shared by the button and the list item. */
  const inner = (
    <>
      <span class="nh">
        <b>{t(`st_${id}`)}</b>
        {id === 'paused' || id === 'error' ? <span class="vh">{t('life_branch')}</span> : null}
        {isNow ? <span class="nowtag">{t('now')}</span> : null}
      </span>
      <LedStrip n={20} frame={frame} class="mini" />
      <small data-sum={id}>{`${fxName(c.effect)} · ${c.brightness}%`}</small>
      {prog}
    </>
  );
  return pick
    ? <button type="button" class={`node${isNow ? ' now' : ''}${pinned ? ' pinned' : ''}`} data-node={id} aria-pressed={sel === id} onClick={() => onPick?.(id)}>{inner}</button>
    : <div class={`node${isNow ? ' now' : ''}${pinned ? ' pinned' : ''}`} data-node={id} role="listitem" aria-current={isNow ? 'true' : undefined}>{inner}</div>;
}

/* The branch lines and all six lifecycle nodes. */
export function Lifecycle(props: {
  prof: Record<LightState, Profile>;
  now?: LightState | '';
  pick?: boolean;
  sel?: LightState;
  onPick?: (s: LightState) => void;
  pct?: number;
}): JSX.Element {
  return (
    <>
      {FORK}
      {STATES.map(id => <Node key={id} id={id} prof={props.prof} now={props.now ?? ''} pick={props.pick} sel={props.sel} onPick={props.onPick} pct={props.pct ?? -1} />)}
    </>
  );
}
