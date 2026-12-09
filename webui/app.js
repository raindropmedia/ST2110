/* ST 2110 Monitor – Oberfläche. Fragt /api/snapshot zweimal je Sekunde ab und zeichnet die aktive Ansicht. */
'use strict';

(() => {
  const $ = (id) => document.getElementById(id);
  const fmt = Charts.fmt;
  const C = (name) => Charts.css(name);

  const state = {
    tab: 'flows',
    flowId: '',
    flowsData: null,
    seg: { videoPath: 'P', profilePath: 'P', profileKind: 'last', audioPath: 'P', eventFilter: 'all',
           eventScope: 'all', discKind: 'all', scopeGain: '1',
           scopeWave: 'luma', scopeLineMode: 'all' },
    window: 60,
    paused: false,
    logY: true,
    snap: null,
    prevCounters: null,
    rates: { video: null, audio: null },
    lastEventCount: 0,
    seenEvents: 0,
    info: null,
    system: null,   // letzte Antwort von /api/system
    tx: null,        // letzte Antwort von /api/tx
    txEditing: null, // ID des Eintrags, dessen Einstellungen gerade im Formular stehen
  };

  const charts = {};
  document.querySelectorAll('canvas[data-chart]').forEach(c => { charts[c.dataset.chart] = c; });

  // ---------- Hilfsfunktionen ----------
  const verdictLabel = { narrow: 'narrow', wide: 'wide', failed: 'failed' };
  // ANC und ST 2022-6 kennen kein narrow/wide: ok, Warnung, Fehler (JSON: ok/warn/failed bzw. narrow/wide/failed im Flow-Überblick)
  const plainVerdict = { ok: 'in Ordnung', warn: 'Warnung', failed: 'Fehler', narrow: 'in Ordnung', wide: 'Warnung' };
  const plainClass = { ok: 'narrow', warn: 'wide', failed: 'failed', narrow: 'narrow', wide: 'wide' };
  const isPlainKind = (k) => k === 'anc' || k === 'hbrmt' || k === 'jxs' || k === 'ndi';
  const ptpLabel = { locked: 'eingerastet', syncing: 'nicht eingerastet', nosync: 'kein Sync' };
  const us = (ns) => (ns === null || ns === undefined) ? null : ns / 1000;

  function esc(s) {
    return String(s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }

  function kv(table, rows) {
    table.innerHTML = rows.map(([k, v, cls]) =>
      `<tr><td>${esc(k)}</td><td${cls ? ` class="${cls}"` : ''}>${v === null || v === undefined ? '–' : esc(v)}</td></tr>`).join('');
  }

  function verdictSpan(v) {
    return v ? `<span class="verdict ${v}">${verdictLabel[v] || v}</span>` : '<span class="empty">–</span>';
  }

  function rangeText(r, scale = 1, digits) {
    if (!r) return '–';
    return `${fmt(r.min * scale, digits)} / ${fmt(r.mean * scale, digits)} / ${fmt(r.max * scale, digits)}`;
  }

  function setSegEnabled(name, value, enabled) {
    const btn = document.querySelector(`[data-seg="${name}"] button[data-v="${value}"]`);
    if (!btn) return;
    btn.disabled = !enabled;
    if (!enabled && state.seg[name] === value) {
      state.seg[name] = 'P';
      document.querySelectorAll(`[data-seg="${name}"] button`).forEach(b => b.classList.toggle('active', b.dataset.v === 'P'));
    }
  }

  function pathColor(p) { return p === 'R' ? C('--path-r') : C('--path-p'); }

  // ---------- Bedienung ----------
  $('tabs').addEventListener('click', (e) => {
    const btn = e.target.closest('button[data-tab]');
    if (!btn || btn.disabled) return;
    showTab(btn.dataset.tab);
  });

  function showTab(tab) {
    state.tab = tab;
    document.querySelectorAll('#tabs button').forEach(b => b.classList.toggle('active', b.dataset.tab === tab));
    document.querySelectorAll('.view').forEach(v => v.classList.toggle('active', v.dataset.view === tab));
    if (tab === 'events') { state.seenEvents = state.lastEventCount; $('eventBadge').textContent = ''; }
    if (tab === 'flows') pollFlows();
    if (tab === 'txgen') pollTx();
    if (tab === 'system') pollSystem();
    if (tab !== 'preview') leavePreview();
    if (tab !== 'scope') leaveScope();
    writeHash();
    render();
  }

  function writeHash() {
    const h = `#tab=${state.tab}${state.flowId ? '&flow=' + encodeURIComponent(state.flowId) : ''}`;
    if (location.hash !== h) history.replaceState(null, '', h);
  }

  function readHash() {
    const p = new URLSearchParams(location.hash.slice(1));
    if (p.get('flow')) state.flowId = p.get('flow');
    if (p.get('tab') && document.querySelector(`.view[data-view="${p.get('tab')}"]`)) state.tab = p.get('tab');
  }

  function selectFlow(id) {
    if (id === state.flowId) return;
    state.flowId = id;
    state.prevCounters = null;
    state.rates = { video: null, audio: null };
    $('flowSelect').value = id;
    writeHash();
    poll(true);
  }

  $('flowSelect').addEventListener('change', (e) => selectFlow(e.target.value));

  document.querySelectorAll('[data-seg]').forEach(seg => {
    seg.addEventListener('click', (e) => {
      const btn = e.target.closest('button');
      if (!btn || btn.disabled) return;
      state.seg[seg.dataset.seg] = btn.dataset.v;
      seg.querySelectorAll('button').forEach(b => b.classList.toggle('active', b === btn));
      render();
    });
  });

  $('window').addEventListener('change', (e) => { state.window = +e.target.value; poll(true); });
  $('logY').addEventListener('change', (e) => { state.logY = e.target.checked; render(); });
  $('pause').addEventListener('click', () => {
    state.paused = !state.paused;
    $('pause').textContent = state.paused ? 'Fortsetzen' : 'Anhalten';
    $('pause').classList.toggle('on', state.paused);
  });
  $('reset').addEventListener('click', async () => {
    if (!confirm('Alle Histogramme, Gesamtwerte, Profile und Ereignisse zurücksetzen?')) return;
    await fetch('api/reset', { method: 'POST' });
    state.prevCounters = null;
    poll(true);
  });
  $('demoPreset').addEventListener('change', async (e) => {
    await fetch('api/demo', { method: 'POST', headers: { 'Content-Type': 'application/json' },
                              body: JSON.stringify({ preset: e.target.value }) });
  });
  window.addEventListener('resize', () => render());
  Charts.attachTooltip($('tooltip'));

  // ---------- Abfrage ----------
  let inflight = false;
  async function poll(force) {
    if ((state.paused && !force) || inflight) return;
    inflight = true;
    try {
      const res = await fetch(`api/snapshot?window=${state.window}&flow=${encodeURIComponent(state.flowId)}`,
                              { cache: 'no-store' });
      if (!res.ok) throw new Error('HTTP ' + res.status);
      const snap = await res.json();
      // Ansichten arbeiten mit dem gewählten Flow wie bisher mit s.video / s.audio / s.counters.
      const f = snap.flow;
      if (f && !state.flowId) { state.flowId = f.id; writeHash(); }
      if (!f && state.flowId && snap.flows.length && !snap.flows.some(x => x.id === state.flowId)) {
        state.flowId = snap.flows[0].id; // gewählter Flow wurde entfernt
      }
      snap.video = f && f.video ? f.video : null;
      snap.audio = f && f.audio ? f.audio : null;
      snap.anc = f && f.anc ? f.anc : null;
      snap.hbrmt = f && f.hbrmt ? f.hbrmt : null;
      snap.jxs = f && f.jxs ? f.jxs : null;
      snap.ndi = f && f.ndi ? f.ndi : null;
      snap.levels = f && f.levelCheck && f.levelCheck.supported && f.levelCheck.enabled ? f.levelCheck : null;
      snap.counters = { video: f && f.kind === 'video' ? f.counters : null, audio: f && f.kind === 'audio' ? f.counters : null };
      updateRates(snap);
      state.snap = snap;
      $('banner').hidden = true;
      render();
    } catch (err) {
      const b = $('banner');
      b.hidden = false;
      b.className = 'banner error';
      b.textContent = 'Keine Verbindung zum Messgerät (' + err.message + ').';
    } finally {
      inflight = false;
    }
  }

  async function init() {
    try {
      state.info = await (await fetch('api/info')).json();
      if (state.info.demo) {
        const d = await (await fetch('api/demo')).json();
        const sel = $('demoPreset');
        sel.innerHTML = d.presets.map(p => `<option value="${esc(p.id)}">${esc(p.label)}</option>`).join('');
        sel.value = d.current;
        $('demoCtl').hidden = false;
      }
    } catch (_) { /* Abfrage meldet den Fehler */ }
    readHash();
    showTab(state.tab);
    poll(true);
    pollFlows();
    setInterval(poll, 500);
    setInterval(() => { if (state.tab === 'flows' && !state.paused) pollFlows(); }, 1000);
    setInterval(() => { if (state.tab === 'txgen') pollTx(); }, 1000);
    setInterval(() => { if (state.tab === 'system') pollSystem(); }, 5000);
  }

  function updateRates(snap) {
    const now = performance.now() / 1000;
    const cur = snap.counters || {};
    if (state.prevCounters) {
      const dt = now - state.prevCounters.time;
      for (const m of ['video', 'audio']) {
        const a = cur[m], b = state.prevCounters[m];
        if (a && b && dt > 0.2) {
          const rate = {};
          for (const p of Object.keys(a.paths)) {
            rate[p] = {
              pps: (a.paths[p].packets - b.paths[p].packets) / dt,
              bps: (a.paths[p].bytes - b.paths[p].bytes) * 8 / dt,
            };
          }
          state.rates[m] = rate;
        }
      }
    }
    state.prevCounters = { time: now, video: cur.video, audio: cur.audio };
  }

  // ---------- Darstellung ----------
  function render() {
    const s = state.snap;
    if (!s) return;
    renderHeader(s);
    updateFlowSelect(s);
    updateTabs(s);
    switch (state.tab) {
      case 'flows': renderFlows(); break;
      case 'txgen': renderTx(); break;
      case 'system': renderSystem(); break;
      case 'overview': renderOverview(s); break;
      case 'anc': renderAnc(s); break;
      case 'hbrmt': renderHbrmt(s); break;
      case 'jxs': renderJxs(s); break;
      case 'ndi': renderNdi(s); break;
      case 'system10': renderSystem10(s); break;
      case 'preview': renderPreviewCards(s); break;
      case 'scope': renderScope(s); break;
      case 'video': renderVideo(s); break;
      case 'profile': renderProfile(s); break;
      case 'audio': renderAudio(s); break;
      case 'ptp': renderPtp(s); break;
      case 'redundancy': renderRedundancy(s); break;
      case 'counters': renderCounters(s); break;
      case 'events': renderEvents(s); break;
    }
  }

  function renderHeader(s) {
    const parts = [];
    if (s.demo) parts.push('DEMO');
    if (s.flow) parts.push(s.flow.label);
    if (s.video) parts.push(s.video.format);
    if (s.audio) parts.push(s.audio.format);
    if (s.anc) parts.push('Zusatzdaten ' + s.anc.format);
    if (s.jxs) parts.push('JPEG XS ' + s.jxs.flowFormat);
    if (s.ndi && !(s.flow && s.flow.label.includes(s.ndi.source))) parts.push('NDI ' + s.ndi.source);
    if (s.hbrmt && s.hbrmt.header) parts.push('ST 2022-6 ' + s.hbrmt.header.frameName);
    parts.push(`Laufzeit ${fmtDuration(s.uptimeSec)}`);
    $('subtitle').textContent = parts.join(' · ');

    const chips = [];
    const counts = { narrow: 0, wide: 0, failed: 0, none: 0 };
    for (const f of s.flows) counts[worstVerdict(f) || 'none']++;
    const flowsCls = counts.failed ? 'failed' : counts.wide ? 'wide' : counts.narrow ? 'narrow' : '';
    chips.push(chip(flowsCls, 'Flows', `${s.flows.length}` + (counts.failed ? ` · ${counts.failed} failed` : '') +
                                        (counts.wide ? ` · ${counts.wide} wide` : '')));
    if (s.video) for (const p of Object.keys(s.video.paths)) {
      const v = s.video.paths[p].verdict;
      chips.push(chip(v || '', `Video ${p}`, v ? verdictLabel[v] : '–'));
    }
    if (s.audio) for (const p of Object.keys(s.audio.paths)) {
      const v = s.audio.paths[p].verdict;
      chips.push(chip(v || '', `Ton ${p}`, v ? verdictLabel[v] : '–'));
    }
    if (s.anc) chips.push(chip(s.anc.verdict ? plainClass[s.anc.verdict] : '', 'Zusatzdaten', s.anc.verdict ? plainVerdict[s.anc.verdict] : '–'));
    if (s.jxs) chips.push(chip(s.jxs.verdict ? plainClass[s.jxs.verdict] : '', 'JPEG XS', s.jxs.verdict ? plainVerdict[s.jxs.verdict] : '–'));
    if (s.ndi) chips.push(chip(s.ndi.verdict ? plainClass[s.ndi.verdict] : '', 'NDI', s.ndi.verdict ? plainVerdict[s.ndi.verdict] : '–'));
    if (s.hbrmt) chips.push(chip(s.hbrmt.verdict ? plainClass[s.hbrmt.verdict] : '', 'ST 2022-6', s.hbrmt.verdict ? plainVerdict[s.hbrmt.verdict] : '–'));
    if (s.levels) chips.push(chip(levelClass(s.levels), 'Pegel', levelText(s.levels)));
    if (s.ptpEnabled || s.demo) {
      const off = s.ptp.lastDeltaNs;
      chips.push(chip(s.ptp.state, 'PTP', `${ptpLabel[s.ptp.state]}${off !== null ? ' · ' + fmt(off, 0) + ' ns' : ''}`));
    }
    if (s.video && s.video.skew && s.video.skew.lastNs !== null) {
      chips.push(chip('ok', '2022-7', `Versatz ${fmt(us(s.video.skew.lastNs), 1)} µs`));
    }
    const lost = totalLost(s);
    chips.push(chip(lost.unrecovered > 0 ? 'error' : lost.lost > 0 ? 'warn' : 'ok', 'Verlust',
                    `${fmt(lost.lost, 0)} / ${fmt(lost.unrecovered, 0)}`));
    $('chips').innerHTML = chips.join('');

    // Hinweise
    const warn = [];
    if (!s.hwTimestamp && !s.demo) warn.push('Ohne Hardware-Zeitstempel: Cinst, VRX, IPT und FPT sind nicht aussagekräftig.');
    if (!s.ptpEnabled && !s.demo) warn.push('Ohne PTP: FPT, Latenz und RTP-Offset sind nicht aussagekräftig.');
    if (s.video && s.video.packets > 0 && s.video.swTimestampPackets > 0) {
      warn.push(`${fmt(s.video.swTimestampPackets / s.video.packets * 100, 2)} % der Videopakete ohne Hardware-Zeitstempel.`);
    }
    if (state.info && !state.info.packetHook && !s.demo) warn.push('MTL ohne Paket-Rückruf: Histogramme und Paketprofile fehlen (patches/mtl anwenden).');
    const b = $('banner');
    if (warn.length && b.hidden) { b.hidden = false; b.className = 'banner'; b.textContent = warn.join(' '); }

    const n = (s.events || []).length;
    state.lastEventCount = n;
    const errors = (s.events || []).slice(0, Math.max(0, n - state.seenEvents)).filter(e => e.level !== 'info').length;
    $('eventBadge').textContent = state.tab === 'events' || !errors ? '' : String(errors);
  }

  // Dauerprüfung der Pegel nach EBU R 103 (ADR 0013)
  function levelClass(l) { return l.verdict === 'failed' ? 'failed' : l.verdict === 'passed' ? 'narrow' : ''; }
  function levelText(l) {
    if (!l.verdict) return '–';
    if (l.verdict === 'passed') return 'R 103 eingehalten';
    const bad = [];
    if (l.gamut.active) bad.push('Gamut');
    if (l.luma.active) bad.push('Y′');
    if (l.reserved.active) bad.push('Sperrwerte');
    return bad.join(', ');
  }

  function chip(cls, label, value) {
    return `<span class="chip ${esc(cls)}"><span class="dot"></span>${esc(label)} <b>${esc(value)}</b></span>`;
  }

  function fmtDuration(sec) {
    sec = Math.floor(sec || 0);
    const h = Math.floor(sec / 3600), m = Math.floor(sec / 60) % 60, s = sec % 60;
    return (h ? h + ':' + String(m).padStart(2, '0') : m) + ':' + String(s).padStart(2, '0');
  }

  function totalLost(s) {
    let lost = 0, unrecovered = 0;
    for (const m of ['video', 'audio']) {
      const c = s.counters && s.counters[m];
      if (c) { lost += c.lost; unrecovered += c.unrecovered; }
    }
    return { lost, unrecovered };
  }

  function videoPass(s) { return (s.video && s.video.pass) || null; }

  // ---------- Übersicht ----------
  function renderOverview(s) {
    const tiles = [];
    if (s.video) {
      for (const p of Object.keys(s.video.paths)) {
        const path = s.video.paths[p];
        const f = path.lastFrame;
        const h = path.histograms;
        tiles.push(tile(path.verdict || '', `Video ${p} · ${s.video.format}`, path.verdict ? verdictLabel[path.verdict] : '–', [
          ['Cinst max', f ? fmt(f.cinstMax, 0) : '–'],
          ['VRX min/max', f ? `${fmt(f.vrxMin, 0)} / ${fmt(f.vrxMax, 0)}` : '–'],
          ['FPT', f ? fmt(us(f.fptNs), 1) + ' µs' : '–'],
          ['Latenz', f ? fmt(us(f.latencyNs), 1) + ' µs' : '–'],
          ['RTP-Offset', f ? fmt(f.rtpOffset, 0) : '–'],
          ['IPT p50/p99', h && h.iptNs && h.iptNs.count ? `${fmt(us(h.iptNs.p50), 3)} / ${fmt(us(h.iptNs.p99), 3)} µs` : '–'],
        ]));
      }
    }
    if (s.audio) {
      for (const p of Object.keys(s.audio.paths)) {
        const path = s.audio.paths[p];
        const a = path.lastPeriod;
        tiles.push(tile(path.verdict || '', `Ton ${p} · ${s.audio.format}`, path.verdict ? verdictLabel[path.verdict] : '–', [
          ['DPVR min/max', a ? `${fmt(a.dpvrMinUs, 0)} / ${fmt(a.dpvrMaxUs, 0)} µs` : '–'],
          ['TSDF', a ? fmt(a.tsdfUs, 0) + ' µs' : '–'],
          ['IPT mittel', a ? fmt(us(a.iptAvgNs), 1) + ' µs' : '–'],
          ['Pakete/200 ms', a ? fmt(a.packets, 0) : '–'],
        ]));
      }
    }
    if (s.levels) {
      const l = s.levels;
      const pct = (v) => fmt(v, v < 10 ? 2 : 1) + ' %';
      tiles.push(tile(levelClass(l), 'Pegel · EBU R 103', levelText(l), [
        ['Gamut', l.last ? pct(l.last.gamutAreaPct) : '–'],
        ['Y′', l.last ? pct(l.last.lumaAreaPct) : '–'],
        ['Y′ min/max', l.last ? `${fmt(l.last.lumaMinPct, 0)}/${fmt(l.last.lumaMaxPct, 0)} %` : '–'],
        ['Sperrwerte', l.last ? fmt(l.last.reservedCodes, 0) : '–'],
        ['Geprüft', `${fmt(l.checkedFps, 1)}/s`],
      ]));
    }
    const ptp = s.ptp;
    tiles.push(tile(ptp.state, 'PTP', ptpLabel[ptp.state], [
      ['Korrektur', ptp.lastDeltaNs !== null ? fmt(ptp.lastDeltaNs, 0) + ' ns' : '–'],
      ['min/mittel/max', ptp.deltaNs ? rangeText(ptp.deltaNs, 1, 0) + ' ns' : '–'],
      ['UTC-Versatz', ptp.utcOffset !== null ? ptp.utcOffset + ' s' : '–'],
      ['Syncs', fmt(ptp.syncs, 0)],
    ]));
    if (s.video && s.video.skew) {
      const sk = s.video.skew;
      tiles.push(tile(sk.lastNs !== null ? 'ok' : '', 'ST 2022-7 Pfadversatz', sk.lastNs !== null ? fmt(us(sk.lastNs), 1) + ' µs' : '–', [
        ['min/mittel/max', sk.totalNs ? rangeText(sk.totalNs, 1e-3, 1) + ' µs' : '–'],
        ['Bilder rekonstruiert', fmt(s.video.frames.reconstructed, 0)],
      ]));
    }
    const lost = totalLost(s);
    tiles.push(tile(lost.unrecovered ? 'error' : lost.lost ? 'warn' : 'ok', 'Paketverlust', fmt(lost.lost, 0), [
      ['nach 2022-7 verloren', fmt(lost.unrecovered, 0)],
      ['Bilder beschädigt', s.video ? fmt(s.video.frames.corrupted, 0) : '–'],
      ['Bilder gesamt', s.video ? fmt(s.video.frames.total, 0) : '–'],
    ]));
    $('overviewTiles').innerHTML = tiles.join('');

    const pass = videoPass(s);
    if (s.video) {
      const vp = s.video.paths;
      $('ovCap1').textContent = 'Cinst max je Bild';
      $('ovCap2').textContent = 'VRX je Bild (min/max)';
      $('ovCap3').textContent = 'FPT und Latenz je Bild (µs)';
      Charts.series(charts.ov1, Object.keys(vp).map(p => ({ data: vp[p].series.cinstMax, color: pathColor(p), label: p, use: 'max' })),
        { window: state.window, yMin: 0, markers: pass ? [
          { y: pass.cinstMaxNarrow, label: 'narrow', color: C('--narrow') },
          { y: pass.cinstMaxWide, label: 'wide', color: C('--wide'), include: false }] : [] });
      Charts.series(charts.ov2, Object.keys(vp).map(p => ({ data: mergeMinMax(vp[p].series.vrxMin, vp[p].series.vrxMax),
                                                         color: pathColor(p), label: p, use: 'band' })),
        { window: state.window, markers: pass ? [
          { y: pass.vrxMaxNarrow, label: 'narrow', color: C('--narrow') }, { y: 0, label: '', color: C('--failed') }] : [] });
      const fl = [];
      for (const p of Object.keys(vp)) {
        fl.push({ data: vp[p].series.fptUs, color: pathColor(p), label: `FPT ${p}`, use: 'max' });
      }
      fl.push({ data: vp.P.series.latencyUs, color: C('--wide'), label: 'Latenz P', use: 'max' });
      Charts.series(charts.ov3, fl, { window: state.window, unit: 'µs',
        markers: pass ? [{ y: pass.trOffsetNs / 1000, label: 'TR_OFFSET', color: C('--failed') }] : [] });
    } else if (s.audio) {
      const ap = s.audio.paths;
      const ps = s.audio.pass;
      $('ovCap1').textContent = 'DPVR min/max je 200 ms (µs)';
      $('ovCap2').textContent = 'TSDF je 200 ms (µs)';
      $('ovCap3').textContent = 'IPT max je 200 ms (µs)';
      Charts.series(charts.ov1, Object.keys(ap).map(p => ({ data: mergeMinMax(ap[p].series.dpvrMinUs, ap[p].series.dpvrMaxUs),
                                                         color: pathColor(p), label: p, use: 'band' })),
        { window: state.window, unit: 'µs', markers: ps ? [{ y: ps.dpvrMaxNarrowUs, label: 'narrow', color: C('--narrow'), include: false }] : [] });
      Charts.series(charts.ov2, Object.keys(ap).map(p => ({ data: ap[p].series.tsdfUs, color: pathColor(p), label: p, use: 'max' })),
        { window: state.window, unit: 'µs', yMin: 0, markers: ps ? [{ y: ps.tsdfMaxNarrowUs, label: 'narrow', color: C('--narrow') }] : [] });
      Charts.series(charts.ov3, Object.keys(ap).map(p => ({ data: ap[p].series.iptMaxNs, color: pathColor(p), label: p, use: 'max' })),
        { window: state.window, unit: 'µs', scale: 1e-3, markers: [{ y: s.audio.packetTimeUs, label: 'Paketzeit', color: C('--ideal') }] });
    } else {
      for (const k of ['ov1', 'ov2', 'ov3']) Charts.noData(charts[k], 'kein Flow gewählt');
    }
    Charts.series(charts.ovPtp, [{ data: s.ptp.series, color: C('--accent'), label: 'Korrektur', use: 'max' }],
      { window: state.window, unit: 'ns', markers: [{ y: 0, color: C('--ideal'), label: '' }] });
  }

  function mergeMinMax(minSeries, maxSeries) {
    if (!minSeries || !maxSeries) return null;
    return { t: maxSeries.t, min: minSeries.min, max: maxSeries.max };
  }

  function tile(cls, label, value, rows) {
    return `<div class="tile ${esc(cls)}"><div class="label">${esc(label)}</div><div class="value">${esc(value)}</div>` +
      `<div class="rows">${rows.map(([k, v]) => `<span>${esc(k)}</span><span>${esc(v)}</span>`).join('')}</div></div>`;
  }

  // ---------- Video ----------
  // Je Kriterium: Messwert des letzten Bildes, Grenzen (narrow/wide), Urteil. Rechnung wie im Timing-Parser von MTL.
  function renderVideoCriteria(f, pass, params) {
    const table = $('videoCriteria');
    if (!f || !pass) { table.innerHTML = '<tr><td class="empty">noch kein Bild bzw. Grenzwerte von MTL</td></tr>'; return; }
    const cls = (ok, wide) => ok ? 'narrow' : wide ? 'wide' : 'failed';
    const rows = [
      ['Cinst (Pakete im Netzwerkpuffer, Modell C)', `${fmt(f.cinstMax, 0)} (max)`, `0 … ${pass.cinstMaxNarrow} / ${pass.cinstMaxWide}`,
       cls(f.cinstMax <= pass.cinstMaxNarrow, f.cinstMax <= pass.cinstMaxWide)],
      ['VRX (Füllstand Empfangspuffer)', `${fmt(f.vrxMin, 0)} … ${fmt(f.vrxMax, 0)}`, `0 … ${pass.vrxMaxNarrow} / ${pass.vrxMaxWide}`,
       f.vrxMin < 0 ? 'failed' : cls(f.vrxMax <= pass.vrxMaxNarrow, f.vrxMax <= pass.vrxMaxWide)],
      ['FPT (erstes Paket gegen Epoche)', `${fmt(us(f.fptNs), 2)} µs`, `< TR_OFFSET ${fmt(pass.trOffsetNs / 1000, 2)} µs`,
       f.fptNs < pass.trOffsetNs ? 'narrow' : 'failed'],
      ['Latenz', `${fmt(us(f.latencyNs), 2)} µs`, `${fmt(pass.latencyMinNs / 1000, 0)} … ${fmt(pass.latencyMaxNs / 1000, 0)} µs`,
       f.latencyNs >= pass.latencyMinNs && f.latencyNs <= pass.latencyMaxNs ? 'narrow' : 'failed'],
      ['RTP-Offset (Takte, 90 kHz)', fmt(f.rtpOffset, 0), `${pass.rtpOffsetMin} … ${pass.rtpOffsetMax}`,
       f.rtpOffset >= pass.rtpOffsetMin && f.rtpOffset <= pass.rtpOffsetMax ? 'narrow' : 'failed'],
      ['RTP-Zeitstempelschritt (Takte)', fmt(f.rtpTsDelta, 0), `${pass.rtpTsDeltaMin} … ${pass.rtpTsDeltaMax}`,
       f.rtpTsDelta >= pass.rtpTsDeltaMin && f.rtpTsDelta <= pass.rtpTsDeltaMax ? 'narrow' : 'failed'],
      ['IPT (Paketabstand, nur Anzeige)', `${fmt(us(f.iptMinNs), 3)} … ${fmt(us(f.iptMaxNs), 3)} µs`, params ? `TRS ${fmt(params.trsNs / 1000, 4)} µs` : '', ''],
    ];
    table.innerHTML = '<tr><th></th><th>Kriterium</th><th>Messwert (letztes Bild)</th><th>Grenze narrow / wide</th></tr>' +
      rows.map(r => `<tr><td><span class="dot ${r[3]}"></span></td><td>${esc(r[0])}</td><td class="mono">${esc(r[1])}</td><td class="mono">${esc(r[2])}</td></tr>`).join('');
  }

  function renderVideo(s) {
    if (!s.video) { for (const k of ['iptHist', 'cinstHist', 'vrxHist', 'vCinstVrx', 'vFptLat', 'vRtp', 'vIptMax']) Charts.noData(charts[k], 'kein Video'); return; }
    setSegEnabled('videoPath', 'R', !!s.video.paths.R);
    const p = state.seg.videoPath;
    const path = s.video.paths[p];
    const pass = videoPass(s);
    const params = s.video.params;
    $('videoSource').textContent = s.video.frameSource === 'mtl'
      ? 'Bildwerte und Urteil: Timing-Parser von MTL · Histogramme: eigene Paketauswertung'
      : 'Bildwerte, Urteil und Histogramme: eigene Paketauswertung';
    const col = pathColor(p);
    const h = path.histograms || {};
    const trsUs = params ? params.trsNs / 1000 : null;
    Charts.histogram(charts.iptHist, h.iptNs, { scale: 1e-3, unit: 'µs', logY: state.logY, color: col,
      markers: trsUs ? [{ x: trsUs, label: 'TRS', color: C('--ideal') }] : [] });
    Charts.histogram(charts.cinstHist, h.cinst, { unit: 'Pakete', logY: state.logY, color: col, minSpan: 8,
      markers: pass ? [{ x: pass.cinstMaxNarrow + 1, label: 'narrow', color: C('--narrow') },
                       { x: pass.cinstMaxWide + 1, label: 'wide', color: C('--wide'), include: false }] : [] });
    Charts.histogram(charts.vrxHist, h.vrx, { unit: 'Pakete', logY: state.logY, color: col, minSpan: 12,
      markers: pass ? [{ x: 0, label: '0', color: C('--failed') },
                       { x: pass.vrxMaxNarrow + 1, label: 'narrow', color: C('--narrow') }] : [] });

    const se = path.series;
    Charts.series(charts.vCinstVrx, [
      { data: se.cinstMax, color: col, label: 'Cinst max', use: 'max' },
      { data: mergeMinMax(se.vrxMin, se.vrxMax), color: C('--ideal'), label: 'VRX min…max', use: 'band' },
    ], { window: state.window, markers: pass ? [{ y: pass.cinstMaxNarrow, label: 'Cinst narrow', color: C('--narrow') }] : [] });
    Charts.series(charts.vFptLat, [
      { data: se.fptUs, color: col, label: 'FPT', use: 'max' },
      { data: se.latencyUs, color: C('--wide'), label: 'Latenz', use: 'max' },
    ], { window: state.window, unit: 'µs', markers: pass ? [{ y: pass.trOffsetNs / 1000, label: 'TR_OFFSET', color: C('--failed') }] : [] });
    Charts.series(charts.vRtp, [{ data: se.rtpOffset, color: col, label: 'RTP-Offset', use: 'band' }],
      { window: state.window, markers: pass ? [
        { y: pass.rtpOffsetMax, label: 'max', color: C('--failed'), include: false },
        { y: pass.rtpOffsetMin, label: 'min', color: C('--failed') }] : [] });
    Charts.series(charts.vIptMax, [{ data: se.iptMaxNs, color: col, label: 'IPT max', use: 'max' }],
      { window: state.window, unit: 'µs', scale: 1e-3, markers: trsUs ? [{ y: trsUs, label: 'TRS', color: C('--ideal') }] : [] });

    const f = path.lastFrame;
    kv($('videoLast'), f ? [
      ['Urteil', f.verdict], ['Ursache', f.cause],
      ['Cinst max / mittel', `${fmt(f.cinstMax, 0)} / ${fmt(f.cinstAvg, 2)}`],
      ['VRX min / max', `${fmt(f.vrxMin, 0)} / ${fmt(f.vrxMax, 0)}`],
      ['IPT min / mittel / max', `${fmt(us(f.iptMinNs), 3)} / ${fmt(us(f.iptAvgNs), 3)} / ${fmt(us(f.iptMaxNs), 3)} µs`],
      ['FPT', fmt(us(f.fptNs), 2) + ' µs'], ['Latenz', fmt(us(f.latencyNs), 2) + ' µs'],
      ['RTP-Offset / Δ', `${fmt(f.rtpOffset, 0)} / ${fmt(f.rtpTsDelta, 0)}`], ['Pakete', fmt(f.packets, 0)],
    ] : [['Status', 'noch kein Bild']]);
    kv($('videoParams'), [
      ['Format', s.video.format], ['Farbe', colorText(s.video.color)], ['Payload-Typ', s.video.payloadType],
      ['Strom P', flowText(s.video.flows.P)], ['Strom R', s.video.flows.R ? flowText(s.video.flows.R) : null],
      ['Pakete je Bild', params ? fmt(params.packetsPerFrame, 0) : null],
      ['TRS', params ? fmt(params.trsNs / 1000, 4) + ' µs' : null],
      ['TR_OFFSET', pass ? fmt(pass.trOffsetNs / 1000, 2) + ' µs' : null],
      ['Cinst narrow / wide', pass ? `${pass.cinstMaxNarrow} / ${pass.cinstMaxWide}` : null],
      ['VRX narrow / wide', pass ? `${pass.vrxMaxNarrow} / ${pass.vrxMaxWide}` : null],
      ['RTP-Offset min / max', pass ? `${pass.rtpOffsetMin} / ${pass.rtpOffsetMax}` : null],
      ['Latenz max', pass ? fmt(pass.latencyMaxNs / 1000, 0) + ' µs' : null],
    ]);
    renderVideoCriteria(f, pass, params);
    const t = path.total;
    kv($('videoTotal'), [
      ['Bilder', fmt(t.frames, 0)],
      ['narrow / wide / failed', `${fmt(t.counts.narrow, 0)} / ${fmt(t.counts.wide, 0)} / ${fmt(t.counts.failed, 0)}`],
      ['Cinst min/mittel/max', rangeText(t.cinst, 1, 2)], ['VRX min/mittel/max', rangeText(t.vrx, 1, 2)],
      ['FPT min/mittel/max', rangeText(t.fptNs, 1e-3, 1) + ' µs'], ['Latenz min/mittel/max', rangeText(t.latencyNs, 1e-3, 1) + ' µs'],
      ['RTP-Offset min/max', t.rtpOffset ? `${fmt(t.rtpOffset.min, 0)} / ${fmt(t.rtpOffset.max, 0)}` : '–'],
    ]);
    const causes = Object.entries(t.failedCauses || {}).sort((a, b) => b[1] - a[1]);
    $('videoCauses').innerHTML = causes.length
      ? causes.map(([c, n]) => `<tr><td>${esc(c)}</td><td>${fmt(n, 0)}</td></tr>`).join('')
      : '<tr><td class="empty">keine</td><td></td></tr>';
  }

  // Farbangaben aus SDP bzw. Flow-Angabe; ohne colorimetry gilt BT709 als Annahme.
  function colorText(c) {
    if (!c) return null;
    const text = `${c.colorimetry} · ${c.tcs} · ${c.range}`;
    return c.colorimetryGiven ? text : `${text} (BT709 angenommen, colorimetry fehlt)`;
  }

  function flowText(f) {
    if (!f) return null;
    return `${f.ip}:${f.udpPort}${f.sourceIp ? ' (Quelle ' + f.sourceIp + ')' : ''}`;
  }

  // ---------- Paketprofil ----------
  function renderProfile(s) {
    const ids = ['profDev', 'profCinst', 'profVrx', 'profShape'];
    if (!s.video) { ids.forEach(k => Charts.noData(charts[k], 'kein Video')); return; }
    setSegEnabled('profilePath', 'R', !!s.video.paths.R);
    const path = s.video.paths[state.seg.profilePath];
    const prof = path.profiles && path.profiles[state.seg.profileKind];
    const params = s.video.params;
    const pass = videoPass(s);
    if (!prof || !params) {
      ids.forEach(k => Charts.noData(charts[k], state.info && !state.info.packetHook ? 'Paketprofil braucht MTL mit Patch' : 'noch kein Profil'));
      kv($('profileTiming'), [['Status', 'noch kein Profil']]);
      $('profileInfo').textContent = '';
      return;
    }
    const col = pathColor(state.seg.profilePath);
    const trs = params.trsNs / 1000;
    const tro = params.trOffsetNs / 1000;
    const ideal = prof.index.map(i => tro + trs * (i + 1));
    const dev = prof.arrivalUs.map((a, k) => a - ideal[k]);
    $('profileInfo').textContent = `RTP ${prof.rtpTimestamp} · ${fmt(prof.packets, 0)} Pakete` +
      (prof.stride > 1 ? ` · Darstellung jedes ${prof.stride}. Pakets (Spitzen erhalten)` : '');
    const devMarkers = [{ y: 0, label: 'Soll', color: C('--ideal') }];
    if (pass) devMarkers.push({ y: -pass.vrxMaxNarrow * trs, label: 'VRX narrow', color: C('--narrow'), include: false });
    Charts.xy(charts.profDev, [{ x: prof.index, y: dev, color: col, mode: 'points', label: 'Abweichung' }], {
      xLabel: 'Paketindex', yLabel: 'µs',
      markersY: devMarkers,
      hover: (x) => nearest(prof.index, x, k => `Paket ${prof.index[k]}\nAnkunft ${fmt(prof.arrivalUs[k], 3)} µs\nSoll ${fmt(ideal[k], 3)} µs\nAbweichung ${fmt(dev[k], 3)} µs`),
    });
    Charts.xy(charts.profCinst, [{ x: prof.index, y: prof.cinst, color: col, mode: 'step', label: 'Cinst' }], {
      xLabel: 'Paketindex', yMin: 0,
      markersY: pass ? [{ y: pass.cinstMaxNarrow, label: 'narrow', color: C('--narrow') }] : [],
      hover: (x) => nearest(prof.index, x, k => `Paket ${prof.index[k]}\nCinst ${prof.cinst[k]}`),
    });
    Charts.xy(charts.profVrx, [{ x: prof.index, y: prof.vrx, color: col, mode: 'step', label: 'VRX' }], {
      xLabel: 'Paketindex',
      markersY: pass ? [{ y: pass.vrxMaxNarrow, label: 'narrow', color: C('--narrow') }, { y: 0, label: '0', color: C('--failed') }] : [],
      hover: (x) => nearest(prof.index, x, k => `Paket ${prof.index[k]}\nVRX ${prof.vrx[k]}`),
    });
    Charts.xy(charts.profShape, [
      { x: prof.arrivalUs, y: prof.index, color: col, mode: 'points', label: 'Ankunft' },
      { x: ideal, y: prof.index, color: C('--ideal'), mode: 'line', dash: [4, 4], label: 'Soll', fit: false },
    ], { xLabel: 'µs seit Bildbeginn', yLabel: 'Paket', xMin: 0,
         markersX: [{ x: tro, label: 'TR_OFFSET', color: C('--failed') }] });
    const f = prof.timing;
    kv($('profileTiming'), [
      ['Urteil', f.verdict], ['Ursache', f.cause],
      ['Cinst max', fmt(f.cinstMax, 0)], ['VRX min / max', `${fmt(f.vrxMin, 0)} / ${fmt(f.vrxMax, 0)}`],
      ['FPT', fmt(us(f.fptNs), 2) + ' µs'], ['Latenz', fmt(us(f.latencyNs), 2) + ' µs'],
      ['IPT min / max', `${fmt(us(f.iptMinNs), 3)} / ${fmt(us(f.iptMaxNs), 3)} µs`],
      ['RTP-Offset', fmt(f.rtpOffset, 0)],
    ]);
  }

  function nearest(xs, x, make) {
    let best = 0, bd = Infinity;
    for (let i = 0; i < xs.length; i++) { const d = Math.abs(xs[i] - x); if (d < bd) { bd = d; best = i; } }
    return make(best);
  }

  // ---------- Ton ----------
  function renderAudio(s) {
    const ids = ['dpvrHist', 'aIptHist', 'aDpvr', 'aTsdf'];
    if (!s.audio) { ids.forEach(k => Charts.noData(charts[k], 'kein Ton')); return; }
    setSegEnabled('audioPath', 'R', !!s.audio.paths.R);
    const p = state.seg.audioPath;
    const path = s.audio.paths[p];
    const pass = s.audio.pass;
    const col = pathColor(p);
    const h = path.histograms || {};
    $('audioInfo').textContent = s.audio.periodSource === 'mtl'
      ? 'Zeiträume und Urteil: Timing-Parser von MTL · Histogramme: eigene Paketauswertung'
      : 'Zeiträume, Urteil und Histogramme: eigene Paketauswertung';
    Charts.histogram(charts.dpvrHist, h.dpvrUs, { unit: 'µs', logY: state.logY, color: col,
      markers: pass ? [{ x: pass.dpvrMaxNarrowUs, label: 'narrow', color: C('--narrow') },
                       { x: 0, label: '0', color: C('--failed') }] : [] });
    Charts.histogram(charts.aIptHist, h.iptNs, { scale: 1e-3, unit: 'µs', logY: state.logY, color: col,
      markers: [{ x: s.audio.packetTimeUs, label: 'Paketzeit', color: C('--ideal') }] });
    const se = path.series;
    Charts.series(charts.aDpvr, [{ data: mergeMinMax(se.dpvrMinUs, se.dpvrMaxUs), color: col, label: 'DPVR min…max', use: 'band' }],
      { window: state.window, unit: 'µs', markers: pass ? [{ y: pass.dpvrMaxNarrowUs, label: 'narrow', color: C('--narrow') }] : [] });
    Charts.series(charts.aTsdf, [{ data: se.tsdfUs, color: col, label: 'TSDF', use: 'max' }],
      { window: state.window, unit: 'µs', yMin: 0, markers: pass ? [
        { y: pass.tsdfMaxNarrowUs, label: 'narrow', color: C('--narrow') },
        { y: pass.tsdfMaxWideUs, label: 'wide', color: C('--wide'), include: false }] : [] });
    const a = path.lastPeriod;
    kv($('audioLast'), a ? [
      ['Urteil', a.verdict], ['Ursache', a.cause],
      ['DPVR min / mittel / max', `${fmt(a.dpvrMinUs, 0)} / ${fmt(a.dpvrAvgUs, 1)} / ${fmt(a.dpvrMaxUs, 0)} µs`],
      ['TSDF', fmt(a.tsdfUs, 0) + ' µs'],
      ['IPT min / mittel / max', `${fmt(us(a.iptMinNs), 1)} / ${fmt(us(a.iptAvgNs), 1)} / ${fmt(us(a.iptMaxNs), 1)} µs`],
      ['Pakete', fmt(a.packets, 0)],
    ] : [['Status', 'noch kein Zeitraum']]);
    kv($('audioParams'), [
      ['Format', s.audio.format], ['Payload-Typ', s.audio.payloadType],
      ['Strom P', flowText(s.audio.flows.P)], ['Strom R', s.audio.flows.R ? flowText(s.audio.flows.R) : null],
      ['Paketzeit', fmt(s.audio.packetTimeUs, 1) + ' µs'], ['Abtastwerte je Paket', s.audio.samplesPerPacket],
      ['DPVR narrow / wide', pass ? `${pass.dpvrMaxNarrowUs} / ${pass.dpvrMaxWideUs} µs` : null],
      ['TSDF narrow / wide', pass ? `${pass.tsdfMaxNarrowUs} / ${pass.tsdfMaxWideUs} µs` : null],
    ]);
  }

  // ---------- PTP ----------
  function renderPtp(s) {
    const p = s.ptp;
    $('ptpTiles').innerHTML = [
      tile(p.state, 'Zustand', ptpLabel[p.state], [
        ['letzter Sync vor', p.sinceLastSyncSec !== null ? fmt(p.sinceLastSyncSec, 2) + ' s' : '–'],
        ['Einrasten / Ausrasten', 'Abweichung vom Mittel < ' + fmt(p.lockThresholdNs, 0) + ' ns (8 Syncs) / ≥ ' + fmt(p.unlockThresholdNs, 0) + ' ns'],
        ['Zeitsprünge (≥ 1 ms)', p.steps ? `${fmt(p.steps, 0)} · zuletzt ${fmt(p.lastStepNs, 0)} ns` : 'keine']]),
      tile(p.state, 'Letzte Korrektur', p.lastDeltaNs !== null ? fmt(p.lastDeltaNs, 0) + ' ns' : '–', [
        ['Mittel der letzten Syncs (Drift je Sync)', p.driftNs !== null ? fmt(p.driftNs, 0) + ' ns' : '–'],
        [p.settling ? 'min / mittel / max (schwingt ein)' : 'min / mittel / max seit Einrasten', p.deltaNs ? rangeText(p.deltaNs, 1, 0) + ' ns' : '–']]),
      tile('', 'UTC-Versatz Grandmaster', p.utcOffset !== null ? p.utcOffset + ' s' : '–', [['Syncs', fmt(p.syncs, 0)]]),
    ].join('');
    Charts.series(charts.ptpSeries, [{ data: p.series, color: C('--accent'), label: 'Korrektur', use: 'max' }], {
      window: state.window, unit: 'ns',
      // Schwellen um den Mittelwert: MTL stellt die Uhr je Sync zurück, die Korrektur ist im Kern die Drift
      // des Oszillators (≈ 1,4 µs bei 11 ppm und 125 ms Abstand), nicht der Fehler.
      markers: [{ y: (p.driftNs || 0) + p.lockThresholdNs, label: 'Schwelle', color: C('--wide'), include: false },
                { y: (p.driftNs || 0) - p.lockThresholdNs, label: '', color: C('--wide'), include: false },
                { y: p.driftNs || 0, label: 'Mittel', color: C('--ideal') }] });
    Charts.histogram(charts.ptpHist, p.histogram, { unit: 'ns', logY: false, color: C('--accent'),
      markers: [{ x: 0, label: '0', color: C('--ideal') }] });
  }

  // ---------- 2022-7 ----------
  function renderRedundancy(s) {
    const sk = s.video && s.video.skew;
    if (!sk) {
      $('redTiles').innerHTML = tile('', 'ST 2022-7', 'nicht aktiv', [['Hinweis', '--video-red und --red-port angeben']]);
      Charts.noData(charts.skewSeries, 'kein redundanter Pfad'); Charts.noData(charts.skewHist, 'kein redundanter Pfad');
      return;
    }
    const cv = s.counters.video;
    $('redTiles').innerHTML = [
      tile('ok', 'Pfadversatz R − P', sk.lastNs !== null ? fmt(us(sk.lastNs), 1) + ' µs' : '–', [
        ['min / mittel / max', sk.totalNs ? rangeText(sk.totalNs, 1e-3, 1) + ' µs' : '–']]),
      tile(cv && cv.paths.P.lost ? 'warn' : 'ok', 'Pfad P', cv ? fmt(cv.paths.P.packets, 0) + ' Pakete' : '–', [
        ['verloren', cv ? fmt(cv.paths.P.lost, 0) : '–'], ['umgeordnet', cv ? fmt(cv.paths.P.reordered, 0) : '–']]),
      tile(cv && cv.paths.R.lost ? 'warn' : 'ok', 'Pfad R', cv ? fmt(cv.paths.R.packets, 0) + ' Pakete' : '–', [
        ['verloren', cv ? fmt(cv.paths.R.lost, 0) : '–'], ['umgeordnet', cv ? fmt(cv.paths.R.reordered, 0) : '–']]),
      tile(cv && cv.unrecovered ? 'error' : 'ok', 'Nach Zusammenführung', cv ? fmt(cv.unrecovered, 0) + ' verloren' : '–', [
        ['Bilder rekonstruiert', fmt(s.video.frames.reconstructed, 0)], ['Bilder beschädigt', fmt(s.video.frames.corrupted, 0)]]),
    ].join('');
    Charts.series(charts.skewSeries, [{ data: sk.series, color: C('--path-r'), label: 'R − P', use: 'band' }],
      { window: state.window, unit: 'µs', scale: 1e-3, markers: [{ y: 0, label: '', color: C('--ideal') }] });
    Charts.histogram(charts.skewHist, sk.histogram, { scale: 1e-3, unit: 'µs', logY: false, color: C('--path-r'),
      markers: [{ x: 0, label: '0', color: C('--ideal') }] });
  }

  // ---------- Zähler ----------
  function renderCounters(s) {
    for (const [m, id] of [['video', 'countersVideo'], ['audio', 'countersAudio']]) {
      const c = s.counters[m];
      const t = $(id);
      if (!c) { t.innerHTML = '<tr><td class="empty">keine Daten</td></tr>'; continue; }
      const paths = Object.keys(c.paths).filter(p => m === 'video' ? (s.video && s.video.paths[p]) : (s.audio && s.audio.paths[p]));
      const rate = state.rates[m] || {};
      const row = (label, fn) => `<tr><td>${esc(label)}</td>${paths.map(p => `<td>${fn(p)}</td>`).join('')}</tr>`;
      t.innerHTML = `<tr><th></th>${paths.map(p => `<th>Pfad ${p}</th>`).join('')}</tr>` +
        row('Pakete', p => fmt(c.paths[p].packets, 0)) +
        row('Pakete/s', p => rate[p] ? fmt(rate[p].pps, 0) : '–') +
        row('Datenrate', p => rate[p] ? fmt(rate[p].bps / 1e6, 1) + ' Mbit/s' : '–') +
        row('Verloren', p => fmt(c.paths[p].lost, 0)) +
        row('Umgeordnet', p => fmt(c.paths[p].reordered, 0)) +
        row('Doppelt (gleicher Pfad)', p => fmt(c.paths[p].duplicates, 0)) +
        row('Fehlerhaft', p => fmt(c.paths[p].errors, 0)) +
        `<tr><th>Strom</th>${paths.map(() => '<th></th>').join('')}</tr>` +
        `<tr><td>Angenommen</td><td colspan="${paths.length}">${fmt(c.received, 0)}</td></tr>` +
        `<tr><td>Unwiederbringlich verloren</td><td colspan="${paths.length}">${fmt(c.unrecovered, 0)}</td></tr>` +
        `<tr><td>Redundante Kopien</td><td colspan="${paths.length}">${fmt(c.redundant, 0)}</td></tr>` +
        `<tr><td>Falscher Payload-Typ</td><td colspan="${paths.length}">${fmt(c.wrongPayloadType, 0)}</td></tr>` +
        `<tr><td>Falsche SSRC</td><td colspan="${paths.length}">${fmt(c.wrongSsrc, 0)}</td></tr>` +
        `<tr><td>Unvollständige Bilder</td><td colspan="${paths.length}">${fmt(c.framesIncomplete, 0)}</td></tr>`;
    }
  }

  // ---------- Ereignisse ----------
  function renderEvents(s) {
    const f = state.seg.eventFilter;
    const scope = state.seg.eventScope;
    const list = (s.events || []).filter(e => (f === 'all' || (f === 'warn' ? e.level !== 'info' : e.level === 'error')) &&
                                              (scope === 'all' || e.flow === state.flowId));
    const label = { info: 'Info', warn: 'Warnung', error: 'Fehler' };
    $('eventTable').innerHTML = list.length
      ? list.map(e => `<tr><td class="time">${esc(e.time.replace('T', ' ').replace('Z', ''))}</td>` +
          `<td class="level"><span class="lvl ${esc(e.level)}">${label[e.level] || esc(e.level)}</span></td><td>${esc(e.text)}</td></tr>`).join('')
      : '<tr><td class="empty">keine Ereignisse</td></tr>';
  }

  // ---------- Flows ----------
  const kindLabel = { video: 'Video', audio: 'Ton', anc: 'Zusatzdaten', hbrmt: 'ST 2022-6', jxs: 'JPEG XS', ndi: 'NDI', ptp: 'PTP', sap: 'SAP', rtp: 'RTP', udp: 'UDP' };
  const order = { failed: 3, wide: 2, narrow: 1 };

  function worstVerdict(f) {
    let worst = null;
    for (const v of Object.values(f.verdict || {})) {
      if (v && (!worst || order[v] > order[worst])) worst = v;
    }
    return worst;
  }

  function mbit(bps) { return bps === null || bps === undefined ? '–' : fmt(bps / 1e6, bps >= 1e8 ? 0 : 1); }

  function updateFlowSelect(s) {
    const sel = $('flowSelect');
    const key = s.flows.map(f => f.id + f.label).join('|');
    if (sel.dataset.key !== key) {
      sel.innerHTML = s.flows.length
        ? s.flows.map(f => `<option value="${esc(f.id)}">${esc(f.label)} · ${esc(f.format)}</option>`).join('')
        : '<option value="">keine Flows</option>';
      sel.dataset.key = key;
    }
    sel.value = state.flowId;
  }

  function updateTabs(s) {
    const kind = s.flow ? s.flow.kind : null;
    const allowed = {
      flows: true, txgen: true, system: true, ptp: true, events: true,
      system10: !!kind && kind !== 'ndi', overview: kind === 'video' || kind === 'audio', counters: kind === 'video' || kind === 'audio',
      redundancy: kind === 'video' || kind === 'audio', scope: kind === 'video' || kind === 'ndi', preview: kind === 'video' || kind === 'audio' || kind === 'jxs' || kind === 'ndi',
      video: kind === 'video', profile: kind === 'video', audio: kind === 'audio', anc: kind === 'anc', hbrmt: kind === 'hbrmt', jxs: kind === 'jxs', ndi: kind === 'ndi',
    };
    document.querySelectorAll('#tabs button[data-tab]').forEach(b => {
      b.disabled = !allowed[b.dataset.tab];
      b.title = b.disabled ? (kind ? 'passt nicht zum gewählten Flow' : 'kein Flow gewählt') : '';
    });
    if (!allowed[state.tab]) showTab(kind === 'anc' ? 'anc' : kind === 'hbrmt' ? 'hbrmt' : kind === 'jxs' ? 'jxs' : kind === 'ndi' ? 'ndi' : kind ? 'overview' : 'flows');
  }

  async function pollFlows() {
    try {
      const res = await fetch('api/flows', { cache: 'no-store' });
      if (!res.ok) return;
      state.flowsData = await res.json();
      if (state.tab === 'flows') renderFlows();
    } catch (_) { /* Abfrage des Snapshots meldet Verbindungsfehler */ }
  }

  function addrText(a) { return a && a.ip ? `${a.ip}:${a.udpPort}` : '–'; }

  // Hinweise zur Erkennung: gleiche Pixelgruppe bei mehreren Formaten, Packmodus
  function discoveredPixelNote(f) {
    if (f.kind !== 'video') return '';
    const parts = [];
    if (f.pixelCandidates && f.pixelCandidates.length > 1) {
      parts.push('oder ' + f.pixelCandidates.slice(1).map(c => c.name).join(', ') + ' (gleiche Pixelgruppe)');
    }
    if (f.packing) parts.push(f.packingCertain ? f.packing : f.packing + ' (oder GPM)');
    return parts.length ? `<span class="sub">${esc(parts.join(' · '))}</span>` : '';
  }

  function renderFlows() {
    const d = state.flowsData;
    if (!d) return;
    // Überwachte Flows
    const m = d.monitored;
    $('monitoredInfo').textContent = `${m.length} von höchstens ${d.maxFlows}`;
    $('monitoredTable').innerHTML = `<tr><th></th><th>Name</th><th>Art</th><th>Format</th><th>Ziel P</th>
      <th>Ziel R</th><th>PT</th><th>Mbit/s P / R</th><th>Pakete/s</th><th>Verlust</th><th>Urteil P / R</th><th></th></tr>` +
      (m.length ? m.map(f => {
        const w = worstVerdict(f);
        const rp = f.rates.P, rr = f.rates.R;
        const v = (p) => f.verdict[p] ? `<span class="verdict ${f.verdict[p]}">${isPlainKind(f.kind) ? plainVerdict[f.verdict[p]] : f.verdict[p]}</span>` : '–';
        return `<tr class="${f.id === state.flowId ? 'selected' : ''}" data-id="${esc(f.id)}">
          <td><span class="dot ${esc(w || '')}"></span></td><td>${esc(f.label)}</td>
          <td><span class="tag ${f.kind}">${kindLabel[f.kind]}</span></td><td class="mono">${esc(f.format)}</td>
          <td class="mono">${esc(addrText(f.flows.P))}${f.flows.P.sourceIp ? `<span class="sub">Quelle ${esc(f.flows.P.sourceIp)}</span>` : ''}</td>
          <td class="mono">${esc(addrText(f.flows.R))}</td><td class="num">${f.kind === 'ndi' ? '–' : f.payloadType}</td>
          <td class="num">${rp ? mbit(rp.bps) : '–'}${f.flows.R ? ' / ' + (rr ? mbit(rr.bps) : '–') : ''}</td>
          <td class="num">${rp ? fmt(rp.pps, 0) : '–'}</td><td class="num">${f.lost === null ? '–' : fmt(f.lost, 0)}</td>
          <td>${v('P')}${f.flows.R ? ' / ' + v('R') : ''}</td>
          <td class="actions"><button class="btn small" data-action="select" data-id="${esc(f.id)}">Anzeigen</button>
              <button class="btn small danger" data-action="remove" data-id="${esc(f.id)}">Entfernen</button></td></tr>`;
      }).join('') : '<tr><td colspan="12" class="empty">Noch kein Flow überwacht – aus der Erkennung übernehmen oder „Flow hinzufügen“.</td></tr>');

    // Erkennung
    const st = d.discovery || {};
    let info = st.interface ? `Schnittstelle ${st.interface}` : 'aus (--discover <schnittstelle>)';
    if (st.frames !== undefined) info += ` · ${fmt(st.frames, 0)} Rahmen`;
    if (st.drops) info += ` · ${fmt(st.drops, 0)} beim Mitlesen verworfen (Sequenzfehler können daher stammen)`;
    if (st.error) info += ` · ${st.error}`;
    $('discoveryInfo').textContent = info;
    const k = state.seg.discKind;
    const list = d.discovered.filter(f => k === 'all' || (k === 'other' ? !['video', 'audio'].includes(f.kind) : f.kind === k));
    $('discoveredTable').innerHTML = `<tr><th></th><th>Ziel</th><th>Quelle</th><th>Art</th><th>Format (geschätzt)</th><th>PT</th>
      <th>SSRC</th><th>Mbit/s</th><th>Pakete/s</th><th>Seq.-Fehler</th><th>DSCP</th><th>VLAN</th><th></th></tr>` +
      (list.length ? list.map((f, i) => {
        const can = ['video', 'audio', 'anc', 'hbrmt', 'jxs'].includes(f.kind) && !f.monitored;
        const status = f.monitored ? `<span class="tag on">überwacht</span>` :
          `<button class="btn small" data-action="monitor" data-index="${d.discovered.indexOf(f)}" ${can ? '' : 'disabled title="Art wird nicht unterstützt"'}>Überwachen</button>`;
        return `<tr class="${f.active ? '' : 'inactive'}"><td><span class="dot ${f.active ? 'ok' : ''}"></span></td>
          <td class="mono">${esc(f.dstIp)}:${f.dstPort}</td><td class="mono">${esc(f.srcIp)}:${f.srcPort}</td>
          <td><span class="tag ${f.kind}">${kindLabel[f.kind] || f.kind}</span></td><td class="mono">${esc(f.format || '–')}${discoveredPixelNote(f)}</td>
          <td class="num">${f.payloadType ?? '–'}</td><td class="mono">${f.ssrc !== null ? '0x' + f.ssrc.toString(16).padStart(8, '0') : '–'}</td>
          <td class="num">${mbit(f.bps)}</td><td class="num">${fmt(f.pps, 0)}</td>
          <td class="num">${fmt(f.sequenceErrors, 0)}</td><td class="num">${f.dscp}</td><td class="num">${f.vlan ?? '–'}</td>
          <td class="actions">${status}${f.monitored && f.monitored !== state.flowId ? ` <button class="btn small" data-action="select" data-id="${esc(f.monitored)}">Anzeigen</button>` : ''}</td></tr>`;
      }).join('') : `<tr><td colspan="13" class="empty">${st.interface ? 'noch keine Pakete' : 'Erkennung nicht aktiv'}</td></tr>`);

    // NDI-Quellen (SDK-Suche)
    const nd = d.ndi || {};
    $('ndiSourcesNote').textContent = nd.note || '';
    const ns = nd.sources || [];
    $('ndiSourcesTable').innerHTML = '<tr><th>Quelle</th><th>Adresse</th><th></th></tr>' +
      (ns.length ? ns.map((x, i) => `<tr><td class="mono">${esc(x.name)}</td><td class="mono">${esc(x.url || '–')}</td><td class="actions">${
        x.monitored ? `<span class="tag on">überwacht</span> <button class="btn small" data-action="select" data-id="${esc(x.monitored)}">Anzeigen</button>`
                    : `<button class="btn small" data-action="ndi" data-index="${i}">Überwachen</button>`}</td></tr>`).join('')
        : `<tr><td colspan="3" class="empty">${nd.available ? 'keine NDI-Quellen gefunden' : 'NDI nicht verfügbar'}</td></tr>`);

    // SAP
    const a = d.announced;
    $('announcedTable').innerHTML = `<tr><th>Name</th><th>Quelle</th><th>Medien</th><th>zuletzt</th><th></th></tr>` +
      (a.length ? a.map(e => {
        const media = e.media.map(x => `<span class="tag ${x.kind}">${kindLabel[x.kind]}</span> ${esc(x.format)} · ${esc(x.address)}${x.redundant ? ' (+R)' : ''}${x.monitored ? ' <span class="tag on">überwacht</span>' : ''}`).join('<br>');
        const all = e.media.length && e.media.every(x => x.monitored);
        return `<tr><td>${esc(e.name || '–')}</td><td class="mono">${esc(e.origin)}</td><td>${media || esc(e.errors.join('; '))}</td>
          <td class="num">vor ${fmt(e.lastSeenSec, 0)} s</td>
          <td><button class="btn small" data-action="sap" data-key="${esc(e.key)}" ${all || !e.media.length ? 'disabled' : ''}>Überwachen</button></td></tr>`;
      }).join('') : '<tr><td colspan="5" class="empty">keine Ankündigungen</td></tr>');
  }

  // ---------- Testsender ----------
  const txStateLabel = { stopped: 'gestoppt', starting: 'startet …', sending: 'sendet', stopping: 'stoppt …', error: 'Fehler' };
  const ptimePerSecond = { '125us': 8000, '250us': 4000, '333us': 3000, '1ms': 1000, '4ms': 250 };

  async function pollTx() {
    try {
      const res = await fetch('api/tx', { cache: 'no-store' });
      if (!res.ok) return;
      state.tx = await res.json();
      if (state.tab === 'txgen') renderTx();
    } catch (_) { /* Abfrage des Snapshots meldet Verbindungsfehler */ }
  }

  // Beschreibung wie bei --tx-video / --tx-audio
  function txSpec(f) {
    if (f.kind === 'ndi') {
      const n = f.ndi;
      return [n.source.replace(/,/g, ' '), `format=${n.width}x${n.height}p${n.rate}`, `channels=${n.audioChannels}`,
              `samplerate=${n.audioSampleRate}`, `timecode=${n.wallClockTimecode ? 'wall' : 'synth'}`,
              f.label ? 'name=' + f.label.replace(/,/g, ' ') : null].filter(Boolean).join(',');
    }
    const spec = [`${f.ip}:${f.udpPort}`];
    if (f.kind === 'video') {
      spec.push(`format=${f.video.width}x${f.video.height}${f.video.interlaced ? 'i' : 'p'}${f.video.rate}`,
                `sampling=${f.video.sampling}`, `depth=${f.video.depth}`, `packing=${f.video.packing}`);
    } else if (f.kind === 'jxs') {
      spec.push(`format=${f.jxs.width}x${f.jxs.height}${f.jxs.interlaced ? 'i' : 'p'}${f.jxs.rate}`, `depth=${f.jxs.depth}`,
                `bpp=${f.jxs.bppNumerator}/${f.jxs.bppDenominator}`);
    } else if (f.kind === 'anc') {
      spec.push(`format=1920x1080${f.anc.interlaced ? 'i' : 'p'}${f.anc.rate}`);
    } else if (f.kind === 'audio') {
      spec.push(`format=L${f.audio.bitDepth}/${f.audio.sampleRate}/${f.audio.channels}`, `ptime=${f.audio.ptime}`);
    }
    if (f.kind === 'video' && f.video.startVrx) spec.push(`start-vrx=${f.video.startVrx}`);
    spec.push(`pt=${f.payloadType}`);
    if (f.label) spec.push('name=' + f.label.replace(/,/g, ' '));
    return spec.join(',');
  }

  // Bit je Bildpunkt: Werte je Bildpunkt (4:2:2 = 2, 4:2:0 = 1,5, 4:4:4 und RGB = 3) mal Tiefe
  function bitsPerPixel(sampling, depth) {
    const samples = sampling === 'YCbCr-4:2:2' ? 2 : sampling === 'YCbCr-4:2:0' ? 1.5 : 3;
    return samples * depth;
  }

  // Nutzdatenrate in Gbit/s (4:2:2, 10 Bit = 20 Bit je Bildpunkt; bei Zeilensprung halbe Höhe je Halbbild)
  function txVideoGbit(width, height, rate, interlaced, sampling = 'YCbCr-4:2:2', depth = 10) {
    return width * (interlaced ? height / 2 : height) * bitsPerPixel(sampling, +depth) * rate / 1e9;
  }

  function txFormValues() {
    const f = $('txForm').elements;
    const kind = f.kind.value;
    const out = { kind, address: f.address.value.trim(), pt: f.pt.value, name: f.name.value.trim().replace(/,/g, ' ') };
    if (kind === 'video') {
      out.resolution = f.resolution.value.trim();
      out.rate = f.rate.value;
      out.interlaced = f.interlaced.checked;
      out.startVrx = f.startVrx.value;
      out.sampling = f.sampling.value;
      out.depth = f.depth.value;
      out.packing = f.packing.value;
    } else if (kind === 'ndi') {
      out.source = f.ndiName.value.trim().replace(/,/g, ' ');
      out.resolution = f.resolution.value.trim();
      out.rate = f.rate.value;
      out.channels = +f.channels.value;
      out.sampleRate = +f.sampleRate.value;
      out.timecode = f.ndiTimecode.value;
    } else if (kind === 'jxs') {
      out.resolution = f.resolution.value.trim();
      out.rate = f.rate.value;
      out.interlaced = f.interlaced.checked;
      out.depth = f.jxsDepth.value;
      out.bpp = f.bpp.value.trim();
    } else if (kind === 'anc') {
      out.rate = f.rate.value;
      out.interlaced = f.interlaced.checked;
    } else if (kind === 'audio') {
      out.sampleRate = +f.sampleRate.value;
      out.bitDepth = +f.bitDepth.value;
      out.channels = +f.channels.value;
      out.ptime = f.ptime.value;
    }
    return out;
  }

  function txFormSpec() {
    const v = txFormValues();
    if (v.kind === 'ndi') {
      const parts = [v.source, `format=${v.resolution}p${v.rate}`, `channels=${v.channels}`, `samplerate=${v.sampleRate}`, `timecode=${v.timecode}`];
      if (v.name) parts.push('name=' + v.name);
      return { kind: 'ndi', spec: parts.join(',') };
    }
    const spec = [v.address];
    if (v.kind === 'video') {
      spec.push(`format=${v.resolution}${v.interlaced ? 'i' : 'p'}${v.rate}`, `sampling=${v.sampling}`, `depth=${v.depth}`, `packing=${v.packing}`);
      if (+v.startVrx > 0) spec.push(`start-vrx=${+v.startVrx}`);
    } else if (v.kind === 'jxs') {
      spec.push(`format=${v.resolution}${v.interlaced ? 'i' : 'p'}${v.rate}`, `depth=${v.depth}`, `bpp=${v.bpp}`);
    } else if (v.kind === 'anc') {
      spec.push(`format=1920x1080${v.interlaced ? 'i' : 'p'}${v.rate}`);
    } else if (v.kind === 'audio') spec.push(`format=L${v.bitDepth}/${v.sampleRate}/${v.channels}`, `ptime=${v.ptime}`);
    if (v.pt !== '') spec.push('pt=' + v.pt);
    if (v.name) spec.push('name=' + v.name);
    return { kind: v.kind, spec: spec.join(',') };
  }

  function updateTxForm() {
    const form = $('txForm');
    const kind = form.elements.kind.value;
    form.querySelectorAll('[data-kind]').forEach(el => { el.hidden = !el.dataset.kind.split(' ').includes(kind); });
    form.elements.address.required = kind !== 'ndi'; // ausgeblendete Pflichtfelder blockieren das Absenden
    // Hinweis zur Last bzw. Paketgröße
    const v = txFormValues();
    const est = $('txEstimate');
    est.className = 'hint';
    if (kind === 'video') {
      const m = /^(\d+)x(\d+)$/.exec(v.resolution);
      if (!m) { est.textContent = 'Auflösung als Breite x Höhe, z. B. 1920x1080.'; return; }
      const gbit = txVideoGbit(+m[1], +m[2], parseFloat(v.rate), v.interlaced, v.sampling, v.depth);
      if (v.sampling === 'YCbCr-4:2:0' && v.interlaced) { est.className = 'hint warn'; est.textContent = 'YCbCr 4:2:0 gibt es als Testbild nur progressiv.'; return; }
      est.textContent = `Nutzdaten ca. ${fmt(gbit, 2)} Gbit/s (auf der Leitung rund 5 % mehr).`;
      if (gbit * 1.05 > 9.5) { est.className = 'hint warn'; est.textContent += ' Mehr, als ein 10G-Link trägt.'; }
    } else if (kind === 'ndi') {
      est.textContent = 'NDI-Testsender: Testbild (UYVY) und Testton (float) über das NDI SDK im Verwaltungsnetz. Full-NDI braucht etwa 100 bis 250 Mbit/s je Strom bei 1080p; der Name erscheint im NDI-Netz mit dem Rechnernamen davor.';
    } else if (kind === 'jxs') {
      const m = /^(\d+)x(\d+)$/.exec(v.resolution);
      const bm = /^(\d+)(?:\/(\d+))?$/.exec(v.bpp);
      const rm = /^1:(\d+(?:\.\d+)?)$/.exec(v.bpp);
      if (!m || (!bm && !rm)) { est.textContent = 'Auflösung als Breite x Höhe, Kompression als 3, 5/2 oder 1:8 angeben.'; return; }
      const raw = 2 * +v.depth; // unkomprimiert: 4:2:2, Bit je Pixel
      const bpp = rm ? raw / +rm[1] : +bm[1] / (bm[2] ? +bm[2] : 1);
      const mbit = +m[1] * (v.interlaced ? +m[2] / 2 : +m[2]) * bpp * parseFloat(v.rate) / 1e6;
      est.textContent = `Codestream ca. ${fmt(mbit, 0)} Mbit/s bei ${fmt(bpp, 2)} Bit je Pixel, Kompression 1:${fmt(raw / bpp, 1)} (auf der Leitung rund 5 % mehr).`;
    } else if (kind === 'anc') {
      est.textContent = 'Vier ANC-Pakete je Bild (Payload-ID, Zeitcode, AFD, CEA-708) mit Platzhalter-Nutzdaten; sehr geringe Last.';
    } else if (kind === 'hbrmt') {
      est.textContent = 'SD-SDI über IP: 982 Datagramme je Bild, rund 24 500 je Sekunde, etwa 270 Mbit/s. Pakete von MTL nach dem Muster des RTP-Passthrough getaktet.';
    } else {
      const perSecond = ptimePerSecond[v.ptime];
      const samples = Math.round(v.sampleRate / perSecond);
      const bytes = samples * v.channels * (v.bitDepth / 8);
      const maxChannels = Math.min(64, Math.floor(1440 / (samples * (v.bitDepth / 8))));
      est.textContent = `${samples} Abtastwerte je Kanal und Paket, Nutzlast ${bytes} Byte (höchstens 1440); mit dieser Paketzeit höchstens ${maxChannels} Kanäle.`;
      if (bytes > 1440) est.className = 'hint warn';
    }
  }

  // Standardziel für einen neuen Eintrag: erste freie Adresse in 239.211.0.x (Video) bzw. 239.211.1.x (Ton)
  function nextTxAddress(kind) {
    if (kind === 'ndi') return '';
    const used = new Set(((state.tx && state.tx.flows) || []).map(f => `${f.ip}:${f.udpPort}`));
    for (let i = 1; i < 250; ++i) {
      const a = { video: `239.211.0.${i}:20000`, audio: `239.211.1.${i}:30000`, anc: `239.211.2.${i}:40000`, hbrmt: `239.211.3.${i}:5004`, jxs: `239.211.4.${i}:20000` }[kind] || `239.211.0.${i}:20000`;
      if (!used.has(a)) return a;
    }
    return '';
  }

  function txMessage(text, error) {
    const msg = $('txMsg');
    msg.hidden = !text;
    msg.className = 'msg' + (error ? ' error' : '');
    msg.textContent = text || '';
  }

  function txResetForm() {
    state.txEditing = null;
    const f = $('txForm').elements;
    f.kind.disabled = false;
    f.address.value = nextTxAddress(f.kind.value);
    f.name.value = '';
    f.pt.value = { video: 96, audio: 97, anc: 100, hbrmt: 98, jxs: 112 }[f.kind.value] || 96;
    $('txFormTitle').textContent = 'Testsender anlegen';
    $('txSubmit').textContent = 'Anlegen und senden';
    $('txSave').hidden = false;
    $('txCancel').hidden = true;
    updateTxForm();
  }

  function txEdit(id) {
    const f = ((state.tx && state.tx.flows) || []).find(x => x.id === id);
    if (!f) return;
    state.txEditing = id;
    const e = $('txForm').elements;
    e.kind.value = f.kind;
    e.kind.disabled = true;
    e.address.value = f.kind === 'ndi' ? '' : `${f.ip}:${f.udpPort}`;
    if (f.kind === 'ndi') {
      e.ndiName.value = f.ndi.source;
      e.resolution.value = `${f.ndi.width}x${f.ndi.height}`;
      e.rate.value = f.ndi.rate;
      e.channels.value = f.ndi.audioChannels;
      e.sampleRate.value = String(f.ndi.audioSampleRate);
      e.ndiTimecode.value = f.ndi.wallClockTimecode ? 'wall' : 'synth';
    }
    e.name.value = f.label;
    e.pt.value = f.payloadType;
    if (f.kind === 'video') {
      e.resolution.value = `${f.video.width}x${f.video.height}`;
      e.rate.value = f.video.rate;
      e.interlaced.checked = f.video.interlaced;
      e.startVrx.value = f.video.startVrx || 0;
      e.sampling.value = f.video.sampling;
      e.depth.value = String(f.video.depth);
      e.packing.value = f.video.packing;
    } else if (f.kind === 'jxs') {
      e.resolution.value = `${f.jxs.width}x${f.jxs.height}`;
      e.rate.value = f.jxs.rate;
      e.interlaced.checked = f.jxs.interlaced;
      e.jxsDepth.value = String(f.jxs.depth);
      e.bpp.value = f.jxs.bppDenominator === 1 ? String(f.jxs.bppNumerator) : `${f.jxs.bppNumerator}/${f.jxs.bppDenominator}`;
    } else if (f.kind === 'anc') {
      e.rate.value = f.anc.rate;
      e.interlaced.checked = f.anc.interlaced;
    } else if (f.kind === 'audio') {
      e.sampleRate.value = f.audio.sampleRate;
      e.bitDepth.value = f.audio.bitDepth;
      e.channels.value = f.audio.channels;
      e.ptime.value = f.audio.ptime;
    }
    $('txFormTitle').textContent = `Einstellungen von ${f.label} ändern`;
    $('txSubmit').textContent = 'Übernehmen';
    $('txSave').hidden = true;
    $('txCancel').hidden = false;
    updateTxForm();
    txMessage('');
    $('txFormCard').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  }

  async function txRequest(method, path, body) {
    try {
      const res = await fetch(path, { method, headers: { 'Content-Type': 'application/json' }, body: body ? JSON.stringify(body) : undefined });
      const r = await res.json();
      if (r.flows) { state.tx = r; renderTx(); }
      if (!res.ok || r.ok === false) { txMessage(r.error || `Fehler ${res.status}`, true); return null; }
      return r;
    } catch (err) {
      txMessage('Fehler: ' + err.message, true);
      return null;
    }
  }

  // ---------- ST 2110-10 ----------
  const s10Label = { ok: 'ok', warn: 'Warnung', fail: 'Fehler', na: 'n. a.' };
  const s10Dot = { ok: 'narrow', warn: 'wide', fail: 'failed', na: '' };

  function renderSystem10(s) {
    const r = s.flow && s.flow.system10;
    if (!r) { $('s10Table').innerHTML = ''; return; }
    $('s10Info').textContent = `${s.flow.label} · Gesamturteil: ${s10Label[r.verdict] || r.verdict}`;
    $('s10Table').innerHTML = '<tr><th></th><th>Prüfung</th><th>Messwert</th><th>Grenze / Soll</th><th>Hinweis</th></tr>' +
      r.checks.map(c => `<tr><td><span class="dot ${s10Dot[c.verdict] || ''}" title="${esc(s10Label[c.verdict] || '')}"></span></td>
        <td>${esc(c.label)}</td><td class="mono">${esc(c.value)}</td><td class="mono">${esc(c.limit)}</td>
        <td class="wrap note">${esc(c.note || "")}</td></tr>`).join('');
  }

  // ---------- ST 2110-40 (Zusatzdaten) ----------
  function checkRows(table, checks) {
    table.innerHTML = (checks || []).map(c =>
      `<tr><td><span class="dot ${s10Dot[c.verdict] || ''}" title="${esc(s10Label[c.verdict] || '')}"></span> ${esc(c.label)}</td>
       <td>${esc(c.value)}${c.limit ? ` <span class="hint">Soll ${esc(c.limit)}</span>` : ''}</td></tr>`).join('');
  }

  function renderAnc(s) {
    const a = s.anc;
    if (!a) {
      for (const k of ['ancPerFrame', 'ancLatency', 'ancLatHist']) Charts.noData(charts[k], 'kein Zusatzdaten-Flow');
      return;
    }
    const cls = a.verdict ? plainClass[a.verdict] : '';
    const fr = a.frames;
    const step = a.rtpStep;
    const lat = a.latency;
    $('ancTiles').innerHTML = [
      tile(cls, `Zusatzdaten · ${a.format}`, a.verdict ? plainVerdict[a.verdict] : '–', [
        ['Bilder', fmt(fr.total, 0)], ['beschädigt', fmt(fr.corrupted, 0)], ['ohne ANC-Paket', fmt(fr.empty, 0)],
        ['ohne Marker', fmt(fr.noMarker, 0)], ['Ursache', a.cause || '–']]),
      tile('', 'ANC-Pakete', fmt(a.ancPackets, 0), [
        ['je Bild min / Mittel / max', fr.total ? `${fmt(a.perFrame.min, 0)} / ${fmt(a.perFrame.avg, 1)} / ${fmt(a.perFrame.max, 0)}` : '–'],
        ['RTP-Pakete', fmt(a.rtpPackets, 0)], ['Nutzdatenwörter', fmt(a.udwWords, 0)],
        ['Pakete fehlen', fmt(a.seqLost, 0)], ['Bilder mit Lücke', fmt(a.seqDiscontFrames, 0)]]),
      tile(step.errors ? 'warn' : step.last === null ? '' : 'ok', 'RTP-Zeitstempelschritt', step.last === null ? '–' : fmt(step.last, 0), [
        ['min / max', step.last === null ? '–' : `${fmt(step.min, 0)} / ${fmt(step.max, 0)}`],
        ['Soll (90 kHz)', step.expectedMin === step.expectedMax ? fmt(step.expectedMin, 0) : `${fmt(step.expectedMin, 0)} / ${fmt(step.expectedMax, 0)}`],
        ['Abweichungen', fmt(step.errors, 0)]]),
      tile(lat && lat.warnings ? 'warn' : lat ? 'ok' : '', 'Zeitbezug (erstes Paket)', lat ? fmt(lat.lastUs, 0) + ' µs' : '–', [
        ['min / Mittel / max', lat ? `${fmt(lat.minUs, 0)} / ${fmt(lat.avgUs, 0)} / ${fmt(lat.maxUs, 0)} µs` : '–'],
        ['Bildperiode', fmt(a.periodUs, 0) + ' µs'], ['außerhalb einer Periode', lat ? fmt(lat.warnings, 0) : '–']]),
    ].join('');
    const se = a.series;
    Charts.series(charts.ancPerFrame, [{ data: se.ancPerFrame, color: C('--accent'), label: 'ANC-Pakete', use: 'max' }],
      { window: state.window, yMin: 0 });
    Charts.series(charts.ancLatency, [{ data: se.latencyUs, color: C('--path-p'), label: 'Zeitbezug', use: 'max' }],
      { window: state.window, unit: 'µs', markers: [{ y: 0, label: 'Sollzeit', color: C('--ideal') }] });
    Charts.histogram(charts.ancLatHist, lat ? lat.histogram : null, { unit: 'µs', logY: state.logY, color: C('--path-p'),
      markers: [{ x: 0, label: 'Sollzeit', color: C('--ideal') }] });
    checkRows($('ancChecks'), a.system10);
    $('ancData').innerHTML = '<tr><th>DID</th><th>SDID</th><th>Datenart</th><th>Pakete</th><th>Bilder mit Paket</th><th>max. je Bild</th><th>Zeilen</th><th>Nutzdatenwörter (letztes)</th><th>zuletzt vor</th></tr>' +
      (a.data.length ? a.data.map(d => `<tr><td class="mono">0x${d.did.toString(16).toUpperCase().padStart(2, '0')}</td>
        <td class="mono">0x${d.sdid.toString(16).toUpperCase().padStart(2, '0')}</td><td>${esc(d.name || 'unbekannt')}</td>
        <td class="num">${fmt(d.count, 0)}</td><td class="num">${fmt(d.framesWith, 0)}</td><td class="num">${d.maxPerFrame}</td>
        <td class="num">${d.minLine === d.maxLine ? d.minLine : d.minLine + '–' + d.maxLine}</td><td class="num">${d.lastUdwWords}</td>
        <td class="num">${fmt(d.sinceLastSec, 1)} s</td></tr>`).join('') : '<tr><td colspan="9" class="empty">Noch keine ANC-Pakete.</td></tr>');
    const last = a.last;
    $('ancLastInfo').textContent = last ? `RTP-Zeitstempel ${last.rtpTimestamp} · ${last.rtpPackets} RTP-Pakete${last.interlaced ? (last.secondField ? ' · Halbbild 2' : ' · Halbbild 1') : ''}` : '';
    $('ancLast').innerHTML = '<tr><th>DID / SDID</th><th>Datenart</th><th>Zeile</th><th>Offset</th><th>Kanal</th><th>Nutzdatenwörter</th></tr>' +
      (last && last.anc.length ? last.anc.map(p => `<tr><td class="mono">0x${p.did.toString(16).toUpperCase().padStart(2, '0')} / 0x${p.sdid.toString(16).toUpperCase().padStart(2, '0')}</td>
        <td>${esc(p.name || 'unbekannt')}</td><td class="num">${p.line}</td><td class="num">${p.horiOffset}</td><td>${p.luma ? 'Luma (Y)' : 'Chroma (C)'}</td>
        <td class="num">${p.udwWords}</td></tr>`).join('') : '<tr><td colspan="6" class="empty">Das letzte Bild enthielt keine ANC-Pakete.</td></tr>');
  }

  // ---------- ST 2110-22 (JPEG XS) ----------
  function renderJxs(s) {
    const j = s.jxs;
    if (!j) {
      for (const k of ['jxsRate', 'jxsFrameBytes', 'jxsSend', 'jxsLatency', 'jxsIpt']) Charts.noData(charts[k], 'kein JPEG-XS-Flow');
      return;
    }
    const cls = j.verdict ? plainClass[j.verdict] : '';
    const fs = j.frameSize;
    const sd = j.sendDuration;
    const lat = j.latency;
    $('jxsTiles').innerHTML = [
      tile(cls, `JPEG XS · ${j.flowFormat}`, j.verdict ? plainVerdict[j.verdict] : '–', [
        ['Profil', j.format ? (j.format.profile || j.format.ppih) : '–'],
        ['Level', j.format ? [j.format.level, j.format.sublevel].filter(Boolean).join(', ') || j.format.plev : '–'],
        ['Ursache', j.cause || '–']]),
      tile(j.lost ? 'failed' : j.packets ? 'ok' : '', 'Pakete', fmt(j.packets, 0), [
        ['verloren / vertauscht', `${fmt(j.lost, 0)} / ${fmt(j.reordered, 0)}`],
        ['Bilder', fmt(j.frames, 0)], ['Pakete/s', fmt(j.rate.pps, 0)], ['Datenrate', fmt(j.rate.mbit, 1) + ' Mbit/s']]),
      tile(fs ? (fs.cbr ? 'ok' : '') : '', 'Bildgröße', fs ? fmt(fs.lastBytes, 0) + ' Byte' : '–', [
        ['Pakete je Bild min / max', fs ? `${fmt(fs.minPackets, 0)} / ${fmt(fs.maxPackets, 0)}` : '–'],
        ['Bits je Pixel', fs && fs.bitsPerPixel !== null ? fmt(fs.bitsPerPixel, 2) : '–'],
        ['Datenrate', fs ? (fs.cbr ? 'konstant (CBR)' : 'schwankend (VBR)') : '–']]),
      tile(j.stepErrors || j.frameCounterErrors || (lat && lat.warnings) ? 'warn' : lat ? 'ok' : '', 'Zeit', lat ? fmt(lat.lastUs, 0) + ' µs' : '–', [
        ['erstes Paket gegen Sollzeit', lat ? `${fmt(lat.minUs, 0)} … ${fmt(lat.maxUs, 0)} µs` : '–'],
        ['Sendedauer je Bild', sd ? `${fmt(sd.minPct, 0)} … ${fmt(sd.maxPct, 0)} %` : '–'],
        ['Zeitstempelschritt', j.rtpStep.last === null ? '–' : fmt(j.rtpStep.last, 0)]]),
    ].join('');
    const se = j.series;
    Charts.series(charts.jxsRate, [{ data: se.mbit, color: C('--accent'), label: 'Mbit/s', use: 'max' }], { window: state.window, unit: 'Mbit/s', yMin: 0 });
    Charts.series(charts.jxsFrameBytes, [{ data: se.frameBytes, color: C('--path-p'), label: 'Byte', use: 'max' }], { window: state.window, yMin: 0 });
    Charts.series(charts.jxsSend, [{ data: se.sendPct, color: C('--path-r'), label: '%', use: 'max' }],
      { window: state.window, unit: '%', yMin: 0, markers: [{ y: 100, label: 'Bildperiode', color: C('--ideal') }] });
    Charts.series(charts.jxsLatency, [{ data: se.latencyUs, color: C('--accent'), label: 'Zeitbezug', use: 'max' }],
      { window: state.window, unit: 'µs', markers: [{ y: 0, label: 'Sollzeit', color: C('--ideal') }] });
    Charts.histogram(charts.jxsIpt, j.iptHistogram, { unit: 'µs', logY: state.logY, color: C('--accent') });
    checkRows($('jxsChecks'), j.system10.concat([
      { label: 'RTP-Header (V=2, P=0, X=0, CC=0)', value: fmt(j.badRtp, 0) + ' Verstöße', verdict: j.badRtp ? 'warn' : 'ok' },
      { label: 'Nutzdaten-Kopf (I-Feld, Halbbild passend)', value: fmt(j.badHeader, 0) + ' Verstöße', verdict: j.badHeader ? 'warn' : 'ok' },
      { label: 'Paketzähler (P/SEP) lückenlos im Bild', value: fmt(j.counterErrors, 0) + ' Sprünge', verdict: j.counterErrors ? 'fail' : 'ok' },
      { label: 'F-Zähler zählt je Bild um 1', value: fmt(j.frameCounterErrors, 0) + ' Sprünge', verdict: j.frameCounterErrors ? 'warn' : 'ok' },
      { label: 'Marker am letzten Paket jedes Bildes', value: fmt(j.noMarker, 0) + ' Bilder ohne', verdict: j.noMarker ? 'warn' : 'ok' },
      { label: 'Format und Paketierung bleiben gleich', value: fmt(j.formatChanges, 0) + ' Wechsel', verdict: j.formatChanges ? 'warn' : 'ok' },
    ]));
    const f = j.format;
    kv($('jxsFormat'), f ? [
      ['Farbe (SDP)', colorText(j.color)],
      ['Profil (Ppih)', `${f.profile || 'unbekannt'} · ${f.ppih}`],
      ['Level (Plev)', `${[f.level, f.sublevel].filter(Boolean).join(', ') || 'unbekannt'} · ${f.plev}`],
      ['Bildgröße', `${f.width} × ${f.height}`],
      ['Komponenten', f.components], ['Abtastung', f.sampling], ['Bittiefe', f.bitDepth],
      ['Farbtransformation', f.colourTransform === 1 ? 'RGB (RCT)' : f.colourTransform === 0 ? 'keine' : String(f.colourTransform)],
      ['Zerlegung waagerecht / senkrecht', `${f.decompositionH} / ${f.decompositionV}`],
      ['Verlustfrei', f.lossless ? 'ja' : 'nein'], ['Raw-Modus je Paket', f.rawMode ? 'ja' : 'nein'],
      ['Codestream (Lcod)', f.codestreamBytes ? fmt(f.codestreamBytes, 0) + ' Byte' : null],
    ] : [['Farbe (SDP)', colorText(j.color)], ['Status', 'noch kein Codestream-Kopf (erstes Paket eines Bildes)']]);
    const m = j.mode;
    kv($('jxsMode'), [
      ['Paketierung (K)', m ? m.packetization : null],
      ['Übertragung (T)', m ? (m.sequential ? 'in Reihenfolge' : 'beliebige Reihenfolge') : null],
      ['Halbbild (I)', m ? ['progressiv', 'ungültig', 'erstes Halbbild', 'zweites Halbbild'][m.interlace] : null],
      ['Payload-Typ', j.payloadType], ['Strom P', flowText(j.flows.P)], ['Strom R', j.flows.R ? flowText(j.flows.R) : null],
      ['Pakete mit Software-Zeit', j.swTimestampPackets ? fmt(j.swTimestampPackets, 0) : 'keine'],
    ]);
  }

  // ---------- NDI ----------
  function renderNdi(s) {
    const n = s.ndi;
    if (!n) {
      for (const k of ['ndiFps', 'ndiInterval', 'ndiOffset', 'ndiNet', 'ndiHist', 'ndiJitter']) Charts.noData(charts[k], 'kein NDI-Flow');
      return;
    }
    const cls = n.verdict ? plainClass[n.verdict] : '';
    const f = n.format;
    const iv = n.interval;
    const off = n.offset;
    const sdk = n.sdk;
    const au = n.audio;
    const av = n.avOffset;
    $('ndiTiles').innerHTML = [
      tile(cls, `NDI · ${n.source}`, n.verdict ? plainVerdict[n.verdict] : '–', [
        ['Format', f ? `${f.width}×${f.height} ${f.fourcc} ${fmt(f.fps, 2)} Hz` : '–'],
        ['Bilder', fmt(n.frames, 0)], ['Ursache', n.cause || '–']]),
      tile(n.stalled ? 'failed' : n.frames ? 'ok' : '', 'Bildrate', fmt(n.rate.fps, 1) + ' Hz', [
        ['Soll', f ? fmt(f.fps, 2) + ' Hz' : '–'],
        ['Abstand min / max', iv ? `${fmt(iv.minUs / 1000, 1)} / ${fmt(iv.maxUs / 1000, 1)} ms` : '–'],
        ['zu spät / gestaut', iv ? `${fmt(iv.late, 0)} / ${fmt(iv.burst, 0)}` : '–']]),
      tile(sdk && (sdk.videoDropped || sdk.audioDropped) ? 'failed' : sdk ? 'ok' : '', 'Empfänger (SDK)', sdk ? `${fmt(sdk.videoDropped, 0)} verworfen` : '–', [
        ['Bilder / Tonblöcke verworfen', sdk ? `${fmt(sdk.videoDropped, 0)} / ${fmt(sdk.audioDropped, 0)}` : '–'],
        ['Warteschlange Bild (max)', sdk ? `${fmt(sdk.videoQueued, 0)} (${fmt(sdk.videoQueuedMax, 0)})` : '–'],
        ['Verbindungen', sdk ? fmt(sdk.connections, 0) : '–']]),
      tile(off && off.jitterMaxUs > 20000 ? 'warn' : off ? 'ok' : '', 'Zeit', off ? fmt(off.jitterUs / 1000, 2) + ' ms' : '–', [
        ['Verzögerung über Minimum (max)', off ? `${fmt(off.jitterMaxUs / 1000, 2)} ms` : '–'],
        ['Empfang − Sendezeit', off ? `${fmt(off.lastUs / 1000, 2)} ms` : 'kein Sendezeitstempel'],
        ['Drift', off && off.driftPpm !== null ? `${fmt(off.driftPpm, 1)} ppm` : '–']]),
      tile(au && au.gaps ? 'warn' : au ? 'ok' : '', 'Ton', au ? `${au.channels} Kanäle` : '–', [
        ['Abtastrate', au ? fmt(au.sampleRate, 0) + ' Hz' : '–'],
        ['Lücken', au ? fmt(au.gaps, 0) : '–'],
        ['Bild/Ton-Versatz', av ? `${fmt(av.lastMs, 1)} ms (${fmt(av.minMs, 1)} … ${fmt(av.maxMs, 1)})` : '–']]),
    ].join('');
    const se = n.series;
    Charts.series(charts.ndiFps, [{ data: se.fps, color: C('--accent'), label: 'Hz', use: 'max' }],
      { window: state.window, unit: 'Hz', yMin: 0, markers: f ? [{ y: f.fps, label: 'Soll', color: C('--ideal') }] : [] });
    Charts.series(charts.ndiInterval, [{ data: se.intervalUs, color: C('--path-r'), label: 'µs', use: 'max' }],
      { window: state.window, unit: 'µs', yMin: 0, markers: n.periodUs ? [{ y: n.periodUs, label: 'Bildperiode', color: C('--ideal') }] : [] });
    Charts.series(charts.ndiOffset, [{ data: se.offsetUs, color: C('--path-p'), label: 'µs', use: 'max' }], { window: state.window, unit: 'µs' });
    Charts.series(charts.ndiNet, [{ data: se.rxMbit, color: C('--accent'), label: 'Empfang', use: 'max' },
                                  { data: se.txMbit, color: C('--path-r'), label: 'Senden', use: 'max' }],
      { window: state.window, unit: 'Mbit/s', yMin: 0 });
    Charts.histogram(charts.ndiHist, iv ? iv.histogram : null, { unit: 'µs', logY: state.logY, color: C('--accent') });
    Charts.histogram(charts.ndiJitter, off ? off.histogram : null, { unit: 'µs', logY: state.logY, color: C('--path-p') });
    const tcOk = !n.timecodeJumps;
    checkRows($('ndiChecks'), [
      { label: 'Bilder kommen im Takt (Abstand höchstens 1,5 Bildperioden)', value: iv ? fmt(iv.late, 0) + ' zu spät' : '–', verdict: iv ? (iv.late ? 'warn' : 'ok') : 'na' },
      { label: 'Bilder nicht gestaut (Abstand mindestens 0,5 Bildperioden)', value: iv ? fmt(iv.burst, 0) + ' gestaut' : '–', verdict: iv ? (iv.burst ? 'warn' : 'ok') : 'na' },
      { label: 'Zeitcode zählt gleichmäßig', value: fmt(n.timecodeJumps, 0) + ' Sprünge', verdict: tcOk ? 'ok' : 'warn' },
      { label: 'Empfänger verwirft keine Bilder und Tonblöcke', value: sdk ? `${fmt(sdk.videoDropped, 0)} / ${fmt(sdk.audioDropped, 0)}` : '–', verdict: sdk ? (sdk.videoDropped || sdk.audioDropped ? 'fail' : 'ok') : 'na' },
      { label: 'Verbindung zur Quelle steht', value: sdk ? fmt(sdk.connections, 0) + ' Verbindung(en)' : '–', verdict: sdk ? (sdk.connections ? 'ok' : 'warn') : 'na' },
      { label: 'Warteschlange des Empfängers klein (höchstens 3 Bilder)', value: sdk ? fmt(sdk.videoQueued, 0) : '–', verdict: sdk ? (sdk.videoQueued > 3 ? 'warn' : 'ok') : 'na' },
      { label: 'Ton ohne Lücken (Zeitcode lückenlos)', value: au ? fmt(au.gaps, 0) + ' Lücken' : 'kein Ton', verdict: au ? (au.gaps ? 'warn' : 'ok') : 'na' },
      { label: 'Format bleibt gleich', value: fmt(n.formatChanges, 0) + ' Wechsel', verdict: n.formatChanges ? 'warn' : 'ok' },
    ]);
    kv($('ndiFormat'), [
      ['Quelle', n.source], ['Adresse', n.url || 'über mDNS gefunden'],
      ['Bildgröße', f ? `${f.width} × ${f.height}` : null], ['Pixelformat (FourCC)', f ? f.fourcc : null],
      ['Bildrate', f ? `${f.rateNumerator}/${f.rateDenominator} = ${fmt(f.fps, 3)} Hz` : null],
      ['Halbbilder', f ? (f.interlaced ? 'ja' : 'nein (progressiv)') : null],
      ['dekodierte Daten', fmt(n.rate.decodedMbit, 0) + ' Mbit/s'],
      ['Schnittstelle Empfang / Senden', n.rate.interfaceRxMbit !== null ? `${fmt(n.rate.interfaceRxMbit, 1)} / ${fmt(n.rate.interfaceTxMbit, 1)} Mbit/s` : null],
    ]);
  }

  // ---------- ST 2022-6 ----------
  function renderHbrmt(s) {
    const h = s.hbrmt;
    if (!h) {
      for (const k of ['hbrmtRate', 'hbrmtDpf']) Charts.noData(charts[k], 'kein ST-2022-6-Flow');
      return;
    }
    const cls = h.verdict ? plainClass[h.verdict] : '';
    const hd = h.header;
    const dpf = h.datagramsPerFrame;
    $('hbrmtTiles').innerHTML = [
      tile(cls, 'SDI über IP · ST 2022-6', h.verdict ? plainVerdict[h.verdict] : '–', [
        ['Format', hd ? hd.frameName : '–'], ['Bildrate / Abtastung', hd ? `${hd.rateName} · ${hd.sampleName}` : '–'],
        ['Ursache', h.cause || '–']]),
      tile(h.lost ? 'failed' : h.packets ? 'ok' : '', 'Pakete', fmt(h.packets, 0), [
        ['verloren / vertauscht', `${fmt(h.lost, 0)} / ${fmt(h.reordered, 0)}`],
        ['Bilder', fmt(h.frames, 0)], ['Datenrate', fmt(h.rate.mbit, 1) + ' Mbit/s'], ['Pakete/s', fmt(h.rate.pps, 0)]]),
      tile(dpf.expected !== null && dpf.last && dpf.last !== dpf.expected ? 'warn' : dpf.last ? 'ok' : '', 'Datagramme je Bild', dpf.last ? fmt(dpf.last, 0) : '–', [
        ['min / max', dpf.last ? `${fmt(dpf.min, 0)} / ${fmt(dpf.max, 0)}` : '–'],
        ['Soll (Abschnitt 6.5)', dpf.expected !== null ? fmt(dpf.expected, 0) : 'unbekanntes Format'],
        ['Abweichungen', fmt(h.datagramErrors, 0)]]),
      tile(h.frCountErrors || h.stepErrors ? 'warn' : h.frames ? 'ok' : '', 'Bildfolge', h.rtpStep.last === null ? '–' : fmt(h.rtpStep.last, 0) + ' Takte', [
        ['RTP-Schritt min / max (27 MHz)', h.rtpStep.last === null ? '–' : `${fmt(h.rtpStep.min, 0)} / ${fmt(h.rtpStep.max, 0)}`],
        ['FRCount-Fehler', fmt(h.frCountErrors, 0)], ['Schrittfehler', fmt(h.stepErrors, 0)], ['Formatwechsel', fmt(h.formatChanges, 0)]]),
    ].join('');
    Charts.series(charts.hbrmtRate, [{ data: h.series.mbit, color: C('--accent'), label: 'Mbit/s', use: 'max' }],
      { window: state.window, unit: 'Mbit/s', yMin: 0 });
    Charts.series(charts.hbrmtDpf, [{ data: h.series.datagramsPerFrame, color: C('--path-p'), label: 'Datagramme', use: 'max' }],
      { window: state.window, yMin: 0, markers: dpf.expected !== null ? [{ y: dpf.expected, label: 'Soll', color: C('--narrow') }] : [] });
    kv($('hbrmtHeader'), hd ? [
      ['Ext (Erweiterung)', `${hd.ext} (${hd.headerBytes} Byte Header)`],
      ['F (Videoformat vorhanden)', hd.f ? 'ja' : 'nein – Norm verlangt 1'],
      ['VSID', `${hd.vsid} · ${hd.vsidName}`], ['FRCount', hd.frCount],
      ['R (Zeitbezug)', `${hd.r} · ${hd.referenceName}`], ['S (Scrambling)', hd.s === 0 ? '0 · aus' : String(hd.s)],
      ['FEC', `${hd.fec} · ${hd.fecName}`], ['CF (Takt Video-Zeitstempel)', `${hd.cf} · ${hd.clockName}`],
      ['MAP', hd.map], ['FRAME', `0x${hd.frame.toString(16).toUpperCase().padStart(2, '0')} · ${hd.frameName}`],
      ['FRATE', `0x${hd.frate.toString(16).toUpperCase().padStart(2, '0')} · ${hd.rateName}`],
      ['SAMPLE', `${hd.sample} · ${hd.sampleName}`],
      ['Video-Zeitstempel', hd.videoTimestamp === null ? '–' : fmt(hd.videoTimestamp, 0)],
      ['Payload-Typ', h.payloadType], ['Strom P', flowText(h.flows.P)], ['Strom R', h.flows.R ? flowText(h.flows.R) : null],
    ] : [['Status', 'noch kein Paket']]);
    const rows = [
      { id: 'rtp', label: 'RTP-Header (V=2, P=0, X=0, CC=0)', value: fmt(h.badRtp, 0) + ' Verstöße', verdict: h.badRtp ? 'fail' : 'ok' },
      { id: 'size', label: 'Nutzlast je Datagramm 1376 Byte', value: fmt(h.badSize, 0) + ' Verstöße', verdict: h.badSize ? 'fail' : 'ok' },
      { id: 'hdr', label: 'Nutzdaten-Header lesbar, F = 1', value: fmt(h.badHeader, 0) + ' Verstöße', verdict: h.badHeader ? 'fail' : 'ok' },
      { id: 'pt', label: 'Payload-Typ 98 oder 99', value: fmt(h.badPayloadType, 0) + ' abweichend', verdict: h.badPayloadType ? 'warn' : 'ok' },
      { id: 'ssrc', label: 'SSRC unverändert', value: fmt(h.ssrcChanges, 0) + ' Wechsel', verdict: h.ssrcChanges ? 'warn' : 'ok' },
      { id: 'vts', label: 'Video-Zeitstempel gegen RTP-Zeitstempel', value: h.videoTimestampOffset ? `${fmt(h.videoTimestampOffset.min, 0)} … ${fmt(h.videoTimestampOffset.max, 0)} Takte` : 'nicht prüfbar (CF ≠ 27 MHz)', verdict: h.videoTimestampOffset ? (h.videoTimestampOffset.min === h.videoTimestampOffset.max ? 'ok' : 'warn') : 'na' },
    ];
    $('hbrmtChecks').innerHTML = rows.map(c => `<tr><td><span class="dot ${s10Dot[c.verdict] || ''}"></span> ${esc(c.label)}</td><td>${esc(c.value)}</td></tr>`).join('');
  }

  // ---------- System ----------
  async function pollSystem() {
    try {
      const res = await fetch('api/system', { cache: 'no-store' });
      if (!res.ok) return;
      state.system = await res.json();
      if (state.tab === 'system') renderSystem();
    } catch (_) { /* Verbindungsfehler meldet die Abfrage des Snapshots */ }
  }

  function kvRows(rows) {
    return rows.filter(r => r[1] !== '' && r[1] !== null && r[1] !== undefined)
      .map(r => `<tr><th>${esc(r[0])}</th><td${r[2] ? ` class="${r[2]}"` : ''}>${esc(String(r[1]))}</td></tr>`).join('');
  }

  function listRows(items, only) {
    const wanted = only ? items.filter(i => only.includes(i.key)) : items;
    return wanted.map(i => [i.key, i.value]);
  }

  function pick(items, key) { const i = items.find(x => x.key === key); return i ? i.value : ''; }

  function renderSystem() {
    const d = state.system;
    if (!d) return;
    if (d.available === false) {
      $('sysHost').innerHTML = '<tr><td class="empty">Systemangaben sind nicht verfügbar.</td></tr>';
      $('sysNics').innerHTML = '';
      return;
    }
    const h = d.host;
    const hp = h.hugepages;
    $('sysInfo').textContent = h.hostname || '';
    $('sysHost').innerHTML = kvRows([
      ['Kernel', h.kernel],
      ['CPU', h.cpuModel ? `${h.cpuModel} (${h.cpuThreads} Threads)` : ''],
      ['CPU-Regler', h.cpuGovernor],
      ['Hugepages', hp.total === null ? '' : `${fmt(hp.total, 0)} × ${fmt(hp.sizeKb / 1024, 0)} MB, frei ${fmt(hp.free, 0)}`],
      ['IOMMU-Gruppen', h.iommuGroups],
      ['Kernel-Parameter', h.cmdline],
      ['Verwaltungsschnittstelle', h.managementInterface],
      ['Laufzeit des Rechners', h.uptimeSec === null ? '' : fmtDuration(h.uptimeSec)],
    ]);
    $('sysNics').innerHTML = d.nics.map(nicCard).join('') ||
      '<div class="card"><p class="empty">Keine Intel-Netzwerkkarte gefunden.</p></div>';
  }

  function nicCard(n) {
    const di = n.driverInfo || [];
    const li = n.linkInfo || [];
    const snapshot = n.snapshotTime ? new Date(n.snapshotTime * 1000).toLocaleString('de-DE') : '';
    const tags = [
      n.role ? `<span class="tag">${esc(n.role)}</span>` : '',
      n.management ? '<span class="tag">Verwaltung</span>' : '',
      n.live ? '<span class="tag video">live</span>' : `<span class="tag audio">${snapshot ? 'Momentaufnahme ' + esc(snapshot) : 'ohne Messwerte'}</span>`,
    ].join(' ');
    const pcie = n.pcie || {};
    const lane = pcie.currentWidth ? `${pcie.currentSpeed} × ${pcie.currentWidth}` +
      ((pcie.maxWidth && pcie.currentWidth !== pcie.maxWidth) || (pcie.maxSpeed && pcie.currentSpeed !== pcie.maxSpeed)
        ? ` (möglich: ${pcie.maxSpeed} × ${pcie.maxWidth})` : '') : '';
    const lanes = pcie.currentWidth && pcie.maxWidth && Number(pcie.currentWidth) < Number(pcie.maxWidth);
    const card = kvRows([
      ['Modell', n.model],
      ['PCI-Adresse', n.pci],
      ['Kennungen (Hersteller:Gerät)', `${n.vendorId}:${n.deviceId}` + (n.subsystemDeviceId ? ` · Subsystem ${n.subsystemVendorId}:${n.subsystemDeviceId}` : '')],
      ['Treiber', n.driver || '(keiner)'],
      ['Treiber-Version', pick(di, 'version')],
      ['Firmware', pick(di, 'firmware-version')],
      ['Schnittstelle', n.interface],
      ['MAC-Adresse', n.mac],
      ['MTU', n.mtu],
      ['PCIe-Anbindung', lane, lanes ? 'bad' : ''],
      ['NUMA-Knoten', n.numaNode === null ? '' : n.numaNode],
      ['IOMMU-Gruppe', n.iommuGroup],
    ]);
    const link = kvRows(listRows(li, ['Link detected', 'Speed', 'Duplex', 'Port', 'Auto-negotiation',
      'Supported FEC modes', 'Advertised FEC modes', 'Supported link modes', 'Advertised link modes']));
    const m = n.module || {};
    const warnings = (m.alarms || []).filter(a => /^on$/i.test(String(a.value).trim()));
    const mod = m.present
      ? `<h4>Modul</h4><table class="kv">${kvRows(listRows(m.identity))}</table>` +
        ((m.dom || []).length ? `<h4>Diagnosewerte${n.live ? '' : ' (zum Zeitpunkt der Momentaufnahme)'}</h4><table class="kv">${kvRows(listRows(m.dom))}</table>`
          : '<p class="note">Das Modul meldet keine Diagnosewerte (z. B. Kupferkabel/DAC).</p>') +
        (warnings.length ? `<p class="note" style="color:var(--failed)">Alarm aktiv: ${warnings.map(w => esc(w.key)).join(', ')}</p>` : '') +
        ((m.alarms || []).length ? `<details><summary>Schwellen und Alarme (${m.alarms.length})</summary><table class="kv">${kvRows(listRows(m.alarms))}</table></details>` : '')
      : `<p class="note">${esc(m.message || 'Keine Moduldaten.')}</p>`;
    const title = m.present && (m.vendor || m.partNumber) ? ` · SFP ${esc([m.vendor, m.partNumber].filter(Boolean).join(' '))}` : '';
    return `<div class="card nic">
      <div class="nic-head"><h3>${esc(n.pci)}${title}</h3>${tags}</div>
      <div class="grid two">
        <div><h4>Karte</h4><table class="kv">${card}</table>${link ? `<h4>Link${n.live ? '' : ' (Stand der Momentaufnahme)'}</h4><table class="kv">${link}</table>` : ''}</div>
        <div>${mod}</div>
      </div></div>`;
  }

  function renderTx() {
    const d = state.tx;
    if (!d) return;
    $('txUnavailable').hidden = d.available !== false ? true : false;
    $('txFormCard').hidden = d.available === false;
    if (d.available === false) { $('txTable').innerHTML = ''; $('txInfo').textContent = ''; return; }
    $('txInfo').textContent = `Port ${d.port}${d.localIp ? ' · ' + d.localIp : ''} · ${d.flows.length} von höchstens ${d.maxFlows}`;
    $('txTable').innerHTML = `<tr><th>Zustand</th><th>Name</th><th>Art</th><th>Format</th><th>Ziel</th><th>PT</th><th>Nutzdaten</th><th></th></tr>` +
      (d.flows.length ? d.flows.map(f => {
        const busy = f.state === 'starting' || f.state === 'stopping';
        const running = f.state === 'sending' || f.state === 'starting';
        const rate = f.kind === 'video'
          ? fmt(txVideoGbit(f.video.width, f.video.height, parseFloat(f.video.rate), f.video.interlaced, f.video.sampling, f.video.depth) * 1000, 0) + ' Mbit/s'
          : f.kind === 'jxs' ? `1:${fmt(2 * f.jxs.depth * f.jxs.bppDenominator / f.jxs.bppNumerator, 1)} · ` + fmt(f.jxs.width * (f.jxs.interlaced ? f.jxs.height / 2 : f.jxs.height) * f.jxs.bppNumerator / f.jxs.bppDenominator * parseFloat(f.jxs.rate) / 1e6, 0) + ' Mbit/s'
          : f.kind === 'ndi' ? 'ca. 100–250 Mbit/s'
          : f.kind === 'anc' ? '< 1 Mbit/s'
          : f.kind === 'hbrmt' ? '270 Mbit/s'
          : fmt(f.audio.sampleRate * f.audio.channels * f.audio.bitDepth / 1e6, 2) + ' Mbit/s';
        return `<tr><td><span class="txstate ${f.state}">${txStateLabel[f.state] || f.state}</span>${f.state === 'starting' ? '<span class="sub">wartet ggf. auf PTP</span>' : ''}</td>
          <td>${esc(f.label)}</td><td><span class="tag ${f.kind}">${kindLabel[f.kind]}</span></td><td class="mono">${esc(f.format)}</td>
          <td class="mono">${f.kind === 'ndi' ? esc(f.ndi.source) : `${esc(f.ip)}:${f.udpPort}`}</td><td class="num">${f.kind === 'ndi' ? '–' : f.payloadType}</td><td class="num">${rate}</td>
          <td class="actions">
            ${running ? `<button class="btn small" data-tx="stop" data-id="${esc(f.id)}" ${f.state === 'stopping' ? 'disabled' : ''}>Stoppen</button>`
                      : `<button class="btn small primary" data-tx="start" data-id="${esc(f.id)}" ${busy ? 'disabled' : ''}>Starten</button>`}
            <button class="btn small" data-tx="edit" data-id="${esc(f.id)}" ${f.state === 'stopped' || f.state === 'error' ? '' : 'disabled title="Nur im gestoppten Zustand"'}>Ändern</button>
            ${f.kind === 'ndi' ? '' : `<button class="btn small" data-tx="sdp" data-id="${esc(f.id)}" title="SDP-Beschreibung anzeigen">SDP</button>`}
            <button class="btn small" data-tx="monitor" data-id="${esc(f.id)}" title="Den Strom über den Empfangsport überwachen">Überwachen</button>
            <button class="btn small danger" data-tx="remove" data-id="${esc(f.id)}" ${busy ? 'disabled' : ''}>Löschen</button></td></tr>
          ${f.message ? `<tr><td></td><td colspan="7" class="wrap">${esc(f.message)}</td></tr>` : ''}`;
      }).join('') : '<tr><td colspan="8" class="empty">Noch kein Testsender – unten einen anlegen.</td></tr>');
    if (state.txEditing === null && !$('txForm').elements.address.dataset.touched) {
      $('txForm').elements.address.value = nextTxAddress($('txForm').elements.kind.value);
    }
  }

  $('txTable').addEventListener('click', async (e) => {
    const btn = e.target.closest('button[data-tx]');
    if (!btn || btn.disabled) return;
    const id = btn.dataset.id;
    txMessage('');
    switch (btn.dataset.tx) {
      case 'start': await txRequest('POST', `api/tx/${id}/start`); break;
      case 'stop': await txRequest('POST', `api/tx/${id}/stop`); break;
      case 'remove':
        if (state.txEditing === id) txResetForm();
        await txRequest('DELETE', `api/tx/${id}`);
        break;
      case 'edit': txEdit(id); break;
      case 'sdp': {
        try {
          const res = await fetch(`api/tx/${encodeURIComponent(id)}/sdp`, { cache: 'no-store' });
          if (!res.ok) { txMessage((await res.json()).error || `Fehler ${res.status}`, true); break; }
          const f = (state.tx.flows || []).find(x => x.id === id);
          $('txSdpName').textContent = f ? `${f.label} · ${f.ip}:${f.udpPort}` : id;
          $('txSdpText').value = (await res.text()).replace(/\r\n/g, '\n');
          $('txSdpCard').dataset.id = id;
          $('txSdpCard').hidden = false;
          $('txSdpCard').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
        } catch (err) { txMessage('Fehler: ' + err.message, true); }
        break;
      }
      case 'monitor': {
        const f = (state.tx.flows || []).find(x => x.id === id);
        if (!f) break;
        $('addFlowMsg').hidden = true;
        if (await postFlow({ kind: f.kind, spec: txSpec(f) })) showTab('overview');
        else txMessage(($('addFlowMsg').textContent || 'Flow lässt sich nicht überwachen.'), true);
        break;
      }
    }
  });

  $('txSdpClose').addEventListener('click', () => { $('txSdpCard').hidden = true; });
  $('txSdpCopy').addEventListener('click', async () => {
    const text = $('txSdpText');
    try { await navigator.clipboard.writeText(text.value); txMessage('SDP in die Zwischenablage kopiert.'); }
    catch (_) { text.select(); document.execCommand('copy'); txMessage('SDP kopiert.'); }
  });
  $('txSdpDownload').addEventListener('click', () => {
    const blob = new Blob([$('txSdpText').value.replace(/\n/g, '\r\n')], { type: 'application/sdp' });
    const link = document.createElement('a');
    link.href = URL.createObjectURL(blob);
    link.download = `${$('txSdpCard').dataset.id || 'testsender'}.sdp`;
    link.click();
    URL.revokeObjectURL(link.href);
  });

  async function txSubmit(start) {
    const body = txFormSpec();
    let r;
    if (state.txEditing) {
      r = await txRequest('PUT', `api/tx/${state.txEditing}`, { spec: body.spec });
      if (r) { txMessage('Einstellungen übernommen.'); txResetForm(); }
    } else {
      r = await txRequest('POST', 'api/tx', { ...body, start });
      if (r) {
        txMessage(start ? `${r.id} wird gestartet.` : `${r.id} angelegt.`);
        const address = $('txForm').elements.address;
        delete address.dataset.touched;
        txResetForm();
      }
    }
  }
  $('txForm').addEventListener('submit', (e) => { e.preventDefault(); txSubmit(true); });
  $('txSave').addEventListener('click', () => txSubmit(false));
  $('txCancel').addEventListener('click', () => { txResetForm(); txMessage(''); });
  $('txForm').addEventListener('input', (e) => {
    if (e.target.name === 'address') e.target.dataset.touched = '1';
    updateTxForm();
  });
  $('txForm').elements.kind.addEventListener('change', (e) => {
    const f = $('txForm').elements;
    delete f.address.dataset.touched;
    f.address.value = nextTxAddress(e.target.value);
    f.pt.value = { video: 96, audio: 97, anc: 100, hbrmt: 98, jxs: 112 }[e.target.value] || 96;
    updateTxForm();
  });
  updateTxForm();

  async function postFlow(body) {
    const msg = $('addFlowMsg');
    try {
      const res = await fetch('api/flows', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
      const r = await res.json();
      msg.hidden = false;
      msg.className = 'msg' + (res.ok ? '' : ' error');
      const parts = [];
      if (r.ids && r.ids.length) parts.push(`Überwacht: ${r.ids.join(', ')}`);
      if (r.errors && r.errors.length) parts.push(...r.errors);
      if (r.error) parts.push(r.error);
      msg.textContent = parts.join('\n');
      if (r.ids && r.ids.length) selectFlow(r.ids[0]);
      pollFlows();
      return res.ok;
    } catch (err) {
      msg.hidden = false;
      msg.className = 'msg error';
      msg.textContent = 'Fehler: ' + err.message;
      return false;
    }
  }

  function openForm(prefill) {
    const form = $('addFlowForm');
    $('addFlowCard').hidden = false;
    $('addFlowMsg').hidden = true;
    if (prefill) {
      for (const [k, v] of Object.entries(prefill)) if (form.elements[k] && v !== undefined && v !== null) form.elements[k].value = v;
    }
    updateFormKind();
    $('addFlowCard').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  }

  function updateFormKind() {
    const form = $('addFlowForm');
    const kind = form.elements.kind.value;
    form.querySelectorAll('[data-kind]').forEach(el => { el.hidden = !el.dataset.kind.split(' ').includes(kind); });
    form.elements.address.required = kind !== 'ndi'; // ausgeblendete Pflichtfelder blockieren das Absenden
  }

  $('addFlowBtn').addEventListener('click', () => openForm());
  $('addFlowClose').addEventListener('click', () => { $('addFlowCard').hidden = true; });
  $('addFlowForm').elements.kind.addEventListener('change', (e) => {
    $('addFlowForm').elements.pt.value = { video: 96, audio: 97, anc: 100, hbrmt: 98, jxs: 112 }[e.target.value] || 96;
    updateFormKind();
  });
  $('addFlowForm').addEventListener('submit', (e) => {
    e.preventDefault();
    const f = e.target.elements;
    const kind = f.kind.value;
    if (kind === 'ndi') {
      const ndiSpec = [f.ndiSource.value.trim()];
      if (!ndiSpec[0]) return;
      if (f.ndiUrl.value.trim()) ndiSpec.push('url=' + f.ndiUrl.value.trim());
      if (f.name.value.trim()) ndiSpec.push('name=' + f.name.value.trim().replace(/,/g, ' '));
      postFlow({ kind, spec: ndiSpec.join(',') });
      return;
    }
    const spec = [f.address.value.trim()];
    if (f.red.value.trim()) spec.push('red=' + f.red.value.trim());
    if (f.source.value.trim()) spec.push('source=' + f.source.value.trim());
    if (f.redSource.value.trim()) spec.push('red-source=' + f.redSource.value.trim());
    if (kind === 'video' || kind === 'anc' || kind === 'jxs') spec.push('format=' + f.videoFormat.value.trim());
    if (kind === 'video') spec.push('sampling=' + f.sampling.value, 'depth=' + f.depth.value, 'packing=' + f.packing.value);
    if (kind === 'video' || kind === 'jxs') {
      if (f.colorimetry.value) spec.push('colorimetry=' + f.colorimetry.value);
      if (f.tcs.value) spec.push('tcs=' + f.tcs.value);
      if (f.range.value) spec.push('range=' + f.range.value);
    }
    if (kind === 'audio') { spec.push('format=' + f.audioFormat.value.trim()); spec.push('ptime=' + f.ptime.value); }
    if (f.pt.value) spec.push('pt=' + f.pt.value);
    if (f.name.value.trim()) spec.push('name=' + f.name.value.trim().replace(/,/g, ' '));
    postFlow({ kind, spec: spec.join(',') });
  });
  $('sdpSubmit').addEventListener('click', () => {
    const sdp = $('sdpText').value.trim();
    if (sdp) postFlow({ sdp });
  });

  // Aktionen in den Tabellen
  document.querySelector('[data-view="flows"]').addEventListener('click', async (e) => {
    const btn = e.target.closest('button[data-action]');
    if (!btn || btn.disabled) return;
    const action = btn.dataset.action;
    if (action === 'select') {
      selectFlow(btn.dataset.id);
      showTab('overview');
    } else if (action === 'remove') {
      if (!confirm('Flow ' + btn.dataset.id + ' nicht mehr überwachen?')) return;
      await fetch('api/flows/' + encodeURIComponent(btn.dataset.id), { method: 'DELETE' });
      if (state.flowId === btn.dataset.id) state.flowId = '';
      pollFlows();
      poll(true);
    } else if (action === 'monitor') {
      const f = state.flowsData.discovered[+btn.dataset.index];
      if (!f) return;
      const prefill = { kind: f.kind, address: `${f.dstIp}:${f.dstPort}`, source: f.multicast ? f.srcIp : '',
                        name: `${kindLabel[f.kind] || 'Flow'} ${f.dstIp}`, pt: f.payloadType, red: '', redSource: '' };
      if ((f.kind === 'video' || f.kind === 'jxs') && f.format) {
        const m = /\d+x\d+[pi][\d.]+/.exec(f.format);
        if (m) prefill.videoFormat = m[0];
      }
      if (f.kind === 'video' && f.pixelCandidates && f.pixelCandidates.length) {
        prefill.sampling = f.pixelCandidates[0].sampling;
        prefill.depth = String(f.pixelCandidates[0].depth);
      }
      if (f.kind === "video" && f.packing) prefill.packing = f.packing;
      if (f.kind === 'audio' && f.format) {
        const [enc, pt] = f.format.split(' ');
        prefill.audioFormat = enc;
        prefill.ptime = { '125us': '0.125', '250us': '0.25', '333us': '0.333', '1ms': '1', '4ms': '4' }[pt] || '1';
      }
      openForm(prefill);
    } else if (action === 'ndi') {
      const x = ((state.flowsData.ndi || {}).sources || [])[+btn.dataset.index];
      if (!x) return;
      postFlow({ kind: 'ndi', spec: [x.name.replace(/,/g, ' '), x.url ? 'url=' + x.url : null].filter(Boolean).join(',') });
    } else if (action === 'sap') {
      postFlow({ sap: btn.dataset.key });
    }
  });

  // ---------- Vorschau ----------
  const preview = {
    timer: null, audioTimer: null, flowKey: '', ctx: null, gain: null, listening: false,
    nextTime: 0, from: 0, holds: [], holdUntil: [], lastSeq: 0, videoRun: 0, shown: [], bytes: [],
  };

  function renderPreviewCards(s) {
    const kind = s.flow ? s.flow.kind : null;
    $('videoPreviewCard').hidden = kind !== 'video' && kind !== 'jxs' && kind !== 'ndi';
    if (kind === 'video' && s.video && s.video.pixelFormat && !s.video.pixelFormat.previewSupported) {
      $('previewOverlay').textContent = `Vorschau nur für YCbCr-4:2:2 10 Bit (Flow: ${s.video.pixelFormat.name})`;
    } else if (kind === 'ndi' && s.ndi && !s.ndi.previewSupported) {
      $('previewOverlay').textContent = 'Vorschau für NDI braucht ein Programm mit NDI SDK';
    } else if (kind === 'jxs' && s.jxs && !s.jxs.previewSupported) {
      $('previewOverlay').textContent = 'Vorschau für JPEG XS braucht ein Programm, das mit SVT-JPEG-XS gebaut wurde (scripts/install-svt-jpegxs.sh)';
    }
    $('audioPreviewCard').hidden = kind !== 'audio' && kind !== 'ndi';
    $('noPreview').hidden = !!kind;
    const key = `${state.tab}|${state.flowId}|${kind}`;
    if (key !== preview.flowKey) {
      preview.flowKey = key;
      restartPreview(kind, s);
    }
  }

  function restartPreview(kind, s) {
    clearInterval(preview.audioTimer);
    preview.audioTimer = null;
    preview.videoRun++; // laufende Bildschleife beendet sich
    stopListening();
    preview.from = 0;
    preview.lastSeq = 0;
    if (state.tab !== 'preview') return;
    if (kind === 'video' || kind === 'jxs' || kind === 'ndi') {
      const info = kind === 'jxs' ? 'JPEG XS ' + (s.jxs.flowFormat || '') : kind === 'ndi' ? 'NDI ' + s.ndi.source : s.video.format;
      $('videoPreviewInfo').textContent = `${s.flow.label} · ${info}`;
      preview.shown = [];
      preview.bytes = [];
      videoLoop(preview.videoRun);
    }
    if (kind === 'ndi') {
      const a = s.ndi.audio;
      const channels = a ? a.channels : 2;
      $('audioPreviewInfo').textContent = `${s.flow.label} · NDI ${a ? a.sampleRate + ' Hz, ' : ''}${channels} Kanäle`;
      buildMeters(`NDI/${a ? a.sampleRate : 48000}/${channels} `);
      fetchAudio();
      preview.audioTimer = setInterval(fetchAudio, 150);
    } else if (kind === 'audio') {
      $('audioPreviewInfo').textContent = `${s.flow.label} · ${s.audio.format}`;
      buildMeters(s.audio.format);
      fetchAudio();
      preview.audioTimer = setInterval(fetchAudio, 150);
    }
  }

  // Die Ansicht verlassen beendet die Vorschau (das Messgerät hört 3 s nach der letzten Abfrage auf).
  function leavePreview() {
    preview.flowKey = '';
    restartPreview(null);
  }

  for (const id of ['previewFps', 'previewWidth', 'previewQuality']) {
    $(id).addEventListener('change', () => { preview.shown = []; preview.bytes = []; });
  }
  $('previewFullscreen').addEventListener('click', () => {
    const el = $('previewFrame');
    if (document.fullscreenElement) document.exitFullscreen(); else if (el.requestFullscreen) el.requestFullscreen();
  });

  // Bildschleife mit Gegendruck: das nächste Bild wird erst abgerufen, wenn das vorige gezeichnet ist.
  async function videoLoop(run) {
    // Das Messgerät antwortet erst mit einem neueren Bild (Long Polling) und gibt so den Takt vor.
    while (run === preview.videoRun) {
      const ok = await fetchFrame();
      if (!ok) await new Promise(r => setTimeout(r, 200));
    }
  }

  async function fetchFrame() {
    const id = state.flowId;
    const overlay = $('previewOverlay');
    try {
      const q = `flow=${encodeURIComponent(id)}&width=${$('previewWidth').value}&fps=${$('previewFps').value}` +
                `&quality=${$('previewQuality').value}&after=${preview.lastSeq}`;
      const res = await fetch(`api/preview/video?${q}`, { cache: 'no-store' });
      if (id !== state.flowId) return true;
      if (res.status === 204) { overlay.textContent = 'warte auf erstes Bild …'; return false; }
      if (!res.ok) { overlay.textContent = 'keine Vorschau'; return false; }
      const w = +res.headers.get('X-Preview-Width');
      const h = +res.headers.get('X-Preview-Height');
      const seq = +res.headers.get('X-Preview-Sequence');
      const age = +res.headers.get('X-Preview-Age-Ms');
      const blob = await res.blob();
      if (seq === preview.lastSeq) { // in 250 ms kein neues Bild
        overlay.className = 'preview-overlay' + (age > 1500 ? ' stale' : '');
        return true;
      }
      const bitmap = await createImageBitmap(blob);
      const canvas = $('previewCanvas');
      const dpr = window.devicePixelRatio || 1;
      const cw = Math.round(canvas.clientWidth * dpr), ch = Math.round(canvas.clientHeight * dpr);
      if (canvas.width !== cw || canvas.height !== ch) { canvas.width = cw; canvas.height = ch; }
      const c = canvas.getContext('2d');
      c.fillStyle = '#000';
      c.fillRect(0, 0, canvas.width, canvas.height);
      const scale = Math.min(canvas.width / w, canvas.height / h);
      const dw = w * scale, dh = h * scale;
      c.imageSmoothingEnabled = true;
      c.drawImage(bitmap, (canvas.width - dw) / 2, (canvas.height - dh) / 2, dw, dh);
      bitmap.close();
      preview.lastSeq = seq;
      // gemessene Bildrate und Datenrate über die letzten 2 s
      const now = performance.now();
      preview.shown.push(now);
      preview.bytes.push(blob.size);
      while (preview.shown.length > 1 && now - preview.shown[0] > 2000) { preview.shown.shift(); preview.bytes.shift(); }
      const span = (now - preview.shown[0]) / 1000;
      const fps = span > 0 ? (preview.shown.length - 1) / span : 0;
      const kb = preview.bytes.reduce((a, b) => a + b, 0) / preview.bytes.length / 1024;
      const stale = age > 1500;
      overlay.className = 'preview-overlay' + (stale ? ' stale' : '');
      overlay.textContent = `${state.snap && state.snap.flow ? state.snap.flow.label : ''} · ${w}×${h} · ${fmt(fps, 1)} Bilder/s · ` +
        `${fmt(kb, 0)} kB/Bild · ${fmt(kb * 8 * fps / 1024, 1)} Mbit/s · Alter ${fmt(age, 0)} ms${stale ? ' · kein neues Bild' : ''}`;
      return true;
    } catch (_) { return false; /* nächster Versuch */ }
  }

  const dbToPct = (db) => Math.max(0, Math.min(100, (db + 60) / 60 * 100));

  function buildMeters(format) {
    const channels = +((format.match(/\/(\d+) /) || [])[1] || 2);
    const sel = $('pairSelect');
    const pairs = Math.ceil(channels / 2);
    const keep = sel.value;
    sel.innerHTML = Array.from({ length: pairs }, (_, i) =>
      `<option value="${i}">${channels === 1 ? '1' : `${i * 2 + 1}/${Math.min(i * 2 + 2, channels)}`}</option>`).join('');
    if (keep && +keep < pairs) sel.value = keep;
    preview.holds = new Array(channels).fill(-120);
    preview.holdUntil = new Array(channels).fill(0);
    const scale = [0, -9, -18, -30, -40, -60].map(db =>
      `<span style="bottom:${dbToPct(db)}%">${db === 0 ? '0' : '−' + Math.abs(db)}</span>`).join('');
    $('meters').innerHTML = `<div class="meter scale"><span class="val">dBFS</span><div class="scalebar">${scale}</div><span class="ch">&nbsp;</span></div>` +
      Array.from({ length: channels }, (_, i) =>
      `<div class="meter" data-ch="${i}"><span class="val">–</span><div class="barwrap"><div class="bar"></div>` +
      `<div class="fill-wrap"><div class="fill" style="height:0%"></div><div class="hold" style="bottom:0%"></div></div></div>` +
      `<span class="ch">${i + 1}</span></div>`).join('');
    markSelectedPair();
  }

  function markSelectedPair() {
    const pair = +$('pairSelect').value;
    document.querySelectorAll('#meters .meter[data-ch]').forEach(m => {
      const ch = +m.dataset.ch;
      m.classList.toggle('selected', ch === pair * 2 || ch === pair * 2 + 1);
    });
  }

  function updateMeters(peaks) {
    const now = performance.now();
    document.querySelectorAll('#meters .meter[data-ch]').forEach(m => {
      const ch = +m.dataset.ch;
      const db = peaks[ch] ?? -120;
      if (db >= preview.holds[ch] || now > preview.holdUntil[ch]) {
        preview.holds[ch] = db;
        preview.holdUntil[ch] = now + 2000;
      }
      m.querySelector('.fill').style.height = dbToPct(db) + '%';
      m.querySelector('.hold').style.bottom = dbToPct(preview.holds[ch]) + '%';
      m.querySelector('.val').textContent = preview.holds[ch] <= -100 ? '−∞' : fmt(preview.holds[ch], 1);
    });
  }

  async function fetchAudio() {
    const id = state.flowId;
    const pair = +$('pairSelect').value || 0;
    try {
      const res = await fetch(`api/preview/audio?flow=${encodeURIComponent(id)}&from=${preview.from}&pair=${pair}`, { cache: 'no-store' });
      if (id !== state.flowId || !res.ok) return;
      const start = +res.headers.get('X-Audio-Start');
      const frames = +res.headers.get('X-Audio-Frames');
      const rate = +res.headers.get('X-Audio-Rate');
      const peaks = (res.headers.get('X-Audio-Peaks') || '').split(',').map(Number);
      const data = new Int16Array(await res.arrayBuffer());
      updateMeters(peaks);
      if (frames > 0) preview.from = start + frames;
      if (preview.listening && frames > 0) playChunk(data, frames, rate);
    } catch (_) { /* nächster Versuch */ }
  }

  function playChunk(data, frames, rate) {
    const ctx = preview.ctx;
    const buffer = ctx.createBuffer(2, frames, rate);
    const l = buffer.getChannelData(0), r = buffer.getChannelData(1);
    for (let i = 0; i < frames; i++) { l[i] = data[i * 2] / 32768; r[i] = data[i * 2 + 1] / 32768; }
    const src = ctx.createBufferSource();
    src.buffer = buffer;
    src.connect(preview.gain);
    // Abspielzeitpunkt fortschreiben; bei Lücken oder Rückstand neu mit 0,3 s Vorlauf beginnen.
    if (preview.nextTime < ctx.currentTime + 0.05 || preview.nextTime > ctx.currentTime + 1.0) {
      preview.nextTime = ctx.currentTime + 0.3;
    }
    src.start(preview.nextTime);
    preview.nextTime += frames / rate;
  }

  function startListening() {
    if (!preview.ctx) {
      preview.ctx = new (window.AudioContext || window.webkitAudioContext)();
      preview.gain = preview.ctx.createGain();
      preview.gain.connect(preview.ctx.destination);
    }
    preview.ctx.resume();
    preview.gain.gain.value = +$('volume').value;
    preview.listening = true;
    preview.nextTime = 0;
    preview.from = 0; // mit aktuellem Ton beginnen
    $('listenBtn').textContent = 'Stumm';
    $('listenBtn').classList.add('on');
  }

  function stopListening() {
    preview.listening = false;
    if (preview.ctx) preview.ctx.suspend();
    $('listenBtn').textContent = 'Anhören';
    $('listenBtn').classList.remove('on');
  }

  $('listenBtn').addEventListener('click', () => { if (preview.listening) stopListening(); else startListening(); });
  $('volume').addEventListener('input', (e) => { if (preview.gain) preview.gain.gain.value = +e.target.value; });
  $('pairSelect').addEventListener('change', () => { markSelectedPair(); preview.from = 0; preview.nextTime = 0; });

  // ---------- Waveform und Vektorskop (ADR 0013) ----------
  // Das Messgerät wertet Bilder nur auf Anforderung aus; die Schleife fragt mit Gegendruck ab (Long Polling wie
  // die Vorschau) und zeichnet die Intensitätsbilder mit Raster und Zielmarken im Browser.
  const scope = { run: 0, key: '', seq: 0, info: null, wave: null, waveView: 'luma', vector: null, shown: [], size: '',
                  thumbRun: 0, thumbKey: '', thumbSeq: 0, thumb: null, thumbRect: null };
  const scopeWaveText = {
    luma: ['Luma-Waveform', 'Y′ in % (links) und mV (rechts, 700 mV = 100 %); gestrichelt: Grenzen EBU R 103 v3 (−5 % / 105 %)'],
    ycbcrParade: ['Y′CbCr-Parade', 'Y′, Cb und Cr nebeneinander; Y′ in %, Cb/Cr mit Mittellinie 0 und Rand ±0,5; gestrichelt: EBU R 103 v3 für Y′ (−5 % / 105 %)'],
    rgbParade: ['RGB-Parade', 'R′, G′ und B′ nebeneinander in %; gestrichelt: Gamutgrenzen EBU R 103 (−5 % / 105 %)'],
    rgbOverlay: ['RGB-Overlay', 'R′, G′ und B′ übereinander (gleiche Pegel erscheinen weiß); gestrichelt: Gamutgrenzen EBU R 103 (−5 % / 105 %)'],
  };
  const kScopeLevels = 1024;   // Pegelstufen der Waveform (10-Bit-Codes, 0 % = 64, 100 % = 940)
  const kScopeVector = 512;    // Kantenlänge des Vektorbilds
  const kChromaSpan = 448;     // Cb/Cr ±0,5 entspricht ±448 Codes, im Vektorbild bei ×1 ±224 Punkte
  const scopeMatrix = { BT601: [0.299, 0.114], BT709: [0.2126, 0.0722], BT2020: [0.2627, 0.0593], BT2100: [0.2627, 0.0593] };

  function scopeSupported(s) {
    if (!s.flow) return false;
    if (s.flow.kind === 'video') return !!(s.video && s.video.scopeSupported);
    if (s.flow.kind === 'ndi') return !!(s.ndi && s.ndi.scopeSupported);
    return false;
  }

  function scopeUnsupportedText(s) {
    if (s.flow && s.flow.kind === 'video' && s.video && s.video.pixelFormat && !s.video.pixelFormat.previewSupported) {
      return `Für diesen Flow liefert die Quelle keine Messbilder (Flow: ${s.video.pixelFormat.name}); ` +
             'Anbindung an MTL und weitere Pixelformate folgen (ADR 0013)';
    }
    return 'Für diesen Flow liefert die Quelle noch keine Messbilder; Anbindung an MTL folgt (ADR 0013)';
  }

  function renderLevelCheck(s) {
    const l = s.flow ? s.flow.levelCheck : null;
    if (!l || !l.supported) {
      $('levelCheckInfo').textContent = 'für diesen Flow nicht verfügbar';
      kv($('levelCheck'), []);
      return;
    }
    if (!l.enabled) {
      $('levelCheckInfo').textContent = 'aus (--level-check off)';
      kv($('levelCheck'), []);
      return;
    }
    const lim = l.limits;
    $('levelCheckInfo').textContent = `Fehler ab ${fmt(lim.areaPct, 1)} % der Bildfläche für ${fmt(lim.minDurationSec, 1)} s, ` +
      `Sperrwerte ab einem Bildpunkt; ${lim.fps ? 'höchstens ' + fmt(lim.fps, 1) + ' Bilder/s' : 'jedes Bild'}, ${lim.threads} Threads`;
    const t = l.total;
    const ago = (k) => k.lastViolationAgoSec === null ? 'nie' : `vor ${fmtDuration(k.lastViolationAgoSec)}`;
    const state = (k) => k.active ? 'Fehler' : 'in Ordnung';
    const checked = t.checkedFrames + t.skippedFrames;
    kv($('levelCheck'), [
      ['Urteil', l.verdict === 'failed' ? 'nicht eingehalten' : l.verdict === 'passed' ? 'eingehalten' : '–', l.verdict === 'failed' ? 'bad' : ''],
      ['Gamut R′G′B′', `${state(l.gamut)} · ${fmt(l.gamut.violatingFrames, 0)} Bilder über der Grenze, zuletzt ${ago(l.gamut)}`, l.gamut.active ? 'bad' : ''],
      ['Y′', `${state(l.luma)} · ${fmt(l.luma.violatingFrames, 0)} Bilder über der Grenze, zuletzt ${ago(l.luma)}`, l.luma.active ? 'bad' : ''],
      ['Sperrwerte', `${state(l.reserved)} · ${fmt(l.reserved.violatingFrames, 0)} Bilder, zuletzt ${ago(l.reserved)}`, l.reserved.active ? 'bad' : ''],
      ['Größte Fläche Gamut / Y′', `${fmt(t.maxGamutAreaPct, 2)} % / ${fmt(t.maxLumaAreaPct, 2)} %`],
      ['Geprüft', `${fmt(l.checkedFps, 1)} Bilder/s · ${fmt(t.checkedFrames, 0)} Bilder`],
      ['Ausgelassen (Threads belegt)', `${fmt(t.skippedFrames, 0)}${checked ? ` (${fmt(100 * t.skippedFrames / checked, 1)} %)` : ''}`,
       t.skippedFrames > t.checkedFrames ? 'warn' : ''],
    ]);
  }

  function renderScope(s) {
    renderLevelCheck(s);
    const supported = scopeSupported(s);
    const kind = s.flow ? s.flow.kind : '';
    $('scopeSource').textContent = !s.flow ? '' : kind === 'ndi'
      ? `${s.flow.label} · NDI ${s.ndi.source} · Farbangaben nach Bildgröße (NDI SDK), Wertebereich angenommen`
      : `${s.flow.label} · ${s.video ? s.video.format : ''}`;
    if (scope.info && supported) {
      $('scopeSource').textContent += ` · Messbild ${scope.info.frameWidth}×${scope.info.frameHeight}, ${scope.info.matrix} ${scope.info.range}`;
    }
    const [title, hint] = scopeWaveText[state.seg.scopeWave] || scopeWaveText.luma;
    $('scopeWaveTitle').textContent = title;
    $('scopeWaveHint').textContent = hint;
    renderScopeLine();
    const thumbKey = `${state.flowId}|${scopePreviewSupported(s)}`;
    if (thumbKey !== scope.thumbKey) {
      scope.thumbKey = thumbKey;
      scope.thumbRun++;
      scope.thumbSeq = 0;
      if (scope.thumb) { scope.thumb.close(); scope.thumb = null; }
      $('scopeThumbOverlay').hidden = scopePreviewSupported(s);
      $('scopeThumbOverlay').textContent = 'keine Vorschau für diesen Flow; Zeile über Zahl oder Schieber wählen';
      if (scopePreviewSupported(s)) thumbLoop(scope.thumbRun);
      drawThumb();
    }
    const key = `${state.flowId}|${supported}|${state.seg.scopeGain}|${$('scopeFps').value}|${state.seg.scopeWave}|${scopeLine()}`;
    if (key !== scope.key) {
      scope.key = key;
      scope.run++; // laufende Schleife beendet sich
      scope.shown = [];
      if (!supported) {
        scope.seq = 0;
        scope.info = scope.wave = scope.vector = null;
        $('scopeOverlay').textContent = scopeUnsupportedText(s);
        $('scopeOverlay').hidden = false;
      }
      if (supported) scopeLoop(scope.run);
      drawScope();
      renderScopeTables();
      return;
    }
    const size = `${$('scopeWave').clientWidth}x${$('scopeVector').clientWidth}x${$('scopeThumb').clientWidth}x${window.devicePixelRatio || 1}`;
    if (size !== scope.size) drawScope();
  }

  function leaveScope() {
    scope.key = '';
    scope.thumbKey = '';
    scope.run++;
    scope.thumbRun++;
  }

  $('scopeFps').addEventListener('change', () => render());

  function scopePreviewSupported(s) {
    if (!s.flow) return false;
    if (s.flow.kind === 'video') return !!(s.video && s.video.pixelFormat && s.video.pixelFormat.previewSupported);
    if (s.flow.kind === 'ndi') return !!(s.ndi && s.ndi.previewSupported);
    return false;
  }

  // ---- Zeilenwahl: in der Oberfläche ab 1 gezählt, im Endpunkt ab 0 (-1 = alle Zeilen) ----
  function scopeLines() { return scope.info ? scope.info.frameHeight : 1080; }
  function scopeInterlaced() {
    const s = state.snap;
    return !!(s && s.flow && s.flow.kind === 'video' && s.video && /\d+i\d/.test(s.video.format));
  }

  function scopeLine() {
    if (state.seg.scopeLineMode !== 'one') return -1;
    return Math.min(Math.max(1, Math.round(+$('scopeLine').value) || 1), scopeLines()) - 1;
  }

  function renderScopeLine() {
    const lines = scopeLines();
    for (const id of ['scopeLine', 'scopeLineRange']) $(id).max = lines;
    const one = state.seg.scopeLineMode === 'one';
    const shown = scope.info && scope.info.line >= 0 ? scope.info.line + 1 : null;
    const field = scopeInterlaced() ? ' des Halbbilds' : '';
    $('scopeLineInfo').textContent = !one ? `alle ${fmt(lines, 0)} Zeilen${field}`
      : `Zeile ${fmt(scopeLine() + 1, 0)} von ${fmt(lines, 0)}${field}` + (shown !== null && shown !== scopeLine() + 1 ? ' (wird übernommen …)' : '');
  }

  function setScopeLine(n) {
    const v = Math.min(Math.max(1, Math.round(n) || 1), scopeLines());
    $('scopeLine').value = v;
    $('scopeLineRange').value = v;
    state.seg.scopeLineMode = 'one';
    document.querySelectorAll('[data-seg="scopeLineMode"] button').forEach(b => b.classList.toggle('active', b.dataset.v === 'one'));
    render();
    drawThumb();
  }

  $('scopeLine').addEventListener('change', (e) => setScopeLine(+e.target.value));
  $('scopeLineRange').addEventListener('input', (e) => setScopeLine(+e.target.value));
  $('scopeThumb').addEventListener('click', (e) => {
    const r = scope.thumbRect;
    if (!r) return;
    const box = e.currentTarget.getBoundingClientRect();
    const y = (e.clientY - box.top - r.y) / r.h;
    if (y < 0 || y >= 1) return;
    setScopeLine(Math.floor(y * scopeLines()) + 1);
  });
  document.querySelector('[data-seg="scopeLineMode"]').addEventListener('click', () => drawThumb());

  // Vorschaubild für die Zeilenwahl: klein, ein Bild je Sekunde (gleicher Endpunkt wie die Vorschau).
  async function thumbLoop(run) {
    while (run === scope.thumbRun) {
      const ok = await fetchThumb(run);
      if (!ok && run === scope.thumbRun) await new Promise(r => setTimeout(r, 500));
    }
  }

  async function fetchThumb(run) {
    try {
      const q = `flow=${encodeURIComponent(state.flowId)}&width=480&fps=1&quality=70&after=${scope.thumbSeq}`;
      const res = await fetch(`api/preview/video?${q}`, { cache: 'no-store' });
      if (run !== scope.thumbRun) return true;
      if (!res.ok || res.status === 204) return false;
      const seq = +res.headers.get('X-Preview-Sequence');
      const blob = await res.blob();
      if (run !== scope.thumbRun || seq === scope.thumbSeq) return true;
      const bitmap = await createImageBitmap(blob);
      if (run !== scope.thumbRun) { bitmap.close(); return true; }
      if (scope.thumb) scope.thumb.close();
      scope.thumb = bitmap;
      scope.thumbSeq = seq;
      drawThumb();
      return true;
    } catch (_) { return false; /* nächster Versuch */ }
  }

  function drawThumb() {
    if (state.tab !== 'scope') return;
    const { c, w, h, dpr } = scopeCanvas($('scopeThumb'));
    const bmp = scope.thumb;
    const iw = bmp ? bmp.width : 16, ih = bmp ? bmp.height : 9;
    const k = Math.min(w / iw, h / ih);
    const dw = iw * k, dh = ih * k, dx = (w - dw) / 2, dy = (h - dh) / 2;
    scope.thumbRect = { x: dx / dpr, y: dy / dpr, w: dw / dpr, h: dh / dpr };
    if (bmp) c.drawImage(bmp, dx, dy, dw, dh);
    if (state.seg.scopeLineMode === 'one') {
      const y = Math.round(dy + (scopeLine() + 0.5) / scopeLines() * dh) + 0.5;
      c.strokeStyle = 'rgba(245,158,11,0.95)';
      c.lineWidth = Math.max(1, dpr);
      c.beginPath(); c.moveTo(dx, y); c.lineTo(dx + dw, y); c.stroke();
    }
  }

  async function scopeLoop(run) {
    while (run === scope.run) {
      const ok = await fetchScope(run);
      if (!ok && run === scope.run) await new Promise(r => setTimeout(r, 300));
    }
  }

  async function fetchScope(run) {
    const overlay = $('scopeOverlay');
    try {
      const q = `flow=${encodeURIComponent(state.flowId)}&views=${state.seg.scopeWave},vector&gain=${state.seg.scopeGain}` +
                `&line=${scopeLine()}&fps=${$('scopeFps').value}&after=${scope.seq}`;
      const res = await fetch(`api/scope?${q}`, { cache: 'no-store' });
      if (run !== scope.run) return true;
      overlay.hidden = false;
      if (res.status === 204) { overlay.textContent = 'warte auf erstes Messbild …'; return false; }
      if (res.status === 409) { overlay.textContent = state.snap ? scopeUnsupportedText(state.snap) : ''; return false; }
      if (!res.ok) { overlay.textContent = 'kein Messbild'; return false; }
      const info = JSON.parse(res.headers.get('X-Scope-Info') || '{}');
      const body = new Uint8Array(await res.arrayBuffer());
      if (run !== scope.run) return true;
      const stale = info.ageMs > 3000;
      if (info.sequence === scope.seq) { // in 250 ms keine neue Auswertung
        overlay.className = 'preview-overlay' + (stale ? ' stale' : '');
        overlay.textContent = stale ? 'kein neues Messbild' : '';
        overlay.hidden = !stale;
        if (scope.info) scope.info.ageMs = info.ageMs;
        return true;
      }
      for (const img of info.images || []) {
        const data = body.subarray(img.offset, img.offset + img.bytes);
        if (img.view === 'vector') {
          scope.vector = scopeBitmap(img, dilate(img, data));
        } else {
          scope.wave = scopeBitmap(img, data, img.view);
          scope.waveView = img.view; // Darstellung des Messbilds (kann nach einem Wechsel noch die alte sein)
        }
      }
      scope.info = info;
      scope.seq = info.sequence;
      const now = performance.now();
      scope.shown.push(now);
      while (scope.shown.length > 1 && now - scope.shown[0] > 3000) scope.shown.shift();
      const span = (now - scope.shown[0]) / 1000;
      scope.fps = span > 0 ? (scope.shown.length - 1) / span : 0;
      overlay.className = 'preview-overlay' + (stale ? ' stale' : '');
      overlay.textContent = stale ? 'kein neues Messbild' : '';
      overlay.hidden = !stale;
      drawScope();
      renderScopeTables();
      renderScopeLine();
      return true;
    } catch (_) { return false; /* nächster Versuch */ }
  }

  // Vektorbild: jeder Punkt erscheint 3 × 3 groß (das Bild wird verkleinert gezeichnet, einzelne Farben blieben
  // sonst kaum sichtbar).
  function dilate(img, data) {
    const w = img.width, h = img.height;
    if (img.channels !== 1 || data.length < w * h) return data;
    const out = new Uint8Array(w * h);
    for (let y = 0; y < h; y++) {
      for (let x = 0; x < w; x++) {
        const v = data[y * w + x];
        if (!v) continue;
        for (let dy = -1; dy <= 1; dy++) {
          const yy = y + dy;
          if (yy < 0 || yy >= h) continue;
          for (let dx = -1; dx <= 1; dx++) {
            const xx = x + dx;
            if (xx >= 0 && xx < w && out[yy * w + xx] < v) out[yy * w + xx] = v;
          }
        }
      }
    }
    return out;
  }

  // Intensität (8 Bit, logarithmisch vom Messgerät) als grüne Spur, die RGB-Parade je Abschnitt in R, G, B; drei
  // Kanäle (Overlay) als R, G, B.
  const kTint = { green: [0.45, 1, 0.6], r: [1, 0.35, 0.35], g: [0.35, 1, 0.45], b: [0.45, 0.6, 1] };
  function scopeBitmap(img, data, view) {
    const section = Math.max(1, Math.floor(img.width / 3));
    const tintAt = view === 'rgbParade' ? (x) => [kTint.r, kTint.g, kTint.b][Math.min(2, Math.floor(x / section))]
                                        : () => kTint.green;
    const boost = (v) => (v ? 70 + v * 0.73 : 0); // schwache Punkte bleiben sichtbar
    const cv = document.createElement('canvas');
    cv.width = img.width;
    cv.height = img.height;
    const ctx = cv.getContext('2d');
    const out = ctx.createImageData(img.width, img.height);
    const d = out.data;
    const n = img.width * img.height;
    if (data.length < n * img.channels) return null;
    for (let i = 0; i < n; i++) {
      const o = i * 4;
      if (img.channels === 3) {
        d[o] = boost(data[i * 3]); d[o + 1] = boost(data[i * 3 + 1]); d[o + 2] = boost(data[i * 3 + 2]);
      } else {
        const g = boost(data[i]);
        const t = tintAt(i % img.width);
        d[o] = g * t[0]; d[o + 1] = g * t[1]; d[o + 2] = g * t[2];
      }
      d[o + 3] = 255;
    }
    ctx.putImageData(out, 0, 0);
    return cv;
  }

  function scopeCanvas(canvas) {
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(1, Math.round(canvas.clientWidth * dpr));
    const h = Math.max(1, Math.round(canvas.clientHeight * dpr));
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    const c = canvas.getContext('2d');
    c.setTransform(1, 0, 0, 1, 0, 0);
    c.fillStyle = '#05080b';
    c.fillRect(0, 0, w, h);
    return { c, w, h, dpr };
  }

  function drawScope() {
    if (state.tab !== 'scope') return;
    scope.size = `${$('scopeWave').clientWidth}x${$('scopeVector').clientWidth}x${$('scopeThumb').clientWidth}x${window.devicePixelRatio || 1}`;
    drawWave();
    drawVector();
    drawThumb();
  }

  function drawWave() {
    const { c, w, h, dpr } = scopeCanvas($('scopeWave'));
    const pad = { l: 44 * dpr, r: 52 * dpr, t: 6 * dpr, b: 6 * dpr };
    const pw = w - pad.l - pad.r, ph = h - pad.t - pad.b;
    if (pw <= 0 || ph <= 0) return;
    const view = scope.wave ? scope.waveView : state.seg.scopeWave;
    const yCode = (code) => pad.t + (kScopeLevels - 0.5 - code) / kScopeLevels * ph; // Darstellungsbereich, 10-Bit-Codes
    const yOf = (pct) => yCode(64 + pct * 8.76);
    const hline = (y, x0 = pad.l, x1 = pad.l + pw) => {
      y = Math.round(y) + 0.5;
      c.beginPath(); c.moveTo(x0, y); c.lineTo(x1, y); c.stroke();
    };
    if (scope.wave) {
      c.imageSmoothingEnabled = true;
      c.drawImage(scope.wave, pad.l, pad.t, pw, ph);
    }
    const parade = view === 'ycbcrParade' || view === 'rgbParade';
    const sw = pw / 3; // Breite eines Abschnitts der Parade
    c.font = `${11 * dpr}px ${C('--mono') || 'monospace'}`;
    c.textBaseline = 'middle';
    c.lineWidth = Math.max(1, dpr);
    // Raster in % (bei der Y′CbCr-Parade nur im Abschnitt Y′)
    const pctEnd = view === 'ycbcrParade' ? pad.l + sw : pad.l + pw;
    for (let p = 0; p <= 100; p += 10) {
      const y = yOf(p);
      c.strokeStyle = p === 0 || p === 100 ? 'rgba(220,230,240,0.45)' : 'rgba(220,230,240,0.16)';
      hline(y, pad.l, pctEnd);
      c.fillStyle = '#8193a8';
      c.textAlign = 'right';
      c.fillText(`${p} %`, pad.l - 6 * dpr, Math.round(y) + 0.5);
      if (view !== 'ycbcrParade') {
        c.textAlign = 'left';
        c.fillText(`${p * 7} mV`, pad.l + pw + 6 * dpr, Math.round(y) + 0.5);
      }
    }
    if (view === 'ycbcrParade') {
      // Cb und Cr: Mittellinie (0) und Rand ±0,5 (Codes 64 und 960), Werte rechts in mV (±350 mV)
      for (const [code, label, strong] of [[960, '+350 mV', true], [736, '', false], [512, '0 mV', true], [288, '', false], [64, '−350 mV', true]]) {
        c.strokeStyle = strong ? 'rgba(220,230,240,0.45)' : 'rgba(220,230,240,0.16)';
        hline(yCode(code), pad.l + sw, pad.l + pw);
        if (label) {
          c.fillStyle = '#8193a8';
          c.textAlign = 'left';
          c.fillText(label, pad.l + pw + 6 * dpr, Math.round(yCode(code)) + 0.5);
        }
      }
    }
    // Grenzen nach EBU R 103 v3 (2020): Y′, R′, G′ und B′ je −5 … 105 % (10 Bit 20 … 984)
    c.strokeStyle = 'rgba(245,158,11,0.8)';
    c.setLineDash([6 * dpr, 4 * dpr]);
    const limits = [-5, 105];
    for (const p of limits) hline(yOf(p), pad.l, view === 'ycbcrParade' ? pad.l + sw : pad.l + pw);
    c.setLineDash([]);
    if (parade) {
      const names = view === 'rgbParade' ? ['R′', 'G′', 'B′'] : ['Y′', 'Cb', 'Cr'];
      const colors = view === 'rgbParade' ? ['#f87171', '#4ade80', '#60a5fa'] : ['#8193a8', '#8193a8', '#8193a8'];
      c.strokeStyle = 'rgba(220,230,240,0.35)';
      for (let k = 1; k < 3; k++) {
        const x = Math.round(pad.l + k * sw) + 0.5;
        c.beginPath(); c.moveTo(x, pad.t); c.lineTo(x, pad.t + ph); c.stroke();
      }
      c.textAlign = 'left';
      c.textBaseline = 'top';
      names.forEach((n, k) => { c.fillStyle = colors[k]; c.fillText(n, pad.l + k * sw + 6 * dpr, pad.t + 4 * dpr); });
    }
    c.strokeStyle = 'rgba(220,230,240,0.25)';
    c.strokeRect(pad.l + 0.5, pad.t + 0.5, pw - 1, ph - 1);
  }

  // Zielpunkte der Farbbalken aus der benutzten Matrix: Cb = (B′ − Y′) / (2 (1 − Kb)), Cr = (R′ − Y′) / (2 (1 − Kr)).
  function barTargets(matrix, amplitude) {
    const [kr, kb] = scopeMatrix[matrix] || scopeMatrix.BT709;
    const kg = 1 - kr - kb;
    return [['R', 1, 0, 0], ['Mg', 1, 0, 1], ['B', 0, 0, 1], ['Cy', 0, 1, 1], ['G', 0, 1, 0], ['Yl', 1, 1, 0]].map(([name, r, g, b]) => {
      const y = (kr * r + kg * g + kb * b) * amplitude;
      return { name, cb: (b * amplitude - y) / (2 * (1 - kb)), cr: (r * amplitude - y) / (2 * (1 - kr)) };
    });
  }

  function drawVector() {
    const { c, w, h, dpr } = scopeCanvas($('scopeVector'));
    const side = Math.min(w, h);
    const x0 = (w - side) / 2, y0 = (h - side) / 2;
    const scale = side / kScopeVector;
    const cx = x0 + side / 2, cy = y0 + side / 2;
    if (scope.vector) {
      c.imageSmoothingEnabled = true;
      c.drawImage(scope.vector, x0, y0, side, side);
    }
    const info = scope.info;
    const gain = info ? info.gain : +state.seg.scopeGain;
    const matrix = info ? info.matrix : 'BT709';
    const unit = kChromaSpan * gain * scale; // Cb/Cr = 1 entspräche 896 Codes, im Vektorbild 448 Punkte × Verstärkung
    const pos = (t) => [cx + t.cb * unit, cy - t.cr * unit];
    c.save();
    c.beginPath(); c.rect(x0, y0, side, side); c.clip();
    c.lineWidth = Math.max(1, dpr);
    c.strokeStyle = 'rgba(220,230,240,0.22)';
    c.beginPath(); c.moveTo(x0, cy); c.lineTo(x0 + side, cy); c.moveTo(cx, y0); c.lineTo(cx, y0 + side); c.stroke();
    c.beginPath(); c.arc(cx, cy, 0.5 * unit, 0, 2 * Math.PI); c.stroke();
    // Hauttonlinie (123° gegen die Cb-Achse)
    const a = 123 * Math.PI / 180;
    c.strokeStyle = 'rgba(245,158,11,0.55)';
    c.beginPath(); c.moveTo(cx, cy); c.lineTo(cx + Math.cos(a) * 0.5 * unit, cy - Math.sin(a) * 0.5 * unit); c.stroke();
    // 75-%-Kästchen und 100-%-Punkte
    const box = 9 * dpr;
    c.font = `${11 * dpr}px ${C('--mono') || 'monospace'}`;
    c.textAlign = 'center';
    c.textBaseline = 'middle';
    const t100 = barTargets(matrix, 1);
    barTargets(matrix, 0.75).forEach((t, i) => {
      const [x, y] = pos(t);
      c.strokeStyle = 'rgba(220,230,240,0.7)';
      c.strokeRect(x - box / 2, y - box / 2, box, box);
      const [x1, y1] = pos(t100[i]);
      c.fillStyle = 'rgba(220,230,240,0.7)';
      c.beginPath(); c.arc(x1, y1, 2 * dpr, 0, 2 * Math.PI); c.fill();
      // Beschriftung außen neben dem 100-%-Punkt
      const len = Math.hypot(x1 - cx, y1 - cy) || 1;
      c.fillStyle = '#8193a8';
      c.fillText(t.name, x1 + (x1 - cx) / len * 14 * dpr, y1 + (y1 - cy) / len * 14 * dpr);
    });
    c.restore();
    c.fillStyle = '#8193a8';
    c.textAlign = 'left';
    c.textBaseline = 'top';
    c.fillText(`×${gain}`, x0 + 6 * dpr, y0 + 6 * dpr);
  }

  function renderScopeTables() {
    const info = scope.info;
    if (!info) { kv($('scopeLevels'), []); kv($('scopeColor'), []); return; }
    const l = info.levels;
    const count = (n, ppmValue) => `${fmt(n, 0)} (${fmt(ppmValue, ppmValue < 10 ? 2 : 0)} ppm)`;
    const rows = [
      ['Y′ kleinster / größter Wert', `${fmt(l.lumaMinPct, 1)} % / ${fmt(l.lumaMaxPct, 1)} %`,
       l.lumaR103Errors ? 'bad' : ''],
      ['Gamut R′G′B′ außerhalb −5 … 105 % (EBU R 103)', count(l.gamutErrors, l.gamutErrorPpm), l.gamutErrors ? 'bad' : ''],
      ['Y′ außerhalb −5 … 105 % (EBU R 103)', count(l.lumaR103Errors, l.lumaR103ErrorPpm), l.lumaR103Errors ? 'bad' : ''],
    ];
    if (info.range !== 'FULL') {
      rows.push(['Y′ außerhalb 16 … 235 (Y′CbCr)', count(l.lumaOutside, l.lumaOutsidePpm), l.lumaOutside ? 'bad' : '']);
      rows.push(['Cb/Cr außerhalb 16 … 240 (Y′CbCr)', count(l.chromaOutside, l.chromaOutsidePpm), l.chromaOutside ? 'bad' : '']);
      if (l.rgbOutside) rows.push(['R′G′B′ außerhalb 16 … 235', count(l.rgbOutside, l.rgbOutsidePpm), 'bad']);
      rows.push(['Sperrwerte (Codes der Zeitreferenz)', count(l.reservedCodes, l.reservedCodesPpm), l.reservedCodes ? 'bad' : '']);
    }
    rows.push(['Bildpunkte', fmt(l.pixels, 0)]);
    kv($('scopeLevels'), rows);
    kv($('scopeColor'), [
      ['Messbild', `${info.frameWidth} × ${info.frameHeight}${info.line >= 0 ? ', nur Zeile ' + (info.line + 1) : ''}`],
      ['Farbraum (colorimetry)', info.colorimetry + (info.colorimetryGiven ? '' : ' (keine Angabe, angenommen)')],
      ['Matrix', info.matrix + (info.matrixFallback ? ' (Farbraum ohne eigene Matrix, BT709 benutzt)' : '')],
      ['Kennlinie (TCS)', info.tcs + (info.tcs !== 'SDR' ? ' (Raster in % für SDR)' : '')],
      ['Wertebereich (RANGE)', info.range],
      ['Vektor-Verstärkung', `×${info.gain}`],
      ['Messbilder/s', fmt(scope.fps || 0, 1)],
      ['Alter', `${fmt(info.ageMs, 0)} ms`, info.ageMs > 3000 ? 'bad' : ''],
    ]);
  }

  init();
})();
