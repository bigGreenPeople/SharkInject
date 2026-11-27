package com.app.service;

import android.app.Activity;

import com.app.context.ContextUtils;
import com.app.logic.LogicEntry;

import dalvik.system.PathClassLoader;

public class Entry {
    public static final String TAG = "SharkChilli";

    public static void onLoad(PathClassLoader classLoader, String pkgName, boolean flag) {
        ContextUtils contextUtils = ContextUtils.getInstance(classLoader);
        LogicEntry logicEntry = new LogicEntry();
        logicEntry.onLoad(classLoader, pkgName, flag);
        logicEntry.init();
        logicEntry.entry();

        Activity topActivity = contextUtils.getTopActivity();
        if (topActivity != null) {
            logicEntry.activityOnCreate(topActivity);
        }
    }
}
