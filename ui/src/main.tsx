/* Start-up: render the page, wait for the device, then pick the screen and open the live connection. */
import { render } from 'preact';
import '../style.css';
import { App, go } from './app';
import { cfg, prefs, ready, reach, screen, setupStep, st } from './store';
import { setLang } from './i18n';
import { get, loadCfg, loadInfo, loadLog, refreshCfg } from './api/http';
import { setReach, startLive } from './api/live';
import type { Settings, State } from './api/types';

setLang(prefs.get('lang', 'en'));
render(<App />, document.getElementById('app')!);

/* Loads settings and state, picks the first screen, and opens the live connection. Retries until the device answers. */
async function boot(): Promise<void> {
  for (;;) {
    try {
      const [a, b] = await Promise.all([get<Settings>('/api/settings'), get<State>('/api/state')]);
      cfg.value = a;
      st.value = b;
      break;
    } catch {
      setReach(false);
      await new Promise(r => setTimeout(r, 3000));
    }
  }
  reach.value = true;
  ready.value = true;
  setLang(cfg.value!.device.lang);
  loadInfo().catch(() => {
    /* retried after the next outage */
  });
  loadLog().catch(() => {
    /* the WebSocket sends the log on connect */
  });
  if (!cfg.value!.device.setup_done) {
    history.replaceState(null, '', '#setup');
    /* A light bar that is already on Wi-Fi resumes at the printer step, for a phone that came back after the join. */
    if (st.value!.wifi.connected) setupStep.value = 3;
  }
  go(location.hash.slice(1) || 'status');
  startLive();
}

/* Reloads settings when the page becomes visible again, because Home Assistant may have changed them. */
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible' && cfg.value) {
    loadCfg().catch(() => {
      /* retried after an outage */
    });
  }
});
/* The time between two settings checks on the Lights and Printer lights pages in milliseconds. */
const CFG_POLL_MS = 5000;
/* Checks the settings on the Lights and Printer lights pages, so changes from Home Assistant show without a reload. */
setInterval(() => {
  if (document.visibilityState !== 'visible' || !ready.value || !reach.value) return;
  if (screen.value !== 'lights' && screen.value !== 'plights') return;
  refreshCfg().catch(() => {
    /* the next check or the reconnect reloads it */
  });
}, CFG_POLL_MS);
boot();
