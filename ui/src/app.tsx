/* The page shell: header, the Beacon, the five screens, the toast, and the confirm dialog. */
import type { JSX } from 'preact';
import { useEffect } from 'preact/hooks';
import { lang, t, type Key } from './i18n';
import { adv, cfg, isDark, ready, scheme, screen, setAdvanced, toggleScheme, type Screen } from './store';
import {
  activity, house, loaderCircle, lightbulb, moon, settings, sun, x,
} from './icons';
import { Beacon } from './parts/Beacon';
import { Confirm } from './parts/Confirm';
import { Icon } from './parts/Icon';
import { Toast } from './parts/Toast';
import { Device } from './screens/Device';
import { HomeAssistant } from './screens/HomeAssistant';
import { Lights } from './screens/Lights';
import { Setup } from './screens/Setup';
import { Status } from './screens/Status';

/* The page ids that the router accepts. */
const SCREENS: Screen[] = ['status', 'lights', 'ha', 'device', 'setup'];
/* The tabs in header order. */
const TABS: { id: Screen; icon: string; label: Key }[] = [
  { id: 'status', icon: activity, label: 'nav_status' },
  { id: 'lights', icon: lightbulb, label: 'nav_lights' },
  { id: 'ha', icon: house, label: 'nav_ha' },
  { id: 'device', icon: settings, label: 'nav_device' },
];
/* The color-scheme meta element that the head script also sets. */
const themeMeta = document.querySelector('meta[name="color-scheme"]') as HTMLMetaElement;

/* Shows one screen by id. An unknown id goes to Status. */
export function go(id: string): void {
  screen.value = (SCREENS as string[]).includes(id) ? (id as Screen) : 'status';
  scrollTo(0, 0);
}
addEventListener('hashchange', () => go(location.hash.slice(1)));

/* The whole page. */
export function App(): JSX.Element {
  useEffect(() => {
    document.documentElement.dataset.screen = screen.value;
  }, [screen.value]);
  useEffect(() => {
    document.documentElement.dataset.adv = adv.value ? 'on' : 'off';
  }, [adv.value]);
  useEffect(() => {
    document.documentElement.lang = lang.value === 'zh' ? 'zh-CN' : 'en';
  }, [lang.value]);
  useEffect(() => {
    themeMeta.content = scheme.value === 'system' ? 'light dark' : scheme.value;
  }, [scheme.value]);
  useEffect(() => {
    if (ready.value) document.documentElement.dataset.ready = '';
  }, [ready.value]);
  /* host: the saved hostname, which tells several bars apart. */
  const host = cfg.value?.device.hostname ?? '';
  useEffect(() => {
    document.title = host ? `${host} · Panda Status` : 'Panda Status';
  }, [host]);
  /* dark: true when the page shows the dark theme; schemeLabel: the label of the theme button. */
  const dark = isDark.value;
  const schemeLabel = t(dark ? 'to_light' : 'to_dark');
  return (
    <>
      <header class="top">
        <div class="brand"><i aria-hidden="true" /><span class="bname">Panda Status{host ? <small class="host" title={host}>{host}</small> : null}</span></div>
        <nav class="tabs" aria-label={t('nav_main')}>
          {TABS.map(tab => (
            <a key={tab.id} href={`#${tab.id}`} aria-current={screen.value === tab.id ? 'page' : undefined}>
              <Icon i={tab.icon} />
              <span>{t(tab.label)}</span>
            </a>
          ))}
        </nav>
        <label class="advsw">
          <span>{t('advanced')}</span>
          <input type="checkbox" role="switch" checked={adv.value} onChange={e => setAdvanced(e.currentTarget.checked)} />
        </label>
        <a
          class="iconbtn"
          href="#device"
          id="suLeave"
          hidden={!(screen.value === 'setup' && !!cfg.value?.device.setup_done)}
          aria-label={t('setup_leave')}
          title={t('setup_leave')}
        >
          <Icon i={x} />
        </a>
        <button class="iconbtn" type="button" onClick={toggleScheme} aria-label={schemeLabel} title={schemeLabel}>
          <Icon i={dark ? sun : moon} />
        </button>
      </header>
      <Beacon />
      <main>
        <div class="loading" id="boot"><Icon i={loaderCircle} spin /><span>{t('loading')}</span></div>
        <Status />
        <Lights />
        <HomeAssistant />
        <Device />
        <Setup />
      </main>
      <Toast />
      <Confirm />
    </>
  );
}
