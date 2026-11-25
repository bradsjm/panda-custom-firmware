// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* The light-only part of the Device Setup page: the light data source group with its printer, and the LED strip group.
 * It mounts only for a light product, so its hooks never read a power document. */
import type { JSX } from 'preact';
import { useEffect, useLayoutEffect, useState } from 'preact/hooks';
import { lang, t } from '../i18n';
import { bound, cfg, musicMode, setupStep, st } from '../store';
import { saveCfg } from '../api/http';
import { chevronRight, house, lightbulb, printer, radioReceiver, search } from '../icons';
import { lastUpdate, modelName } from '../lib/format';
import { connText, linkTone, linkWord } from '../lib/conn';
import { DDP_PORT, isPrinterSource, type Source } from '../api/types';
import { Icon } from './Icon';
import { PrinterAddress, ipError } from './PrinterAddress';
import { SaveLine } from './SaveLine';
import { Section } from './Section';
import { SourcePicker } from './SourcePicker';
import { StripSettings } from './StripSettings';
import { haTopic } from './Automation';
import { toast } from './Toast';

/* The source form whose save runs, or an empty string: the access code, the fixed address, or the source. */
type Busy = '' | 'code' | 'ip' | 'src';

/* The light data source group and the LED strip group, each a collapsible group of the page.
 * open: the open groups by heading id; onToggle: reports each open and close of a group; onPending: reports true while a group
 * has a waiting change, a running save or test, or a visible error, and false after, so the page keeps that group open when it
 * shows again. */
export function LightDeviceSettings({ open, onToggle, onPending }: {
  open: ReadonlySet<string>;
  onToggle: (id: string, open: boolean) => void;
  onPending: (id: 'grpSrc' | 'grpStrip', pending: boolean) => void;
}): JSX.Element | null {
  /* The access code being typed and its error. */
  const [devCode, setDevCode] = useState('');
  const [devCodeErr, setDevCodeErr] = useState('');
  /* The printer address mode, the address being edited, and its error. */
  const [devAuto, setDevAuto] = useState(false);
  const [devIp, setDevIp] = useState('');
  const [devIpErr, setDevIpErr] = useState('');
  /* The source picked in the printer-data picker, or null to follow the settings. */
  const [devSrc, setDevSrc] = useState<Source | null>(null);
  /* The source form whose save runs, so its Save shows the saving state and cannot run twice. */
  const [busy, setBusy] = useState<Busy>('');
  /* dirty: true after a field edit until a save succeeds or the form matches the saved settings again, so a settings reload does
   * not overwrite the edit. */
  const [dirty, setDirty] = useState(false);
  /* Resets the source forms when the settings reload, the language changes, or the form stops being dirty. */
  useLayoutEffect(() => {
    /* nc, ns: the new settings and state documents. */
    const nc = cfg.value;
    const ns = st.value;
    if (!nc || dirty) return;
    setDevAuto(nc.printer.auto_address);
    /* A fixed address shows the saved address, so a save of a new address does not show the old connected one as a change. */
    setDevIp(nc.printer.auto_address ? ((ns && ns.printer.ip) || nc.printer.ip) : nc.printer.ip);
    setDevIpErr('');
    setDevCode('');
    setDevCodeErr('');
    setDevSrc(nc.source);
  }, [cfg.value, lang.value, dirty]);
  /* Follows the state's printer address while the address is automatic. */
  useLayoutEffect(() => {
    if (!devAuto) return;
    /* ns, nc: the current state and settings documents. */
    const ns = st.value, nc = cfg.value;
    if (!ns || !nc) return;
    setDevIp(ns.printer.ip || nc.printer.ip);
  }, [st.value]);
  /* c, s: the light settings and state documents. */
  const c = cfg.value, s = st.value;
  /* srcChanged: true when the picked source differs from the saved one; codeChanged: true when an access code is typed, because
   * the saved code never shows and an empty field keeps it; ipChanged: true when the fixed address differs from the saved one. */
  const srcChanged = !!c && (devSrc ?? c.source) !== c.source;
  const codeChanged = devCode.trim() !== '';
  const ipChanged = !!c && !devAuto && devIp.trim() !== c.printer.ip;
  /* srcPend: true while the source group has a changed or saving source, address, or access code, or one of their errors. The
   * page hears each change of it. */
  const srcPend = srcChanged || codeChanged || ipChanged || busy !== '' || !!devCodeErr || !!devIpErr;
  useEffect(() => {
    onPending('grpSrc', srcPend);
  }, [srcPend]);
  /* Follows the saved settings again when the edits return the form to the saved values. */
  useEffect(() => {
    if (dirty && !srcChanged && !codeChanged && !ipChanged) setDirty(false);
  }, [dirty, srcChanged, codeChanged, ipChanged]);
  if (!c || !s) return null;
  /* W: the Wi-Fi state; src: the shown source. */
  const W = s.wifi;
  const src = devSrc ?? c.source;
  /* topic: the MQTT topic that the light bar expects from Home Assistant. */
  const topic = haTopic();
  /* sumSrc, sumStrip: the one-line group values: the saved source, and the saved LED count and color order. */
  /* srcLink: the printer link of a printer source in words, as the Status printer row shows it, so the summary names the state that
   * its dot shows; "" for the other sources. The state comes first, so a narrow summary cuts the source name, not the state. */
  const srcLink = !isPrinterSource(c.source) ? ''
    : c.source === 'bambu' && !bound.value ? t('l_none')
      : c.source === 'ha' && s.printer.link === 'offline' ? t('lh_offline') : linkWord(s.printer, s.printer.link, c.source === 'bambu');
  const sumSrc = srcLink ? `${srcLink} · ${t(`src_${c.source}`)}` : t(`src_${c.source}`);
  const sumStrip = c.light.led_count === 1 ? t('strip_sum_one', c.light.color_order) : t('strip_sum', c.light.led_count, c.light.color_order);

  /* Saves the access code when it has eight characters. */
  const saveCode = async (): Promise<void> => {
    /* v: the new access code. */
    const v = devCode.trim();
    if (v.length !== 8) {
      setDevCodeErr(t('code_len'));
      document.getElementById('devCode')?.focus();
      return;
    }
    setDevCodeErr('');
    setBusy('code');
    try {
      await saveCfg({ printer: { access_code: v } });
      setDirty(false);
      toast(t('code_saved'));
    } catch (e) {
      toast((e as Error).message);
    }
    setBusy('');
  };
  /* Saves the automatic-address switch. */
  const toggleAuto = async (auto: boolean): Promise<void> => {
    setDevAuto(auto);
    setDevIpErr('');
    try {
      await saveCfg({ printer: { auto_address: auto } });
      toast(auto ? t('auto_on') : t('auto_off', cfg.value?.printer.ip ?? ''));
    } catch (e) {
      toast((e as Error).message);
    }
  };
  /* Saves the fixed printer address when it is valid. */
  const saveIp = async (): Promise<void> => {
    /* err: the address error. */
    const err = ipError(devIp, devAuto);
    if (err) {
      setDevIpErr(err);
      document.getElementById('devIp')?.focus();
      return;
    }
    setDevIpErr('');
    /* v: the fixed address. */
    const v = devIp.trim();
    setBusy('ip');
    try {
      await saveCfg({ printer: { ip: v } });
      setDirty(false);
      toast(t('ip_saved', v));
    } catch (e) {
      toast((e as Error).message);
    }
    setBusy('');
  };
  /* Saves the picked printer-data source. The save line hides after the save, so the focus moves to the picked choice. */
  const saveSrc = async (): Promise<void> => {
    setBusy('src');
    try {
      await saveCfg({ source: src });
      setDirty(false);
      toast(t('src_saved', t(`src_${src}`)));
      document.querySelector<HTMLInputElement>('#devSrc input:checked')?.focus();
    } catch (e) {
      toast((e as Error).message);
    }
    setBusy('');
  };
  return (
    <>
      {/* The light data source: the source picker with its save line, then the details of the saved source. */}
      <Section id="grpSrc" icon={printer} tone={isPrinterSource(c.source) ? linkTone(s.printer.link) : ''} title={t('src_title')} value={sumSrc} open={open.has('grpSrc')} onToggle={onToggle}>
        <div class="panel" id="devPrinter">
          <div id="devSrc"><SourcePicker name="src-dev" value={src} onPick={v => { setDevSrc(v); setDirty(true); }} /></div>
          {/* The save line shows only after a new pick, so the saved source details follow the picker directly. Discard returns
            * the picker to the saved source and its focus. */}
          {srcChanged || busy === 'src'
            ? (
              <SaveLine
                id="devSrc"
                changed={srcChanged}
                busy={busy === 'src'}
                onSave={() => { void saveSrc(); }}
                onDiscard={() => {
                  setDevSrc(c.source);
                  document.querySelector<HTMLInputElement>(`#devSrc input[value="${c.source}"]`)?.focus();
                }}
              />
            )
            : null}
          <div id="devSrcDetail" class="srcdetail">
            {c.source === 'bambu' && bound.value
              ? (
                <>
                  <div class="row">
                    <Icon i={printer} />
                    {/* The model shows by its product name, such as P1S, as on Status and in Setup. */}
                    <div class="grow"><b>{c.printer.name || t('your_printer')}</b><small class="mono">{[modelName(c.printer.model), c.printer.serial].filter(Boolean).join(' · ')}</small></div>
                    <span class="val">{t(`l_${s.printer.link}`)}</span>
                  </div>
                  {/* A fixed address has its own save line under the field; Discard returns the saved address and its focus. */}
                  <PrinterAddress
                    id="dev"
                    auto={devAuto}
                    onAuto={v => { void toggleAuto(v); }}
                    ip={devIp}
                    onIp={v => { setDevIp(v); setDirty(true); }}
                    error={devIpErr}
                    after={devAuto
                      ? null
                      : (
                        <SaveLine
                          id="devIp"
                          changed={ipChanged}
                          busy={busy === 'ip'}
                          onSave={() => { void saveIp(); }}
                          onDiscard={() => { setDevIp(c.printer.ip); setDevIpErr(''); document.getElementById('devIp')?.focus(); }}
                        />
                      )}
                  />
                  {/* The label element holds only the field name; the hint and the error describe the field. */}
                  <div class="field topline">
                    <label class="lbl" for="devCode">{t('code')}</label>
                    <input
                      type="text"
                      id="devCode"
                      class="mono"
                      maxLength={8}
                      autoComplete="off"
                      placeholder={c.printer.access_code_set ? t('pw_keep') : t('code_ph')}
                      aria-describedby={c.printer.access_code_set ? 'devCodeH devCodeE' : 'devCodeE'}
                      aria-invalid={devCodeErr ? 'true' : undefined}
                      value={devCode}
                      onInput={e => { setDevCode(e.currentTarget.value); setDirty(true); }}
                    />
                    {/* The short Saved placeholder needs this hint, which tells that an empty field keeps the saved code. */}
                    {c.printer.access_code_set ? <small class="hint fieldhint" id="devCodeH">{t('code_keep_h')}</small> : null}
                    <small class="msg bad" id="devCodeE" role="alert">{devCodeErr}</small>
                  </div>
                  <SaveLine
                    id="devCode"
                    changed={codeChanged}
                    busy={busy === 'code'}
                    onSave={() => { void saveCode(); }}
                    onDiscard={() => { setDevCode(''); setDevCodeErr(''); document.getElementById('devCode')?.focus(); }}
                  />
                  {(() => {
                    /* cn: the connection text of the sharing role, in the same words as the Status screen. */
                    const cn = connText(s.printer, bound.value, s.printer.ip || c.printer.ip, 'settings');
                    return (
                      <div class="row topline connrow" id="devConn">
                        <div class="grow">
                          <b>{t('connection')}</b>
                          <small class={cn.mono ? 'mono' : undefined}>{cn.pre}{cn.ip ? <a href={`http://${cn.ip}/`}>{cn.ip}</a> : null}{cn.post}</small>
                          <small>{cn.detail}</small>
                        </div>
                        <span class="val">{lastUpdate(s.printer.age_s)}</span>
                      </div>
                    );
                  })()}
                  {/* The leader rule explains why this device or another one holds the printer connection. It stays collapsed. */}
                  <details class="how" id="devConnHint">
                    <summary>{t('cn_lead_more')}</summary>
                    <p class="hint">{t('cn_lead_hint')}</p>
                  </details>
                  <div class="btns topline">
                    <a class="btn sm" href="#setup" data-setup-step="3" onClick={() => (setupStep.value = 3)}><Icon i={search} />{t('pr_change')}</a>
                  </div>
                </>
              )
              : c.source === 'ha'
                ? (
                  <>
                    <div class="row">
                      <Icon i={house} />
                      <div class="grow"><b>{t('topic')}</b><small class="mono" data-topic="">{topic}</small></div>
                      <span class="val">{s.printer.link === 'live' ? lastUpdate(s.printer.age_s) : t('lh_offline')}</span>
                    </div>
                    <p class="hint pad">{t('ha_rule')}</p>
                    <div class="btns topline">
                      <a class="btn sm" href="#ha"><span>{t('nav_ha')}</span><Icon i={chevronRight} /></a>
                    </div>
                  </>
                )
                : c.source === 'ddp'
                  ? (
                    <>
                      {/* The receiver: the listening port, then what to enter in WLED with this bar's address and LED count. */}
                      <div class="row" id="ddpRow">
                        <Icon i={radioReceiver} />
                        <div class="grow"><b>{t('src_ddp')}</b><small id="ddpListen">{t('ddp_listen', DDP_PORT)}</small></div>
                      </div>
                      <p class="hint pad" id="ddpWled">{t('ddp_wled', W.ip || W.ap_ip, c.light.led_count)}</p>
                      <div class="btns topline">
                        <a class="btn sm" href="#lights"><span>{t('nav_lights')}</span><Icon i={chevronRight} /></a>
                      </div>
                    </>
                  )
                  : (
                    <>
                      <div class="row">
                        <Icon i={lightbulb} />
                        <div class="grow"><b>{t('no_printer')}</b><small>{t(c.source === 'none' ? (musicMode.value ? 'pm_music' : 'pm_manual') : 'pm_setup')}</small></div>
                      </div>
                      <div class="btns topline">
                        <a class="btn sm primary" href="#setup" data-setup-step="3" onClick={() => (setupStep.value = 3)}><Icon i={search} />{t('h_connect')}</a>
                      </div>
                    </>
                  )}
          </div>
        </div>
      </Section>
      {/* The LED strip section reports its waiting change, save, or color test, so the page keeps the group open for it. */}
      <Section id="grpStrip" icon={lightbulb} title={t('strip')} value={sumStrip} open={open.has('grpStrip')} onToggle={onToggle}>
        <StripSettings onPending={p => onPending('grpStrip', p)} />
      </Section>
    </>
  );
}
