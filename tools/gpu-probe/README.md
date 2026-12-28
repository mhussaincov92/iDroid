# iDroid GPU driver probe

This is a separate, disposable Android APK. It does not replace or modify the iDroid app,
does not download iOS firmware, and does not need root or Shizuku.

When its screen appears, it records the Android build and Vulkan device fingerprint. It
then repeats a small Vulkan graphics workload: create a graphics pipeline, acquire a
swapchain image, render a triangle, submit the command buffer, present the image, and
recreate the Android Vulkan surface and swapchain. The accessible screen displays the
result and offers a Run GPU diagnostic again button.

The report includes the Android SoC model, Vulkan device name, vendor/device IDs, driver
version, queue-family capabilities, frame/submission/presentation counts, and any failing
Vulkan call. It is also written to:
/sdcard/Android/data/dev.idroid.gpuprobe/files/reports/gpu-probe-report.txt

Logcat tag: iDroidGpuProbe. Success is marked RESULT PASS; an API failure is marked
RESULT FAIL. A process crash may prevent a final marker, so device-lab crash logs and
tombstones remain important.

## What this test can and cannot prove

A physical run uses the phone's real Android Vulkan loader and vendor driver. A Moto G54
5G (cancunf, Android 14/API 34) is a useful nearby PowerVR BXM-8-256 comparison device.
The exact Moto G55 remains the definitive device for its own driver build.

The GitHub Actions emulator run is only a software-Vulkan/control run. It checks packaging,
startup, and that the harness works; it does not emulate a MediaTek SoC or reproduce a
PowerVR vendor-driver fault. Giving an emulator MediaTek-looking build properties would
not load the phone's proprietary driver.

This first probe deliberately does not start iDroid's gpu-host, reims-vgpu, or metal2vulkan,
and it does not render an iOS guest. It therefore cannot by itself reproduce the libgpuhost.so
/ RGXKickTA crash reported in issue #2986. It isolates the Android system Vulkan driver and
collects its fingerprint before a driver-specific workaround is considered. A passing
result does not clear the iDroid GPU stack.

## Build locally

Install Android SDK Platform 35, Android Build-Tools, NDK 29.0.14206865, glslang-tools,
and zip, then run:

ANDROID_HOME=/path/to/android-sdk ANDROID_NDK=/path/to/android-sdk/ndk/29.0.14206865 bash scripts/build-gpu-probe.sh

Output: build/gpu-probe/idroid-gpu-probe.apk

The package is dev.idroid.gpuprobe, so it installs alongside the normal iDroid app.

## GitHub Actions

The GPU driver probe workflow builds the APK and runs it in an Android API 35 emulator
using SwiftShader. It uploads the APK and emulator report as an artifact.

A manual workflow run can optionally send the APK to Firebase Test Lab's physical Moto G54
(cancunf, API 34). To enable that path, add these repository Actions secrets:

- FIREBASE_TEST_PROJECT_ID: the Google/Firebase project ID.
- FIREBASE_TEST_SERVICE_ACCOUNT_JSON: service-account JSON with permission to run Firebase
  Test Lab Android Robo tests and write to the project's test-results bucket.

Then run the workflow manually and set Run on physical Moto G54 to true. This physical job
is never triggered by pull requests and is not enabled by default. Firebase Test Lab
requires a configured Google Cloud/Firebase project and may incur usage charges.

Google currently lists the physical Moto G54 in its device catalogue. Firebase Test Lab is
scheduled to shut down on 30 September 2027, so this is a near-term option rather than a
permanent device-lab dependency.
