#!/usr/bin/env python3
"""职责：从空白模板派生产品目录，只改产品 ID 和出厂名，不修改框架或已有目录。"""
import argparse
import json
import re
import unicodedata
from pathlib import Path


def generate(name, title):
    # ID 同时作为目录和构建目标；排除 CMake 保留名称及输出目录，避免链接时同名。
    reserved = {"all", "test", "install", "clean", "help", "package", "rebuild_cache",
                "products", "generated", "edit_cache", "starter", "sqlite3", "lsx", "build", "cmake", "on", "off",
                "true", "false", "yes", "no", "ignore", "notfound", "cache"}
    if (not re.fullmatch("[a-z][a-z0-9_]{0,31}", name) or name in reserved
            or name.startswith(("embfw_", "lsx_")) or name.endswith("_tests")):
        raise ValueError("请使用未占用的英文小写 ID（字母开头，含数字、下划线，最多 32 字符）。")
    if (not title.strip() or len(title.encode("utf-8")) > 96 or
            any(unicodedata.category(c) in ("Cc", "Cf", "Zl", "Zp") for c in title)):
        raise ValueError("出厂名需有可见文字，不能含控制字符，最多 96 个 UTF-8 字节。")

    # 只复制明确列出的三个模板文件，不能携带状态库、证书或编辑器缓存。
    products = Path(__file__).resolve().parents[1] / "products"
    template = products / "starter"
    if products.is_symlink() or template.is_symlink():
        raise ValueError("请使用原始目录而不是符号链接。")
    new_files = {}
    for entry in ("CMakeLists.txt", "link_port.hpp", "product.cpp"):
        path = template / entry
        if not path.is_file() or path.is_symlink():
            raise ValueError("模板文件缺失或已变更: " + entry)
        new_files[entry] = path.read_text(encoding="utf-8")
    # 锚点不唯一说明模板已被改写，应让开发者核对，不能盲目替换任意文本。
    cpp = new_files["product.cpp"]
    for key, old, value in [("product_id", "starter", name), ("default_name", "通信项目", title)]:
        prefix = "p.config." + key + " = "
        assignment = prefix + '"' + old + '";'
        if cpp.count(assignment) != 1:
            raise ValueError("模板已修改，请手动复制并核对 " + key)
        cpp = cpp.replace(assignment, prefix + json.dumps(value, ensure_ascii=False) + ";")
    new_files["product.cpp"] = cpp

    dest = products / name
    # 原子创建新目录，文件以独占方式打开；禁止重试时覆盖先前编辑的内容。
    dest.mkdir(exist_ok=False)
    for entry, content in new_files.items():
        with (dest / entry).open("x", encoding="utf-8", newline="\n") as f:
            f.write(content)
    return dest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="复制通信空模板到 products/<id>，不会覆盖已有目录。")
    parser.add_argument("id", help="稳定项目 ID，例如 my_link")
    parser.add_argument("title", help="项目出厂显示名，例如 我的通信终端")
    args = parser.parse_args()
    try:
        path = generate(args.id, args.title)
    except (ValueError, OSError) as err:
        parser.error(str(err))
    print(f"已创建 {path.name}，请从 products/{path.name}/product.cpp 开始。")
    print("在源码根目录运行：")
    print(f"cmake -S . -B build/{path.name} -DEMBFW_PRODUCTS={path.name} -DBUILD_TESTING=OFF")
    print(f"cmake --build build/{path.name} --parallel 2")
