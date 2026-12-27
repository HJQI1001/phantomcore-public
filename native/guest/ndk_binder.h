/* PhantomCore Guest: 通过 dlopen 使用镜像内的 libbinder_ndk.so（架构：pc_testservice dlopen libbinder_ndk.so）。
 * 使用 NDK 头文件中的类型定义，函数指针在运行时解析。 */
#ifndef PC_NDK_BINDER_H
#define PC_NDK_BINDER_H
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <dlfcn.h>
#include <stdio.h>

typedef struct ndk_api {
    void *lib;
    AIBinder_Class *(*Class_define)(const char *, AIBinder_Class_onCreate, AIBinder_Class_onDestroy, AIBinder_Class_onTransact);
    void (*Class_setOnDump)(AIBinder_Class *, AIBinder_onDump);
    AIBinder *(*new_)(const AIBinder_Class *, void *);
    binder_status_t (*transact)(AIBinder *, transaction_code_t, AParcel **, AParcel **, binder_flags_t);
    void (*decStrong)(AIBinder *);
    void (*incStrong)(AIBinder *);
    bool (*isRemote)(const AIBinder *);
    bool (*isAlive)(const AIBinder *);
    binder_status_t (*ping)(AIBinder *);
    binder_status_t (*dump)(AIBinder *, int, const char **, uint32_t);
    binder_status_t (*linkToDeath)(AIBinder *, AIBinder_DeathRecipient *, void *);
    AIBinder_DeathRecipient *(*DeathRecipient_new)(AIBinder_DeathRecipient_onBinderDied);
    void (*DeathRecipient_delete)(AIBinder_DeathRecipient *);
    AIBinder *(*getCalling)(void); /* 未使用 */

    binder_status_t (*writeInt32)(AParcel *, int32_t);
    binder_status_t (*readInt32)(const AParcel *, int32_t *);
    binder_status_t (*writeUint32)(AParcel *, uint32_t);
    binder_status_t (*readUint32)(const AParcel *, uint32_t *);
    binder_status_t (*writeFd)(AParcel *, int);
    binder_status_t (*readFd)(const AParcel *, int *);
    binder_status_t (*writeStrongBinder)(AParcel *, AIBinder *);
    binder_status_t (*readStrongBinder)(const AParcel *, AIBinder **);
    binder_status_t (*writeString)(AParcel *, const char *, int32_t);

    binder_status_t (*addService)(AIBinder *, const char *);
    AIBinder *(*checkService)(const char *);
    AIBinder *(*getService)(const char *);
    void (*joinThreadPool)(void);
    void (*setMaxThreads)(uint32_t);
    bool (*isServiceManagerAvailable)(void);
    bool (*associateClass)(AIBinder *, const AIBinder_Class *); /* 远端 binder 发事务前必须关联类 */
    void (*startThreadPool)(void);                               /* 接收死亡通知需要线程池 */
} ndk_api_t;

static ndk_api_t g_ndk;

#define NDK_SYM(field, name) do { *(void **)(&g_ndk.field) = dlsym(g_ndk.lib, name); \
    if (!g_ndk.field) { fprintf(stderr, "dlsym %s failed\n", name); return -1; } } while (0)

static inline int ndk_load(void) {
    g_ndk.lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!g_ndk.lib) { fprintf(stderr, "dlopen libbinder_ndk.so failed: %s\n", dlerror()); return -1; }
    NDK_SYM(Class_define, "AIBinder_Class_define");
    NDK_SYM(Class_setOnDump, "AIBinder_Class_setOnDump");
    NDK_SYM(new_, "AIBinder_new");
    NDK_SYM(transact, "AIBinder_transact");
    NDK_SYM(decStrong, "AIBinder_decStrong");
    NDK_SYM(incStrong, "AIBinder_incStrong");
    NDK_SYM(isAlive, "AIBinder_isAlive");
    NDK_SYM(ping, "AIBinder_ping");
    NDK_SYM(linkToDeath, "AIBinder_linkToDeath");
    NDK_SYM(DeathRecipient_new, "AIBinder_DeathRecipient_new");
    NDK_SYM(writeInt32, "AParcel_writeInt32");
    NDK_SYM(readInt32, "AParcel_readInt32");
    NDK_SYM(writeUint32, "AParcel_writeUint32");
    NDK_SYM(readUint32, "AParcel_readUint32");
    NDK_SYM(writeFd, "AParcel_writeParcelFileDescriptor");
    NDK_SYM(readFd, "AParcel_readParcelFileDescriptor");
    NDK_SYM(writeStrongBinder, "AParcel_writeStrongBinder");
    NDK_SYM(readStrongBinder, "AParcel_readStrongBinder");
    NDK_SYM(addService, "AServiceManager_addService");
    NDK_SYM(checkService, "AServiceManager_checkService");
    NDK_SYM(joinThreadPool, "ABinderProcess_joinThreadPool");
    NDK_SYM(setMaxThreads, "ABinderProcess_setThreadPoolMaxThreadCount");
    NDK_SYM(associateClass, "AIBinder_associateClass");
    NDK_SYM(startThreadPool, "ABinderProcess_startThreadPool");
    return 0;
}
#endif
