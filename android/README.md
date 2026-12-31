# myair-esphome for Android

The [ESPHome controller](../README.md) runs as a background service on the original tablet. Home Assistant provides the UI.

| Requirement | Details                                                                                                     |
| ----------- | ----------------------------------------------------------------------------------------------------------- |
| Tablet      | ARM64, Android 12 or later, factory FTDI USB puck                                                           |
| Build host  | [Mise](https://mise.jdx.dev/) on macOS (Apple silicon) or Linux (x86-64)                                    |
| Connection  | Full CB10 cable to the puck, [wireless ADB](https://developer.android.com/tools/adb#wireless) to the tablet |

## Build

Build the APK from this directory in a clone of the repository. [tablet.yaml](tablet.yaml) uses the local component by default. Its `source` can also be `github://hydazz/myair-esphome@main`.

Install the toolchain if you accept [Google's SDK terms](https://developer.android.com/studio/terms).

```sh
ANDROID_SDK_ACCEPT_LICENSES=1 mise install
cp example.yaml myair.yaml
```

Edit the [zones](../README.md#zones) in `myair.yaml`. Set [`api_key`](https://esphome.io/components/api/#configuration-variables) in `secrets.yaml`.

The [tablet example](example.yaml) sets `host.mac_address` for Home Assistant. Keep it unique per tablet and stable across updates.

| Signing key     | Before building                                                                                                                                          |
| --------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Local (default) | No setup. Gradle creates and reuses its [local debug keystore](https://developer.android.com/studio/publish/app-signing#debug-mode).                     |
| Your own        | Set `ANDROID_KEYSTORE_PATH` to the absolute keystore path and `ANDROID_KEYSTORE_PASSWORD` to the shared store and key password. Use the alias `release`. |

```sh
mise run build myair.yaml myair.apk
```

Both options produce a non-debuggable APK containing your configuration and API key.

## Install

If `adb` isn't on your `PATH`, `mise which adb` prints the path to the SDK's copy.

| Setup     | Factory apps                                                                              | USB prompt                                                 |
| --------- | ----------------------------------------------------------------------------------------- | ---------------------------------------------------------- |
| Permanent | Deactivate AA Service in device administrator settings before running the commands below. | Select **Always open** for automatic startup after reboot. |
| Trial     | Keep administrator permission. Replace `pm disable-user --user 0` with `am force-stop`.   | Leave **Always open** unchecked.                           |

Skip the 2 `pm` commands if the factory apps are absent.

```sh
adb install -r myair.apk
adb shell pm disable-user --user 0 com.air.advantage.myair5
adb shell pm disable-user --user 0 com.air.advantage.aaservice2
adb shell am start -n com.hydaz.myair/.Start
```

Grant USB access to **Vinculum Accessory Test**.

| Home Assistant     | ESPHome integration                                                                                                                                                                               |
| ------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| New controller     | Add the tablet's IP address, port `6054` and `api_key`.                                                                                                                                           |
| Replacing an ESP32 | Take it offline, keep the same ESPHome node name, then **Reconfigure** the existing entry and choose [**Migrate**](https://www.home-assistant.io/integrations/esphome/#name-conflict-resolution). |
| Verify             | **Connected** confirms communication with the CB10.                                                                                                                                               |

**Updates** require the same signing key. Rebuild and repeat `adb install -r myair.apk`. The service restarts if it still has USB permission.

## Restore MyPlace

```sh
adb shell pm disable-user --user 0 com.hydaz.myair
adb shell pm enable --user 0 com.air.advantage.aaservice2
adb shell pm enable --user 0 com.air.advantage.myair5
adb shell am start -n com.air.advantage.aaservice2/com.air.advantage.aaservice.ActivityUSBConnect
```

Grant AA Service USB access, restore its administrator permission if needed and open MyPlace. To return to ESPHome, enable `com.hydaz.myair` and repeat the install steps.
