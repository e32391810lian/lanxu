/* 澜脚本.c —— LXJS（澜脚本）编译器
 *
 * 语法与 lanxu/frontend/script.py 一致，编译成普通 JavaScript：
 *
 *   script 名字 {
 *     on submit "form[action]" { apply from form; refresh "#feed"; }
 *     on click "button[data-toast]" { toast "…"; }
 *   }
 *
 * 生成的 JS 与参考实现逐字节相同（含内置的 LX 运行时），所以浏览器里跑的
 * 还是同一份脚本；区别只在于编译发生在 C 里，不需要 Python。
 */

#include "澜页.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void 致命JS(const char *消息)
{
    fprintf(stderr, "lanxu: %s\n", 消息);
    exit(70);
}

static void *分JS(size_t 大小)
{
    void *指针 = calloc(1, 大小 ? 大小 : 1);
    if (!指针) 致命JS("内存不足");
    return 指针;
}

static char *复JS(const char *源)
{
    if (!源) 源 = "";
    size_t 长 = strlen(源);
    char *目标 = (char *)分JS(长 + 1);
    memcpy(目标, 源, 长 + 1);
    return 目标;
}

typedef struct {
    char *文本;
    size_t 长;
    size_t 容量;
} 脚本缓冲;

static void 脚本_追加(脚本缓冲 *缓, const char *文本, size_t 长)
{
    if (缓->长 + 长 + 1 > 缓->容量) {
        size_t 新 = 缓->容量 ? 缓->容量 : 256;
        while (新 < 缓->长 + 长 + 1) 新 *= 2;
        缓->文本 = (char *)realloc(缓->文本, 新);
        if (!缓->文本) 致命JS("内存不足");
        缓->容量 = 新;
    }
    memcpy(缓->文本 + 缓->长, 文本, 长);
    缓->长 += 长;
    缓->文本[缓->长] = '\0';
}

static void 脚本_追加串(脚本缓冲 *缓, const char *文本)
{
    脚本_追加(缓, 文本, strlen(文本));
}

static void 脚本_报错(char *错误, size_t 容量, int 行, int 列, const char *格式, ...)
{
    if (!错误 || !容量 || 错误[0]) return;
    char 消息[512];
    va_list 参数;
    va_start(参数, 格式);
    vsnprintf(消息, sizeof(消息), 格式, 参数);
    va_end(参数);
    snprintf(错误, 容量, "第 %d 行第 %d 列：%s", 行, 列, 消息);
}

/* ---------------------------------------------------------------- 词法 */
typedef enum {
    语_串 = 0,
    语_数,
    语_名,
    语_赋值,     /* := */
    语_等,       /* == */
    语_不等,
    语_小于等,
    语_大于等,
    语_箭头,     /* => */
    语_左花,
    语_右花,
    语_左圆,
    语_右圆,
    语_逗号,
    语_分号,
    语_冒号,
    语_点,
    语_加,
    语_减,
    语_乘,
    语_除,
    语_百分,
    语_小于,
    语_大于,
    语_结束
} 语类;

typedef struct {
    语类 类;
    char *文本;      /* 名字/数字原文 */
    char *值;        /* 字符串值 */
    int 行;
    int 列;
} 语记;

typedef struct {
    语记 *项;
    int 数量;
    int 容量;
} 语流;

static void 语_压(语流 *流, 语类 类, const char *文本, const char *值, int 行, int 列)
{
    if (流->数量 >= 流->容量) {
        流->容量 = 流->容量 ? 流->容量 * 2 : 128;
        流->项 = (语记 *)realloc(流->项, (size_t)流->容量 * sizeof(语记));
        if (!流->项) 致命JS("内存不足");
    }
    语记 *项 = &流->项[流->数量++];
    项->类 = 类;
    项->文本 = 复JS(文本);
    项->值 = 复JS(值);
    项->行 = 行;
    项->列 = 列;
}

static void 语_释放(语流 *流)
{
    for (int i = 0; i < 流->数量; i++) {
        free(流->项[i].文本);
        free(流->项[i].值);
    }
    free(流->项);
}

static int 语_名字首(unsigned char 字)
{
    return (字 >= 'A' && 字 <= 'Z') || (字 >= 'a' && 字 <= 'z') || 字 == '_' ||
           字 >= 0x80;
}

static int 语_名字体(unsigned char 字)
{
    return 语_名字首(字) || (字 >= '0' && 字 <= '9');
}

/* 返回 -1 表示词法失败，错误已写进 错误。 */
static int 语_词法(const char *源, 语流 *流, char *错误, size_t 错误容量)
{
    size_t 长 = strlen(源);
    size_t 位 = 0;
    int 行 = 1, 列 = 1;
    memset(流, 0, sizeof(*流));

#define 走(N) do { for (size_t _i = 0; _i < (size_t)(N); _i++) { \
        if (位 < 长) { if (源[位] == '\n') { 行++; 列 = 1; } else { 列++; } 位++; } } } while (0)

    while (位 < 长) {
        unsigned char 字 = (unsigned char)源[位];
        if (字 == ' ' || 字 == '\t' || 字 == '\r' || 字 == '\n') {
            走(1);
            continue;
        }
        if (字 == '/' && 位 + 1 < 长 && 源[位 + 1] == '/') {
            while (位 < 长 && 源[位] != '\n') 走(1);
            continue;
        }
        if (字 == '"') {
            int 记行 = 行, 记列 = 列;
            走(1);
            脚本缓冲 值 = {0};
            脚本_追加(&值, "", 0);
            int 闭合 = 0;
            while (位 < 长) {
                char 当前 = 源[位];
                if (当前 == '"') {
                    走(1);
                    闭合 = 1;
                    break;
                }
                if (当前 == '\\') {
                    走(1);
                    if (位 >= 长) break;
                    char 转 = 源[位];
                    char 出 = 转;
                    if (转 == 'n') 出 = '\n';
                    else if (转 == 't') 出 = '\t';
                    脚本_追加(&值, &出, 1);
                    走(1);
                    continue;
                }
                if (当前 == '\n') {
                    脚本_报错(错误, 错误容量, 记行, 记列, "字符串不能跨行");
                    free(值.文本);
                    return -1;
                }
                脚本_追加(&值, &当前, 1);
                走(1);
            }
            if (!闭合) {
                脚本_报错(错误, 错误容量, 记行, 记列, "字符串未闭合");
                free(值.文本);
                return -1;
            }
            语_压(流, 语_串, "", 值.文本 ? 值.文本 : "", 记行, 记列);
            free(值.文本);
            continue;
        }
        if (字 >= '0' && 字 <= '9') {
            int 记行 = 行, 记列 = 列;
            size_t 起 = 位;
            while (位 < 长 && 源[位] >= '0' && 源[位] <= '9') 走(1);
            if (位 < 长 && 源[位] == '.' && 位 + 1 < 长 && 源[位 + 1] >= '0' &&
                源[位 + 1] <= '9') {
                走(1);
                while (位 < 长 && 源[位] >= '0' && 源[位] <= '9') 走(1);
            }
            size_t 数长 = 位 - 起;
            char *文本 = (char *)分JS(数长 + 1);
            memcpy(文本, 源 + 起, 数长);
            语_压(流, 语_数, 文本, 文本, 记行, 记列);
            free(文本);
            continue;
        }
        if (语_名字首(字)) {
            int 记行 = 行, 记列 = 列;
            size_t 起 = 位;
            while (位 < 长 && 语_名字体((unsigned char)源[位])) 走(1);
            size_t 名长 = 位 - 起;
            char *文本 = (char *)分JS(名长 + 1);
            memcpy(文本, 源 + 起, 名长);
            语_压(流, 语_名, 文本, 文本, 记行, 记列);
            free(文本);
            continue;
        }
        int 记行 = 行, 记列 = 列;
        if (位 + 1 < 长) {
            char 甲 = 源[位], 乙 = 源[位 + 1];
            if (甲 == ':' && 乙 == '=') { 走(2); 语_压(流, 语_赋值, ":=", ":=", 记行, 记列); continue; }
            if (甲 == '=' && 乙 == '=') { 走(2); 语_压(流, 语_等, "==", "==", 记行, 记列); continue; }
            if (甲 == '!' && 乙 == '=') { 走(2); 语_压(流, 语_不等, "!=", "!=", 记行, 记列); continue; }
            if (甲 == '<' && 乙 == '=') { 走(2); 语_压(流, 语_小于等, "<=", "<=", 记行, 记列); continue; }
            if (甲 == '>' && 乙 == '=') { 走(2); 语_压(流, 语_大于等, ">=", ">=", 记行, 记列); continue; }
            if (甲 == '=' && 乙 == '>') { 走(2); 语_压(流, 语_箭头, "=>", "=>", 记行, 记列); continue; }
        }
        switch (字) {
        case '{': 走(1); 语_压(流, 语_左花, "{", "{", 记行, 记列); continue;
        case '}': 走(1); 语_压(流, 语_右花, "}", "}", 记行, 记列); continue;
        case '(': 走(1); 语_压(流, 语_左圆, "(", "(", 记行, 记列); continue;
        case ')': 走(1); 语_压(流, 语_右圆, ")", ")", 记行, 记列); continue;
        case ',': 走(1); 语_压(流, 语_逗号, ",", ",", 记行, 记列); continue;
        case ';': 走(1); 语_压(流, 语_分号, ";", ";", 记行, 记列); continue;
        case ':': 走(1); 语_压(流, 语_冒号, ":", ":", 记行, 记列); continue;
        case '.': 走(1); 语_压(流, 语_点, ".", ".", 记行, 记列); continue;
        case '+': 走(1); 语_压(流, 语_加, "+", "+", 记行, 记列); continue;
        case '-': 走(1); 语_压(流, 语_减, "-", "-", 记行, 记列); continue;
        case '*': 走(1); 语_压(流, 语_乘, "*", "*", 记行, 记列); continue;
        case '/': 走(1); 语_压(流, 语_除, "/", "/", 记行, 记列); continue;
        case '%': 走(1); 语_压(流, 语_百分, "%", "%", 记行, 记列); continue;
        case '<': 走(1); 语_压(流, 语_小于, "<", "<", 记行, 记列); continue;
        case '>': 走(1); 语_压(流, 语_大于, ">", ">", 记行, 记列); continue;
        default: break;
        }
        脚本_报错(错误, 错误容量, 记行, 记列, "不能识别的字符 '%c'", (char)字);
        return -1;
    }
#undef 走
    语_压(流, 语_结束, "", "", 行, 列);
    return 0;
}

/* ---------------------------------------------------------------- AST */
typedef struct 脚本语句 脚本语句;

typedef enum {
    句_让 = 0,      /* let 名 := expr; */
    句_赋,          /* 名 := expr; */
    句_表单,        /* apply from form; */
    句_脉冲,        /* apply "p" [with {...}]; */
    句_刷新,        /* refresh "sel"; */
    句_提示,        /* toast expr; */
    句_若,          /* if (expr) {..} [else {..}] */
    句_监听         /* on event "sel" {..} */
} 句类;

typedef enum {
    式_字面 = 0,
    式_名字,
    式_调用,
    式_一元,
    式_二元
} 式类;

typedef struct 脚本表达式 {
    式类 类;
    char *文本;      /* 字面量原文 / 名字 / 调用名 / 运算符 */
    char *串值;      /* 字符串字面量的值 */
    int 是串;
    int 行;
    struct 脚本表达式 *左;
    struct 脚本表达式 *右;
    struct 脚本表达式 **实参;
    int 实参数;
} 脚本表达式;

struct 脚本语句 {
    句类 类;
    char *名;        /* let/assign 的变量名；apply 的脉冲；refresh 的选择器；on 的事件 */
    char *选择器;    /* on 的选择器 */
    脚本表达式 *表达式;
    脚本语句 *体;    /* 子语句链 */
    脚本语句 *否则;
    脚本语句 *下一个;
    /* apply ... with { key: expr } */
    char **字段名;
    脚本表达式 **字段值;
    int 字段数;
    int 行;
};

typedef struct {
    语流 *流;
    int 位置;
    char *错误;
    size_t 错误容量;
} 脚本解析器;

static 语记 *语_当前(脚本解析器 *器)
{
    return &器->流->项[器->位置];
}

static int 语_在(脚本解析器 *器, 语类 类)
{
    return 语_当前(器)->类 == 类;
}

static int 语_在名(脚本解析器 *器, const char *名)
{
    return 语_当前(器)->类 == 语_名 && strcmp(语_当前(器)->文本, 名) == 0;
}

static 语记 *语_进(脚本解析器 *器)
{
    语记 *项 = 语_当前(器);
    if (项->类 != 语_结束) 器->位置++;
    return 项;
}

static void 脚本_解析错(脚本解析器 *器, int 行, int 列, const char *格式, ...)
{
    if (器->错误[0]) return;
    char 消息[512];
    va_list 参数;
    va_start(参数, 格式);
    vsnprintf(消息, sizeof(消息), 格式, 参数);
    va_end(参数);
    snprintf(器->错误, 器->错误容量, "第 %d 行第 %d 列：%s", 行, 列, 消息);
}

static 语记 *语_要(脚本解析器 *器, 语类 类, const char *说明)
{
    if (语_在(器, 类)) return 语_进(器);
    脚本_解析错(器, 语_当前(器)->行, 语_当前(器)->列, "期望%s，但得到 '%s'", 说明,
                语_当前(器)->文本);
    return 语_当前(器);
}

static void 语_跳分号(脚本解析器 *器)
{
    while (语_在(器, 语_分号)) 语_进(器);
}

static 脚本表达式 *新式(式类 类, int 行)
{
    脚本表达式 *项 = (脚本表达式 *)分JS(sizeof(脚本表达式));
    项->类 = 类;
    项->行 = 行;
    return 项;
}

static void 式_释放(脚本表达式 *项)
{
    if (!项) return;
    free(项->文本);
    free(项->串值);
    式_释放(项->左);
    式_释放(项->右);
    for (int i = 0; i < 项->实参数; i++) 式_释放(项->实参[i]);
    free(项->实参);
    free(项);
}

static void 句_释放(脚本语句 *项)
{
    while (项) {
        脚本语句 *下一个 = 项->下一个;
        free(项->名);
        free(项->选择器);
        式_释放(项->表达式);
        句_释放(项->体);
        句_释放(项->否则);
        for (int i = 0; i < 项->字段数; i++) {
            free(项->字段名[i]);
            式_释放(项->字段值[i]);
        }
        free(项->字段名);
        free(项->字段值);
        free(项);
        项 = 下一个;
    }
}

static 脚本表达式 *解析表达(脚本解析器 *器);

static 脚本表达式 *解析或(脚本解析器 *器);

static 脚本表达式 *解析基本(脚本解析器 *器)
{
    语记 *项 = 语_当前(器);
    if (项->类 == 语_串) {
        语_进(器);
        脚本表达式 *结果 = 新式(式_字面, 项->行);
        结果->是串 = 1;
        结果->串值 = 复JS(项->值);
        return 结果;
    }
    if (项->类 == 语_数) {
        语_进(器);
        脚本表达式 *结果 = 新式(式_字面, 项->行);
        结果->文本 = 复JS(项->文本);
        return 结果;
    }
    if (项->类 == 语_名) {
        语_进(器);
        if (strcmp(项->文本, "true") == 0 || strcmp(项->文本, "false") == 0) {
            脚本表达式 *结果 = 新式(式_字面, 项->行);
            结果->文本 = 复JS(项->文本);
            return 结果;
        }
        if (语_在(器, 语_左圆)) {
            语_进(器);
            脚本表达式 *结果 = 新式(式_调用, 项->行);
            结果->文本 = 复JS(项->文本);
            if (!语_在(器, 语_右圆)) {
                for (;;) {
                    脚本表达式 *实参 = 解析表达(器);
                    if (器->错误[0]) {
                        式_释放(结果);
                        式_释放(实参);
                        return NULL;
                    }
                    结果->实参 = (脚本表达式 **)realloc(
                        结果->实参, (size_t)(结果->实参数 + 1) * sizeof(脚本表达式 *));
                    if (!结果->实参) 致命JS("内存不足");
                    结果->实参[结果->实参数++] = 实参;
                    if (!语_在(器, 语_逗号)) break;
                    语_进(器);
                }
            }
            语_要(器, 语_右圆, "')'");
            return 结果;
        }
        脚本表达式 *结果 = 新式(式_名字, 项->行);
        结果->文本 = 复JS(项->文本);
        return 结果;
    }
    if (项->类 == 语_左圆) {
        语_进(器);
        脚本表达式 *内 = 解析表达(器);
        语_要(器, 语_右圆, "')'");
        return 内;
    }
    脚本_解析错(器, 项->行, 项->列, "这里需要表达式，但得到 '%s'", 项->文本);
    return NULL;
}

static 脚本表达式 *解析一元(脚本解析器 *器)
{
    if (语_在(器, 语_减) || 语_在名(器, "not")) {
        语记 *项 = 语_进(器);
        脚本表达式 *结果 = 新式(式_一元, 项->行);
        结果->文本 = 复JS(项->类 == 语_减 ? "MINUS" : "NOT");
        结果->左 = 解析一元(器);
        return 结果;
    }
    return 解析基本(器);
}

static 脚本表达式 *解析乘(脚本解析器 *器)
{
    脚本表达式 *左 = 解析一元(器);
    while (语_在(器, 语_乘) || 语_在(器, 语_除) || 语_在(器, 语_百分)) {
        语记 *运算符 = 语_进(器);
        脚本表达式 *结果 = 新式(式_二元, 运算符->行);
        结果->文本 = 复JS(运算符->类 == 语_乘 ? "STAR"
                          : 运算符->类 == 语_除 ? "SLASH" : "PERCENT");
        结果->左 = 左;
        结果->右 = 解析一元(器);
        左 = 结果;
    }
    return 左;
}

static 脚本表达式 *解析加(脚本解析器 *器)
{
    脚本表达式 *左 = 解析乘(器);
    while (语_在(器, 语_加) || 语_在(器, 语_减)) {
        语记 *运算符 = 语_进(器);
        脚本表达式 *结果 = 新式(式_二元, 运算符->行);
        结果->文本 = 复JS(运算符->类 == 语_加 ? "PLUS" : "MINUS");
        结果->左 = 左;
        结果->右 = 解析乘(器);
        左 = 结果;
    }
    return 左;
}

static 脚本表达式 *解析比较(脚本解析器 *器)
{
    脚本表达式 *左 = 解析加(器);
    while (语_在(器, 语_等) || 语_在(器, 语_不等) || 语_在(器, 语_小于) ||
           语_在(器, 语_小于等) || 语_在(器, 语_大于) || 语_在(器, 语_大于等)) {
        语记 *运算符 = 语_进(器);
        const char *代号 = "EQ";
        switch (运算符->类) {
        case 语_等: 代号 = "EQ"; break;
        case 语_不等: 代号 = "NEQ"; break;
        case 语_小于: 代号 = "LT"; break;
        case 语_小于等: 代号 = "LE"; break;
        case 语_大于: 代号 = "GT"; break;
        default: 代号 = "GE"; break;
        }
        脚本表达式 *结果 = 新式(式_二元, 运算符->行);
        结果->文本 = 复JS(代号);
        结果->左 = 左;
        结果->右 = 解析加(器);
        左 = 结果;
    }
    return 左;
}

static 脚本表达式 *解析且(脚本解析器 *器)
{
    脚本表达式 *左 = 解析比较(器);
    while (语_在名(器, "and")) {
        语记 *运算符 = 语_进(器);
        脚本表达式 *结果 = 新式(式_二元, 运算符->行);
        结果->文本 = 复JS("and");
        结果->左 = 左;
        结果->右 = 解析比较(器);
        左 = 结果;
    }
    return 左;
}

static 脚本表达式 *解析或(脚本解析器 *器)
{
    脚本表达式 *左 = 解析且(器);
    while (语_在名(器, "or")) {
        语记 *运算符 = 语_进(器);
        脚本表达式 *结果 = 新式(式_二元, 运算符->行);
        结果->文本 = 复JS("or");
        结果->左 = 左;
        结果->右 = 解析且(器);
        左 = 结果;
    }
    return 左;
}

static 脚本表达式 *解析表达(脚本解析器 *器)
{
    return 解析或(器);
}

/* ---------------------------------------------------------------- 语句 */
typedef struct {
    char *名;
    脚本语句 *首;
} 脚本文档;

static 脚本语句 *新句(句类 类, int 行)
{
    脚本语句 *项 = (脚本语句 *)分JS(sizeof(脚本语句));
    项->类 = 类;
    项->行 = 行;
    return 项;
}

static void 句_追加(脚本语句 **头, 脚本语句 **尾, 脚本语句 *新)
{
    if (!*头) {
        *头 = 新;
    } else {
        (*尾)->下一个 = 新;
    }
    *尾 = 新;
}

static 脚本语句 *解析语句链(脚本解析器 *器);

static 脚本语句 *解析语句(脚本解析器 *器)
{
    语记 *起 = 语_当前(器);
    if (起->类 != 语_名) {
        脚本_解析错(器, 起->行, 起->列, "这里需要语句");
        return NULL;
    }
    char *词 = 起->文本;
    语_进(器);

    if (strcmp(词, "let") == 0) {
        语记 *名 = 语_要(器, 语_名, "变量名");
        语_要(器, 语_赋值, "':='");
        脚本语句 *项 = 新句(句_让, 起->行);
        项->名 = 复JS(名->文本);
        项->表达式 = 解析表达(器);
        语_要(器, 语_分号, "';'");
        return 项;
    }
    if (strcmp(词, "apply") == 0) {
        if (语_在名(器, "from")) {
            语_进(器);
            语_要(器, 语_名, "'form'");
            语_要(器, 语_分号, "';'");
            return 新句(句_表单, 起->行);
        }
        if (!语_在(器, 语_串)) {
            脚本_解析错(器, 起->行, 起->列,
                        "apply 需要脉冲名字符串，或 'from form'");
            return NULL;
        }
        脚本语句 *项 = 新句(句_脉冲, 起->行);
        项->名 = 复JS(语_进(器)->值);
        if (语_在名(器, "with")) {
            语_进(器);
            语_要(器, 语_左花, "'{'");
            语_跳分号(器);
            if (!语_在(器, 语_右花)) {
                for (;;) {
                    语记 *键 = 语_要(器, 语_名, "字段名");
                    语_要(器, 语_冒号, "':'");
                    项->字段名 = (char **)realloc(
                        项->字段名, (size_t)(项->字段数 + 1) * sizeof(char *));
                    项->字段值 = (脚本表达式 **)realloc(
                        项->字段值, (size_t)(项->字段数 + 1) * sizeof(脚本表达式 *));
                    if (!项->字段名 || !项->字段值) 致命JS("内存不足");
                    项->字段名[项->字段数] = 复JS(键->文本);
                    项->字段值[项->字段数] = 解析表达(器);
                    项->字段数++;
                    if (!语_在(器, 语_逗号)) break;
                    语_进(器);
                    语_跳分号(器);
                }
            }
            语_要(器, 语_右花, "'}'");
        }
        语_要(器, 语_分号, "';'");
        return 项;
    }
    if (strcmp(词, "refresh") == 0) {
        if (!语_在(器, 语_串)) {
            脚本_解析错(器, 起->行, 起->列, "refresh 需要字符串选择器");
            return NULL;
        }
        脚本语句 *项 = 新句(句_刷新, 起->行);
        项->名 = 复JS(语_进(器)->值);
        语_要(器, 语_分号, "';'");
        return 项;
    }
    if (strcmp(词, "toast") == 0) {
        脚本语句 *项 = 新句(句_提示, 起->行);
        项->表达式 = 解析表达(器);
        语_要(器, 语_分号, "';'");
        return 项;
    }
    if (strcmp(词, "if") == 0) {
        脚本语句 *项 = 新句(句_若, 起->行);
        语_要(器, 语_左圆, "'('");
        项->表达式 = 解析表达(器);
        语_要(器, 语_右圆, "')'");
        语_要(器, 语_左花, "'{'");
        项->体 = 解析语句链(器);
        语_要(器, 语_右花, "'}'");
        /* else 前面允许分号 */
        int 存位 = 器->位置;
        语_跳分号(器);
        if (语_在名(器, "else")) {
            语_进(器);
            语_要(器, 语_左花, "'{'");
            项->否则 = 解析语句链(器);
            语_要(器, 语_右花, "'}'");
        } else {
            器->位置 = 存位;
        }
        return 项;
    }
    if (strcmp(词, "on") == 0) {
        语记 *事件 = 语_要(器, 语_名, "事件名");
        if (!语_在(器, 语_串)) {
            脚本_解析错(器, 起->行, 起->列, "on 需要字符串选择器");
            return NULL;
        }
        脚本语句 *项 = 新句(句_监听, 起->行);
        项->名 = 复JS(事件->文本);
        项->选择器 = 复JS(语_进(器)->值);
        语_要(器, 语_左花, "'{'");
        项->体 = 解析语句链(器);
        语_要(器, 语_右花, "'}'");
        return 项;
    }
    if (语_在(器, 语_赋值)) {
        语_进(器);
        脚本语句 *项 = 新句(句_赋, 起->行);
        项->名 = 复JS(词);
        项->表达式 = 解析表达(器);
        语_要(器, 语_分号, "';'");
        return 项;
    }
    脚本_解析错(器, 起->行, 起->列, "未知语句 '%s'", 词);
    return NULL;
}

static 脚本语句 *解析语句链(脚本解析器 *器)
{
    脚本语句 *头 = NULL, *尾 = NULL;
    for (;;) {
        语_跳分号(器);
        if (语_在(器, 语_右花) || 语_在(器, 语_结束)) return 头;
        脚本语句 *项 = 解析语句(器);
        if (!项) {
            句_释放(项);
            return 头;
        }
        句_追加(&头, &尾, 项);
        if (器->错误[0]) return 头;
    }
}

/* ---------------------------------------------------------------- 输出 */
static void 缩进(脚本缓冲 *出, int 层)
{
    for (int i = 0; i < 层 * 2; i++) 脚本_追加(出, " ", 1);
}

static void 输出表达式(脚本缓冲 *出, 脚本表达式 *项);

/* JSON 字符串：与 json.dumps(ensure_ascii=False) 对 ASCII 与普通文本等价。 */
static void 输出字符串(脚本缓冲 *出, const char *文本)
{
    脚本_追加(出, "\"", 1);
    for (const unsigned char *游 = (const unsigned char *)文本; *游; 游++) {
        switch (*游) {
        case '"': 脚本_追加串(出, "\\\""); break;
        case '\\': 脚本_追加串(出, "\\\\"); break;
        case '\n': 脚本_追加串(出, "\\n"); break;
        case '\r': 脚本_追加串(出, "\\r"); break;
        case '\t': 脚本_追加串(出, "\\t"); break;
        case '\b': 脚本_追加串(出, "\\b"); break;
        case '\f': 脚本_追加串(出, "\\f"); break;
        default:
            if (*游 < 0x20) {
                char 小[8];
                snprintf(小, sizeof(小), "\\u%04x", *游);
                脚本_追加串(出, 小);
            } else {
                脚本_追加(出, (const char *)游, 1);
            }
            break;
        }
    }
    脚本_追加(出, "\"", 1);
}

static const char *JS运算符(const char *代号)
{
    if (strcmp(代号, "EQ") == 0) return "===";
    if (strcmp(代号, "NEQ") == 0) return "!==";
    if (strcmp(代号, "LT") == 0) return "<";
    if (strcmp(代号, "LE") == 0) return "<=";
    if (strcmp(代号, "GT") == 0) return ">";
    if (strcmp(代号, "GE") == 0) return ">=";
    if (strcmp(代号, "PLUS") == 0) return "+";
    if (strcmp(代号, "MINUS") == 0) return "-";
    if (strcmp(代号, "STAR") == 0) return "*";
    if (strcmp(代号, "SLASH") == 0) return "/";
    if (strcmp(代号, "PERCENT") == 0) return "%";
    if (strcmp(代号, "and") == 0) return "&&";
    if (strcmp(代号, "or") == 0) return "||";
    return "?";
}

static void 输出表达式(脚本缓冲 *出, 脚本表达式 *项)
{
    if (!项) {
        脚本_追加串(出, "null");
        return;
    }
    switch (项->类) {
    case 式_字面:
        if (项->是串) {
            输出字符串(出, 项->串值);
        } else {
            脚本_追加串(出, 项->文本);
        }
        break;
    case 式_名字:
        脚本_追加串(出, 项->文本);
        break;
    case 式_调用: {
        const char *助手 = NULL;
        if (strcmp(项->文本, "value") == 0) 助手 = "LX.value";
        else if (strcmp(项->文本, "text") == 0) 助手 = "LX.text";
        else if (strcmp(项->文本, "dataset") == 0) 助手 = "LX.dataset";
        if (!助手) {
            脚本_追加串(出, 项->文本);
            脚本_追加(出, "(", 1);
            for (int i = 0; i < 项->实参数; i++) {
                if (i) 脚本_追加串(出, ", ");
                输出表达式(出, 项->实参[i]);
            }
            脚本_追加(出, ")", 1);
            break;
        }
        脚本_追加串(出, 助手);
        脚本_追加(出, "(", 1);
        for (int i = 0; i < 项->实参数; i++) {
            if (i) 脚本_追加串(出, ", ");
            输出表达式(出, 项->实参[i]);
        }
        脚本_追加(出, ")", 1);
        break;
    }
    case 式_一元:
        脚本_追加(出, "(", 1);
        脚本_追加串(出, strcmp(项->文本, "MINUS") == 0 ? "-" : "!");
        输出表达式(出, 项->左);
        脚本_追加(出, ")", 1);
        break;
    case 式_二元:
        脚本_追加(出, "(", 1);
        输出表达式(出, 项->左);
        脚本_追加(出, " ", 1);
        脚本_追加串(出, JS运算符(项->文本));
        脚本_追加(出, " ", 1);
        输出表达式(出, 项->右);
        脚本_追加(出, ")", 1);
        break;
    }
}

static const char *LX运行时 =
    "const LX = (() => {\n"
    "  const toast = (message) => {\n"
    "    let el = document.querySelector('.flash');\n"
    "    if (!el) {\n"
    "      el = document.createElement('div');\n"
    "      el.className = 'flash';\n"
    "      el.setAttribute('role', 'status');\n"
    "      document.querySelector('.shell').prepend(el);\n"
    "    }\n"
    "    el.textContent = message;\n"
    "    el.hidden = false;\n"
    "    clearTimeout(toast._timer);\n"
    "    toast._timer = setTimeout(() => { el.hidden = true; }, 4000);\n"
    "  };\n"
    "  const post = async (pulse, fields, form) => {\n"
    "    const body = new URLSearchParams();\n"
    "    if (form) new FormData(form).forEach((value, key) => body.append(key, value));\n"
    "    for (const [key, value] of Object.entries(fields || {})) body.set(key, value);\n"
    "    const response = await fetch('/action/' + encodeURIComponent(pulse), {\n"
    "      method: 'POST',\n"
    "      headers: { 'X-Lanxu-Client': '1', 'Content-Type': 'application/x-www-form-urlencoded' },\n"
    "      body,\n"
    "    });\n"
    "    if (!response.ok) throw new Error('Lanxu action failed: ' + response.status);\n"
    "    const data = await response.json();\n"
    "    if (data.flash) toast(data.flash);\n"
    "    return data;\n"
    "  };\n"
    "  const refresh = async (selector) => {\n"
    "    const node = document.querySelector(selector);\n"
    "    if (!node || !node.id) return;\n"
    "    const response = await fetch('/fragment/' + encodeURIComponent(node.id));\n"
    "    if (!response.ok) return;\n"
    "    node.innerHTML = await response.text();\n"
    "  };\n"
    "  const value = (selector) => {\n"
    "    const el = document.querySelector(selector);\n"
    "    return el && 'value' in el ? el.value : '';\n"
    "  };\n"
    "  const text = (selector) => {\n"
    "    const el = document.querySelector(selector);\n"
    "    return el ? el.textContent.trim() : '';\n"
    "  };\n"
    "  const dataset = (selector, name) => {\n"
    "    const el = document.querySelector(selector);\n"
    "    return el && el.dataset ? (el.dataset[name] || '') : '';\n"
    "  };\n"
    "  return { toast, post, refresh, value, text, dataset };\n"
    "})();";

static void 输出语句(脚本缓冲 *出, 脚本语句 *项, int 层);

static void 输出语句链(脚本缓冲 *出, 脚本语句 *项, int 层)
{
    for (脚本语句 *游 = 项; 游; 游 = 游->下一个) 输出语句(出, 游, 层);
}

static void 输出语句(脚本缓冲 *出, 脚本语句 *项, int 层)
{
    switch (项->类) {
    case 句_监听:
        缩进(出, 层);
        脚本_追加串(出, "document.addEventListener(");
        输出字符串(出, 项->名);
        脚本_追加串(出, ", async (event) => {");
        脚本_追加(出, "\n", 1);
        缩进(出, 层 + 1);
        脚本_追加串(出, "const target = event.target.closest(");
        输出字符串(出, 项->选择器);
        脚本_追加串(出, ");");
        脚本_追加(出, "\n", 1);
        缩进(出, 层 + 1);
        脚本_追加串(出, "if (!target) return;");
        脚本_追加(出, "\n", 1);
        if (strcmp(项->名, "submit") == 0) {
            缩进(出, 层 + 1);
            脚本_追加串(出, "event.preventDefault();");
            脚本_追加(出, "\n", 1);
            缩进(出, 层 + 1);
            脚本_追加串(出,
                        "const currentForm = { pulse: (target.getAttribute('action') || "
                        "'').split('/action/').pop(), form: target };");
            脚本_追加(出, "\n", 1);
        }
        缩进(出, 层 + 1);
        脚本_追加串(出, "try {");
        脚本_追加(出, "\n", 1);
        for (脚本语句 *子 = 项->体; 子; 子 = 子->下一个) {
            if (子->类 == 句_表单) {
                缩进(出, 层 + 2);
                脚本_追加串(出, "await LX.post(currentForm.pulse, {}, currentForm.form);");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_脉冲) {
                缩进(出, 层 + 2);
                脚本_追加串(出, "await LX.post(");
                输出字符串(出, 子->名);
                脚本_追加串(出, ", {");
                for (int i = 0; i < 子->字段数; i++) {
                    if (i) 脚本_追加串(出, ", ");
                    脚本_追加串(出, 子->字段名[i]);
                    脚本_追加串(出, ": ");
                    输出表达式(出, 子->字段值[i]);
                }
                脚本_追加串(出, "});");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_刷新) {
                缩进(出, 层 + 2);
                脚本_追加串(出, "await LX.refresh(");
                输出字符串(出, 子->名);
                脚本_追加串(出, ");");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_提示) {
                缩进(出, 层 + 2);
                脚本_追加串(出, "LX.toast(");
                输出表达式(出, 子->表达式);
                脚本_追加串(出, ");");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_让) {
                缩进(出, 层 + 2);
                脚本_追加串(出, "let ");
                脚本_追加串(出, 子->名);
                脚本_追加串(出, " = ");
                输出表达式(出, 子->表达式);
                脚本_追加串(出, ";");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_赋) {
                缩进(出, 层 + 2);
                脚本_追加串(出, 子->名);
                脚本_追加串(出, " = ");
                输出表达式(出, 子->表达式);
                脚本_追加串(出, ";");
                脚本_追加(出, "\n", 1);
            } else if (子->类 == 句_若) {
                输出语句(出, 子, 层 + 2);
            }
        }
        缩进(出, 层 + 1);
        脚本_追加串(出, "} catch (error) {");
        脚本_追加(出, "\n", 1);
        缩进(出, 层 + 2);
        脚本_追加串(出, "LX.toast('操作失败：' + error.message);");
        脚本_追加(出, "\n", 1);
        缩进(出, 层 + 1);
        脚本_追加串(出, "}");
        脚本_追加(出, "\n", 1);
        缩进(出, 层);
        脚本_追加串(出, "});");
        脚本_追加(出, "\n", 1);
        break;
    case 句_让:
        缩进(出, 层);
        脚本_追加串(出, "let ");
        脚本_追加串(出, 项->名);
        脚本_追加串(出, " = ");
        输出表达式(出, 项->表达式);
        脚本_追加串(出, ";");
        脚本_追加(出, "\n", 1);
        break;
    case 句_赋:
        缩进(出, 层);
        脚本_追加串(出, 项->名);
        脚本_追加串(出, " = ");
        输出表达式(出, 项->表达式);
        脚本_追加串(出, ";");
        脚本_追加(出, "\n", 1);
        break;
    case 句_表单:
        缩进(出, 层);
        脚本_追加串(出, "await LX.post(currentForm.pulse, {}, currentForm);");
        脚本_追加(出, "\n", 1);
        break;
    case 句_脉冲:
        缩进(出, 层);
        脚本_追加串(出, "await LX.post(");
        输出字符串(出, 项->名);
        脚本_追加串(出, ", {");
        for (int i = 0; i < 项->字段数; i++) {
            if (i) 脚本_追加串(出, ", ");
            脚本_追加串(出, 项->字段名[i]);
            脚本_追加串(出, ": ");
            输出表达式(出, 项->字段值[i]);
        }
        脚本_追加串(出, "});");
        脚本_追加(出, "\n", 1);
        break;
    case 句_刷新:
        缩进(出, 层);
        脚本_追加串(出, "await LX.refresh(");
        输出字符串(出, 项->名);
        脚本_追加串(出, ");");
        脚本_追加(出, "\n", 1);
        break;
    case 句_提示:
        缩进(出, 层);
        脚本_追加串(出, "LX.toast(");
        输出表达式(出, 项->表达式);
        脚本_追加串(出, ");");
        脚本_追加(出, "\n", 1);
        break;
    case 句_若:
        缩进(出, 层);
        脚本_追加串(出, "if (");
        输出表达式(出, 项->表达式);
        脚本_追加串(出, ") {");
        脚本_追加(出, "\n", 1);
        输出语句链(出, 项->体, 层 + 1);
        缩进(出, 层);
        脚本_追加串(出, "} else {");
        脚本_追加(出, "\n", 1);
        输出语句链(出, 项->否则, 层 + 1);
        缩进(出, 层);
        脚本_追加串(出, "}");
        脚本_追加(出, "\n", 1);
        break;
    }
}

char *澜脚本_编译(const char *源, char *错误, size_t 错误容量)
{
    if (错误 && 错误容量) 错误[0] = '\0';
    语流 流;
    if (语_词法(源, &流, 错误, 错误容量) != 0) {
        语_释放(&流);
        return NULL;
    }
    脚本解析器 器 = {&流, 0, 错误, 错误容量};
    语_跳分号(&器);
    语记 *词 = 语_要(&器, 语_名, "'script'");
    if (strcmp(词->文本, "script") != 0) {
        脚本_报错(错误, 错误容量, 词->行, 词->列, "LXJS 文件必须以 script 开头");
        语_释放(&流);
        return NULL;
    }
    语记 *名 = 语_要(&器, 语_名, "脚本名");
    if (错误[0]) {
        语_释放(&流);
        return NULL;
    }
    语_要(&器, 语_左花, "'{'");
    脚本语句 *体 = 解析语句链(&器);
    语_要(&器, 语_右花, "'}'");
    语_跳分号(&器);
    if (!错误[0] && !语_在(&器, 语_结束)) {
        脚本_解析错(&器, 语_当前(&器)->行, 语_当前(&器)->列,
                    "script 之后不能再有内容");
    }
    if (错误[0]) {
        句_释放(体);
        语_释放(&流);
        return NULL;
    }
    (void)名;

    脚本缓冲 出 = {0};
    脚本_追加(&出, "", 0);
    脚本_追加串(&出, "(function () {\n");
    脚本_追加串(&出, "\n");
    脚本_追加串(&出, LX运行时);
    脚本_追加串(&出, "\n\n");
    输出语句链(&出, 体, 0);
    脚本_追加串(&出, "})();\n");
    句_释放(体);
    语_释放(&流);
    return 出.文本;
}
