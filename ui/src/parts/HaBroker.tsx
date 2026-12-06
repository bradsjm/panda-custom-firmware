// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The Home Assistant broker form parts that the Home Assistant page and the light and power setup flows share: the broker fields,
 * the Connect row with its wait counter and checks, the wait loop, and the failed-connection text. Owner: the forms that use them.
 * Contract: the fields edit one BrokerVals draft (lib/draft.ts); each form checks it with checkHa (lib/haCheck.ts) and sends its
 * own patch. */
import type { JSX } from 'preact';
import { t, type Key } from '../i18n';
import type { CoreSettings } from '../api/types';
import { loaderCircle } from '../icons';
import { haErrText } from '../lib/fwError';
import { Icon } from './Icon';
import { Checks } from './Note';
import { PasswordInput } from './PasswordInput';

/* The broker field values as typed. */
export interface BrokerVals {
  /* The broker address. */
  host: string;
  /* The broker port as typed. */
  port: string;
  /* The broker user name. */
  user: string;
  /* A new broker password, or empty to keep the saved one. */
  pass: string;
}

/* A status line: its text, built at render time so that a language change also changes a line that shows, and its tone. */
export type Line = { text: () => string; tone: '' | 'ok' | 'bad' };

/* A running wait: its whole elapsed seconds and its deadline in seconds. */
export type Wait = { n: number; of: number };

/* The field errors of the broker form: the address error and the port error. */
export type BrokerErr = { host: string; port: string };

/* Returns the saved broker values as the fields show them. The saved password never shows, so its field starts empty. */
export const brokerVals = (c: CoreSettings | null): BrokerVals => ({ host: c?.ha.host ?? '', port: c ? String(c.ha.port) : '', user: c?.ha.user ?? '', pass: '' });

/* Returns the failed-connection text: the broker error that the device reports, in the UI words when they are known, or the
 * generic text when the device reports none. */
export const brokerFail = (err: string | null | undefined): string => (err ? t('ha_line_bad', haErrText(err)) : t('ha_cant'));

/* The checks of a broker failure, one list for the setup wizards and the Home Assistant page. */
export const HA_CHECKS: Key[] = ['chk_ha_addr', 'chk_ha_run', 'chk_ha_user', 'chk_ha_lan'];

/* Waits once a second, up to `of` seconds, until done returns true, and reports each elapsed second, then null at the end. The
 * first check follows the first second, because the old broker state can show for a moment after a save. Returns done(). */
export async function waitUntil(of: number, done: () => boolean, tick: (w: Wait | null) => void): Promise<boolean> {
  tick({ n: 0, of });
  for (let i = 1; i <= of; i++) {
    await new Promise(r => setTimeout(r, 1000));
    tick({ n: i, of });
    if (done()) break;
  }
  tick(null);
  return done();
}

/* The broker address, port, user, and password fields. idp: the id prefix of the fields; v: the shown values; set: changes some
 * values; err: the field errors; clearErr: clears the error of one field on its input; passSet: a password is saved, so an empty
 * field keeps it; top: the address field starts with a line, because a row comes before it. Each label element holds only the
 * field name; the hints and errors sit outside it and describe the field. */
export function BrokerFields({ idp, v, set, err, clearErr, passSet, top = false }: {
  idp: string;
  v: BrokerVals;
  set: (p: Partial<BrokerVals>) => void;
  err: BrokerErr;
  clearErr: (f: keyof BrokerErr) => void;
  passSet: boolean;
  top?: boolean;
}): JSX.Element {
  return (
    <>
      <div class={top ? 'field topline' : 'field'}>
        <label class="lbl" for={`${idp}Host`}>{t('ha_host')}</label>
        <input
          type="text"
          id={`${idp}Host`}
          inputMode="url"
          autoComplete="off"
          placeholder={t('ha_host_ph')}
          aria-describedby={`${idp}HostE`}
          aria-invalid={err.host ? 'true' : undefined}
          value={v.host}
          onInput={e => {
            set({ host: e.currentTarget.value });
            clearErr('host');
          }}
        />
        <small class="msg bad" id={`${idp}HostE`} role="alert">{err.host}</small>
      </div>
      {/* The port error spans the pair under both fields and describes the port field. */}
      <div class="pair">
        <div>
          <label class="lbl" for={`${idp}Port`}>{t('port')}</label>
          <input
            type="number"
            id={`${idp}Port`}
            min={1}
            max={65535}
            aria-describedby={`${idp}PortE`}
            aria-invalid={err.port ? 'true' : undefined}
            value={v.port}
            onInput={e => {
              set({ port: e.currentTarget.value });
              clearErr('port');
            }}
          />
        </div>
        <div>
          <label class="lbl" for={`${idp}User`}>{t('user')}</label>
          <input type="text" id={`${idp}User`} autoComplete="off" value={v.user} onInput={e => set({ user: e.currentTarget.value })} />
        </div>
        <small class="msg bad" id={`${idp}PortE`} role="alert">{err.port}</small>
      </div>
      <div class="field topline">
        <label class="lbl" for={`${idp}Pass`}>{t('password')}</label>
        <PasswordInput
          id={`${idp}Pass`}
          value={v.pass}
          onInput={p => set({ pass: p })}
          autocomplete="new-password"
          placeholder={passSet ? t('pw_keep') : ''}
          describedBy={passSet ? `${idp}PassH` : undefined}
        />
        {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved broker password. */}
        {passSet ? <small class="hint fieldhint" id={`${idp}PassH`}>{t('pw_keep_h')}</small> : null}
      </div>
    </>
  );
}

/* The Connect row of a setup broker form: the submit button, the status line with its wait counter, and, after a failure, the
 * collapsed list of documented causes. idp: the id prefix; busy: a save or wait runs; primary: Connect is the primary action;
 * line: the status line; wait: the running wait, or null. The status region speaks each wait start with its time limit, then the
 * result; the counter sits outside it, so the count is not announced. */
export function ConnectRow({ idp, busy, primary, line, wait }: {
  idp: string;
  busy: boolean;
  primary: boolean;
  line: Line;
  wait: Wait | null;
}): JSX.Element {
  return (
    <>
      <div class="btns topline">
        <button class={`btn${primary ? ' primary' : ''}`} type="submit" id={`${idp}Go`} disabled={busy}>
          {busy ? <Icon i={loaderCircle} spin /> : null}
          <span>{busy ? t('connecting') : t('connect')}</span>
        </button>
        <span class={`msg${line.tone ? ' ' + line.tone : ''}`} id={`${idp}Msg`} role="status">
          {line.text()}
          {wait ? <span class="vh"> {t('wait_limit', wait.of)}</span> : null}
        </span>
        {wait ? <span class="msg secs" aria-hidden="true">{t('wait_secs', wait.n, wait.of)}</span> : null}
      </div>
      {line.tone === 'bad' ? <Checks items={HA_CHECKS.map(k => t(k))} /> : null}
    </>
  );
}
