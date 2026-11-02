/* Panda Status device UI, part 8: start-up. */

$$('[data-lang]').forEach(b => b.addEventListener('click', () => setLang(b.dataset.lang, true)));
/* Loads settings and state, picks the first screen, and opens the live connection. Retries until the device answers. */
async function boot() {
  bindScheme(); bindAdvanced(); bindEyes(); setLang(store.get('lang', 'en'));
  for (;;) {
    try { [CFG, ST] = await Promise.all([get('/api/settings'), get('/api/state')]); break; }
    catch { setReach(false); await wait(3000); }
  }
  LIVE.reach = true; $('#connPill').hidden = true;
  document.documentElement.dataset.ready = '';
  setLang(CFG.device.lang);
  emit('cfg'); emit('state');
  loadInfo().catch(() => { /* retried after the next outage */ });
  loadLog().catch(() => { /* the WebSocket sends the log on connect */ });
  if (!CFG.device.setup_done) history.replaceState(null, '', '#setup');
  go(location.hash.slice(1) || 'status');
  wsOpen();
}
/* Reloads settings when the page becomes visible again, because Home Assistant may have changed them. */
document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible' && CFG) loadCfg().catch(() => { /* retried after an outage */ }); });
boot();
