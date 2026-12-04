// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The power groups of the Device settings page: Protection (the scale and the limits), Output behavior (USB1 follows the AC output,
 * and the AC output after a restart), and Panda Touch with the touch capability. These are setup tasks, so they live in Settings;
 * the Power page links to Protection and Panda Touch through its status rows. Power build only.
 * Contract: each control saves or commands at once with its own result line, as on the former Power page; a switch shows only the
 * reported state, and the select reverts until the saved settings return. */
import type { JSX } from 'preact';
import { useEffect, useState } from 'preact/hooks';
import { t } from '../i18n';
import { saveCfg } from '../api/http';
import { cable, tablet, zap } from '../icons';
import { useCommands, type Line } from '../lib/power';
import type { PwrSettings } from '../api/types';
import { hasTouch, powerCfg, powerState } from '../store';
import { Msg, protSummary, Protection } from './Protection';
import { Section } from './Section';
import { touchSummary, TouchLink } from './TouchLink';

/* The power groups. open, onToggle: the open groups of the page and the toggle report; onPending: reports true while a group holds a
 * waiting change, a running action, or a visible error, so the page keeps that group open when it shows again. */
export function PowerDeviceSettings({ open, onToggle, onPending }: {
  open: ReadonlySet<string>;
  onToggle: (id: string, open: boolean) => void;
  onPending: (id: 'grpPProt' | 'grpPOut' | 'grpPTouch', pending: boolean) => void;
}): JSX.Element | null {
  /* ps, pc: the power state and settings; p: the power snapshot; C: the command runner of the Output behavior group. */
  const ps = powerState.value, pc = powerCfg.value;
  const p = ps?.power;
  const C = useCommands(JSON.stringify(p ?? null));
  /* sl: the save result line of the restart select. */
  const [sl, setSl] = useState<Line>();
  /* outPend: the Output behavior group runs a command or shows a failed command or save. */
  const outPend = !!C.busy.follow || !!C.line.follow?.tone || !!sl?.text;
  useEffect(() => {
    onPending('grpPOut', outPend);
  }, [outPend]);
  if (!p || !pc) return null;
  /* boot: the AC output state after a restart in words; out: the Output behavior summary; s, ts: the Touch summary and its line. */
  const boot = pc.pwr.relay_boot === 'last' ? t('pw_boot_last') : t(pc.pwr.relay_boot);
  const out = t('pw_out_v', boot) + (p.usb1_follow ? ` · ${t('pw_follow_ac')}` : '');
  const s = touchSummary(p.touch);
  const ts = [s.word, s.meta].filter(Boolean).join(' · ');
  /* Saves the AC output state after a restart and shows its result line. The select keeps the saved value until the settings reload. */
  const saveBoot = async (v: PwrSettings['relay_boot']): Promise<void> => {
    try {
      await saveCfg({ pwr: { relay_boot: v } });
      setSl({ text: '', tone: '' });
    } catch (e) {
      setSl({ text: (e as Error).message, tone: 'bad' });
    }
  };
  return (
    <>
      <Section id="grpPProt" icon={zap} title={t('pr_title')} value={protSummary(pc.pwr.protect, p.protect.lockout)} open={open.has('grpPProt')} onToggle={onToggle}>
        <Protection onPending={on => onPending('grpPProt', on)} />
      </Section>
      <Section id="grpPOut" icon={cable} title={t('pw_behavior')} value={out} open={open.has('grpPOut')} onToggle={onToggle}>
        <div class="panel">
          <div class="row">
            <div class="grow"><b id="pwFolL">{t('pw_follow_ac')}</b></div>
            <input type="checkbox" role="switch" id="pwFollow" aria-labelledby="pwFolL" checked={p.usb1_follow} disabled={C.busy.follow} onChange={e => { e.currentTarget.checked = p.usb1_follow; void C.run('follow', 'follow_set', { on: !p.usb1_follow }, true); }} />
          </div>
          <Msg l={C.line.follow} />
          <div class="row">
            <div class="grow"><b id="pwBootL">{t('pw_boot')}</b><small>{t('pw_boot_h')}</small></div>
            <select id="pwBoot" aria-labelledby="pwBootL" value={pc.pwr.relay_boot} onChange={e => { const v = e.currentTarget.value as PwrSettings['relay_boot']; e.currentTarget.value = pc.pwr.relay_boot; void saveBoot(v); }}>
              <option value="off">{t('off')}</option>
              <option value="on">{t('on')}</option>
              <option value="last">{t('pw_boot_last')}</option>
            </select>
          </div>
          <Msg l={sl} />
        </div>
      </Section>
      {hasTouch.value
        ? (
          <Section id="grpPTouch" icon={tablet} title={t('tc_title')} value={ts} tone={s.tone} open={open.has('grpPTouch')} onToggle={onToggle}>
            <TouchLink onPending={on => onPending('grpPTouch', on)} />
          </Section>
        )
        : null}
    </>
  );
}
