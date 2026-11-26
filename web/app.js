'use strict';

// Backtester UI. Lists the run files in runs/ and draws the one selected: price with what the
// strategy did on it, equity, trades, and every signal, order and fill. It only reads; the
// run file is the whole contract (see web/README.md). A running session is refetched every
// few seconds, so a live run can be watched as it happens.

const SVG_NS = 'http://www.w3.org/2000/svg';
const $ = (id) => document.getElementById(id);

const state = {
  runs: [],
  selected: null,
  run: null,
  signature: '',
  window: 'all',
  showWarmUp: false,
  hover: null,
  geometry: null,
};

// ---- formatting: all times in IST, as the exchange keeps them ---------------------------

const IST = 'Asia/Kolkata';
const dateFmt = new Intl.DateTimeFormat('en-IN', { timeZone: IST, day: 'numeric', month: 'short', year: 'numeric' });
const dayFmt = new Intl.DateTimeFormat('en-IN', { timeZone: IST, day: 'numeric', month: 'short' });
const monthFmt = new Intl.DateTimeFormat('en-IN', { timeZone: IST, month: 'short', year: 'numeric' });
const timeFmt = new Intl.DateTimeFormat('en-IN', { timeZone: IST, hour: '2-digit', minute: '2-digit', hourCycle: 'h23' });

const isDaily = (run) => !run.interval_minutes || run.interval_minutes >= 1440;
const asDate = (t) => new Date(t * 1000);
const whenFull = (run, t) => (isDaily(run) ? dateFmt.format(asDate(t)) : `${dateFmt.format(asDate(t))} ${timeFmt.format(asDate(t))}`);
const whenShort = (run, t) => (isDaily(run) ? dateFmt.format(asDate(t)) : `${dayFmt.format(asDate(t))} ${timeFmt.format(asDate(t))}`);

const finite = (v) => v != null && Number.isFinite(v);
const fixed = (v, digits = 2) =>
  finite(v) ? v.toLocaleString('en-IN', { minimumFractionDigits: digits, maximumFractionDigits: digits }) : '—';
const whole = (v) => (finite(v) ? Math.round(v).toLocaleString('en-IN') : '—');
const qty = (v) => (!finite(v) ? '—' : Number.isInteger(v) ? whole(v) : v.toFixed(4));
const pct = (v, digits = 2) => (finite(v) ? `${fixed(v, digits)} %` : '—');

// A signed value carries a glyph and a sign as well as a colour, so colour is never alone.
function signed(v, format) {
  if (!finite(v)) return { text: '—', cls: '' };
  if (v > 0) return { text: `▲ +${format(v)}`, cls: 'up' };
  if (v < 0) return { text: `▼ −${format(-v)}`, cls: 'down' };
  return { text: format(0), cls: '' };
}

function describeInterval(minutes) {
  if (!minutes) return '';
  return minutes >= 1440 ? 'daily' : `${minutes}-minute`;
}

const STATUS_TEXT = { running: 'Running', finished: 'Finished', stopped: 'Stopped early', failed: 'Failed' };

// ---- DOM helpers (text goes in as text, never as HTML) -------------------------------------

function el(tag, attrs = {}, ...children) {
  const node = document.createElement(tag);
  for (const [key, value] of Object.entries(attrs)) {
    if (value == null) continue;
    if (key === 'class') node.className = value;
    else if (key === 'text') node.textContent = value;
    else node.setAttribute(key, value);
  }
  for (const child of children) if (child != null) node.append(child);
  return node;
}

function svg(tag, attrs = {}) {
  const node = document.createElementNS(SVG_NS, tag);
  for (const [key, value] of Object.entries(attrs)) if (value != null) node.setAttribute(key, value);
  return node;
}

function svgText(attrs, text) {
  const node = svg('text', attrs);
  node.textContent = text;
  return node;
}

// The small shape that stands for an event, in the chart's own marks.
function markKey(type, side) {
  const key = svg('svg', { width: 12, height: 12, viewBox: '-6 -6 12 12', class: 'key', 'aria-hidden': 'true' });
  const buy = side === 'BUY';
  if (type === 'signal') key.append(svg('circle', { r: 3.5, class: buy ? 'signal-buy' : 'signal-sell' }));
  else if (type === 'fill') key.append(svg('polygon', { points: buy ? '0,-5 -5,4 5,4' : '0,5 -5,-4 5,-4', class: buy ? 'fill-buy' : 'fill-sell' }));
  else if (type === 'hold') key.append(svg('rect', { x: -6, y: -5, width: 12, height: 10, class: 'hold-key' }));
  else if (type === 'rejected') {
    key.append(svg('line', { x1: -3.5, y1: -3.5, x2: 3.5, y2: 3.5, class: 'reject-key' }));
    key.append(svg('line', { x1: -3.5, y1: 3.5, x2: 3.5, y2: -3.5, class: 'reject-key' }));
  } else if (type === 'cancelled') {
    key.append(svg('rect', { x: -3.5, y: -3.5, width: 7, height: 7, class: 'order-key' }));
    key.append(svg('line', { x1: -3.5, y1: 3.5, x2: 3.5, y2: -3.5, class: 'reject-key' }));
  } else key.append(svg('rect', { x: -3.5, y: -3.5, width: 7, height: 7, class: 'order-key' }));
  return key;
}

// ---- data ------------------------------------------------------------------------------------------

async function getJson(url) {
  const response = await fetch(url, { cache: 'no-store' });
  if (!response.ok) throw new Error(`HTTP ${response.status}`);
  return response.json();
}

function setConnection(problem) {
  const node = $('connection');
  node.hidden = !problem;
  node.textContent = problem ? `⚠ ${problem}` : '';
}

function prepare(raw) {
  const col = {};
  raw.bar_columns.forEach((name, index) => (col[name] = index));
  const bars = raw.bars.map((b, i) => ({
    i,
    t: b[col.t], o: b[col.o], h: b[col.h], l: b[col.l], c: b[col.c], v: b[col.v],
    warm: b[col.warm_up] === 1,
    equity: b[col.equity], cash: b[col.cash], position: b[col.position],
  }));
  const byBar = new Map();
  for (const event of raw.events) {
    if (!byBar.has(event.bar)) byBar.set(event.bar, []);
    byBar.get(event.bar).push(event);
  }
  return { ...raw, bars, byBar, firstLive: bars.findIndex((b) => !b.warm) };
}

async function refreshRuns() {
  let runs;
  try {
    runs = await getJson('/api/runs');
    setConnection(null);
  } catch {
    setConnection("Can't reach the UI server. Is scripts/ui.sh running?");
    return;
  }
  state.runs = runs;
  renderRunList();
  if (!state.selected || !runs.some((run) => run.name === state.selected)) {
    const wanted = decodeURIComponent(location.hash.slice(1));
    const pick = runs.find((run) => run.name === wanted) || runs[0];
    if (pick) await selectRun(pick.name);
    else showEmpty();
  }
}

async function selectRun(name) {
  state.selected = name;
  state.signature = '';
  state.hover = null;
  history.replaceState(null, '', `#${encodeURIComponent(name)}`);
  renderRunList();
  await refreshRun();
}

async function refreshRun() {
  const name = state.selected;
  if (!name) return;
  let raw;
  try {
    raw = await getJson(`/api/runs/${encodeURIComponent(name)}`);
  } catch {
    return; // keep what is on screen; the next poll tries again
  }
  if (name !== state.selected) return;
  const signature = [raw.status, raw.note, raw.bars.length, raw.events.length, raw.trades.length].join('|');
  if (signature === state.signature) return;
  state.signature = signature;
  state.run = prepare(raw);
  render();
}

// ---- page ---------------------------------------------------------------------------------------------

function showEmpty() {
  $('run').hidden = true;
  $('empty').hidden = false;
}

function renderRunList() {
  const list = $('run-list');
  list.replaceChildren();
  $('run-list-empty').hidden = state.runs.length > 0;
  for (const run of state.runs) {
    const meta = el('span', { class: 'run-meta' });
    meta.append(el('span', { text: run.kind === 'live' ? 'Bot' : 'Backtest' }));
    if (run.interval_minutes) meta.append(el('span', { text: describeInterval(run.interval_minutes) }));
    if (run.kind === 'live' && run.last_time) meta.append(el('span', { text: dateFmt.format(asDate(run.last_time)) }));
    else meta.append(el('span', { text: `${whole(run.bars)} bars` }));
    meta.append(el('span', { class: `status ${run.status}`, text: STATUS_TEXT[run.status] || run.status }));
    if (finite(run.total_return_pct)) {
      const change = signed(run.total_return_pct, (v) => pct(v));
      meta.append(el('span', { class: change.cls, text: change.text }));
    }
    const button = el(
      'button',
      { type: 'button', 'aria-current': String(run.name === state.selected), title: run.name },
      el('span', { class: 'run-name', text: `${run.symbol} · ${run.strategy}` }),
      meta,
    );
    button.addEventListener('click', () => selectRun(run.name));
    list.append(el('li', {}, button));
  }
}

function render() {
  const run = state.run;
  $('empty').hidden = true;
  $('run').hidden = false;
  $('run-title').textContent = `${run.symbol} · ${run.strategy}`;
  $('run-subtitle').textContent = [
    run.kind === 'live' ? 'Bot session' : 'Backtest',
    run.interval_minutes ? `${describeInterval(run.interval_minutes)} bars` : null,
    `starting capital ${fixed(run.initial_capital)}`,
  ].filter(Boolean).join(' · ');
  const status = $('run-status');
  status.className = `status ${run.status}`;
  status.textContent = STATUS_TEXT[run.status] || run.status;
  $('run-note').hidden = !run.note;
  $('run-note').textContent = run.note || '';
  $('warm-up-wrap').hidden = !(run.firstLive > 0);
  $('equity-note').textContent = `grey line: starting capital ${fixed(run.initial_capital)}`;

  renderKpis(run);
  renderLegend();
  renderCharts(run);
  renderTrades(run);
  renderEvents(run);
  renderBars(run);
  renderDetails(run);
}

function tile(label, value, sub) {
  const shown = typeof value === 'string' ? { text: value, cls: '' } : value;
  return el('div', { class: 'kpi' },
    el('div', { class: 'kpi-label', text: label }),
    el('div', { class: `kpi-value ${shown.cls}`, text: shown.text }),
    sub ? el('div', { class: 'kpi-sub', text: sub }) : null);
}

function renderKpis(run) {
  const tiles = [];
  const valued = run.bars.filter((b) => finite(b.equity));
  if (run.metrics) {
    const m = run.metrics;
    tiles.push(tile('Final equity', fixed(m.final_equity)));
    tiles.push(tile('Total return', signed(m.total_return_pct, (v) => pct(v))));
    tiles.push(tile('Max drawdown', pct(m.max_drawdown_pct)));
    tiles.push(tile('Closed trades', whole(m.total_trades ?? run.trades.length)));
    tiles.push(tile('Win rate', pct(m.win_rate_pct, 0)));
    tiles.push(tile('Profit factor', fixed(m.profit_factor)));
    tiles.push(tile('Sharpe', fixed(m.sharpe_ratio), 'annualised'));
  } else {
    // Still running: the same headline numbers, worked out from the bars so far.
    const last = valued.at(-1);
    const equity = last ? last.equity : run.initial_capital;
    let peak = run.initial_capital;
    let drawdown = 0;
    for (const b of valued) {
      peak = Math.max(peak, b.equity);
      drawdown = Math.max(drawdown, (peak - b.equity) / peak);
    }
    const fills = run.events.filter((e) => e.type === 'fill').length;
    tiles.push(tile('Equity now', fixed(equity)));
    tiles.push(tile('Return so far', signed((equity / run.initial_capital - 1) * 100, (v) => pct(v))));
    tiles.push(tile('Max drawdown so far', pct(drawdown * 100)));
    tiles.push(tile('Holding', whole(last ? last.position : 0), 'shares'));
    tiles.push(tile('Fills', whole(fills)));
    tiles.push(tile('Bars traded', whole(valued.length)));
  }
  $('kpis').replaceChildren(...tiles);
}

function renderLegend() {
  const item = (key, text) => el('span', {}, key, text);
  $('legend').replaceChildren(
    item(markKey('signal', 'BUY'), 'Buy signal'),
    item(markKey('fill', 'BUY'), 'Bought'),
    item(markKey('signal', 'SELL'), 'Sell signal'),
    item(markKey('fill', 'SELL'), 'Sold'),
    item(markKey('hold'), 'Holding'),
  );
}

// ---- charts -------------------------------------------------------------------------------------------------

const PRICE_HEIGHT = 300;
const EQUITY_HEIGHT = 160;
const M = { left: 8, right: 64, top: 14, bottom: 26 };

function visibleRange(run) {
  const count = run.bars.length;
  let first = 0;
  if (!state.showWarmUp && run.firstLive > 0) first = run.firstLive;
  if (state.window !== 'all') first = Math.max(first, count - Number(state.window));
  return [first, count];
}

function niceTicks(lo, hi, target) {
  const raw = (hi - lo) / target;
  const power = 10 ** Math.floor(Math.log10(raw));
  const unit = [1, 2, 2.5, 5, 10].find((u) => u * power >= raw) * power;
  const ticks = [];
  for (let v = Math.ceil(lo / unit) * unit; v <= hi + unit * 1e-9; v += unit) ticks.push(Number(v.toFixed(10)));
  return { ticks, digits: unit >= 1 ? 0 : Math.min(4, Math.ceil(-Math.log10(unit) - 1e-9)) };
}

function renderCharts(run) {
  const [first, last] = visibleRange(run);
  const width = Math.max(320, $('price-chart').clientWidth || 800);
  const step = Math.max(50, width - M.left - M.right) / Math.max(last - first, 1);
  state.geometry = { first, last, step, width };
  const x = (i) => M.left + (i - first + 0.5) * step;
  drawPrice(run, first, last, width, step, x);
  drawEquity(run, first, last, width, step, x);
  syncHover();
}

function yAxis(root, ticks, digits, y, width, format) {
  for (const value of ticks) {
    const yy = Math.round(y(value)) + 0.5;
    root.append(svg('line', { class: 'grid-line', x1: M.left, x2: width - M.right, y1: yy, y2: yy }));
    root.append(svgText({ class: 'axis-text', x: width - M.right + 8, y: yy + 4 }, format(value, digits)));
  }
}

function timeAxis(root, run, first, last, x, bottom) {
  root.append(svg('line', { class: 'axis-line', x1: M.left, x2: x(last - 1) + state.geometry.step / 2, y1: bottom + 0.5, y2: bottom + 0.5 }));
  const every = Math.max(1, Math.ceil(96 / state.geometry.step));
  const spanDays = (run.bars[last - 1].t - run.bars[first].t) / 86400;
  let previousDay = null;
  for (let i = first; i < last; i += every) {
    const t = run.bars[i].t;
    let text;
    if (isDaily(run)) text = spanDays > 400 ? monthFmt.format(asDate(t)) : dayFmt.format(asDate(t));
    else {
      const day = dayFmt.format(asDate(t));
      text = day !== previousDay ? `${day} ${timeFmt.format(asDate(t))}` : timeFmt.format(asDate(t));
      previousDay = day;
    }
    const anchor = x(i) < M.left + 40 ? 'start' : 'middle';
    root.append(svgText({ class: 'axis-text', x: x(i), y: bottom + 17, 'text-anchor': anchor }, text));
  }
}

function chartFrame(box, width, height, label) {
  const root = svg('svg', { viewBox: `0 0 ${width} ${height}`, height, role: 'img', 'aria-label': label });
  return root;
}

function finishChart(box, root, height, top, bottom, width) {
  root.append(svg('line', { class: 'crosshair', y1: top, y2: bottom, visibility: 'hidden' }));
  const hit = svg('rect', { x: M.left, y: 0, width: width - M.left - M.right, height, fill: 'transparent' });
  hit.addEventListener('pointermove', (event) => setHover(indexAt(box, event.clientX), event.clientX, event.clientY));
  hit.addEventListener('pointerleave', () => setHover(null));
  root.append(hit);
  box.replaceChildren(root);
}

function drawPrice(run, first, last, width, step, x) {
  const box = $('price-chart');
  if (last <= first) {
    box.replaceChildren(el('div', { class: 'empty-chart', text: 'No bars yet. The first one appears when it closes.' }));
    return;
  }
  const height = PRICE_HEIGHT;
  const top = M.top;
  const bottom = height - M.bottom;
  let lo = Infinity;
  let hi = -Infinity;
  for (let i = first; i < last; i++) {
    lo = Math.min(lo, run.bars[i].l);
    hi = Math.max(hi, run.bars[i].h);
  }
  const pad = (hi - lo) * 0.1 || Math.max(hi * 0.01, 0.5); // room for the markers above and below
  lo -= pad;
  hi += pad;
  const y = (v) => bottom - ((v - lo) / (hi - lo)) * (bottom - top);

  const root = chartFrame(box, width, height,
    `${run.symbol} price, ${last - first} bars, with the strategy's signals and fills. The tables below list every value.`);
  const { ticks, digits } = niceTicks(lo, hi, 5);
  yAxis(root, ticks, digits, y, width, (v, d) => fixed(v, d));
  timeAxis(root, run, first, last, x, bottom);

  // Holding: a wash behind every bar the position was open.
  let start = null;
  const band = (from, to) =>
    root.append(svg('rect', { class: 'hold-band', x: x(from) - step / 2, y: top, width: (to - from + 1) * step, height: bottom - top }));
  for (let i = first; i < last; i++) {
    const held = (run.bars[i].position || 0) > 0;
    if (held && start === null) start = i;
    if (!held && start !== null) {
      band(start, i - 1);
      start = null;
    }
  }
  if (start !== null) band(start, last - 1);

  if (run.firstLive > first && run.firstLive < last) {
    const edge = Math.round(x(run.firstLive) - step / 2) + 0.5;
    root.append(svg('line', { class: 'axis-line', x1: edge, x2: edge, y1: top, y2: bottom }));
    root.append(svgText({ class: 'chart-text', x: edge - 6, y: top + 10, 'text-anchor': 'end' }, 'warm-up'));
    root.append(svgText({ class: 'chart-text', x: edge + 6, y: top + 10 }, 'live'));
  }

  const body = Math.max(1, Math.min(step * 0.64, 14));
  const thin = body < 4;
  for (let i = first; i < last; i++) {
    const b = run.bars[i];
    const cx = x(i);
    const g = svg('g', { class: b.warm ? 'warm' : null });
    g.append(svg('line', { class: 'wick', x1: cx, x2: cx, y1: y(b.h), y2: y(b.l) }));
    const yTop = y(Math.max(b.o, b.c));
    const yBottom = y(Math.min(b.o, b.c));
    const up = b.c >= b.o;
    g.append(svg('rect', {
      class: thin ? 'body-thin' : up ? 'body-up' : 'body-down',
      x: cx - body / 2, y: yTop, width: body, height: Math.max(1, yBottom - yTop),
    }));
    root.append(g);
  }

  // What the strategy did: signals on the close that produced them, fills where they happened.
  for (const [index, events] of run.byBar) {
    if (index < first || index >= last) continue;
    const b = run.bars[index];
    const cx = x(index);
    for (const event of events) {
      const buy = event.side === 'BUY';
      if (event.type === 'signal') {
        root.append(svg('circle', { class: buy ? 'signal-buy' : 'signal-sell', cx, cy: y(b.c), r: 4 }));
      } else if (event.type === 'fill') {
        const tip = buy ? y(b.l) + 5 : y(b.h) - 5;
        const base = buy ? tip + 10 : tip - 10;
        root.append(svg('polygon', {
          class: buy ? 'fill-buy' : 'fill-sell',
          points: `${cx},${tip} ${cx - 6},${base} ${cx + 6},${base}`,
        }));
      }
    }
  }

  finishChart(box, root, height, top, bottom, width);
}

function drawEquity(run, first, last, width, step, x) {
  const box = $('equity-chart');
  const points = [];
  for (let i = first; i < last; i++) if (finite(run.bars[i].equity)) points.push(i);
  if (!points.length) {
    box.replaceChildren(el('div', {
      class: 'empty-chart',
      text: run.firstLive < 0 ? 'Equity starts with the first live bar.' : 'No equity in the bars shown.',
    }));
    return;
  }
  const height = EQUITY_HEIGHT;
  const top = M.top;
  const bottom = height - M.bottom;
  let lo = run.initial_capital;
  let hi = run.initial_capital;
  for (const i of points) {
    lo = Math.min(lo, run.bars[i].equity);
    hi = Math.max(hi, run.bars[i].equity);
  }
  const pad = (hi - lo) * 0.12 || Math.max(hi * 0.005, 1);
  lo -= pad;
  hi += pad;
  const y = (v) => bottom - ((v - lo) / (hi - lo)) * (bottom - top);

  const root = chartFrame(box, width, height, `Equity after each bar, starting from ${fixed(run.initial_capital)}.`);
  const { ticks, digits } = niceTicks(lo, hi, 4);
  yAxis(root, ticks, digits, y, width, (v, d) => fixed(v, d));
  timeAxis(root, run, first, last, x, bottom);

  // The starting capital, as a reference. Equity always begins on it, so its label lives in
  // the chart's heading rather than on the line.
  const start = Math.round(y(run.initial_capital)) + 0.5;
  root.append(svg('line', { class: 'axis-line', x1: M.left, x2: width - M.right, y1: start, y2: start }));

  const path = points.map((i, k) => `${k ? 'L' : 'M'}${x(i).toFixed(1)},${y(run.bars[i].equity).toFixed(1)}`).join('');
  root.append(svg('path', { class: 'equity-area', d: `${path}L${x(points.at(-1)).toFixed(1)},${bottom}L${x(points[0]).toFixed(1)},${bottom}Z` }));
  root.append(svg('path', { class: 'equity-line', d: path }));

  const lastIndex = points.at(-1);
  const ex = x(lastIndex);
  const ey = y(run.bars[lastIndex].equity);
  root.append(svg('circle', { class: 'equity-dot', cx: ex, cy: ey, r: 4 }));
  const above = ey - top > 18;
  root.append(svgText({ class: 'chart-value', x: ex - 8, y: above ? ey - 9 : ey + 17, 'text-anchor': 'end' },
    fixed(run.bars[lastIndex].equity)));

  finishChart(box, root, height, top, bottom, width);
}

// ---- hover: one crosshair across both charts, one tooltip ------------------------------------

function indexAt(box, clientX) {
  const rect = box.querySelector('svg').getBoundingClientRect();
  const { first, last, step, width } = state.geometry;
  const px = (clientX - rect.left) * (width / rect.width);
  return Math.min(last - 1, Math.max(first, first + Math.floor((px - M.left) / step)));
}

function setHover(index, clientX, clientY) {
  state.hover = index;
  syncHover(clientX, clientY);
}

function syncHover(clientX, clientY) {
  const g = state.geometry;
  const index = state.hover;
  const visible = index != null && g && index >= g.first && index < g.last;
  for (const id of ['price-chart', 'equity-chart']) {
    const line = $(id).querySelector('.crosshair');
    if (!line) continue;
    if (!visible) {
      line.setAttribute('visibility', 'hidden');
      continue;
    }
    const cx = Math.round(M.left + (index - g.first + 0.5) * g.step) + 0.5;
    line.setAttribute('x1', cx);
    line.setAttribute('x2', cx);
    line.setAttribute('visibility', 'visible');
  }
  const tip = $('tooltip');
  if (!visible) {
    tip.hidden = true;
    return;
  }
  fillTooltip(tip, state.run, index);
  tip.hidden = false;
  if (clientX == null) {
    // From the keyboard: beside the bar, near the top of the price chart.
    const rect = $('price-chart').getBoundingClientRect();
    clientX = rect.left + (M.left + (index - g.first + 0.5) * g.step) * (rect.width / g.width);
    clientY = rect.top + 24;
  }
  const gap = 14;
  let left = clientX + gap;
  if (left + tip.offsetWidth > window.innerWidth - 8) left = clientX - gap - tip.offsetWidth;
  let top = clientY + gap;
  if (top + tip.offsetHeight > window.innerHeight - 8) top = clientY - gap - tip.offsetHeight;
  tip.style.left = `${Math.max(8, left)}px`;
  tip.style.top = `${Math.max(8, top)}px`;
}

function eventText(event) {
  const verb = event.side === 'BUY' ? 'Buy' : 'Sell';
  if (event.type === 'signal') return `${verb} signal`;
  if (event.type === 'order') return `${verb} order ${qty(event.qty)}`;
  if (event.type === 'rejected') return `${verb} signal not taken`;
  if (event.type === 'cancelled') return `${verb} order cancelled`;
  return `${event.side === 'BUY' ? 'Bought' : 'Sold'} ${qty(event.qty)} at ${fixed(event.price)}`;
}

function fillTooltip(tip, run, index) {
  const b = run.bars[index];
  const row = (label, value) => el('div', { class: 'tt-row' }, el('span', { class: 'tt-label', text: label }), el('b', { text: value }));
  const parts = [
    el('div', { class: 'tt-time', text: `${whenFull(run, b.t)}${b.warm ? ' · warm-up' : ''}` }),
    row('Open', fixed(b.o)), row('High', fixed(b.h)), row('Low', fixed(b.l)), row('Close', fixed(b.c)),
    row('Volume', whole(b.v)),
  ];
  if (finite(b.equity)) parts.push(row('Equity', fixed(b.equity)), row('Cash', fixed(b.cash)), row('Holding', qty(b.position)));
  const events = run.byBar.get(index);
  if (events) {
    const list = el('div', { class: 'tt-events' });
    for (const event of events) {
      list.append(el('div', { class: 'tt-event' }, markKey(event.type, event.side), el('span', { text: eventText(event) })));
      if (event.note) list.append(el('div', { class: 'tt-note', text: event.note }));
    }
    parts.push(list);
  }
  tip.replaceChildren(...parts);
}

function onChartKey(event) {
  const g = state.geometry;
  if (!g || !state.run) return;
  let index = state.hover ?? g.last - 1;
  if (event.key === 'ArrowLeft') index = Math.max(g.first, index - 1);
  else if (event.key === 'ArrowRight') index = Math.min(g.last - 1, index + 1);
  else if (event.key === 'Home') index = g.first;
  else if (event.key === 'End') index = g.last - 1;
  else if (event.key === 'Escape') index = null;
  else return;
  event.preventDefault();
  setHover(index);
}

// ---- tables -------------------------------------------------------------------------------------------------

function headRow(columns) {
  return el('thead', {}, el('tr', {}, ...columns.map(([text, cls]) => el('th', { class: cls, scope: 'col', text }))));
}

function cell(value, cls) {
  const shown = typeof value === 'string' ? { text: value, cls: '' } : value;
  return el('td', { class: [cls, shown.cls].filter(Boolean).join(' ') || null, text: shown.text });
}

function emptyBody(columns, text) {
  return el('tbody', {}, el('tr', { class: 'empty-row' }, el('td', { colspan: columns, text })));
}

function renderTrades(run) {
  const columns = [['#'], ['Bought'], ['Sold'], ['Qty', 'num'], ['Buy price', 'num'], ['Sell price', 'num'], ['P&L after costs', 'num'], ['Return after costs', 'num']];
  const table = $('trades');
  const when = (index) => (index == null || !run.bars[index] ? '—' : whenShort(run, run.bars[index].t));
  if (!run.trades.length) {
    const text = run.status === 'running' ? 'No closed trades yet.' : 'The strategy closed no trades.';
    table.replaceChildren(headRow(columns), emptyBody(columns.length, text));
  } else {
    const body = el('tbody');
    run.trades.forEach((trade, k) => {
      // On what the shares cost, and net of every fee, like the P&L beside it.
      const change = (trade.pnl / (trade.qty * trade.entry_price)) * 100;
      body.append(el('tr', {},
        cell(String(k + 1)), cell(when(trade.entry_bar)), cell(when(trade.exit_bar)),
        cell(qty(trade.qty), 'num'), cell(fixed(trade.entry_price), 'num'), cell(fixed(trade.exit_price), 'num'),
        cell(signed(trade.pnl, (v) => fixed(v)), 'num'), cell(signed(change, (v) => pct(v)), 'num')));
    });
    table.replaceChildren(headRow(columns), body);
  }
  if (finite(run.open_position) && run.open_position !== 0) {
    const tbody = table.querySelector('tbody');
    tbody.append(el('tr', { class: 'empty-row' }, el('td', {
      colspan: columns.length,
      text: `Still holding ${qty(run.open_position)} at the end of the bars shown; equity values them at the last close.`,
    })));
  }
}

function renderEvents(run) {
  const columns = [['When'], ['What'], ['Qty', 'num'], ['Price', 'num'], ['Costs', 'num'], ['Why']];
  const table = $('events');
  // A backtest's order carries the price it was sized at; the bot's carries its limit.
  const orderPrice = (price) => (run.kind === 'live' ? `limit ${fixed(price)}` : `≈ ${fixed(price)}`);
  if (!run.events.length) {
    table.replaceChildren(headRow(columns), emptyBody(columns.length, 'No signals yet.'));
    return;
  }
  const body = el('tbody');
  for (let k = run.events.length - 1; k >= 0; k--) {
    const event = run.events[k];
    const bar = run.bars[event.bar];
    const what = el('td', {}, markKey(event.type, event.side), eventText(event).split(' at ')[0]);
    body.append(el('tr', {},
      cell(bar ? whenShort(run, bar.t) : '—'), what,
      cell(finite(event.qty) ? qty(event.qty) : '—', 'num'),
      cell(event.type === 'fill' ? fixed(event.price) : event.type === 'order' ? orderPrice(event.price) : '—', 'num'),
      cell(event.type === 'fill' ? fixed(event.commission) : '—', 'num'),
      cell(event.note || '', 'why')));
  }
  table.replaceChildren(headRow(columns), body);
}

function renderBars(run) {
  const columns = [['When'], ['Open', 'num'], ['High', 'num'], ['Low', 'num'], ['Close', 'num'], ['Volume', 'num'], ['Equity', 'num'], ['Holding', 'num']];
  const [first, last] = visibleRange(run);
  const body = el('tbody');
  for (let i = last - 1; i >= first; i--) {
    const b = run.bars[i];
    body.append(el('tr', {},
      cell(`${whenShort(run, b.t)}${b.warm ? ' (warm-up)' : ''}`),
      cell(fixed(b.o), 'num'), cell(fixed(b.h), 'num'), cell(fixed(b.l), 'num'), cell(fixed(b.c), 'num'),
      cell(whole(b.v), 'num'), cell(finite(b.equity) ? fixed(b.equity) : '—', 'num'), cell(finite(b.position) ? qty(b.position) : '—', 'num')));
  }
  $('bars').replaceChildren(headRow(columns), body);
}

function renderDetails(run) {
  const list = $('details');
  list.replaceChildren();
  for (const [label, value] of run.details) list.append(el('dt', { text: label }), el('dd', { text: value }));
  list.append(el('dt', { text: 'Run file' }), el('dd', { text: `runs/${state.selected}` }));
}

// ---- controls ---------------------------------------------------------------------------------------------------

const THEMES = ['auto', 'light', 'dark'];

function applyTheme(theme) {
  if (theme === 'auto') delete document.documentElement.dataset.theme;
  else document.documentElement.dataset.theme = theme;
  $('theme-toggle').textContent = `Theme: ${theme}`;
  try { localStorage.setItem('theme', theme); } catch { /* private window: fine */ }
}

function debounce(fn, ms) {
  let timer;
  return (...args) => {
    clearTimeout(timer);
    timer = setTimeout(() => fn(...args), ms);
  };
}

function init() {
  let theme = 'auto';
  try { theme = localStorage.getItem('theme') || 'auto'; } catch { /* ignore */ }
  applyTheme(THEMES.includes(theme) ? theme : 'auto');
  $('theme-toggle').addEventListener('click', () => {
    const current = document.documentElement.dataset.theme || 'auto';
    applyTheme(THEMES[(THEMES.indexOf(current) + 1) % THEMES.length]);
  });

  $('window').addEventListener('change', (event) => {
    state.window = event.target.value;
    if (state.run) { renderCharts(state.run); renderBars(state.run); }
  });
  $('show-warm-up').addEventListener('change', (event) => {
    state.showWarmUp = event.target.checked;
    if (state.run) { renderCharts(state.run); renderBars(state.run); }
  });
  for (const id of ['price-chart', 'equity-chart']) {
    $(id).addEventListener('keydown', onChartKey);
    $(id).addEventListener('blur', () => setHover(null));
  }
  window.addEventListener('resize', debounce(() => state.run && renderCharts(state.run), 150));

  refreshRuns();
  setInterval(refreshRuns, 10000);
  setInterval(() => {
    if (state.run && state.run.status === 'running') refreshRun();
  }, 5000);
}

init();
