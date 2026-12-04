// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Start-up: render the page, wait for the device, then pick the screen and open the live connection. */
import { render } from 'preact';
import '../style.css';
import { App, go } from './app';
import { deviceCfg, deviceState, family, info, prefs, ready, reach, setupStep } from './store';
import { setLang } from './i18n';
import { commitState, get, loadCfg, loadInfo, loadLog } from './api/http';
import { setReach, startLive } from './api/live';
import type { DeviceState, Info } from './api/types';

setLang(prefs.get('lang', 'en'));
render(<App />, document.getElementById('app')!);

/* Loads state, settings, and the product identity, picks the first screen, and opens the live connection. Retries until the device
 * answers. The identity loads with the state, so the product features are known before the screens show. The settings load after
 * the state commit, so they are at least as new as its settings sequence (cfg_seq), and the first live state reloads nothing. */
async function boot(): Promise<void> {
  for (;;) {
    try {
      /* b, i: the state and the identity, or null when only the identity failed. */
      const [b, i] = await Promise.all([get<DeviceState>('/api/state'), get<Info>('/api/info').catch(() => null)]);
      commitState(b);
      await loadCfg();
      if (i) info.value = i;
      break;
    } catch {
      setReach(false);
      await new Promise(r => setTimeout(r, 3000));
    }
  }
  reach.value = true;
  ready.value = true;
  setLang(deviceCfg.value!.device.lang);
  /* A missing identity is retried. Power documents keep the loading state until it arrives, so no light code reads them. */
  void (async () => {
    while (!info.value) {
      try {
        await loadInfo();
      } catch {
        await new Promise(r => setTimeout(r, 3000));
      }
    }
  })();
  loadLog().catch(() => {
    /* the WebSocket sends the log on connect */
  });
  if (!deviceCfg.value!.device.setup_done) {
    history.replaceState(null, '', '#setup');
    /* A device that could not join its saved network resumes at step 2, the Wi-Fi step of both families, so the error shows.
     * A device that is already on Wi-Fi resumes at step 3, for a phone that came back after the join: the printer step of a
     * light product, the Home Assistant step of a power product. */
    if (!deviceState.value!.wifi.connected && !!deviceCfg.value!.wifi.ssid && !!deviceState.value!.wifi.error) setupStep.value = 2;
    else if (deviceState.value!.wifi.connected) setupStep.value = 3;
  }
  go(location.hash.slice(1) || 'status');
  startLive();
}

/* Normalizes the route again when the family changes, for example when a late identity arrives. */
family.subscribe(() => {
  if (ready.peek()) go(location.hash.slice(1));
});
boot();
