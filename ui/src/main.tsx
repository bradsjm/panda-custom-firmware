// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Start-up: render the page, wait for the device, then pick the screen and open the live connection. */
import { render } from 'preact';
import '../style.css';
import { App, go } from './app';
import { deviceCfg, deviceState, family, info, prefs, ready, reach, screen, setupStep } from './store';
import { setLang } from './i18n';
import { get, loadCfg, loadInfo, loadLog, refreshCfg } from './api/http';
import { setReach, startLive } from './api/live';
import type { DeviceSettings, DeviceState, Info } from './api/types';

setLang(prefs.get('lang', 'en'));
render(<App />, document.getElementById('app')!);

/* Loads settings, state, and the product identity, picks the first screen, and opens the live connection. Retries until the device answers.
 * The identity loads with the first documents, so the product features are known before the screens show. */
async function boot(): Promise<void> {
  for (;;) {
    try {
      /* a, b, i: the settings, the state, and the identity, or null when only the identity failed. */
      const [a, b, i] = await Promise.all([get<DeviceSettings>('/api/settings'), get<DeviceState>('/api/state'), get<Info>('/api/info').catch(() => null)]);
      deviceCfg.value = a;
      deviceState.value = b;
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

/* Reloads settings when the page becomes visible again, because Home Assistant may have changed them. */
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible' && deviceCfg.value) {
    loadCfg().catch(() => {
      /* retried after an outage */
    });
  }
});
/* The time between two settings checks on the Lights, Printer lights, Power, and Heater pages, and on the Settings page of a power
 * product, in milliseconds. */
const CFG_POLL_MS = 5000;
/* Checks the settings on the Lights, Printer lights, Power, and Heater pages, and on the Settings page of a power product, whose
 * Protection and Output behavior groups show values that Home Assistant or the Touch can change, so those changes show without a
 * reload. */
setInterval(() => {
  if (document.visibilityState !== 'visible' || !ready.value || !reach.value) return;
  /* s: the shown page; pwDev: the Settings page of a power product. */
  const s = screen.value, pwDev = s === 'device' && family.value === 'power';
  if (s !== 'lights' && s !== 'plights' && s !== 'power' && s !== 'heater' && !pwDev) return;
  refreshCfg().catch(() => {
    /* the next check or the reconnect reloads it */
  });
}, CFG_POLL_MS);
/* Normalizes the route again when the family changes, for example when a late identity arrives. */
family.subscribe(() => {
  if (ready.peek()) go(location.hash.slice(1));
});
boot();
