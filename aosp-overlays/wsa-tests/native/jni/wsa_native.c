#include <jni.h>

#if defined(__x86_64__)
#define WSA_NATIVE_ABI "x86_64"
#elif defined(__aarch64__)
#define WSA_NATIVE_ABI "arm64-v8a"
#else
#define WSA_NATIVE_ABI "unknown"
#endif

JNIEXPORT jstring JNICALL
Java_org_wsa_probe_nativeprobe_MainActivity_nativeProbe(JNIEnv *env, jclass type) {
    (void)type;
    return (*env)->NewStringUTF(env, "native-ok abi=" WSA_NATIVE_ABI);
}
