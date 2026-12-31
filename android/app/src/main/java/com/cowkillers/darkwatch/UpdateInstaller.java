package com.cowkillers.darkwatch;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;

import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;

// Downloads a release's APK and hands it to the system installer, from inside the launcher: no browser, no file
// left in Downloads. The APK streams straight into a PackageInstaller session; Android then asks the player to
// confirm, and installs it over this one (same signature, so settings and saves stay).
final class UpdateInstaller {
    static final String ACTION_STATUS = "com.cowkillers.darkwatch.UPDATE_STATUS";
    private static final String TAG = "DarkwatchUpdate";
    private static final int TIMEOUT_MS = 15000;

    interface Listener {
        void onProgress(int percent);           // -1 when the size is unknown
        void onFailed(String why);              // download or session failed; main thread
        void onHandedOver();                    // the system installer has it now; main thread
    }

    private UpdateInstaller() {}

    // Android 8+: installing needs the player's "install unknown apps" consent for this app
    static boolean allowed(Activity a) {
        return a.getPackageManager().canRequestPackageInstalls();
    }

    static void askPermission(Activity a) {
        a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:" + a.getPackageName())));
    }

    static void start(Activity activity, String url, Listener listener) {
        Handler main = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            PackageInstaller installer = activity.getPackageManager().getPackageInstaller();
            int id = -1;
            try {
                HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(TIMEOUT_MS);
                c.setReadTimeout(TIMEOUT_MS);
                c.setInstanceFollowRedirects(true);  // GitHub answers with a redirect to its file host
                c.setRequestProperty("User-Agent", "Darkwatch-Android");
                if (c.getResponseCode() != 200) throw new Exception("HTTP " + c.getResponseCode());
                long size = c.getContentLengthLong();
                PackageInstaller.SessionParams params =
                        new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
                params.setAppPackageName(activity.getPackageName());
                if (size > 0) params.setSize(size);
                id = installer.createSession(params);
                try (PackageInstaller.Session session = installer.openSession(id)) {
                    long done = 0;
                    try (InputStream in = c.getInputStream();
                         OutputStream out = session.openWrite("update.apk", 0, size > 0 ? size : -1)) {
                        byte[] buf = new byte[1 << 16];
                        int shown = -2;
                        for (int n; (n = in.read(buf)) > 0;) {
                            out.write(buf, 0, n);
                            done += n;
                            int pct = size > 0 ? (int) (done * 100 / size) : -1;
                            if (pct != shown) {
                                shown = pct;
                                main.post(() -> listener.onProgress(pct));
                            }
                        }
                        session.fsync(out);
                    }
                    if (size > 0 && done != size) throw new Exception("download cut short");
                    Intent status = new Intent(activity, LauncherActivity.class).setAction(ACTION_STATUS);
                    PendingIntent pi = PendingIntent.getActivity(activity, id, status,
                            PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);
                    session.commit(pi.getIntentSender());
                } finally {
                    c.disconnect();
                }
                main.post(listener::onHandedOver);
            } catch (Exception e) {
                Log.w(TAG, "update install failed: " + e);
                if (id >= 0) {
                    try { installer.abandonSession(id); } catch (Exception ignored) {}
                }
                String why = String.valueOf(e.getMessage());
                main.post(() -> listener.onFailed(why));
            }
        }, "UpdateInstall").start();
    }

    // The session's answers come back to the launcher (singleTask) as new intents. Returns a message to show, or
    // null when there is nothing to say (the confirmation screen was opened, or the intent is not ours).
    static String onStatus(Activity a, Intent intent) {
        if (intent == null || !ACTION_STATUS.equals(intent.getAction())) return null;
        int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
            if (confirm != null) {
                a.startActivity(confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                return null;
            }
        }
        if (status == PackageInstaller.STATUS_SUCCESS) return null;  // the app restarts on its own update
        if (status == PackageInstaller.STATUS_FAILURE_ABORTED) return a.getString(R.string.update_aborted);
        if (status == PackageInstaller.STATUS_FAILURE_CONFLICT || status == PackageInstaller.STATUS_FAILURE_INCOMPATIBLE)
            return a.getString(R.string.update_conflict);
        String msg = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
        return a.getString(R.string.update_failed, msg != null ? msg : String.valueOf(status));
    }
}
