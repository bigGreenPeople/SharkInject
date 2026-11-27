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
 * 读取当前进程自身的包名（通过 /proc/self/cmdline）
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
 * 方案二：将插件 Dex 插入到宿主 App 的 PathClassLoader.pathList.dexElements 中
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
 * 方案一（默认）：创建独立的 PathClassLoader 加载插件 Dex，不污染宿主 ClassLoader 的 dexElements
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
