// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* A status row of a home page: a link row that names one state, such as the protection limits or the printer link, and opens the
 * page or the Settings group that changes it. Every family uses it; it names no copy key, so the copy gate tests do not list it.
 * Contract: a plain primary click on a row with a group requests that Settings group before the link navigates (linkDevSection). */
import type { JSX } from 'preact';
import { chevronRight } from '../icons';
import { linkDevSection } from '../store';
import { Icon } from './Icon';

/* One status row. icon: the leading icon; title: the bold name; value: the one-line state under it; tone: the status dot before the
 * chevron, only for a live health signal, else absent; href: the target page; group: the Settings group heading id to open, or
 * absent for a page link. The value text names the state, so the dot stays hidden from screen readers. */
export function StatusRow({ icon, title, value, tone, href, group }: {
  icon: string;
  title: string;
  value: string;
  tone?: '' | 'ok' | 'warn' | 'bad';
  href: string;
  group?: string;
}): JSX.Element {
  return (
    <a class="row srow" href={href} onClick={group ? e => linkDevSection(e, group) : undefined}>
      <Icon i={icon} />
      <span class="grow"><b>{title}</b><small>{value}</small></span>
      {tone === undefined ? null : <span class={`dot ${tone}`} aria-hidden="true" />}
      <Icon i={chevronRight} />
    </a>
  );
}
