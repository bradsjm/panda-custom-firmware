// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The music block: microphone status, the live level meter with a beat mark, and the music profile fields.
 * The Lights page shows it for the Music choice and for Between prints Music. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { MUSIC_FXS, MUSIC_PALS, type AudioDoc, type MicState, type MusicFx, type MusicProfile } from '../api/types';
import { get } from '../api/http';
import { hasText, t, type Key } from '../i18n';
import { mic } from '../icons';
import { Icon } from './Icon';
import { Range } from './Range';
import { Seg } from './Seg';
import { ColorPick } from './ColorPick';

/* The segment indexes of the level meter. */
const SEGS = Array.from({ length: 12 }, (_, i) => i);

/* The time between two level meter requests in milliseconds, about four per second. */
const AUDIO_POLL_MS = 250;

/* Tracks whether the browser tab is visible, so polling stops in a background tab. */
function usePageVisible(): boolean {
  /* vis: true while the tab is visible. */
  const [vis, setVis] = useState(document.visibilityState !== 'hidden');
  useEffect(() => {
    /* onVis: copies the current visibility into the state. */
    const onVis = (): void => setVis(document.visibilityState !== 'hidden');
    document.addEventListener('visibilitychange', onVis);
    return () => document.removeEventListener('visibilitychange', onVis);
  }, []);
  return vis;
}

/* The live sound level and a beat mark from GET /api/audio. It polls only while on is true and the tab is visible. */
function LevelMeter({ on }: { on: boolean }): JSX.Element {
  /* lv: the last level, 0 to 255, or null without a running reading; beat: true for one poll after beat_seq changed. */
  const [lv, setLv] = useState<number | null>(null);
  const [beat, setBeat] = useState(false);
  /* vis: true while the tab is visible. */
  const vis = usePageVisible();
  useEffect(() => {
    if (!on || !vis) {
      setLv(null);
      setBeat(false);
      return;
    }
    /* stop: set when the effect ends; timer: the next poll; last: the beat counter of the previous answer. */
    let stop = false;
    let timer: number | undefined;
    let last: number | null = null;
    /* poll: reads one answer, then schedules the next, so slow answers never pile up. */
    const poll = async (): Promise<void> => {
      /* t0: the start of this request. */
      const t0 = Date.now();
      try {
        /* a: the audio answer; live: true when the microphone captures. */
        const a = await get<AudioDoc>('/api/audio');
        if (stop) return;
        const live = a.stage === 'running';
        setLv(live ? a.level : null);
        setBeat(live && last !== null && a.beat_seq !== last);
        last = a.beat_seq;
      } catch {
        if (stop) return;
        setLv(null);
        setBeat(false);
        last = null;
      }
      timer = window.setTimeout(poll, Math.max(0, AUDIO_POLL_MS - (Date.now() - t0)));
    };
    void poll();
    return () => {
      stop = true;
      window.clearTimeout(timer);
    };
  }, [on, vis]);
  /* pct: the level in percent for the bar and the readout. */
  const pct = lv === null ? 0 : Math.round((Math.max(0, Math.min(255, lv)) * 100) / 255);
  /* lit: the lit segments of the level meter. */
  const lit = Math.round((pct * 12) / 100);
  /* word: the readout text, which the meter also speaks as its value. */
  const word = lv === null ? t('sound_none') : `${pct}%`;
  return (
    <div class="lvl">
      {/* The readout is silent for screen readers: an output is a live region, and four readings per second would interrupt. The meter carries the value. */}
      <span class="lbl lvlhead">
        <span id="lvlL">{t('sound_level')}</span>
        <output id="lvlOut" aria-hidden="true">{word}</output>
        {/* The beat mark lights in the accent color for one reading after each beat. */}
        <span class="beatmark" id="beatMark" data-on={beat ? '' : undefined}><span class="dot" />{t('beat')}</span>
      </span>
      {/* The level as 12 segments in --text on a --well track, with no colored zones: the level follows the sensitivity, so it has
        * no clipping range. */}
      <div class="vu" role="meter" aria-labelledby="lvlL" aria-valuemin={0} aria-valuemax={100} aria-valuenow={pct} aria-valuetext={word}>
        {SEGS.map(i => <i key={i} data-on={i < lit ? '' : undefined} />)}
      </div>
    </div>
  );
}

/* The microphone row: its state from light.mic, with a hint that says what to do when it does not listen. */
function MicRow({ state, power }: { state: MicState; power: boolean }): JSX.Element {
  /* tone: the dot class; word: the state word; hint: the line under the title. */
  const tone = state === 'running' ? 'ok' : state === 'failed' ? 'bad' : '';
  const word = t(state === 'running' ? 'mic_running' : state === 'failed' ? 'mic_failed' : 'mic_off');
  const hint = state === 'failed' ? t('mic_failed_h') : state === 'off' ? t(power ? 'mic_wait_h' : 'mic_off_h') : t('mic_on_h');
  return (
    <div class="row" id="micRow">
      <Icon i={mic} />
      <div class="grow"><b>{t('mic')}</b><small id="micHint">{hint}</small></div>
      <span class="val micstate" id="micState" role="status" data-tone={tone || undefined}>
        <span class={`dot ${tone}`} />
        <span>{word}</span>
      </span>
    </div>
  );
}

/* The music block without a panel frame. set saves one change; slow marks a slider or color change for the debounce. */
export function MusicBlock({ m, set, meter, micState, power }: {
  m: MusicProfile;
  set: (p: Partial<MusicProfile>, slow?: boolean) => void;
  meter: boolean;
  micState: MicState;
  power: boolean;
}): JSX.Element {
  /* pal: the palette, fixed when an older device does not report one. */
  const pal = m.palette ?? 'fixed';
  /* palH: the description key of the palette, which Fixed omits. */
  const palH = `mpal_${pal}_h` as Key;
  return (
    <div class="musicblock">
      <MicRow state={micState} power={power} />
      <LevelMeter on={meter} />
      <div class="editor" id="musicEd">
        <div class="form2">
          {/* Seven effects do not fit a segmented control on a phone, so the effect is a menu like the printer state effects. */}
          <div class="full">
            <label>
              <span class="lbl">{t('effect')}</span>
              <select data-mk="effect" value={m.effect} aria-describedby="mfxH" onChange={e => set({ effect: e.currentTarget.value as MusicFx })}>
                {MUSIC_FXS.map(k => <option key={k} value={k}>{t(`mfx_${k}`)}</option>)}
              </select>
            </label>
            <small class="hint fieldhint" id="mfxH">{t(`mfx_${m.effect}_h`)}</small>
          </div>
          {/* The palette picks where the base color comes from. It takes a full row, so the three labels stay on one line from 320 px. */}
          <div class="full">
            <span class="lbl" id="mpalL">{t('music_colors')}</span>
            <Seg class="wide" role="group" aria-labelledby="mpalL" aria-describedby={hasText(palH) ? 'mpalH' : undefined}>
              {MUSIC_PALS.map(k => (
                <button key={k} type="button" data-mpal={k} aria-pressed={pal === k} onClick={() => set({ palette: k })}>{t(`mpal_${k}`)}</button>
              ))}
            </Seg>
            {hasText(palH) ? <small class="hint fieldhint" id="mpalH">{t(palH)}</small> : null}
          </div>
          {/* The music color: six quick colors and the native picker. */}
          <ColorPick value={m.color} onPick={c => set({ color: c }, true)} />
          {/* Each slider takes its name from the label word and its spoken value from aria-valuetext, so the visible output stays silent. */}
          <label>
            <span class="lbl"><span id="mbriL">{t('brightness')}</span> <output aria-hidden="true">{m.brightness}%</output></span>
            <Range min={0} max={100} value={m.brightness} data-mk="brightness" aria-labelledby="mbriL" aria-valuetext={`${m.brightness}%`} onInput={e => set({ brightness: +e.currentTarget.value }, true)} />
          </label>
          <div>
            <label>
              <span class="lbl"><span id="msnL">{t('sensitivity')}</span> <output aria-hidden="true">{m.sensitivity}</output></span>
              <Range min={1} max={100} value={m.sensitivity} data-mk="sensitivity" aria-labelledby="msnL" ends={[t('low'), t('high')]} aria-describedby="msnH" onInput={e => set({ sensitivity: +e.currentTarget.value }, true)} />
            </label>
            <small class="hint fieldhint" id="msnH">{t('sensitivity_h')}</small>
          </div>
          <div>
            <label>
              <span class="lbl"><span id="mspL">{t('music_speed')}</span> <output aria-hidden="true">{m.speed}</output></span>
              <Range min={1} max={100} value={m.speed} data-mk="speed" aria-labelledby="mspL" ends={[t('slow'), t('fast')]} aria-describedby="mspH" onInput={e => set({ speed: +e.currentTarget.value }, true)} />
            </label>
            <small class="hint fieldhint" id="mspH">{t('music_speed_h')}</small>
          </div>
        </div>
      </div>
    </div>
  );
}
