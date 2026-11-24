// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The example Home Assistant automation for the HA printer source, and the topic that it publishes to. */
import type { JSX } from 'preact';
import { useRef } from 'preact/hooks';
import { t } from '../i18n';
import { info, productName, st } from '../store';
import { copy } from '../icons';
import { Icon } from './Icon';
import { toast } from './Toast';

/* Returns the HA input topic for printer status. */
export function haTopic(): string {
  return ((st.value?.ha.base) || `${(info.value?.project ?? 'panda_status').replace(/_open$/, '')}/<id>`) + '/printer/input';
}

/* Returns the example automation that sends printer status to the light bar. Entity names are placeholders. */
function automation(): string {
  return `alias: ${productName.value || 'Panda'} printer feed
triggers:
  - trigger: state
    entity_id: sensor.p1s_print_status
  - trigger: time_pattern
    seconds: "/30"
actions:
  - action: mqtt.publish
    data:
      topic: ${haTopic()}
      payload: >-
        {% set s = states('sensor.p1s_print_status') %}
        {% set map = {'idle': 'idle', 'prepare': 'preparing', 'slicing': 'preparing',
           'running': 'printing', 'pause': 'paused', 'finish': 'finished', 'failed': 'failed'} %}
        {{ {"version": 1,
            "online": s not in ['unavailable', 'unknown', 'offline'],
            "phase": map.get(s, 'unknown'),
            "progress": states('sensor.p1s_print_progress') | int(none),
            "remaining_min": states('sensor.p1s_remaining_time') | int(none),
            "stage": none, "error": false, "warning": false} | to_json }}`;
}

/* The automation help box with the YAML and its Copy button. */
export function Automation(): JSX.Element {
  /* pre: the YAML block that the Copy fallback selects. */
  const pre = useRef<HTMLPreElement>(null);
  /* Copies the automation, or selects it when the clipboard is blocked. */
  async function copyText(): Promise<void> {
    try {
      await navigator.clipboard.writeText(automation());
      toast(t('copied'));
    } catch {
      /* sel: the page selection. */
      const sel = getSelection();
      if (sel && pre.current) sel.selectAllChildren(pre.current);
      toast(t('copy_select'));
    }
  }
  return (
    <details class="how">
      <summary>{t('auto_show')}</summary>
      <p class="hint" style={{ 'margin-bottom': '8px' }}>{t('auto_help')}</p>
      <pre ref={pre} class="code" tabIndex={0} aria-label={t('auto_label')}>{automation()}</pre>
      <div class="btns">
        <button class="btn sm" type="button" data-copy="" onClick={copyText}><Icon i={copy} />{t('copy')}</button>
      </div>
    </details>
  );
}

/* The MQTT topic that the automation publishes to. */
export function Topic(): JSX.Element {
  return <small class="mono">{haTopic()}</small>;
}
