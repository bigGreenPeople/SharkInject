#include <jni.h>
#include <string.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <dlfcn.h>
#include "PrintLog.h"
#include "fake_dlfcn.h"
#include "load_dex.h"

#if defined(__aarch64__) || defined(__x86_64__)
static const char *const kLibAndroidRuntimePath = "/system/lib64/libandroid_runtime.so";
#else
static const char *const kLibAndroidRuntimePath = "/system/lib/libandroid_runtime.so";
#endif

/**
 * 读取当前被注入宿主进程自身的包名（通过读取 /proc/self/cmdline）
 *
 * @param buf     [输出缓冲区] 用于存放读取到的宿主应用包名字符串
 * @param max_len 缓冲区 buf 的最大字节长度
 */
static void get_current_package_name(char *buf, size_t max_len) {
    if (buf == NULL || max_len == 0) {
        return;
    }
    buf[0] = '\0';
    FILE *fp = fopen("/proc/self/cmdline", "r");
    if (fp != NULL) {
        size_t n = fread(buf, 1, max_len - 1, fp);
        fclose(fp);
        if (n > 0) {
            buf[n] = '\0';
        }
    }
    if (buf[0] == '\0') {
        snprintf(buf, max_len, "com.shark.initapp");
    }
}

/**
 * [Dex 加载方案二：宿主融合模式]
 * 使用 DexFile.loadDex 加载插件 Dex，并将其构造为 Element 插入到宿主 App 的
 * PathClassLoader.pathList.dexElements 数组末尾，随后调用 Entry.onLoad() 入口方法。
 * 特点：插件与宿主共用同一个 ClassLoader，但在宿主中遍历 dexElements 可以看到注入的 Dex。
 *
 * @param env     当前已附加到 ART 虚拟机的线程 JNIEnv 指针
 * @param jarpath 待加载的插件 Dex/Jar 文件在设备上的绝对路径（如 "/data/local/tmp/classes.dex"）
 */
void load_dex_and_run2(JNIEnv *env, const char *jarpath) {
    char pkgName[256] = {0};
    get_current_package_name(pkgName, sizeof(pkgName));

    jobject dexObject = LoadDex(env, jarpath, pkgName);
    if (dexObject == NULL) {
        LOGE("LoadDex failed for %s", jarpath);
        return;
    }

    jobject appPathClassLoader = getClassLoader(env);
    if (appPathClassLoader == NULL) {
        LOGE("getClassLoader failed");
        env->DeleteLocalRef(dexObject);
        return;
    }

    makeDexElements(env, appPathClassLoader, dexObject);

    const char *targetClass = "com/app/service/Entry";
    jclass Inject = myFindClass(env, targetClass, dexObject);
    if (Inject == NULL) {
        LOGE("Cannot find class %s", targetClass);
        env->DeleteLocalRef(dexObject);
        return;
    }

    jmethodID mainMethod = env->GetStaticMethodID(
            Inject, "onLoad", "(Ldalvik/system/PathClassLoader;Ljava/lang/String;Z)V");
    if (ClearException(env) || mainMethod == NULL) {
        LOGE("find Inject class Entry.onLoad jmethodId failed");
        env->DeleteLocalRef(Inject);
        env->DeleteLocalRef(dexObject);
        return;
    }

    jstring pkgNameStr = env->NewStringUTF(pkgName);
    env->CallStaticVoidMethod(Inject, mainMethod, appPathClassLoader, pkgNameStr, JNI_FALSE);
    if (ClearException(env)) {
        LOGE("call Entry.onLoad method failed");
    }

    env->DeleteLocalRef(pkgNameStr);
    env->DeleteLocalRef(Inject);
    env->DeleteLocalRef(dexObject);
}

/**
 * [Dex 加载方案一（默认启用）：独立 ClassLoader 隔离模式]
 * 创建一个全新的独立 PathClassLoader 来加载插件 Dex，不修改宿主原有的 dexElements 数组；
 * 随后将宿主的 appPathClassLoader 作为参数传递给插件入口 com.app.service.Entry.onLoad()。
 * 特点：隐蔽性高（宿主遍历自身 ClassLoader 看不到插件 Dex），且插件自带的第三方库（Gson/WebSocket）与宿主完全隔离。
 *
 * @param env     当前已附加到 ART 虚拟机的线程 JNIEnv 指针
 * @param jarpath 待加载的插件 Dex/Jar 文件在设备上的绝对路径（如 "/data/local/tmp/classes.dex"）
 */
void load_dex_and_run(JNIEnv *env, const char *jarpath) {
    jobject appPathClassLoader = getClassLoader(env);
    if (appPathClassLoader == NULL) {
        LOGE("Failed to get host app PathClassLoader");
        return;
    }

    // 提取 jarpath 所在的目录作为 nativeSearchPath
    char native_dir[1024] = "/data/local/tmp";
    const char *last_slash = strrchr(jarpath, '/');
    if (last_slash != NULL && (size_t)(last_slash - jarpath) < sizeof(native_dir)) {
        size_t dir_len = (size_t)(last_slash - jarpath);
        memcpy(native_dir, jarpath, dir_len);
        native_dir[dir_len] = '\0';
    }

    jobject myClassLoader = createNewClassLoader(env, jarpath, native_dir);
    LOGI("myClassLoader: %p", myClassLoader);
    if (myClassLoader == NULL) {
        LOGE("createNewClassLoader returned NULL");
        return;
    }

    jclass entry_class = findClassFromLoader(env, myClassLoader, "com.app.service.Entry");
    if (entry_class != NULL) {
        LOGI("Entry Class: %p", entry_class);
        jmethodID entry_method = env->GetStaticMethodID(
                entry_class, "onLoad", "(Ldalvik/system/PathClassLoader;Ljava/lang/String;Z)V");

        if (!ClearException(env) && entry_method != NULL) {
            char pkgName[256] = {0};
            get_current_package_name(pkgName, sizeof(pkgName));
            jstring pkgNameStr = env->NewStringUTF(pkgName);

            env->CallStaticVoidMethod(
                    entry_class, entry_method, appPathClassLoader, pkgNameStr, JNI_FALSE);
            ClearException(env);
            env->DeleteLocalRef(pkgNameStr);
        } else {
            LOGE("Failed to resolve Entry.onLoad method");
        }
        env->DeleteLocalRef(entry_class);
    }

    env->DeleteLocalRef(myClassLoader);
}

/**
 * 注入后台工作线程主函数：
 *   1. 使用 fake_dlopen (dlopen_ex) 解析内存中 libandroid_runtime.so 的符号表
 *   2. 查找全局变量 android::AndroidRuntime::mJavaVM (_ZN7android14AndroidRuntime7mJavaVME) 获取 JavaVM*
 *   3. 调用 AttachCurrentThread 将当前 C++ 线程附加到 ART 虚拟机获取 JNIEnv*
 *   4. 调用 load_dex_and_run 加载插件 classes.dex 并执行 Java 入口逻辑
 *   5. 完成后调用 DetachCurrentThread 脱离虚拟机并释放路径字符串内存
 *
 * @param arg 线程参数指针，实际为堆上分配的插件 Dex 路径字符串 (char*)，函数结束前负责 free
 * @return    固定返回 NULL
 */
static void *_clientInit(void *arg) {
    char *jarpath = (char *)arg;
    if (jarpath == NULL) {
        return NULL;
    }

    JNIEnv *env = NULL;
    void *handle = dlopen_ex(kLibAndroidRuntimePath, RTLD_NOW);
    LOGI("dlopen_ex for %s returned %p", kLibAndroidRuntimePath, handle);
    if (handle == NULL) {
        free(jarpath);
        return NULL;
    }

    void *pVM = dlsym_ex(handle, "_ZN7android14AndroidRuntime7mJavaVME");
    if (pVM == NULL) {
        LOGE("Failed to resolve _ZN7android14AndroidRuntime7mJavaVME");
        dlclose_ex(handle);
        free(jarpath);
        return NULL;
    }

    JavaVM *javaVM = (JavaVM *)(*(void **)pVM);
    dlclose_ex(handle);

    LOGI("Resolved mJavaVM: %p", javaVM);
    if (javaVM != NULL) {
        jint result = javaVM->AttachCurrentThread(&env, NULL);
        if (result == JNI_OK && env != NULL) {
            LOGI("AttachCurrentThread ok. JavaVM: %p, JNIEnv: %p", javaVM, env);
            load_dex_and_run(env, jarpath);
            javaVM->DetachCurrentThread();
            LOGI("DetachCurrentThread finished");
        } else {
            LOGE("AttachCurrentThread failed: %d", result);
        }
    }

    free(jarpath);
    return NULL;
}

/**
 * 供外部 Ptrace 注入器 (SharkInject) 通过 dlsym 查找并远程调用的导出入口函数
 * 注意：为防止阻塞被 ptrace 劫持的宿主线程，此函数仅深拷贝参数并拉起一个脱离式 (Detached) 后台线程执行初始化，自身立即返回 0
 *
 * @param so_parameter 外部 ptrace 传入的参数字符串指针（即待加载的 classes.dex 绝对路径）
 * @return             成功拉起后台线程返回 0；参数为空或创建线程失败返回 -1
 */
extern "C" __attribute__((visibility("default"))) int entry(const char *so_parameter) {
    LOGI("[InjectModule] entry() called with parameter: %s", so_parameter ? so_parameter : "NULL");
    if (so_parameter == NULL || so_parameter[0] == '\0') {
        return -1;
    }

    // 立即深拷贝参数字符串，防止 ptrace 脱离或远程内存释放后悬垂指针
    char *param_copy = strdup(so_parameter);
    if (param_copy == NULL) {
        return -1;
    }

    pthread_t thread_id;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    int ret = pthread_create(&thread_id, &attr, _clientInit, (void *)param_copy);
    pthread_attr_destroy(&attr);

    if (ret != 0) {
        LOGE("pthread_create failed: %d", ret);
        free(param_copy);
        return -1;
    }

    return 0;
}
