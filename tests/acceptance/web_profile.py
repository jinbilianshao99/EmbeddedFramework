"""职责：验证本机双向 TLS 演示的静态资源配套、角色范围与授权切换行为。"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
from urllib.parse import urlencode

from loopback import Client, choose_port, mutation, wait_boot
from support import NAME, check, cli, service


def run(exe, issuer, ui, temp):
    state, tls = temp / "state", temp / "tls"
    cli(exe, state, "init")
    subprocess.run(["sh", str(issuer), str(tls)], check=True, timeout=30,
                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
    check(not (tls / "ca.key").exists(), "test CA key not discarded")
    port = choose_port()
    args = ["--web-demo", str(port), "--tls-dir", str(tls),
            "--allow-demo-write", "--trust-demo-clock", "--ui-dir"]
    # 只修改临时副本；错版的前端资源不得和当前程序配套启动。
    wrong_ui = temp / "old-ui"
    shutil.copytree(ui, wrong_ui)
    with (wrong_ui / "style.css").open("a", encoding="utf8") as output:
        output.write("\n/* old bundle */\n")
    cli(exe, state, "run", *args, str(wrong_ui), "--samples", "1", success=False)
    print("PASS mismatched static bundle blocked")

    acl = tls / "acl.txt"
    original = acl.read_text(encoding="ascii").replace(
        "demo-observer observer", "demo-observer observer system.main")
    acl.write_text(original, encoding="ascii")
    with service(exe, state, *args, str(ui)) as proc:
        admin = Client(port, tls, "admin")
        boot = wait_boot(proc, admin)
        observer = Client(port, tls, "observer")
        view = observer.bootstrap()
        check("base" not in view, "configuration token exposed")
        check([cap["module"] for cap in observer.pages("capabilities")] == ["system.main"],
              "observation scope not applied to capability definitions")
        readings = observer.pages("status")
        check(readings and all(r["module"] == "system.main" for r in readings),
              "observation scope not applied to metrics")
        records = observer.api("logs")["items"]
        check(all(row["module"] == "system.main" for row in records), "log scope not applied")
        print("PASS restricted observer: per-instance capabilities, status and logs")
        reviewer = Client(port, tls, "maintainer")
        second = reviewer.bootstrap()
        check(second["session"] != boot["session"], "same session for two operators")
        check(admin.bootstrap()["session"] == boot["session"], "unstable session across requests")
        page = admin.api("capabilities?limit=1")
        check(page["next_cursor"], "expected next page")
        next_page = "capabilities?" + urlencode({"cursor": page["next_cursor"]})
        reviewer.api(next_page, 409)
        edit = mutation(boot["base"], NAME, "离线工作台")
        admin.api("config/commit", body=edit)
        prior = mutation(boot["base"], NAME, "旧页面")
        admin.api("config/commit", 409, prior)
        check(admin.bootstrap()["display_name"] == "离线工作台", "new title not applied")
        print("PASS distinct mTLS sessions, foreign cursor and stale update rejected")
        # 只改临时测试目录。撤权被检测到后，即使恢复旧文件也需要重启服务。
        acl.write_text(original.replace("demo-admin admin", "demo-admin observer"), encoding="ascii")
        check(admin.api("bootstrap", 403)["code"] == "authority_changed", "old session accepted")
        acl.write_text(original, encoding="ascii")
        admin.api("bootstrap", 403)

    with service(exe, state, *args, str(ui)) as proc:
        fresh = Client(port, tls, "admin")
        after = wait_boot(proc, fresh)
        check(all(boot[k] != after[k] for k in ("boot_id", "auth_version", "session")),
              "stale session after restart")
        check(after["display_name"] == "离线工作台", "lost title across authority change")
    print("PASS ACL change latched closed; restart established new session")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("starter", "issuer", "ui"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="embfw-grants-") as tmp:
        run(args.starter.resolve(), args.issuer.resolve(), args.ui.resolve(), Path(tmp))


if __name__ == "__main__":
    main()
