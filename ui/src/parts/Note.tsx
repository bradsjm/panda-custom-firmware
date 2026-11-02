/* A note box with a tone, an icon, a title, and optional body text. */
import type { ComponentChildren, JSX } from 'preact';
import { Icon } from './Icon';

/* One tone of a note box. */
type Tone = 'ok' | 'info' | 'warn' | 'bad';

/* A note box. The role is alert for bad and warn, and status for the other tones. */
export function Note({ tone, icon, title, body, children }: {
  tone: Tone;
  icon: string;
  title: string;
  body?: string;
  children?: ComponentChildren;
}): JSX.Element {
  return (
    <div class={`note ${tone}`} role={tone === 'bad' || tone === 'warn' ? 'alert' : 'status'}>
      <Icon i={icon} />
      <div>
        <p><b>{title}</b></p>
        {body ? <p>{body}</p> : null}
        {children}
      </div>
    </div>
  );
}
