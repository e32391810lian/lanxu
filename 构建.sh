#!/bin/sh
# 构建 Lanxu 解释器（macOS / Linux）。
#
#   ./构建.sh
#
# 只依赖系统自带的 C 编译器（macOS 自带 clang、Linux 的 cc），不依赖第三方库。
# 产物是 ./lanxu —— 与分发的那个二进制同名同位置，方便直接替换。
set -e
cd "$(dirname "$0")"

CCBIN="${CC:-cc}"
OPT="-O2"
WARN="-Wall -Wextra -Wno-unused-parameter"
# Linux 上 pthread 不是默认链接的；macOS 不需要。
LINK=""
[ "$(uname -s)" = "Linux" ] && LINK="-pthread"

echo "使用编译器：$("$CCBIN" --version | head -1)"

"$CCBIN" -std=c11 "$OPT" $WARN \
    主程序.c 求值.c 语法.c 词法.c \
    值.c 数值.c 检查.c 类型检查.c \
    澜页.c 澜式.c 澜脚本.c 服务.c \
    $LINK -o lanxu.new

# 先编译到临时名，成功了再替换：构建失败时不会留下半个可执行文件。
mv lanxu.new lanxu
chmod +x lanxu
echo "已生成：./lanxu（$(wc -c < lanxu | tr -d ' ') 字节）"

# macOS 双击 .app：如果同目录有 bundle 就一并更新。
if [ "$(uname -s)" = "Darwin" ] && [ -d "Lanxu 解释器.app" ] && command -v codesign >/dev/null 2>&1; then
    cp lanxu "Lanxu 解释器.app/Contents/MacOS/lanxu"
    codesign --force --deep --sign - "Lanxu 解释器.app" >/dev/null 2>&1 || true
    echo "已更新并签名：Lanxu 解释器.app"
fi
