/* 值.h —— Lanxu 运行时值
 *
 * V0.2 的值只有七种：Int、Dec、Bool、Text、Seq<T>、Map<K,V>、Record{...}。
 * 全部不可变：集合操作返回新值，旧值不动。这里用引用计数共享，
 * 写入时从不原地改——只要没人写，共享就是安全的。
 */
#ifndef LANXU_值_H
#define LANXU_值_H

#include "数值.h"

#include <stddef.h>

typedef enum {
    值_整数 = 0,
    值_小数,
    值_真假,
    值_文本,
    值_序列,
    值_映射,
    值_记录
} 值类型;

typedef struct 值 值;

typedef struct {
    int 数量;
    int 容量;
    值 **项;
} 值序列;

typedef struct {
    int 数量;
    int 容量;
    值 **键;
    值 **值;
} 值映射;

typedef struct {
    int 数量;
    int 容量;
    char **名;
    值 **值;
} 值记录;

struct 值 {
    值类型 类型;
    int 引用;
    union {
        struct {
            int 负;
            大整数 数;
        } 整数;
        小数 十进制;
        int 真假;
        struct {
            char *文本;
            size_t 长;
        } 文本;
        值序列 序列;
        值映射 映射;
        值记录 记录;
    } 体;
};

/* 构造 */
值 *值_新整数(int64_t 值);
值 *值_新大整数(const 大整数 *数, int 负);
值 *值_新小数(const 小数 *数);
值 *值_新真假(int 真假);
值 *值_新文本(const char *文本);
值 *值_新文本长(const char *文本, size_t 长);
值 *值_新序列(void);
值 *值_新映射(void);
值 *值_新记录(void);

/* 引用计数 */
值 *值_加引用(值 *值项);
void 值_释放(值 *值项);

/* 集合构建（会接管值的引用） */
void 序列_追加(值 *序列, 值 *项);
void 映射_置(值 *映射, 值 *键, 值 *项);
void 记录_置(值 *记录, const char *名, 值 *项);
值 *记录_取(const 值 *记录, const char *名);

/* 判定与转换 */
int 值_是真值(const 值 *值项);          /* Bool 原值；其它类型返回 0 并表示类型错误 */
const char *值_类型名(const 值 *值项);
int 值_是数值(const 值 *值项);
int 值_相等(const 值 *左, const 值 *右);
/* 数值比较：返回 -1/0/1；不可比较时 可比 置 0 */
int 值_比较(const 值 *左, const 值 *右, int *可比);

/* 打印：format_value 的等价实现，用于 `>>` 输出 */
char *值_转文本(const 值 *值项);          /* 顶层 Text 原样输出 */
char *值_转字面量(const 值 *值项);        /* 集合内部：Text 带引号 */

#endif
