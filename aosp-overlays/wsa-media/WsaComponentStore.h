#pragma once

#include <C2Component.h>
#include <C2ComponentFactory.h>
#include <C2Config.h>
#include <util/C2InterfaceHelper.h>

#include <map>
#include <memory>
#include <vector>

namespace android {

class WsaComponentStore : public C2ComponentStore {
public:
    WsaComponentStore();
    ~WsaComponentStore() override = default;

    C2String getName() const override;
    c2_status_t createComponent(
            C2String name,
            std::shared_ptr<C2Component>* const component) override;
    c2_status_t createInterface(
            C2String name,
            std::shared_ptr<C2ComponentInterface>* const interface) override;
    std::vector<std::shared_ptr<const C2Component::Traits>> listComponents() override;
    c2_status_t copyBuffer(
            std::shared_ptr<C2GraphicBuffer> src,
            std::shared_ptr<C2GraphicBuffer> dst) override;
    c2_status_t query_sm(
            const std::vector<C2Param*>& stackParams,
            const std::vector<C2Param::Index>& heapParamIndices,
            std::vector<std::unique_ptr<C2Param>>* const heapParams) const override;
    c2_status_t config_sm(
            const std::vector<C2Param*>& params,
            std::vector<std::unique_ptr<C2SettingResult>>* const failures) override;
    std::shared_ptr<C2ParamReflector> getParamReflector() const override;
    c2_status_t querySupportedParams_nb(
            std::vector<std::shared_ptr<C2ParamDescriptor>>* const params) const override;
    c2_status_t querySupportedValues_sm(
            std::vector<C2FieldSupportedValuesQuery>& fields) const override;

    void registerCodec(
            std::shared_ptr<const C2Component::Traits> traits,
            std::shared_ptr<C2ComponentFactory> factory);

private:
    class StoreInterface : public C2InterfaceHelper {
    public:
        explicit StoreInterface(const std::shared_ptr<C2ReflectorHelper>& helper);
    private:
        std::shared_ptr<C2StoreIonUsageInfo> mIonUsageInfo;
        std::shared_ptr<C2StoreDmaBufUsageInfo> mDmaBufUsageInfo;
    };

    void initCodecs();

    std::shared_ptr<C2ReflectorHelper> mReflector;
    StoreInterface mInterface;
    std::map<C2String, std::shared_ptr<C2ComponentFactory>> mFactories;
    std::vector<std::shared_ptr<const C2Component::Traits>> mTraits;
};

}  // namespace android
