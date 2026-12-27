/* PhantomCore: common 静态库对外接口（bionic 进程使用） */
#ifndef PC_COMMON_H
#define PC_COMMON_H
#include <stdint.h>
#include "pc/pc_ctl.h"
#include "pc/pc_shm.h"

void pc_common_page_init(void);
void pc_log_open_file(const char *path);
void pc_log(int prio, const char *tag, const char *fmt, ...);

int pc_ctl_send(int fd, uint16_t cmd, int32_t status, const void *payload, uint32_t len,
                const int *fds, uint32_t nfds);
int pc_ctl_recv(int fd, pc_ctl_hdr_t *h, void *buf, uint32_t cap, int *fds, uint32_t *nfds);
#endif
