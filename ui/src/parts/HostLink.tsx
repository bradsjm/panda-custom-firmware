// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The link to this page on the local network, for the setup summary. */
import type { JSX } from 'preact';
import { deviceCfg } from '../store';

/* The http://<hostname>.local/ link from the saved hostname. */
export function HostLink(): JSX.Element | null {
  /* h: the saved hostname. */
  const h = deviceCfg.value?.device.hostname;
  if (!h) return null;
  /* url: the address of this page on the local network. */
  const url = `http://${h}.local/`;
  return <a class="mono" data-host-link="" href={url}>{url}</a>;
}
