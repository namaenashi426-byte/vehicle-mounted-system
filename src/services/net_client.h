#ifndef NET_CLIENT_H
#define NET_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NetClient NetClient;

typedef void (*NetClientMessageFn)(const uint8_t* data, size_t len, void* user);
typedef void (*NetClientStateFn)(int connected, void* user);

/* host/port 在 create 时复制；返回 NULL 表示参数或内存错误。 */
NetClient* net_client_create(const char* host, uint16_t port);
void net_client_destroy(NetClient* client);

/* 启动后台连接线程；重复调用返回 0。 */
int net_client_start(NetClient* client);
void net_client_stop(NetClient* client);
/* 主动断开并重启连接线程，用于半开连接/心跳超时恢复。 */
int net_client_reconnect(NetClient* client);

/* 发送一帧：4 字节网络序长度 + payload。len 必须为 1..65535。
 * 返回 0 成功，-1 未连接/参数错误/发送失败。 */
int net_client_send(NetClient* client, const void* data, size_t len);

void net_client_set_message_handler(NetClient* client,
                                    NetClientMessageFn handler,
                                    void* user);
void net_client_set_state_handler(NetClient* client,
                                  NetClientStateFn handler,
                                  void* user);

#ifdef __cplusplus
}
#endif

#endif
