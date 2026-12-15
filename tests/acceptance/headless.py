"""职责：通过真实 CLI 复验初装、SQLite 身份和重启、未接线语义、互斥与退出。"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from support import DEVICE, NAME, ID, TITLE, LINK, missing_link, check, cli, frame, service, sha256


def fingerprint(root):
    return {p.relative_to(root): sha256(p) for p in root.rglob("*") if p.is_file()}


def snapshot(data, product, name):
    check(data["product_id"] == product and data["device_id"] == DEVICE, "identity")
    check(data["web"] is False, "Web should be off")
    check(data["simulation"] is False, "template must not generate simulated data")
    check(data["display_name"] == name and data["values"] == {NAME: name}, "display name and scope")
    check(isinstance(data["revision"], str) and data["revision"].isdigit(), "revision encoding")
    metrics = data["metrics"]
    check("system.main.uptime_s" in metrics, "missing built-in Linux status")
    missing_link(metrics[LINK])
    return int(data["revision"])


def no_live_socket(proc):
    # 只观察子进程在采样时的描述符，不等同于全程跟踪网络调用。
    fds = Path("/proc") / str(proc.pid) / "fd"
    if not fds.is_dir():
        print("NOT RUN process descriptor inspection unavailable")
        return
    for fd in fds.iterdir():
        try:
            target = os.readlink(fd)
        except FileNotFoundError:
            continue
        check(not target.startswith("socket:["), "default template owns a socket")
    print("PASS no socket descriptor at sample time")


def run_product(exe, product, label, root):
    directory = root / product
    call = lambda *argv, **kw: cli(exe, directory, *argv, **kw)
    read = lambda name: snapshot(call("status"), product, name)
    call("status", success=False)
    check(not directory.exists() or not list(directory.rglob("*.db")), "ordinary open created a database")
    provision = call("init")
    check(provision["product_id"] == product and provision["device_id"] == DEVICE and
          provision["display_name"] == label, "provisioned identity")
    check((directory.stat().st_mode & 0o077) == 0, "state directory not private")
    initial = fingerprint(directory)
    check(any(p.suffix == ".db" for p in initial), "no persistent SQLite file")
    r0 = read(label)
    check(read(label) == r0, "read-only restart changed revision")
    call("init", success=False)
    call("status", device="demo002", success=False)
    check(fingerprint(directory) == initial, "read or identity error modified store bytes")
    print("PASS", product, "provision, identity, restart, unconfigured link unknown")

    for key, value in [(NAME, "  "), (NAME, "名" * 33), ("project.unknown", "1"), (LINK, "true")]:
        call("set", "--key", key, "--value", value, success=False)
    check(read(label) == r0 and fingerprint(directory) == initial, "rejected input was persisted")
    # 值等于默认值仍可能代表明确覆盖；重复提交同一覆盖才是真正的无变化。
    call("set", "--key", NAME, "--value", label)
    r1 = read(label)
    check(r1 == r0 + 1, "pinning a default is an explicit site override")
    pinned = fingerprint(directory)
    call("set", "--key", NAME, "--value", label)
    check(read(label) == r1 and fingerprint(directory) == pinned, "repeated pin rewrote state")
    call("set", "--key", NAME, "--value", "名" * 32)
    check(read("名" * 32) == r1 + 1, "96-byte name")
    site = "东区 · " + label
    call("set", "--key", NAME, "--value", site)
    check(read(site) == r1 + 2, "site configuration did not survive restart")
    print("PASS", product, "input bounds, pin/no-op, title persistence without ID change")

    with service(exe, directory) as proc:
        first = frame(proc)
        check(snapshot(first, product, site) == r1 + 2, "run reads a different snapshot")
        no_live_socket(proc)
        call("set", "--key", NAME, "--value", "另一进程", success=False)
        nxt = frame(proc)
        check(snapshot(nxt, product, site) == r1 + 2, "second writer affected service")
        check(nxt["uptime_ms"] > first["uptime_ms"], "runtime clock did not advance")
        no_live_socket(proc)
    call("reset", "--key", NAME)
    check(read(label) == r1 + 3, "release lock or restore name")
    print("PASS", product, "exclusive owner, clock, missing link, SIGTERM and defaults")

    # 只对临时副本修改权限；特权账户可能绕过权限位，不能将这种情况算作通过。
    readonly = root / ("readonly-" + product)
    shutil.copytree(directory, readonly)
    paths = [readonly, *readonly.rglob("*")]
    try:
        for path in paths:
            path.chmod(0o500 if path.is_dir() else 0o400)
        if os.geteuid() == 0 or any(os.access(p, os.W_OK) for p in paths):
            print("NOT RUN", product, "effective identity can override ordinary file permissions")
        else:
            before = fingerprint(readonly)
            view = cli(exe, readonly, "status")
            snapshot(view, product, label)
            check(view["writable"] is False, "read-only snapshot flagged as writable")
            cli(exe, readonly, "set", "--key", NAME, "--value", "不应保存", success=False)
            check(fingerprint(readonly) == before, "read-only copy changed")
            print("PASS", product, "non-root permission-limited read, failed write, unchanged files")
    finally:
        for path in paths:
            path.chmod(0o700 if path.is_dir() else 0o600)

    # 缺失数据库场景只用停服副本，绝不改动运行中的数据库。
    partial = root / ("missing-" + product)
    shutil.copytree(directory, partial, ignore=shutil.ignore_patterns("*.db"))
    before = fingerprint(partial)
    cli(exe, partial, "status", success=False)
    cli(exe, partial, "init", success=False)
    check(fingerprint(partial) == before, "incomplete provision was silently re-created")
    print("PASS", product, "incomplete state is not an unprovisioned device")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("starter", type=Path)
    parser.add_argument("--web-built", action="store_true", help="Web compiled, not enabled")
    args = parser.parse_args()
    exe = args.starter.resolve()
    if not args.web_built:
        if shutil.which("readelf"):
            dynamic = subprocess.check_output(["readelf", "-d", str(exe)], timeout=5)
            check(b"libssl.so" not in dynamic and b"libcrypto.so" not in dynamic, "TLS linkage: " + str(exe))
            print("PASS no direct OpenSSL dynamic dependencies")
        else:
            print("NOT RUN readelf unavailable")
    with tempfile.TemporaryDirectory(prefix="embfw-e2e-") as tmp:
        run_product(exe, ID, TITLE, Path(tmp))


if __name__ == "__main__":
    main()
