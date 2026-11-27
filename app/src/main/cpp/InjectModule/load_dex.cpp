#include "load_dex.h"
#include <android/log.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include "PrintLog.h"

static jobject g_orignalDex = NULL;
static jobject g_classLoader = NULL;

/**
 * 检查当前 JNIEnv 是否发生了未捕获的 Java 异常；若有则打印异常堆栈并清除该异常，防止后续 JNI 调用崩溃
 *
 * @param jenv 当前线程的 JNIEnv 指针
 * @return     若刚才发生了异常（并已被清除）返回 true；若无异常返回 false
 */
bool ClearException(JNIEnv *jenv) {
    jthrowable exception = jenv->ExceptionOccurred();
    if (exception != NULL) {
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
        jenv->DeleteLocalRef(exception);
        return true;
    }
    return false;
}

/**
 * 将已加载的 DexFile 对象包装为 DexPathList$Element，并追加到目标 ClassLoader 的 pathList.dexElements 数组末尾
 * （用于方案二 load_dex_and_run2 的宿主 ClassLoader 融合加载模式）
 *
 * @param env         当前线程的 JNIEnv 指针
 * @param classLoader 目标宿主 App 的 PathClassLoader 对象
 * @param dexFileobj  通过 DexFile.loadDex 加载得到的 dalvik.system.DexFile 对象
 * @return            成功合并进 dexElements 数组返回 1；失败返回 0
 */
int makeDexElements(JNIEnv *env, jobject classLoader, jobject dexFileobj) {
    if (classLoader == NULL || dexFileobj == NULL) {
        return 0;
    }

    jclass PathClassLoader = env->GetObjectClass(classLoader);
    jclass BaseDexClassLoader = env->GetSuperclass(PathClassLoader);

    // 获取 BaseDexClassLoader.pathList 字段
    jfieldID pathListid = env->GetFieldID(BaseDexClassLoader, "pathList", "Ldalvik/system/DexPathList;");
    if (ClearException(env) || pathListid == NULL) {
        env->DeleteLocalRef(BaseDexClassLoader);
        env->DeleteLocalRef(PathClassLoader);
        return 0;
    }
    jobject pathList = env->GetObjectField(classLoader, pathListid);

    // 获取 DexPathList 类与 dexElements 数组字段
    jclass DexPathListClass = env->GetObjectClass(pathList);
    jfieldID dexElementsid = env->GetFieldID(DexPathListClass, "dexElements", "[Ldalvik/system/DexPathList$Element;");
    if (ClearException(env) || dexElementsid == NULL) {
        env->DeleteLocalRef(DexPathListClass);
        env->DeleteLocalRef(pathList);
        env->DeleteLocalRef(BaseDexClassLoader);
        env->DeleteLocalRef(PathClassLoader);
        return 0;
    }

    jobjectArray dexElement = static_cast<jobjectArray>(env->GetObjectField(pathList, dexElementsid));
    jint len = env->GetArrayLength(dexElement);
    LOGI("Original Element size: %d", len);

    jclass ElementClass = env->FindClass("dalvik/system/DexPathList$Element");
    jmethodID Elementinit = env->GetMethodID(
            ElementClass, "<init>",
            "(Ljava/io/File;ZLjava/io/File;Ldalvik/system/DexFile;)V");
    if (ClearException(env) || Elementinit == NULL) {
        env->DeleteLocalRef(ElementClass);
        env->DeleteLocalRef(dexElement);
        env->DeleteLocalRef(DexPathListClass);
        env->DeleteLocalRef(pathList);
        env->DeleteLocalRef(BaseDexClassLoader);
        env->DeleteLocalRef(PathClassLoader);
        return 0;
    }

    if (len > 0) {
        jobject originalDexElement = env->GetObjectArrayElement(dexElement, 0);
        if (originalDexElement != NULL) {
            jfieldID tmp = env->GetFieldID(ElementClass, "dexFile", "Ldalvik/system/DexFile;");
            if (!ClearException(env) && tmp != NULL) {
                jobject origDex = env->GetObjectField(originalDexElement, tmp);
                if (!ClearException(env) && origDex != NULL) {
                    g_orignalDex = env->NewGlobalRef(origDex);
                    env->DeleteLocalRef(origDex);
                }
            }
            env->DeleteLocalRef(originalDexElement);
        }
    }

    jboolean isDirectory = JNI_FALSE;
    jobject element_obj = env->NewObject(ElementClass, Elementinit, NULL, isDirectory, NULL, dexFileobj);

    jobjectArray new_dexElement = env->NewObjectArray(len + 1, ElementClass, NULL);
    for (int i = 0; i < len; ++i) {
        jobject item = env->GetObjectArrayElement(dexElement, i);
        env->SetObjectArrayElement(new_dexElement, i, item);
        env->DeleteLocalRef(item);
    }

    env->SetObjectArrayElement(new_dexElement, len, element_obj);
    env->SetObjectField(pathList, dexElementsid, new_dexElement);
    LOGI("makeDexElements complete");

    env->DeleteLocalRef(new_dexElement);
    env->DeleteLocalRef(element_obj);
    env->DeleteLocalRef(ElementClass);
    env->DeleteLocalRef(dexElement);
    env->DeleteLocalRef(DexPathListClass);
    env->DeleteLocalRef(pathList);
    env->DeleteLocalRef(BaseDexClassLoader);
    env->DeleteLocalRef(PathClassLoader);
    return 1;
}

/**
 * 通过反射 android.app.ApplicationLoaders.gApplicationLoaders.mLoaders 提取当前宿主 App 的主 PathClassLoader
 *
 * @param jenv 当前线程的 JNIEnv 指针
 * @return     成功返回宿主 App 的 PathClassLoader 全局引用 (jobject)；失败返回 NULL
 */
jobject getClassLoader(JNIEnv *jenv) {
    if (g_classLoader != NULL) {
        return g_classLoader;
    }

    jclass clazzApplicationLoaders = jenv->FindClass("android/app/ApplicationLoaders");
    if (ClearException(jenv) || clazzApplicationLoaders == NULL) {
        LOGE("No class: android/app/ApplicationLoaders");
        return NULL;
    }

    jfieldID fieldApplicationLoaders = jenv->GetStaticFieldID(
            clazzApplicationLoaders, "gApplicationLoaders", "Landroid/app/ApplicationLoaders;");
    if (ClearException(jenv) || fieldApplicationLoaders == NULL) {
        LOGE("No Static Field: gApplicationLoaders");
        jenv->DeleteLocalRef(clazzApplicationLoaders);
        return NULL;
    }

    jobject objApplicationLoaders = jenv->GetStaticObjectField(clazzApplicationLoaders, fieldApplicationLoaders);
    if (ClearException(jenv) || objApplicationLoaders == NULL) {
        LOGE("GetStaticObjectField failed: gApplicationLoaders");
        jenv->DeleteLocalRef(clazzApplicationLoaders);
        return NULL;
    }

    jfieldID fieldLoaders = jenv->GetFieldID(clazzApplicationLoaders, "mLoaders", "Ljava/util/Map;");
    if (ClearException(jenv) || fieldLoaders == NULL) {
        fieldLoaders = jenv->GetFieldID(clazzApplicationLoaders, "mLoaders", "Landroid/util/ArrayMap;");
        if (ClearException(jenv) || fieldLoaders == NULL) {
            LOGE("No Field: mLoaders");
            jenv->DeleteLocalRef(objApplicationLoaders);
            jenv->DeleteLocalRef(clazzApplicationLoaders);
            return NULL;
        }
    }

    jobject objLoaders = jenv->GetObjectField(objApplicationLoaders, fieldLoaders);
    if (ClearException(jenv) || objLoaders == NULL) {
        LOGE("No object: mLoaders");
        jenv->DeleteLocalRef(objApplicationLoaders);
        jenv->DeleteLocalRef(clazzApplicationLoaders);
        return NULL;
    }

    jclass clazzMap = jenv->GetObjectClass(objLoaders);
    jmethodID methodValues = jenv->GetMethodID(clazzMap, "values", "()Ljava/util/Collection;");
    jobject values = jenv->CallObjectMethod(objLoaders, methodValues);
    if (ClearException(jenv) || values == NULL) {
        jenv->DeleteLocalRef(clazzMap);
        jenv->DeleteLocalRef(objLoaders);
        jenv->DeleteLocalRef(objApplicationLoaders);
        jenv->DeleteLocalRef(clazzApplicationLoaders);
        return NULL;
    }

    jclass clazzValues = jenv->GetObjectClass(values);
    jmethodID methodToArray = jenv->GetMethodID(clazzValues, "toArray", "()[Ljava/lang/Object;");
    jobjectArray classLoaders = (jobjectArray)jenv->CallObjectMethod(values, methodToArray);
    if (ClearException(jenv) || classLoaders == NULL) {
        jenv->DeleteLocalRef(clazzValues);
        jenv->DeleteLocalRef(values);
        jenv->DeleteLocalRef(clazzMap);
        jenv->DeleteLocalRef(objLoaders);
        jenv->DeleteLocalRef(objApplicationLoaders);
        jenv->DeleteLocalRef(clazzApplicationLoaders);
        return NULL;
    }

    int size = jenv->GetArrayLength(classLoaders);
    LOGI("classLoaders size: %d", size);

    for (int i = 0; i < size; i++) {
        jobject classLoader = jenv->GetObjectArrayElement(classLoaders, i);
        if (classLoader != NULL) {
            g_classLoader = jenv->NewGlobalRef(classLoader);
            jenv->DeleteLocalRef(classLoader);
            break;
        }
    }

    jenv->DeleteLocalRef(classLoaders);
    jenv->DeleteLocalRef(clazzValues);
    jenv->DeleteLocalRef(values);
    jenv->DeleteLocalRef(clazzMap);
    jenv->DeleteLocalRef(objLoaders);
    jenv->DeleteLocalRef(objApplicationLoaders);
    jenv->DeleteLocalRef(clazzApplicationLoaders);

    return g_classLoader;
}

/**
 * 类加载方式一：直接调用 dalvik.system.DexFile.loadClass(name, classLoader) 从指定 DexFile 对象中加载类
 *
 * @param jenv      当前线程的 JNIEnv 指针
 * @param name      目标类名（如 "com/app/service/Entry"）
 * @param dexObject 已加载的 dalvik.system.DexFile 对象
 * @return          成功返回对应的 jclass；失败返回 NULL
 */
jclass loadCLass_plan_one(JNIEnv *jenv, const char *name, jobject dexObject) {
    if (dexObject == NULL || name == NULL) {
        return NULL;
    }
    jclass DexFile = jenv->FindClass("dalvik/system/DexFile");
    if (ClearException(jenv) || DexFile == NULL) {
        return NULL;
    }
    jmethodID loadClass = jenv->GetMethodID(
            DexFile, "loadClass", "(Ljava/lang/String;Ljava/lang/ClassLoader;)Ljava/lang/Class;");
    if (ClearException(jenv) || loadClass == NULL) {
        LOGE("find loadClass methodId failed");
        jenv->DeleteLocalRef(DexFile);
        return NULL;
    }

    jstring className = jenv->NewStringUTF(name);
    jclass tClazz = (jclass)jenv->CallObjectMethod(dexObject, loadClass, className, g_classLoader);
    jenv->DeleteLocalRef(className);
    jenv->DeleteLocalRef(DexFile);

    if (ClearException(jenv)) {
        LOGE("loadClass %s failed", name);
        return NULL;
    }
    return tClazz;
}

/**
 * 类加载方式二：调用全局保存的宿主 ClassLoader.loadClass(name) 加载目标类（适用于 MultiDex 及已合并 dexElements 的情况）
 *
 * @param jenv 当前线程的 JNIEnv 指针
 * @param name 目标全限定类名（如 "com.app.service.Entry"）
 * @return     成功返回对应的 jclass；失败返回 NULL
 */
jclass loadCLass_plan_two(JNIEnv *jenv, const char *name) {
    if (g_classLoader == NULL || name == NULL) {
        return NULL;
    }
    jstring className = jenv->NewStringUTF(name);
    jclass clazzCL = jenv->GetObjectClass(g_classLoader);
    jmethodID loadClass = jenv->GetMethodID(clazzCL, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jclass tClazz = (jclass)jenv->CallObjectMethod(g_classLoader, loadClass, className);

    jenv->DeleteLocalRef(className);
    jenv->DeleteLocalRef(clazzCL);

    if (ClearException(jenv)) {
        LOGE("loadClass %s failed", name);
        return NULL;
    }
    return tClazz;
}

/**
 * 从应用 ClassLoader 中查找指定类的封装入口（内部默认采用 loadCLass_plan_two）
 *
 * @param jenv      当前线程的 JNIEnv 指针
 * @param name      目标类名
 * @param dexObject 关联的 DexFile 对象
 * @return          找到的 jclass；未找到返回 NULL
 */
jclass findAppClass_test(JNIEnv *jenv, const char *name, jobject dexObject) {
    (void)dexObject;
    jclass TargetClazz = loadCLass_plan_two(jenv, name);
    if (TargetClazz != NULL) {
        LOGI("loadClass %s successful", name);
    }
    return TargetClazz;
}

/**
 * 调用 dalvik.system.DexFile.loadDex(sourcePathName, outputPathName, 0) 加载外部 Dex 文件
 *
 * @param jenv    当前线程的 JNIEnv 指针
 * @param dexPath 待加载的外部 Dex 文件绝对路径（如 "/data/local/tmp/classes.dex"）
 * @param pKgName 宿主应用包名，用于拼接优化后 odex 输出路径（"/data/data/<pKgName>/hook.dat"）
 * @return        成功返回 dalvik.system.DexFile 对象 (jobject)；失败返回 NULL
 */
jobject LoadDex(JNIEnv *jenv, const char *dexPath, const char *pKgName) {
    jclass DexFile = jenv->FindClass("dalvik/system/DexFile");
    if (ClearException(jenv) || DexFile == NULL) {
        LOGE("find DexFile class failed");
        return NULL;
    }
    jmethodID loadDex = jenv->GetStaticMethodID(
            DexFile, "loadDex", "(Ljava/lang/String;Ljava/lang/String;I)Ldalvik/system/DexFile;");
    if (ClearException(jenv) || loadDex == NULL) {
        LOGE("find loadDex methodId failed");
        jenv->DeleteLocalRef(DexFile);
        return NULL;
    }

    jstring inPath = jenv->NewStringUTF(dexPath);
    char optPath[256] = {0};
    snprintf(optPath, sizeof(optPath), "/data/data/%s/hook.dat", pKgName);
    LOGI("LoadDex optFile path: %s", optPath);

    jstring outPath = jenv->NewStringUTF(optPath);
    jobject dexObject = jenv->CallStaticObjectMethod(DexFile, loadDex, inPath, outPath, 0);

    jenv->DeleteLocalRef(inPath);
    jenv->DeleteLocalRef(outPath);
    jenv->DeleteLocalRef(DexFile);

    if (ClearException(jenv)) {
        LOGE("call loadDex method failed");
        return NULL;
    }
    return dexObject;
}

/**
 * 查找指定名称的 Java 类：先尝试通过 JNI FindClass（BootClassLoader）查找，失败则回退到宿主 App ClassLoader 查找
 *
 * @param jenv            当前线程的 JNIEnv 指针
 * @param targetClassName 目标类名
 * @param dexObj          关联的 DexFile 对象
 * @return                成功返回对应的 jclass；失败返回 NULL
 */
jclass myFindClass(JNIEnv *jenv, const char *targetClassName, jobject dexObj) {
    jclass clazzTarget = jenv->FindClass(targetClassName);
    if (ClearException(jenv) || clazzTarget == NULL) {
        LOGI("Can't find class %s in bootclassloader, trying app classloader", targetClassName);
        clazzTarget = findAppClass_test(jenv, targetClassName, dexObj);
        if (clazzTarget == NULL) {
            LOGE("found class %s failed", targetClassName);
            return NULL;
        }
    }
    return clazzTarget;
}

/**
 * 创建一个全新的独立 dalvik.system.PathClassLoader 实例用于隔离加载插件 Dex
 * 构造函数签名：PathClassLoader(String dexPath, String librarySearchPath, ClassLoader parent)
 *
 * @param env        当前线程的 JNIEnv 指针
 * @param jarpath    要加载的插件 Dex/Jar 文件路径（如 "/data/local/tmp/classes.dex"）
 * @param nativepath 插件依赖的 Native 库 (.so) 搜索目录（如 "/data/local/tmp"）
 * @return           成功返回新建的 PathClassLoader 对象 (jobject)；失败返回 NULL
 */
jobject createNewClassLoader(JNIEnv *env, const char *jarpath, const char *nativepath) {
    jclass clzPathClassLoader = env->FindClass("dalvik/system/PathClassLoader");
    if (ClearException(env) || clzPathClassLoader == NULL) {
        return NULL;
    }

    jmethodID mdinitPathCL = env->GetMethodID(
            clzPathClassLoader, "<init>",
            "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V");
    if (ClearException(env) || mdinitPathCL == NULL) {
        env->DeleteLocalRef(clzPathClassLoader);
        return NULL;
    }

    jclass clzClassLoader = env->FindClass("java/lang/ClassLoader");
    jmethodID mdGetSystemCL = env->GetStaticMethodID(
            clzClassLoader, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
    jobject systemClassLoader = NULL;
    if (!ClearException(env) && mdGetSystemCL != NULL) {
        systemClassLoader = env->CallStaticObjectMethod(clzClassLoader, mdGetSystemCL);
        ClearException(env);
    }

    LOGI("PathClassLoader loading jarpath[%s], nativepath[%s]", jarpath, nativepath);

    jstring jarpath_str = env->NewStringUTF(jarpath);
    jstring nativepath_str = env->NewStringUTF(nativepath);

    jobject myClassLoader = env->NewObject(
            clzPathClassLoader, mdinitPathCL, jarpath_str, nativepath_str, systemClassLoader);
    ClearException(env);

    if (systemClassLoader != NULL) {
        env->DeleteLocalRef(systemClassLoader);
    }
    env->DeleteLocalRef(clzClassLoader);
    env->DeleteLocalRef(nativepath_str);
    env->DeleteLocalRef(jarpath_str);
    env->DeleteLocalRef(clzPathClassLoader);
    return myClassLoader;
}

/**
 * 调用指定 ClassLoader 实例的 loadClass (或 findClass) 方法加载指定的 Java 类
 *
 * @param env          当前线程的 JNIEnv 指针
 * @param class_loader 用于加载类的 ClassLoader 对象（如 createNewClassLoader 创建的独立加载器）
 * @param class_name   点分隔的目标全限定类名（如 "com.app.service.Entry"）
 * @return             成功返回加载到的 jclass；未找到返回 NULL
 */
jclass findClassFromLoader(JNIEnv *env, jobject class_loader, const char *class_name) {
    if (class_loader == NULL || class_name == NULL) {
        return NULL;
    }
    jclass clz = env->GetObjectClass(class_loader);
    jmethodID mid = env->GetMethodID(clz, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (ClearException(env) || mid == NULL) {
        mid = env->GetMethodID(clz, "findClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    }
    if (ClearException(env) || mid == NULL) {
        env->DeleteLocalRef(clz);
        return NULL;
    }

    jstring classNameStr = env->NewStringUTF(class_name);
    jobject target = env->CallObjectMethod(class_loader, mid, classNameStr);
    env->DeleteLocalRef(classNameStr);
    env->DeleteLocalRef(clz);

    if (!ClearException(env) && target != NULL) {
        return (jclass)target;
    }

    LOGE("Class %s not found", class_name);
    return NULL;
}
