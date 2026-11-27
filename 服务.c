/* 服务.c —— 内置 HTTP 服务
 *
 * 用 POSIX socket 手写的一个小服务：单进程、多线程，每个请求一个连接。
 * 为什么要自己写而不是拉一个库：交付目标是「一个可执行文件，只依赖 libc」，
 * 解释器本身已经如此，服务层没有理由破坏这一条。
 *
 * 路由与参考实现 lanxu/browser/app.py 一致：
 *   GET  /                     默认页
 *   GET  /<page path>          显式 path 的页面
 *   GET  /static/<name>.css    编译后的样式（.lxss）或内置 CSS
 *   GET  /static/forum.js      编译后的客户端脚本（.lxjs）
 *   GET  /fragment/<id>        片段刷新
 *   GET  /health               就绪探针
 *   GET  /__state              快照 JSON（自动化断言用，只读）
 *   GET  /favicon.ico          204
 *   POST /action/<pulse>       表单动作 → Lanxu 脉冲 → 303 回原页
 *   POST /__reset              回到种子状态（需 --allow-reset）
 */

#include "服务.h"

#include "澜页.h"
#include "检查.h"
#include "平台.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- 小工具 */
static void 致命服(const char *消息)
{
    fprintf(stderr, "lanxu: %s\n", 消息);
    exit(70);
}

static void *分服(size_t 大小)
{
    void *指针 = calloc(1, 大小 ? 大小 : 1);
    if (!指针) 致命服("内存不足");
    return 指针;
}

static char *复服(const char *源)
{
    if (!源) 源 = "";
    size_t 长 = strlen(源);
    char *目标 = (char *)分服(长 + 1);
    memcpy(目标, 源, 长 + 1);
    return 目标;
}

typedef struct {
    char *文本;
    size_t 长;
    size_t 容量;
} 服缓冲;

static void 服_追加(服缓冲 *缓, const char *文本, size_t 长)
{
    if (缓->长 + 长 + 1 > 缓->容量) {
        size_t 新 = 缓->容量 ? 缓->容量 : 256;
        while (新 < 缓->长 + 长 + 1) 新 *= 2;
        缓->文本 = (char *)realloc(缓->文本, 新);
        if (!缓->文本) 致命服("内存不足");
        缓->容量 = 新;
    }
    memcpy(缓->文本 + 缓->长, 文本, 长);
    缓->长 += 长;
    缓->文本[缓->长] = '\0';
}

static void 服_追加串(服缓冲 *缓, const char *文本)
{
    服_追加(缓, 文本, strlen(文本));
}

static char *读文件(const char *路径, char *错误, size_t 错误容量)
{
    FILE *文件 = fopen(路径, "rb");
    if (!文件) {
        snprintf(错误, 错误容量, "无法打开文件：%s", 路径);
        return NULL;
    }
    if (fseek(文件, 0, SEEK_END) != 0) {
        fclose(文件);
        snprintf(错误, 错误容量, "无法读取文件：%s", 路径);
        return NULL;
    }
    long 长 = ftell(文件);
    if (长 < 0) {
        fclose(文件);
        snprintf(错误, 错误容量, "无法读取文件：%s", 路径);
        return NULL;
    }
    rewind(文件);
    char *内容 = (char *)分服((size_t)长 + 1);
    size_t 读 = fread(内容, 1, (size_t)长, 文件);
    fclose(文件);
    内容[读] = '\0';
    return 内容;
}

/* percent-decode；非法序列原样保留。 */
static char *解码(const char *源)
{
    服缓冲 出 = {0};
    服_追加(&出, "", 0);
    for (size_t i = 0; 源[i]; i++) {
        if (源[i] == '%' && 源[i + 1] && 源[i + 2]) {
            int 高 = 源[i + 1], 低 = 源[i + 2];
            int 转 = -1;
            if (高 >= '0' && 高 <= '9') 转 = (高 - '0') << 4;
            else if (高 >= 'A' && 高 <= 'F') 转 = (高 - 'A' + 10) << 4;
            else if (高 >= 'a' && 高 <= 'f') 转 = (高 - 'a' + 10) << 4;
            if (转 >= 0) {
                if (低 >= '0' && 低 <= '9') 转 |= 低 - '0';
                else if (低 >= 'A' && 低 <= 'F') 转 |= 低 - 'A' + 10;
                else if (低 >= 'a' && 低 <= 'f') 转 |= 低 - 'a' + 10;
                else 转 = -1;
            }
            if (转 >= 0) {
                char 字 = (char)转;
                服_追加(&出, &字, 1);
                i += 2;
                continue;
            }
        }
        服_追加(&出, 源 + i, 1);
    }
    return 出.文本;
}

/* percent-encode，等价于 Python urlencode 对单个值的行为（空格 → +）。 */
static void 编码值(服缓冲 *出, const char *文本)
{
    static const char *十六 = "0123456789ABCDEF";
    for (const unsigned char *游 = (const unsigned char *)文本; *游; 游++) {
        unsigned char 字 = *游;
        if ((字 >= 'A' && 字 <= 'Z') || (字 >= 'a' && 字 <= 'z') ||
            (字 >= '0' && 字 <= '9') || 字 == '_' || 字 == '.' || 字 == '-' ||
            字 == '~') {
            服_追加(出, (const char *)游, 1);
        } else if (字 == ' ') {
            服_追加(出, "+", 1);
        } else {
            char 转[3] = {'%', 十六[字 >> 4], 十六[字 & 0x0F]};
            服_追加(出, 转, 3);
        }
    }
}

/* JSON 字符串（与 json.dumps(ensure_ascii=False) 等价）。 */
static void 输出JSON串(服缓冲 *出, const char *文本)
{
    服_追加(出, "\"", 1);
    for (const unsigned char *游 = (const unsigned char *)文本; *游; 游++) {
        switch (*游) {
        case '"': 服_追加串(出, "\\\""); break;
        case '\\': 服_追加串(出, "\\\\"); break;
        case '\n': 服_追加串(出, "\\n"); break;
        case '\r': 服_追加串(出, "\\r"); break;
        case '\t': 服_追加串(出, "\\t"); break;
        case '\b': 服_追加串(出, "\\b"); break;
        case '\f': 服_追加串(出, "\\f"); break;
        default:
            if (*游 < 0x20) {
                char 小[8];
                snprintf(小, sizeof(小), "\\u%04x", *游);
                服_追加串(出, 小);
            } else {
                服_追加(出, (const char *)游, 1);
            }
            break;
        }
    }
    服_追加(出, "\"", 1);
}

/* 把 Lanxu 值编码成 JSON。Dec 用字符串保留 28 位精度。 */
static void 值转JSON(服缓冲 *出, const 值 *项)
{
    if (!项) {
        服_追加串(出, "null");
        return;
    }
    switch (项->类型) {
    case 值_整数: {
        char *文本 = 值_转文本(项);
        服_追加串(出, 文本);
        free(文本);
        break;
    }
    case 值_小数: {
        char *文本 = 值_转文本(项);
        输出JSON串(出, 文本);
        free(文本);
        break;
    }
    case 值_真假:
        服_追加串(出, 项->体.真假 ? "true" : "false");
        break;
    case 值_文本:
        输出JSON串(出, 项->体.文本.文本);
        break;
    case 值_序列:
        服_追加(出, "[", 1);
        for (int i = 0; i < 项->体.序列.数量; i++) {
            if (i) 服_追加串(出, ", ");
            值转JSON(出, 项->体.序列.项[i]);
        }
        服_追加(出, "]", 1);
        break;
    case 值_映射:
        服_追加(出, "{", 1);
        for (int i = 0; i < 项->体.映射.数量; i++) {
            if (i) 服_追加串(出, ", ");
            char *键 = 值_转文本(项->体.映射.键[i]);
            输出JSON串(出, 键);
            free(键);
            服_追加串(出, ": ");
            值转JSON(出, 项->体.映射.值[i]);
        }
        服_追加(出, "}", 1);
        break;
    case 值_记录:
        服_追加(出, "{", 1);
        for (int i = 0; i < 项->体.记录.数量; i++) {
            if (i) 服_追加串(出, ", ");
            输出JSON串(出, 项->体.记录.名[i]);
            服_追加串(出, ": ");
            值转JSON(出, 项->体.记录.值[i]);
        }
        服_追加(出, "}", 1);
        break;
    default:
        服_追加串(出, "null");
        break;
    }
}

/* ---------------------------------------------------------------- 应用 */
typedef struct {
    程序 *程序项;
    解释器 *解释器项;
    运行错误 错误;
    澜页文档 *文档;
    char *样式源;
    char *脚本源;
    char *内置样式;
    char *领域名;
    const 澜页绑定 *绑定;
    int 绑定数;
    char *标题;
    char *默认路径;
    int 允许重置;
    int 安静;
    /* 种子快照：/__reset 把它写回状态槽。 */
    值 ***种子状态;
    int *种子数量;
    int 领域数;
    平台互斥 锁;             /* 脉冲会改状态，渲染也会读：一把大锁够用。 */
} 应用;

static const char *页路径(应用 *项, 澜页 *页)
{
    if (页->路径) return 页->路径;
    return 项->默认路径 ? 项->默认路径 : "/";
}

/* 领域里是否有同名推导，且为真。 */
static int 推导为真(应用 *项, const char *名)
{
    值 *项值 = 解释器_快照值(项->解释器项, 项->领域名, 名);
    if (!项值) return 0;
    if (项值->类型 == 值_真假) return 项值->体.真假;
    if (项值->类型 == 值_文本 && 项值->体.文本.长 > 0) return 1;
    return 0;
}

/* 领域声明「跳转目标」推导时，脉冲之后去那里。 */
static char *跳转目标(应用 *项)
{
    值 *项值 = 解释器_快照值(项->解释器项, 项->领域名, "跳转目标");
    if (!项值 || 项值->类型 != 值_文本 || 项值->体.文本.长 == 0) return NULL;
    for (int i = 0; i < 项->文档->数量; i++) {
        const char *路径 = 页路径(项, &项->文档->页[i]);
        if (strcmp(路径, 项值->体.文本.文本) == 0) return 复服(路径);
    }
    return NULL;
}

/* 渲染一页；失败返回 NULL（错误已写进 错误）。调用方持锁。 */
static char *渲染页面(应用 *项, 澜页 *页, const char *路径, const char *消息,
                      char *错误, size_t 错误容量)
{
    char *标题 = 页->标题 ? 页->标题 : 项->标题;
    return 澜页_渲染(项->解释器项, 项->领域名, 项->文档, 页, 路径, 消息 ? 消息 : "",
                     "/static/forum.css", 标题, 推导为真(项, "需要登录"),
                     项->绑定, 项->绑定数, 错误, 错误容量);
}

/* send() 可能只写出一部分（大页面、慢客户端），必须循环到写完。
 * 少了这个循环，浏览器会一直等剩下那截，页面永远停在「载入中」。 */
static int 全部发送(平台套接字 连接, const char *数据, size_t 长)
{
    size_t 已发 = 0;
    while (已发 < 长) {
        long 得 = (long)send(连接, 数据 + 已发, (int)(长 - 已发), 0);
        if (得 < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (得 == 0) return -1;
        已发 += (size_t)得;
    }
    return 0;
}

static void 发送(应用 *项, 平台套接字 连接, int 状态, const char *类型, const char *体,
                 size_t 长)
{
    (void)项;
    char 头[512];
    int 头长 = snprintf(头, sizeof(头),
                        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                        状态, 状态 == 200 ? "OK" : 状态 == 204 ? "No Content"
                              : 状态 == 303 ? "See Other" : 状态 == 403 ? "Forbidden"
                              : 状态 == 404 ? "Not Found" : "Internal Server Error",
                        类型, 长);
    全部发送(连接, 头, (size_t)头长);
    if (长) 全部发送(连接, 体, 长);
    平台_半关闭(连接);
}

static void 发送跳转(平台套接字 连接, const char *位置)
{
    char 头[512];
    int 头长 = snprintf(头, sizeof(头),
                        "HTTP/1.1 303 See Other\r\nLocation: %s\r\n"
                        "Content-Length: 0\r\nConnection: close\r\n\r\n",
                        位置);
    全部发送(连接, 头, (size_t)头长);
    平台_半关闭(连接);
}

static void 发送HTML(平台套接字 连接, int 状态, const char *体)
{
    char 头[512];
    int 头长 = snprintf(头, sizeof(头),
                        "HTTP/1.1 %d OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                        "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        状态, strlen(体));
    全部发送(连接, 头, (size_t)头长);
    全部发送(连接, 体, strlen(体));
    平台_半关闭(连接);
}

/* 表单字段：name → 最后一个值（与 parse_qs(...)[-1] 一致）。 */
typedef struct {
    char **名;
    char **值;
    int 数量;
} 表单;

static void 表单_置(表单 *表, const char *名, const char *值)
{
    for (int i = 0; i < 表->数量; i++) {
        if (strcmp(表->名[i], 名) == 0) {
            free(表->值[i]);
            表->值[i] = 复服(值);
            return;
        }
    }
    表->名 = (char **)realloc(表->名, (size_t)(表->数量 + 1) * sizeof(char *));
    表->值 = (char **)realloc(表->值, (size_t)(表->数量 + 1) * sizeof(char *));
    if (!表->名 || !表->值) 致命服("内存不足");
    表->名[表->数量] = 复服(名);
    表->值[表->数量] = 复服(值);
    表->数量++;
}

static const char *表单_取(表单 *表, const char *名)
{
    for (int i = 0; i < 表->数量; i++) {
        if (strcmp(表->名[i], 名) == 0) return 表->值[i];
    }
    return NULL;
}

static void 表单_释放(表单 *表)
{
    for (int i = 0; i < 表->数量; i++) {
        free(表->名[i]);
        free(表->值[i]);
    }
    free(表->名);
    free(表->值);
}

static void 解析表单(表单 *表, const char *体)
{
    const char *起 = 体;
    while (*起) {
        const char *与 = strchr(起, '&');
        size_t 段长 = 与 ? (size_t)(与 - 起) : strlen(起);
        if (段长) {
            char *段 = (char *)分服(段长 + 1);
            memcpy(段, 起, 段长);
            char *等 = strchr(段, '=');
            if (等) {
                *等 = '\0';
                char *键 = 解码(段);
                char *值 = 解码(等 + 1);
                表单_置(表, 键, 值);
                free(键);
                free(值);
            } else {
                char *键 = 解码(段);
                表单_置(表, 键, "");
                free(键);
            }
            free(段);
        }
        if (!与) break;
        起 = 与 + 1;
    }
}

/* 按形参类型把字符串转成值：Int / Dec / Bool / Text。 */
static 值 *按类型转换(const char *原文, 类型 *类型项, char *错误, size_t 错误容量,
                      const char *名)
{
    const char *种类 = 类型_名称(类型项);
    if (strcmp(种类, "Int") == 0) {
        char *尾 = NULL;
        long long 数 = strtoll(原文, &尾, 10);
        if (尾 == 原文 || *尾 != '\0') {
            snprintf(错误, 错误容量, "字段 '%s' 不是合法的 Int：'%s'", 名, 原文);
            return NULL;
        }
        return 值_新整数(数);
    }
    if (strcmp(种类, "Dec") == 0) {
        char *证 = (char *)分服(strlen(原文) + 1);
        memcpy(证, 原文, strlen(原文) + 1);
        小数 数;
        小数_初始化(&数);
        if (小数_自文本(&数, 证) != 0) {
            free(证);
            小数_释放(&数);
            snprintf(错误, 错误容量, "字段 '%s' 不是合法的 Dec：'%s'", 名, 原文);
            return NULL;
        }
        free(证);
        值 *结果 = 值_新小数(&数);
        小数_释放(&数);
        return 结果;
    }
    if (strcmp(种类, "Bool") == 0) {
        char 小[8];
        size_t 长 = strlen(原文);
        if (长 > sizeof(小) - 1) 长 = sizeof(小) - 1;
        for (size_t i = 0; i < 长; i++) {
            小[i] = (char)((原文[i] >= 'A' && 原文[i] <= 'Z') ? 原文[i] + 32 : 原文[i]);
        }
        小[长] = '\0';
        int 真 = strcmp(小, "true") == 0 || strcmp(小, "1") == 0 ||
                 strcmp(小, "on") == 0 || strcmp(小, "yes") == 0;
        return 值_新真假(真);
    }
    return 值_新文本(原文);
}

/* 快照里某个推导的文本值（用于 __state 里附加派生信息）。 */
static void 应答快照(应用 *项, 服缓冲 *出)
{
    服_追加串(出, "{\"domain\": ");
    输出JSON串(出, 项->领域名);
    服_追加串(出, ", \"title\": ");
    输出JSON串(出, 项->标题);
    服_追加串(出, ", \"states\": {");
    int 首 = 1;
    int 领域下标 = -1;
    for (int i = 0; i < 解释器_领域总数(项->解释器项); i++) {
        if (strcmp(解释器_领域名(项->解释器项, i), 项->领域名) == 0) {
            领域下标 = i;
            break;
        }
    }
    if (领域下标 >= 0) {
        int 条目数 = 解释器_快照条目数(项->解释器项, 领域下标);
        for (int i = 0; i < 条目数; i++) {
            if (!首) 服_追加串(出, ", ");
            首 = 0;
            输出JSON串(出, 解释器_快照条目名(项->解释器项, 领域下标, i));
            服_追加串(出, ": ");
            值转JSON(出, 解释器_快照条目值(项->解释器项, 领域下标, i));
        }
    }
    服_追加串(出, "}}");
}

static void 处理请求(应用 *项, 平台套接字 连接);

typedef struct {
    应用 *项;
    平台套接字 连接;
} 任务;

static void *线程体(void *参数)
{
    任务 *务 = (任务 *)参数;
    处理请求(务->项, 务->连接);
    平台_关闭套接字(务->连接);
    free(务);
    return NULL;
}

/* 从请求头里取 Content-Length。 */
static size_t 内容长度(const char *头)
{
    const char *找 = 平台_找子串(头, "Content-Length:");
    if (!找) return 0;
    找 += strlen("Content-Length:");
    while (*找 == ' ') 找++;
    return (size_t)strtoul(找, NULL, 10);
}

static void 处理请求(应用 *项, 平台套接字 连接)
{
    /* 先读完请求头（读到 \r\n\r\n），再按 Content-Length 读体。 */
    char *头 = (char *)分服(16384);
    size_t 已读 = 0;
    int 头完 = 0;
    while (已读 < 16383) {
        long 得 = (long)recv(连接, 头 + 已读, (int)(16383 - 已读), 0);
        if (得 <= 0) break;
        已读 += (size_t)得;
        头[已读] = '\0';
        if (strstr(头, "\r\n\r\n")) {
            头完 = 1;
            break;
        }
    }
    if (!头完) {
        free(头);
        发送HTML(连接, 400, "<h1>400 请求不完整</h1>");
        return;
    }
    char *头尾 = strstr(头, "\r\n\r\n");

    /* 请求行：METHOD SP PATH SP VERSION */
    char 方法[8] = {0};
    char *目标 = (char *)分服(4096);
    if (sscanf(头, "%7s %4095s", 方法, 目标) != 2) {
        free(头);
        free(目标);
        发送HTML(连接, 400, "<h1>400 请求行无效</h1>");
        return;
    }

    /* 查询串先拆掉：用 ?flash=... */
    char *问号 = strchr(目标, '?');
    char *查询 = NULL;
    if (问号) {
        *问号 = '\0';
        查询 = 问号 + 1;
    }

    /* 体：可能已经随头一起读进来了。 */
    char *体 = NULL;
    size_t 体长 = 内容长度(头);
    if (体长) {
        size_t 已有 = 已读 - (size_t)(头尾 + 4 - 头);
        体 = (char *)分服(体长 + 1);
        size_t 拷贝 = 已有 < 体长 ? 已有 : 体长;
        if (拷贝) memcpy(体, 头尾 + 4, 拷贝);
        size_t 还缺 = 体长 - 拷贝;
        while (还缺 > 0) {
            long 得 = (long)recv(连接, 体 + 拷贝, (int)还缺, 0);
            if (得 <= 0) break;
            拷贝 += (size_t)得;
            还缺 -= (size_t)得;
        }
        体[拷贝] = '\0';
    }

    char 错误[2048] = {0};

    if (strcmp(方法, "GET") == 0) {
        if (strcmp(目标, "/health") == 0) {
            发送(项, 连接, 200, "text/plain; charset=utf-8", "ok", 2);
            goto 结束;
        }
        if (strcmp(目标, "/favicon.ico") == 0) {
            发送(项, 连接, 204, "image/x-icon", "", 0);
            goto 结束;
        }
        if (strcmp(目标, "/static/forum.css") == 0) {
            平台_加锁(项->锁);
            char *css = 项->样式源
                            ? 澜式_编译(项->解释器项, 项->领域名, 项->样式源, 错误,
                                        sizeof(错误))
                            : 复服(项->内置样式 ? 项->内置样式 : "");
            平台_解锁(项->锁);
            if (!css) {
                发送(项, 连接, 500, "text/plain; charset=utf-8", 错误, strlen(错误));
                goto 结束;
            }
            发送(项, 连接, 200, "text/css; charset=utf-8", css, strlen(css));
            free(css);
            goto 结束;
        }
        if (strcmp(目标, "/static/forum.js") == 0) {
            if (!项->脚本源) {
                发送(项, 连接, 200, "text/javascript; charset=utf-8", "", 0);
                goto 结束;
            }
            char *js = 澜脚本_编译(项->脚本源, 错误, sizeof(错误));
            if (!js) {
                发送(项, 连接, 500, "text/plain; charset=utf-8", 错误, strlen(错误));
                goto 结束;
            }
            发送(项, 连接, 200, "text/javascript; charset=utf-8", js, strlen(js));
            free(js);
            goto 结束;
        }
        if (strcmp(目标, "/__state") == 0) {
            服缓冲 出 = {0};
            服_追加(&出, "", 0);
            平台_加锁(项->锁);
            应答快照(项, &出);
            平台_解锁(项->锁);
            发送(项, 连接, 200, "application/json; charset=utf-8", 出.文本,
                 strlen(出.文本));
            free(出.文本);
            goto 结束;
        }
        if (strncmp(目标, "/fragment/", 10) == 0) {
            const char *片段号 = 目标 + 10;
            澜页 *页 = NULL;
            /* 片段属于哪一页由查询串指定，默认是默认页。 */
            const char *页地址 = 项->默认路径 ? 项->默认路径 : "/";
            if (查询) {
                const char *找 = strstr(查询, "page=");
                if (找) {
                    char *值 = 解码(找 + 5);
                    页 = 澜页_按路径(项->文档, 值);
                    free(值);
                }
            }
            if (!页) 页 = 澜页_按路径(项->文档, 页地址);
            if (!页) 页 = &项->文档->页[0];
            平台_加锁(项->锁);
            char *片段 = 澜页_渲染片段(项->解释器项, 项->领域名, 页, 片段号,
                                       项->绑定, 项->绑定数, 错误, sizeof(错误));
            平台_解锁(项->锁);
            if (!片段) {
                发送(项, 连接, 404, "text/plain; charset=utf-8", 错误, strlen(错误));
                goto 结束;
            }
            发送(项, 连接, 200, "text/html; charset=utf-8", 片段, strlen(片段));
            free(片段);
            goto 结束;
        }

        /* 页面：/ 走默认页，其余按 path 精确匹配。 */
        澜页 *页 = 澜页_按路径(项->文档, 目标);
        if (!页 && strcmp(目标, 项->默认路径 ? 项->默认路径 : "/") == 0) {
            for (int i = 0; i < 项->文档->数量; i++) {
                if (!项->文档->页[i].路径) {
                    页 = &项->文档->页[i];
                    break;
                }
            }
        }
        if (!页) {
            发送HTML(连接, 404, "<h1>404</h1><p>页面不存在。</p>");
            goto 结束;
        }
        char *消息 = NULL;
        if (查询) {
            const char *找 = strstr(查询, "flash=");
            if (找) 消息 = 解码(找 + 6);
        }
        平台_加锁(项->锁);
        char *html = 渲染页面(项, 页, 页路径(项, 页), 消息 ? 消息 : "", 错误,
                              sizeof(错误));
        平台_解锁(项->锁);
        free(消息);
        if (!html) {
            char 页内[4096];
            snprintf(页内, sizeof(页内),
                     "<h1>LXUI 渲染失败</h1><pre>%s</pre>", 错误);
            发送HTML(连接, 500, 页内);
            goto 结束;
        }
        发送HTML(连接, 200, html);
        free(html);
        goto 结束;
    }

    if (strcmp(方法, "POST") == 0) {
        if (strcmp(目标, "/__reset") == 0) {
            if (!项->允许重置) {
                发送(项, 连接, 403, "text/plain; charset=utf-8",
                     "reset disabled; start the host with --allow-reset", 56);
                goto 结束;
            }
            平台_加锁(项->锁);
            for (int i = 0; i < 项->领域数; i++) {
                领域运行 *领域 = &项->解释器项->领域[i];
                for (int k = 0; k < 领域->状态数 && k < 项->种子数量[i]; k++) {
                    值_释放(领域->状态[k]);
                    领域->状态[k] = 值_加引用(项->种子状态[i][k]);
                }
                /* 推导与观察器守卫要按恢复后的状态重算。 */
                解释器_清空输出(项->解释器项);
            }
            解释器_重算(项->解释器项);
            平台_解锁(项->锁);
            发送(项, 连接, 200, "application/json; charset=utf-8", "{\"ok\": true}", 12);
            goto 结束;
        }
        if (strncmp(目标, "/action/", 8) != 0) {
            发送HTML(连接, 404, "<h1>404</h1><p>未知操作。</p>");
            goto 结束;
        }
        char *动作 = 解码(目标 + 8);
        if (!动作[0]) {
            free(动作);
            发送HTML(连接, 404, "<h1>缺少操作名。</h1>");
            goto 结束;
        }
        成员 *脉冲 = 解释器_找脉冲(项->解释器项, 项->领域名, 动作);
        if (!脉冲) {
            char 页内[512];
            snprintf(页内, sizeof(页内), "<h1>未知操作 %s</h1>", 动作);
            free(动作);
            发送HTML(连接, 404, 页内);
            goto 结束;
        }

        表单 表 = {0};
        if (体) 解析表单(&表, 体);

        /* __next 是渲染器加的隐藏域：校验它确实是一个页面，防止开放跳转。 */
        const char *下一跳原 = 表单_取(&表, "__next");
        char *目标页 = 复服(项->默认路径 ? 项->默认路径 : "/");
        if (下一跳原) {
            for (int i = 0; i < 项->文档->数量; i++) {
                if (strcmp(页路径(项, &项->文档->页[i]), 下一跳原) == 0) {
                    free(目标页);
                    目标页 = 复服(下一跳原);
                    break;
                }
            }
        }

        /* 按形参顺序造实参。 */
        值 **实参 = NULL;
        int 实参数 = 0;
        int 失败 = 0;
        char 转换错误[512] = {0};
        if (脉冲->形参数) {
            实参 = (值 **)分服((size_t)脉冲->形参数 * sizeof(值 *));
            for (int i = 0; i < 脉冲->形参数; i++) {
                const char *原文 = 表单_取(&表, 脉冲->形参[i].名);
                char *去空 = 复服(原文 ? 原文 : "");
                /* 参考实现会对表单值 strip()。 */
                size_t 头位 = 0;
                while (去空[头位] == ' ' || 去空[头位] == '\t' ||
                       去空[头位] == '\r' || 去空[头位] == '\n') {
                    头位++;
                }
                size_t 尾位 = strlen(去空);
                while (尾位 > 头位 && (去空[尾位 - 1] == ' ' || 去空[尾位 - 1] == '\t' ||
                                       去空[尾位 - 1] == '\r' || 去空[尾位 - 1] == '\n')) {
                    尾位--;
                }
                去空[尾位] = '\0';
                值 *值项 = 按类型转换(去空 + 头位, 脉冲->形参[i].类型, 转换错误,
                                      sizeof(转换错误), 脉冲->形参[i].名);
                free(去空);
                if (!值项) {
                    失败 = 1;
                    break;
                }
                实参[实参数++] = 值项;
            }
        }

        char 输出[4096] = {0};
        int 成功 = 0;
        char 运行错误文本[1024] = {0};
        if (!失败) {
            平台_加锁(项->锁);
            if (解释器_调用脉冲(项->解释器项, 项->领域名, 动作, 实参, 实参数, 1, 1) == 0) {
                成功 = 1;
                /* 只要脉冲自己的输出，观察器消息不进 flash。 */
                int 只回脉冲 = 项->解释器项->脉冲输出数;
                if (只回脉冲 > 项->解释器项->最近输出数) {
                    只回脉冲 = 项->解释器项->最近输出数;
                }
                for (int i = 0; i < 只回脉冲; i++) {
                    if (i) strncat(输出, " · ", sizeof(输出) - strlen(输出) - 1);
                    strncat(输出, 项->解释器项->最近输出[i],
                            sizeof(输出) - strlen(输出) - 1);
                }
            } else {
                snprintf(运行错误文本, sizeof(运行错误文本), "%s",
                         项->错误.消息[0] ? 项->错误.消息 : "执行失败");
            }
            平台_解锁(项->锁);
        }

        char 提示[6144] = {0};
        if (失败) {
            snprintf(提示, sizeof(提示), "操作失败：%s", 转换错误);
        } else if (!成功) {
            snprintf(提示, sizeof(提示), "操作失败：%s", 运行错误文本);
        } else if (输出[0]) {
            snprintf(提示, sizeof(提示), "%s", 输出);
        } else {
            snprintf(提示, sizeof(提示), "操作完成");
        }

        /* 客户端脚本（LXJS）走 JSON 应答，不跳转。 */
        const char *客户端 = NULL;
        {
            /* 在头里找 X-Lanxu-Client: 1 */
            const char *找 = 平台_找子串(头, "X-Lanxu-Client:");
            if (找) {
                找 += strlen("X-Lanxu-Client:");
                while (*找 == ' ') 找++;
                if (*找 == '1') 客户端 = "1";
            }
        }
        if (客户端) {
            服缓冲 出 = {0};
            服_追加(&出, "", 0);
            服_追加串(&出, "{\"ok\": ");
            服_追加串(&出, 成功 ? "true" : "false");
            服_追加串(&出, ", \"flash\": ");
            输出JSON串(&出, 提示);
            服_追加串(&出, ", \"outputs\": [");
            if (成功 && 输出[0]) {
                /* outputs 是单条拼接文本；空输出给空数组。 */
                输出JSON串(&出, 输出);
            }
            服_追加串(&出, "]}");
            发送(项, 连接, 200, "application/json; charset=utf-8", 出.文本,
                 strlen(出.文本));
            free(出.文本);
        } else {
            char *声明跳转 = NULL;
            if (成功) {
                平台_加锁(项->锁);
                声明跳转 = 跳转目标(项);
                平台_解锁(项->锁);
            }
            const char *去向 = 声明跳转 ? 声明跳转 : 目标页;
            服缓冲 位置 = {0};
            服_追加(&位置, "", 0);
            服_追加串(&位置, 去向);
            if (提示[0]) {
                服_追加串(&位置, "?flash=");
                编码值(&位置, 提示);
            }
            发送跳转(连接, 位置.文本);
            free(位置.文本);
            free(声明跳转);
        }

        for (int i = 0; i < 实参数; i++) 值_释放(实参[i]);
        free(实参);
        free(动作);
        free(目标页);
        表单_释放(&表);
        goto 结束;
    }

    发送HTML(连接, 404, "<h1>404</h1><p>不支持的请求方法。</p>");

结束:
    free(头);
    free(目标);
    free(体);
}

/* ---------------------------------------------------------------- 启动 */
int 服务_运行(const 服务选项 *选项)
{
    应用 应用项;
    memset(&应用项, 0, sizeof(应用项));
    应用 *项 = &应用项;
    项->领域名 = 复服(选项->领域名 ? 选项->领域名 : "Forum");
    项->标题 = 复服(选项->标题 ? 选项->标题 : 项->领域名);
    项->默认路径 = 复服(选项->默认路径 ? 选项->默认路径 : "/");
    项->允许重置 = 选项->允许重置;
    项->安静 = 选项->安静;
    项->绑定 = 选项->绑定;
    项->绑定数 = 选项->绑定数;
    项->锁 = 平台_建互斥();

    char 错误[2048] = {0};

    /* 1. 领域：词法 → 语法 → 静态检查 → 初始化 */
    char *源 = 读文件(选项->领域文件, 错误, sizeof(错误));
    if (!源) {
        fprintf(stderr, "lanxu serve: %s\n", 错误);
        return 1;
    }
    记号流 流;
    if (词法分析(源, &流) != 0) {
        fprintf(stderr, "lanxu serve: 词法错误（%s 第 %d 行第 %d 列）：%s\n",
                选项->领域文件, 流.错误行, 流.错误列, 流.错误);
        free(源);
        return 1;
    }
    项->程序项 = 语法分析(&流, 错误, sizeof(错误));
    记号流_释放(&流);
    free(源);
    if (!项->程序项) {
        fprintf(stderr, "lanxu serve: 语法错误（%s）：%s\n", 选项->领域文件, 错误);
        return 1;
    }
    if (静态检查(项->程序项, 错误, sizeof(错误)) != 0) {
        fprintf(stderr, "lanxu serve: 检查未通过（%s）：%s\n", 选项->领域文件, 错误);
        return 1;
    }
    项->解释器项 = 解释器_新建(项->程序项);
    项->解释器项->错误 = &项->错误;
    项->解释器项->静默 = 1;      /* 输出走 最近输出，不污染服务日志 */
    if (解释器_初始化(项->解释器项) != 0) {
        fprintf(stderr, "lanxu serve: 初始化失败：%s\n", 项->错误.消息);
        return 1;
    }
    if (!解释器_有领域(项->解释器项, 项->领域名)) {
        fprintf(stderr, "lanxu serve: 领域 %s 不存在\n", 项->领域名);
        return 1;
    }

    /* 2. 种子快照：/__reset 用 */
    项->领域数 = 解释器_领域总数(项->解释器项);
    项->种子状态 = (值 ***)分服((size_t)项->领域数 * sizeof(值 **));
    项->种子数量 = (int *)分服((size_t)项->领域数 * sizeof(int));
    for (int i = 0; i < 项->领域数; i++) {
        int 数 = 解释器_状态数(项->解释器项, i);
        项->种子数量[i] = 数;
        项->种子状态[i] = (值 **)分服((size_t)数 * sizeof(值 *));
        for (int k = 0; k < 数; k++) {
            项->种子状态[i][k] = 值_加引用(解释器_种子状态值(项->解释器项, i, k));
        }
    }

    /* 3. 页面 */
    char *页面源 = 读文件(选项->页面文件, 错误, sizeof(错误));
    if (!页面源) {
        fprintf(stderr, "lanxu serve: %s\n", 错误);
        return 1;
    }
    项->文档 = 澜页_解析(页面源, 错误, sizeof(错误));
    free(页面源);
    if (!项->文档) {
        fprintf(stderr, "lanxu serve: %s：%s\n", 选项->页面文件, 错误);
        return 1;
    }
    /* 默认页必须存在：没有 path 的那一个，或显式声明了默认路径的。 */
    {
        int 有默认 = 0;
        for (int i = 0; i < 项->文档->数量; i++) {
            if (!项->文档->页[i].路径 ||
                strcmp(项->文档->页[i].路径, 项->默认路径) == 0) {
                有默认 = 1;
                break;
            }
        }
        if (!有默认) {
            fprintf(stderr, "lanxu serve: 没有任何 page 处理 \"%s\"\n", 项->默认路径);
            return 1;
        }
    }

    /* 4. 样式与脚本：给了 .lxss/.lxjs 就编译，否则按需（每次请求重编译，
     *    因为样式里可以插值快照）。 */
    if (选项->样式文件) {
        项->样式源 = 读文件(选项->样式文件, 错误, sizeof(错误));
        if (!项->样式源) {
            fprintf(stderr, "lanxu serve: %s\n", 错误);
            return 1;
        }
        /* 先编译一次，让语法错误在启动时就暴露，而不是等第一个请求。 */
        char *试探 = 澜式_编译(项->解释器项, 项->领域名, 项->样式源, 错误,
                               sizeof(错误));
        if (!试探) {
            fprintf(stderr, "lanxu serve: %s：%s\n", 选项->样式文件, 错误);
            return 1;
        }
        free(试探);
    } else {
        项->内置样式 = 复服(选项->内置样式 ? 选项->内置样式 : "");
    }
    if (选项->脚本文件) {
        项->脚本源 = 读文件(选项->脚本文件, 错误, sizeof(错误));
        if (!项->脚本源) {
            fprintf(stderr, "lanxu serve: %s\n", 错误);
            return 1;
        }
        char *试探 = 澜脚本_编译(项->脚本源, 错误, sizeof(错误));
        if (!试探) {
            fprintf(stderr, "lanxu serve: %s：%s\n", 选项->脚本文件, 错误);
            return 1;
        }
        free(试探);
    }

    /* 5. 自检：不监听，把每一页都渲染一遍并检查片段，排版告警写 stderr。 */
    if (选项->自检) {
        int 失败数 = 0;
        for (int i = 0; i < 项->文档->数量; i++) {
            澜页 *页 = &项->文档->页[i];
            const char *路径 = 页->路径 ? 页->路径 : 项->默认路径;
            char 页错误[2048] = {0};
            char *html = 项->绑定
                             ? 澜页_渲染(项->解释器项, 项->领域名, 项->文档, 页, 路径,
                                         "", "/static/forum.css",
                                         页->标题 ? 页->标题 : 项->标题,
                                         推导为真(项, "需要登录"), 项->绑定, 项->绑定数,
                                         页错误, sizeof(页错误))
                             : 澜页_渲染(项->解释器项, 项->领域名, 项->文档, 页, 路径,
                                         "", "/static/forum.css",
                                         页->标题 ? 页->标题 : 项->标题,
                                         推导为真(项, "需要登录"), NULL, 0, 页错误,
                                         sizeof(页错误));
            if (!html) {
                fprintf(stderr, "  ✗ %-14s %s\n", 页->名, 页错误);
                失败数++;
                continue;
            }
            printf("%s\t%s\t%zu\n", 路径, 页->名, strlen(html));
            free(html);
        }
        if (项->样式源) {
            char 样式错误[2048] = {0};
            char *css = 澜式_编译(项->解释器项, 项->领域名, 项->样式源, 样式错误,
                                   sizeof(样式错误));
            if (!css) {
                fprintf(stderr, "  ✗ 样式 %s\n", 样式错误);
                失败数++;
            } else {
                printf("/static/forum.css\t<样式>\t%zu\n", strlen(css));
                free(css);
            }
        }
        if (项->脚本源) {
            char 脚本错误[2048] = {0};
            char *js = 澜脚本_编译(项->脚本源, 脚本错误, sizeof(脚本错误));
            if (!js) {
                fprintf(stderr, "  ✗ 脚本 %s\n", 脚本错误);
                失败数++;
            } else {
                printf("/static/forum.js\t<脚本>\t%zu\n", strlen(js));
                free(js);
            }
        }
        return 失败数 ? 1 : 0;
    }

    /* 6. 监听 */
#ifndef _WIN32
    (void)signal(SIGPIPE, SIG_IGN);
#endif
    if (平台_初始化网络() != 0) {
        fprintf(stderr, "lanxu serve: 无法初始化网络：%s\n", strerror(errno));
        return 1;
    }
    平台套接字 监听 = socket(AF_INET, SOCK_STREAM, 0);
    if (监听 == (平台套接字)-1) {
        fprintf(stderr, "lanxu serve: 无法创建套接字：%s\n", strerror(errno));
        return 1;
    }
    int 复用 = 1;
    setsockopt(监听, SOL_SOCKET, SO_REUSEADDR, (const char *)&复用, sizeof(复用));
    struct sockaddr_in 地址;
    memset(&地址, 0, sizeof(地址));
    地址.sin_family = AF_INET;
    地址.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    地址.sin_port = htons((uint16_t)(选项->端口 > 0 ? 选项->端口 : 0));
    if (bind(监听, (struct sockaddr *)&地址, (int)sizeof(地址)) != 0) {
        fprintf(stderr, "lanxu serve: 无法监听端口 %d：%s\n", 选项->端口,
                strerror(errno));
        平台_关闭套接字(监听);
        return 1;
    }
    if (listen(监听, 64) != 0) {
        fprintf(stderr, "lanxu serve: listen 失败：%s\n", strerror(errno));
        平台_关闭套接字(监听);
        return 1;
    }
#ifdef _WIN32
    int 长 = sizeof(地址);
#else
    socklen_t 长 = sizeof(地址);
#endif
    getsockname(监听, (struct sockaddr *)&地址, &长);
    int 实际端口 = ntohs(地址.sin_port);

    /* flush：调用方（浏览器外壳、截图脚本）靠这行拿到端口。 */
    printf("Lanxu 服务: http://127.0.0.1:%d/\n", 实际端口);
    printf("按 Ctrl+C 停止。\n");
    fflush(stdout);

    for (;;) {
        平台套接字 连接 = accept(监听, NULL, NULL);
        if (连接 == (平台套接字)-1) {
            if (errno == EINTR) continue;
            break;
        }
        任务 *务 = (任务 *)分服(sizeof(任务));
        务->项 = 项;
        务->连接 = 连接;
        平台线程 线;
        if (!平台_开线程(&线, 线程体, 务)) {
            /* 线程开不出来就退化成同步处理，至少不丢请求。 */
            线程体(务);
        }
    }
    平台_关闭套接字(监听);
    return 0;
}

/* ---------------------------------------------------------------- 命令行
 * lanxu serve --file 域.lanxu --ui 页.lxui [--css x.lxss] [--js x.lxjs]
 *             [--domain 名] [--title 标题] [--port N] [--default-path /]
 *             [--allow-reset] [--bind 名=值] [--quiet] [--check]
 *
 *   缺省值与参考实现的 lanxu-browser 一致：127.0.0.1、随机端口、Forum。
 *   --check 不监听，只把每页渲染一遍并报告体积/错误——发布前自检用。
 */
static const char *内置CSS =
    "body{margin:0;background:#f4f0e8;color:#1f1d1a;"
    "font-family:-apple-system,\"Noto Sans SC\",\"PingFang SC\",sans-serif;line-height:1.65}\n"
    ".shell{width:min(1160px,calc(100% - 40px));margin:0 auto;padding:42px 0 28px}\n"
    ".page > header{padding-bottom:24px;border-bottom:1px solid #d8d0c1;margin-bottom:26px}\n"
    ".stats{display:flex;gap:8px;flex-wrap:wrap;margin-top:18px}\n"
    ".badge{padding:5px 11px;border-radius:999px;background:#f3ddd2;color:#c4552f;"
    "font-size:.78rem}\n"
    ".grid{display:grid;grid-template-columns:minmax(250px,320px) minmax(0,1fr);gap:28px}\n"
    ".composer{padding:20px;border:1px solid #d8d0c1;border-radius:18px;background:#fffdf8}\n"
    ".card{padding:22px;border:1px solid #d8d0c1;border-radius:18px;background:#fffdf8}\n"
    ".feed{display:flex;flex-direction:column;gap:16px}\n"
    "button{border:0;border-radius:999px;background:#1f1d1a;color:#f4f0e8;"
    "padding:9px 17px;cursor:pointer}\n"
    "input,textarea,select{width:100%;padding:10px 12px;border:1px solid #d8d0c1;"
    "border-radius:11px;font:inherit}\n"
    ".flash{padding:13px 18px;border-radius:13px;background:#1f1d1a;color:#f4f0e8;"
    "margin-bottom:22px}\n"
    ".flash[data-state=\"error\"]{background:#a33a2a}\n"
    "table{width:100%;border-collapse:collapse}\n"
    "th,td{padding:8px 10px;border-bottom:1px solid #d8d0c1;text-align:left}\n"
    ".page-nav{display:flex;gap:6px;flex-wrap:wrap;padding:10px 0}\n"
    ".nav-link{color:#756f65;text-decoration:none;padding:4px 10px;border-radius:999px}\n"
    ".nav-link.is-active{background:#1f1d1a;color:#f4f0e8}\n";

static void 用法(void)
{
    printf("用法：lanxu serve --file 领域.lanxu --ui 页面.lxui [选项]\n\n");
    printf("  --file PATH         .lanxu 领域文件（必需）\n");
    printf("  --ui PATH           .lxui 页面文件（必需）\n");
    printf("  --css PATH          .lxss 样式文件；缺省用内置样式\n");
    printf("  --js PATH           .lxjs 客户端脚本；缺省不发脚本\n");
    printf("  --domain NAME       领域名，默认 Forum\n");
    printf("  --title TEXT        页面标题，默认取领域名\n");
    printf("  --default-path PATH 没有 path= 的页挂在哪个地址，默认 /\n");
    printf("  --port N            监听端口，0 表示自动分配（默认）\n");
    printf("  --bind 名=值        注入模板变量（如 当前角色=管理员），可重复\n");
    printf("  --allow-reset       开放 POST /__reset（截图与自动化需要）\n");
    printf("  --check             不监听，只把每页渲染一遍（自检）\n");
    printf("  --quiet             不打印每条请求\n");
}

int 服务_命令行(int 参数数, char **参数)
{
    服务选项 选项;
    memset(&选项, 0, sizeof(选项));
    选项.领域名 = "Forum";
    选项.默认路径 = "/";
    选项.内置样式 = 内置CSS;
    选项.端口 = 0;

    澜页绑定 绑定表[32];
    int 绑定数 = 0;

    for (int i = 2; i < 参数数; i++) {
        const char *项 = 参数[i];
        if (strcmp(项, "--help") == 0 || strcmp(项, "-h") == 0) {
            用法();
            return 0;
        }
        if (strcmp(项, "--allow-reset") == 0) {
            选项.允许重置 = 1;
            continue;
        }
        if (strcmp(项, "--quiet") == 0) {
            选项.安静 = 1;
            continue;
        }
        if (strcmp(项, "--check") == 0) {
            选项.自检 = 1;
            continue;
        }
        if (i + 1 >= 参数数) {
            fprintf(stderr, "lanxu serve: %s 缺少参数\n", 项);
            return 2;
        }
        const char *值 = 参数[++i];
        if (strcmp(项, "--file") == 0 || strcmp(项, "--forum") == 0) 选项.领域文件 = 值;
        else if (strcmp(项, "--ui") == 0) 选项.页面文件 = 值;
        else if (strcmp(项, "--css") == 0) 选项.样式文件 = 值;
        else if (strcmp(项, "--js") == 0) 选项.脚本文件 = 值;
        else if (strcmp(项, "--domain") == 0) 选项.领域名 = 值;
        else if (strcmp(项, "--title") == 0) 选项.标题 = 值;
        else if (strcmp(项, "--default-path") == 0) 选项.默认路径 = 值;
        else if (strcmp(项, "--port") == 0) 选项.端口 = atoi(值);
        else if (strcmp(项, "--bind") == 0) {
            const char *等 = strchr(值, '=');
            if (!等 || 绑定数 >= 32) {
                fprintf(stderr, "lanxu serve: --bind 需要 名字=值\n");
                return 2;
            }
            /* 名字要持久：值是 argv 里的，名字得自己复制。 */
            size_t 名长 = (size_t)(等 - 值);
            char *名 = (char *)分服(名长 + 1);
            memcpy(名, 值, 名长);
            绑定表[绑定数].名 = 名;
            绑定表[绑定数].值 = 等 + 1;
            绑定数++;
        } else {
            fprintf(stderr, "未知选项：%s\n", 项);
            用法();
            return 2;
        }
    }

    选项.绑定 = 绑定表;
    选项.绑定数 = 绑定数;
    if (!选项.标题) 选项.标题 = 选项.领域名;

    if (!选项.领域文件 || !选项.页面文件) {
        fprintf(stderr, "lanxu serve: 需要 --file 与 --ui\n\n");
        用法();
        return 2;
    }
    return 服务_运行(&选项);
}
