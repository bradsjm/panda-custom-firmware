// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The page shell: header, the Beacon of a light product, the active screen of the resolved family, the toast, and the confirm
 * dialog. Only the active screen mounts; unsaved form edits wait in lib/draft.ts. Each family bundle keeps only its own screens:
 * __PD_FAMILY__ drops the others at build time. */
import type { JSX } from 'preact';
import { signal } from '@preact/signals';
import { useEffect, useLayoutEffect, useRef } from 'preact/hooks';
import consoleCss from './console.css?inline';
import heaterCss from './heater.css?inline';
import lightCss from './light.css?inline';
import powerCss from './power.css?inline';
import { lang, t, type Key } from './i18n';
import { cfg, devSection, deviceCfg, family, features, isDark, printerSet, productName, reach, ready, scheme, screen, toggleScheme, trackHeight, type Screen } from './store';
import {
  activity, circleAlert, flame, house, loaderCircle, lightbulb, power, printer, settings, x,
} from './icons';
import { BrandMark } from './parts/BrandMark';
import { HeaterStop } from './parts/HeaterBits';
import { ThemeIcon } from './parts/ThemeIcon';
import { usePill } from './parts/Seg';
import { allowedScreen } from './lib/capabilities';
import { BAND, Beacon } from './parts/Beacon';
import { Confirm } from './parts/Confirm';
import { Icon } from './parts/Icon';
import { Note } from './parts/Note';
import { OfflineNote } from './parts/OfflineNote';
import { PowerStop } from './parts/PowerStop';
import { Toast } from './parts/Toast';
import { Device } from './screens/Device';
import { Heater } from './screens/Heater';
import { HeaterPrinter } from './screens/HeaterPrinter';
import { HeaterSetup } from './screens/HeaterSetup';
import { HomeAssistant } from './screens/HomeAssistant';
import { Lights } from './screens/Lights';
import { Power } from './screens/Power';
import { PowerSetup } from './screens/PowerSetup';
import { PrinterLights } from './screens/PrinterLights';
import { Setup } from './screens/Setup';
import { Status } from './screens/Status';

/* One tab: its screen, icon, and label. */
type Tab = { id: Screen; icon: string; label: Key };
/* The Home Assistant and Settings tabs, which end the tabs of every family and alone form the tabs of an unsupported product. */
const COMMON_TABS: Tab[] = [{ id: 'ha', icon: house, label: 'nav_ha' }, { id: 'device', icon: settings, label: 'nav_device' }];
/* The tabs of the build family in header order; __PD_FAMILY__ keeps only the icons of that family in the bundle. Light: Customize
 * Printer lights (plights) has no tab, because the Lights page links to it. Heater: UI contract 1.1. */
const FAMILY_TABS: Tab[] = [
  ...(__PD_FAMILY__ === 'light' ? [{ id: 'status', icon: activity, label: 'nav_status' }, { id: 'lights', icon: lightbulb, label: 'nav_lights' }] as Tab[] : []),
  ...(__PD_FAMILY__ === 'power' ? [{ id: 'power', icon: power, label: 'nav_power' }] as Tab[] : []),
  ...(__PD_FAMILY__ === 'heater' ? [{ id: 'heater', icon: flame, label: 'nav_heater' }, { id: 'printer', icon: printer, label: 'nav_printer' }] as Tab[] : []),
  ...COMMON_TABS,
];
/* The heater deep-link suffixes: the Heater page group headings and the Settings group headings (UI contract 1.2). */
const HLINKS: Record<string, string> = {
  'heater/graph': 'hgT', 'heater/filter': 'hfT', 'device/triggers': 'grpHTrig', 'device/material': 'grpHMat', 'device/filter': 'grpHFil',
  'device/sensors': 'grpHSen', 'device/faults': 'grpHFlt',
};
/* The color-scheme meta element that the head script also sets. */
const themeMeta = document.querySelector('meta[name="color-scheme"]') as HTMLMetaElement;
/* The favicon link from the page head. */
const favicon = document.querySelector('link[rel="icon"]') as HTMLLinkElement | null;
/* The desktop layout query: from 900px the tabs sit in the header row (style.css). */
const WIDE_MQ = matchMedia('(min-width: 900px)');
/* True from 900px. Below it the tab bar renders after <main>, so the focus order matches the bar at the bottom of the screen. */
const wide = signal(WIDE_MQ.matches);
/* Follows the layout query. Older web views have only addListener. */
const onWide = (e: MediaQueryListEvent): void => { wide.value = e.matches; };
if (typeof WIDE_MQ.addEventListener === 'function') WIDE_MQ.addEventListener('change', onWide);
else WIDE_MQ.addListener(onWide);
/* The ring favicon: the round housing and hairline of the bar icon, a dark center, and 12 lit blue segments with a blurred glow. */
const RING_ICON = `data:image/svg+xml,${encodeURIComponent(
  "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'><defs><linearGradient id='h' x2='0' y2='1'><stop offset='0' stop-color='#2B2E33'/><stop offset='.6' stop-color='#121316'/></linearGradient><filter id='g' x='-50%' y='-50%' width='200%' height='200%'><feGaussianBlur stdDeviation='1.2'/></filter></defs><circle cx='16' cy='16' r='15' fill='url(#h)' stroke='#fff' stroke-opacity='.16'/><circle cx='16' cy='16' r='8.5' fill='#0B0C0E'/><g fill='none' stroke='#3D84F7' stroke-width='2.6' stroke-dasharray='4 2.02' transform='rotate(-90 16 16)'><circle cx='16' cy='16' r='11.5' opacity='.55' filter='url(#g)'/><circle cx='16' cy='16' r='11.5'/></g></svg>",
)}`;

/* Shows one screen by id. An id that the family does not permit goes to the family home, and the URL follows.
 * Printer lights without a configured printer goes to Lights. While the family is loading, the id waits for the next call.
 * Only a hash change requests focus, never startup or a family update. Group links move focus themselves. */
export function go(id: string, focusMain = false): void {
  /* fam: the resolved family; to: the permitted screen id. */
  const fam = family.value;
  if (fam === 'loading') return;
  /* A heater deep link opens its page, then its group: a Settings group through the group request, a Heater group by focus. */
  if (__PD_FAMILY__ === 'heater' && fam === 'heater' && HLINKS[id]) {
    /* g: the group heading id; pg: the page of the link. */
    const g = HLINKS[id], pg = id.split('/')[0];
    focusMain = false;
    if (pg === 'device') devSection.value = g;
    else setTimeout(() => document.getElementById(g)?.focus(), 50);
    id = pg;
  }
  let to = allowedScreen(id, fam) as Screen;
  if (to === 'plights' && cfg.value && !printerSet.value) to = 'lights';
  if (to !== id) history.replaceState(null, '', '#' + to);
  if (focusMain && to !== screen.value && !devSection.value) document.getElementById('main')?.focus({ preventScroll: true });
  screen.value = to;
  scrollTo(0, 0);
}
addEventListener('hashchange', () => go(location.hash.slice(1), true));

/* The whole page. */
export function App(): JSX.Element {
  /* tabsRef: the tab bar, whose height sets the bottom scroll padding on a phone; isWide: the tabs sit in the header row. */
  const tabsRef = useRef<HTMLElement>(null);
  /* pillRef: the sliding pill under the current header tab, from 900px. */
  const pillRef = useRef<HTMLSpanElement>(null);
  /* topRef: the page header, whose height sets the top scroll padding of the sticky header on the power and heater pages. */
  const topRef = useRef<HTMLElement>(null);
  const isWide = wide.value;
  /* Publishes the tab bar height as --tabs-h. Two-line labels and the safe area change it. The bar remounts when the layout changes. */
  useEffect(() => (tabsRef.current ? trackHeight(tabsRef.current, '--tabs-h') : undefined), [isWide]);
  /* Publishes the header height as --top-h. The power and heater pages keep the header sticky, so a focus move clears it (console.css). */
  useEffect(() => (topRef.current ? trackHeight(topRef.current, '--top-h') : undefined), []);
  useEffect(() => {
    document.documentElement.dataset.screen = screen.value;
  }, [screen.value]);
  useEffect(() => {
    document.documentElement.lang = lang.value === 'zh' ? 'zh-CN' : 'en';
    /* The state words of every switch track (style.css input[role=switch]::before), from the on and off copy keys. */
    document.documentElement.style.setProperty('--sw-on', JSON.stringify(t('on')));
    document.documentElement.style.setProperty('--sw-off', JSON.stringify(t('off')));
  }, [lang.value]);
  useEffect(() => {
    themeMeta.content = scheme.value === 'system' ? 'light dark' : scheme.value;
  }, [scheme.value]);
  /* fam: the resolved family, which picks the tabs and the mounted screens. */
  const fam = family.value;
  const retrying = ready.value ? fam === 'loading' : !reach.value; /**< After state and settings arrive, only a missing identity can delay startup. */
  /* Hide the boot status before the first paint of the device page. */
  useLayoutEffect(() => {
    document.documentElement.dataset.family = fam;
    if (ready.value && fam !== 'loading') document.documentElement.dataset.ready = '';
  }, [fam, ready.value]);
  /* A ring product replaces the bar favicon of the page head with the ring icon. The power build writes its own favicon into the
   * page head (vite.config.ts). */
  useEffect(() => {
    if (features.value.ring) favicon?.setAttribute('href', RING_ICON);
  }, [features.value.ring]);
  useEffect(() => {
    if (screen.value === 'plights' && cfg.value && !printerSet.value) go('plights');
  }, [printerSet.value]);
  /* host: the saved hostname, which tells several bars apart; name: the product name from /api/info, "" until it arrives. */
  const host = deviceCfg.value?.device.hostname ?? '';
  const name = productName.value;
  useEffect(() => {
    /* The static page title stays until both parts are known, so the title never reads the product name alone. */
    if (host && name) document.title = `${host} · ${name}`;
  }, [host, name]);
  /* dark: true when the page shows the dark appearance; schemeLabel: the label of the appearance button. */
  const dark = isDark.value;
  const schemeLabel = t(dark ? 'to_light' : 'to_dark');
  /* tabs: the tabs of the build family; an unsupported product keeps Home Assistant and Settings; none while loading. */
  const tabs = fam === 'loading' ? [] : fam === __PD_FAMILY__ ? FAMILY_TABS : COMMON_TABS;
  /* sc: the active screen; page: its element, the only screen that mounts, so a hidden screen holds no state and runs no effect.
   * Home Assistant and Settings mount for every resolved family; a family screen mounts only in its own build. */
  const sc = screen.value;
  const page = fam === 'loading' ? null
    : sc === 'ha' ? <HomeAssistant />
      : sc === 'device' ? <Device />
        : __PD_FAMILY__ === 'light' && fam === 'light'
          ? (sc === 'status' ? <Status /> : sc === 'lights' ? <Lights /> : sc === 'plights' ? <PrinterLights /> : sc === 'setup' ? <Setup /> : null)
          : __PD_FAMILY__ === 'power' && fam === 'power'
            ? (sc === 'power' ? <Power /> : sc === 'setup' ? <PowerSetup /> : null)
            : __PD_FAMILY__ === 'heater' && fam === 'heater'
              ? (sc === 'heater' ? <Heater /> : sc === 'printer' ? <HeaterPrinter /> : sc === 'setup' ? <HeaterSetup /> : null)
              : null;
  /* Places the header tab pill under the current tab (Seg.tsx). The nav remounts when it moves between the header and the phone bar,
   * and its tabs change with the family. In setup the tabs are hidden, so the pill jumps on the next visible placement. */
  usePill(tabsRef, pillRef, 'a[aria-current=page]', [isWide, fam]);
  /* The tab navigation. From 900px it renders in the header row; below it renders after <main> as the fixed bottom bar. */
  const nav = (
    <nav class="tabs" aria-label={t('nav_main')} ref={tabsRef}>
      {/* The header tabs draw a sliding pill under the current tab. The phone bar is a grid with one column per tab, so it has none. */}
      {isWide ? <span class="tabpill" ref={pillRef} aria-hidden="true" /> : null}
      {/* The Lights tab stays marked on its Customize Printer lights sub-page. */}
      {tabs.map(tab => (
        <a key={tab.id} href={`#${tab.id}`} aria-current={screen.value === tab.id || (tab.id === 'lights' && screen.value === 'plights') ? 'page' : undefined}>
          <Icon i={tab.icon} />
          <span>{t(tab.label)}</span>
        </a>
      ))}
    </nav>
  );
  return (
    <>
      {/* The skip link moves the focus into <main>. It handles the click itself, because the router reads the address hash. */}
      <a class="skip" href="#main" onClick={e => { e.preventDefault(); document.getElementById('main')?.focus(); }}>{t('skip_main')}</a>
      <header class="top" ref={topRef}>
        {/* The family icon and the device light dot, then the product name and the hostname. The name and the hostname each shorten
          * with an ellipsis when the row has no room left (style.css). */}
        <div class="brand"><BrandMark /><span class="bname"><span class="pname" title={name}>{name}</span>{host ? <small class="host" title={host}>{host}</small> : null}</span></div>
        {isWide ? nav : null}
        {/* The stop of a product with a hazard, on every screen: Emergency off on a power product, Turn off on a heater product. */}
        {__PD_FAMILY__ === 'power' && fam === 'power' ? <PowerStop /> : null}
        {__PD_FAMILY__ === 'heater' && fam === 'heater' ? <HeaterStop /> : null}
        <a
          class="iconbtn"
          href="#device"
          id="suLeave"
          hidden={!(screen.value === 'setup' && !!deviceCfg.value?.device.setup_done)}
          aria-label={t('setup_leave')}
          title={t('setup_leave')}
        >
          <Icon i={x} />
        </a>
        {/* The theme button. Below 900px it hides on the power and heater pages, where the header stop takes its place (console.css). */}
        <button class="iconbtn thmbtn" type="button" onClick={toggleScheme} aria-label={schemeLabel} title={schemeLabel}>
          <ThemeIcon moon={!dark} />
        </button>
      </header>
      {/* The light sheet loads once for every light page; the power and heater builds drop it. */}
      {__PD_FAMILY__ === 'light' && fam === 'light' ? <style>{lightCss}</style> : null}
      {/* The sheet that the power and heater pages share loads before their family sheet; the light build drops it. */}
      {(__PD_FAMILY__ === 'power' || __PD_FAMILY__ === 'heater') && fam === __PD_FAMILY__ ? <style>{consoleCss}</style> : null}
      {/* The power sheet loads once for every power page; the light and heater builds drop it. */}
      {__PD_FAMILY__ === 'power' && fam === 'power' ? <style>{powerCss}</style> : null}
      {__PD_FAMILY__ === 'light' && fam === 'light' ? <Beacon /> : null}
      {/* The heater sheet loads once for every heater page; the light and power builds drop it. */}
      {__PD_FAMILY__ === 'heater' && fam === 'heater' ? <style>{heaterCss}</style> : null}
      <main id="main" tabIndex={-1}>
        <div class="loading" id="boot" role="status">
          <Icon i={retrying ? circleAlert : loaderCircle} spin={!retrying} />
          <span>{t(retrying ? 'boot_retry' : 'loading')}</span>
        </div>
        {fam === 'bad' ? <Note tone="bad" icon={circleAlert} title={t('fam_bad_t')} body={t('fam_bad_p')} /> : null}
        {/* A page without the Beacon band shows the offline notice, because the band holds the connection pill: every power page, the
          * heater pages (the Heater page places it in its own notice order), and the light pages outside BAND. */}
        {(__PD_FAMILY__ === 'power' && fam === 'power') || (__PD_FAMILY__ === 'heater' && fam === 'heater' && screen.value !== 'heater')
          || (__PD_FAMILY__ === 'light' && fam === 'light' && !BAND.includes(screen.value))
          ? <OfflineNote />
          : null}
        {page}
      </main>
      {isWide ? null : nav}
      <Toast />
      <Confirm />
    </>
  );
}
