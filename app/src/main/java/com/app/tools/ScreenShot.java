package com.app.tools;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Rect;
import android.view.View;

import java.io.ByteArrayOutputStream;
import java.io.FileOutputStream;
import java.io.IOException;

public class ScreenShot {
    public static final String TAG = "SharkChilli";

    /**
     * 使用 Canvas 绘制指定 Activity 的 DecorView 截屏（替代已废弃且易返回 null 的 DrawingCache）
     * 注意：必须在 UI 主线程调用，或通过 ContextUtils.callOnUiThreadSync 调用
     */
    private static Bitmap takeScreenShot(Activity activity) {
        if (activity == null || activity.getWindow() == null) {
            return null;
        }
        View view = activity.getWindow().getDecorView();
        int width = view.getWidth();
        int height = view.getHeight();
        if (width <= 0 || height <= 0) {
            return null;
        }

        Bitmap fullBitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(fullBitmap);
        view.draw(canvas);

        Rect frame = new Rect();
        view.getWindowVisibleDisplayFrame(frame);
        int statusBarHeight = Math.max(0, frame.top);

        if (statusBarHeight > 0 && statusBarHeight < height) {
            Bitmap cropped = Bitmap.createBitmap(
                    fullBitmap, 0, statusBarHeight, width, height - statusBarHeight);
            if (cropped != fullBitmap) {
                fullBitmap.recycle();
            }
            return cropped;
        }
        return fullBitmap;
    }

    private static void savePic(Bitmap b, String strFileName) {
        if (b == null || strFileName == null) {
            return;
        }
        try (FileOutputStream fos = new FileOutputStream(strFileName)) {
            b.compress(Bitmap.CompressFormat.PNG, 90, fos);
            fos.flush();
        } catch (IOException e) {
            e.printStackTrace();
        }
    }

    /**
     * 获取截屏的 PNG byte 数组
     */
    public static byte[] getActivityScreenBytes(Activity activity) {
        Bitmap bitmap = takeScreenShot(activity);
        if (bitmap == null) {
            return new byte[0];
        }
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        bitmap.compress(Bitmap.CompressFormat.PNG, 100, bos);
        bitmap.recycle();
        return bos.toByteArray();
    }

    public static void shoot(Activity a) {
        shoot(a, "/sdcard/YoupinSeckillSuccess.png");
    }

    public static void shoot(Activity a, String savePath) {
        Bitmap bitmap = takeScreenShot(a);
        if (bitmap != null) {
            savePic(bitmap, savePath);
            bitmap.recycle();
        }
    }
}
