#!/usr/bin/env python3
"""职责：在临时副本中编译《开发教程》的原始代码块，核对配置、采样与重启行为。

不用产品数据库，不连接网络，不执行文档里的 shell；只在本机的可信源码包中运行。
"""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def expect(ok, hint):
    # 不能依赖 assert：有人会用 python -O 运行脚本。
    if not ok:
        raise RuntimeError(hint)


def snippet(document, name):
    pattern = r"<!-- tutorial:" + name + r" -->\n```cpp\n(.*?)\n```"
    blocks = re.findall(pattern, document, re.S)
    expect(len(blocks) == 1, "请核对教程代码块：" + name)
    return blocks[0] + "\n"


def prepare(root, source):
    # 只取受控源码和默认模板；不复制调用者的产品目录、状态、构建产物或证书。
    source.mkdir()
    for folder in ("app", "adapters", "runtime", "services", "sdk", "cmake", "vendor", "products/starter"):
        shutil.copytree(root / folder, source / folder)
    shutil.copyfile(root / "CMakeLists.txt", source / "CMakeLists.txt")
    (source / "tools").mkdir()
    shutil.copyfile(root / "tools/new_project.py", source / "tools/new_project.py")
    subprocess.run([sys.executable, "-B", "tools/new_project.py", "link_lab", "链路练习台"],
                   cwd=source, check=True, timeout=20)
    product = source / "products/link_lab"
    document = (root / "docs/DeveloperTutorial.md").read_text(encoding="utf-8")
    (product / "lab_module.hpp").write_text(snippet(document, "module"), encoding="utf-8")
    path = product / "product.cpp"
    code = path.read_text(encoding="utf-8")
    for point, name, after in [('#include "link_port.hpp"\n', "include", True),
                               ('    return p;\n', "register", False)]:
        expect(code.count(point) == 1, "模板已变化，请检查插入点：" + point)
        value = snippet(document, name)
        code = code.replace(point, point + value if after else value + point)
    path.write_text(code, encoding="utf-8")


def run(binary, state, verb, *options, fail=False):
    command = [str(binary), verb, "--state", str(state), "--device", "dev01", *options]
    result = subprocess.run(command, capture_output=True, encoding="utf-8", timeout=30)
    if fail:
        expect(result.returncode > 0, "无效值应被拒绝")
        return json.loads(result.stderr)
    expect(result.returncode == 0, verb + ": " + result.stderr)
    return json.loads(result.stdout)


def main():
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="embfw-tutorial-") as directory:
        work = Path(directory)
        source, build, state = work / "src", work / "build", work / "data"
        prepare(root, source)
        subprocess.run(["cmake", "-S", str(source), "-B", str(build), "-DEMBFW_PRODUCTS=link_lab",
                        "-DEMBFW_WEB=OFF", "-DBUILD_TESTING=OFF"], check=True)
        subprocess.run(["cmake", "--build", str(build), "--parallel", "2"], check=True)
        binary = build / "link_lab"
        first = run(binary, state, "init")
        expect(first["display_name"] == "链路练习台", "出厂名不符")
        key = "lab.main.warn_ms"

        def inspect(limit, expected):
            frame = run(binary, state, "status")
            rows = frame["metrics"]
            link = rows["link.main.online"]
            expect(link["value"] is None and link["quality"] == "unavailable", "空适配器应保持未知")
            expect(frame["values"][key] == limit, "配置未读回")
            number = rows["lab.main.rtt_ms"]
            flag = rows["lab.main.slow"]
            for row in (number, flag):
                expect(row["quality"] == "ok" and row["config_revision"] == frame["revision"],
                       "采样有效性或版本不符")
            expect(number["value"] == 420 and flag["value"] is expected, "阈值判断不符")
            return frame["revision"]

        before = inspect(500, False)
        invalid = run(binary, state, "set", "--key", key, "--value", "405", fail=True)
        expect(invalid["field"] == key and inspect(500, False) == before, "拒绝后不应改动配置")
        run(binary, state, "set", "--key", key, "--value", "400")
        expect(inspect(400, True) != before, "有效修改应增加修订")
        run(binary, state, "set", "--key", key, "--value", "420")
        inspect(420, True)
        run(binary, state, "reset", "--key", key)
        inspect(500, False)
        print("PASS tutorial: 420 ms; 500=false, 405 rejected, 400=true, 420=true, reset=false")


if __name__ == "__main__":
    main()
