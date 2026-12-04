// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Firmware group of the Settings page: the running and other app slots, the image upload to /ota with its progress, and the
 * restart into the other slot. Owner: this part. Contract: the chosen file and the upload state live at module scope, so an upload
 * that runs while another tab shows keeps its progress and its result. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useRef } from 'preact/hooks';
import { t } from '../i18n';
import { info, otaRun } from '../store';
import { cmd, loadInfo } from '../api/http';
import { cpu, fileUp, history, upload } from '../icons';
import { ask } from './Confirm';
import { Icon } from './Icon';
import { Section } from './Section';

/* A status line: its text and its tone. */
type Status = { text: string; tone: '' | 'ok' | 'bad' };

/* The largest app image of each firmware project: the app0 size in products/<slug>/partitions.csv. /api/info reports no slot size,
 * so this table follows the partition tables. The firmware also refuses an image larger than the slot, so a project that the table
 * does not list skips this early check. */
const SLOT_MAX: Readonly<Record<string, number>> = {
  panda_status_open: 0x1f0000,
  panda_jetpack_open: 0x1e0000,
  panda_pwr_open: 0x140000,
  panda_breath_open: 0x1e0000,
};

/* The firmware status line. */
const fwNote = signal<Status>({ text: '', tone: '' });
/* True while the upload meter shows: from the upload start to the result. */
const fwMeter = signal(false);
/* The upload progress in percent. */
const fwPct = signal(0);
/* The chosen firmware file, or null. */
const fwFile = signal<File | null>(null);
/* True while an upload runs, which disables the file chooser and Install. */
const fwBusy = signal(false);

/* Restarts into the other app slot after a confirmation. */
async function stock(): Promise<void> {
  /* sl: the inactive app slot; isStock: true when that slot holds the stock firmware; name: the project and version of that slot. */
  const sl = info.value?.inactive;
  if (!sl || !sl.valid) return;
  const isStock = sl.is_stock;
  const name = `${sl.project} ${sl.version}`;
  if (!await ask(
    t(isStock ? 'stock_t' : 'prev_t'),
    isStock ? [t('stock_p', sl.version), t('stock_p2')] : [t('prev_p', name)],
    t(isStock ? 'stock_yes' : 'prev_yes'),
    isStock,
  )) return;
  try {
    await cmd('boot_inactive');
    fwNote.value = { text: isStock ? t('stock_done', sl.version) : t('prev_done', name), tone: 'ok' };
  } catch (e) {
    fwNote.value = { text: (e as Error).message, tone: 'bad' };
  }
}

/* Uploads a firmware image to /ota with upload progress, then waits for the restart and checks the running build. */
function uploadFw(f: File): void {
  /* inf: the identity before the update; before: its version and build; x: the request. */
  const inf = info.value;
  const before = inf ? { v: inf.version, b: inf.build } : null;
  const x = new XMLHttpRequest();
  fwMeter.value = true;
  fwPct.value = 0;
  fwBusy.value = true;
  /* end: restores the controls after a failure; the chosen file stays for a new try. */
  const end = (text: string): void => {
    fwNote.value = { text, tone: 'bad' };
    fwBusy.value = false;
    otaRun.value = false;
  };
  x.open('POST', '/ota');
  x.setRequestHeader('OTA-Type', 'ota_fw');
  x.setRequestHeader('Content-Type', 'application/octet-stream');
  x.upload.onprogress = e => {
    if (!e.lengthComputable) return;
    /* pct: the upload percentage. */
    const pct = Math.round(e.loaded / e.total * 100);
    fwPct.value = pct;
    fwNote.value = { text: t('fw_up', pct), tone: '' };
  };
  x.timeout = 300000;
  x.onerror = () => end(t('fw_lost'));
  x.ontimeout = () => end(t('fw_lost'));
  x.onload = () => {
    void (async () => {
      /* j: the JSON answer. */
      let j: { ok?: boolean; error?: string; restart_ms?: number } | null = null;
      try {
        j = JSON.parse(x.responseText) as { ok?: boolean; error?: string; restart_ms?: number };
      } catch {
        /* not JSON */
      }
      if (x.status !== 200 || !j || !j.ok) {
        end((j && j.error) || t('err_http', x.status));
        return;
      }
      fwPct.value = 100;
      fwNote.value = { text: t('fw_restart'), tone: '' };
      await new Promise(r => setTimeout(r, (j.restart_ms || 1500) + 3000));
      for (let i = 0; i < 45; i++) {
        try {
          await loadInfo();
          break;
        } catch {
          await new Promise(r => setTimeout(r, 2000));
        }
      }
      otaRun.value = false;
      fwBusy.value = false;
      fwFile.value = null;
      /* now: the identity after the update. */
      const now = info.value;
      if (!now || !before) fwNote.value = { text: t('fw_noanswer'), tone: 'bad' };
      else if (now.version !== before.v || now.build !== before.b) fwNote.value = { text: t('fw_ok', now.version, now.build), tone: 'ok' };
      else fwNote.value = { text: t('fw_same', now.version), tone: 'bad' };
      fwMeter.value = false;
    })();
  };
  otaRun.value = true;
  x.send(f);
}

/* Checks the chosen file, then asks before installing it. The size limit is the app slot of the running firmware project. */
async function install(): Promise<void> {
  /* f: the chosen file; head: its first byte; max: the slot size of the running project, or undefined when the table lacks it. */
  const f = fwFile.value;
  if (!f) return;
  const head = new Uint8Array(await f.slice(0, 1).arrayBuffer())[0];
  if (head !== 0xe9) {
    fwNote.value = { text: t('fw_not_app'), tone: 'bad' };
    return;
  }
  const max = SLOT_MAX[info.value?.project ?? ''];
  if (max !== undefined && f.size > max) {
    fwNote.value = { text: t('fw_too_big'), tone: 'bad' };
    return;
  }
  if (!await ask(t('fw_ask_t'), [t('fw_ask_p', f.name)], t('fw_install'))) return;
  uploadFw(f);
}

/* The Firmware group. open, onToggle: the open groups of the page and the toggle report; onPending: reports true while the group
 * holds a chosen file, an upload, or a firmware error, so Settings opens it when the page shows again. */
export function FirmwareUpdate({ open, onToggle, onPending }: {
  open: ReadonlySet<string>;
  onToggle: (id: string, open: boolean) => void;
  onPending: (pending: boolean) => void;
}): JSX.Element {
  /* fileRef: the file input; inf: the firmware identity; slot: the inactive app slot, or null. */
  const fileRef = useRef<HTMLInputElement>(null);
  const inf = info.value;
  const slot = inf ? inf.inactive : null;
  /* pend: a chosen file, a running upload, or a firmware error. */
  const pend = fwMeter.value || !!fwFile.value || fwNote.value.tone === 'bad';
  useEffect(() => {
    onPending(pend);
  }, [pend]);
  /* Keeps the file input on the chosen file: it puts back a file that was chosen before the page last closed, so the input names the
   * file that Install sends, and it clears the input after a successful update. */
  useEffect(() => {
    /* el: the file input; f: the chosen file. */
    const el = fileRef.current, f = fwFile.value;
    if (!el || (el.files?.[0] ?? null) === f) return;
    if (!f) {
      el.value = '';
      return;
    }
    /* dt: the file list that holds the chosen file. */
    const dt = new DataTransfer();
    dt.items.add(f);
    el.files = dt.files;
  }, [fwFile.value]);
  /* fwVer, fwMeta, fwDet, slotText: the firmware rows; they stay empty until the identity arrives. */
  const fwVer = inf ? t('fw_version', inf.version) : '';
  const fwMeta = inf ? t('fw_running', inf.project, inf.running) : '';
  const fwDet = inf ? `${inf.product} · build ${inf.build} · ESP-IDF ${inf.idf} · ${inf.chip} · MAC ${inf.mac}` : '';
  const slotText = inf
    ? slot
      ? `${slot.label}: ${slot.project} ${slot.version}${slot.is_stock ? ' · ' + t('slot_stock') : ''}${slot.valid ? '' : ' · ' + t('slot_invalid')}`
      : t('slot_empty')
    : '';
  /* note: the status line. */
  const note = fwNote.value;
  return (
    <Section id="grpFw" icon={cpu} title={t('firmware')} value={fwVer} open={open.has('grpFw')} onToggle={onToggle}>
      <div class="panel">
        <div class="row"><Icon i={cpu} /><div class="grow"><b id="fwVer">{fwVer}</b><small id="fwMeta">{fwMeta}</small></div></div>
        <div class="row"><div class="grow"><b>{t('fw_details')}</b><small class="mono" id="fwDet">{fwDet}</small></div></div>
        <div class="row">
          <Icon i={history} />
          <div class="grow"><b>{t('fw_other')}</b><small id="slotMeta">{slotText}</small></div>
          <button class="btn sm" type="button" id="stockBtn" hidden={!(slot && slot.valid)} onClick={() => { void stock(); }}>
            <Icon i={history} /><span>{t(slot?.is_stock ? 'stock' : 'prev')}</span>
          </button>
        </div>
        <div class="upload">
          <Icon i={fileUp} />
          <div>{t('fw_choose')}</div>
          <input
            type="file"
            accept=".bin,application/octet-stream"
            id="fwFile"
            aria-label={t('fw_file')}
            ref={fileRef}
            disabled={fwBusy.value}
            onChange={e => {
              /* f: the chosen file. */
              const f = e.currentTarget.files?.[0] ?? null;
              fwFile.value = f;
              fwNote.value = { text: f ? f.name : '', tone: '' };
            }}
          />
        </div>
        <div class="meter" id="fwMeter" hidden={!fwMeter.value}><span style={{ width: `${fwPct.value}%` }} /></div>
        <div class="btns">
          <button class="btn primary" type="button" id="fwGo" disabled={!fwFile.value || fwBusy.value} onClick={() => { void install(); }}>
            <Icon i={upload} /><span>{t('fw_install')}</span>
          </button>
          <span class={`msg${note.tone ? ' ' + note.tone : ''}`} id="fwMsg" role="status">{note.text}</span>
        </div>
      </div>
    </Section>
  );
}
