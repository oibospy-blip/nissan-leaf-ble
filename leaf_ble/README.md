# LEAF BLE (Flutter)

Android charts over Nordic UART to ESP32-WROOM **LEAF**.

- Connect → NUS notify @ 1 Hz
- Shows SOC / SOH / Pack V / Pack A / RX / recent IDs
- Client-side history charts (~60 min @ 1 Hz)

## Build APK

```bat
set JAVA_HOME=C:\Program Files\Microsoft\jdk-17.0.21.102-hotspot
set ANDROID_HOME=%LOCALAPPDATA%\Android\Sdk
C:\Users\radek\flutter347\bin\flutter build apk --release
```

Output: `build\app\outputs\flutter-apk\app-release.apk`  
Shipped copy: `..\dist\LEAF-BLE-1.1.1.apk`

Race timers (APK stopwatch from SPD NUS): **0–100** and **80–120**. Arming sends `SPDFAST ON` (VCM-only ~200 ms + ~5 Hz NUS); cancel/finish sends `SPDFAST OFF`.
