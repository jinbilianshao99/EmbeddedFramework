"""职责：通过可选浏览器测试验证合成响应下的界面行为，不替代实际 TLS 或板卡测试。

Run from source: python3 tests/ui_browser.py
Needs Playwright for Python + its Chromium in the test environment only.
Use --serve for a manual loopback-only visual check (no real device or secrets).
"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread
from urllib.parse import urlsplit, parse_qs
import json
import time

UI = Path(__file__).resolve().parents[1] / 'web' / 'ui'
ASSETS = {'/': ('index.html', 'text/html'), '/style.css': ('style.css', 'text/css'),
          '/app.js': ('app.js', 'text/javascript')}
HEADERS = {'Content-Security-Policy': "default-src 'self'; style-src 'self'; script-src 'self';"
           " object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'",
           'Cache-Control': 'no-store'}
LARGE = '18446744073709551614'
BASE = {'generation': 'g1', 'digest': 'd1', 'revision': '9007199254740993'}
METRIC = 'meter.front.output'
GOAL = 'meter.front.target'


# 这是假设备，只为测试提供可重复的数据；不连接终端，不生成真实业务流量。
class Device:
    """Fictitious records with deterministic paging; data lives only in this process."""
    def __init__(self):
        self.role = 'admin'
        self.revision = BASE['revision']
        self.name = '西区监测站'
        self.token = 'temporary'
        self.session = 'local-view'
        self.receipts = {}
        self.preview = None
        self.writes = []
        self.calls = []
        self.deny = False
        self.drop_reply = False
        self.slow = False
        self.version = '1.0'
        self.offline = False
        self.sample = 0
        self.unknown_receipt = False

    def response(self, route, query, body, csrf):
        self.calls.append(route)
        if self.offline:
            return 0, {}
        if self.deny:
            return 403, {}
        base = dict(BASE, revision=self.revision)
        admin = self.role == 'admin'
        reader = self.role != 'observer'
        cursor = query.get('cursor', [''])[0]
        if route == 'bootstrap':
            return 200, dict(display_name=self.name, api_version=self.version, role=self.role,
                             product_id='fixture', device_id='A-0108', demo=True,
                             can_read_config=reader, can_preview=reader, can_commit=admin,
                             writable=admin, reason='read_only_role' if not admin else '',
                             base=base, csrf=self.token, capability_version='caps1', expires_in_s=300)
        if route == 'capabilities':
            return 200, dict(capability_version='caps1', items=[
                dict(id='system.primary', module='system.primary', label='系统资源',
                     description='由设备采样，部分指标可能无法读取。', state='ready', scope='system', metrics=[
                         dict(id='system.primary.load', label='使用率', type='number', widget='number',
                              unit='%', precision=1, stale_ms=6000)])
            ] if cursor else [
                dict(id='meter.front', module='meter.front', label='实时读数',
                     description='只显示此设备当前可用且允许查看的指标。', state='ready', scope='module',
                     metrics=[
                         dict(id=METRIC, label='累计量', type='uint64', widget='progress',
                              unit='次', goal_key=GOAL if reader else '', stale_ms=6000),
                         dict(id='meter.front.speed', label='瞬时速率', type='number', widget='trend',
                              trend=True, unit='次/秒', precision=1, stale_ms=6000),
                         dict(id='meter.front.extra', label='扩展读数', type='number',
                              widget='unsupported', unit='Hz', precision=0, stale_ms=6000)])],
                next_cursor='' if cursor else 'page2')
        if route == 'status':
            self.sample += 1
            seq = self.sample
            response = dict(healthy=True, capability_version='caps1', uptime_ms=2963655, items=[
                dict(id=METRIC, type='uint64', quality='ok', value=LARGE, age_ms=21,
                     sample_revision=str(seq), config_revision=self.revision),
                dict(id='meter.front.speed', type='number', quality='ok', value=22 + (seq * 7) % 5,
                     age_ms=21, sample_revision=str(seq)),
                dict(id='meter.front.extra', type='number', quality='ok', value=5, age_ms=21,
                     sample_revision=str(seq)),
                dict(id='system.primary.load', type='number', quality='waiting', value=None,
                     age_ms=10, sample_revision=str(seq))], next_cursor='')
            if self.slow:
                time.sleep(.65)
            return 200, response
        if route == 'logs':
            level = query.get('level', ['info'])[0]
            module = query.get('module', ['meter.front'])[0]
            return 200, dict(gap=not cursor, dropped=None, items=[] if cursor else [
                dict(seq=str(i), level=level, message='已读取第 ' + str(i) + ' 组数据。',
                     module=module, uptime_ms=i * 250) for i in range(1, 26)], next_cursor='latest')
        if route == 'config' and reader:
            common = dict(unit='', previewable=True, enabled=True, writable=admin, hot=True, group='')
            return 200, dict(base=base, persisted_revision=self.revision, runtime_revision=self.revision,
                             items=[dict(common, key='project.display_name', label='项目名称', type='string',
                                         max_bytes=96, description='只修改界面标题，不影响设备身份。',
                                         value=self.name, default='西区监测站', overridden=self.name != '西区监测站'),
                                    dict(common, key=GOAL, label='展示目标', type='integer', min=1,
                                         max=100000, step=1, value=1000, default=1000, overridden=False)],
                             next_cursor='')
        if body is not None and csrf == self.token and body['base'] == base:
            request_id = body['request_id']
            if route == 'config/validate' and reader:
                self.preview = body
                changes = [dict(key=c['key'], before=self.name,
                                after=c.get('value', '西区监测站'), overridden=c['op'] == 'set')
                           for c in body['changes']]
                return 200, dict(request_id=request_id, base=base, changes=changes, changed=True)
            if route == 'config/commit' and admin and body == self.preview:
                self.writes.append(body)
                self.name = body['changes'][0].get('value', '西区监测站')
                self.revision = str(int(self.revision) + 1)
                result = dict(request_id=request_id, result='applied', runtime_revision=self.revision,
                              committed_revision=self.revision)
                self.receipts[request_id] = result
                return (0, {}) if self.drop_reply else (200, result)
        if route.startswith('receipts/') and not self.unknown_receipt:
            request_id = route.split('/')[-1]
            if request_id in self.receipts:
                return 200, self.receipts[request_id]
        return 404, dict(code='no_record')


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        target = urlsplit(self.path)
        if target.path in ASSETS:
            filename, mime = ASSETS[target.path]
            return self.send_file(200, mime, (UI / filename).read_bytes())
        if not target.path.startswith('/api/v1/'):
            return self.send_error(404)
        body = None
        if self.command == 'POST':
            length = int(self.headers.get('Content-Length', 0))
            if length < 1 or length > 16384:
                return self.send_error(413)
            body = json.loads(self.rfile.read(length))
        device = self.server.device
        status, result = device.response(target.path[8:], parse_qs(target.query), body,
                                         self.headers.get('X-CSRF-Token'))
        if status == 0:
            self.close_connection = True
            return
        result.update(ok=status == 200, auth_version='test1', session=device.session,
                      boot_id='one', trace='fixture')
        self.send_file(status, 'application/json', json.dumps(result).encode())

    do_POST = do_GET

    def send_file(self, status, mime, data):
        self.send_response(status)
        self.send_header('Content-Type', mime + '; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        for key, value in HEADERS.items():
            self.send_header(key, value)
        self.end_headers()
        try:
            self.wfile.write(data)
        except (ConnectionError, TimeoutError):
            pass


# 浏览器只访问测试夹具；不得把测试端口作为生产管理入口。
def browser_test(origin, device):
    from playwright.sync_api import sync_playwright, expect
    with sync_playwright() as p:
        browser = p.chromium.launch()
        context = browser.new_context(viewport={'width': 1240, 'height': 850})
        page = context.new_page()
        errors = []
        page.on('pageerror', lambda e: errors.append(str(e)))
        page.on('request', lambda r: None if r.url.startswith(origin + '/') else errors.append('not local'))
        page.goto(origin)
        q = page.locator
        expect(q('#project')).to_have_text(device.name)
        expect(q('#modules')).to_contain_text(LARGE)
        expect(q('#modules')).to_contain_text('只读')
        q('[data-tab=system]').click()
        expect(q('#resources')).to_contain_text('等待采样')
        q('[data-tab=logs]').click()
        expect(q('#events')).to_contain_text('第 25 组')
        expect(q('#gap')).to_contain_text('未知')
        q('#level').select_option('warn')
        expect(q('#events')).to_contain_text('警告')
        q('#pause').click()
        expect(q('#more')).to_be_disabled()
        q('[data-tab=config]').click()
        q('#setting-1').fill('北区监测站')
        q('#preview').click()
        expect(q('#save')).to_be_visible()
        assert not device.writes
        q('#save').click()
        expect(q('#project')).to_have_text('北区监测站')
        assert len(device.writes) == 1 and device.writes[0] == device.preview
        assert device.writes[0]['base']['revision'] == BASE['revision']
        q('#setting-1').fill('尚未保存')
        device.name, device.revision = '远端名称', '9007199254740995'
        q('#reload').click()
        expect(q('#conflict')).to_contain_text('远端名称')
        expect(q('#setting-1')).to_have_value('尚未保存')
        expect(q('#preview')).to_be_disabled()
        q('#discard').click()
        expect(q('#setting-1')).to_have_value('远端名称')
        device.drop_reply = True
        q('#fields button').first.click()
        q('#preview').click()
        q('#save').click()
        expect(q('#gateMessage')).to_contain_text('结果未知')
        expect(q('#fields')).to_be_empty()
        expect(q('#events')).to_be_empty()
        q('#retry').click()
        expect(q('#notice')).to_contain_text('已保存并生效')
        assert len(device.writes) == 2
        assert any(r.startswith('receipts/') for r in device.calls)
        device.role = 'maintainer'
        q('#reload').click()
        expect(q('#gateTitle')).to_have_text('会话或权限已改变')
        expect(q('#project')).to_be_empty()
        q('#retry').click()
        q('[data-tab=config]').click()
        q('#setting-1').fill('仅预览')
        q('#preview').click()
        expect(q('#impact')).to_contain_text('仅预览')
        expect(q('#save')).to_be_hidden()
        device.role = 'observer'
        page.reload()
        expect(q('#project')).to_have_text(device.name)
        expect(q('[data-tab=config]')).to_be_hidden()
        page.set_viewport_size({'width': 360, 'height': 760})
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        device.slow = True
        with page.expect_request('**/status?*'):
            q('#reload').click()
        context.set_offline(True)
        expect(q('#gate')).to_be_visible()
        page.wait_for_timeout(850)
        expect(q('#modules')).to_be_empty()
        device.slow = False
        context.set_offline(False)
        expect(q('#project')).to_have_text(device.name)
        device.deny = True
        q('#reload').click()
        expect(q('#gateTitle')).to_have_text('会话或权限已改变')
        expect(q('#modules')).to_be_empty()
        device.deny = False
        device.version = '2.0'
        q('#retry').click()
        expect(q('#gateMessage')).to_contain_text('不兼容')
        assert len(device.writes) == 2 and not errors, errors
        print('PASS: real browser + synthetic offline API, not a device or TLS test')
        browser.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--serve', action='store_true')
    args = parser.parse_args()
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as http:
        http.device = Device()
        url = 'http://127.0.0.1:' + str(http.server_port)
        if args.serve:
            print('Synthetic test source:', url, flush=True)
            http.serve_forever()
        else:
            Thread(target=http.serve_forever, daemon=True).start()
            try:
                browser_test(url, http.device)
            finally:
                http.shutdown()
