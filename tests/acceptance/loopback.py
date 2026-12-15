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
        hashes = run_product(args.starter.resolve(), ID, TITLE, root, tls_dir, args.ui.resolve())
        print("PASS served UI SHA-256:", json.dumps(hashes, sort_keys=True))


if __name__ == "__main__":
    main()
