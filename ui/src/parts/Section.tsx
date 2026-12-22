// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The collapsible group of the Device settings page and the open-group set helper. The page and its light-only part share them. */
import type { ComponentChildren, JSX } from 'preact';
import { chevronRight } from '../icons';
import { Icon } from './Icon';

/* Returns the open-group set with one group opened or closed. It returns the same set when nothing changes, so a toggle event that
 * only reports the current state causes no render. The page also uses it for the set of groups with pending work. */
export function withOpen(o: ReadonlySet<string>, id: string, on: boolean): ReadonlySet<string> {
  if (o.has(id) === on) return o;
  /* n: the changed copy. */
  const n = new Set(o);
  if (on) n.add(id);
  else n.delete(id);
  return n;
}

/* The groups that no heading of the light and heater Settings pages holds: the resets, and the entity list of the Home Assistant page. */
const UNGROUPED = ['grpReset', 'grpEnts'];

/* One collapsible Device settings group: a native disclosure. Its summary holds the group heading, the one-line current value, and
 * a chevron that turns down while the group is open. The heading keeps its id, so a deep link can open the group and focus the
 * heading, and the summary takes its accessible name from the heading and the value. The heading is a level 3 heading under a group
 * heading of the light or heater Settings page, else a level 2 heading.
 * id: the heading id; title: the group name; icon: the leading category icon; value: the current value, or absent for a group
 * without one; tone: the status dot before the value, only for a live health signal (ok only for a confirmed good state), else
 * absent; open: true while the group shows its content; onToggle: reports each open and close, by the user or by the page;
 * children: the group content. The value text names the state, so the dot stays hidden from screen readers. */
export function Section({ id, title, icon, value, tone, open, onToggle, children }: {
  id: string;
  title: string;
  icon: string;
  value?: string;
  tone?: '' | 'ok' | 'warn' | 'bad';
  open: boolean;
  onToggle: (id: string, open: boolean) => void;
  children: ComponentChildren;
}): JSX.Element {
  /* H: the heading element. */
  const H = __PD_FAMILY__ !== 'power' && !UNGROUPED.includes(id) ? 'h3' : 'h2';
  return (
    <details class="sect" open={open} onToggle={e => onToggle(id, e.currentTarget.open)}>
      <summary>
        <span class="sumic"><Icon i={icon} /></span>
        <H id={id}>{title}</H>
        {value ? <span class="sumval">{tone ? <span class={`dot ${tone}`} aria-hidden="true" /> : null}{value}</span> : null}
        <Icon i={chevronRight} />
      </summary>
      <div class="sectbody">{children}</div>
    </details>
  );
}
