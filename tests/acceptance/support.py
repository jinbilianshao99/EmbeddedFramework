"""职责：提供模板验收共用的子进程、快照、断言与摘要工具，只使用 Python 标准库。"""
import contextlib
import hashlib
import json
from pathlib import Path
import selectors
import subprocess

ID = "starter"
TITLE = "通信项目"
LINK = "link.main.online"
NAME = "project.display_name"
DEVICE = "demo001"


def check(ok, what):
    # 即使使用 python -O 也执行断言。
    if not ok:
        raise AssertionError(what)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cli(exe, directory, verb, *args, device=DEVICE, success=True):
    argv = [str(exe), verb, "--state", str(directory), "--device", device, *args]
    proc = subprocess.run(argv, timeout=10, capture_output=True, stdin=subprocess.DEVNULL)
    context = "{} {} ({})".format(Path(exe).name, verb, proc.returncode)
    if not success:
        check(proc.returncode > 0, context + ": expected a normal nonzero exit")
        check(proc.stderr.strip() or proc.stdout.strip(), context + ": no diagnostic")
        return
    check(proc.returncode == 0, context + ": " + proc.stderr.decode("utf-8", "replace")[:300])
    if verb in ("init", "status"):
        return json.loads(proc.stdout)


@contextlib.contextmanager
def service(exe, directory, *args):
    """即使断言中途失败，也只终止并回收本测试自己启动的子进程。"""
    proc = subprocess.Popen(
        [str(exe), "run", "--state", str(directory), "--device", DEVICE, *args],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL, bufsize=0,
    )
    try:
        yield proc
        check(proc.poll() is None, "service exited early")
        proc.terminate()
        _, err = proc.communicate(timeout=8)
        check(proc.returncode == 0, "unclean service stop: {!r}".format(err[:300]))
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.communicate(timeout=3)


def frame(proc):
    with selectors.DefaultSelector() as sel:
        sel.register(proc.stdout, selectors.EVENT_READ)
        check(sel.select(timeout=9), "timeout waiting for run output")
    data = proc.stdout.readline(128 * 1024)
    if not data:
        raise AssertionError("no service snapshot: {!r}".format(proc.stderr.read(300)))
    return json.loads(data)

def missing_link(item):
    # 没有驱动不等于链路掉线，也不应回传伪造的数值 0。
    check(item["value"] is None and item["quality"] == "unavailable" and
          item["reason"] == "missing", "expected unconfigured link, got " + repr(item))
