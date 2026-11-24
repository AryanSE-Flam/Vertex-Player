#ifndef VERTEX_LOG_H
#define VERTEX_LOG_H

// Logging for the whole native layer. On Android this goes to logcat under the tag
// "VertexPlayer"; on the host test it goes to stderr so the same files build there.

#ifdef __ANDROID__
#include <android/log.h>
#define VERTEX_LOG_TAG "VertexPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, VERTEX_LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, VERTEX_LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, VERTEX_LOG_TAG, __VA_ARGS__)
#else
#include <stdio.h>
#define LOGI(...) (fprintf(stderr, "I: " __VA_ARGS__), fputc('\n', stderr))
#define LOGW(...) (fprintf(stderr, "W: " __VA_ARGS__), fputc('\n', stderr))
#define LOGE(...) (fprintf(stderr, "E: " __VA_ARGS__), fputc('\n', stderr))
#endif

#endif // VERTEX_LOG_H
