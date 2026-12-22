#!/bin/bash
set -euo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
cd "$project"
python3 android/prepare_tools.py
if [ -x "$project/build/android/jdk/bin/java" ]; then export JAVA_HOME="$project/build/android/jdk"; fi
mkdir -p config/private/android
chmod 700 config/private/android
if [ ! -f config/private/android/debug.keystore ]; then
    keytool -genkeypair -keystore config/private/android/debug.keystore         -storepass android -keypass android -alias androiddebugkey         -dname 'CN=RK3576 Development,O=JKY,C=CN' -keyalg RSA -keysize 2048 -validity 3650
    chmod 600 config/private/android/debug.keystore
fi
printf 'sdk.dir=%s/build/android/toolchain/sdk\n' "$project" >android/local.properties
export GRADLE_USER_HOME="$project/build/android/gradle-home"
build/android/toolchain/gradle-7.6.4/bin/gradle -p android assembleDebug lintDebug --no-daemon "$@"
build/android/toolchain/sdk/build-tools/33.0.2/apksigner verify     build/android/app/outputs/apk/debug/app-debug.apk
mkdir -p releases/android
cp build/android/app/outputs/apk/debug/app-debug.apk releases/android/RK3576-Camera-debug.apk
sha256sum releases/android/RK3576-Camera-debug.apk >releases/android/SHA256SUMS
