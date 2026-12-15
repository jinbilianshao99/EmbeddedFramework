"""职责：核对发布源码的中文文件说明和层间直接依赖；只读，不编译、运行或改写业务程序。"""
import argparse
from pathlib import Path
import posixpath
import re
import sys

# 只检查随框架维护的源目录，不遍历构建目录、用户派生项目或第三方归档。
ROOT = Path(__file__).resolve().parents[2]
DIRS = "adapters app cmake products/starter runtime sdk services tests tools web".split()
CPP = (".c", ".h", ".cpp", ".hpp", ".cc", ".inc", ".hpp.in")
SCRIPT = (".py", ".sh", ".cmake", ".js", ".cjs", ".mjs", ".css", ".html")
DIRECT = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)
HAN = re.compile(r"[\u3400-\u9fff]")


def source_files():
    yield Path("CMakeLists.txt")
    for folder in DIRS:
        for file in sorted((ROOT / folder).rglob("*")):
            rel = file.relative_to(ROOT)
            if any(part.startswith(".") for part in rel.parts) or "__pycache__" in rel.parts:
                continue
            if file.is_file() and (file.name == "CMakeLists.txt" or file.name.endswith(CPP + SCRIPT)):
                yield rel


def header_comments(rel, text):
    # 各语言都看开头 12 行。中文字符串不算注释，Python 模块文档串例外。
    lines = "\n".join(text.splitlines()[:12])
    if rel.suffix == ".py":
        return re.findall(r"^\s*#.*?$|^\"\"\".*?(?:\"\"\"|\Z)|^'''.*?(?:'''|\Z)", lines, re.M | re.S)
    if rel.suffix in (".cmake", ".sh") or rel.name == "CMakeLists.txt":
        return re.findall(r"^\s*#.*$", lines, re.M)
    return re.findall(r"^\s*//[^\n]*|^\s*/\*.*?(?:\*/|\Z)|^\s*<!--.*?(?:-->|\Z)", lines, re.M | re.S)


def forbidden(src, target):
    """只检查明确的层次约束，不把文本扫描称作完整的 C++ 依赖图。"""
    # 归一化相对 include。外部库名只检查明确列出的 SQLite/OpenSSL 低层依赖。
    if target.startswith(("../", "./")):
        target = posixpath.join(posixpath.dirname(src), target)
    target = posixpath.normpath(target)
    if src.startswith("tests/"):
        return False
    if target.startswith("products/") and not src.startswith("products/"):
        return True
    if target == "sqlite3.h" and not src.startswith("adapters/sqlite/"):
        return True
    if target.startswith("openssl/") and not src.startswith("web/transport/"):
        return True
    if src.startswith("sdk/"):
        return target.startswith(("app/", "services/", "runtime/", "adapters/", "web/"))
    if src.startswith(("adapters/", "runtime/", "services/")):
        return target.startswith(("app/", "web/"))
    if src.startswith("web/"):
        return target.startswith(("app/", "adapters/", "services/", "runtime/"))
    if src.startswith("products/starter/"):
        return target.startswith(("web/", "adapters/"))
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--with-map", action="store_true", help="同时核对 docs/SourceMap.md 的相对路径清单")
    args = parser.parse_args()
    errors = []
    for name in (*DIRS, "sdk/communication.hpp", "sdk/config.hpp", "sdk/runtime.hpp",
                 "app/main.cpp", "products/starter/product.cpp", "web/ui/index.html"):
        if not (ROOT / name).exists():
            errors.append("需要完整源码包，缺少：" + name)
    files = list(source_files())
    references = (ROOT / "docs/SourceMap.md").read_text(encoding="utf-8") if args.with_map else ""
    checked = 0
    roles = {}
    for file in files:
        path = file.as_posix()
        text = (ROOT / file).read_text(encoding="utf-8-sig")
        comments = "\n".join(header_comments(file, text))
        marker = re.search(r"(?:功能|职责)\s*[：:]\s*([^\n]+)", comments)
        role = "".join(HAN.findall(marker[1])) if marker else ""
        if len(role) < 4:
            errors.append("请在前 12 行注释中标明中文功能或职责：" + path)
        elif role in roles:
            errors.append("两份文件职责说明重复：{}、{}".format(roles[role], path))
        else:
            roles[role] = path
        if args.with_map and path not in references:
            errors.append("源码导读未列出：" + path)
        if path.endswith(CPP) and not path.startswith("tests/"):
            for name in DIRECT.findall(text):
                checked += 1
                if forbidden(path, name):
                    errors.append("请复核反向或跨层依赖：{} → {}".format(path, name))
    if errors:
        for issue in errors:
            print(issue, file=sys.stderr)
        return 1
    print("PASS 中文文件说明：{} 份；直接 include 检查：{} 条{}".format(
        len(files), checked, "；源码导读路径齐全" if args.with_map else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
