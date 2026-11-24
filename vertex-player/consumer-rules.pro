# The native library calls nothing back in Kotlin yet, but keep the JNI entry class intact
# so its native method names still match after an app shrinks its code.
-keep class com.flam.vertex.NativeBridge { *; }
