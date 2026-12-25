#!/bin/sh
# Compiles the APK's Java against the Android platform and runs its plain-Java
# tests (tests/) on this computer's JDK, no device needed:
#   tools/player-kit/android/check-java.sh
# Needs javac and java (JDK 17) on PATH, or JAVA_HOME set, and ANDROID_HOME
# with platforms;android-35. The SDL activity and gradle's BuildConfig, which
# the APK gets from its build, are stood in for here.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
jar="${ANDROID_HOME:?set ANDROID_HOME to the Android SDK}/platforms/android-35/android.jar"
[ -f "$jar" ] || { echo "check-java: no $jar (sdkmanager 'platforms;android-35')" >&2; exit 2; }
bin=${JAVA_HOME:+$JAVA_HOME/bin/}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
mkdir -p "$scratch/stubs/org/libsdl/app" "$scratch/stubs/io/github/qilin1066/msr" "$scratch/out"
cat > "$scratch/stubs/org/libsdl/app/SDLActivity.java" <<'JAVA'
package org.libsdl.app;
public class SDLActivity extends android.app.Activity {
    public void loadLibraries() {}
    protected String getMainSharedObject() { return ""; }
    protected String[] getArguments() { return new String[0]; }
    protected static Thread mSDLThread;
    public static native void nativeSetenv(String name, String value);
    public static native void nativeSendQuit();
}
JAVA
printf 'package io.github.qilin1066.msr;\npublic final class BuildConfig { public static final boolean DEBUG = false; }\n' \
    > "$scratch/stubs/io/github/qilin1066/msr/BuildConfig.java"
# Every source (so the launcher's own compile errors show here too), with warnings as errors.
# (Compiled against Android 15's platform, Path.of passes and then isn't there on Android 13: File.toPath is.)
if grep -rn 'Path\.of(' "$here/app/src/main/java"; then echo "check-java: Path.of is Android 14's, and the app runs on 13" >&2; exit 1; fi
cd "$here"  # (names relative to it: the repository's own path may have a space)
# shellcheck disable=SC2046
"${bin}javac" -Xlint:all -Werror --release 17 -encoding UTF-8 -cp "$jar" -d "$scratch/out" \
    $(cd "$here" && find "$scratch/stubs" app/src/main/java tests -name '*.java')
classes="$scratch/out:$jar"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) classes="$(cygpath -m "$scratch/out");$(cygpath -m "$jar")" ;; esac  # Git Bash: a Windows java
"${bin}java" -cp "$classes" io.github.qilin1066.msr.LauncherTextTest
"${bin}java" -cp "$classes" io.github.qilin1066.msr.SaveArchiveTest
mkdir -p "$scratch/objects"
"${bin}java" -cp "$classes" io.github.qilin1066.msr.ObjectCacheTest "$(cd "$scratch/objects" && { pwd -W 2>/dev/null || pwd; })"
