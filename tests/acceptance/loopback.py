"""职责：用临时证书对原始模板和派生工程执行本机双向 TLS 入口验收。

Usage: python3 loopback.py <starter> <tools/gen-demo-tls.sh> <web/ui>
Requires the explicit demo Web build, openssl and a Python with ssl support.
No pre-existing device state or credential files are used or modified.
"""
import argparse
import hashlib
import http.client
import json
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import time
import urllib.parse
import uuid

from support import DEVICE, NAME, ID, TITLE, LINK, missing_link, check, cli, frame, service, sha256

LOOPBACK = "127.0.0.1"
API = "/api/v1/"


def choose_port():
    with socket.socket() as s:
        s.bind((LOOPBACK, 0))
        return s.getsockname()[1]


class Client:
    def __init__(self, port, tls_dir, role):
        self.port, self.role = port, role
        self.context = ssl.create_default_context(cafile=str(tls_dir / "ca.crt"))
        # 在旧 Python 也主动启用严格校验，不依赖解释器的默认策略。
        if hasattr(ssl, "VERIFY_X509_STRICT"):
            self.context.verify_flags |= ssl.VERIFY_X509_STRICT
        self.context.load_cert_chain(str(tls_dir / (role + ".crt")), str(tls_dir / (role + ".key")))
        self.token = ""

    def exchange(self, path, status=200, body=None):
        headers = {}
        method = "GET"
        if body is not None:
            method = "POST"
            headers = {"Content-Type": "application/json", "X-CSRF-Token": self.token,
                       "Origin": "https://{}:{}".format(LOOPBACK, self.port)}
            body = json.dumps(body, ensure_ascii=False).encode()
        conn = http.client.HTTPSConnection(LOOPBACK, self.port, context=self.context, timeout=6)
        try:
            conn.request(method, path, body=body, headers=headers)
            reply = conn.getresponse()
            payload = reply.read(1024 * 1024)
            check(reply.status == status, "{} {} {}: expected {}, got {}".format(
                self.role, method, path.split("?")[0], status, reply.status))
            if path.startswith(API):
                check("no-store" in reply.getheader("Cache-Control", "").lower(), "API response cacheability")
                check(len(payload) <= 65536, "API page size")
            else:
                check(payload, "empty asset " + path)
            return payload
        finally:
            conn.close()

    def api(self, route, status=200, body=None):
        data = json.loads(self.exchange(API + route, status, body))
        check(data["ok"] is (status == 200) and data.get("trace"), "wrong response envelope for " + route)
        if status != 200:
            check(data.get("code"), "missing structured error")
        return data

    def bootstrap(self):
        data = self.api("bootstrap")
        check(data["role"] == self.role and data["device_id"] == DEVICE, "role/device mismatch")
        check(data["demo"] is True and data["api_version"].split(".")[0] == "1", "expected demo API v1")
        self.token = data["csrf"]
        return data

    def pages(self, route, limit=1):
        cursor, seen, values = "", set(), []
        for _ in range(128):
            params = {"limit": limit}
            if cursor:
                params["cursor"] = cursor
            page = self.api(route + "?" + urllib.parse.urlencode(params))
            check(len(page["items"]) <= limit, route + " limit")
            values.extend(page["items"])
            cursor = page["next_cursor"]
            if not cursor:
                return values
            check(cursor not in seen, route + " pagination not advancing")
            seen.add(cursor)
        raise AssertionError(route + " pagination did not finish")


def wait_boot(proc, client):
    deadline = time.monotonic() + 8
    while proc.poll() is None:
        try:
            return client.bootstrap()
        except ConnectionRefusedError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)
    raise AssertionError("Demo service stopped before bootstrap: {!r}".format(proc.stderr.read(300)))


def mutation(base, key, value):
    return {"base": base, "request_id": str(uuid.uuid4()),
            "changes": [{"op": "set", "key": key, "value": value}]}


def receipt_route(request):
    return "receipts/{}?{}".format(
        request["request_id"], urllib.parse.urlencode({"generation": request["base"]["generation"]}))


def verify_certificates(tls_dir):
    """验证证书链、服务 IP 和客户端用途；不修改系统信任库。"""
    for name in ["server", "observer", "maintainer", "admin"]:
        purpose = ["-purpose", "sslserver", "-verify_ip", LOOPBACK] if name == "server" else [
            "-purpose", "sslclient"]
        subprocess.run(["openssl", "verify", "-x509_strict", "-CAfile", "ca.crt", *purpose,
                        name + ".crt"], cwd=tls_dir, check=True, timeout=10)


def check_preview_framing(client, request):
    """同一份正常预览分别合并发送、跨记录发送；服务端只消费已解析的头。"""
    payload = json.dumps(request, ensure_ascii=False).encode()
    authority = "{}:{}".format(LOOPBACK, client.port)
    head = ("POST /api/v1/config/validate HTTP/1.1\r\n"
            "Host: {0}\r\nOrigin: https://{0}\r\nX-CSRF-Token: {1}\r\n"
            "Content-Type: application/json\r\nContent-Length: {2}\r\n"
            "X-Client-Detail: ").format(authority, client.token, len(payload)).encode()
    # 第二次将结束符拆在两个 TLS 记录之间；第三次恰在 8 KiB 上限结束。
    for size, split in [(1026, False), (2050, True), (8192, False)]:
        header = head + b"a" * (size - len(head) - 4) + b"\r\n\r\n"
        check(len(header) == size, "unexpected preview header size")
        with socket.create_connection((LOOPBACK, client.port), timeout=6) as conn:
            with client.context.wrap_socket(conn, server_hostname=LOOPBACK) as secure:
                if split:
                    secure.sendall(header[:-1])
                    secure.sendall(header[-1:] + payload[:8])
                    secure.sendall(payload[8:])
                else:
                    secure.sendall(header + payload)
                with http.client.HTTPResponse(secure) as response:
                    response.begin()
                    check(response.status == 200 and json.loads(response.read())["changed"],
                          "normal preview lost across TLS record/window boundary")
    print("PASS preview with coalesced/split TLS records and full 8 KiB headers")


def run_product(exe, product, title, root, tls_dir, ui_dir):
    field, default, changed, invalid = NAME, title, "东区 · " + title, ""
    state = root / product
    cli(exe, state, "init")
    port = choose_port()
    args = ["--web-demo", str(port), "--tls-dir", str(tls_dir), "--ui-dir", str(ui_dir)]
    # 演示所需的显式时钟确认不能代替目标板可信时间和身份置备。
    cli(exe, state, "run", *args, success=False)
    args.append("--trust-demo-clock")
    with service(exe, state, *args) as proc:
        admin = Client(port, tls_dir, "admin")
        first = wait_boot(proc, admin)
        check(first["can_commit"] is False, "write not disabled by default")
        check(first["display_name"] == title, "wrong factory title")
        admin.api("config/commit", 403, mutation(first["base"], field, changed))
        check(frame(proc)["web"] is True, "CLI web flag")
    print("PASS", product, "requires demo clock; write disabled by default")

    site = changed
    with service(exe, state, *args, "--allow-demo-write") as proc:
        admin, observer, maintainer = [
            Client(port, tls_dir, role) for role in ["admin", "observer", "maintainer"]]
        boot = wait_boot(proc, admin)
        check(boot["boot_id"] != first["boot_id"], "boot ID not refreshed")
        check(boot["product_id"] == product and boot["base"] == first["base"], "bootstrap identity")
        check(boot["can_commit"] is True and boot["writable"] is True, "explicit demo writes not enabled")
        seen_assets = {}
        for asset in ["index.html", "app.js", "style.css"]:
            payload = admin.exchange("/" if asset == "index.html" else "/" + asset)
            seen_assets[asset] = hashlib.sha256(payload).hexdigest()
            check(seen_assets[asset] == sha256(ui_dir / asset), "static resource differs " + asset)
        modules = admin.pages("capabilities")
        caps = [m["module"] for m in modules]
        check("link.main" in caps and "system.main" in caps, "expected product and Linux modules")
        check(len(set(caps)) == len(caps), "duplicate capabilities")
        metrics = admin.pages("status", limit=2)
        check(len({m["id"] for m in metrics}) == len(metrics), "duplicate metrics")
        missing_link(next(m for m in metrics if m["id"] == LINK))
        for m in metrics:
            if m["type"] == "uint64" and m["value"] is not None:
                check(isinstance(m["value"], str) and m["value"].isdigit(), "64-bit counter formatting")
        cfg = admin.pages("config")
        by_key = {v["key"]: v for v in cfg}
        check(len(by_key) == len(cfg) == 1 and by_key[field]["value"] == default, "config default")
        check(by_key[NAME]["value"] == title, "name field")
        log_page = admin.api("logs?limit=1")
        check(len(log_page["items"]) == 1 and log_page["next_cursor"], "first log page")
        log_next = admin.api("logs?" + urllib.parse.urlencode(
            {"limit": 1, "cursor": log_page["next_cursor"]}))
        if log_next["items"]:
            old, new = log_page["items"][0], log_next["items"][0]
            check((old["module"], old["seq"]) != (new["module"], new["seq"]), "duplicate log")
        print("PASS", product, "mTLS, static resources, capabilities/status/config pages and logs")

        view = observer.bootstrap()
        check(not view["can_read_config"] and not view["can_preview"] and not view["can_commit"], "observer grants")
        observer.api("status")
        observer.api("logs")
        observer.api("config", 403)
        review = maintainer.bootstrap()
        check(review["can_read_config"] and review["can_preview"] and not review["can_commit"], "maintainer grants")
        preview = mutation(review["base"], field, changed)
        check_preview_framing(maintainer, preview)
        check(maintainer.api("config/validate", body=preview)["changed"], "preview diff")
        maintainer.api("config/commit", 403, preview)
        bad = mutation(boot["base"], field, invalid)
        admin.api("config/validate", 422, bad)
        check(admin.api("config")["base"] == boot["base"], "preview changed state")
        print("PASS", product, "read/preview/commit roles and invalid field")

        update = mutation(boot["base"], field, changed)
        mixed = mutation(boot["base"], NAME, site)
        mixed["changes"].append({"op": "set", "key": LINK, "value": True})
        admin.api("config/commit", 422, mixed)
        check(admin.bootstrap()["base"] == boot["base"], "invalid batch changed state")
        check(admin.api("config/validate", body=update)["changed"], "expected diff")
        admin.api(receipt_route(update), 404)
        applied = admin.api("config/commit", body=update)
        check(applied["result"] == "applied" and applied["changed"], "commit outcome")
        check(applied["committed_revision"] == applied["runtime_revision"], "live/persisted mismatch")
        check(int(applied["committed_revision"]) == int(boot["base"]["revision"]) + 1, "atomic revision")
        replay = admin.api("config/commit", body=update)
        check(replay["replayed"] is True and replay["operation_id"] == applied["operation_id"], "idempotency")
        receipt = admin.api(receipt_route(update))
        check(receipt["operation_id"] == applied["operation_id"], "read receipt")
        admin.api("config/commit", 409, mutation(boot["base"], field, default))
        now = admin.bootstrap()
        check(now["display_name"] == site, "online title update")
        nothing = mutation(now["base"], field, changed)
        check(admin.api("config/commit", body=nothing)["result"] == "no_change", "empty change")
        admin.api(receipt_route(nothing), 404)
        check(admin.api("config")["base"] == now["base"], "no-change bumped revision")
    persisted = cli(exe, state, "status")
    check(persisted["display_name"] == site and persisted["values"][field] == changed, "lost Web edit")
    check(persisted["revision"] == applied["committed_revision"], "unexpected extra revision")
    print("PASS", product, "batch, replay, stale baseline, no-op, receipt and CLI restart")
    return seen_assets


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ["starter", "issuer", "ui"]:
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="embfw-mtls-") as tmp:
        root = Path(tmp)
        tls_dir = root / "tls"
        subprocess.run(["sh", str(args.issuer.resolve()), str(tls_dir)],
                       timeout=40, check=True, stdout=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
        verify_certificates(tls_dir)
        hashes = run_product(args.starter.resolve(), ID, TITLE, root, tls_dir, args.ui.resolve())
        print("PASS served UI SHA-256:", json.dumps(hashes, sort_keys=True))


if __name__ == "__main__":
    main()
