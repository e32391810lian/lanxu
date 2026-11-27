/* 主程序.c —— lanxu 命令行解释器
 *
 * 三种用法：
 *   lanxu 程序.lanxu        编译并执行（打印每条 >> 输出）
 *   lanxu check 程序.lanxu  只做词法与语法检查
 *   lanxu                    交互式：逐行输入定义，`:run` 执行，`:state` 看快照
 *
 * 交互模式不是玩具：它维护一个累积的源码缓冲，每次输入一条完整定义（以 ;; 收尾
 * 或独占一行的表达式）就追加进去，`:run` 时整体编译执行。这样 REPL 与脚本
 * 走的是同一条编译路径，不会出现「脚本能跑、交互报错」的分裂。
 */

#include "求值.h"
#include "检查.h"
#include "词法.h"
#include "语法.h"
#include "服务.h"

#include "平台.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#define 版本 "1.0.0"

static void 显示帮助(void)
{
    printf("lanxu %s —— Lanxu 语言解释器（C 实现）\n\n", 版本);
    printf("用法：\n");
    printf("  lanxu 程序.lanxu            运行程序\n");
    printf("  lanxu run 程序.lanxu        同上\n");
    printf("  lanxu check 程序.lanxu      只检查词法与语法\n");
    printf("  lanxu tokens 程序.lanxu     打印记号流（调试用）\n");
    printf("  lanxu serve --file 域.lanxu --ui 页.lxui   起内置服务\n");
    printf("  lanxu                       进入交互模式\n");
    printf("  lanxu --help                显示本帮助\n");
    printf("  lanxu --version             显示版本\n\n");
    printf("交互模式命令：\n");
    printf("  :run        编译并执行已输入的源码\n");
    printf("  :check      只检查已输入的源码\n");
    printf("  :state      打印各领域当前状态\n");
    printf("  :show 名    打印某个状态或推导的当前值\n");
    printf("  :clear      清空源码缓冲\n");
    printf("  :help       显示本帮助\n");
    printf("  :quit       退出\n");
}

static char *读取文件(const char *路径, size_t *长度出, char *错误, size_t 错误容量)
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
    long 长度 = ftell(文件);
    if (长度 < 0) {
        fclose(文件);
        snprintf(错误, 错误容量, "无法读取文件：%s", 路径);
        return NULL;
    }
    rewind(文件);
    char *内容 = (char *)malloc((size_t)长度 + 1);
    if (!内容) {
        fclose(文件);
        snprintf(错误, 错误容量, "内存不足");
        return NULL;
    }
    size_t 已读 = fread(内容, 1, (size_t)长度, 文件);
    fclose(文件);
    内容[已读] = '\0';
    if (长度出) *长度出 = 已读;
    return 内容;
}

/* 打印带行号的错误上下文：错误行前后各显示一行。 */
static void 打印上下文到(FILE *输出, const char *源, int 行, int 列)
{
    if (!源 || 行 <= 0) return;
    int 当前行 = 1;
    const char *行首 = 源;
    for (const char *游标 = 源; *游标; 游标++) {
        if (*游标 == '\n') {
            if (当前行 == 行) {
                fprintf(输出, "  %d | %.*s\n", 行, (int)(游标 - 行首), 行首);
                fprintf(输出, "  %*s|\n", 6 + 列, "^");
                return;
            }
            当前行++;
            行首 = 游标 + 1;
        }
    }
    if (当前行 == 行) {
        fprintf(输出, "  %d | %s\n", 行, 行首);
        fprintf(输出, "  %*s|\n", 6 + 列, "^");
    }
}

/* 诊断一律走 stderr：标准输出只留给程序自己的 >> 结果，
 * 这样 `lanxu 程序.lanxu > out.txt` 拿到的是干净数据。 */
static void 打印上下文(const char *源, int 行, int 列)
{
    打印上下文到(stderr, 源, 行, 列);
}

static int 运行源码(const char *源, const char *来源名, int 只检查, int 打印记号, int 详细)
{
    记号流 流;
    if (词法分析(源, &流) != 0) {
        fprintf(stderr, "词法错误（%s 第 %d 行第 %d 列）：%s\n", 来源名, 流.错误行,
                流.错误列, 流.错误);
        打印上下文(源, 流.错误行, 流.错误列);
        记号流_释放(&流);
        return 1;
    }

    if (打印记号) {
        for (int i = 0; i < 流.数量; i++) {
            char 描述[128];
            记号_描述(&流.项[i], 描述, sizeof(描述));
            printf("%4d:%-4d %-16s %s\n", 流.项[i].行, 流.项[i].列,
                   记号类型_名称(流.项[i].类型), 描述);
        }
        记号流_释放(&流);
        return 0;
    }

    char 错误[768];
    程序 *程序项 = 语法分析(&流, 错误, sizeof(错误));
    记号流_释放(&流);
    if (!程序项) {
        fprintf(stderr, "语法错误（%s）：%s\n", 来源名, 错误);
        /* 从错误串里抠出行号，尽量给出上下文 */
        int 行 = 0, 列 = 0;
        if (sscanf(错误, "第 %d 行第 %d 列", &行, &列) == 2) {
            打印上下文(源, 行, 列);
        }
        return 1;
    }

    char 静态错误[768];
    if (静态检查(程序项, 静态错误, sizeof(静态错误)) != 0) {
        fprintf(stderr, "检查未通过（%s）：%s\n", 来源名, 静态错误);
        int 行 = 0, 列 = 0;
        if (sscanf(静态错误, "第 %d 行第 %d 列", &行, &列) == 2) {
            打印上下文(源, 行, 列);
        }
        程序_释放(程序项);
        return 1;
    }

    if (只检查) {
        int 状态数 = 0, 推导数 = 0, 函数数 = 0, 脉冲数 = 0, 观察器数 = 0;
        for (int i = 0; i < 程序项->领域数; i++) {
            for (int k = 0; k < 程序项->领域[i].成员数; k++) {
                switch (程序项->领域[i].成员[k].种类) {
                case 成员_状态: 状态数++; break;
                case 成员_推导: 推导数++; break;
                case 成员_函数: 函数数++; break;
                case 成员_脉冲: 脉冲数++; break;
                case 成员_观察器: 观察器数++; break;
                }
            }
        }
        printf("%s：语法检查通过\n", 来源名);
        printf("  领域 %d 个，状态 %d，推导 %d，纯函数 %d，脉冲 %d，观察器 %d\n",
               程序项->领域数, 状态数, 推导数, 函数数, 脉冲数, 观察器数);
        printf("  入口调用 %d 条\n", 程序项->调用数);
        程序_释放(程序项);
        return 0;
    }

    解释器 *解释器项 = 解释器_新建(程序项);
    解释器项->详细 = 详细;
    运行错误 错误项 = {0};
    解释器项->错误 = &错误项;

    if (解释器_初始化(解释器项) != 0) {
        fprintf(stderr, "初始化失败（%s）：第 %d 行第 %d 列：%s\n", 来源名,
                错误项.行, 错误项.列, 错误项.消息);
        解释器_释放(解释器项);
        程序_释放(程序项);
        return 1;
    }

    int 结果 = 0;
    for (int i = 0; i < 程序项->调用数; i++) {
        错误项.有错 = 0;
        if (解释器_执行调用(解释器项, &程序项->调用[i], i) != 0) {
            fprintf(stderr, "运行失败（%s）：第 %d 行第 %d 列：%s\n", 来源名,
                    错误项.行, 错误项.列, 错误项.消息);
            结果 = 1;
            break;
        }
    }

    if (详细 && 结果 == 0) {
        for (int i = 0; i < 程序项->领域数; i++) {
            printf("---- %s 最终状态 ----\n", 程序项->领域[i].名);
            解释器_打印快照(解释器项, 程序项->领域[i].名);
        }
    }

    解释器_释放(解释器项);
    程序_释放(程序项);
    return 结果;
}

/* ---------------------------------------------------------------- 交互模式 */
#define 缓冲上限 (1 << 22)

typedef struct {
    char *源;
    size_t 长;
    size_t 容量;
} 源码缓冲;

static void 缓冲追加(源码缓冲 *缓冲, const char *行)
{
    size_t 行长 = strlen(行);
    if (缓冲->长 + 行长 + 2 > 缓冲->容量) {
        size_t 新 = 缓冲->容量 ? 缓冲->容量 * 2 : 4096;
        while (新 < 缓冲->长 + 行长 + 2) 新 *= 2;
        if (新 > 缓冲上限) {
            fprintf(stderr, "源码缓冲超过 4 MB，请先 :clear\n");
            return;
        }
        缓冲->源 = (char *)realloc(缓冲->源, 新);
        if (!缓冲->源) {
            fprintf(stderr, "内存不足\n");
            exit(70);
        }
        缓冲->容量 = 新;
    }
    memcpy(缓冲->源 + 缓冲->长, 行, 行长);
    缓冲->长 += 行长;
    缓冲->源[缓冲->长++] = '\n';
    缓冲->源[缓冲->长] = '\0';
}

static void 缓冲清空(源码缓冲 *缓冲)
{
    缓冲->长 = 0;
    if (缓冲->源) 缓冲->源[0] = '\0';
}

/* 第 行号 行（1 起）在缓冲里的起始偏移；行号越界时返回缓冲长度。 */
static size_t 行起点偏移(const 源码缓冲 *缓冲, int 行号)
{
    if (!缓冲->源 || 行号 <= 1) return 0;
    int 当前 = 1;
    for (size_t i = 0; i < 缓冲->长; i++) {
        if (缓冲->源[i] == '\n') {
            当前++;
            if (当前 == 行号) return i + 1;
        }
    }
    return 缓冲->长;
}

/* 删掉第 行号 行（连同行尾换行），保留后面已经输入的内容。
 *
 * 交互模式里一行错误输入如果留在缓冲，之后每次 :run 都会重复报同一个旧错，
 * 用户会以为「解释器坏了」。所以编译阶段失败时把出错那行撤掉，其余输入保留：
 * 用户改完直接再 :run 即可，不必重敲整个领域。 */
static void 缓冲删行(源码缓冲 *缓冲, int 行号)
{
    if (!缓冲->源 || 行号 < 1) return;
    size_t 起 = 行起点偏移(缓冲, 行号);
    if (起 >= 缓冲->长) return;
    size_t 止 = 起;
    while (止 < 缓冲->长 && 缓冲->源[止] != '\n') 止++;
    if (止 < 缓冲->长) 止++; /* 连同换行一起删 */
    memmove(缓冲->源 + 起, 缓冲->源 + 止, 缓冲->长 - 止);
    缓冲->长 -= (止 - 起);
    缓冲->源[缓冲->长] = '\0';
}

/* 编译阶段失败后统一收尾：撤掉出错行并告诉用户缓冲已经变了。 */
static void 失败后撤行(源码缓冲 *缓冲, int 行号)
{
    if (行号 <= 0) return;
    缓冲删行(缓冲, 行号);
    printf("（第 %d 行已从缓冲中移除，改好后再 :run；:clear 可全部清空）\n", 行号);
}

/* 输入是否已经构成一份「可以执行」的程序：至少有一个领域，且所有 :: 都有 ;;。 */
static int 需要续行(const 源码缓冲 *缓冲)
{
    if (!缓冲->源) return 0;
    /* 粗略扫描：统计 :: 与 ;; 的数量。领域的 ;; 与脉冲/观察器的 ;; 共用
     * 同一个记号，所以只要 :: 比 ;; 多，就一定还有结构没闭合。 */
    int 双冒号 = 0, 双分号 = 0;
    for (const char *游标 = 缓冲->源; *游标; 游标++) {
        if (游标[0] == ':' && 游标[1] == ':') {
            双冒号++;
            游标++;
        } else if (游标[0] == ';' && 游标[1] == ';') {
            双分号++;
            游标++;
        }
    }
    return 双冒号 > 双分号;
}

/* 已经有一个闭合的领域、且没有待续行的内容：提示用户可以 :run 了。 */
static int 可以执行(const 源码缓冲 *缓冲)
{
    if (!缓冲->源 || 缓冲->长 == 0) return 0;
    int 双冒号 = 0, 双分号 = 0;
    for (const char *游标 = 缓冲->源; *游标; 游标++) {
        if (游标[0] == ':' && 游标[1] == ':') {
            双冒号++;
            游标++;
        } else if (游标[0] == ';' && 游标[1] == ';') {
            双分号++;
            游标++;
        }
    }
    return 双冒号 > 0 && 双冒号 == 双分号;
}

static int 交互模式(void)
{
    printf("Lanxu 交互解释器 %s（C 实现）\n", 版本);
    printf("输入一行或多行定义，以 ';;' 结束领域；:run 执行，:help 看命令，:quit 退出。\n\n");

    源码缓冲 缓冲 = {0};
    解释器 *解释器项 = NULL;
    程序 *程序项 = NULL;
    运行错误 错误项 = {0};
    /* 每轮 :run 都从缓冲重新编译，得到新的解释器；状态不跨 :run 保留 */
    int 序号 = 1;

    char 行[4096];
    for (;;) {
        int 有提示 = 需要续行(&缓冲);
        printf("%s ", 有提示 ? "  ..." : "lanxu>");
        fflush(stdout);
        if (!fgets(行, sizeof(行), stdin)) {
            printf("\n");
            break;
        }
        size_t 行长 = strlen(行);
        while (行长 > 0 && (行[行长 - 1] == '\n' || 行[行长 - 1] == '\r')) 行[--行长] = '\0';

        if (strcmp(行, ":quit") == 0 || strcmp(行, ":q") == 0) break;
        if (strcmp(行, ":help") == 0) {
            显示帮助();
            continue;
        }
        if (strcmp(行, ":clear") == 0) {
            缓冲清空(&缓冲);
            if (解释器项) {
                解释器_释放(解释器项);
                解释器项 = NULL;
            }
            if (程序项) {
                程序_释放(程序项);
                程序项 = NULL;
            }
            printf("已清空。\n");
            continue;
        }
        if (strcmp(行, ":state") == 0) {
            if (!解释器项) {
                printf("还没有执行过，先用 :run。\n");
                continue;
            }
            for (int i = 0; i < (程序项 ? 程序项->领域数 : 0); i++) {
                printf("---- %s ----\n", 程序项->领域[i].名);
                解释器_打印快照(解释器项, 程序项->领域[i].名);
            }
            continue;
        }
        if (strncmp(行, ":show ", 6) == 0) {
            if (!解释器项 || !程序项) {
                printf("还没有执行过，先用 :run。\n");
                continue;
            }
            const char *名 = 行 + 6;
            int 找到 = 0;
            for (int i = 0; i < 程序项->领域数; i++) {
                值 *值项 = 解释器_取值(解释器项, 程序项->领域[i].名, 名);
                if (值项) {
                    char *文本 = 值_转文本(值项);
                    printf("%s = %s\n", 名, 文本);
                    free(文本);
                    找到 = 1;
                }
            }
            if (!找到) printf("没有名为 '%s' 的状态或推导。\n", 名);
            continue;
        }
        if (strcmp(行, ":run") == 0 || strcmp(行, ":check") == 0) {
            if (缓冲.长 == 0) {
                printf("源码为空。\n");
                continue;
            }
            if (解释器项) {
                解释器_释放(解释器项);
                解释器项 = NULL;
            }
            if (程序项) {
                程序_释放(程序项);
                程序项 = NULL;
            }
            int 只检查 = (strcmp(行, ":check") == 0);
            /* 复用运行源码，但需要把解释器留下给 :state 用：这里单独展开一次 */
            记号流 流;
            if (词法分析(缓冲.源, &流) != 0) {
                fprintf(stderr, "词法错误（第 %d 行第 %d 列）：%s\n", 流.错误行, 流.错误列,
                        流.错误);
                打印上下文(缓冲.源, 流.错误行, 流.错误列);
                记号流_释放(&流);
                失败后撤行(&缓冲, 流.错误行);
                continue;
            }
            char 语法错误[768];
            程序 *新程序 = 语法分析(&流, 语法错误, sizeof(语法错误));
            记号流_释放(&流);
            if (!新程序) {
                fprintf(stderr, "语法错误：%s\n", 语法错误);
                int 行号 = 0, 列号 = 0;
                if (sscanf(语法错误, "第 %d 行第 %d 列", &行号, &列号) == 2) {
                    打印上下文(缓冲.源, 行号, 列号);
                }
                失败后撤行(&缓冲, 行号);
                continue;
            }
            char 静态错误[768];
            if (静态检查(新程序, 静态错误, sizeof(静态错误)) != 0) {
                fprintf(stderr, "检查未通过：%s\n", 静态错误);
                int 行号 = 0, 列号 = 0;
                if (sscanf(静态错误, "第 %d 行第 %d 列", &行号, &列号) == 2) {
                    打印上下文(缓冲.源, 行号, 列号);
                }
                程序_释放(新程序);
                失败后撤行(&缓冲, 行号);
                continue;
            }
            if (只检查) {
                printf("语法检查通过：领域 %d 个，入口调用 %d 条\n", 新程序->领域数,
                       新程序->调用数);
                程序_释放(新程序);
                continue;
            }
            解释器 *新解释器 = 解释器_新建(新程序);
            错误项.有错 = 0;
            新解释器->错误 = &错误项;
            if (解释器_初始化(新解释器) != 0) {
                fprintf(stderr, "初始化失败：第 %d 行第 %d 列：%s\n", 错误项.行, 错误项.列,
                        错误项.消息);
                解释器_释放(新解释器);
                程序_释放(新程序);
                continue;
            }
            printf("第 %d 次执行：%d 条入口调用\n", 序号++, 新程序->调用数);
            int 失败 = 0;
            for (int i = 0; i < 新程序->调用数; i++) {
                错误项.有错 = 0;
                if (解释器_执行调用(新解释器, &新程序->调用[i], i) != 0) {
                    fprintf(stderr, "运行失败：第 %d 行第 %d 列：%s\n", 错误项.行, 错误项.列,
                            错误项.消息);
                    失败 = 1;
                    break;
                }
            }
            if (!失败) printf("（执行完成，可用 :state 查看快照）\n");
            解释器项 = 新解释器;
            程序项 = 新程序;
            continue;
        }
        /* 只有「冒号开头且不是领域声明 :: 」才当命令。
         * 之前用行[0] == ':' 判断，把 `:: 领域` 也吞成未知命令，
         * 结果交互模式下根本没法输入一个领域。 */
        if (行[0] == ':' && !(行[1] == ':')) {
            printf("未知命令 '%s'，用 :help 查看。\n", 行);
            continue;
        }

        /* 每行追加后检查一次：一旦源码构成完整程序，就提示可以执行。
         * 用 已提示 记住状态，免得连续几行都重复提示。 */
        int 之前完整 = 可以执行(&缓冲);
        缓冲追加(&缓冲, 行);
        if (!之前完整 && 可以执行(&缓冲)) {
            printf("（源码已完整；可继续追加入口调用，或输入 :run 执行）\n");
        }
    }

    if (解释器项) 解释器_释放(解释器项);
    if (程序项) 程序_释放(程序项);
    free(缓冲.源);
    return 0;
}

/* 双击 .app 时没有终端：stdin 既不是 TTY，也接不到任何输入（是 /dev/null），
 * 直接进交互模式会瞬间退出。这时打开系统「终端」把会话挂上去。
 *
 * 注意不能只看 isatty：`lanxu < 程序.lanxu`、`echo :quit | lanxu` 的 stdin
 * 也不是 TTY，但那是**有输入**的正常用法，必须照常读，不能弹终端。 */
static int 是双击启动(void)
{
    if (平台_是否终端(0)) return 0;              /* 终端里运行 */
    struct stat 信息;
    if (fstat(STDIN_FILENO, &信息) != 0) return 1;  /* 取不到状态，按双击处理 */
    if (S_ISFIFO(信息.st_mode)) return 0;          /* 管道输入 */
    if (S_ISREG(信息.st_mode)) return 0;           /* 重定向文件 */
    if (S_ISCHR(信息.st_mode)) {
        /* /dev/null 之类字符设备：没有真实输入 */
        return 1;
    }
    return 0;
}

/* 双击 .app 时没有终端。这里用 osascript 让「终端」执行命令，
 * 而不是 open -a Terminal <二进制>：后者会被当成「用终端打开文稿」，
 * 在受限环境里会被拒绝（"不允许在终端中打开文稿"）。
 *
 * 脚本里用 `do script ... in window 1` 打开新窗口并执行，等价于用户
 * 自己开一个终端、敲下命令；这也是 AppleScript 的标准做法。 */
static int 在终端里重新启动(const char *自我)
{
#if defined(__APPLE__)
    /* 双击 .app 时没有终端。用 osascript 让「终端」执行命令，
     * 而不是 open -a Terminal <二进制>：后者会被当成「用终端打开文稿」，
     * 受限环境里会被拒绝（"不允许在终端中打开文稿"）。
     *
     * 引用的正确做法是 AppleScript 的 `quoted form of`：它调用 POSIX shell
     * 的引用规则，自己处理空格、引号和中文。手工加反斜杠会变成两层转义，
     * 终端里就会看到 "untitled\ folder" 这种把空格写成反斜杠的路径。 */
    char 命令[8192];
    snprintf(命令, sizeof(命令),
             "osascript -e 'set p to quoted form of \"%s\"' "
             "-e 'tell application \"Terminal\" to do script p' "
             "-e 'tell application \"Terminal\" to activate'",
             自我);
    int 结果 = system(命令);
    if (结果 == 0) return 0;
    fprintf(stderr, "无法打开终端窗口，请在命令行里运行：%s\n", 自我);
    return 1;
#else
    fprintf(stderr, "没有可用的终端，请在命令行里运行：%s\n", 自我);
    return 1;
#endif
}

int main(int 参数数, char **参数)
{
    if (参数数 == 1) {
        if (是双击启动()) {
            return 在终端里重新启动(参数[0]);
        }
        return 交互模式();
    }

    const char *命令 = 参数[1];
    if (strcmp(命令, "--help") == 0 || strcmp(命令, "-h") == 0) {
        显示帮助();
        return 0;
    }
    if (strcmp(命令, "--version") == 0 || strcmp(命令, "-V") == 0) {
        printf("lanxu %s（C 实现）\n", 版本);
        return 0;
    }
    if (strcmp(命令, "serve") == 0) {
        return 服务_命令行(参数数, 参数);
    }
    if (strcmp(命令, "-") == 0) {
        /* 从标准输入读完整程序 */
        size_t 容量 = 4096, 长 = 0;
        char *源 = (char *)malloc(容量);
        if (!源) {
            fprintf(stderr, "内存不足\n");
            return 70;
        }
        size_t 已读;
        while ((已读 = fread(源 + 长, 1, 容量 - 长 - 1, stdin)) > 0) {
            长 += 已读;
            if (长 + 1 >= 容量) {
                容量 *= 2;
                源 = (char *)realloc(源, 容量);
                if (!源) {
                    fprintf(stderr, "内存不足\n");
                    return 70;
                }
            }
        }
        源[长] = '\0';
        int 结果 = 运行源码(源, "<stdin>", 0, 0, 0);
        free(源);
        return 结果;
    }

    int 只检查 = 0, 打印记号 = 0, 详细 = 0;
    const char *路径 = NULL;
    for (int i = 1; i < 参数数; i++) {
        if (strcmp(参数[i], "check") == 0) 只检查 = 1;
        else if (strcmp(参数[i], "tokens") == 0) 打印记号 = 1;
        else if (strcmp(参数[i], "run") == 0) 只检查 = 0;
        else if (strcmp(参数[i], "--state") == 0) 详细 = 1;
        else if (参数[i][0] == '-') {
            fprintf(stderr, "未知选项：%s\n", 参数[i]);
            return 2;
        } else 路径 = 参数[i];
    }
    if (!路径) {
        fprintf(stderr, "缺少程序文件。用 --help 查看用法。\n");
        return 2;
    }

    char 错误[512];
    size_t 长度 = 0;
    char *源 = 读取文件(路径, &长度, 错误, sizeof(错误));
    if (!源) {
        fprintf(stderr, "%s\n", 错误);
        return 1;
    }
    int 结果 = 运行源码(源, 路径, 只检查, 打印记号, 详细);
    free(源);
    return 结果;
}
