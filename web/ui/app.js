/* 职责：调用本机同源 API，按能力描述搭建设备概览、系统、日志和配置视图。
 * 本文件随静态清单交付，不按产品 ID 写分支，也不执行设备下发的脚本或模板。
 * 阅读顺序：refresh 对齐版本 → pages 取快照 → 各视图渲染 → preview/commit 核实写操作。 */
(() => {
  'use strict';
  const $ = id => document.getElementById(id);
  const tabs = Array.from(document.querySelectorAll('[data-tab]'));
  const pageLimit = 50;
  const logLimit = 200;
  const quality = new Map(Object.entries({
    ok: '正常', waiting: '等待采样', unavailable: '不可用', missing: '无数据',
    stale: '已过期', invalid: '读数异常', denied: '权限不足', timeout: '读取超时',
    reset: '计数重置', offline: '离线', disabled: '已停用', failed: '故障'
  }));
  const levels = new Map([['info', '信息'], ['warn', '警告'], ['error', '错误']]);
  const roles = new Map([['admin', '管理员'], ['observer', '观察者'], ['maintainer', '维护员']]);
  const display = v => v === true ? '是' : v === false ? '否' :
    ['string', 'number'].includes(typeof v) ? String(v) : '—';
  function el(tag, cls = '', value) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (value !== undefined) e.textContent = display(value);
    return e;
  }
  function note(id, text = '', kind = '') {
    $(id).className = ('note ' + kind).trim();
    $(id).textContent = text;
    $(id).hidden = !text;
  }
  function duration(ms) {
    if (!Number.isSafeInteger(ms) || ms < 0) return '—';
    const s = Math.floor(ms / 1000);
    const days = Math.floor(s / 86400);
    return (days ? days + ' 天 ' : '') + [Math.floor(s / 3600) % 24,
      Math.floor(s / 60) % 60, s % 60].map(x => String(x).padStart(2, '0')).join(':');
  }
  const same = (a, b, keys) => a && b && keys.every(k => a[k] === b[k]);
  const sameBase = (a, b) => same(a, b, ['generation', 'digest', 'revision']);
  const sameSession = (a, b) => same(a, b, ['session', 'auth_version', 'boot_id']);
  const isText = value => typeof value === 'string' && value.length > 0;
  const validBase = base => base && [base.generation, base.digest, base.revision].every(isText);
  const sorted = (a, b) => a.key < b.key ? -1 : a.key > b.key ? 1 : 0;
  const actions = ['preview', 'save', 'discard'];
  const isKnown = (type, value) => {
    if (type === 'string') return typeof value === 'string';
    if (type === 'number') return Number.isFinite(value);
    if (type === 'boolean') return typeof value === 'boolean';
    if (type === 'integer') return Number.isSafeInteger(value);
    if (type === 'uint64') return typeof value === 'string' && /^(0|[1-9]\d{0,19})$/.test(value) &&
      (value.length < 20 || value <= '18446744073709551615');
    return false;
  };

  // 同时最多一个操作在途。失去信任时推进 epoch，旧请求即使迟到也不能更新页面。
  let epoch = 0, busy = false, writing = false, again = false, active = true;
  let timeout, expiry, controller, failures = 0, session = null;
  let tab = 'home', caps = [], config = null, remote = null, staged = null;
  let logs = [], logCursor = '', filterId = 0, paused = false;
  let pending = null; // 只在内存暂存请求号和库世代，用于核对回执；不保存提交内容。
  const histories = new Map(), fields = new Map();
  class ApiError extends Error {
    constructor(status, data = {}) {
      super(data.message || data.code || ('接口返回 ' + status));
      this.status = status;
      this.data = data;
    }
  }
  // 仅能力/状态快照失效可重读；其他 409（如写入冲突）不能走自动重试。
  class SnapshotChanged extends ApiError {
    constructor() { super(409, {message:'设备能力仍在变化，将重新读取。'}); }
  }
  function ensure(condition, msg = '设备返回的数据与接口约定不一致。') {
    if (!condition) throw new ApiError(0, {message: msg});
  }
  function guard(version) {
    if (version !== epoch || !active) throw new Error('obsolete');
  }
  async function api(version, path, body) {
    guard(version);
    const ac = new AbortController();
    controller = ac;
    const timer = setTimeout(() => ac.abort(), 6500);
    try {
      const request = {signal: ac.signal, credentials: 'same-origin', mode: 'same-origin',
        redirect: 'error', cache: 'no-store', headers: {Accept: 'application/json'}};
      if (body) {
        request.method = 'POST';
        request.headers['Content-Type'] = 'application/json';
        request.headers['X-CSRF-Token'] = session.csrf;
        request.body = JSON.stringify(body);
      }
      const res = await fetch('/api/v1/' + path, request);
      guard(version);
      if (res.status === 401 || res.status === 403) throw new ApiError(res.status);
      const bytes = await res.arrayBuffer();
      guard(version);
      ensure(bytes.byteLength <= 65536);
      const j = JSON.parse(new TextDecoder('utf-8', {fatal: true}).decode(bytes));
      if (!res.ok || !j.ok) {
        // 部分错误响应不带会话戳；若明确带了变更信息，则先清空而不是重试。
        if (session && ['session','auth_version','boot_id'].some(k => k in j && j[k] !== session[k]))
          throw new ApiError(401);
        throw new ApiError(res.status, j);
      }
      ensure([j.session, j.auth_version, j.boot_id].every(isText));
      if (session && !sameSession(j, session)) throw new ApiError(401);
      return j;
    } finally {
      clearTimeout(timer);
      if (controller === ac) controller = null;
    }
  }
  // 不将不同能力版本或不同配置基线的页面拼接；游标不前进时停止读取。
  async function pages(version, route) {
    let cursor = '', first;
    const live = route === 'capabilities' || route === 'status';
    const seen = new Set(), rows = [];
    do {
      ensure(seen.size < 64 && !seen.has(cursor), '设备分页未前进，请检查接口版本。');
      seen.add(cursor);
      const q = new URLSearchParams({limit: pageLimit});
      if (cursor) q.set('cursor', cursor);
      let part;
      try { part = await api(version, route + '?' + q); }
      catch (e) {
        if (live && e instanceof ApiError && e.status === 409 && e.data.code === 'cursor_reset')
          throw new SnapshotChanged();
        throw e;
      }
      if (!first) first = part;
      ensure(Array.isArray(part.items) && part.items.length <= pageLimit);
      if (live) {
        ensure(isText(part.capability_version));
        if (part.capability_version !== session.capability_version) throw new SnapshotChanged();
      }
      if (route === 'config' && (!validBase(part.base) || !sameBase(part.base, first.base))) {
        throw new ApiError(409);
      }
      rows.push(...part.items);
      ensure(rows.length <= 512 && typeof part.next_cursor === 'string');
      cursor = part.next_cursor;
    } while (cursor);
    return {...first, items: rows};
  }

  function resetLogs() {
    ++filterId;
    logCursor = '';
    logs = [];
    $('events').replaceChildren();
    $('copy').disabled = true;
    $('copyResult').textContent = '';
    note('gap');
  }
  // 设备或授权变化时同时清除界面和内存；单纯隐藏 DOM 不足以清掉旧数据。
  function purge(title, message) {
    ++epoch;
    if (controller) controller.abort();
    clearTimeout(timeout);
    clearTimeout(expiry);
    session = config = remote = staged = null;
    caps = [];
    histories.clear();
    fields.clear();
    resetLogs();
    paused = false;
    $('more').disabled = false;
    $('pause').textContent = '暂停读取';
    $('level').value = '';
    document.title = '设备面板';
    for (const id of ['source', 'role', 'project', 'device', 'updated', 'health', 'uptime',
      'count', 'modules', 'resources', 'fields', 'diff', 'impact', 'policy', 'revisions', 'delta']) {
      $(id).replaceChildren();
    }
    for (const id of ['notice', 'issues', 'conflict', 'feedback']) note(id);
    $('demo').hidden = $('review').hidden = $('save').hidden = true;
    $('tabs').hidden = $('views').hidden = true;
    $('gateTitle').textContent = title;
    $('gateMessage').textContent = message;
    $('gate').hidden = $('retry').hidden = false;
    tab = 'home';
    busy = writing = again = false;
    $('fields').inert = false;
    $('reload').disabled = false;
  }
  function connectionError(e) {
    const denied = e instanceof ApiError && [401, 403].includes(e.status);
    if (denied) pending = null;
    const title = denied ? '会话或权限已改变' : '未取得可信的设备数据';
    let message = denied ? '已清空旧数据。请确认维护证书和当前权限，再重新连接。' :
      e instanceof ApiError ? reason(e) : '请检查设备服务、直连网络和证书。连接恢复后将重新读取。';
    if (pending) message += ' 上次提交结果未知，将先查回执，不会自动重发。';
    purge(title, message);
    if (!denied && !(e instanceof ApiError && e.status === 0)) {
      ++failures;
      schedule();
    }
  }
  function reason(e) {
    const fallback = {409:'数据已变化，请重新核对。',413:'请求过大，请减少修改项。',
      422:'请检查输入值。',429:'请求频繁，请稍后重试。',503:'服务暂不可用，请检查设备状态。'};
    return [fallback[e.status], e.message, e.data.hint, e.data.field,
      e.data.trace && '追踪号：' + e.data.trace].filter(Boolean).join(' ');
  }
  function schedule(now = false) {
    if (!active) return;
    clearTimeout(timeout);
    const base = document.hidden ? 30000 : 2000;
    const delay = failures ? Math.min(60000, Math.max(base, 2000 * 2 ** Math.min(failures, 5))
      * (1 + Math.random() * .15)) : base;
    timeout = setTimeout(() => run(refresh), now ? 0 : delay);
  }
  // 正在执行操作时，后续刷新收敛成一次请求，用户提交不排队重放。
  async function run(task) {
    if (!active) return;
    if (busy) { if (task === refresh) again = true; return; }
    clearTimeout(timeout);
    const version = epoch;
    busy = true;
    writing = task !== refresh;
    $('reload').disabled = true;
    $('fields').inert = writing;
    for (const id of actions) $(id).disabled = true;
    try {
      await task(version);
      guard(version);
      failures = 0;
    } catch (e) {
      if (version === epoch) connectionError(e);
    } finally {
      if (version === epoch) {
        busy = writing = false;
        $('reload').disabled = false;
        $('fields').inert = false;
        updateActions();
        schedule(again);
        again = false;
      }
    }
  }
  function select(name) {
    const selected = tabs.find(b => b.dataset.tab === name && !b.hidden);
    tab = selected ? name : 'home';
    for (const b of tabs) {
      const current = b.dataset.tab === tab;
      if (current) b.setAttribute('aria-current', 'page');
      else b.removeAttribute('aria-current');
      $(b.dataset.tab).hidden = !current;
    }
  }
  function installCapabilities(items) {
    caps = items;
    histories.clear();
    $('source').replaceChildren(new Option('全部模块', ''));
    $('level').value = '';
    resetLogs();
    for (const c of items) $('source').add(new Option(c.label + ' · ' + c.module, c.module));
    tabs.find(b => b.dataset.tab === 'system').hidden = !items.some(c => c.scope === 'system');
    tabs.find(b => b.dataset.tab === 'config').hidden = session.can_read_config !== true;
    select(tab);
  }
  // 每轮先读取权限与能力摘要。现场值变化时保留未提交输入，让用户核对差异。
  async function refresh(version) {
    try { await readSnapshot(version, false); }
    catch (e) {
      guard(version);
      if (!(e instanceof SnapshotChanged)) throw e;
      // 丢弃本轮所有分片，不换页、不重发提交。重新核验身份后最多重读一轮。
      // 如果仍不稳定，抛给 connectionError 清屏退避，不能让老数据无限驻留。
      await readSnapshot(version, true);
    }
  }
  async function readSnapshot(version, retry) {
    const boot = await api(version, 'bootstrap');
    guard(version);
    ensure(/^1\./.test(boot.api_version), '网页与设备接口主版本不兼容，请安装配套网页。');
    ensure(isText(boot.capability_version) && Number.isFinite(boot.expires_in_s) &&
      boot.expires_in_s > 0 && (!boot.can_read_config || validBase(boot.base)));
    const refreshCaps = retry || !session || session.capability_version !== boot.capability_version;
    if (session && !same(session, boot, ['role','can_read_config','can_preview','can_commit',
      'writable','device_id','product_id'])) throw new ApiError(401);
    if (session && boot.can_read_config && !same(session.base, boot.base, ['generation','digest'])) {
      throw new ApiError(401);
    }
    session = boot;
    clearTimeout(expiry);
    expiry = setTimeout(() => connectionError(new ApiError(401)), Math.min(boot.expires_in_s, 86400) * 1000);
    if (pending) { await resolveReceipt(version); guard(version); }
    if (refreshCaps) invalidatePreview();
    const result = refreshCaps ? await pages(version, 'capabilities') : null;
    guard(version);
    const readConfig = boot.can_read_config && (!config || !sameBase((remote || config).base, boot.base));
    const latest = readConfig ? await pages(version, 'config') : null;
    guard(version);
    const status = await pages(version, 'status');
    guard(version);
    // 等所有分片通过版本检查后再更新视图，避免半途渲染一批过时的卡片。
    if (result) installCapabilities(result.items);
    if (latest) {
      if (config && isDirty()) compare(latest);
      else renderConfig(latest);
    }
    renderStatus(status);
    if (tab === 'logs' && !paused) await readLogs(version);
    guard(version);
    document.title = boot.display_name + ' · 设备面板';
    $('project').textContent = boot.display_name;
    $('device').textContent = '设备标识 · ' + boot.device_id;
    $('role').textContent = roles.get(boot.role) || '受限访问';
    $('demo').hidden = boot.demo !== true;
    $('updated').textContent = new Date().toLocaleTimeString('zh-CN',{hour12:false}) + ' 更新';
    $('gate').hidden = true;
    $('tabs').hidden = $('views').hidden = false;
  }

  // 使用文本节点和已知控件展示，不给未知控件增加编辑权限。
  function spark(card, metric, row) {
    const list = histories.get(metric.id) || [];
    if (!list.length || list[list.length - 1].revision !== row.sample_revision) {
      list.push({revision:row.sample_revision, value:row.value});
      if (list.length > 30) list.shift();
    }
    histories.set(metric.id, list);
    if (list.length < 2) {
      card.append(el('p', '', '下一次采样后显示趋势'));
      return;
    }
    const values = list.map(p => p.value);
    const min = Math.min(...values), max = Math.max(...values);
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    const line = document.createElementNS(svg.namespaceURI, 'polyline');
    svg.setAttribute('class', 'plot');
    svg.setAttribute('viewBox', '0 0 320 56');
    svg.setAttribute('preserveAspectRatio', 'none');
    svg.setAttribute('role', 'img');
    svg.setAttribute('aria-label', '最近 ' + list.length + ' 次读数，最低 ' + min + '，最高 ' + max);
    line.setAttribute('points', values.map((v, i) => {
      const y = min === max ? 28 : 51 - (v - min) / (max - min) * 46;
      return (i * 320 / (values.length - 1)) + ',' + y;
    }).join(' '));
    line.setAttribute('stroke', 'currentColor');
    line.setAttribute('stroke-width', '2.4');
    line.setAttribute('vector-effect', 'non-scaling-stroke');
    line.setAttribute('fill', 'none');
    svg.append(line);
    card.append(svg);
  }
  function byteLabel(value) {
    const raw = BigInt(value);
    const unit = ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB', 'EiB'];
    let index = 0, scale = BigInt(1);
    while (index < unit.length - 1 && raw >= scale * BigInt(1024)) {
      index++;
      scale *= BigInt(1024);
    }
    if (index === 0) return value + ' B';
    const tenths = (raw * BigInt(10) + scale / BigInt(2)) / scale;
    return (tenths / BigInt(10)) + '.' + (tenths % BigInt(10)) + ' ' + unit[index];
  }
  function renderMetric(m, row, values, expanded) {
    const card = el('article', 'metric box');
    const line = el('div', 'line');
    let state = row ? row.quality : 'missing';
    if (state === 'ok' && row.age_ms > m.stale_ms) state = 'stale';
    const valid = state === 'ok' && m.type === row.type && isKnown(m.type, row.value);
    if (state === 'ok' && !valid) state = 'invalid';
    line.append(el('h3', '', m.label || m.id), el('span',
      'badge ' + (valid ? 'ok' : 'warn'), quality.get(state) || '状态未知'));
    const block = el('div', 'value');
    const precision = Number.isInteger(m.precision) ? Math.min(10, Math.max(0, m.precision)) : 0;
    const byteSize = valid && m.type === 'uint64' && m.unit === 'B' && typeof BigInt === 'function';
    const value = byteSize ? byteLabel(row.value) : valid && m.type === 'number' ? row.value.toFixed(precision) :
      valid ? display(row.value) : '—';
    const amount = el('strong', '', value);
    block.append(amount, el('span', '', byteSize ? '' : m.unit || ''));
    card.append(line, block);
    if (!valid) {
      histories.delete(m.id);
      card.append(el('p', '', row && row.reason || '当前没有可用读数'));
    } else if (!['status','number','trend','progress'].includes(m.widget)) {
      card.append(el('p', '', '只读 · ' + display(m.type)));
    } else {
      const matched = !row.config_revision || row.config_revision === values.revision;
      const threshold = values.map.get(m.threshold_key), goal = values.map.get(m.goal_key);
      if (['trend','number'].includes(m.widget) && m.trend === true && m.type === 'number') spark(card, m, row);
      if (!matched && (m.goal_key || m.threshold_key)) {
        card.append(el('p', '', '等待采用最新配置的样本'));
      } else if (m.type === 'number' || m.type === 'uint64') {
        const integer = m.type === 'uint64';
        // 整数 n >= 小数 x 等价于 n >= ceil(x)。只在比较后将已限幅的安全整数用于进度条。
        const usable = v => Number.isFinite(v) && (!integer ||
          (typeof BigInt === 'function' && Number.isSafeInteger(Math.ceil(v))));
        const reached = v => integer ? BigInt(row.value) >= BigInt(Math.ceil(v)) : row.value >= v;
        if (usable(threshold)) {
          const high = reached(threshold);
          if (high) amount.className = 'accent';
          card.append(el('p', high ? 'accent' : '', (high ? '已达提示线 ' : '提示线 ') + threshold + ' ' + (m.unit || '')));
        }
        // 提示线和目标彼此独立；允许浮点目标。无授权或非数值的绑定不推算。
        if (m.widget === 'progress' && usable(goal) && goal > 0) {
          const bar = el('progress');
          bar.max = goal;
          bar.value = reached(goal) ? goal : integer ? Number(BigInt(row.value)) : Math.max(0, row.value);
          bar.setAttribute('aria-label', m.label + ' · 目标 ' + goal);
          card.append(bar, el('p', '', '目标 ' + goal + ' ' + (m.unit || '') + ' · ' +
            (bar.value / goal * 100).toFixed(1) + '%'));
        }
        if (integer && typeof BigInt !== 'function' && (threshold !== undefined || goal !== undefined))
          card.append(el('p', '', '浏览器不支持大整数比较，仅显示原始计数。'));
      }
    }
    const details = el('details');
    details.dataset.metric = m.id;
    details.open = expanded.has(m.id);
    details.append(el('summary', '', '采样详情'), el('span', 'mono', m.id));
    if (row) details.append(el('p', '', '采样修订 ' + display(row.sample_revision) +
      ' · 距读取时 ' + display(row.age_ms) + ' ms'));
    if (byteSize) details.append(el('p','', row.value + ' B'));
    if (row && row.config_revision) details.append(el('p', '', '样本配置修订 ' + row.config_revision));
    card.append(details);
    return card;
  }
  function renderStatus(status) {
    const readings = new Map(status.items.map(s => [s.id, s]));
    const authoritative = remote || config;
    const values = {revision: authoritative && authoritative.runtime_revision,
      map: new Map(authoritative ? authoritative.items.filter(f => f.enabled !== false &&
        (f.type === 'number' || f.type === 'integer') && isKnown(f.type, f.value))
        .map(f => [f.key, f.value]) : [])};
    const expanded = new Set(Array.from(document.querySelectorAll('details[open]'),
      e => e.dataset.metric));
    const focus = document.activeElement && document.activeElement.parentElement;
    const restore = focus && focus.dataset.metric;
    $('modules').replaceChildren();
    $('resources').replaceChildren();
    const issues = [];
    for (const cap of caps) {
      const part = el('div', 'module');
      const grid = el('div', 'grid');
      part.append(el('h2', '', cap.label || cap.module));
      if (cap.description) part.append(el('p', '', cap.description));
      if (!['ok', 'ready', 'running'].includes(cap.state)) {
        issues.push((cap.label || cap.module) + '：' + (cap.reason || cap.state));
      }
      for (const m of cap.metrics) grid.append(renderMetric(m, readings.get(m.id), values, expanded));
      if (!cap.metrics.length) grid.append(el('p', 'box', cap.reason || '暂无可见指标'));
      part.append(grid);
      $(cap.scope === 'system' ? 'resources' : 'modules').append(part);
    }
    if (restore) {
      const detail = Array.from(document.querySelectorAll('details')).find(d => d.dataset.metric === restore);
      if (detail) detail.firstChild.focus({preventScroll: true});
    }
    if (!$('modules').childElementCount) $('modules').append(el('p','box','当前没有可见的业务指标。'));
    note('issues', issues.join('；'), 'warn');
    $('health').textContent = status.healthy === true && !issues.length ? '运行正常' : '需要检查';
    $('uptime').textContent = duration(status.uptime_ms);
    $('count').textContent = String(caps.length);
  }

  function changeFilter() {
    resetLogs();
    if (!paused) run(refresh);
  }
  const logText = item => item.message + (item.truncated ? '（已截断）' : '');
  // 筛选器也有自己的版本号；切换等级或模块时旧游标、旧响应一起失效。
  async function readLogs(version) {
    const id = filterId, q = new URLSearchParams({limit: pageLimit});
    if (logCursor) q.set('cursor', logCursor);
    if ($('level').value) q.set('level', $('level').value);
    if ($('source').value) q.set('module', $('source').value);
    let page;
    try { page = await api(version, 'logs?' + q); }
    catch (e) {
      guard(version);
      if (e.status !== 409) throw e;
      if (id !== filterId) return;
      resetLogs();
      note('gap', '日志位置已过期，下次将从当前可读记录重读。此前可能缺少记录。', 'warn');
      return;
    }
    guard(version);
    if (id !== filterId || paused || tab !== 'logs') return;
    ensure(page.items.length <= pageLimit && typeof page.next_cursor === 'string');
    if (page.items.length) ensure(page.next_cursor && page.next_cursor !== logCursor);
    logCursor = page.next_cursor;
    if (page.gap) note('gap', '部分历史日志已被覆盖。' +
      (page.dropped == null ? '缺失数量未知。' : '缺失 ' + page.dropped + ' 条。'), 'warn');
    if (page.items.length || logs.length === 0) {
      logs = page.items.slice().reverse().concat(logs).slice(0, logLimit);
      $('events').replaceChildren();
      if (!logs.length) $('events').append(el('p', 'empty', '本页没有匹配记录。继续读取可查看后续日志。'));
      for (const item of logs) {
        const row = el('div', 'log');
        row.append(el('span', 'mono', duration(item.uptime_ms)),
          el('span', 'badge ' + (item.level === 'error' ? 'bad' : item.level === 'warn' ? 'warn' : 'ok'),
            levels.get(item.level) || item.level),
          el('span', 'mono', item.module), el('span', '', logText(item)));
        $('events').append(row);
      }
      $('copy').disabled = logs.length === 0;
      $('copyResult').textContent = '';
    }
  }

  // 编辑期间只改本地字段。服务端预览通过后才能提交同一份请求，任何新编辑使预览失效。
  function invalidatePreview() {
    staged = null;
    $('review').hidden = $('save').hidden = true;
    $('diff').replaceChildren();
    $('impact').textContent = '';
  }
  function isDirty() { return Array.from(fields.values()).some(field => field.mode); }
  function canSave(payload) {
    return session && session.writable === true && session.can_commit === true && !remote &&
      payload.changes.every(x => fields.has(x.key) && fields.get(x.key).spec.writable === true);
  }
  function updateActions() {
    const count = Array.from(fields.values()).filter(x => x.mode).length;
    $('preview').disabled = busy || !count || !!remote || !session || !session.can_preview;
    $('save').disabled = busy || !staged || !canSave(staged);
    $('discard').disabled = busy || (!count && !remote);
    $('delta').textContent = count ? count + ' 项待核对' : '';
  }
  function edit(field, mode) {
    if (writing) return;
    invalidatePreview();
    note('feedback');
    note('notice');
    field.mode = mode;
    field.error.textContent = '';
    field.row.classList.toggle('changed', !!mode);
    field.action.textContent = mode === 'reset' ? '将跟随出厂默认值' : mode === 'set' ? '将设为现场值' : '';
    if (mode === 'reset') field.input.value = String(field.spec.default);
    updateActions();
  }
  function renderConfig(snapshot) {
    config = snapshot;
    remote = null;
    fields.clear();
    invalidatePreview();
    note('feedback');
    note('conflict');
    $('fields').replaceChildren();
    const editable = session.can_preview === true && isText(session.csrf) &&
      typeof crypto.randomUUID === 'function';
    const write = session.writable === true && session.can_commit === true;
    $('policy').textContent = !editable ? '只读。当前会话或浏览器不支持修改预览。' : write ?
      '编辑后先预览，核对无误再保存。恢复默认后将跟随出厂设置。' :
      '仅可预览，不会保存。' + (session.reason === 'read_only_role' ? '当前角色没有提交权限。' :
        session.reason === 'web_write_disabled' ? '设备未开启网页写入。' : (session.reason || '存储不可写。'));
    $('preview').hidden = $('discard').hidden = !editable;
    $('revisions').textContent = '持久修订 ' + display(snapshot.persisted_revision) +
      ' · 运行修订 ' + display(snapshot.runtime_revision);
    if (!snapshot.items.length) $('fields').append(el('p', 'empty', '当前没有可见配置。'));
    for (const f of snapshot.items) {
      ensure(!fields.has(f.key));
      const row = el('div', 'field');
      const info = el('div');
      const suffix = f.unit ? ' ' + f.unit : '';
      info.append(el('h3', '', f.label || f.key), el('p', 'mono', f.key));
      if (f.description) info.append(el('p', '', f.description));
      info.append(el('p', '', '当前 ' + display(f.value) + suffix + (f.overridden ? '（现场）' : '（默认）')
        + ' · 默认 ' + display(f.default) + suffix));
      const control = el('div');
      row.append(info, control);
      $('fields').append(row);
      const field = {row, spec:f, mode:''};
      fields.set(f.key, field);
      const known = ['string', 'number', 'integer', 'boolean'].includes(f.type) &&
        isKnown(f.type, f.value) && isKnown(f.type, f.default);
      if (!editable || f.previewable !== true || !known || f.enabled === false || f.hot === false) {
        control.append(el('p', '', !known ? '只读 · ' + display(f.type) :
          f.hot === false ? '只读 · 需要离线维护' : '只读'));
        continue;
      }
      const input = el(f.type === 'boolean' ? 'select' : 'input');
      input.id = 'setting-' + fields.size;
      input.autocomplete = 'off';
      const label = el('label', '', '新值' + suffix);
      label.htmlFor = input.id;
      if (f.type === 'boolean') {
        input.add(new Option('是', 'true'));
        input.add(new Option('否', 'false'));
      } else if (f.type !== 'string') {
        input.type = 'number';
        input.min = String(f.min);
        input.max = String(f.max);
        input.step = String(f.step);
        label.textContent += ' · ' + f.min + ' 至 ' + f.max + '，步长 ' + f.step;
      } else if (f.max_bytes) label.textContent += ' · 最多 ' + f.max_bytes + ' 字节';
      input.value = String(f.value);
      const reset = el('button', 'outline', '恢复默认');
      reset.setAttribute('aria-label', (f.label || f.key) + '：恢复默认');
      const line = el('div', 'line');
      line.append(input, reset);
      field.input = input;
      field.error = el('p', 'error');
      field.action = el('p', 'action');
      control.append(label, line, field.action, field.error);
      input.addEventListener('input', () => edit(field, 'set'));
      reset.addEventListener('click', () => edit(field, 'reset'));
    }
    updateActions();
  }
  function compare(latest) {
    remote = latest;
    invalidatePreview();
    const changes = [];
    for (const f of latest.items) {
      const local = fields.get(f.key);
      if (!local || local.spec.value !== f.value || local.spec.overridden !== f.overridden) {
        changes.push((f.label || f.key) + '：' + display(f.value) + (f.overridden ? '（现场）' : '（默认）'));
      }
    }
    note('conflict', '远端配置已更新，保留你的输入但暂停提交。记下所需修改后，选择“放弃修改并重读”。'
      + (changes.length ? '\n远端当前值：' + changes.join('；') : ''), 'warn');
    updateActions();
  }
  // 不能拆分同一原子组。未修改且跟随默认值的成员保留 reset 语义。
  function makeRequest() {
    const changed = Array.from(fields.values()).filter(x => x.mode);
    const groups = new Set(changed.map(x => x.spec.group).filter(Boolean));
    const ops = [];
    for (const {spec:f, input, mode, error} of fields.values()) {
      if (!mode && !groups.has(f.group)) continue;
      const key = f.key;
      if (!input || f.previewable !== true) {
        note('feedback', '此组参数不能全部在线修改，请联系维护员。', 'warn');
        return null;
      }
      if (mode === 'reset' || (!mode && !f.overridden)) {
        ops.push({key, op:'reset'});
        continue;
      }
      const value = f.type === 'boolean' ? input.value === 'true' :
        f.type === 'string' ? input.value : input.valueAsNumber;
      if (!input.checkValidity() || !isKnown(f.type, value) ||
          (f.type === 'string' && new TextEncoder().encode(value).length > f.max_bytes)) {
        error.textContent = '请核对输入的类型、长度、范围和步长。';
        input.focus();
        return null;
      }
      ops.push({key,op:'set', value});
    }
    if (!ops.length) return null;
    const request = {request_id: crypto.randomUUID(), base: config.base, changes: ops.sort(sorted)};
    if (ops.length > 32 || new TextEncoder().encode(JSON.stringify(request)).length > 16384) {
      note('feedback', '本次修改超出 32 项或 16 KiB 上限，无法提交。', 'warn');
      return null;
    }
    return request;
  }
  async function configError(version, error) {
    if (!(error instanceof ApiError) || ![409,413,422,429,503].includes(error.status)) throw error;
    invalidatePreview();
    note('feedback', reason(error), 'warn');
    const field = fields.get(error.data.field);
    if (field && field.error) field.error.textContent = error.data.hint || '该值未通过设备校验。';
    if (error.status === 409) {
      const latest = await pages(version, 'config');
      guard(version);
      compare(latest);
    }
  }
  async function preview(version) {
    invalidatePreview();
    note('feedback');
    if (!session || !session.can_preview || remote) return;
    const payload = makeRequest();
    if (!payload) return;
    let reply;
    try { reply = await api(version, 'config/validate', payload); }
    catch (error) { guard(version); return configError(version, error); }
    guard(version);
    ensure(reply.request_id === payload.request_id && sameBase(reply.base, payload.base));
    if (!reply.changed || !reply.changes.length) {
      note('feedback', '值和来源均无变化，无需保存。');
      return;
    }
    for (const change of reply.changes) {
      const field = fields.get(change.key);
      ensure(field && payload.changes.some(op => op.key === change.key));
      const suffix = field.spec.unit ? ' ' + field.spec.unit : '';
      const row = el('div', 'change');
      row.append(el('strong', '', field.spec.label || change.key),
        el('div', '', display(change.before) + suffix + (change.old_overridden ? '（现场）' : '（默认）')
          + ' → ' + display(change.after) + suffix + (change.overridden ? '（现场）' : '（默认）')));
      $('diff').append(row);
    }
    staged = payload;
    const save = canSave(staged);
    $('impact').textContent = save ? '以上修改将作为一批保存，确认前不会写入。' : '仅预览：当前不能提交。';
    $('review').hidden = false;
    $('save').hidden = !save;
    $('review').scrollIntoView({block:'nearest'});
  }
  function showResult(reply, id) {
    ensure(reply.request_id === id);
    if (reply.result === 'no_change') note('notice', '没有变化，未产生写入回执。');
    else if (reply.result === 'applied' && isText(reply.committed_revision) &&
        reply.committed_revision === reply.runtime_revision) {
      note('notice', '已保存并生效，修订 ' + reply.committed_revision + '。', 'ok');
    } else if (isText(reply.committed_revision)) {
      note('notice', '已保存修订 ' + reply.committed_revision + '，当前运行修订 ' +
        display(reply.runtime_revision) + '。请核对当前值。', 'warn');
    } else note('notice', '提交结果未知。请核对当前配置，不要直接重发。', 'warn');
    pending = null;
  }
  // 断线时请求可能已经生效；恢复后先查回执。查不到也不能推断失败并再次写入。
  async function resolveReceipt(version) {
    const prior = pending;
    if (!session.can_read_config || session.role !== 'admin' || !session.base || session.base.generation !== prior.generation) {
      note('notice', '上次提交未能核实。请由维护员核对当前配置。', 'warn');
      pending = null;
      return;
    }
    try {
      const r = await api(version, 'receipts/' + encodeURIComponent(prior.request_id) +
        '?generation=' + encodeURIComponent(prior.generation));
      guard(version);
      showResult(r, prior.request_id);
    } catch (e) {
      guard(version);
      if (e.status !== 404 && e.status !== 409) throw e;
      pending = null;
      note('notice', '未查到上次提交的有效回执，结果未知。请核对当前配置，不要直接重发。', 'warn');
    }
  }
  async function commit(version) {
    if (!staged || !canSave(staged)) return;
    const payload = staged;
    invalidatePreview();
    note('notice');
    note('feedback', '正在核对设备回执，请勿关闭页面。');
    pending = {request_id:payload.request_id, generation:payload.base.generation};
    let reply;
    try { reply = await api(version, 'config/commit', payload); }
    catch (error) {
      guard(version);
      if ([409,413,422,429].includes(error.status)) {
        pending = null;
        return configError(version, error);
      }
      throw error; // 无法判定提交结果，重连后查回执。
    }
    guard(version);
    showResult(reply, payload.request_id);
    config = null;
    fields.clear();
    $('fields').replaceChildren();
    note('feedback', '正在重新读取配置。');
    await refresh(version);
  }
  for (const b of tabs) b.addEventListener('click', () => {
    if (!session || b.hidden) return;
    select(b.dataset.tab);
    run(refresh);
  });
  for (const id of ['retry','reload']) $(id).addEventListener('click', () => run(refresh));
  for (const id of ['level', 'source']) $(id).addEventListener('change', changeFilter);
  $('pause').addEventListener('click', () => {
    paused = !paused;
    ++filterId;
    $('pause').textContent = paused ? '继续读取' : '暂停读取';
    $('more').disabled = paused;
    if (!paused) run(refresh);
  });
  $('more').addEventListener('click', () => run(refresh));
  $('copy').addEventListener('click', async () => {
    const version = epoch, id = filterId;
    if (!session || !logs.length) return;
    let result;
    try {
      await navigator.clipboard.writeText(logs.map(i =>
        [duration(i.uptime_ms), i.level, i.module, logText(i)].join('\t')).join('\n'));
      result = '已复制到此电脑';
    } catch (_) { result = '浏览器未允许复制，请手动选择。'; }
    if (version === epoch && id === filterId) $('copyResult').textContent = result;
  });
  $('preview').addEventListener('click', () => run(preview));
  $('save').addEventListener('click', () => run(commit));
  $('discard').addEventListener('click', () => run(async version => {
    const next = await pages(version, 'config');
    guard(version);
    renderConfig(next);
  }));
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) { if (!busy) schedule(); }
    else run(refresh);
  });
  window.addEventListener('offline', () => connectionError(new Error('offline')));
  window.addEventListener('online', () => run(refresh));
  window.addEventListener('pagehide', () => {
    active = false;
    purge('会话已暂停', '返回页面后将重新验证身份。');
  });
  window.addEventListener('pageshow', e => {
    if (e.persisted) { active = true; run(refresh); }
  });
  run(refresh);
})();
