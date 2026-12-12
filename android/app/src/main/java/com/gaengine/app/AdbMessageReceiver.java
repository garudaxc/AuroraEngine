package com.gaengine.app;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.util.Base64;

import org.json.JSONException;
import org.json.JSONObject;

import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.RejectedExecutionException;

public final class AdbMessageReceiver extends BroadcastReceiver {

    public static final String ACTION_ADB_MESSAGE = "com.gaengine.app.ADB_MESSAGE";

    private static final int DEFAULT_TIMEOUT_MS = 5000;
    private static final int MIN_TIMEOUT_MS = 100;
    private static final int MAX_TIMEOUT_MS = 8000;
    private static final String[] CONVENIENCE_KEYS = {
            "path", "mode", "name", "value", "collapsed", "axis"
    };

    public interface MessageDispatcher {
        String dispatch(String command, String payload, int timeoutMs);
    }

    private final ExecutorService executor;
    private final MessageDispatcher dispatcher;

    public AdbMessageReceiver(ExecutorService executor, MessageDispatcher dispatcher) {
        this.executor = executor;
        this.dispatcher = dispatcher;
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null || !ACTION_ADB_MESSAGE.equals(intent.getAction())) {
            return;
        }

        final int timeoutMs = clampTimeout(intent.getIntExtra("timeout_ms", DEFAULT_TIMEOUT_MS));
        String command = firstNonEmptyExtra(intent, "cmd", "command", "type");
        String payload = "";

        final String payloadB64 = intent.getStringExtra("payload_b64");
        if (payloadB64 != null && !payloadB64.isEmpty()) {
            try {
                byte[] decoded = Base64.decode(payloadB64, Base64.DEFAULT);
                payload = new String(decoded, StandardCharsets.UTF_8);
            } catch (IllegalArgumentException e) {
                setResult(1, buildErrorJson("invalid_base64", "Failed to decode payload_b64: " + e.getMessage()), null);
                return;
            }
        } else {
            String explicitPayload = firstNonNullExtra(intent, "payload", "params", "data", "args");
            if (explicitPayload != null) {
                payload = explicitPayload;
            } else if (!command.isEmpty()) {
                payload = buildConvenienceJson(intent.getExtras());
            }
        }

        if (command.isEmpty()) {
            String consoleLine = intent.getStringExtra("console");
            if (consoleLine != null) {
                command = "console";
                payload = consoleLine;
            } else {
                String msg = firstNonNullExtra(intent, "msg", "message");
                if (msg != null) {
                    String trimmed = msg.trim();
                    if (trimmed.startsWith("{")) {
                        payload = trimmed;
                    } else {
                        command = "console";
                        payload = msg;
                    }
                }
            }
        }

        final String finalCommand = command;
        final String finalPayload = payload;
        final PendingResult pendingResult = goAsync();
        if (pendingResult == null) {
            return;
        }

        try {
            executor.execute(() -> {
                try {
                    String responseJson = dispatcher != null
                            ? dispatcher.dispatch(finalCommand, finalPayload, timeoutMs)
                            : null;
                    if (responseJson == null || responseJson.isEmpty()) {
                        responseJson = buildErrorJson(
                                "empty_response", "Native handler returned empty response.");
                    }
                    boolean ok = isReplyOk(responseJson);
                    pendingResult.setResult(ok ? 0 : 1, responseJson, null);
                } catch (Throwable t) {
                    String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                    pendingResult.setResult(1, buildErrorJson("java_exception", msg), null);
                } finally {
                    pendingResult.finish();
                }
            });
        } catch (RejectedExecutionException e) {
            try {
                pendingResult.setResult(1, buildErrorJson("app_stopping", "ADB message executor is shutting down."), null);
            } finally {
                pendingResult.finish();
            }
        }
    }

    private static int clampTimeout(int timeoutMs) {
        if (timeoutMs < MIN_TIMEOUT_MS) {
            return MIN_TIMEOUT_MS;
        }
        if (timeoutMs > MAX_TIMEOUT_MS) {
            return MAX_TIMEOUT_MS;
        }
        return timeoutMs;
    }

    private static String firstNonEmptyExtra(Intent intent, String... keys) {
        for (String key : keys) {
            String value = intent.getStringExtra(key);
            if (value != null) {
                String trimmed = value.trim();
                if (!trimmed.isEmpty()) {
                    return trimmed;
                }
            }
        }
        return "";
    }

    private static String firstNonNullExtra(Intent intent, String... keys) {
        for (String key : keys) {
            String value = intent.getStringExtra(key);
            if (value != null) {
                return value;
            }
        }
        return null;
    }

    @SuppressWarnings("deprecation")
    private static String buildConvenienceJson(Bundle extras) {
        if (extras == null || extras.isEmpty()) {
            return "";
        }
        JSONObject obj = new JSONObject();
        for (String key : CONVENIENCE_KEYS) {
            if (!extras.containsKey(key)) {
                continue;
            }
            Object val = extras.get(key);
            if (val != null) {
                try {
                    obj.put(key, val);
                } catch (JSONException ignored) {
                }
            }
        }
        return obj.length() > 0 ? obj.toString() : "";
    }

    private static boolean isReplyOk(String responseJson) {
        try {
            return new JSONObject(responseJson).optBoolean("ok", false);
        } catch (Exception e) {
            return false;
        }
    }

    private static String buildErrorJson(String code, String message) {
        try {
            JSONObject error = new JSONObject();
            error.put("code", code != null ? code : "error");
            error.put("message", message != null ? message : "");
            JSONObject root = new JSONObject();
            root.put("ok", false);
            root.put("error", error);
            return root.toString();
        } catch (JSONException e) {
            return "{\"ok\":false,\"error\":{\"code\":\"json_error\",\"message\":\"Failed to encode error.\"}}";
        }
    }
}
