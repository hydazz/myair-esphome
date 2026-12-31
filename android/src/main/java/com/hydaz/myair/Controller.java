package com.hydaz.myair;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.hardware.usb.UsbAccessory;
import android.hardware.usb.UsbManager;
import android.net.ConnectivityManager;
import android.net.NetworkCapabilities;
import android.net.wifi.WifiInfo;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import java.io.IOException;

public final class Controller extends Service {
  private static final String TAG = "MyAir";
  private PowerManager.WakeLock wakeLock;
  private native boolean run(int fd);

  private float wifiSignal() {
    ConnectivityManager manager = getSystemService(ConnectivityManager.class);
    NetworkCapabilities network = manager.getNetworkCapabilities(manager.getActiveNetwork());
    if (network == null || !(network.getTransportInfo() instanceof WifiInfo)) return Float.NaN;
    int rssi = ((WifiInfo) network.getTransportInfo()).getRssi();
    return rssi > -127 ? rssi : Float.NaN;
  }

  @Override public IBinder onBind(Intent intent) { return null; }

  @Override public int onStartCommand(Intent intent, int flags, int startId) {
    if (wakeLock != null) return START_STICKY;
    UsbManager usb = getSystemService(UsbManager.class);
    UsbAccessory puck = Start.findPuck(usb);
    if (puck == null || !usb.hasPermission(puck)) {
      stopSelf();
      return START_NOT_STICKY;
    }

    getSystemService(NotificationManager.class).createNotificationChannel(
        new NotificationChannel(TAG, "Controller", NotificationManager.IMPORTANCE_LOW));
    startForeground(1, new Notification.Builder(this, TAG)
        .setSmallIcon(android.R.drawable.stat_notify_sync)
        .setContentTitle("MyAir ESPHome").setContentText("USB controller running").build());

    wakeLock = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "MyAir:controller");
    wakeLock.acquire();
    new Thread(() -> {
      try (ParcelFileDescriptor device = usb.openAccessory(puck)) {
        if (device == null) throw new IOException("Cannot open MyAir USB accessory");
        Os.setenv("ESPHOME_PREFDIR", getFilesDir().getAbsolutePath(), true);
        System.loadLibrary("esphome");
        if (!run(device.getFd())) throw new IOException("Cannot configure the MyAir puck");
      } catch (IOException | ErrnoException | SecurityException | IllegalArgumentException e) {
        Log.e(TAG, "USB controller failed", e);
      } finally {
        stopSelf();
      }
    }, TAG).start();
    return START_STICKY;
  }

  @Override public void onDestroy() {
    if (wakeLock != null) wakeLock.release();
    super.onDestroy();
    // ESPHome constructs its globals once. Give the next attachment a fresh service process.
    android.os.Process.killProcess(android.os.Process.myPid());
  }
}
