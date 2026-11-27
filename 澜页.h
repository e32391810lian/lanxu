/* 澜页.h —— LXUI（澜页）解析与渲染
 *
 * LXUI 是 Lanxu 的配套前端语言：一个文件若干 `page`，里面是 HTML 风格的元素、
 * `each`、`if` 和字符串插值 `{表达式}`。表达式是真正的 Lanxu 表达式，由
 * 求值层解释——渲染器只读快照，从不改状态。
 *
 * 这一层不含网络：把页面渲染成 HTML 字符串是纯函数，HTTP 在 服务.c 里。
 */
#ifndef LANXU_澜页_H
#define LANXU_澜页_H

#include "求值.h"

#include <stddef.h>

/* 一个页面。节点树用不透明指针，调用方只按名字/地址取用。 */
typedef struct 澜页节点 澜页节点;

typedef struct {
    char *名;
    char *路径;      /* path="..."；没有声明时为 NULL */
    char *标题;      /* title="..."；没有声明时为 NULL */
    澜页节点 *子;
    int 行;
} 澜页;

typedef struct {
    澜页 *页;
    int 数量;
} 澜页文档;

/* 解析失败返回 NULL，错误写进 错误（含「第 N 行第 M 列：」前缀）。 */
澜页文档 *澜页_解析(const char *源, char *错误, size_t 错误容量);
void 澜页_文档释放(澜页文档 *文档);

/* 按地址找页面；地址为 NULL 或找不到时返回 NULL。 */
澜页 *澜页_按路径(澜页文档 *文档, const char *路径);

/* 按名字找页面（元素 id 用）。 */
澜页 *澜页_按名(澜页文档 *文档, const char *名);

/* 宿主附加给模板的变量：名字 → 文本值。
 * 典型用途是会话信息（当前用户、角色、登录态），语言层不该知道这些。 */
typedef struct {
    const char *名;
    const char *值;
} 澜页绑定;

/* 渲染整个页面。返回 malloc 出来的 HTML，调用方 free。
 *  样式表    /static/app.css 这样的地址
 *  请求路径  用于 __next 隐藏域与导航高亮
 *  消息      flash，空串表示没有
 *  页面标题  不写则用页面自己的 title 或 名
 * 失败返回 NULL，错误写进 错误。 */
char *澜页_渲染(解释器 *解释器项, const char *领域名, 澜页文档 *文档, 澜页 *页,
                 const char *请求路径, const char *消息, const char *样式表,
                 const char *页面标题, int 导航锁定, const 澜页绑定 *绑定, int 绑定数,
                 char *错误, size_t 错误容量);

/* 渲染页面里的某个片段（按元素 id），供 /fragment/<id> 用。 */
char *澜页_渲染片段(解释器 *解释器项, const char *领域名, 澜页 *页,
                    const char *片段号, const 澜页绑定 *绑定, int 绑定数,
                    char *错误, size_t 错误容量);

/* 导航条：按文档顺序给出 (地址, 标题)。默认页用 默认路径 代替。
 * 返回 malloc 的数组，调用方 free；没有导航（单页）时 数量 为 0。 */
typedef struct {
    char *路径;
    char *标题;
} 澜页路由;

澜页路由 *澜页_路由表(澜页文档 *文档, const char *默认路径, int *数量出);
void 澜页_路由释放(澜页路由 *表, int 数量);

/* ---------------------------------------------------------------- 前端三件套
 * LXSS（样式）与 LXJS（客户端脚本）各自编译成普通 CSS / JavaScript，
 * 不引入运行时依赖。两者都只读快照，表达式求值走同一个 Lanxu 求值器。 */

/* 编译 .lxss → CSS。失败返回 NULL，错误写进 错误。 */
char *澜式_编译(解释器 *解释器项, const char *领域名, const char *源,
                 char *错误, size_t 错误容量);

/* 编译 .lxjs → JavaScript。失败返回 NULL，错误写进 错误。 */
char *澜脚本_编译(const char *源, char *错误, size_t 错误容量);

#endif
