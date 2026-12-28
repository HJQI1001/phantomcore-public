/* PhantomCore: ARM64 系统调用号与过滤器接口（架构 3.1 节原文） */
#ifndef PC_SC_H
#define PC_SC_H
#include <stddef.h>
#include <stdint.h>
#include <linux/filter.h>

/* ARM64 (asm-generic) 系统调用号 */
#define PC_NR_setxattr_first 5   /* 5..16 *xattr 路径/fd 族 */
#define PC_NR_xattr_last 16
#define PC_NR_getcwd 17
#define PC_NR_dup 23
#define PC_NR_dup3 24
#define PC_NR_fcntl 25
#define PC_NR_inotify_add_watch 27
#define PC_NR_ioctl 29
#define PC_NR_mknodat 33
#define PC_NR_mkdirat 34
#define PC_NR_unlinkat 35
#define PC_NR_symlinkat 36
#define PC_NR_linkat 37
#define PC_NR_renameat 38
#define PC_NR_statfs 43
#define PC_NR_truncate 45
#define PC_NR_faccessat 48
#define PC_NR_chdir 49
#define PC_NR_fchmodat 53
#define PC_NR_fchownat 54
#define PC_NR_openat 56
#define PC_NR_close 57
#define PC_NR_getdents64 61
#define PC_NR_readlinkat 78
#define PC_NR_newfstatat 79
#define PC_NR_fstat 80
#define PC_NR_utimensat 88
#define PC_NR_waitid 95
#define PC_NR_kill 129
#define PC_NR_tkill 130
#define PC_NR_tgkill 131
#define PC_NR_rt_sigaction 134
#define PC_NR_rt_sigprocmask 135
#define PC_NR_rt_sigqueueinfo 138
#define PC_NR_reboot 142
#define PC_NR_setregid 143        /* 143..152 set*id/get*resid/setfs*id */
#define PC_NR_setfsgid 152
#define PC_NR_setpgid 154         /* 154..159 pgrp/sid/groups */
#define PC_NR_setgroups 159
#define PC_NR_uname 160
#define PC_NR_prctl 167
#define PC_NR_getpid 172          /* 172..178 getpid..gettid */
#define PC_NR_gettid 178
#define PC_NR_socket 198
#define PC_NR_bind 200
#define PC_NR_connect 203
#define PC_NR_recvfrom 207
#define PC_NR_getsockopt 209
#define PC_NR_recvmsg 212
#define PC_NR_clone 220
#define PC_NR_execve 221
#define PC_NR_mmap 222
#define PC_NR_rt_tgsigqueueinfo 240
#define PC_NR_wait4 260
#define PC_NR_renameat2 276
#define PC_NR_execveat 281
#define PC_NR_statx 291
#define PC_NR_clone3 435
#define PC_NR_close_range 436
#define PC_NR_openat2 437
#define PC_NR_faccessat2 439

#define PC_SECCOMP_COOKIE 0x5043u  /* SECCOMP_RET_DATA，区分宿主 zygote 过滤器的 SIGSYS */
#define PC_BPF_MAX 512u

/* 返回指令条数。tramp 区间不得跨 4GiB 边界。 */
size_t pc_build_filter(struct sock_filter *f, uintptr_t tramp_lo, uintptr_t tramp_hi, uint32_t cloak_base);
#endif
