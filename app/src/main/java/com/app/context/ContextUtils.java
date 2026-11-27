package com.app.context;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.Looper;

import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Callable;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

public class ContextUtils {
    private static volatile ContextUtils sInstance;
    private final ClassLoader mClassLoader;
    private final Handler mMainHandler = new Handler(Looper.getMainLooper());

    private ContextUtils(ClassLoader classLoader) {
        this.mClassLoader = classLoader;
    }

    public static synchronized ContextUtils getInstance(ClassLoader classLoader) {
        if (sInstance == null) {
            sInstance = new ContextUtils(classLoader);
        }
        return sInstance;
    }

    public static ContextUtils getInstance() {
        if (sInstance == null) {
            throw new IllegalStateException("ContextUtils is not initialized yet");
        }
        return sInstance;
    }

    /**
     * 在主线程异步执行任务（不依赖 topActivity 是否为空）
     */
    public void runOnUiThread(RunUiInterface task) {
        if (task == null) {
            return;
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            task.fun();
        } else {
            mMainHandler.post(task::fun);
        }
    }

    /**
     * 在主线程同步执行带返回值的任务，带超时保护（用于后台 WebSocket 线程安全读取 View 树或截图）
     */
    public <T> T callOnUiThreadSync(Callable<T> callable, long timeoutMs) {
        if (callable == null) {
            return null;
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            try {
                return callable.call();
            } catch (Exception e) {
                e.printStackTrace();
                return null;
            }
        }

        final AtomicReference<T> resultRef = new AtomicReference<>();
        final CountDownLatch latch = new CountDownLatch(1);
        mMainHandler.post(() -> {
            try {
                resultRef.set(callable.call());
            } catch (Exception e) {
                e.printStackTrace();
            } finally {
                latch.countDown();
            }
        });

        try {
            latch.await(timeoutMs, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return resultRef.get();
    }

    public Application getApplication() {
        try {
            return (Application) mClassLoader.loadClass("android.app.ActivityThread")
                    .getMethod("currentApplication")
                    .invoke(null, (Object[]) null);
        } catch (Exception e) {
            throw new RuntimeException("Failed to reflection get currentApplication()", e);
        }
    }

    /**
     * 兼容原拼写错误的方法名
     */
    public Application geApplication() {
        return getApplication();
    }

    public PackageManager getPackageManager() {
        return getApplication().getPackageManager();
    }

    public List<Class<?>> getAllActivityClass() {
        PackageManager packageManager = getPackageManager();
        List<Class<?>> list = new ArrayList<>();
        Context context = getApplication();
        try {
            PackageInfo packageInfo = packageManager.getPackageInfo(
                    context.getPackageName(), PackageManager.GET_ACTIVITIES);
            if (packageInfo.activities != null) {
                for (ActivityInfo activityInfo : packageInfo.activities) {
                    Class<?> aClass = Class.forName(activityInfo.name, false, mClassLoader);
                    list.add(aClass);
                }
            }
        } catch (Exception exception) {
            throw new RuntimeException(exception);
        }
        return list;
    }

    /**
     * 获取当前处于前台（未 paused）的 Activity，避免使用在 Android 5.0+ 已废弃的 ActivityManager.getRunningTasks
     */
    public Activity getTopActivity() {
        List<Activity> runningActivities = getRunningActivitys();
        if (runningActivities.isEmpty()) {
            return null;
        }

        try {
            Class<?> activityThreadClass = mClassLoader.loadClass("android.app.ActivityThread");
            Object activityThread = activityThreadClass.getMethod("currentActivityThread").invoke(null);
            Field mActivitiesField = activityThreadClass.getDeclaredField("mActivities");
            mActivitiesField.setAccessible(true);
            Object mActivities = mActivitiesField.get(activityThread);

            if (mActivities instanceof Map) {
                Map<?, ?> arrayMap = (Map<?, ?>) mActivities;
                for (Object record : arrayMap.values()) {
                    if (record == null) continue;
                    Class<?> recordClass = record.getClass();
                    Field pausedField = recordClass.getDeclaredField("paused");
                    pausedField.setAccessible(true);
                    if (!pausedField.getBoolean(record)) {
                        Field activityField = recordClass.getDeclaredField("activity");
                        activityField.setAccessible(true);
                        return (Activity) activityField.get(record);
                    }
                }
            }
        } catch (Exception e) {
            e.printStackTrace();
        }

        return runningActivities.get(0);
    }

    public List<Activity> getRunningActivitys() {
        List<Activity> list = new ArrayList<>();
        try {
            Application application = getApplication();
            if (application == null) {
                return Collections.emptyList();
            }

            Field mLoadedApkField = Application.class.getDeclaredField("mLoadedApk");
            mLoadedApkField.setAccessible(true);
            Object mLoadedApk = mLoadedApkField.get(application);
            if (mLoadedApk == null) {
                return Collections.emptyList();
            }

            Field mActivityThreadField = mLoadedApk.getClass().getDeclaredField("mActivityThread");
            mActivityThreadField.setAccessible(true);
            Object mActivityThread = mActivityThreadField.get(mLoadedApk);
            if (mActivityThread == null) {
                return Collections.emptyList();
            }

            Field mActivitiesField = mActivityThread.getClass().getDeclaredField("mActivities");
            mActivitiesField.setAccessible(true);
            Object mActivities = mActivitiesField.get(mActivityThread);

            if (mActivities instanceof Map) {
                Map<?, ?> arrayMap = (Map<?, ?>) mActivities;
                for (Object value : arrayMap.values()) {
                    if (value == null) continue;
                    Field activityField = value.getClass().getDeclaredField("activity");
                    activityField.setAccessible(true);
                    Activity activity = (Activity) activityField.get(value);
                    if (activity != null && !activity.isDestroyed()) {
                        list.add(activity);
                    }
                }
            }
        } catch (Exception e) {
            e.printStackTrace();
        }
        return list;
    }
}
