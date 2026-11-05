/* The page shell: header, the Beacon, the six screens, the toast, and the confirm dialog. */
import type { JSX } from 'preact';
import { useEffect } from 'preact/hooks';
import { lang, t, type Key } from './i18n';
import { adv, cfg, features, isDark, printerSet, productName, ready, scheme, screen, setAdvanced, toggleScheme, type Screen } from './store';
import {
  activity, house, loaderCircle, lightbulb, moon, settings, slidersHorizontal, sun, x,
} from './icons';
import { Beacon } from './parts/Beacon';
import { Confirm } from './parts/Confirm';
import { Icon } from './parts/Icon';
import { Toast } from './parts/Toast';
import { Device } from './screens/Device';
import { HomeAssistant } from './screens/HomeAssistant';
import { Lights } from './screens/Lights';
import { PrinterLights } from './screens/PrinterLights';
import { Setup } from './screens/Setup';
import { Status } from './screens/Status';

/* The page ids that the router accepts. */
const SCREENS: Screen[] = ['status', 'lights', 'plights', 'ha', 'device', 'setup'];
/* The tabs in header order. Customize Printer lights (plights) has no tab: the Lights page links to it. */
const TABS: { id: Screen; icon: string; label: Key }[] = [
  { id: 'status', icon: activity, label: 'nav_status' },
  { id: 'lights', icon: lightbulb, label: 'nav_lights' },
  { id: 'ha', icon: house, label: 'nav_ha' },
  { id: 'device', icon: settings, label: 'nav_device' },
];
/* The color-scheme meta element that the head script also sets. */
const themeMeta = document.querySelector('meta[name="color-scheme"]') as HTMLMetaElement;
/* The favicon link from the page head. */
const favicon = document.querySelector('link[rel="icon"]') as HTMLLinkElement | null;
/* The ring favicon: the round housing and hairline of the bar icon, a dark center, and 12 lit blue segments with a blurred glow. */
const RING_ICON = `data:image/svg+xml,${encodeURIComponent(
  "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'><defs><linearGradient id='h' x2='0' y2='1'><stop offset='0' stop-color='#2B2E33'/><stop offset='.6' stop-color='#121316'/></linearGradient><filter id='g' x='-50%' y='-50%' width='200%' height='200%'><feGaussianBlur stdDeviation='1.2'/></filter></defs><circle cx='16' cy='16' r='15' fill='url(#h)' stroke='#fff' stroke-opacity='.16'/><circle cx='16' cy='16' r='8.5' fill='#0B0C0E'/><g fill='none' stroke='#3D84F7' stroke-width='2.6' stroke-dasharray='4 2.02' transform='rotate(-90 16 16)'><circle cx='16' cy='16' r='11.5' opacity='.55' filter='url(#g)'/><circle cx='16' cy='16' r='11.5'/></g></svg>",
)}`;

/* Shows one screen by id. An unknown id goes to Status. Printer lights without a configured printer goes to Lights, and the URL follows. */
export function go(id: string): void {
  /* to: the known screen id. */
  let to: Screen = (SCREENS as string[]).includes(id) ? (id as Screen) : 'status';
  if (to === 'plights' && cfg.value && !printerSet.value) {
    to = 'lights';
    history.replaceState(null, '', '#lights');
  }
  screen.value = to;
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
  /* A ring product replaces the bar favicon of the page head with the ring icon. */
  useEffect(() => {
    if (features.value.ring) favicon?.setAttribute('href', RING_ICON);
  }, [features.value.ring]);
  useEffect(() => {
    if (screen.value === 'plights' && cfg.value && !printerSet.value) go('plights');
  }, [printerSet.value]);
  /* host: the saved hostname, which tells several bars apart; name: the product name from /api/info, "" until it arrives. */
  const host = cfg.value?.device.hostname ?? '';
  const name = productName.value;
  useEffect(() => {
    /* The static page title stays until both parts are known, so the title never reads the product name alone. */
    if (host && name) document.title = `${host} · ${name}`;
  }, [host, name]);
  /* dark: true when the page shows the dark theme; schemeLabel: the label of the theme button. */
  const dark = isDark.value;
  const schemeLabel = t(dark ? 'to_light' : 'to_dark');
  return (
    <>
      <header class="top">
        <div class="brand"><i aria-hidden="true" /><span class="bname">{name}{host ? <small class="host" title={host}>{host}</small> : null}</span></div>
        <nav class="tabs" aria-label={t('nav_main')}>
          {/* The Lights tab stays marked on its Customize Printer lights sub-page. */}
          {TABS.map(tab => (
            <a key={tab.id} href={`#${tab.id}`} aria-current={screen.value === tab.id || (tab.id === 'lights' && screen.value === 'plights') ? 'page' : undefined}>
              <Icon i={tab.icon} />
              <span>{t(tab.label)}</span>
            </a>
          ))}
        </nav>
        {/* On narrow phones an icon with a tooltip replaces the word; the hidden word still names the switch. */}
        <label class="advsw" title={t('advanced')}>
          <Icon i={slidersHorizontal} />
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
        <PrinterLights />
        <HomeAssistant />
        <Device />
        <Setup />
      </main>
      <Toast />
      <Confirm />
    </>
  );
}
