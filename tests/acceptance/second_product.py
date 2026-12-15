"""职责：在临时副本派生第二工程并比较输入摘要，不改调用者的源码或设备状态。

Only copies the template in products/, updates its ID/title and selects it via
CMake. The first build freezes the shared code/assets by digest. The second
binary must reject the first state directory. Omit --web to also prove that
the Web source directory can be left out entirely.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import sys

from headless import fingerprint, run_product
from support import ID, TITLE, check, cli, sha256


CUSTOM = "my_link"
CUSTOM_TITLE = "自定义通信项目"


def inventory(root):
    return {p.relative_to(root).as_posix(): sha256(p)
            for p in sorted(root.rglob("*")) if p.is_file()}


def assemble(source, target, web):
    # 仅纳入公共构建输入，不复制用户状态、构建产物及其他产品。
    for name in ("CMakeLists.txt", "cmake", "app", "sdk", "runtime", "services",
                 "modules", "boards", "adapters", "vendor", "products/starter", "tools/new_project.py", "web"):
        if name == "web" and not web:
            continue
        src, dst = source / name, target / name
        if src.is_dir():
            shutil.copytree(src, dst)
        elif src.is_file():
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)


def build(src, output, options, target):
    subprocess.run(["cmake", "-S", str(src), "-B", str(output), "-DBUILD_TESTING=OFF",
                    "-DEMBFW_WEB=" + ("ON" if options.web else "OFF"),
                    "-DEMBFW_PRODUCTS=" + target], check=True)
    subprocess.run(["cmake", "--build", str(output), "--parallel", str(options.jobs),
                    "--target", target], check=True)


def copy_template(src):
    command = [sys.executable, "-B", str(src / "tools/new_project.py"), CUSTOM, CUSTOM_TITLE]
    subprocess.run(command, cwd=src, check=True, timeout=15)
    # 重复调用生成器不能覆盖已存在的工程。
    dest = src / "products" / CUSTOM
    first = inventory(dest)
    collision = subprocess.run(command[:-1] + ["不得覆盖"], cwd=src, capture_output=True, timeout=15)
    check(collision.returncode > 0 and inventory(dest) == first, "replaced existing project")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--web", action="store_true", help="also test shared Web resources on loopback")
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    source = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="embfw-copy-") as tmp:
        work = Path(tmp)
        src, out = work / "src", work / "build"
        src.mkdir()
        assemble(source, src, args.web)
        build(src, out, args, ID)
        original = work / "original-binary"
        shutil.copy2(out / ID, original)
        run_product(original, ID, TITLE, work)
        before = inventory(src)
        digest = hashlib.sha256(json.dumps(before, sort_keys=True).encode()).hexdigest()
        print("Frozen starter inputs: {}, SHA-256: {}".format(len(before), digest), flush=True)

        copy_template(src)
        build(src, out, args, CUSTOM)
        after = inventory(src)
        added = sorted(set(after) - set(before))
        check(added and all(k.startswith("products/" + CUSTOM + "/") for k in added), "unexpected files")
        check(all(after.get(k) == v for k, v in before.items()), "original inputs changed")
        print("PASS unchanged frozen inputs, added only: " + ", ".join(added), flush=True)
        custom = out / CUSTOM
        run_product(custom, CUSTOM, CUSTOM_TITLE, work)
        for binary, state in [(original, work / CUSTOM), (custom, work / ID)]:
            previous = fingerprint(state)
            cli(binary, state, "status", success=False)
            cli(binary, state, "init", success=False)
            check(fingerprint(state) == previous, "different product touched existing state")
        print("PASS both product IDs reject each other's SQLite state")

        if args.web:
            from loopback import run_product as run_mtls
            tls = work / "tls"
            subprocess.run(["sh", str(source / "tools/gen-demo-tls.sh"), str(tls)],
                           timeout=40, check=True, stdout=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
            web_state = work / "state-web"
            web_state.mkdir()
            ui = src / "web" / "ui"
            first = run_mtls(original, ID, TITLE, web_state, tls, ui)
            second = run_mtls(custom, CUSTOM, CUSTOM_TITLE, web_state, tls, ui)
            check(first == second, "Web resources differ across products")
            print("PASS identical TLS-served UI SHA-256:", json.dumps(first, sort_keys=True))


if __name__ == "__main__":
    main()
