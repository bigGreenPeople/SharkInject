package com.app.socket;

import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import com.app.signal.IRecvListener;
import com.google.gson.Gson;

import org.java_websocket.client.WebSocketClient;
import org.java_websocket.handshake.ServerHandshake;

import java.net.URI;

public class JWebSocketClient extends WebSocketClient {
    public static final String TAG = "SharkChilli";
    private static final long HEART_BEAT_RATE = 10 * 1000L;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final IRecvListener mIRecvListener;
    private final Gson mGson = new Gson();

    private final Runnable heartBeatRunnable = new Runnable() {
        @Override
        public void run() {
            if (isClosed()) {
                reconnectWs();
            }
            mHandler.postDelayed(this, HEART_BEAT_RATE);
        }
    };

    private void reconnectWs() {
        mHandler.removeCallbacks(heartBeatRunnable);
        new Thread(() -> {
            try {
                Log.i(TAG, "Reconnecting WebSocket...");
                reconnectBlocking();
            } catch (Exception e) {
                Log.e(TAG, "reconnectWs failed: ", e);
            }
        }, "SharkInject-WS-Reconnect").start();
    }

    public JWebSocketClient(URI serverUri, IRecvListener iRecvListener) {
        super(serverUri);
        this.mIRecvListener = iRecvListener;
    }

    public void send(WebSocketMessage webSocketMessage) {
        if (webSocketMessage == null || !isOpen()) {
            return;
        }
        String json = mGson.toJson(webSocketMessage);
        Log.i(TAG, "send: " + json);
        this.send(json);
    }

    @Override
    public void onOpen(ServerHandshake serverHandshake) {
        Log.i(TAG, "WebSocket onOpen()");
        mHandler.removeCallbacks(heartBeatRunnable);
        mHandler.postDelayed(heartBeatRunnable, HEART_BEAT_RATE);
    }

    @Override
    public void onMessage(String message) {
        Log.i(TAG, "WebSocket onMessage: " + message);
        if (mIRecvListener != null) {
            mIRecvListener.recvMessage(message);
        }
    }

    @Override
    public void onClose(int code, String reason, boolean remote) {
        Log.w(TAG, "WebSocket onClose(): code=" + code + ", reason=" + reason + ", remote=" + remote);
    }

    public void sendMessage(String message) {
        if (isOpen()) {
            this.send(message);
        }
    }

    public void closeConnect() {
        mHandler.removeCallbacks(heartBeatRunnable);
        if (this.isOpen()) {
            this.close();
        }
    }

    @Override
    public void onError(Exception ex) {
        Log.e(TAG, "WebSocket onError()", ex);
    }
}
