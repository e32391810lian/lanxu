/* 服务.h —— 内置 HTTP 服务（无宿主）
 *
 * 这是 lanxu 的 `serve` 子命令：解析 .lanxu 领域、.lxui 页面、.lxss 样式与
 * .lxjs 脚本，把页面渲染成 HTML，并把表单 POST 翻译成 Lanxu 脉冲。
 *
 * 它不是语言的一部分：语言层没有网络、文件、时钟。这一层刻意只做五件事——
 * 路由、表单解析、把字符串按形参类型转换、调用脉冲、把快照编码成 JSON 供
 * 自动化断言。没有会话、没有数据库、没有模板缓存。
 */
#ifndef LANXU_服务_H
#define LANXU_服务_H

#include "求值.h"
#include "澜页.h"

#include <stddef.h>

typedef struct {
    const char *领域文件;
    const char *页面文件;
    const char *样式文件;   /* .lxss；NULL 表示用内置 CSS */
    const char *脚本文件;   /* .lxjs；NULL 表示不生成 JS */
    const char *内置样式;   /* 没有 .lxss 时直接发这段 CSS */
    const char *领域名;
    const char *标题;
    const char *默认路径;
    int 端口;               /* 0 = 让系统分配 */
    int 允许重置;           /* POST /__reset */
    int 安静;               /* 不打印每条请求 */
    /* 宿主注入模板的变量（会话角色等）；值按文本处理。 */
    const 澜页绑定 *绑定;
    int 绑定数;
    /* 不 listen，只把每种渲染结果写到 stdout（自检/静态导出用）。
     * 导出时 导出路径 是页面地址，导出文件 非空则追加写入该目录。 */
    int 自检;
} 服务选项;

/* 起服务并阻塞。返回 0 正常退出，非 0 是启动失败（错误已打印）。
 * 端口为 0 时系统分配，启动后打印实际地址。 */
int 服务_运行(const 服务选项 *选项);

/* `lanxu serve ...` 的命令行入口：解析参数、读内置 CSS、调用 服务_运行。 */
int 服务_命令行(int 参数数, char **参数);

#endif
