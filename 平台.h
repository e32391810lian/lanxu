/* 平台.h —— POSIX / Windows 的薄适配层
 *
 * 解释器本体只用标准 C。真正需要平台差异的只有两处：
 *
 *   1. 服务层的套接字与线程（Windows 是 winsock2 + 线程 API）；
 *   2. 主程序判断「是不是双击启动」用的 isatty。
 *
 * 这里不追求抽象优雅，只求一条：除了本文件，其它 .c 里看不到 #ifdef _WIN32。
 */
#ifndef LANXU_平台_H
#define LANXU_平台_H

#ifdef _WIN32

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <process.h>

typedef SOCKET 平台套接字;
typedef HANDLE 平台互斥;
typedef HANDLE 平台线程;

/* Windows 没有 strcasestr；按 ASCII 不区分大小写实现一份。 */
static inline const char *平台_找子串(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !*needle) return haystack;
    size_t 长 = strlen(needle);
    for (const char *游 = haystack; *游; 游++) {
        size_t i = 0;
        while (i < 长) {
            char a = 游[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            i++;
        }
        if (i == 长) return 游;
    }
    return NULL;
}

static inline int 平台_初始化网络(void)
{
    WSADATA 数据;
    return WSAStartup(MAKEWORD(2, 2), &数据) == 0 ? 0 : -1;
}

static inline int 平台_关闭套接字(平台套接字 套) { return closesocket(套); }
static inline int 平台_半关闭(平台套接字 套) { return shutdown(套, SD_SEND); }
static inline int 平台_是否终端(int 文件号) { return _isatty(文件号); }

static inline 平台互斥 平台_建互斥(void)
{
    return CreateMutexA(NULL, FALSE, NULL);
}
static inline void 平台_加锁(平台互斥 锁) { WaitForSingleObject(锁, INFINITE); }
static inline void 平台_解锁(平台互斥 锁) { ReleaseMutex(锁); }

/* 线程入口签名是 unsigned __stdcall (void*)。用一个薄包装把 void* 函数转过去。 */
typedef void *(*平台_线程体)(void *);

typedef struct {
    平台_线程体 体;
    void *参数;
} 平台_线程包;

static inline unsigned __stdcall 平台_线程转接(void *原始)
{
    平台_线程包 *包 = (平台_线程包 *)原始;
    平台_线程体 体 = 包->体;
    void *参数 = 包->参数;
    free(包);
    体(参数);
    return 0;
}

/* 成功返回 1；失败返回 0。线程分离由 CloseHandle 完成。 */
static inline int 平台_开线程(平台线程 *线程出, 平台_线程体 体, void *参数)
{
    平台_线程包 *包 = (平台_线程包 *)malloc(sizeof(平台_线程包));
    if (!包) return 0;
    包->体 = 体;
    包->参数 = 参数;
    uintptr_t 句柄 = _beginthreadex(NULL, 0, 平台_线程转接, 包, 0, NULL);
    if (!句柄) {
        free(包);
        return 0;
    }
    *线程出 = (HANDLE)句柄;
    CloseHandle(*线程出);
    return 1;
}

#else  /* POSIX */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

typedef int 平台套接字;
typedef pthread_mutex_t 平台互斥;
typedef pthread_t 平台线程;

static inline const char *平台_找子串(const char *haystack, const char *needle)
{
    return strcasestr(haystack, needle);
}

static inline int 平台_初始化网络(void) { return 0; }
static inline int 平台_关闭套接字(平台套接字 套) { return close(套); }
static inline int 平台_半关闭(平台套接字 套) { return shutdown(套, SHUT_WR); }
static inline int 平台_是否终端(int 文件号) { return isatty(文件号); }

static inline 平台互斥 平台_建互斥(void)
{
    pthread_mutex_t 锁;
    pthread_mutex_init(&锁, NULL);
    return 锁;
}
static inline void 平台_加锁(平台互斥 锁) { pthread_mutex_lock(&锁); }
static inline void 平台_解锁(平台互斥 锁) { pthread_mutex_unlock(&锁); }

typedef void *(*平台_线程体)(void *);

static inline int 平台_开线程(平台线程 *线程出, 平台_线程体 体, void *参数)
{
    if (pthread_create(线程出, NULL, 体, 参数) != 0) return 0;
    pthread_detach(*线程出);
    return 1;
}

#endif

#endif
