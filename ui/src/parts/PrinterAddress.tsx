// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The printer address switch and IP field, shared by Device and Setup. */
import type { ComponentChildren, JSX } from 'preact';
import { t } from '../i18n';
import { IPV4 } from '../lib/format';

/* Returns the address error: an empty string, ip_bad, or ip_need. */
export function ipError(ip: string, auto: boolean): string {
  /* v: the trimmed address. */
  const v = ip.trim();
  if (auto || IPV4.test(v)) return '';
  return t(v ? 'ip_bad' : 'ip_need');
}

/* The automatic-address switch, the IP field, its hint, and its error. after renders under the field, for example the save line
 * of a fixed address on the Device settings page. The label element holds only the field name, so the hint and the error do not
 * join the accessible name; they describe the field instead. */
export function PrinterAddress({ id, auto, onAuto, ip, onIp, error, after }: {
  id: 'dev' | 'b';
  auto: boolean;
  onAuto: (v: boolean) => void;
  ip: string;
  onIp: (v: string) => void;
  error: string;
  after?: ComponentChildren;
}): JSX.Element {
  return (
    <>
      <div class="row" style={{ 'border-top': '1px solid var(--line)' }}>
        <div class="grow"><b id={`${id}AutoL`}>{t('auto_addr')}</b><small id={`${id}AutoH`}>{t('auto_addr_h')}</small></div>
        <input type="checkbox" role="switch" id={`${id}Auto`} aria-labelledby={`${id}AutoL`} aria-describedby={`${id}AutoH`} checked={auto} onChange={e => onAuto(e.currentTarget.checked)} />
      </div>
      <div class="field" style={{ 'border-top': '1px solid var(--line)' }}>
        <label class="lbl" for={`${id}Ip`}>{t('pr_ip')}</label>
        <input
          type="text"
          id={`${id}Ip`}
          class="mono"
          inputMode="decimal"
          autoComplete="off"
          aria-describedby={auto ? `${id}IpH ${id}IpE` : `${id}IpE`}
          readOnly={auto}
          placeholder={auto ? (id === 'b' ? t('ip_auto_ph') : '') : '192.168.1.42'}
          value={ip}
          aria-invalid={error ? 'true' : undefined}
          onInput={e => onIp(e.currentTarget.value)}
        />
        {auto ? <small class="hint fieldhint" id={`${id}IpH`}>{t(id === 'b' ? 'ip_auto_b' : 'ip_auto')}</small> : null}
        <small class="msg bad" id={`${id}IpE`} role="alert">{error}</small>
      </div>
      {after}
    </>
  );
}
