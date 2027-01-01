#define LOG_TAG "WsaC2VideoDecoder"

#include "WsaC2VideoDecoder.h"
#include "WsaComponentStore.h"
#include "WsaVideoProtocol.h"

#include <C2Debug.h>
#include <C2PlatformSupport.h>
#include <Codec2BufferUtils.h>
#include <Codec2CommonUtils.h>
#include <SimpleC2Interface.h>
#include <libyuv.h>
#include <log/log.h>
#include <media/stagefright/foundation/MediaDefs.h>

#include <errno.h>
#include <linux/vm_sockets.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace android {

namespace {

constexpr uint32_t kDefaultOutputDelay = 4;
constexpr uint32_t kMaxOutputDelay = 16;
constexpr size_t kMinInputBufferSize = 2 * 1024 * 1024;
constexpr uint64_t kVsockBufSize = 2ULL * 1024ULL * 1024ULL;

void fillEmptyWork(const std::unique_ptr<C2Work>& work) {
    uint32_t flags = 0;
    if (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) {
        flags |= C2FrameData::FLAG_END_OF_STREAM;
    }
    work->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(flags);
    work->worklets.front()->output.buffers.clear();
    work->worklets.front()->output.ordinal = work->input.ordinal;
    work->workletsProcessed = 1u;
    work->result = C2_OK;
}

bool copyTightNv12ToGraphicView(
        const uint8_t* srcNv12,
        uint32_t width,
        uint32_t height,
        C2GraphicView& view) {
    const C2PlanarLayout layout = view.layout();
    uint8_t* const* data = view.data();
    const uint8_t* srcY = srcNv12;
    const uint8_t* srcUV = srcNv12 + static_cast<size_t>(width) * height;

    if (layout.type != C2PlanarLayout::TYPE_YUV || layout.numPlanes < 3) {
        ALOGE("Unexpected C2GraphicView layout type=%u planes=%u",
              layout.type, layout.numPlanes);
        return false;
    }

    uint8_t* dstY = data[C2PlanarLayout::PLANE_Y];
    uint8_t* dstU = data[C2PlanarLayout::PLANE_U];
    uint8_t* dstV = data[C2PlanarLayout::PLANE_V];
    const int32_t yRowInc = layout.planes[C2PlanarLayout::PLANE_Y].rowInc;
    const int32_t uRowInc = layout.planes[C2PlanarLayout::PLANE_U].rowInc;
    const int32_t vRowInc = layout.planes[C2PlanarLayout::PLANE_V].rowInc;
    const int32_t uColInc = layout.planes[C2PlanarLayout::PLANE_U].colInc;
    const int32_t vColInc = layout.planes[C2PlanarLayout::PLANE_V].colInc;

    if (!dstY || !dstU || !dstV || yRowInc < static_cast<int32_t>(width)) {
        return false;
    }

    // Copy Y plane
    for (uint32_t r = 0; r < height; ++r) {
        std::memcpy(dstY + static_cast<size_t>(r) * yRowInc,
                    srcY + static_cast<size_t>(r) * width,
                    width);
    }

    const uint32_t chW = width / 2;
    const uint32_t chH = height / 2;

    // Fast path: destination is NV12 (U followed immediately by V, stride 2)
    if (uColInc == 2 && vColInc == 2 && dstV == dstU + 1 && uRowInc == vRowInc) {
        for (uint32_t r = 0; r < chH; ++r) {
            std::memcpy(dstU + static_cast<size_t>(r) * uRowInc,
                        srcUV + static_cast<size_t>(r) * width,
                        width);
        }
        return true;
    }

    // Fast path: destination is NV21 (V followed immediately by U, stride 2)
    if (uColInc == 2 && vColInc == 2 && dstU == dstV + 1 && uRowInc == vRowInc) {
        for (uint32_t r = 0; r < chH; ++r) {
            const uint8_t* sRow = srcUV + static_cast<size_t>(r) * width;
            uint8_t* dRow = dstV + static_cast<size_t>(r) * vRowInc;
            for (uint32_t c = 0; c < chW; ++c) {
                dRow[c * 2] = sRow[c * 2 + 1];
                dRow[c * 2 + 1] = sRow[c * 2];
            }
        }
        return true;
    }

    // Planar I420 / YV12 path (SIMD-accelerated via libyuv when colInc == 1)
    if (uColInc == 1 && vColInc == 1) {
        libyuv::SplitUVPlane(
                srcUV, static_cast<int>(width),
                dstU, uRowInc,
                dstV, vRowInc,
                static_cast<int>(chW), static_cast<int>(chH));
        return true;
    }
    for (uint32_t r = 0; r < chH; ++r) {
        const uint8_t* sRow = srcUV + static_cast<size_t>(r) * width;
        uint8_t* duRow = dstU + static_cast<size_t>(r) * uRowInc;
        uint8_t* dvRow = dstV + static_cast<size_t>(r) * vRowInc;
        for (uint32_t c = 0; c < chW; ++c) {
            duRow[c * uColInc] = sRow[c * 2];
            dvRow[c * vColInc] = sRow[c * 2 + 1];
        }
    }
    return true;
}

}  // namespace

class WsaC2VideoDecoder::IntfImpl : public SimpleInterface<void>::BaseParams {
public:
    IntfImpl(const WsaVideoDecoderSpec& spec, const std::shared_ptr<C2ReflectorHelper>& helper)
        : SimpleInterface<void>::BaseParams(
                  helper,
                  spec.componentName,
                  C2Component::KIND_DECODER,
                  C2Component::DOMAIN_VIDEO,
                  spec.mediaType) {
        noPrivateBuffers();
        noInputReferences();
        noOutputReferences();
        noInputLatency();
        noTimeStretch();

        addParameter(
                DefineParam(mActualOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
                        .withDefault(new C2PortActualDelayTuning::output(kDefaultOutputDelay))
                        .withFields({C2F(mActualOutputDelay, value).inRange(0, kMaxOutputDelay)})
                        .withSetter(Setter<decltype(*mActualOutputDelay)>::StrictValueWithNoDeps)
                        .build());

        addParameter(
                DefineParam(mAttrib, C2_PARAMKEY_COMPONENT_ATTRIBUTES)
                        .withConstValue(new C2ComponentAttributesSetting(
                                C2Component::ATTRIB_IS_TEMPORAL))
                        .build());

        addParameter(
                DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
                        .withDefault(new C2StreamPictureSizeInfo::output(0u, 1280, 720))
                        .withFields({
                                C2F(mSize, width).inRange(16, 4096, 2),
                                C2F(mSize, height).inRange(16, 2160, 2),
                        })
                        .withSetter(SizeSetter)
                        .build());

        addParameter(
                DefineParam(mMaxSize, C2_PARAMKEY_MAX_PICTURE_SIZE)
                        .withDefault(new C2StreamMaxPictureSizeTuning::output(0u, 3840, 2160))
                        .withFields({
                                C2F(mSize, width).inRange(16, 4096, 2),
                                C2F(mSize, height).inRange(16, 2160, 2),
                        })
                        .withSetter(MaxPictureSizeSetter, mSize)
                        .build());

        addParameter(
                DefineParam(mMaxInputSize, C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE)
                        .withDefault(new C2StreamMaxBufferSizeInfo::input(0u, kMinInputBufferSize))
                        .withFields({C2F(mMaxInputSize, value).any()})
                        .calculatedAs(MaxInputSizeSetter, mMaxSize)
                        .build());

        std::shared_ptr<C2StreamColorInfo::output> defaultColorInfo =
                C2StreamColorInfo::output::AllocShared(
                        {C2ChromaOffsetStruct::ITU_YUV_420_0()},
                        0u,
                        8u /* bitDepth */,
                        C2Color::YUV_420);
        helper->addStructDescriptors<C2ChromaOffsetStruct>();

        addParameter(
                DefineParam(mColorInfo, C2_PARAMKEY_CODED_COLOR_INFO)
                        .withConstValue(defaultColorInfo)
                        .build());

        addParameter(
                DefineParam(mDefaultColorAspects, C2_PARAMKEY_DEFAULT_COLOR_ASPECTS)
                        .withDefault(new C2StreamColorAspectsTuning::output(
                                0u,
                                C2Color::RANGE_UNSPECIFIED,
                                C2Color::PRIMARIES_UNSPECIFIED,
                                C2Color::TRANSFER_UNSPECIFIED,
                                C2Color::MATRIX_UNSPECIFIED))
                        .withFields({
                                C2F(mDefaultColorAspects, range)
                                        .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                C2F(mDefaultColorAspects, primaries)
                                        .inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                                C2F(mDefaultColorAspects, transfer)
                                        .inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                                C2F(mDefaultColorAspects, matrix)
                                        .inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                        })
                        .withSetter(DefaultColorAspectsSetter)
                        .build());

        addParameter(
                DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
                        .withDefault(new C2StreamColorAspectsInfo::input(
                                0u,
                                C2Color::RANGE_UNSPECIFIED,
                                C2Color::PRIMARIES_UNSPECIFIED,
                                C2Color::TRANSFER_UNSPECIFIED,
                                C2Color::MATRIX_UNSPECIFIED))
                        .withFields({
                                C2F(mCodedColorAspects, range)
                                        .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                C2F(mCodedColorAspects, primaries)
                                        .inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                                C2F(mCodedColorAspects, transfer)
                                        .inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                                C2F(mCodedColorAspects, matrix)
                                        .inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                        })
                        .withSetter(CodedColorAspectsSetter)
                        .build());

        addParameter(
                DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
                        .withDefault(new C2StreamColorAspectsInfo::output(
                                0u,
                                C2Color::RANGE_UNSPECIFIED,
                                C2Color::PRIMARIES_UNSPECIFIED,
                                C2Color::TRANSFER_UNSPECIFIED,
                                C2Color::MATRIX_UNSPECIFIED))
                        .withFields({
                                C2F(mColorAspects, range)
                                        .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                C2F(mColorAspects, primaries)
                                        .inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                                C2F(mColorAspects, transfer)
                                        .inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                                C2F(mColorAspects, matrix)
                                        .inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                        })
                        .withSetter(ColorAspectsSetter, mDefaultColorAspects, mCodedColorAspects)
                        .build());

        addParameter(
                DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
                        .withDefault(new C2StreamPixelFormatInfo::output(
                                0u, HAL_PIXEL_FORMAT_YCBCR_420_888))
                        .withFields({C2F(mPixelFormat, value).any()})
                        .withSetter(Setter<decltype(*mPixelFormat)>::StrictValueWithNoDeps)
                        .build());

        if (spec.codecId == wsa::media::kCodecH264) {
            addParameter(
                    DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                            .withDefault(new C2StreamProfileLevelInfo::input(
                                    0u, C2Config::PROFILE_AVC_HIGH, C2Config::LEVEL_AVC_5_2))
                            .withFields({
                                    C2F(mProfileLevel, profile).oneOf({
                                            C2Config::PROFILE_AVC_BASELINE,
                                            C2Config::PROFILE_AVC_CONSTRAINED_BASELINE,
                                            C2Config::PROFILE_AVC_MAIN,
                                            C2Config::PROFILE_AVC_HIGH,
                                            C2Config::PROFILE_AVC_CONSTRAINED_HIGH,
                                    }),
                                    C2F(mProfileLevel, level).oneOf({
                                            C2Config::LEVEL_AVC_1, C2Config::LEVEL_AVC_1B,
                                            C2Config::LEVEL_AVC_1_1, C2Config::LEVEL_AVC_1_2,
                                            C2Config::LEVEL_AVC_1_3, C2Config::LEVEL_AVC_2,
                                            C2Config::LEVEL_AVC_2_1, C2Config::LEVEL_AVC_2_2,
                                            C2Config::LEVEL_AVC_3, C2Config::LEVEL_AVC_3_1,
                                            C2Config::LEVEL_AVC_3_2, C2Config::LEVEL_AVC_4,
                                            C2Config::LEVEL_AVC_4_1, C2Config::LEVEL_AVC_4_2,
                                            C2Config::LEVEL_AVC_5, C2Config::LEVEL_AVC_5_1,
                                            C2Config::LEVEL_AVC_5_2,
                                    }),
                            })
                            .withSetter(ProfileLevelSetter, mSize)
                            .build());
        } else if (spec.codecId == wsa::media::kCodecHevc) {
            addParameter(
                    DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                            .withDefault(new C2StreamProfileLevelInfo::input(
                                    0u, C2Config::PROFILE_HEVC_MAIN, C2Config::LEVEL_HEVC_MAIN_5_1))
                            .withFields({
                                    C2F(mProfileLevel, profile).oneOf({
                                            C2Config::PROFILE_HEVC_MAIN,
                                            C2Config::PROFILE_HEVC_MAIN_STILL,
                                            C2Config::PROFILE_HEVC_MAIN_10,
                                    }),
                                    C2F(mProfileLevel, level).oneOf({
                                            C2Config::LEVEL_HEVC_MAIN_1,
                                            C2Config::LEVEL_HEVC_MAIN_2,
                                            C2Config::LEVEL_HEVC_MAIN_2_1,
                                            C2Config::LEVEL_HEVC_MAIN_3,
                                            C2Config::LEVEL_HEVC_MAIN_3_1,
                                            C2Config::LEVEL_HEVC_MAIN_4,
                                            C2Config::LEVEL_HEVC_MAIN_4_1,
                                            C2Config::LEVEL_HEVC_MAIN_5,
                                            C2Config::LEVEL_HEVC_MAIN_5_1,
                                            C2Config::LEVEL_HEVC_MAIN_5_2,
                                    }),
                            })
                            .withSetter(ProfileLevelSetter, mSize)
                            .build());
        } else if (spec.codecId == wsa::media::kCodecVp9) {
            addParameter(
                    DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                            .withDefault(new C2StreamProfileLevelInfo::input(
                                    0u, C2Config::PROFILE_VP9_0, C2Config::LEVEL_VP9_5))
                            .withFields({
                                    C2F(mProfileLevel, profile).oneOf({
                                            C2Config::PROFILE_VP9_0,
                                            C2Config::PROFILE_VP9_2,
                                    }),
                                    C2F(mProfileLevel, level).oneOf({
                                            C2Config::LEVEL_VP9_1, C2Config::LEVEL_VP9_1_1,
                                            C2Config::LEVEL_VP9_2, C2Config::LEVEL_VP9_2_1,
                                            C2Config::LEVEL_VP9_3, C2Config::LEVEL_VP9_3_1,
                                            C2Config::LEVEL_VP9_4, C2Config::LEVEL_VP9_4_1,
                                            C2Config::LEVEL_VP9_5, C2Config::LEVEL_VP9_5_1,
                                    }),
                            })
                            .withSetter(ProfileLevelSetter, mSize)
                            .build());
        } else {
            addParameter(
                    DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                            .withDefault(new C2StreamProfileLevelInfo::input(
                                    0u, C2Config::PROFILE_AV1_0, C2Config::LEVEL_AV1_5_1))
                            .withFields({
                                    C2F(mProfileLevel, profile).oneOf({
                                            C2Config::PROFILE_AV1_0,
                                    }),
                                    C2F(mProfileLevel, level).oneOf({
                                            C2Config::LEVEL_AV1_2, C2Config::LEVEL_AV1_2_1,
                                            C2Config::LEVEL_AV1_3, C2Config::LEVEL_AV1_3_1,
                                            C2Config::LEVEL_AV1_4, C2Config::LEVEL_AV1_4_1,
                                            C2Config::LEVEL_AV1_5, C2Config::LEVEL_AV1_5_1,
                                    }),
                            })
                            .withSetter(ProfileLevelSetter, mSize)
                            .build());
        }
    }

    static C2R SizeSetter(bool /*mayBlock*/, const C2P<C2StreamPictureSizeInfo::output>& oldMe,
                          C2P<C2StreamPictureSizeInfo::output>& me) {
        if (!me.F(me.v.width).supportsAtAll(me.v.width)) {
            me.set().width = oldMe.v.width;
        }
        if (!me.F(me.v.height).supportsAtAll(me.v.height)) {
            me.set().height = oldMe.v.height;
        }
        return C2R::Ok();
    }

    static C2R MaxPictureSizeSetter(bool /*mayBlock*/,
                                    C2P<C2StreamMaxPictureSizeTuning::output>& me,
                                    const C2P<C2StreamPictureSizeInfo::output>& size) {
        me.set().width = std::min(std::max(me.v.width, size.v.width), 4096u);
        me.set().height = std::min(std::max(me.v.height, size.v.height), 2160u);
        return C2R::Ok();
    }

    static C2R MaxInputSizeSetter(bool /*mayBlock*/,
                                  C2P<C2StreamMaxBufferSizeInfo::input>& me,
                                  const C2P<C2StreamMaxPictureSizeTuning::output>& maxSize) {
        me.set().value = std::max<uint32_t>(
                ((maxSize.v.width + 63) / 64) * ((maxSize.v.height + 63) / 64) * 3072u,
                kMinInputBufferSize);
        return C2R::Ok();
    }

    static C2R ProfileLevelSetter(bool /*mayBlock*/,
                                  C2P<C2StreamProfileLevelInfo::input>& /*me*/,
                                  const C2P<C2StreamPictureSizeInfo::output>& /*size*/) {
        return C2R::Ok();
    }

    static C2R DefaultColorAspectsSetter(bool /*mayBlock*/,
                                         C2P<C2StreamColorAspectsTuning::output>& me) {
        if (me.v.range > C2Color::RANGE_OTHER) me.set().range = C2Color::RANGE_OTHER;
        if (me.v.primaries > C2Color::PRIMARIES_OTHER) me.set().primaries = C2Color::PRIMARIES_OTHER;
        if (me.v.transfer > C2Color::TRANSFER_OTHER) me.set().transfer = C2Color::TRANSFER_OTHER;
        if (me.v.matrix > C2Color::MATRIX_OTHER) me.set().matrix = C2Color::MATRIX_OTHER;
        return C2R::Ok();
    }

    static C2R CodedColorAspectsSetter(bool /*mayBlock*/,
                                       C2P<C2StreamColorAspectsInfo::input>& me) {
        if (me.v.range > C2Color::RANGE_OTHER) me.set().range = C2Color::RANGE_OTHER;
        if (me.v.primaries > C2Color::PRIMARIES_OTHER) me.set().primaries = C2Color::PRIMARIES_OTHER;
        if (me.v.transfer > C2Color::TRANSFER_OTHER) me.set().transfer = C2Color::TRANSFER_OTHER;
        if (me.v.matrix > C2Color::MATRIX_OTHER) me.set().matrix = C2Color::MATRIX_OTHER;
        return C2R::Ok();
    }

    static C2R ColorAspectsSetter(bool /*mayBlock*/,
                                  C2P<C2StreamColorAspectsInfo::output>& me,
                                  const C2P<C2StreamColorAspectsTuning::output>& def,
                                  const C2P<C2StreamColorAspectsInfo::input>& coded) {
        me.set().range = coded.v.range == RANGE_UNSPECIFIED ? def.v.range : coded.v.range;
        me.set().primaries =
                coded.v.primaries == PRIMARIES_UNSPECIFIED ? def.v.primaries : coded.v.primaries;
        me.set().transfer =
                coded.v.transfer == TRANSFER_UNSPECIFIED ? def.v.transfer : coded.v.transfer;
        me.set().matrix = coded.v.matrix == MATRIX_UNSPECIFIED ? def.v.matrix : coded.v.matrix;
        return C2R::Ok();
    }

    std::shared_ptr<C2StreamColorAspectsInfo::output> getColorAspects_l() { return mColorAspects; }
    uint32_t width_l() const { return mSize->width; }
    uint32_t height_l() const { return mSize->height; }

private:
    std::shared_ptr<C2StreamProfileLevelInfo::input> mProfileLevel;
    std::shared_ptr<C2StreamPictureSizeInfo::output> mSize;
    std::shared_ptr<C2StreamMaxPictureSizeTuning::output> mMaxSize;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::input> mMaxInputSize;
    std::shared_ptr<C2StreamColorInfo::output> mColorInfo;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mCodedColorAspects;
    std::shared_ptr<C2StreamColorAspectsTuning::output> mDefaultColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mColorAspects;
    std::shared_ptr<C2StreamPixelFormatInfo::output> mPixelFormat;
};

WsaC2VideoDecoder::WsaC2VideoDecoder(
        const WsaVideoDecoderSpec& spec,
        c2_node_id_t id,
        const std::shared_ptr<IntfImpl>& intfImpl)
    : SimpleC2Component(std::make_shared<SimpleInterface<IntfImpl>>(spec.componentName, id, intfImpl)),
      mSpec(spec),
      mIntf(intfImpl) {}

WsaC2VideoDecoder::~WsaC2VideoDecoder() {
    onRelease();
}

void WsaC2VideoDecoder::closeSocketLocked() {
    if (mSockFd >= 0) {
        wsa::media::WsaVideoMsgHeader bye{};
        bye.magic = wsa::media::kVideoMagic;
        bye.cmd = wsa::media::kVideoCmdClose;
        (void)writeExact(&bye, sizeof(bye));
        ::close(mSockFd);
        mSockFd = -1;
    }
    mTimestampByTag.clear();
}

bool WsaC2VideoDecoder::readExact(void* dst, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::recv(mSockFd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool WsaC2VideoDecoder::writeExact(const void* src, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(mSockFd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool WsaC2VideoDecoder::ensureConnectedLocked() {
    if (mSockFd >= 0) {
        return true;
    }
    int fd = ::socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("%s: socket(AF_VSOCK) failed errno=%d", mSpec.componentName, errno);
        return false;
    }
    uint64_t bufSz = kVsockBufSize;
    ::setsockopt(fd, AF_VSOCK, SO_VM_SOCKETS_BUFFER_SIZE, &bufSz, sizeof(bufSz));
    struct timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_vm addr{};
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = VMADDR_CID_HOST;
    addr.svm_port = wsa::media::kVideoDecodeVsockPort;
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ALOGE("%s: connect(AF_VSOCK port=%u) failed errno=%d",
              mSpec.componentName, wsa::media::kVideoDecodeVsockPort, errno);
        ::close(fd);
        return false;
    }
    mSockFd = fd;

    {
        IntfImpl::Lock lock = mIntf->lock();
        mWidth = mIntf->width_l();
        mHeight = mIntf->height_l();
    }

    wsa::media::WsaVideoMsgHeader req{};
    req.magic = wsa::media::kVideoMagic;
    req.cmd = wsa::media::kVideoCmdOpen;
    req.width = mWidth;
    req.height = mHeight;
    req.aux = mSpec.codecId;
    if (!writeExact(&req, sizeof(req))) {
        closeSocketLocked();
        return false;
    }

    wsa::media::WsaVideoMsgHeader resp{};
    if (!readExact(&resp, sizeof(resp)) || resp.magic != wsa::media::kVideoMagic ||
        resp.payloadLen > 64u * 1024u) {
        closeSocketLocked();
        return false;
    }
    std::string body(resp.payloadLen, '\0');
    if (resp.payloadLen > 0 && !readExact(body.data(), resp.payloadLen)) {
        closeSocketLocked();
        return false;
    }
    if (resp.cmd != wsa::media::kVideoRespOpenOk) {
        ALOGE("%s: host D3D11VA OPEN failed: %s", mSpec.componentName, body.c_str());
        closeSocketLocked();
        return false;
    }
    mHwAccelerated = (resp.flags & wsa::media::kVideoFlagHwAccel) != 0;
    ALOGI("%s: connected to host D3D11VA decoder (hw=%d info=%s)",
          mSpec.componentName, mHwAccelerated ? 1 : 0, body.c_str());
    return true;
}

c2_status_t WsaC2VideoDecoder::onInit() {
    mSignalledError = false;
    if (!ensureConnectedLocked()) {
        return C2_CORRUPTED;
    }
    return C2_OK;
}

c2_status_t WsaC2VideoDecoder::onStop() {
    mTimestampByTag.clear();
    if (mSockFd >= 0) {
        wsa::media::WsaVideoMsgHeader req{};
        req.magic = wsa::media::kVideoMagic;
        req.cmd = wsa::media::kVideoCmdFlush;
        if (writeExact(&req, sizeof(req))) {
            wsa::media::WsaVideoMsgHeader resp{};
            (void)readExact(&resp, sizeof(resp));
        }
    }
    return C2_OK;
}

void WsaC2VideoDecoder::onReset() {
    (void)onStop();
}

void WsaC2VideoDecoder::onRelease() {
    closeSocketLocked();
}

c2_status_t WsaC2VideoDecoder::onFlush_sm() {
    return onStop();
}

void WsaC2VideoDecoder::deliverDecodedFrame(
        uint32_t width,
        uint32_t height,
        uint64_t frameTag,
        const uint8_t* nv12Data,
        size_t nv12Bytes,
        const std::unique_ptr<C2Work>& currentWork,
        const std::shared_ptr<C2BlockPool>& pool,
        bool& filledCurrentWork) {
    if (width < 16 || height < 16 || width > 4096 || height > 2160) {
        return;
    }
    const size_t expectedBytes = static_cast<size_t>(width) * height * 3u / 2u;
    if (nv12Bytes < expectedBytes) {
        return;
    }

    if (width != mWidth || height != mHeight) {
        mWidth = width;
        mHeight = height;
        C2StreamPictureSizeInfo::output sizeInfo(0u, width, height);
        std::vector<std::unique_ptr<C2SettingResult>> failures;
        (void)mIntf->config({&sizeInfo}, C2_MAY_BLOCK, &failures);
    }

    std::shared_ptr<C2GraphicBlock> block;
    const C2MemoryUsage usage = {C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE};
    c2_status_t err = pool->fetchGraphicBlock(
            width, height, HAL_PIXEL_FORMAT_YCBCR_420_888, usage, &block);
    if (err != C2_OK || !block) {
        ALOGE("%s: fetchGraphicBlock(%ux%u) failed err=%d",
              mSpec.componentName, width, height, err);
        return;
    }

    C2GraphicView wView = block->map().get();
    if (wView.error() != C2_OK) {
        ALOGE("%s: graphic block map failed err=%d", mSpec.componentName, wView.error());
        return;
    }
    if (!copyTightNv12ToGraphicView(nv12Data, width, height, wView)) {
        ALOGE("%s: failed copying NV12 into C2GraphicView", mSpec.componentName);
        return;
    }

    std::shared_ptr<C2Buffer> buffer = createGraphicBuffer(std::move(block), C2Rect(width, height));
    {
        IntfImpl::Lock lock = mIntf->lock();
        buffer->setInfo(mIntf->getColorAspects_l());
    }

    uint64_t outTs = 0;
    auto tsIt = mTimestampByTag.find(frameTag);
    if (tsIt != mTimestampByTag.end()) {
        outTs = tsIt->second;
        mTimestampByTag.erase(tsIt);
    }

    auto fillFn = [buffer, outTs, width, height](const std::unique_ptr<C2Work>& w) {
        w->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(0);
        w->worklets.front()->output.buffers.clear();
        w->worklets.front()->output.buffers.push_back(buffer);
        w->worklets.front()->output.ordinal = w->input.ordinal;
        if (outTs != 0) {
            w->worklets.front()->output.ordinal.timestamp = outTs;
        }
        w->worklets.front()->output.configUpdate.push_back(
                C2Param::Copy(C2StreamPictureSizeInfo::output(0u, width, height)));
        w->workletsProcessed = 1u;
        w->result = C2_OK;
    };

    if (currentWork && !filledCurrentWork &&
        c2_cntr64_t(frameTag) == currentWork->input.ordinal.frameIndex) {
        const bool isEosWork = (currentWork->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
        if (isEosWork) {
            C2WorkOrdinalStruct ord = currentWork->input.ordinal;
            if (outTs != 0) ord.timestamp = outTs;
            cloneAndSend(
                    frameTag,
                    currentWork,
                    [buffer, ord, width, height](const std::unique_ptr<C2Work>& w) {
                        w->worklets.front()->output.flags = C2FrameData::FLAG_INCOMPLETE;
                        w->worklets.front()->output.buffers.clear();
                        w->worklets.front()->output.buffers.push_back(buffer);
                        w->worklets.front()->output.ordinal = ord;
                        w->worklets.front()->output.configUpdate.push_back(
                                C2Param::Copy(C2StreamPictureSizeInfo::output(0u, width, height)));
                        w->workletsProcessed = 1u;
                        w->result = C2_OK;
                    });
        } else {
            fillFn(currentWork);
            filledCurrentWork = true;
        }
    } else {
        finish(frameTag, fillFn);
    }
}

void WsaC2VideoDecoder::process(
        const std::unique_ptr<C2Work>& work,
        const std::shared_ptr<C2BlockPool>& pool) {
    work->result = C2_OK;
    work->workletsProcessed = 0u;
    work->worklets.front()->output.configUpdate.clear();
    work->worklets.front()->output.flags = work->input.flags;

    if (mSignalledError) {
        work->result = C2_BAD_VALUE;
        work->workletsProcessed = 1u;
        return;
    }

    if (!ensureConnectedLocked()) {
        mSignalledError = true;
        work->result = C2_CORRUPTED;
        work->workletsProcessed = 1u;
        return;
    }

    const bool isCsd = (work->input.flags & C2FrameData::FLAG_CODEC_CONFIG) != 0;
    const bool isEos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
    const uint64_t frameTag = work->input.ordinal.frameIndex.peekull();
    const uint64_t ptsUs = work->input.ordinal.timestamp.peekull();

    const uint8_t* inData = nullptr;
    size_t inLen = 0;
    std::shared_ptr<C2ReadView> readView;
    if (!work->input.buffers.empty() && work->input.buffers[0]) {
        const auto& linBlocks = work->input.buffers[0]->data().linearBlocks();
        if (!linBlocks.empty()) {
            readView = std::make_shared<C2ReadView>(linBlocks[0].map().get());
            if (readView->error() == C2_OK) {
                inData = readView->data();
                inLen = readView->capacity();
            }
        }
    }

    if (inLen == 0 && !isEos) {
        fillEmptyWork(work);
        return;
    }

    if (!isCsd && inLen > 0) {
        mTimestampByTag[frameTag] = ptsUs;
    }

    wsa::media::WsaVideoMsgHeader req{};
    req.magic = wsa::media::kVideoMagic;
    req.cmd = wsa::media::kVideoCmdDecode;
    req.flags = (isCsd ? wsa::media::kVideoFlagCsd : 0) |
                (isEos ? wsa::media::kVideoFlagEos : 0);
    req.width = mWidth;
    req.height = mHeight;
    req.timestampUs = frameTag;
    req.payloadLen = static_cast<uint32_t>(inLen);

    if (!writeExact(&req, sizeof(req)) || (inLen > 0 && !writeExact(inData, inLen))) {
        ALOGE("%s: write to host D3D11VA bridge failed", mSpec.componentName);
        closeSocketLocked();
        mSignalledError = true;
        work->result = C2_CORRUPTED;
        work->workletsProcessed = 1u;
        return;
    }

    bool filledCurrentWork = false;
    while (true) {
        wsa::media::WsaVideoMsgHeader resp{};
        if (!readExact(&resp, sizeof(resp)) || resp.magic != wsa::media::kVideoMagic ||
            resp.payloadLen > wsa::media::kMaxFrameBytes) {
            ALOGE("%s: read from host D3D11VA bridge failed", mSpec.componentName);
            closeSocketLocked();
            mSignalledError = true;
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1u;
            return;
        }
        if (resp.payloadLen > 0) {
            mFrameScratch.resize(resp.payloadLen);
            if (!readExact(mFrameScratch.data(), resp.payloadLen)) {
                closeSocketLocked();
                mSignalledError = true;
                work->result = C2_CORRUPTED;
                work->workletsProcessed = 1u;
                return;
            }
        }
        if (resp.cmd == wsa::media::kVideoRespFrame) {
            deliverDecodedFrame(
                    resp.width,
                    resp.height,
                    resp.timestampUs,
                    mFrameScratch.data(),
                    resp.payloadLen,
                    work,
                    pool,
                    filledCurrentWork);
        } else if (resp.cmd == wsa::media::kVideoRespDone) {
            break;
        } else {
            std::string errMsg(
                    reinterpret_cast<const char*>(mFrameScratch.data()), resp.payloadLen);
            ALOGE("%s: host D3D11VA decode error: %s", mSpec.componentName, errMsg.c_str());
            mSignalledError = true;
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1u;
            return;
        }
    }

    if (isCsd && !filledCurrentWork && !isEos) {
        fillEmptyWork(work);
    } else if (isEos && !filledCurrentWork) {
        fillEmptyWork(work);
    }
}

c2_status_t WsaC2VideoDecoder::drain(
        uint32_t drainMode,
        const std::shared_ptr<C2BlockPool>& pool) {
    if (drainMode == NO_DRAIN) {
        return C2_OK;
    }
    if (mSockFd < 0) {
        return C2_OK;
    }
    wsa::media::WsaVideoMsgHeader req{};
    req.magic = wsa::media::kVideoMagic;
    req.cmd = wsa::media::kVideoCmdDrain;
    if (!writeExact(&req, sizeof(req))) {
        return C2_CORRUPTED;
    }
    std::unique_ptr<C2Work> noWork;
    bool dummyFilled = false;
    while (true) {
        wsa::media::WsaVideoMsgHeader resp{};
        if (!readExact(&resp, sizeof(resp)) || resp.magic != wsa::media::kVideoMagic ||
            resp.payloadLen > wsa::media::kMaxFrameBytes) {
            return C2_CORRUPTED;
        }
        if (resp.payloadLen > 0) {
            mFrameScratch.resize(resp.payloadLen);
            if (!readExact(mFrameScratch.data(), resp.payloadLen)) {
                return C2_CORRUPTED;
            }
        }
        if (resp.cmd == wsa::media::kVideoRespFrame) {
            deliverDecodedFrame(
                    resp.width,
                    resp.height,
                    resp.timestampUs,
                    mFrameScratch.data(),
                    resp.payloadLen,
                    noWork,
                    pool,
                    dummyFilled);
        } else if (resp.cmd == wsa::media::kVideoRespDone) {
            break;
        } else {
            return C2_CORRUPTED;
        }
    }
    return C2_OK;
}

namespace {

class WsaVideoDecoderFactory : public C2ComponentFactory {
public:
    WsaVideoDecoderFactory(
            WsaVideoDecoderSpec spec,
            const std::shared_ptr<C2ReflectorHelper>& reflector)
        : mSpec(spec), mReflector(reflector) {}

    c2_status_t createComponent(
            c2_node_id_t id,
            std::shared_ptr<C2Component>* const component,
            ComponentDeleter deleter) override {
        auto intf = std::make_shared<WsaC2VideoDecoder::IntfImpl>(mSpec, mReflector);
        *component = std::shared_ptr<C2Component>(
                new WsaC2VideoDecoder(mSpec, id, intf), deleter);
        return C2_OK;
    }

    c2_status_t createInterface(
            c2_node_id_t id,
            std::shared_ptr<C2ComponentInterface>* const interface,
            InterfaceDeleter deleter) override {
        auto intf = std::make_shared<WsaC2VideoDecoder::IntfImpl>(mSpec, mReflector);
        *interface = std::shared_ptr<C2ComponentInterface>(
                new SimpleInterface<WsaC2VideoDecoder::IntfImpl>(
                        mSpec.componentName, id, intf),
                deleter);
        return C2_OK;
    }

private:
    WsaVideoDecoderSpec mSpec;
    std::shared_ptr<C2ReflectorHelper> mReflector;
};

}  // namespace

void RegisterWsaVideoDecoders(
        WsaComponentStore* store,
        const std::shared_ptr<C2ReflectorHelper>& reflector) {
    static const WsaVideoDecoderSpec kSpecs[] = {
            {"c2.wsa.avc.decoder", MEDIA_MIMETYPE_VIDEO_AVC, wsa::media::kCodecH264},
            {"c2.wsa.hevc.decoder", MEDIA_MIMETYPE_VIDEO_HEVC, wsa::media::kCodecHevc},
            {"c2.wsa.vp9.decoder", MEDIA_MIMETYPE_VIDEO_VP9, wsa::media::kCodecVp9},
            {"c2.wsa.av1.decoder", MEDIA_MIMETYPE_VIDEO_AV1, wsa::media::kCodecAv1},
    };
    for (const auto& spec : kSpecs) {
        auto traits = std::make_shared<C2Component::Traits>();
        traits->name = spec.componentName;
        traits->domain = C2Component::DOMAIN_VIDEO;
        traits->kind = C2Component::KIND_DECODER;
        traits->mediaType = spec.mediaType;
        traits->owner = "default";
        traits->rank = 0x10;
        auto factory = std::make_shared<WsaVideoDecoderFactory>(spec, reflector);
        store->registerCodec(traits, factory);
    }
}

}  // namespace android
