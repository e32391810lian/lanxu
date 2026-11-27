#!/usr/bin/env python3
"""金标准对拍：19 个用例，逐个比对退出码与标准输出。

    python3 对照测试.py           跑全部
    python3 对照测试.py -v        顺带打印每条输出

用例是 `用例-<名字>.lanxu`，期望是 `期望-<名字>.txt`，两两配对。
期望文件第一行是期望退出码，其余是期望的标准输出。
不需要任何其它语言运行时。
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

根 = Path(__file__).resolve().parent
解释器 = 根 / "lanxu"


def main(argv: list[str] | None = None) -> int:
    解析 = argparse.ArgumentParser(description="Lanxu 金标准对拍")
    解析.add_argument("-v", "--verbose", action="store_true")
    args = 解析.parse_args(argv)

    if not 解释器.is_file():
        print(f"找不到解释器：{解释器}", file=sys.stderr)
        return 2

    用例们 = sorted(根.glob("用例-*.lanxu"))
    if not 用例们:
        print("没有找到用例-*.lanxu", file=sys.stderr)
        return 2

    通过 = 0
    失败 = 0
    for 用例 in 用例们:
        名字 = 用例.stem.removeprefix("用例-")
        期望文件 = 根 / f"期望-{名字}.txt"
        if not 期望文件.is_file():
            print(f"失败：{用例.name}：缺少期望-{名字}.txt")
            失败 += 1
            continue

        正文 = 期望文件.read_text(encoding="utf-8")
        行们 = 正文.splitlines()
        # 格式：第一行「退出码 N」，第二行「--- stdout ---」，其余是标准输出
        期望码 = 0
        if 行们 and 行们[0].startswith("退出码"):
            期望码 = int(行们[0].split()[-1])
            行们 = 行们[1:]
        if 行们 and 行们[0].strip() == "--- stdout ---":
            行们 = 行们[1:]
        # 末尾可能还有「--- stderr ---」段；标准输出在它之前
        for i, 行 in enumerate(行们):
            if 行.strip().startswith("--- stderr"):
                行们 = 行们[:i]
                break
        期望出 = "\n".join(行们).rstrip("\n")

        结果 = subprocess.run(
            [str(解释器), str(用例)], capture_output=True, text=True, timeout=30
        )
        实际出 = 结果.stdout.rstrip("\n")
        if args.verbose:
            print(f"  {名字}\n    期望码={期望码} 实际码={结果.returncode}")
            print(f"    输出={实际出!r}")

        if 结果.returncode != 期望码:
            print(f"失败：{用例.name}：退出码 {结果.returncode}，期望 {期望码}")
            if 结果.stderr.strip():
                print(f"      {结果.stderr.strip().splitlines()[0]}")
            失败 += 1
            continue
        if 实际出 != 期望出:
            print(f"失败：{用例.name}：输出不一致")
            print(f"      期望 {期望出!r}")
            print(f"      实际 {实际出!r}")
            失败 += 1
            continue

        通过 += 1
        print(f"通过 {用例.name}")

    print(f"\n{通过}/{通过 + 失败} 通过")
    return 0 if 失败 == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
