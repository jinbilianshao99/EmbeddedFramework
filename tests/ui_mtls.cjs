/* 职责：让 jsdom 使用实际 C++ 双向 TLS 服务返回的资源，验证界面与接口配合。
 * 不绕过 TLS 验证；使用临时证书，不接入真实设备或浏览器。
 * node tests/ui_mtls.cjs <starter> <tools/gen-demo-tls.sh> <web/ui>
 */
'use strict';
const {JSDOM} = require('jsdom');
const {execFileSync, spawn} = require('node:child_process');
const {mkdtempSync, readFileSync, rmSync} = require('node:fs');
const https = require('node:https');
const net = require('node:net');
const path = require('node:path');
const os = require('node:os');
const {once} = require('node:events');
const {setTimeout: delay} = require('node:timers/promises');
const assert = require('node:assert/strict');

async function freePort() {
  const s = net.createServer();
  s.listen(0, '127.0.0.1');
  await once(s, 'listening');
  const port = s.address().port;
  s.close();
  await once(s, 'close');
  return port;
}

function client(url, dir, role) {
  const options = {
    ca: readFileSync(path.join(dir,'ca.crt')),
    key: readFileSync(path.join(dir,role+'.key')),
    cert: readFileSync(path.join(dir,role+'.crt')),
    agent:false,
    timeout:5000
  };
  return (route, args = {}) => new Promise((resolve, reject) => {
    const target = new URL(route,url);
    assert.equal(target.origin,url);
    const headers = {...args.headers};
    if (args.body) {
      headers.Origin = url;
      headers['Content-Length'] = String(Buffer.byteLength(args.body));
    }
    const req = https.request(target, {...options, headers,
      method:args.method || 'GET', signal:args.signal}, res => {
      const chunks = [];
      res.on('data', chunk => chunks.push(chunk));
      res.on('end', () => resolve(new Response(Buffer.concat(chunks), {status:res.statusCode})));
      res.on('error',reject);
    });
    req.on('error',reject);
    req.on('timeout', () => req.destroy(new Error('local demo timed out')));
    req.end(args.body);
  });
}

async function visit(url, product, tls, role, ui) {
  const fetch = client(url, tls, role);
  const asset = async route => {
    const r = await fetch(route);
    assert.equal(r.status, 200);
    const source = await r.text();
    assert.ok(source === readFileSync(path.join(ui,route === '/' ? 'index.html' : route.slice(1)),'utf8'));
    return source;
  };
  const dom = new JSDOM(await asset('/'), {runScripts:'outside-only',url,pretendToBeVisual:true});
  const {window} = dom;
  try {
    await asset('/style.css');
    const errors = [];
    window.addEventListener('error', e => errors.push(e.message));
    window.HTMLElement.prototype.scrollIntoView = () => {};
    Object.assign(window, {TextDecoder, TextEncoder, AbortController, fetch});
    const q = s => window.document.querySelector(s);
    const wait = async () => {
      for (let i = 0; i < 200; i++) {
        if (!q('#views').hidden && !q('#reload').disabled) return;
        if (!q('#retry').hidden) break;
        await delay(20);
      }
      throw Error('not ready: '+q('#gateMessage').textContent);
    };
    window.eval(await asset('/app.js'));
    await wait();
    assert.equal(q('#project').textContent, product);
    assert.ok(q('#modules .metric'));
    assert.ok(q('#resources .metric'));
    q('[data-tab=logs]').click();
    await wait();
    assert.ok(q('#events').textContent.length);
    if (role === 'observer') {
      assert.ok(q('[data-tab=config]').hidden);
    } else {
      q('[data-tab=config]').click();
      await wait();
      const row = Array.from(window.document.querySelectorAll('.field'))
        .find(e => e.querySelector('.mono').textContent === 'project.display_name');
      const input = row.querySelector('input');
      input.value = '测试通信项目';
      input.dispatchEvent(new window.Event('input'));
      assert.ok(!q('#preview').disabled);
      q('#preview').click();
      await wait();
      assert.equal(q('#review').hidden, false, q('#feedback').textContent);
      assert.equal(q('#save').hidden, role !== 'admin');
      if (role === 'admin') {
        q('#save').click();
        await wait();
        assert.equal(q('#project').textContent, '测试通信项目');
        assert.match(q('#notice').textContent, /已保存并生效/);
      }
    }
    assert.deepEqual(errors, []);
    console.log('PASS jsdom + mTLS:',product,role);
  } finally { window.close(); }
}
async function run(exe, product, dir, tls, ui) {
  const state = path.join(dir, 'test-' + path.basename(exe));
  const common = ['--state', state, '--device', 'demo001'];
  execFileSync(exe,['init',...common],{stdio:'pipe', timeout:10000});
  const port = await freePort();
  const proc = spawn(exe, ['run', ...common, '--web-demo',String(port),'--ui-dir',ui,
    '--tls-dir',tls,'--allow-demo-write','--trust-demo-clock'], {stdio:['ignore','pipe','inherit']});
  const stopped = once(proc,'exit');
  const timer = setTimeout(() => proc.kill('SIGKILL'), 30000);
  try {
    const origin = 'https://127.0.0.1:'+port;
    const fetch = client(origin,tls,'observer');
    for (let i=0; i<80; ++i) {
      try {
        const r = await fetch('/api/v1/bootstrap');
        assert.equal(r.status, 200);
        break;
      } catch (e) {
        if (proc.exitCode !== null || e.code !== 'ECONNREFUSED' || i === 79) throw e;
        await delay(40);
      }
    }
    for (const role of ['observer','maintainer','admin']) await visit(origin,product,tls,role,ui);
  } finally {
    proc.kill('SIGTERM');
    const [code] = await stopped;
    clearTimeout(timer);
    assert.equal(code,0);
  }
  const result = JSON.parse(execFileSync(exe,['status',...common],{timeout:10000,encoding:'utf8'}));
  assert.equal(result.display_name,'测试通信项目');
  console.log('PASS persisted project name after restart:',product);
}

async function main() {
  assert.equal(process.argv.length,5,'expected starter gen-demo-tls.sh ui');
  const [a,issuer,ui] = process.argv.slice(2).map(p => path.resolve(p));
  const dir = mkdtempSync(path.join(os.tmpdir(), 'embfw-ui-'));
  try {
    const tls = path.join(dir,'tls');
    execFileSync('sh',[issuer,tls],{stdio:'pipe', timeout:30000});
    await run(a,'通信项目',dir,tls,ui);
  } finally { rmSync(dir,{recursive:true,force:true}); }
}
main().catch(e => {console.error(e); process.exitCode = 1;});
