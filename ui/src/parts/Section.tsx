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

/* One collapsible Device settings group: a native disclosure. Its summary holds the group heading, the one-line current value, and
 * a chevron that turns down while the group is open. The heading keeps its id, so a deep link can open the group and focus the
 * heading, and the summary takes its accessible name from the heading and the value.
 * id: the heading id; title: the group name; value: the current value, or absent for a group without one; open: true while the
 * group shows its content; onToggle: reports each open and close, by the user or by the page; adv: true for a group that shows
 * only with Advanced; children: the group content. */
export function Section({ id, title, value, open, onToggle, adv, children }: {
  id: string;
  title: string;
  value?: string;
  open: boolean;
  onToggle: (id: string, open: boolean) => void;
  adv?: boolean;
  children: ComponentChildren;
}): JSX.Element {
  return (
    <details class="sect" data-adv-only={adv ? '' : undefined} open={open} onToggle={e => onToggle(id, e.currentTarget.open)}>
      <summary>
        <h2 id={id}>{title}</h2>
        {value ? <span class="sumval">{value}</span> : null}
        <Icon i={chevronRight} />
      </summary>
      <div class="sectbody">{children}</div>
    </details>
  );
}
