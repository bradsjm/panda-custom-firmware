// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The words for how this device gets printer data, shared by the Status and Settings screens. */
import { lang, t, type Key } from '../i18n';
import { arrowLeftRight, cable, loaderCircle, search, unplug, wifiOff } from '../icons';
import type { Link, PrinterState, Relay } from '../api/types';
import { lastUpdate } from './format';

/* Marks the place of the relay address in a split title template. */
const MARK = '\u0001';

/* The connection facts of one view: an icon, a title around the optional relay address, and a detail line. */
export interface ConnText {
  /* The sharing role that the text describes. */
  role: Relay;
  /* The row icon. */
  icon: string;
  /* True when the icon spins, for a phase that ends by itself. */
  spin: boolean;
  /* The title text before the relay address, or the whole title. */
  pre: string;
  /* The relay address to show as a link, or "". */
  ip: string;
  /* The title text after the relay address. */
  post: string;
  /* True when the title is a technical line in monospace. */
  mono: boolean;
  /* The detail line under the title. */
  detail: string;
}

/* Splits a title template with one {0} around the relay address. */
function around(key: Key, ip: string): { pre: string; ip: string; post: string } {
  /* pre, post: the template text on both sides of the address mark. */
  const [pre, post = ''] = t(key, MARK).split(MARK);
  return { pre, ip, post };
}

/* Returns the signal phrase of the Connection detail, or "" when the signal is unknown.
   P: the printer state; role: the sharing role; view: the screen, which selects a fragment or a sentence. */
function signal(P: PrinterState, role: Relay, view: 'status' | 'settings'): string {
  /* self, relay: the smoothed signals of this device and of the followed relay, null when unknown or absent. */
  const self = P.rssi_smooth ?? null, relay = P.relay_rssi ?? null;
  /* set: true for the sentence form of the Settings screen. */
  const set = view === 'settings';
  if (role === 'direct') return self === null ? '' : t(set ? 'cn_set_sig' : 'cn_sig', self);
  if (role !== 'follow' || relay === null) return '';
  if (self === null) return t(set ? 'cn_set_sig_relay' : 'cn_sig_relay', relay);
  return t(set ? 'cn_set_sig_cmp' : 'cn_sig_cmp', relay, self);
}

/* Returns the Bambu connection text for the Status screen or the Settings screen.
   P: the printer state; bound: a printer is bound; ip: the printer address this device connects to. */
export function connText(P: PrinterState, bound: boolean, ip: string, view: 'status' | 'settings'): ConnText {
  /* role: the sharing role; rip: the address of the followed device; age: the last update phrase. */
  const role = P.relay, rip = P.relay_ip, age = lastUpdate(P.age_s);
  /* sig: the signal phrase of a direct or following role, or "". */
  const sig = signal(P, role, view);
  /* gap: the space between two sentences, which Chinese text does not use. */
  const gap = lang.value === 'zh' ? '' : ' ';
  /* base: the fields that most roles share. */
  const base = { role, spin: false, ip: '', post: '', mono: false };
  switch (role) {
    case 'direct':
      return view === 'settings'
        ? { ...base, icon: cable, pre: t('conn_bambu', ip || t('unknown').toLowerCase()), mono: true, detail: [t('cn_set_direct'), sig].filter(Boolean).join(gap) }
        : { ...base, icon: cable, pre: t('cn_direct_t'), detail: [ip ? t('cn_port', ip) : '', t('cn_share'), sig, age].filter(Boolean).join(' · ') };
    case 'follow':
      if (!rip) {
        return { ...base, icon: loaderCircle, spin: true, pre: t('cn_follow_wait_t'), detail: view === 'settings' ? t('cn_set_follow', ip) : t('cn_follow_wait_p') };
      }
      return {
        ...base, ...around('cn_follow_t', rip), icon: arrowLeftRight,
        detail: view === 'settings' ? [t('cn_set_follow', ip), sig].filter(Boolean).join(gap) : [t('cn_follow_p'), sig, age].filter(Boolean).join(' · '),
      };
    case 'listen':
      return { ...base, icon: search, pre: t('cn_listen_t'), detail: t('cn_listen_p') };
    case 'claim':
      return { ...base, icon: loaderCircle, spin: true, pre: t('cn_claim_t'), detail: t('cn_claim_p') };
    default:
      return { ...base, icon: bound ? wifiOff : unplug, pre: t('cn_off_t'), detail: t(bound ? 'cn_off_wifi' : 'cn_off_none') };
  }
}

/* Returns the printer link word, which names the path of a live Bambu link: direct or through the followed device. */
export function linkWord(P: PrinterState, link: Link, bambu: boolean): string {
  if (link !== 'live' || !bambu) return t(`l_${link}`);
  if (P.relay === 'direct') return t('l_live_direct');
  if (P.relay === 'follow') return P.relay_ip ? t('l_live_via', P.relay_ip) : t('l_live_via_any');
  return t('l_live');
}

/* Returns the status dot class of a printer link: ok while live, warn while stale or offline, bad after an access refusal, else none.
 * The Status printer row and the Light data source summary of Settings share it. */
export function linkTone(link: Link): '' | 'ok' | 'warn' | 'bad' {
  return ({ live: 'ok', connecting: '', waiting: '', stale: 'warn', offline: 'warn', auth_failed: 'bad', off: '' } as Record<Link, '' | 'ok' | 'warn' | 'bad'>)[link] ?? '';
}
