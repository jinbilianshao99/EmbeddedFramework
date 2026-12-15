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
    click('[data-tab=logs]'); await ready();
    assert.match(q('#events').textContent, /第 25 组/);
    assert.match(q('#gap').textContent, /未知/);
    q('#level').value = 'warn'; q('#level').dispatchEvent(new window.Event('change')); await ready();
    assert.match(q('#events').textContent, /警告/);
    click('#pause'); assert.ok(q('#more').disabled);
    click('[data-tab=config]'); await ready();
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
    role = 'maintainer';
    click('#reload'); await wait(() => !q('#gate').hidden, 'role');
    assert.equal(q('#project').textContent, '');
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
    console.log('PASS synthetic DOM: paging, exact uint64/revision, fallback, missing sample, logs, validation, preview/commit, conflict, reset, lost reply and missing receipt, permissions, late response, incompatible API');
  } finally {
    if (dom) dom.window.close();
    fixture.kill();
  }
}
test().catch(e => {console.error(e); process.exitCode = 1;});
