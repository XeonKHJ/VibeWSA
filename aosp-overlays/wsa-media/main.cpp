#define LOG_TAG "android.hardware.media.c2-service-wsa"

#include <csignal>
#include <cstdlib>
#include <memory>
#include <string>

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <codec2/aidl/ComponentStore.h>
#include <minijail.h>

#include "WsaComponentStore.h"

static constexpr char kSeccompPolicyPath[] =
        "/vendor/etc/seccomp_policy/android.hardware.media.c2-wsa-seccomp.policy";

int main(int /*argc*/, char** /*argv*/) {
    LOG(INFO) << "android.hardware.media.c2-service-wsa starting...";
    signal(SIGPIPE, SIG_IGN);
    android::SetUpMinijail(kSeccompPolicyPath, "");

    ABinderProcess_setThreadPoolMaxThreadCount(8);
    ABinderProcess_startThreadPool();

    using namespace ::aidl::android::hardware::media::c2;
    std::shared_ptr<C2ComponentStore> nativeStore =
            std::make_shared<android::WsaComponentStore>();
    std::shared_ptr<IComponentStore> store =
            ::ndk::SharedRefBase::make<utils::ComponentStore>(nativeStore);

    const std::string serviceName =
            std::string(IComponentStore::descriptor) + "/default";
    binder_exception_t ex =
            AServiceManager_addService(store->asBinder().get(), serviceName.c_str());
    if (ex != EX_NONE) {
        LOG(ERROR) << "Cannot register WSA Codec2 service \"" << serviceName << "\"";
        return EXIT_FAILURE;
    }

    LOG(INFO) << "WSA Codec2 IComponentStore registered as \"" << serviceName << "\"";
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
