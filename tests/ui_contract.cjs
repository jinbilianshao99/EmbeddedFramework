/* 职责：用 jsdom 校验面板交互和请求约定；需要 Node >=18、jsdom 26.1.0 和 Python 3。
 * 只用回环测试夹具，不使用板卡或实际凭据；不等同于真实浏览器验收。 */
'use strict';
const assert = require('node:assert/strict');
const {spawn} = require('node:child_process');
const {readFileSync} = require('node:fs');
const path = require('node:path');
const {once} = require('node:events');
const {JSDOM} = require('jsdom');
const ui = file => readFileSync(path.join(__dirname, '../web/ui/', file), 'utf8');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
async function test() {
  const fixture = spawn('python3', ['-B', path.join(__dirname, 'ui_browser.py'), '--serve'],
    {stdio:['ignore','pipe','inherit']});
  let dom;
  try {
    const [line] = await Promise.race([once(fixture.stdout,'data'),
      once(fixture,'exit').then(() => {throw Error('fixture exited');})]);
    const origin = line.toString().trim().split(' ').pop();
    assert.match(origin, /^http:\/\/127\.0\.0\.1:\d+$/);
    dom = new JSDOM(ui('index.html'), {runScripts:'outside-only', url:origin, pretendToBeVisual:true});
    const {window} = dom;
    const {document} = window;
    const q = sel => document.querySelector(sel);
    const errors = [], calls = [], posts = [];
    window.addEventListener('error', e => errors.push(e.message));
    window.HTMLElement.prototype.scrollIntoView = () => {};
    Object.assign(window, {TextDecoder, TextEncoder, AbortController});
    assert.equal(q('script').getAttribute('src'), '/app.js');
    assert.equal(q('link').getAttribute('href'), '/style.css');
    assert.equal(document.querySelectorAll('[style]').length, 0);
    let disconnect = false, role = 'admin', deny = false, apiVersion = '1.0';
    let differentRevision = false, late = null, missingReceipt = false;
    let capVersion = 'caps1', statusOverride = null;
    // 仅测试夹具声明以下字段。设备骨架中不加入任何示例业务。
    const metricCases = [
      ['rate', 'number', 22.5, 22.5, 100.5],
      ['partial', 'uint64', '100', 100.5, 100.5],
      ['complete', 'uint64', '101', 100.5, 100.5],
      ['stale', 'number', 25, 22.5, 100.5],
      ['no_goal', 'number', 25, 22.5, 0],
      ['outside', 'uint64', '18446744073709551616', 0, 100],
    ];
    function metrics(route, data) {
      for (const [id, type, value, threshold, goal] of metricCases) {
        const key = 'meter.front.' + id;
        if (route === 'config') {
          for (const [name,v] of [['_alert',threshold],['_goal',goal]]) {
            data.items.push({key:key+name,type:'number',value:v,default:v,previewable:false});
          }
        }
        if (route === 'capabilities' && data.items[0].scope === 'module') {
          data.items[0].metrics.push({id:key, type, widget:'progress', label:id,
            precision:1, stale_ms:6000, threshold_key:key+'_alert', goal_key:key+'_goal'});
        }
        if (route === 'status') {
          data.items.push({id:key, type, value, quality:'ok', age_ms:1, sample_revision:'1',
            config_revision:id === 'stale' ? 'old' : data.items[0].config_revision});
        }
      }
    }
    window.fetch = async (url, args) => {
      const target = new URL(url, origin);
      assert.equal(target.origin, origin);
      const route = target.pathname.slice(8);
      calls.push(route);
      if (deny) return new Response('{}', {status:403});
      if (args.body) posts.push(JSON.parse(args.body));
      if (route === 'status' && late) await late;
      const r = await fetch(target,args);
      if (route === 'config/commit' && disconnect) throw Error('response unavailable');
      if (route.startsWith('receipts/') && missingReceipt) return new Response('{}', {status:404});
      if (!r.ok) return r;
      const data = await r.json();
      if (data.capability_version) data.capability_version = capVersion;
      if (role !== 'observer') metrics(route, data);
      if (route === 'status' && statusOverride) {
        const reply = statusOverride(data, target.searchParams);
        if (reply) return reply;
      }
      if (differentRevision && data.base) {
        data.base.revision = '9007199254740999';
        if (route === 'config') data.items[0].value = '远端值';
      }
      if (route === 'bootstrap') Object.assign(data, {role, api_version:apiVersion,
        can_read_config:role !== 'observer', writable:role === 'admin', can_commit: role === 'admin'});
      return new Response(JSON.stringify(data));
    };
    const wait = async (fn, label) => {
      for (let i = 0; i < 300; i++) { if (fn()) return; await delay(10); }
      throw Error(label + ' : ' + q('#gateTitle').textContent + ' / ' + q('#gateMessage').textContent);
    };
    const ready = () => wait(() => !q('#views').hidden && !q('#reload').disabled, 'device unavailable');
    const click = sel => { const node=q(sel); assert.ok(node && !node.disabled, sel); node.click(); };
    const enter = (sel, text) => {
      q(sel).value = text;
      q(sel).dispatchEvent(new window.Event('input'));
    };
    // 执行交付的页面入口，避免测试副本与真正的视图代码漂移。
    window.eval(ui('app.js'));
    await ready();
    assert.equal(q('#project').textContent, '西区监测站');
    assert.match(q('#modules').textContent, /18446744073709551614/);
    assert.match(q('#modules').textContent, /只读/);
    assert.match(q('#resources').textContent, /等待采样/);
    assert.equal(calls.filter(r=>r==='capabilities').length, 2);
    assert.equal(q('progress').value, 1000);
    const card = id => q('[data-metric="meter.front.' + id + '"]').closest('article');
    const bar = id => card(id).querySelector('progress');
    assert.match(card('rate').textContent, /已达提示线 22\.5/);
    assert.equal(bar('rate').value,22.5); assert.equal(bar('rate').max,100.5);
    assert.match(card('partial').textContent, /提示线 100\.5/);
    assert.doesNotMatch(card('partial').textContent, /已达提示线/);
    assert.equal(bar('partial').value,100); assert.equal(bar('partial').max,100.5);
    assert.match(card('complete').textContent, /已达提示线 100\.5/);
    assert.equal(bar('complete').value,100.5);
    assert.match(card('stale').textContent,/等待采用最新配置的样本/);
    assert.equal(bar('stale'),null); assert.doesNotMatch(card('stale').textContent,/已达提示线/);
    assert.equal(bar('no_goal'),null); assert.match(card('no_goal').textContent,/已达提示线/);
    assert.equal(bar('outside'),null); assert.match(card('outside').textContent,/读数异常/);
    const originalBigInt = window.BigInt;
    window.BigInt = undefined;
    click('#reload'); await ready();
    assert.equal(bar('rate').max,100.5); assert.equal(bar('complete'),null);
    assert.match(card('complete').textContent,/仅显示原始计数/);
    window.BigInt = originalBigInt;
    click('[data-tab=logs]'); await ready();
    assert.match(q('#events').textContent, /第 25 组/);
    assert.match(q('#gap').textContent, /未知/);
    q('#level').value = 'warn'; q('#level').dispatchEvent(new window.Event('change')); await ready();
    assert.match(q('#events').textContent, /警告/);
    click('#pause'); assert.ok(q('#more').disabled);
    click('[data-tab=config]'); await ready();
    // 首页与中途翻页分别发生能力变化时，只重读整批，不短暂退回连接页或重放写入。
    enter('#setting-1', '保持输入');
    const reset = () => new Response(JSON.stringify({ok:false,code:'cursor_reset'}), {status:409});
    const gate = new window.MutationObserver(() => { if (!q('#gate').hidden) errors.push('gate flicker'); });
    gate.observe(q('#gate'),{attributes:true,attributeFilter:['hidden']});
    for (const mode of ['first', 'later', 'changed_version']) {
      const start = calls.length;
      let requests = 0;
      statusOverride = (data, params) => {
        requests++;
        if (mode === 'later' && requests === 1) {
          data.next_cursor = 'status2'; data.items[0].value = '123456789';
          return;
        }
        if (requests === (mode === 'later' ? 2 : 1)) {
          assert.equal(params.get('cursor'), mode === 'later' ? 'status2' : null);
          capVersion += 'x';
          if (mode === 'changed_version') { data.capability_version = capVersion; return; }
          return reset();
        }
        assert.equal(params.get('cursor'), null);
      };
      click('#reload'); await ready(); statusOverride = null;
      assert.equal(calls.slice(start).filter(r => r === 'bootstrap').length,2);
      assert.equal(requests,mode === 'later' ? 3 : 2);
      assert.equal(q('#setting-1').value,'保持输入'); assert.equal(q('#config').hidden,false);
      assert.doesNotMatch(q('#modules').textContent,/123456789/);
      assert.equal(posts.length,0);
    }
    gate.disconnect();
    click('#discard'); await ready();
    enter('#setting-2', '1.5'); click('#preview'); await ready();
    assert.equal(posts.length, 0);
    assert.match(q('#fields').textContent, /步长/);
    click('#discard'); await ready();
    enter('#setting-1', '现场值'); click('#preview'); await ready();
    assert.ok(!q('#save').hidden);
    assert.equal(posts.length, 1);
    assert.equal(posts[0].base.revision, '9007199254740993');
    click('#save'); await ready();
    assert.deepEqual(posts[1], posts[0]); assert.equal(q('#project').textContent, '现场值');
    enter('#setting-1', '仍在编辑'); differentRevision = true;
    click('#reload'); await ready();
    assert.equal(q('#setting-1').value, '仍在编辑');
    assert.match(q('#conflict').textContent, /远端值/); assert.ok(q('#preview').disabled);
    differentRevision = false;
    click('#discard'); await ready();
    click('#fields button'); click('#preview'); await ready();
    assert.equal(posts[2].changes[0].op, 'reset');
    disconnect = true;
    click('#save');
    await wait(() => !q('#gate').hidden, 'expected offline screen');
    assert.equal(q('#fields').textContent, ''); assert.equal(q('#events').textContent, '');
    assert.match(q('#gateMessage').textContent, /结果未知/);
    click('#retry'); await ready();
    assert.match(q('#notice').textContent, /已保存并生效/);
    assert.equal(posts.length, 4);
    assert.ok(calls.some(r => r.startsWith('receipts/')));
    enter('#setting-1', '待核对'); click('#preview'); await ready();
    missingReceipt = true;
    click('#save'); await wait(() => !q('#gate').hidden, 'unknown receipt');
    click('#retry'); await ready();
    assert.match(q('#notice').textContent, /结果未知/);
    assert.equal(posts.length, 6);
    // 持续不稳定时最多重试一次，之后清屏；重取身份时降权则立即失效。
    let resets = 0;
    statusOverride = () => { resets++; return reset(); };
    click('#reload'); await wait(() => !q('#gate').hidden, 'cursor reset limit');
    assert.equal(resets,2); assert.equal(q('#fields').textContent,'');
    statusOverride = null; click('#retry'); await ready();
    statusOverride = () => { role = 'maintainer'; return reset(); };
    click('#reload'); await wait(() => !q('#gate').hidden, 'role');
    statusOverride = null;
    assert.equal(q('#project').textContent, ''); assert.match(q('#gateTitle').textContent,/会话或权限已改变/);
    assert.equal(q('#fields').textContent,''); assert.equal(posts.length,6);
    click('#retry'); await ready();
    click('[data-tab=config]'); await ready();
    enter('#setting-1', '预览'); click('#preview'); await ready();
    assert.match(q('#impact').textContent, /仅预览/); assert.ok(q('#save').hidden);
    role = 'observer';
    click('#reload'); await wait(() => !q('#gate').hidden, 'observer');
    assert.equal(q('#fields').textContent, '');
    const before = calls.length;
    click('#retry'); await ready(); assert.ok(q('[data-tab=config]').hidden);
    assert.ok(!calls.slice(before).includes('config'));
    let resolve;
    late = new Promise(done => { resolve = done; });
    click('#reload');
    await wait(() => calls[calls.length - 1] === 'status', 'status request');
    window.dispatchEvent(new window.Event('offline'));
    resolve(); late = null; await delay(25);
    assert.equal(q('#modules').textContent, '');
    click('#retry'); await ready();
    deny = true; click('#reload'); await wait(() => !q('#gate').hidden, '403');
    assert.equal(q('#project').textContent, ''); assert.equal(q('#modules').textContent, '');
    deny = false; apiVersion = '2.0';
    click('#retry'); await wait(() => q('#gateMessage').textContent.includes('不兼容'), 'version gate');
    assert.deepEqual(errors, []);
    console.log('PASS synthetic DOM: independent progress/threshold, fractional goals, exact uint64/revision, bounded cursor recovery and revocation, paging, fallback, missing sample, logs, validation, preview/commit, conflict, reset, lost reply and missing receipt, permissions, late response, incompatible API');
  } finally {
    if (dom) dom.window.close();
    fixture.kill();
  }
}
test().catch(e => {console.error(e); process.exitCode = 1;});
