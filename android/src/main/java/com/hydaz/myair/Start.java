package com.hydaz.myair;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.hardware.usb.UsbAccessory;
import android.hardware.usb.UsbManager;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.widget.Toast;

public final class Start extends Activity {
  static UsbAccessory findPuck(UsbManager usb) {
    if (usb == null) return null;
    UsbAccessory[] accessories = usb.getAccessoryList();
    if (accessories != null) {
      for (UsbAccessory a : accessories) {
        if ("FTDI".equals(a.getManufacturer()) && "FTDIUARTDemo".equals(a.getModel())) return a;
      }
    }
    return null;
  }

  public static final class Restore extends BroadcastReceiver {
    @Override public void onReceive(Context context, Intent intent) {
      if (Intent.ACTION_MY_PACKAGE_REPLACED.equals(intent.getAction())) {
        // Replacing the APK stops the service without a new USB attachment.
        startIfGranted(context);
        return;
      }

      // At boot USB re-enumerates and the kiosk can obscure Start before onCreate.
      // Check the settled connection independently, without requesting permission.
      PendingResult pending = goAsync();
      new Handler(context.getMainLooper()).postDelayed(() -> {
        try {
          startIfGranted(context);
        } finally {
          pending.finish();
        }
      }, 5000);
    }

    private static void startIfGranted(Context context) {
      UsbManager usb = context.getSystemService(UsbManager.class);
      UsbAccessory puck = findPuck(usb);
      if (puck != null && usb.hasPermission(puck)) {
        Log.i("MyAir", "Restoring controller on authorised USB accessory");
        context.startForegroundService(new Intent(context, Controller.class));
      }
    }
  }

  @Override protected void onCreate(Bundle state) {
    super.onCreate(state);
    UsbManager usb = getSystemService(UsbManager.class);
    UsbAccessory puck = findPuck(usb);
    if (puck == null) {
      Toast.makeText(this, "Connect the MyAir USB accessory", Toast.LENGTH_LONG).show();
    } else if (usb.hasPermission(puck)) {
      startForegroundService(new Intent(this, Controller.class));
    } else {
      // Android 14 can block reopening the activity from the USB dialog.
      // Controller checks the grant again because denial also sends the callback.
      usb.requestPermission(puck, PendingIntent.getForegroundService(this, 0,
          new Intent(this, Controller.class), PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_ONE_SHOT));
    }
    finish();
  }
}
