package com.app.logic;

import android.app.Activity;
import android.util.Log;

import com.app.context.ContextUtils;
import com.app.service.AbstractEntry;
import com.app.signal.IRecvListener;
import com.app.socket.JWebSocketClient;
import com.app.socket.WebSocketMessage;
import com.app.tools.ScreenShot;
import com.app.view.ViewInfo;
import com.app.view.ViewManager;
import com.google.gson.Gson;

import java.net.URI;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

public class LogicEntry extends AbstractEntry implements IRecvListener {
    private static final String DEFAULT_WS_URI = "ws://192.168.124.7:9873";
    private static final long UI_TASK_TIMEOUT_MS = 5000L;

    private static JWebSocketClient mJWebSocketClient;
    private ContextUtils mContextUtils;
    private ViewManager mViewManager;
    private final Gson mGson = new Gson();

    @Override
    public void activityOnCreate(Activity activity) {
        if (activity != null) {
            Log.i(TAG, "activityOnCreate: " + activity.getClass().getName());
        }
    }

    @Override
    public void entry() {
        Log.i(TAG, "entry: initializing SharkInject payload");
        mContextUtils = ContextUtils.getInstance(this.mClassLoader);
        mViewManager = ViewManager.getInstance(this.mClassLoader);

        String wsUrl = System.getProperty("shark.ws.url", DEFAULT_WS_URI);
        URI uri = URI.create(wsUrl);
        mJWebSocketClient = new JWebSocketClient(uri, this);
        try {
            mJWebSocketClient.connectBlocking();
        } catch (Exception e) {
            Log.e(TAG, "WebSocket connectBlocking error: ", e);
        }

        if (mJWebSocketClient.isOpen()) {
            Log.i(TAG, "WebSocket connected to " + wsUrl);
        } else {
            Log.w(TAG, "WebSocket connection failed to " + wsUrl);
        }
    }

    @Override
    public void recvMessage(String message) {
        if (message == null || message.isEmpty() || mJWebSocketClient == null || !mJWebSocketClient.isOpen()) {
            return;
        }

        WebSocketMessage webSocketMessage;
        try {
            webSocketMessage = mGson.fromJson(message, WebSocketMessage.class);
        } catch (Exception e) {
            Log.e(TAG, "Failed to parse WebSocketMessage: " + message, e);
            return;
        }

        if (webSocketMessage == null || webSocketMessage.getType() == null) {
            return;
        }

        if (WebSocketMessage.Type.GET_LAYOUT_IMG.equals(webSocketMessage.getType())) {
            // 在 UI 主线程安全地执行 DecorView 截图，避免后台线程访问 View 树引发崩溃
            List<byte[]> screenshots = mContextUtils.callOnUiThreadSync(() -> {
                List<byte[]> results = new ArrayList<>();
                for (Activity activity : mContextUtils.getRunningActivitys()) {
                    byte[] bytes = ScreenShot.getActivityScreenBytes(activity);
                    if (bytes != null && bytes.length > 0) {
                        results.add(bytes);
                    }
                }
                return results;
            }, UI_TASK_TIMEOUT_MS);

            if (screenshots != null) {
                for (byte[] screenBytes : screenshots) {
                    mJWebSocketClient.send(screenBytes);
                }
            }
            WebSocketMessage endMessage = WebSocketMessage.createMessage(WebSocketMessage.Type.GET_LAYOUT_IMG_END);
            mJWebSocketClient.send(endMessage);

        } else if (WebSocketMessage.Type.GET_LAYOUT.equals(webSocketMessage.getType())) {
            // 在 UI 主线程安全地遍历 Activity View 层级
            Map<String, ViewInfo> activitysLayout = mContextUtils.callOnUiThreadSync(
                    () -> mViewManager.getActivitysLayout(mContextUtils.getRunningActivitys()),
                    UI_TASK_TIMEOUT_MS);

            if (activitysLayout != null) {
                String activitysLayoutInfo = mGson.toJson(activitysLayout);
                WebSocketMessage layoutMessage = WebSocketMessage.createLayoutMessage("0", activitysLayoutInfo);
                mJWebSocketClient.send(layoutMessage);
            }
        }
    }
}
