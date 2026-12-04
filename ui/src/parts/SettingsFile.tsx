// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Settings file group of the Settings page: the export of the settings document as a JSON file, and the import of such a file
 * after the checks of lib/settingsFile.ts and a confirmation that lists the changed groups. Owner: this part. Contract: GET and
 * POST /api/settings of the build family; __PD_FAMILY__ picks the schema at build time, so each bundle keeps only its own. */
import type { JSX, TargetedEvent } from 'preact';
import { useState } from 'preact/hooks';
import { t } from '../i18n';
import { cfg, deviceCfg, heaterCfg, info, powerCfg } from '../store';
import { get, saveCfg } from '../api/http';
import { GROUPS, HGROUPS, type Group } from '../api/types';
import { download, fileUp, save, upload } from '../icons';
import { HSCHEMA, PSCHEMA, SCHEMA, checkObj, differs } from '../lib/settingsFile';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Section } from './Section';
import { toast } from './Toast';

/* A status line: its text and its tone. */
type Status = { text: string; tone: '' | 'ok' | 'bad' };

/* Returns true when the value names a light settings group. */
const isGroup = (g: string): g is Group => GROUPS.some(x => x === g);

/* Downloads the settings document as a JSON file, with the passwords and access codes when cred is true. */
async function exportFile(cred: boolean): Promise<void> {
  try {
    /* doc: the settings document; a: the download link. */
    const doc = await get<Record<string, unknown>>('/api/settings' + (cred ? '?credentials=1' : ''));
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' }));
    /* slug: the product slug from the firmware project name, such as panda-jetpack. */
    const slug = (info.value?.project ?? 'panda').replace(/_open$/, '').replace(/_/g, '-');
    a.download = `${slug}-${deviceCfg.value?.device.hostname ?? ''}.json`;
    document.body.append(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  } catch (e) {
    toast((e as Error).message);
  }
}

/* Returns the settings groups that the checked document changes, in the order of the firmware change groups. */
function changedGroups(doc: Record<string, unknown>): Group[] {
  if (__PD_FAMILY__ === 'power') {
    /* pc: the power settings view. */
    const pc = powerCfg.value;
    if (!pc) return [];
    return [...(['device', 'wifi', 'ha'] as const).filter(g => g in doc && differs(doc[g], pc[g])), ...('pwr' in doc && differs(doc.pwr, pc.pwr) ? ['power' as const] : [])];
  }
  if (__PD_FAMILY__ === 'heater') {
    /* hc: the heater settings view. */
    const hc = heaterCfg.value;
    return hc ? HGROUPS.filter(g => g in doc && differs(doc[g], hc[g])) : [];
  }
  /* lc: the light settings view; groups: its groups by name, for the comparison. */
  const lc = cfg.value;
  if (!lc) return [];
  const groups = lc as unknown as Record<Group, Record<string, unknown>>;
  return Object.keys(doc).filter(isGroup).filter(g => {
    /* next: the group in the file; nextFields: its values; prev: the group on the device. */
    const next = doc[g];
    if (g === 'source') return JSON.stringify(next) !== JSON.stringify(lc.source);
    const nextFields = next as Record<string, unknown>;
    const prev = groups[g];
    /* now: the group as the device holds it, for the compared keys. */
    const now: Record<string, unknown> = {};
    Object.keys(nextFields).forEach(k => {
      now[k] = prev[k];
    });
    return JSON.stringify(next) !== JSON.stringify(now);
  });
}

/* The Settings file group. open, onToggle: the open groups of the page and the toggle report. */
export function SettingsFile({ open, onToggle }: { open: ReadonlySet<string>; onToggle: (id: string, open: boolean) => void }): JSX.Element {
  /* expCred: true while the export includes passwords and access codes; impNote: the import status line. */
  const [expCred, setExpCred] = useState(false);
  const [impNote, setImpNote] = useState<Status>({ text: '', tone: '' });
  /* Reads, checks, and saves a settings file. */
  const importFile = async (e: TargetedEvent<HTMLInputElement>): Promise<void> => {
    /* f: the chosen file; doc: the parsed and checked document. */
    const f = e.currentTarget.files?.[0];
    e.currentTarget.value = '';
    if (!f) return;
    let doc: Record<string, unknown> = {};
    try {
      if (f.size > 16384) throw new Error(t('imp_big'));
      /* raw: the parsed file; rest: the document without its version. */
      const raw: unknown = JSON.parse(await f.text());
      if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw new Error(t('imp_version'));
      const rest: Record<string, unknown> = { ...(raw as Record<string, unknown>) };
      if (rest.version !== 1) throw new Error(t('imp_version'));
      delete rest.version;
      /* A file of another product family fails before any save: each family has a top-level section that the others lack. */
      if ((__PD_FAMILY__ === 'power' ? ['light', 'source', 'printer', 'heater'] : __PD_FAMILY__ === 'heater' ? ['light', 'pwr'] : ['pwr', 'heater']).some(k => k in rest)) {
        throw new Error(t('imp_family'));
      }
      doc = checkObj('', __PD_FAMILY__ === 'power' ? PSCHEMA : __PD_FAMILY__ === 'heater' ? HSCHEMA : SCHEMA, rest);
    } catch (err) {
      setImpNote({ text: err instanceof SyntaxError ? t('imp_json') : (err as Error).message, tone: 'bad' });
      return;
    }
    /* changed: the groups that differ. */
    const changed = changedGroups(doc);
    if (!changed.length) {
      setImpNote({ text: t('imp_same'), tone: 'ok' });
      return;
    }
    /* ul: the list of changed groups for the dialog. */
    const ul = <ul class="chk">{changed.map(g => <li key={g}>{t(`grp_${g}`)}</li>)}</ul>;
    if (!await ask(t('imp_t'), [t('imp_p', f.name), ul, t('imp_p2')], t('imp_yes'))) return;
    try {
      /* r: the save answer. */
      const r = await saveCfg({ version: 1, ...doc });
      setImpNote({ text: t('imp_ok', (r.changed || changed).map(g => t(`grp_${g}`)).join(', ')), tone: 'ok' });
    } catch (err) {
      setImpNote({ text: (err as Error).message, tone: 'bad' });
    }
  };
  return (
    <Section id="grpFile" icon={fileUp} title={t('sfile')} open={open.has('grpFile')} onToggle={onToggle}>
      <div class="panel">
        <div class="row"><Icon i={save} /><div class="grow"><b>{t('sfile_title')}</b><small>{t('sfile_hint')}</small></div></div>
        <div class="row">
          <div class="grow"><b id="expCredL">{t('exp_cred')}</b><small>{t('exp_cred_hint')}</small></div>
          <input type="checkbox" role="switch" id="expCred" aria-labelledby="expCredL" checked={expCred} onChange={e => setExpCred(e.currentTarget.checked)} />
        </div>
        <div class="btns" style={{ 'border-top': '1px solid var(--line)' }}>
          <button class="btn sm" type="button" id="exp" onClick={() => { void exportFile(expCred); }}><Icon i={download} /><span>{t('export')}</span></button>
          <label class="btn sm">
            <Icon i={upload} /><span>{t('import')}</span>
            <input type="file" accept=".json,application/json" class="vh" id="imp" onChange={e => { void importFile(e); }} />
          </label>
          <span class={`msg${impNote.tone ? ' ' + impNote.tone : ''}`} id="impMsg" role="status">{impNote.text}</span>
        </div>
      </div>
    </Section>
  );
}
