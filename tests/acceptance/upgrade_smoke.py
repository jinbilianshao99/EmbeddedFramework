"""职责：用新建的临时状态验证原版 0.2.0 / 0.3.0 starter 到 0.3.1 的同定义兼容，不读写实际设备库。"""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from headless import fingerprint, snapshot
from support import ID, NAME, TITLE, check, cli, service


def verify_binary(exe, *versions):
    result = subprocess.run([str(exe), "--help"], timeout=8, check=True, capture_output=True)
    for version in versions:
        if ("Framework " + version + " |").encode() in result.stdout:
            return version
    raise AssertionError("请使用独立构建的原版 {} starter".format(" / ".join(versions)))


def verify_read(exe, data, expected_name, expected_revision):
    # 只读打开不能迁移状态，也不能因升级再次写入默认名。
    files = fingerprint(data)
    view = cli(exe, data, "status")
    check(snapshot(view, ID, expected_name) == expected_revision, "revision changed")
    check(view["overrides"] == {NAME: expected_name}, "site override was lost")
    check(files == fingerprint(data), "read changed storage bytes")
    return view


def verify_web(exe, data, expected_name, expected_revision, tmp):
    # 只读取继承的状态；使用一次性演示身份，不启用在线修改。
    from loopback import Client, choose_port, wait_boot
    source = Path(__file__).resolve().parents[2]
    certs = tmp / "test-pki"
    subprocess.run(["sh", str(source / "tools/gen-demo-tls.sh"), str(certs)],
                   check=True, timeout=40, stdout=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
    before = fingerprint(data)
    port = choose_port()
    with service(exe, data, "--web-demo", str(port), "--tls-dir", str(certs), "--ui-dir",
                 str(source / "web/ui"), "--trust-demo-clock") as proc:
        client = Client(port, certs, "admin")
        boot = wait_boot(proc, client)
        check(boot["can_commit"] is False and boot["product_id"] == ID, "role or identity")
        check(boot["display_name"] == expected_name, "upgrade Web display name")
        check(boot["base"]["revision"] == str(expected_revision), "upgrade Web revision")
        check(client.api("config")["base"] == boot["base"], "upgrade Web snapshot")
    check(fingerprint(data) == before, "read-only Web changed storage bytes")
    print("PASS HTTPS: 0.3.1 双向 TLS 回环只读核对原配置")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("old", type=Path, help="0.2.0 / 0.3.0 无 Web starter")
    parser.add_argument("new", type=Path, help="0.3.1 无 Web starter")
    parser.add_argument("--web", type=Path, help="另测 0.3.1 Web starter；仅回环双向 TLS")
    args = parser.parse_args()
    old, new = args.old.resolve(), args.new.resolve()
    old_version = verify_binary(old, "0.2.0", "0.3.0")
    verify_binary(new, "0.3.1")
    if args.web:
        verify_binary(args.web.resolve(), "0.3.1")
    with tempfile.TemporaryDirectory(prefix="embfw-upgrade-") as folder:
        root = Path(folder)
        data = root / "state"
        label = "保留现场名称"
        init = cli(old, data, "init")
        cli(old, data, "set", "--key", NAME, "--value", label)
        revision = int(init["revision"]) + 1
        manifest = (data / "current.json").read_bytes()
        check(json.loads(manifest)["bundle_id"] == "skeleton-0.2.0", "not an original 0.2 template")
        a = verify_read(old, data, label, revision)
        b = verify_read(new, data, label, revision)
        check(set(a).issubset(b) and set(a["metrics"]).issubset(b["metrics"]), "lost CLI fields")
        print(f"PASS {old_version} → 0.3.1：名称、版本和 CLI 字段保留，首次只读打开未改文件")
        if args.web:
            verify_web(args.web.resolve(), data, label, revision, root)
        before = fingerprint(data)
        cli(new, data, "init", success=False)
        cli(new, data, "status", device="other", success=False)
        cli(new, data, "set", "--key", NAME, "--value", label)
        check(fingerprint(data) == before, "duplicate init, wrong device or no-op mutated files")
        cli(new, data, "set", "--key", NAME, "--value", "第二次修改")
        verify_read(new, data, "第二次修改", revision + 1)
        cli(new, data, "reset", "--key", NAME)
        current = cli(new, data, "status")
        check(snapshot(current, ID, TITLE) == revision + 2 and not current["overrides"], "reset")
        check(manifest == (data / "current.json").read_bytes(), "replaced storage generation")
        print("PASS 复置备和错设备被拒，同值不写；更新及复位各增加一次修订，未换库")


if __name__ == "__main__":
    main()
