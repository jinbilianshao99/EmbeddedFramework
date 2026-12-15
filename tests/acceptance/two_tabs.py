"""职责：让两名客户端以同一演示管理员身份修改同一版本，核对冲突、回执和重启后的值。

Usage: python3 two_tabs.py <starter> <tools/gen-demo-tls.sh> <web/ui>
本测试检查并发提交的一致性，不用于推算板卡吞吐量，也不需要真实浏览器。
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
from pathlib import Path
import subprocess
import tempfile
from threading import Barrier

from loopback import Client, LOOPBACK, choose_port, mutation, receipt_route, wait_boot
from support import NAME, check, cli, service


def submit(tab, edit, barrier):
    conn = http.client.HTTPSConnection(LOOPBACK, tab.port, context=tab.context, timeout=5)
    try:
        conn.connect()
        barrier.wait(timeout=5)
        headers = {
            "Content-Type": "application/json",
            "X-CSRF-Token": tab.token,
            "Origin": "https://{}:{}".format(LOOPBACK, tab.port),
        }
        conn.request("POST", "/api/v1/config/commit", body=json.dumps(edit).encode(), headers=headers)
        reply = conn.getresponse()
        return reply.status, json.loads(reply.read())
    finally:
        conn.close()


def run(product, exe, ui, root, tls):
    state = root / product
    cli(exe, state, "init")
    port = choose_port()
    options = ["--web-demo", str(port), "--tls-dir", str(tls), "--ui-dir", str(ui),
               "--trust-demo-clock", "--allow-demo-write"]
    with service(exe, state, *options) as proc, ThreadPoolExecutor(max_workers=2) as pool:
        tabs = [Client(port, tls, "admin") for _ in range(2)]
        current = wait_boot(proc, tabs[0])
        check(current["base"] == tabs[1].bootstrap()["base"], "different initial snapshots")
        for i in range(8):
            barrier = Barrier(2)
            edits = [mutation(current["base"], NAME, "班组{}-{}".format(i, j)) for j in range(2)]
            tasks = [pool.submit(submit, tabs[j], edits[j], barrier) for j in range(2)]
            replies = [task.result() for task in tasks]
            statuses = [status for status, _ in replies]
            check(sorted(statuses) == [200, 409], "expected success and conflict, got " + str(statuses))
            winner = statuses.index(200)
            check(replies[winner][1]["result"] == "applied", "winner did not commit")
            tabs[0].api(receipt_route(edits[winner]))
            tabs[1].api(receipt_route(edits[1 - winner]), 404)
            nxt = tabs[0].bootstrap()
            check(int(nxt["base"]["revision"]) == int(current["base"]["revision"]) + 1, "revision count")
            check(nxt["display_name"] == edits[winner]["changes"][0]["value"], "wrong winner persisted")
            current = nxt
    after = cli(exe, state, "status")
    check(after["revision"] == current["base"]["revision"] and
          after["display_name"] == current["display_name"], "restart readback mismatch")
    print("PASS", product, "8 concurrent pairs: 8 applied, 8 conflicts, only winning receipts, restart")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ["starter", "issuer", "ui"]:
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="embfw-edits-") as temp:
        root = Path(temp)
        tls = root / "tls"
        subprocess.run(["sh", str(args.issuer.resolve()), str(tls)], check=True, timeout=40,
                       stdout=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
        run("starter", args.starter.resolve(), args.ui.resolve(), root, tls)


if __name__ == "__main__":
    main()
