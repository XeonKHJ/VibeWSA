#define LOG_TAG "android.hardware.camera.provider-V1-wsa-service"

#include "WsaCameraProvider.h"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <csignal>
#include <cstdlib>
#include <log/log.h>
#include <string>

int main() {
    ALOGI("WSA Camera2 AIDL provider starting...");
    signal(SIGPIPE, SIG_IGN);

    ABinderProcess_setThreadPoolMaxThreadCount(6);
    ABinderProcess_startThreadPool();

    auto provider = ::ndk::SharedRefBase::make<android::wsa::camera::WsaCameraProvider>();
    const std::string instance =
            std::string(android::wsa::camera::WsaCameraProvider::descriptor) + "/external/0";
    binder_status_t st = AServiceManager_addService(provider->asBinder().get(), instance.c_str());
    if (st != STATUS_OK) {
        ALOGE("Failed registering WSA camera provider %s status=%d", instance.c_str(), st);
        return EXIT_FAILURE;
    }

    ALOGI("WSA Camera2 AIDL provider registered as %s", instance.c_str());
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
