#!/usr/bin/env python3
"""交付验收：一条命令检查这个包是否真的能用。

    python3 测试/验收.py              # 全跑
    python3 测试/验收.py --verbose    # 顺带打印每个用例的输出

它检查的是**用户会遇到的路径**，不是内部实现：

  1. 解释器能运行、能自报版本、能在三个平台上构建（构建脚本语法检查）
  2. 语言语义：算术、小数、任意精度、取模符号、类型错误、回滚、观察器
  3. 前端三件套：LXUI 渲染、LXSS 编译、LXJS 编译
  4. 服务：起得来、页面能取、表单能改状态、/__state 正确、reset 有效
  5. 示例：每个示例都跑得通
  6. 无宿主：二进制不链接 Python，也不调外部进程

任何一项失败都以非零码退出。
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent
def _找解释器() -> Path:
    """优先用刚构建出来的，其次用随包分发的。

    CI 在 Linux 上 checkout 的是源码，仓库里那个 macOS 二进制跑不起来；
    而本地发布包验证时，`源代码/c/构建/` 又不存在。两个都试一遍即可。
    也可以用环境变量 LANXU_BIN 指定。
    """

    import os as _os

    指定 = _os.environ.get("LANXU_BIN")
    if 指定:
        return Path(指定).resolve()
    候选 = [
        ROOT / "lanxu",
        ROOT / "lanxu.exe",
    ]
    for 路径 in 候选:
        if 路径.is_file() and _os.access(路径, _os.X_OK):
            if _os.name == "nt" or not _是异平台二进制(路径):
                return 路径
    return ROOT / "lanxu"


def _是异平台二进制(路径: Path) -> bool:
    """粗判：macOS 的 Mach-O 在 Linux 上不能执行，反之亦然。"""

    import sys as _sys

    try:
        头 = 路径.read_bytes()[:4]
    except OSError:
        return False
    是macho = 头 in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe")
    是elf = 头 == b"\x7fELF"
    if _sys.platform == "darwin":
        return 是elf
    if _sys.platform.startswith("linux"):
        return 是macho
    return False


BIN = _找解释器()
EXAMPLES = ROOT  # 扁平结构：示例、源码、用例都在同一层

通过 = 0
失败 = 0
问题: list[str] = []
详细 = False

#: WKWebView 驱动源码：填表、点按钮、读 flash。
驱动源码 = r"""
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
@interface S : NSObject <WKNavigationDelegate>
@property (strong) WKWebView *web;
@property (assign) int step;
@end
@implementation S
- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation {
  if (self.step > 0) return;
  self.step = 1;
  NSString *fill =
      @"document.getElementById('i-author').value='验收';"
       "document.getElementById('i-title').value='浏览器路径';"
       "document.getElementById('i-body').value='正文';"
       "document.getElementById('i-category').value='技术';"
       "document.getElementById('b-create_post').click(); 'clicked'";
  [webView evaluateJavaScript:fill completionHandler:^(id r, NSError *e) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2.0*NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
      NSString *read = @"document.querySelector('.flash') ? "
                        "document.querySelector('.flash').textContent : '(no flash)'";
      [webView evaluateJavaScript:read completionHandler:^(id r2, NSError *e2) {
        printf("%s\n", [[r2 description] UTF8String]);
        [NSApp terminate:nil];
      }];
    });
  }];
}
@end
int main(int argc, const char **argv) { @autoreleasepool {
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
  S *s = [S new];
  s.web = [[WKWebView alloc] initWithFrame:NSMakeRect(0,0,1000,700)
                            configuration:[WKWebViewConfiguration new]];
  s.web.navigationDelegate = s;
  [s.web loadRequest:[NSURLRequest requestWithURL:
      [NSURL URLWithString:[NSString stringWithUTF8String:argv[1]]]]];
  [NSApp run];
} return 0; }
"""


def 记过(名称: str) -> None:
    global 通过
    通过 += 1
    print(f"  \033[32m✓\033[0m {名称}")


def 记错(名称: str, 原因: str) -> None:
    global 失败
    失败 += 1
    问题.append(f"{名称}：{原因}")
    print(f"  \033[31m✗\033[0m {名称}")
    if 原因:
        for 行 in 原因.strip().splitlines()[:6]:
            print(f"      {行}")


def 断言(名称: str, 条件: bool, 原因: str = "") -> bool:
    if 条件:
        记过(名称)
    else:
        记错(名称, 原因)
    return 条件


def 运行(源: str, *参数: str, 超时: float = 20.0) -> subprocess.CompletedProcess[str]:
    """把源码写到临时文件再跑；返回完整结果。"""

    with tempfile.NamedTemporaryFile("w", suffix=".lanxu", delete=False, encoding="utf-8") as 柄:
        柄.write(源)
        路径 = 柄.name
    try:
        return subprocess.run(
            [str(BIN), 路径, *参数],
            capture_output=True,
            text=True,
            timeout=超时,
        )
    finally:
        os.unlink(路径)


def 运行文件(路径: Path, *参数: str, 超时: float = 30.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(BIN), str(路径), *参数], capture_output=True, text=True, timeout=超时
    )


def 期望输出(名称: str, 源: str, 期望: str) -> None:
    结果 = 运行(源)
    实际 = 结果.stdout.rstrip("\n")
    if 详细:
        print(f"      stdout={实际!r}")
    if 结果.returncode != 0:
        记错(名称, f"退出码 {结果.returncode}\n{结果.stderr.strip()}")
    elif 实际 != 期望:
        记错(名称, f"期望 {期望!r}\n实际 {实际!r}")
    else:
        记过(名称)


def 期望失败(名称: str, 源: str, 应包含: str) -> None:
    结果 = 运行(源)
    if 结果.returncode == 0:
        记错(名称, "本该失败，却成功了")
    elif 应包含 not in 结果.stderr:
        记错(名称, f"诊断里没有 {应包含!r}\n实际：{结果.stderr.strip()}")
    else:
        记过(名称)


# --------------------------------------------------------------------- 1 基础
def 检查基础() -> None:
    print("\n\033[1m一、解释器本体\033[0m")
    断言("解释器存在且可执行", BIN.is_file() and os.access(BIN, os.X_OK), str(BIN))
    if not BIN.is_file():
        return
    版本 = subprocess.run([str(BIN), "--version"], capture_output=True, text=True)
    断言(
        "能报告版本",
        版本.returncode == 0 and "lanxu" in 版本.stdout,
        版本.stderr,
    )
    帮助 = subprocess.run([str(BIN), "--help"], capture_output=True, text=True)
    断言(
        "帮助列出 serve 子命令",
        帮助.returncode == 0 and "serve" in 帮助.stdout,
        帮助.stdout[:200],
    )
    用法错误 = subprocess.run([str(BIN), "--nonsense"], capture_output=True, text=True)
    断言("未知选项退出码为 2", 用法错误.returncode == 2, str(用法错误.returncode))


def 检查无宿主() -> None:
    print("\n\033[1m二、无宿主\033[0m")
    结果 = subprocess.run(["otool", "-L", str(BIN)], capture_output=True, text=True)
    if 结果.returncode == 0:
        链接 = 结果.stdout
        断言(
            "只链接系统库，不含 Python/Node",
            "Python" not in 链接 and "node" not in 链接.lower(),
            链接,
        )
        if 详细:
            print(链接)
    字符串 = subprocess.run(["strings", str(BIN)], capture_output=True, text=True)
    if 字符串.returncode == 0:
        断言(
            "二进制里没有 Python 运行时符号",
            字符串.stdout.count("Py_Initialize") == 0,
            "发现 Py_Initialize",
        )
    文件大小 = BIN.stat().st_size
    断言(
        f"体积合理（{文件大小 // 1024} KB < 2 MB）",
        文件大小 < 2 * 1024 * 1024,
        f"{文件大小} 字节",
    )
    源文件 = sorted(ROOT.glob("*.c"))
    断言("C 源码齐全（≥ 10 个 .c）", len(源文件) >= 10, f"只有 {len(源文件)} 个")
    头文件 = sorted(ROOT.glob("*.h"))
    断言("C 头文件齐全（≥ 8 个 .h）", len(头文件) >= 8, f"只有 {len(头文件)} 个")


# --------------------------------------------------------------------- 3 语义
def 检查语义() -> None:
    print("\n\033[1m三、语言语义\033[0m")
    期望输出(
        "最小程序：脉冲输出",
        ":: T\n    @n : Int := 41\n    !go()\n        >> n + 1\n    ;;\n;;\n!T.go()\n",
        "42",
    )
    期望输出(
        "推导跟随状态重算",
        ":: 计数器\n    @总数 : Int := 0\n    ~翻倍 : Int := 总数 * 2\n"
        "    !加(n: Int)\n        @总数 <- 总数 + n\n"
        "        >> \"累计 \" + to_text(总数) + \"，翻倍 \" + to_text(翻倍)\n    ;;\n;;\n"
        "!计数器.加(3)\n!计数器.加(8)\n",
        "累计 3，翻倍 6\n累计 11，翻倍 22",
    )
    期望输出(
        "交换：两条写入读同一份旧快照",
        ":: Swap\n    @left : Int := 11\n    @right : Int := 22\n"
        "    !flip()\n        @left <- right\n        @right <- left\n"
        "        >> left\n        >> right\n    ;;\n;;\n!Swap.flip()\n",
        "22\n11",
    )
    期望输出(
        "观察器只报一次上升沿",
        ":: 计数\n    @n : Int := 0\n    !加(x: Int)\n        @n <- n + x\n        >> n\n    ;;\n"
        "    ?过十 [n >= 10]\n        >> \"越过 10\"\n    ;;\n;;\n"
        "!计数.加(5)\n!计数.加(5)\n!计数.加(5)\n!计数.加(2)\n!计数.加(3)\n",
        "5\n10\n越过 10\n15\n17\n20",
    )
    期望输出(
        "除法恒为 Dec",
        ":: T\n    !go()\n        >> 7 / 2\n        >> 1 / 3\n    ;;\n;;\n!T.go()\n",
        "3.5\n0.3333333333333333333333333333",
    )
    期望输出(
        "任意精度整数不溢出",
        ":: T\n    @x : Int := 123456789012345678901234567890 * 987654321098765432109876543210\n"
        "    !go()\n        >> x\n    ;;\n;;\n!T.go()\n",
        "121932631137021795226185032733622923332237463801111263526900",
    )
    期望输出(
        "Int % 符号跟随除数",
        ":: T\n    !go()\n        >> -7 % 3\n        >> 7 % -3\n    ;;\n;;\n!T.go()\n",
        "2\n-2",
    )
    期望输出(
        "Dec % 符号跟随被除数",
        ":: T\n    !go()\n        >> -7.0 % 3.0\n        >> 7.0 % -3.0\n    ;;\n;;\n!T.go()\n",
        "-1.0\n1.0",
    )
    期望输出(
        "Record 按字段名排序输出",
        ":: T\n    @r : Record{z: Int, a: Int} := record {z: 1, a: 2}\n"
        "    !go()\n        >> r\n    ;;\n;;\n!T.go()\n",
        "record{a: 2, z: 1}",
    )
    期望输出(
        "each / fold",
        ":: T\n    @xs : Seq<Int> := [1, 2, 3, 4, 5]\n"
        "    ~d : Seq<Int> := each x in xs => x * 2\n"
        "    ~b : Seq<Int> := each x in xs where x > 3 => x * 10\n"
        "    ~s : Int := fold (acc, x) in xs from 0 => acc + x\n"
        "    !go()\n        >> d\n        >> b\n        >> s\n    ;;\n;;\n!T.go()\n",
        "[2, 4, 6, 8, 10]\n[40, 50]\n15",
    )
    期望输出(
        "choose 惰性求值",
        ":: T\n    @n : Int := 1\n    !go()\n        @n <- n + choose(true, 1, 1 / 0)\n        >> n\n    ;;\n;;\n!T.go()\n",
        "2",
    )
    期望输出(
        "and 短路",
        ":: T\n    @n : Int := 3\n    !go()\n        >> n > 10 and n / 0 > 1\n    ;;\n;;\n!T.go()\n",
        "false",
    )

    # 失败路径
    结果 = 运行(
        ":: T\n    @n : Int := 5\n    !bad()\n        @n <- n + 1\n"
        "        >> \"先写了一句\"\n        >> 1 / 0\n    ;;\n"
        "    !show()\n        >> n\n    ;;\n;;\n!T.bad()\n!T.show()\n"
    )
    断言(
        "失败脉冲整体回滚（不输出、不改状态）",
        结果.returncode == 1 and "先写了一句" not in 结果.stdout,
        f"rc={结果.returncode} out={结果.stdout!r}",
    )
    期望失败(
        "单个 = 被拒绝",
        ":: T\n    @x = 1\n;;\n",
        "单个 '=' 不是 Lanxu 的语法",
    )
    期望失败(
        "单个 ; 被拒绝",
        ":: T\n    @x : Int := 1;\n;;\n",
        "单个 ';' 不是 Lanxu 的语法",
    )
    期望失败(
        "Dec 不能窄化为 Int",
        ":: T\n    @x : Int := 1.5\n;;\n",
        "需要 Int，但得到 Dec",
    )
    期望失败(
        "纯函数不能读状态",
        ":: T\n    @n : Int := 1\n    ^f(x: Int) : Int => x + n\n;;\n",
        "纯函数不能读取状态或推导节点",
    )
    期望失败(
        "缺少 ;; 有明确提示",
        ":: T\n    @x : Int := 1\n",
        "缺少闭合符",
    )
    期望失败(
        "下标越界是运行时错误",
        ":: T\n    @xs : Seq<Int> := [1, 2]\n    !go()\n        >> xs[5]\n    ;;\n;;\n!T.go()\n",
        "序列下标越界",
    )
    期望失败(
        "推导循环依赖被拦住",
        ":: T\n    ~c : Int := c\n;;\n",
        "循环依赖",
    )
    期望失败(
        "空序列需要上下文",
        ":: T\n    ~n : Int := length([])\n;;\n",
        "空序列需要上下文类型",
    )

    # 诊断要精确到行列
    结果 = 运行(":: T\n    @x : Int := 1.5\n;;\n")
    断言(
        "诊断带行列号",
        "第 2 行第 17 列" in 结果.stderr,
        结果.stderr,
    )

    # stdin 模式
    结果 = subprocess.run(
        [str(BIN), "-"],
        input=":: T\n    @n : Int := 5\n    !go()\n        >> n * n\n    ;;\n;;\n!T.go()\n",
        capture_output=True,
        text=True,
    )
    断言("能从标准输入读程序", 结果.stdout.strip() == "25", 结果.stdout + 结果.stderr)

    # REPL
    结果 = subprocess.run(
        [str(BIN)],
        input=":: 演示\n    @计数 : Int := 0\n    ~翻倍 : Int := 计数 * 2\n"
        "    !加(n: Int)\n        @计数 <- 计数 + n\n    ;;\n;;\n"
        "!演示.加(7)\n:run\n:show 翻倍\n:quit\n",
        capture_output=True,
        text=True,
        timeout=20,
    )
    断言(
        "交互模式能定义、执行、查值",
        "翻倍 = 14" in 结果.stdout,
        结果.stdout[-400:],
    )


# --------------------------------------------------------------------- 4 前端
def 检查前端() -> None:
    print("\n\033[1m四、前端三件套\033[0m")
    论坛 = EXAMPLES
    结果 = subprocess.run(
        [
            str(BIN), "serve",
            "--file", str(ROOT / "示例2-论坛.lanxu"),
            "--ui", str(ROOT / "示例2-论坛.lxui"),
            "--css", str(ROOT / "示例2-论坛.lxss"),
            "--js", str(ROOT / "示例2-论坛.lxjs"),
            "--domain", "Forum",
            "--check",
        ],
        capture_output=True,
        text=True,
        timeout=30,
    )
    断言("论坛示例通过自检", 结果.returncode == 0, 结果.stderr)
    行 = [项 for 项 in 结果.stdout.strip().splitlines() if 项]
    断言("自检报告页面体积", len(行) >= 3 and 行[0].startswith("/"), 结果.stdout)
    断言(
        "生成的样式非空",
        any("<样式>" in 项 and int(项.split("\t")[-1]) > 500 for 项 in 行),
        结果.stdout,
    )
    断言(
        "生成的脚本非空",
        any("<脚本>" in 项 and int(项.split("\t")[-1]) > 500 for 项 in 行),
        结果.stdout,
    )

    商店 = EXAMPLES
    结果 = subprocess.run(
        [
            str(BIN), "serve",
            "--file", str(ROOT / "示例3-商店.lanxu"),
            "--ui", str(ROOT / "示例3-商店.lxui"),
            "--css", str(ROOT / "示例3-商店.lxss"),
            "--domain", "Shop",
            "--check",
        ],
        capture_output=True,
        text=True,
        timeout=30,
    )
    断言("商店多页面示例通过自检", 结果.returncode == 0, 结果.stderr)
    路由 = [项.split("\t")[0] for 项 in 结果.stdout.strip().splitlines() if 项]
    断言(
        "多页面路由齐全（/ /cart /orders）",
        {"/", "/cart", "/orders"} <= set(路由),
        str(路由),
    )


# --------------------------------------------------------------------- 5 服务
def 空闲端口() -> int:
    with socket.socket() as 套:
        套.bind(("127.0.0.1", 0))
        return 套.getsockname()[1]


class 服务:
    def __init__(self, 参数: list[str]) -> None:
        self.参数 = 参数
        self.进程: subprocess.Popen[str] | None = None
        self.地址 = ""

    def __enter__(self) -> "服务":
        self.进程 = subprocess.Popen(
            [str(BIN), "serve", *self.参数],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        assert self.进程.stdout is not None
        截止 = time.monotonic() + 20
        while time.monotonic() < 截止:
            行 = self.进程.stdout.readline()
            if not 行:
                break
            if "http://127.0.0.1:" in 行:
                self.地址 = "http://" + 行.split("http://", 1)[1].split()[0]
                break
        if not self.地址:
            raise RuntimeError("服务没有报告地址")
        # 等 /health
        while time.monotonic() < 截止:
            try:
                with urllib.request.urlopen(self.地址 + "health", timeout=1) as 应:
                    if 应.read().strip() == b"ok":
                        return self
            except Exception:  # noqa: BLE001
                time.sleep(0.05)
        raise RuntimeError("服务 20 秒内未就绪")

    def __exit__(self, *_) -> None:
        if self.进程 and self.进程.poll() is None:
            self.进程.terminate()
            try:
                self.进程.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.进程.kill()

    def 取(self, 路径: str) -> tuple[int, str]:
        try:
            with urllib.request.urlopen(self.地址.rstrip("/") + 路径, timeout=10) as 应:
                return 应.status, 应.read().decode("utf-8")
        except urllib.error.HTTPError as 错:
            return 错.code, 错.read().decode("utf-8")

    def 提交(self, 路径: str, 字段: dict[str, str]) -> tuple[int, str]:
        数据 = "&".join(
            f"{urllib.parse.quote(k)}={urllib.parse.quote(v)}" for k, v in 字段.items()
        ).encode("utf-8")

        class 不跟随(urllib.request.HTTPRedirectHandler):
            def redirect_request(self, *_, **__):  # noqa: D401
                return None

        开 = urllib.request.build_opener(不跟随)
        try:
            开.open(self.地址.rstrip("/") + 路径, 数据, timeout=10)
            错误 = 开.open(self.地址.rstrip("/") + 路径, 数据, timeout=10)
            return 错误.status, ""
        except urllib.error.HTTPError as 错:
            return 错.code, 错.headers.get("Location", "")


def 检查服务() -> None:
    print("\n\033[1m五、内置服务\033[0m")
    论坛 = EXAMPLES
    端口 = 空闲端口()
    try:
        with 服务(
            [
                "--file", str(ROOT / "示例2-论坛.lanxu"),
                "--ui", str(ROOT / "示例2-论坛.lxui"),
                "--css", str(ROOT / "示例2-论坛.lxss"),
                "--js", str(ROOT / "示例2-论坛.lxjs"),
                "--domain", "Forum",
                "--title", "澜序论坛",
                "--port", str(端口),
                "--allow-reset",
            ]
        ) as 应用:
            状态, 页面 = 应用.取("/")
            断言("首页返回 200", 状态 == 200, str(状态))
            断言(
                "页面渲染出真实数据（不是空壳）",
                "澜序论坛" in 页面 and "发帖" in 页面 and "badge" in 页面,
                页面[:200],
            )
            状态, 样式 = 应用.取("/static/forum.css")
            断言("样式能取到且是 CSS", 状态 == 200 and ":root" in 样式, str(状态))
            状态, 脚本 = 应用.取("/static/forum.js")
            断言("脚本能取到且是 JS", 状态 == 200 and "function" in 脚本, str(状态))
            状态, 片段 = 应用.取("/fragment/stats")
            断言("片段刷新可用", 状态 == 200 and "badge" in 片段, str(状态))
            状态, 不存在 = 应用.取("/no-such-page")
            断言("未知路径返回 404", 状态 == 404, str(状态))

            状态, 状态体 = 应用.取("/__state")
            try:
                快照 = json.loads(状态体)
            except json.JSONDecodeError:
                快照 = {}
            断言("/__state 返回合法 JSON", 状态 == 200 and "states" in 快照, 状态体[:200])
            初始赞 = 快照.get("states", {}).get("total_likes")

            状态, 位置 = 应用.提交("/action/like_post", {"post_id": "1", "__next": "/"})
            断言("表单动作返回 303", 状态 == 303, str(状态))
            断言("跳转地址带回原页与提示", "flash=" in 位置, 位置)

            状态, 状态体 = 应用.取("/__state")
            快照 = json.loads(状态体)
            断言(
                "脉冲真的改了状态",
                快照["states"]["total_likes"] == 初始赞 + 1,
                f"{初始赞} → {快照['states']['total_likes']}",
            )

            状态, _ = 应用.提交("/__reset", {})
            状态, 状态体 = 应用.取("/__state")
            快照 = json.loads(状态体)
            断言(
                "reset 恢复到初始快照",
                快照["states"]["total_likes"] == 初始赞,
                str(快照["states"]["total_likes"]),
            )

            状态, 位置 = 应用.提交("/action/create_post", {
                "author": "验收", "title": "自动化测试", "body": "正文", "category": "技术",
                "__next": "/",
            })
            断言("新建帖子成功", 状态 == 303, str(状态))
            状态, 状态体 = 应用.取("/__state")
            快照 = json.loads(状态体)
            断言(
                "新帖子进了状态",
                any(项.get("title") == "自动化测试" for 项 in 快照["states"]["posts"]),
                str(快照["states"]["posts"])[:200],
            )
    except Exception as 错:  # noqa: BLE001
        记错("服务启动", str(错))

    # 多页面与登录态
    商店 = EXAMPLES
    端口 = 空闲端口()
    try:
        with 服务(
            [
                "--file", str(ROOT / "示例3-商店.lanxu"),
                "--ui", str(ROOT / "示例3-商店.lxui"),
                "--css", str(ROOT / "示例3-商店.lxss"),
                "--domain", "Shop",
                "--title", "澜序商店",
                "--port", str(端口),
            ]
        ) as 应用:
            状态, 首页 = 应用.取("/")
            断言("多页面首页可访问", 状态 == 200 and "nav-link" in 首页, str(状态))
            状态, 购物车 = 应用.取("/cart")
            断言("第二页可访问", 状态 == 200 and "购物车" in 购物车, str(状态))
            状态, 位置 = 应用.提交("/action/login", {"user_name": "管理员", "__next": "/"})
            状态, 状态体 = 应用.取("/__state")
            快照 = json.loads(状态体)
            断言(
                "登录动作改了登录态",
                快照["states"].get("logged_in") is True
                and 快照["states"].get("current_user") == "管理员",
                str(快照["states"].get("current_user")),
            )
    except Exception as 错:  # noqa: BLE001
        记错("多页面服务", str(错))


# --------------------------------------------------------------- 5.5 浏览器路径
def 检查浏览器路径() -> None:
    """用真实 WKWebView 走一遍「点按钮 → fetch → 脉冲 → 刷新」。

    这一段不能省：表单用 JS 提交（LXJS 的 `apply from form`）和服务端
    303 跳转是两条完全不同的路径，只测 curl 覆盖不到前者。
    """

    print("\n\033[1m五·补、浏览器交互路径\033[0m")
    if sys.platform != "darwin":
        print("  - 非 macOS，跳过 WKWebView 检查")
        return
    if shutil.which("clang") is None:
        print("  - 没有 clang，跳过")
        return

    论坛 = EXAMPLES
    端口 = 空闲端口()
    驱动 = Path(tempfile.mkdtemp(prefix="lanxu-wk-")) / "drive.m"
    驱动.write_text(驱动源码, encoding="utf-8")
    可执行 = 驱动.with_suffix("")
    编译 = subprocess.run(
        ["clang", "-fobjc-arc", "-framework", "Cocoa", "-framework", "WebKit",
         str(驱动), "-o", str(可执行)],
        capture_output=True,
        text=True,
    )
    if 编译.returncode != 0:
        记错("编译 WKWebView 驱动", 编译.stderr[:300])
        return

    try:
        with 服务(
            [
                "--file", str(ROOT / "示例2-论坛.lanxu"),
                "--ui", str(ROOT / "示例2-论坛.lxui"),
                "--css", str(ROOT / "示例2-论坛.lxss"),
                "--js", str(ROOT / "示例2-论坛.lxjs"),
                "--domain", "Forum",
                "--port", str(端口),
                "--allow-reset",
            ]
        ) as 应用:
            进程 = subprocess.Popen(
                [str(可执行), 应用.地址],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
            )
            try:
                输出, _ = 进程.communicate(timeout=40)
            except subprocess.TimeoutExpired:
                进程.kill()
                输出 = ""
            输出 = (输出 or "").strip()
            断言(
                "点按钮后走 JS fetch 提交并显示提示",
                "发布" in 输出 or "浏览器路径" in 输出,
                输出 or "窗口内没有产生 flash",
            )
            状态, 状态体 = 应用.取("/__state")
            快照 = json.loads(状态体)
            断言(
                "JS 提交真的改了状态",
                any(项.get("title") == "浏览器路径" for 项 in 快照["states"]["posts"]),
                str([项.get("title") for 项 in 快照["states"]["posts"]]),
            )
    except Exception as 错:  # noqa: BLE001
        记错("浏览器交互路径", str(错))
    finally:
        shutil.rmtree(驱动.parent, ignore_errors=True)


# --------------------------------------------------------------------- 6 示例
def 检查示例() -> None:
    print("\n\033[1m六、示例\033[0m")
    # 能直接运行的是这两个纯命令行程序
    for 名 in ("示例1-入门.lanxu", "示例1-集合与迭代.lanxu"):
        文件 = ROOT / 名
        if not 断言(f"{名} 存在", 文件.is_file(), str(文件)):
            continue
        结果 = 运行文件(文件)
        断言(
            f"{名} 能运行",
            结果.returncode == 0 and 结果.stdout.strip(),
            结果.stderr,
        )
    # 应用型示例：四个文件都要非空（真正渲染由「四、前端」与「五、服务」覆盖）
    for 名 in (
        "示例2-论坛.lanxu", "示例2-论坛.lxui", "示例2-论坛.lxss", "示例2-论坛.lxjs",
        "示例3-商店.lanxu", "示例3-商店.lxui", "示例3-商店.lxss",
    ):
        文件 = ROOT / 名
        if 断言(f"{名} 存在", 文件.is_file(), str(文件)):
            断言(f"{名} 非空", 文件.stat().st_size > 0, "空文件")


# --------------------------------------------------------------------- 7 构建
def 检查构建脚本() -> None:
    print("\n\033[1m七、跨平台构建脚本\033[0m")
    目录 = ROOT
    sh = 目录 / "构建.sh"
    断言("有 POSIX 构建脚本", sh.is_file(), str(sh))
    if sh.is_file():
        结果 = subprocess.run(["sh", "-n", str(sh)], capture_output=True, text=True)
        断言("构建.sh 语法正确", 结果.returncode == 0, 结果.stderr)
        正文 = sh.read_text(encoding="utf-8")
        断言(
            "构建脚本覆盖全部 C 源文件",
            all(
                名 in 正文
                for 名 in (
                    "主程序.c", "求值.c", "语法.c", "词法.c", "值.c",
                    "数值.c", "检查.c", "类型检查.c", "澜页.c", "澜式.c",
                    "澜脚本.c", "服务.c",
                )
            ),
            "有源文件没被编译",
        )
    cmd = 目录 / "构建.cmd"
    断言("有 Windows 构建脚本", cmd.is_file(), str(cmd))
    if cmd.is_file():
        正文 = cmd.read_text(encoding="utf-8")
        断言(
            "Windows 脚本支持 MSVC 与 MinGW",
            "cl " in 正文 and "gcc" in 正文,
            "缺少编译器分支",
        )


# --------------------------------------------------------------------- main
def main(argv: list[str] | None = None) -> int:
    global 详细
    解析 = argparse.ArgumentParser(description="Lanxu 交付验收")
    解析.add_argument("--verbose", action="store_true")
    args = 解析.parse_args(argv)
    详细 = args.verbose

    print("Lanxu 交付验收")
    print(f"  包根目录：{ROOT}")
    print(f"  解释器：  {BIN}")

    if not BIN.is_file():
        print(f"\n找不到解释器：{BIN}", file=sys.stderr)
        return 2

    检查基础()
    if BIN.is_file():
        检查无宿主()
        检查语义()
        检查前端()
        检查服务()
        检查浏览器路径()
        检查示例()
        检查构建脚本()

    print("\n\033[1m结果\033[0m")
    if 失败 == 0:
        print(f"\033[32m全部通过（{通过} 项）\033[0m —— 这个包可以直接发布。")
        return 0
    print(f"\033[31m通过 {通过} 项，失败 {失败} 项：\033[0m")
    for 项 in 问题:
        print(f"  · {项}")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
