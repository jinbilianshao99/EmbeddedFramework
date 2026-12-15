"""职责：用 GNU readelf 静态读取目标 ELF 的架构、加载器和依赖信息，不执行目标程序。

本脚本不核对目标根文件系统，生成清单并不代表 ABI 兼容或可直接部署。
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import subprocess


def report(file, reader):
    file = file.resolve(strict=True)
    if not file.is_file():
        raise ValueError("Expected a regular file: " + str(file))
    checksum = sha256()
    with file.open("rb") as inp:
        head = inp.read(4)
        if head != b"\x7fELF":
            raise ValueError("Expected ELF: " + str(file))
        checksum.update(head)
        for data in iter(lambda: inp.read(65536), b""):
            checksum.update(data)
    output = subprocess.check_output(
        [reader, "-W", "-h", "-l", "-d", "-V", "-A", "-n", str(file)],
        timeout=20, env=dict(os.environ, LC_ALL="C"), stdin=subprocess.DEVNULL
    ).decode("utf-8", "replace")

    def first(pattern):
        found = re.search(pattern, output, re.MULTILINE)
        return found.group(1).strip() if found else None

    # 只收集待解析的版本需求；本文件自己导出的符号不应算作外部依赖。
    versions = {}
    library = None
    need = False
    for line in output.splitlines():
        if line.startswith("Version "):
            need = line.startswith("Version needs section")
            library = None
        if not need:
            continue
        target = re.search(r"\bFile:\s*(\S+)", line)
        if target:
            library = target.group(1)
            versions.setdefault(library, [])
        item = re.search(r"\bName:\s*(\S+)", line)
        if library and item:
            versions[library].append(item.group(1))
    # 数字分段比较：3.4.10 大于 3.4.9，不能按字符串排序。
    highest = {}
    for version in (v for items in versions.values() for v in items):
        match = re.fullmatch(r"([A-Z0-9_]+)_([0-9]+(?:\.[0-9]+)*)", version)
        if match:
            group, number = match.groups()
            components = tuple(map(int, number.split(".")))
            highest[group] = max(highest.get(group, ()), components)
    return {
        "name": file.name, "bytes": file.stat().st_size, "sha256": checksum.hexdigest(),
        "elf": {name: first(r"^\s*" + name + r":\s*(.+)$") for name in
                ("Class", "Data", "OS/ABI", "Type", "Machine", "Flags")},
        "attributes": re.findall(r"^\s*(Tag_.*)$", output, re.MULTILINE),
        "build_id": first(r"Build ID:\s*(\w+)"),
        "interpreter": first(r"Requesting program interpreter:\s*([^\]]+)"),
        "direct_needed": re.findall(r"\(NEEDED\).*?\[(.*?)\]", output),
        "runpaths": re.findall(r"\((?:RUNPATH|RPATH)\).*?\[(.*?)\]", output),
        "required_versions": versions,
        "max_numeric_labels": {k: ".".join(map(str, seq)) for k, seq in sorted(highest.items())},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--readelf", default="readelf", help="GNU readelf for the target")
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    try:
        files = [report(path, args.readelf) for path in args.files]
    except (OSError, subprocess.SubprocessError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps({"scope": "direct ELF metadata only; no execution or rootfs validation",
                      "files": files}, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
