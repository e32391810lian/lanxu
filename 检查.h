#ifndef LANXU_检查_H
#define LANXU_检查_H

#include "语法.h"

#include <stddef.h>

/* 静态检查：重名、写入目标、名称解析、纯函数可见性、推导环、入口调用。
 * 返回 0 通过；失败时 错误 里是「第 N 行第 M 列：...」格式的消息。 */
int 静态检查(程序 *程序项, char *错误, size_t 错误容量);

#endif
