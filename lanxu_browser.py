#!/usr/bin/env python3
"""澜页浏览器 —— Lanxu 的专用浏览器（Python 外壳 + 原生服务）。

它只是一个**窗口**：地址栏、前进/后退、刷新、状态栏。语言本身不在这里跑——
页面由同目录的 `lanxu serve` 原生服务渲染（C 实现，不依赖 Python 运行时），
这个进程只把它的输出显示出来。

为什么外壳用 Python：窗口与地址栏这类 GUI 胶水不涉及语言语义，用最短的代码
把界面做好即可；真正需要「无宿主」的是语言求值、LXUI 渲染与 HTTP 服务，
那三件事全在 C 二进制里。

用法
    python3 lanxu_browser.py                    # 自动起服务并打开示例
    python3 lanxu_browser.py --url http://127.0.0.1:8899/
    python3 lanxu_browser.py --serve 示例.lanxu --ui 页面.lxui --title 我的应用
    python3 lanxu_browser.py --binary ./lanxu    # 指定同目录之外的解释器

依赖
    macOS：系统自带的 PyObjC（`/usr/bin/python3` 即可），无需 pip。
    Windows / Linux：`pip install pywebview`。
"""

from __future__ import annotations

import argparse
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_TITLE = "澜页浏览器"
VERSION = "1.0.0"


# --------------------------------------------------------------------- 配置
@dataclass
class Options:
    url: str = ""
    title: str = DEFAULT_TITLE
    width: int = 1180
    height: int = 820
    binary: Path | None = None
    serve: Path | None = None
    ui: Path | None = None
    css: Path | None = None
    js: Path | None = None
    domain: str = "Forum"
    port: int = 0
    allow_reset: bool = False
    binding: list[tuple[str, str]] = field(default_factory=list)


# --------------------------------------------------------------- 找解释器
def _candidates() -> list[Path]:
    """按优先级找 `lanxu` 可执行文件，从交付目录结构出发。"""

    names = ["lanxu", "lanxu.exe"]
    # 扁平交付：解释器与本脚本同目录。其余候选是给开发仓库留的后路。
    roots = [HERE, HERE / "..", HERE.parent / "解释器", HERE.parent / "bin"]
    found: list[Path] = []
    for root in roots:
        for name in names:
            path = (root / name).resolve()
            if path.is_file() and os.access(path, os.X_OK):
                found.append(path)
    return found


def find_binary(explicit: Path | None) -> Path:
    if explicit is not None:
        path = explicit.resolve()
        if not path.is_file():
            raise SystemExit(f"找不到解释器：{path}")
        return path
    found = _candidates()
    if found:
        return found[0]
    which = shutil.which("lanxu")
    if which:
        return Path(which).resolve()
    raise SystemExit(
        "找不到 lanxu 可执行文件。\n"
        "      把它放在本脚本同目录（或用 --binary 指定），\n"
        "      也可以先运行同目录的 构建.sh / 构建.cmd 生成。"
    )


# ------------------------------------------------------------------ 起服务
def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


class Server:
    """同目录解释器的 `serve` 子命令：进程内起、退出时收。"""

    def __init__(self, binary: Path, options: Options) -> None:
        self.binary = binary
        self.options = options
        self.process: subprocess.Popen[str] | None = None
        self.url = ""
        self._log: list[str] = []

    def start(self) -> str:
        port = self.options.port or free_port()
        args = [
            str(self.binary),
            "serve",
            "--domain", self.options.domain,
            "--port", str(port),
            "--title", self.options.title,
        ]
        if self.options.serve:
            args += ["--file", str(self.options.serve)]
        if self.options.ui:
            args += ["--ui", str(self.options.ui)]
        if self.options.css:
            args += ["--css", str(self.options.css)]
        if self.options.js:
            args += ["--js", str(self.options.js)]
        if self.options.allow_reset:
            args.append("--allow-reset")
        for name, value in self.options.binding:
            args += ["--bind", f"{name}={value}"]

        self.process = subprocess.Popen(
            args,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        assert self.process.stdout is not None
        deadline = time.monotonic() + 20
        for line in self.process.stdout:
            self._log.append(line.rstrip("\n"))
            if "http://127.0.0.1:" in line:
                self.url = line.split("http://", 1)[1].strip()
                self.url = "http://" + self.url.split()[0]
                break
            if self.process.poll() is not None:
                raise SystemExit("服务启动失败：\n  " + "\n  ".join(self._log))
            if time.monotonic() > deadline:
                break
        if not self.url:
            self.stop()
            raise SystemExit("服务没有报告地址：\n  " + "\n  ".join(self._log))
        # 就绪探针：读到地址后仍要等 /health 通过，避免窗口先弹出「连接被拒绝」。
        self._wait_health()
        # 继续把剩余日志排空，避免管道写满把服务卡住。
        threading.Thread(target=self._drain, daemon=True).start()
        return self.url

    def _wait_health(self) -> None:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            try:
                with urllib.request.urlopen(self.url + "health", timeout=1) as response:
                    if response.read().strip() == b"ok":
                        return
            except Exception:  # noqa: BLE001 - 还没起来
                time.sleep(0.05)
        raise SystemExit(f"服务 {self.url} 在 20 秒内没有就绪")

    def _drain(self) -> None:
        assert self.process is not None and self.process.stdout is not None
        for line in self.process.stdout:
            self._log.append(line.rstrip("\n"))

    def stop(self) -> None:
        if self.process is None:
            return
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
        self.process = None

    def log(self) -> str:
        return "\n".join(self._log[-20:])


# ------------------------------------------------------------------ 窗口
def _pretty(url: str) -> str:
    """地址栏里显示可读地址：丢掉一次性的 flash 查询串。"""

    parts = urllib.parse.urlsplit(url)
    if not parts.query:
        return url
    keep = [
        item
        for item in parts.query.split("&")
        if item and not item.startswith("flash=")
    ]
    query = "&".join(keep)
    return urllib.parse.urlunsplit(
        (parts.scheme, parts.netloc, parts.path, query, parts.fragment)
    )


def open_window(options: Options) -> int:
    if sys.platform == "darwin":
        return _window_macos(options)
    return _window_portable(options)


# ------------------------------------------------------------- macOS 标准库
def _window_macos(options: Options) -> int:
    """macOS 用系统自带的 PyObjC + WKWebView。

    系统 python3（/usr/bin/python3）自带 PyObjC，不需要 pip。如果当前解释器
    没有 PyObjC，就换成系统 python3 重新执行自己。
    """

    try:
        import objc  # noqa: F401
        import AppKit  # noqa: F401
        import WebKit  # noqa: F401
    except ModuleNotFoundError:
        system = Path("/usr/bin/python3")
        if system.is_file() and Path(sys.executable).resolve() != system.resolve():
            os.execv(str(system), [str(system), str(Path(__file__).resolve()), *sys.argv[1:]])
        raise SystemExit(
            "macOS 窗口需要系统自带的 PyObjC。\n"
            "      请用 /usr/bin/python3 运行本脚本，或安装 pyobjc-framework-WebKit。"
        )
    return _macos_body(options)


def _scoped_home() -> str | None:
    """把 CoreFoundation 的用户目录指到临时目录。

    WebKit 首次运行时会在 ~/Library/WebKit 下建缓存目录；沙箱里这一步会被
    拒绝并刷出一屏错误。只改 HOME 不够，CoreFoundation 认的是
    CFFIXED_USER_HOME，而且必须在 import AppKit/WebKit **之前**设好。
    """

    current = os.environ.get("CFFIXED_USER_HOME") or os.environ.get("HOME", "")
    if current and current.startswith(tempfile.gettempdir()):
        return None
    original = os.environ.get("CFFIXED_USER_HOME")
    scoped = tempfile.mkdtemp(prefix="lanxu-browser-")
    for sub in ("Caches", "Library/WebKit", "Library/Cookies", "Library/Preferences"):
        Path(scoped, sub).mkdir(parents=True, exist_ok=True)
    os.environ["CFFIXED_USER_HOME"] = scoped
    return original


def _restore_home(original: str | None) -> None:
    scoped = os.environ.get("CFFIXED_USER_HOME")
    if original is None:
        os.environ.pop("CFFIXED_USER_HOME", None)
    else:
        os.environ["CFFIXED_USER_HOME"] = original
    if scoped and scoped != original:
        shutil.rmtree(scoped, ignore_errors=True)


def _macos_body(options: Options) -> int:
    import objc
    from AppKit import (
        NSApplication,
        NSBackingStoreBuffered,
        NSButton,
        NSColor,
        NSFont,
        NSMakeRect,
        NSObject,
        NSTextField,
        NSView,
        NSViewHeightSizable,
        NSViewMaxXMargin,
        NSViewMinYMargin,
        NSViewWidthSizable,
        NSWindow,
        NSWindowStyleMaskClosable,
        NSWindowStyleMaskMiniaturizable,
        NSWindowStyleMaskResizable,
        NSWindowStyleMaskTitled,
    )
    from Foundation import NSURL, NSURLRequest
    from WebKit import WKWebView, WKWebViewConfiguration

    app = NSApplication.sharedApplication()
    app.setActivationPolicy_(0)  # 常规应用：有菜单栏和 Dock 图标

    width, height = options.width, options.height
    titlebar = 52.0      # 工具栏高度
    statusbar = 24.0     # 底部状态栏
    style = (
        NSWindowStyleMaskTitled
        | NSWindowStyleMaskClosable
        | NSWindowStyleMaskMiniaturizable
        | NSWindowStyleMaskResizable
    )
    window = NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(
        NSMakeRect(0, 0, width, height), style, NSBackingStoreBuffered, False
    )
    window.setTitle_(options.title)
    window.setMinSize_((640, 420))
    window.center()

    container = NSView.alloc().initWithFrame_(NSMakeRect(0, 0, width, height))
    container.setAutoresizingMask_(NSViewWidthSizable | NSViewHeightSizable)

    configuration = WKWebViewConfiguration.alloc().init()
    view = WKWebView.alloc().initWithFrame_configuration_(
        NSMakeRect(0, statusbar, width, height - titlebar - statusbar),
        configuration,
    )
    view.setAutoresizingMask_(NSViewWidthSizable | NSViewHeightSizable)
    container.addSubview_(view)

    # ---- 顶部工具栏：后退 / 前进 / 刷新 / 地址栏
    inset = 12.0
    button_size = 28.0
    toolbar_y = height - titlebar + (titlebar - button_size) / 2

    address_width = width - inset * 2 - button_size * 4 - 8 * 3

    def make_button(x: float, label: str, action: str) -> "NSButton":
        button = NSButton.alloc().initWithFrame_(
            NSMakeRect(x, toolbar_y, button_size, button_size)
        )
        button.setTitle_(label)
        button.setBezelStyle_(1)          # NSBezelStyleRounded
        button.setFont_(NSFont.systemFontOfSize_(13))
        button.setTarget_(controller)
        button.setAction_(action)
        button.setAutoresizingMask_(NSViewMinYMargin | NSViewMaxXMargin)
        return button

    address = NSTextField.alloc().initWithFrame_(
        NSMakeRect(
            inset + (button_size + 6) * 4,
            height - titlebar + (titlebar - 24) / 2,
            address_width,
            24,
        )
    )
    address.setStringValue_(options.url)
    address.setEditable_(False)
    address.setSelectable_(True)
    address.setBezeled_(True)
    address.setDrawsBackground_(True)
    address.setFont_(NSFont.systemFontOfSize_(12))
    address.setTextColor_(NSColor.secondaryLabelColor())
    address.setAutoresizingMask_(NSViewWidthSizable | NSViewMinYMargin)

    status = NSTextField.alloc().initWithFrame_(
        NSMakeRect(inset, 4, width - inset * 2, 18)
    )
    status.setStringValue_("就绪")
    status.setEditable_(False)
    status.setSelectable_(False)
    status.setBezeled_(False)
    status.setDrawsBackground_(False)
    status.setFont_(NSFont.systemFontOfSize_(11))
    status.setTextColor_(NSColor.secondaryLabelColor())
    status.setAutoresizingMask_(NSViewWidthSizable)

    class _Controller(NSObject):
        """窗口行为：后退、前进、刷新、跟随地址变化。"""

        def back_(self, sender) -> None:
            if view.canGoBack():
                view.goBack()

        def forward_(self, sender) -> None:
            if view.canGoForward():
                view.goForward()

        def reload_(self, sender) -> None:
            view.reload()

        def home_(self, sender) -> None:
            view.loadRequest_(NSURLRequest.requestWithURL_(NSURL.URLWithString_(options.url)))

        def observeValueForKeyPath_ofObject_change_context_(
            self, key_path, obj, change, context
        ):
            try:
                raw = str(view.URL().absoluteString())
            except Exception:  # noqa: BLE001 - URL 还没就绪
                return
            if not raw:
                return
            shown = _pretty(raw)
            if address.stringValue() != shown:
                address.setStringValue_(shown)

        def webView_didStartProvisionalNavigation_(self, webview, navigation) -> None:
            status.setStringValue_("载入中……")

        def webView_didFinishNavigation_(self, webview, navigation) -> None:
            try:
                raw = str(view.URL().absoluteString())
            except Exception:  # noqa: BLE001
                raw = ""
            status.setStringValue_("完成 · " + _pretty(raw) if raw else "完成")

        def webView_didFailNavigation_withError_(self, webview, navigation, error) -> None:
            status.setStringValue_(f"载入失败：{error.localizedDescription()}")

    controller = _Controller.alloc().init()
    view.setNavigationDelegate_(controller)
    view.addObserver_forKeyPath_options_context_(controller, "URL", 1, None)

    container.addSubview_(make_button(inset, "‹", "back:"))
    container.addSubview_(make_button(inset + (button_size + 6), "›", "forward:"))
    container.addSubview_(make_button(inset + (button_size + 6) * 2, "⟳", "reload:"))
    container.addSubview_(make_button(inset + (button_size + 6) * 3, "⌂", "home:"))
    container.addSubview_(address)
    container.addSubview_(status)
    window.setContentView_(container)

    view.loadRequest_(NSURLRequest.requestWithURL_(NSURL.URLWithString_(options.url)))
    window.makeKeyAndOrderFront_(None)
    app.activateIgnoringOtherApps_(True)
    app.run()
    return 0


# ------------------------------------------------------- Windows / Linux
def _window_portable(options: Options) -> int:
    try:
        import webview  # type: ignore[import-not-found]
    except ModuleNotFoundError as exc:  # pragma: no cover - platform dependent
        raise SystemExit(
            "这个平台需要 pywebview：`pip install pywebview`。\n"
            "      也可以直接用系统浏览器打开："
            f"{options.url}"
        ) from exc

    window = webview.create_window(
        options.title, options.url, width=options.width, height=options.height
    )
    webview.start()
    del window
    return 0


# -------------------------------------------------------------------- CLI
def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="lanxu-browser",
        description="澜页浏览器：用原生窗口显示 Lanxu + LXUI 应用（语言在 C 服务里跑）",
    )
    parser.add_argument("--url", default="", help="直接打开一个已经在跑的地址")
    parser.add_argument("--serve", type=Path, default=None, help="要起的 .lanxu 领域文件")
    parser.add_argument("--ui", type=Path, default=None, help="要起的 .lxui 页面文件")
    parser.add_argument("--css", type=Path, default=None, help=".lxss 样式文件")
    parser.add_argument("--js", type=Path, default=None, help=".lxjs 脚本文件")
    parser.add_argument("--domain", default="Forum", help="领域名，默认 Forum")
    parser.add_argument("--title", default=DEFAULT_TITLE, help="窗口标题")
    parser.add_argument("--width", type=int, default=1180)
    parser.add_argument("--height", type=int, default=820)
    parser.add_argument("--port", type=int, default=0, help="服务端口，默认自动分配")
    parser.add_argument("--binary", type=Path, default=None, help="lanxu 可执行文件路径")
    parser.add_argument("--allow-reset", action="store_true", help="开放 POST /__reset")
    parser.add_argument(
        "--bind",
        action="append",
        default=[],
        metavar="名字=值",
        help="注入模板变量（如 当前角色=管理员），可重复",
    )
    parser.add_argument("--version", action="version", version=f"澜页浏览器 {VERSION}")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    options = Options(
        url=args.url,
        title=args.title,
        width=args.width,
        height=args.height,
        binary=args.binary,
        serve=args.serve,
        ui=args.ui,
        css=args.css,
        js=args.js,
        domain=args.domain,
        port=args.port,
        allow_reset=args.allow_reset,
        binding=[tuple(item.split("=", 1)) for item in args.bind if "=" in item],
    )

    server: Server | None = None
    if options.url:
        # 已有地址：只开窗口，地址栏显示它。
        if not options.url.startswith("http"):
            options.url = "http://" + options.url
    else:
        binary = find_binary(options.binary)
        server = Server(binary, options)
        options.url = server.start()

    try:
        return open_window(options)
    finally:
        if server is not None:
            server.stop()


if __name__ == "__main__":
    original = _scoped_home()
    try:
        raise SystemExit(main())
    finally:
        _restore_home(original)
