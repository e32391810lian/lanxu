@echo off
REM 构建 Lanxu 解释器（Windows）。
REM
REM   构建.cmd
REM
REM 依次尝试 cl（MSVC）、gcc、clang、cc，找到哪个用哪个。
REM 产物是 lanxu.exe，与分发的二进制同名。
setlocal enabledelayedexpansion
cd /d "%~dp0"

set SRC=主程序.c 求值.c 语法.c 词法.c 值.c 数值.c 检查.c 类型检查.c 澜页.c 澜式.c 澜脚本.c 服务.c

where cl >nul 2>nul
if !errorlevel! equ 0 (
    echo 使用编译器：MSVC
    cl /nologo /std:c11 /O2 /W3 /utf-8 %SRC% /Fe:lanxu.exe /link ws2_32.lib
    if !errorlevel! neq 0 goto :failed
    goto :built
)

for %%C in (gcc clang cc) do (
    where %%C >nul 2>nul
    if !errorlevel! equ 0 (
        echo 使用编译器：%%C
        %%C -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter %SRC% -o lanxu.exe
        if !errorlevel! neq 0 goto :failed
        goto :built
    )
)

echo 找不到 C 编译器。请安装以下任一：
echo   * Visual Studio Build Tools（cl）
echo   * MSYS2 / MinGW-w64（gcc）
exit /b 1

:failed
echo 构建失败。
exit /b 1

:built
for %%F in (lanxu.exe) do echo 已生成：lanxu.exe（%%~zF 字节）
exit /b 0
