# GPU-P 图形技术方案（方案 A）

> **状态：设计稿，尚未实施，也未验收。** 本文定义 E1（GPU-P 硬件渲染）和 E3（GPU 原始帧直传显示）的实现方案。E2（共享 Surface 零拷贝）仍按 [验收手册](verification.md#e2当前共享-surface-限制) 保持阻塞。
>
> 第 6 节的 P0 可行性实验必须全部通过，才能开始 P1 及之后的产品代码。

## 1. 目标与决策

**目标：**

1. Android 应用和 SurfaceFlinger 通过 GPU-P，使用 Intel 原生 Vulkan 驱动在宿主 GPU 上渲染。
2. Windows 窗口直接显示 GPU 渲染结果，主链路不再经过 H.264 编解码。
3. **每个窗口的显示帧率等于该窗口所在显示器当前的刷新率。** 例如 60、120 或 144 Hz；窗口移动到另一台显示器，或用户修改刷新率后，帧率随之改变。

| 任务 | 内容 | 与现有定义的关系 |
|---|---|---|
| E1 | 实现 DXG Gralloc、Fence 适配和合成器切换，使 HWUI、ANGLE/GLES、Vulkan 应用和 SurfaceFlinger 都通过 Nexus 渲染 | 沿用现有 E1 定义；显示链路可以暂时继续使用 C3 的 H.264，作为对照 |
| E3（新增） | 来宾 GPU 合成后的画面，以原始像素块的形式经 `0x5754` 发送；宿主上传到 D3D11 纹理后，按显示器刷新率呈现 | E2 明确禁止复制像素，所以单独立项；依赖 E1，可在 E2 解除阻塞前执行 |
| E2 | Windows 直接导入来宾 GPU 资源，实现零拷贝 | 保持不变，仍为阻塞状态 |

### 选择依据

2026-12-29 的方案选择以性能为首要目标：

| 方案 | 结论 |
|---|---|
| **A：Nexus + 自研 DXG Gralloc** | **采用。** 这是唯一不需要转换图形 API、直接由原生驱动渲染的路线。显示阶段的复制开销有上限，并且有明确的优化方向。 |
| B：移植 SurfaceDual（Mesa d3d12/Dozen + glibc 版 D3D12 运行时） | **不采用。** GLES/Vulkan 需要再转换成 D3D12，还要把 glibc 闭源库强行加载进 Android。它“用 D3D12 共享资源作为缓冲区”的分配思路，保留为 P0 失败时的备选后端。 |
| C：DSA 式 gfxstream over Hyper-V socket | **不作为首选。** 每个绘图调用都要序列化并跨虚拟机传输；Gen 2 VM 没有 HCS 共享内存，重负载时性能最差。如果 P0 判定 A 不可行，再转入该路线。 |

参考项目：[SurfaceDual](https://github.com/SrLeCuack/SurfaceDual)（MIT，ARM64/Snapdragon 的 Hyper-V GPU-P Android 17）和 [DSA](https://github.com/thisisthepy/desktop-subsystem-for-android)（Apache-2.0，基于 Hyper-V socket 的 gfxstream）。两者都没有在本机构建或运行。

## 2. 已证实的事实

| 编号 | 事实 | 证据 |
|---|---|---|
| F1 | 宿主分配的 GPU 分区、`hv_pci`、`dxgkrnl` 和 `/dev/dxg`（`gpu_device`）都已经能工作；Android 可以完成启动 | [E1 交接记录](status.md#e1--2026-12-28--未验证ahardwarebuffergralloc-abi-阻塞)，`C:\ProgramData\WsaHyperV\E1\serial.log` |
| F2 | `vulkan.nexus.so` 只依赖 `libdl`、`libm`、`liblog`、`libdxg`、`libsync`、`libnativewindow` 和 `libc`。它通过 `AHardwareBuffer_getNativeHandle` 直接读取原始句柄，**不导入** `AHardwareBuffer_describe`，也不使用任何 Gralloc/Mapper 库 | `llvm-readelf -d`、`--dyn-syms` |
| F3 | Nexus 导入了 `D3DKMTCreateAllocation2`、`ShareObjects`、`OpenResourceFromNtHandle`、`QueryResourceInfoFromNtHandle`、`Lock2`、`CreateSyncFile`、`SignalSynchronizationObjectFromSyncFile` 和 `SignalSynchronizationObjectFromCpu`；支持 `VK_KHR_external_memory_fd`、`VK_KHR_external_semaphore_fd`、`VK_KHR_external_fence_fd`、`VK_ANDROID_external_memory_android_hardware_buffer` 和 `VK_ANDROID_native_buffer`，**但不支持** `VK_EXT_external_memory_dma_buf` | 同上，以及 `strings` |
| F4 | dxgkrnl 的 `dxgkio_query_resource_info_nt` 要求 fd 的 `f_op == &dxg_resource_fops`，所以普通 DMA-BUF 会被拒绝。`dxg_resource_fops` 只实现 `.release`，不能 `mmap`；CPU 必须通过 `D3DKMTLock2` 访问 | WSL `ioctl.c:89-91`、`5425-5451` |
| F5 | libdxg 只提供 `CreateSyncFile`、`WaitSyncFile` 和 `OpenSyncObjectFromSyncFile`。内核接口 0x45、0x46、0x47 只接受由 dxg 创建的 Fence 和共享同步对象。Nexus 需要的 `D3DKMTSignalSynchronizationObjectFromSyncFile` 目前只是一个返回 `0xC00000BB` 的占位实现 | `d3dkmthk.h:5355-5386`、`dxgsyncfile.c:43-45,193-228`、[兼容实现](../tools/wsa-libdxg-android-compat.cpp) |
| F6 | AOSP 17 的 `IAllocator` 提供 `allocate2`、`isSupported`、`getIMapperLibrarySuffix` 和 multiview 接口；Mapper 使用 stable-C `AIMapper` v5/v6；`VK_ANDROID_native_buffer` 规范版本为 11 | `hardware/interfaces/graphics/{allocator,mapper}`、`vk_android_native_buffer.h` |
| F7 | `drm_hwcomposer` 会把缓冲区以 DMA-BUF 形式导入 VKMS，因此不能使用 dxg 资源；默认最大虚拟显示器数为 0。ranchu HWC3 有 `NoOpFrameComposer` 和 no-op display finder，但后者固定为 `720x1280@30Hz` | `DrmHwc.cpp:357`、`goldfish/hals/hwc3/{Device,DisplayFinder}.cpp` |
| F8 | SurfaceFlinger 的 `DisplayDevice::adjustRefreshRate` 按 `pacesetter / floor(pacesetter / requested)` 计算虚拟显示器的帧率，即主显示器刷新率除以整数倍数。例如，主显示器 144 Hz、请求 60 Hz 时，实际为 72 Hz。`cp4a` 发布配置没有设置 `vd_aware_scheduler`，只有 `trunk_staging` 启用；本基线中的实际行为由 P0.8 实测确认。`VirtualDisplay` 只能在创建时指定刷新率，之后只提供 `resize` 和 `setSurface` | `DisplayDevice.cpp:514-533`、`build/release/aconfig`、`VirtualDisplay.java` |
| F9 | `DisplayManager.setGlobalUserPreferredDisplayMode` 需要 `MODIFY_USER_PREFERRED_DISPLAY_MODE` 权限，该权限为 `signature` 级别；平台签名的 WsaBridge 可以使用 | `DisplayManager.java:1900`、`AndroidManifest.xml:7693` |
| F10 | 现有 `0x5754` 画面流的 `VideoFrame` 不能超过 1 MiB。一帧 720×1280 RGBA 是 3,686,400 字节，所以原始帧必须拆块发送 | [宿主桥协议](protocol.md) |
| F11 | 验收机的 Arc 140V 是集成显卡，和 CPU 共用系统内存；显示器为 3840×2160，当前 60 Hz，最高 120 Hz | `Win32_VideoController` |

## 3. 必须遵守的约束

- 只在 `WSA_GPU_P=1` 的构建版本中启用本方案。D1 的 `user` 发行版继续使用当前路线，直到 E1 和 E3 都通过。
- AOSP 的改动只能来自 `aosp-overlays/` 或 `tools/apply-aosp-runtime-patches.sh`，并且 `verify-aosp-tree.sh` 必须通过。
- 优先通过现有平台接口解决问题；只有现有接口无法满足需求时，才修改 Framework，并记录原因和影响。
- 不关闭 SELinux，也不使用 permissive 域。
- 修改协议时，在同一个提交中修改来宾代理、宿主库和 [宿主桥协议](protocol.md)，并重新运行 C1。
- Intel 二进制文件在构建时从本机宿主驱动中提取，并按 SHA-256 锁定版本；不能提交到仓库。

## 4. 总体架构

```text
来宾（Android，WSA_GPU_P=1）
  App ──HWUI(skiavk) / ANGLE / Vulkan──► vulkan.nexus.so ─► libdxg ─► /dev/dxg ─VMBus─► 宿主 GPU
   │ dequeue / queue GraphicBuffer（fd[0] = dxg 资源 fd，由 DXG Gralloc 分配）
   ▼
  SurfaceFlinger（RenderEngine skiavkthreaded，同样使用 Nexus）
   ├─ 主显示器 0：ranchu HWC3 no-op，不扫描输出；刷新率决定 SurfaceFlinger 的合成节奏
   └─ 每个窗口一个虚拟显示器：在 GPU 上合成到 AImageReader 缓冲
      （线性布局、CPU 可读的 dxg 资源）
            │ acquire fence（dxg sync_file）
            ▼
  WsaBridge 原生采集：Lock2 映射 → 64×64 块哈希 → 只保留变化块
            │ AF_VSOCK 0x5754，RawTiles，每条 ≤ 1 MiB
════════════╪══════════════ VM 边界 ══════════════════════════════
宿主（Windows）▼
  wsa-c2-window RawFramePipeline：接收到 CPU 镜像
     → 收到 FRAME_END 后，对变化区域执行 UpdateSubresource
     → 在显示器 vblank 上 Present（等待对象上限 1 帧）
     → SwapChainPanel / HWND
  显示器刷新率与 vblank 时间 ──控制通道──► 来宾：主显示器模式、虚拟显示器刷新率、vsync 锁相
```

## 5. 组件设计

### 5.1 DXG Gralloc

新增代码放在 `aosp-overlays/wsa-graphics/`，由 `stage-aosp-overlays.sh` 复制到 AOSP 源码树，并由 `verify-aosp-tree.sh` 校验。

| 模块 | 安装位置 | 职责 |
|---|---|---|
| `android.hardware.graphics.allocator-service.wsa_dxg` | `vendor/bin/hw` | 实现 `IAllocator` AIDL；在服务进程中通过 Nexus 创建可导出的显存 |
| `mapper.wsa_dxg` | `vendor/lib64/hw`，`same_process_hal_file` | 实现 `AIMapper` stable-C：导入/释放缓冲区、读取元数据，以及 CPU `lock`/`unlock` |
| `libwsa_dxg_common` | 静态库 | 提供句柄布局、格式表、usage 规则和 D3DKMT 设备单例 |
| `wsa_dxg_probe` | `vendor/bin`，只放入 `userdebug` 或测试包 | 执行 P0 实验，并作为 E1 回归测试 |

#### Allocator 接口

- 实现 AOSP 17 已冻结的最高版本。
- `allocate2` 一次分配的多个缓冲区必须使用相同 stride。
- `isSupported` 与实际分配规则保持一致。
- `getIMapperLibrarySuffix()` 返回 `"wsa_dxg"`。
- multiview 返回不支持。
- 受保护内容、`reservedSize > 0` 先返回 `UNSUPPORTED`，并记录请求方，以便判断是否需要支持。

#### 分配后端优先级

1. **通过 Nexus 导出 Vulkan 显存（首选）**
   - Allocator 进程用 Nexus 创建 `VkInstance` 和 `VkDevice`。
   - 用 `VkExternalMemoryImageCreateInfo(OPAQUE_FD)`、dedicated 分配和 `VkExportMemoryAllocateInfo` 创建并分配图像。
   - 通过 `vkGetMemoryFdKHR` 导出 fd。
   - 资源附带的私有信息由 Intel 驱动自己写入，所以最有可能被 Nexus 的导入路径接受。Nexus 导入了 `D3DKMTShareObjects`，这支持“导出的 fd 应当是 dxg 资源 fd”的判断，但仍需 P0.2 验证。
2. **D3D12 共享资源（备选）**
   - 参考 SurfaceDual：调用 `CreateCommittedResource(D3D12_HEAP_FLAG_SHARED)` 和 `CreateSharedHandle`。
   - 需要在 Allocator 和 Mapper 中加载 glibc 版 D3D12 运行时，以及 Intel 的 `libigd12um64xe2.so`。
   - 只有 P0.4 证明 Nexus 只接受 D3D 运行时格式的私有数据时才启用。
3. **直接调用 `D3DKMTCreateAllocation2`（不采用）**
   - 需要构造未公开的 Intel 内核驱动私有数据，风险过高。

#### 缓冲类型

| 类型 | 使用条件 | 实现方式 |
|---|---|---|
| `GPU_OPTIMAL` | usage 只包含 GPU 用途：纹理、渲染目标或 composer | VkImage 使用 OPTIMAL tiling，DEVICE_LOCAL 内存 |
| `GPU_LINEAR_CPU` | 同时包含 GPU 和 CPU 读写用途，例如画面采集或软件编码器输入 | VkImage 使用 LINEAR tiling，HOST_VISIBLE 内存；优先 HOST_CACHED。可通过 `Lock2` 访问 |
| `CPU_ONLY` | 没有 GPU 用途，例如 BLOB 或软件编解码器中间缓冲 | 使用 `/dev/dma_heap/system` 分配 DMA-BUF，通过 `mmap` 访问 |
| `YUV` | `YCbCr_420_888`、YV12、NV21 等 | 如果 P0.7 证明 Nexus 能采样 YUV AHB，则使用 LINEAR dxg 资源；否则 CPU 写入 DMA-BUF，在 `unlock` 时用 libyuv 转成 `GPU_LINEAR_CPU` RGBA，参考 SurfaceDual 的 `T_YUV_GPU` |

首批支持的格式为：

- `RGBA_8888`、`RGBX_8888`、`BGRA_8888`
- `RGB_565`、`RGBA_FP16`、`RGBA_1010102`
- `BLOB`
- `YCbCr_420_888`、`YV12`

`IMPLEMENTATION_DEFINED` 按 usage 解析：视频编码器或相机用途解析为 YUV，其他情况解析为 RGBA。格式表同时维护 VkFormat、DRM fourcc 和每像素字节数。

#### 句柄布局（暂定）

最终布局由 P0.1 和 P0.4 决定：

```text
numFds = 1 或 2
fd[0]  dxg 资源 fd（D3DKMT NT handle）；CPU_ONLY 类型时为 DMA-BUF
fd[1]  只在 YUV 回退方案中使用：CPU 写入的 DMA-BUF
ints   magic 'WDXG'、version、width、height、layerCount、requestedFormat、resolvedFormat、
       usage(lo,hi)、stride(px)、allocationSize(lo,hi)、bufferId(lo,hi)、type、vkFormat、
       每个平面的 offset/stride（最多 3 个）、name（32 字节）
```

- 失败日志表明，Nexus 查询的是 Minigbm 句柄中的第一个 fd，因此先把 dxg 资源 fd 放在 `fd[0]`。
- 如果 P0.1 发现 Nexus 依赖特定的整数字段，例如微软 WSA Gralloc 的布局，则完全按 Nexus 的要求实现。
- `bufferId` 由 Allocator 生成，格式为 `pid << 32 | counter`。
- dataspace、blend、crop 和 HDR 等可变元数据先只在当前进程内保存，与 SurfaceDual 相同。SurfaceFlinger 会从图层状态中获取这些信息；只有当某个客户端确实需要跨进程共享时，才增加共享元数据区。

#### Mapper

- **`importBuffer`**
  - 校验 magic、version 和各项尺寸。
  - 复制 fd，并登记缓冲区。
- **`lock`**
  1. 对 acquire fence 执行 `poll`，等待它完成。
  2. 对于 `GPU_LINEAR_CPU`：每个进程按需创建一次 D3DKMT adapter/device；通过 `OpenResourceFromNtHandle(fd[0])` 打开资源，并按缓冲区缓存结果；然后调用 `Lock2`。
  3. 对于 `CPU_ONLY`：使用 `mmap` 和 `DMA_BUF_IOCTL_SYNC`。
  4. 对于 `GPU_OPTIMAL`，CPU lock 返回 `BAD_BUFFER`。需要 CPU 访问的缓冲区必须在分配时就选择 LINEAR 类型。
- **`unlock`**
  - 调用 `Unlock2`，或完成 DMA-BUF 同步。
  - 返回 release fence `-1`。
  - YUV 回退方案在这里执行转换。
- **元数据**
  - 实现 `StandardMetadataType` 中所有必需项：`BUFFER_ID`、`NAME`、`WIDTH`、`HEIGHT`、`LAYER_COUNT`、`PIXEL_FORMAT_REQUESTED`/`FOURCC`/`MODIFIER`、`USAGE`、`ALLOCATION_SIZE`、`PROTECTED_CONTENT`、`COMPRESSION`、`INTERLACED`、`CHROMA_SITING`、`PLANE_LAYOUTS`、`CROP`、`DATASPACE`、`BLEND_MODE` 和 `STRIDE`。
  - OPTIMAL tiling 的 modifier 按 VTS 要求取值。
- **P0.5 失败时的回退**
  - Mapper 通过 Vulkan 导入 `OPAQUE_FD`，再调用 `vkMapMemory`。
  - 代价是需要 CPU lock 的进程都要加载 Nexus。

#### SELinux

- `hal_graphics_allocator_default` 增加对 `gpu_device` 的 ioctl 和读写权限。
- Mapper 继续使用现有的 `same_process_hal_file` 标签。
- `mediaswcodec` 等需要 CPU lock 的域，根据实测 AVC 逐项授权 `gpu_device`。
- 不使用 permissive。

### 5.2 Fence 与同步

1. **生产者导出 Fence**
   - Nexus 通过 `D3DKMTCreateSyncFile` 导出 GPU 完成事件，得到由 dxg 创建的 sync_file。
   - 消费者可以对它执行 `poll`，也可以把它导入 Vulkan。
2. **补全 `D3DKMTSignalSynchronizationObjectFromSyncFile`**
   - 实现位于 [兼容实现](../tools/wsa-libdxg-android-compat.cpp)，参数结构以 P0.1 的反汇编结果为准。
   - 函数复制 fd 后立即返回成功。
   - 后台等待线程池用 epoll 等待 sync_file；fd 完成后调用 `D3DKMTSignalSynchronizationObjectFromCpu(hDevice, hSyncObject, FenceValue)`。
   - fd 为 `-1` 时，立即发出信号。
   - 等待超过 1 秒时记录日志。
   - 这个实现同时适用于 dxg 创建的 Fence 和其他来源的 Fence。
3. **可选的快速路径**
   - 只有 E1 通过，并且实测证明 CPU 中转等待会造成明显延迟时，才对 dxg 创建的 Fence 使用 0x47，在 GPU 侧等待。
4. **其他组件的 Fence**
   - no-op 合成器返回的 present/release fence 都是 `-1`。
   - 画面采集端在 CPU 读完后才释放缓冲区，release fence 同样为 `-1`。

### 5.3 合成器与 SurfaceFlinger

- **GPU-P 构建配置**
  - `androidboot.vendor.apex.com.android.hardware.graphics.composer=com.android.hardware.graphics.composer.ranchu`
  - `androidboot.hardware.hwcomposer.mode=noop`
  - `androidboot.hardware.hwcomposer.display_finder_mode=noop`
  - `androidboot.hardware.gralloc=wsa_dxg`
  - 从 GPU-P 构建中移除 drm_hwcomposer 和 Minigbm 的 allocator/mapper。
- **修改 ranchu HWC3 的 no-op 显示器**
  - 只通过 `apply-aosp-runtime-patches.sh` 修改。
  - no-op display finder 不再固定为 `720x1280@30Hz`，而是从 `ro.vendor.wsa.display.refresh_rates` 读取刷新率列表，生成多个分辨率相同、刷新率不同的显示模式。
  - vsync 线程从 `vendor.wsa.vsync.period_ns` 和 `vendor.wsa.vsync.phase_ns` 读取锁相参数，见 5.4 节。
  - 非 GPU-P 构建不使用 ranchu，因此行为不变。
- **主显示器 0**
  - 不扫描输出。
  - C1 默认显示器验收只检查 task 是否可见。
  - `screencap` 仍然通过 RenderEngine 合成，可用于诊断。
- **虚拟显示器**
  - HWC 不支持虚拟显示器，因此 SurfaceFlinger 会在 GPU 上把每个窗口的虚拟显示器合成到消费者缓冲。
- **渲染后端**
  - 设置 `debug.renderengine.backend=skiavkthreaded`。
  - HWUI 使用 Vulkan 渲染管线。
  - GLES 应用通过现有的 `ro.hardware.egl=angle` 使用 Nexus。
- **VKMS**
  - 继续保留在内核中，供非 GPU-P 构建使用。
  - GPU-P 构建不把它用于 Gralloc。

### 5.4 显示刷新率跟随显示器

**目标：**每个窗口每秒呈现的新帧数等于该窗口所在显示器当前的刷新率。

1. **宿主采集刷新率**
   - 窗口所在显示器以 `MonitorFromWindow` 的结果为准。
   - 用 `QueryDisplayConfig` 读取目标显示器的精确有理数刷新率，例如 `59951/1000`。
   - 处理 `WM_DISPLAYCHANGE`，以及窗口跨显示器移动时的 `WM_WINDOWPOSCHANGED`。
   - 刷新率变化时，在 `UpdateGeometry` 中提交新的 `refreshRateMilliHz`。
   - 开启 Windows 动态刷新率时，以当前桌面模式的刷新率为准。
2. **来宾设置主显示器刷新率**
   - 根据 F8，主显示器刷新率必须是所有活动窗口目标刷新率的整数倍。
   - WsaBridge 计算所有活动窗口名义整数刷新率的最小公倍数。
   - 如果结果在 `ro.vendor.wsa.display.refresh_rates` 中，就通过 `DisplayManager.setGlobalUserPreferredDisplayMode` 切换到该模式（F9）。
   - 默认列表包含常见显示器刷新率，以及它们不超过 720 Hz 的两两最小公倍数。例如，60 Hz 与 144 Hz 需要 720 Hz；60 Hz 与 120 Hz 只需要 120 Hz。
   - 如果超出列表，就使用最高刷新率，并把无法完全匹配的窗口记录到 `PerformanceCounters`。
3. **来宾设置窗口刷新率**
   - 创建虚拟显示器时，用 `VirtualDisplayConfig.Builder.setRequestedRefreshRate` 设置为该窗口的目标刷新率。
   - 由于创建后不能修改，窗口移动到不同刷新率的显示器后，来宾需要创建新的虚拟显示器代际，并把 task 移过去。这个流程沿用 v1.2 的代际语义：先准备新代际，再原子替换，然后重建画面流。
   - 如果 P0.8 或 P5 证明移动 task 的代价不可接受，则评估两种方案：
     1. 打开 `vd_aware_scheduler`，并测量它的语义。
     2. 通过 Framework 补丁增加动态修改刷新率的能力。
   - 选择 Framework 补丁前，必须记录原因和影响。
4. **宿主按显示器节奏呈现**
   - Swapchain 继续使用 flip model。
   - 使用 `GetFrameLatencyWaitableObject`，并把最大帧延迟设为 1。
   - 每个 vblank 呈现最新的完整帧。
   - 如果没有新帧，就不提交新内容，并累计重复帧数。
   - 如果一个刷新周期内到达多帧，只保留最新一帧，并累计丢帧数。
5. **vsync 锁相（P5b）**
   - 宿主通过 `DwmGetCompositionTimingInfo` 获取 `qpcRefreshPeriod` 和 `qpcVBlank`。
   - 宿主利用 `StreamHello` 估算的时钟偏差，以及每秒一次的 `Ping` 往返结果，把这些时间换算到来宾单调时钟。
   - 宿主通过控制通道发送新增的 `DisplayTiming` 消息，频率不超过 1 Hz。
   - WsaBridge 写入 vendor 属性；HWC 的 vsync 线程按这些参数做小幅相位修正。
   - 优先跟随焦点窗口所在显示器，避免显示器时钟与名义刷新率的微小偏差导致周期性重复帧或跳帧。

### 5.5 E3：原始帧直传

#### 来宾侧

- WsaBridge 新增 JNI 库 `libwsa_bridge_frames`，只使用 NDK 接口：
  - `AImageReader`
  - `AHardwareBuffer`
  - `ANativeWindow_toSurface`
  - `poll`
  - `AF_VSOCK`
- 每个窗口创建一个图像读取器：
  ```text
  AImageReader_newWithUsage(
      w, h, AIMAGE_FORMAT_RGBA_8888,
      GPU_COLOR_OUTPUT | CPU_READ_OFTEN,
      maxImages = 3)
  ```
  它的 Surface 取代 MediaCodec 输入 Surface，交给 VirtualDisplay。
  - 几何变化沿用 v1.2 的 `resize` + `setSurface` 原子替换顺序。
- 每帧处理流程：
  1. 调用 `AImageReader_acquireLatestImageAsync`。
  2. 对 acquire fence 执行 `poll`。
  3. 获取 `AImage_getHardwareBuffer`，并以 `CPU_READ_OFTEN` 调用 `AHardwareBuffer_lock`。
  4. 对每个 64×64 块计算 64 位非加密哈希，并与上一帧比较。
  5. 把变化块打包，通过 `writev` 写入 vsock，避免 Java `byte[]` 复制。
  6. `unlock` 后调用 `AImage_delete`。
- 以下情况发送全帧：首帧、重连、几何变化、宿主请求，以及每 2 秒一次。定期全帧用于限制哈希碰撞带来的风险。
- 如果 socket 写入阻塞超过一个刷新周期，就跳到最新图像并增加丢帧计数。
- 时间戳使用 `AImage_getTimestamp`，即 SurfaceFlinger 合成时间，时钟为 `CLOCK_MONOTONIC`。

#### 协议 v1.4

正式实施时，再按协议规则在同一提交中写入 [宿主桥协议](protocol.md)：

- `Hello` 的 `minor` 为 4。
- `OpenApp` 和 `UpdateGeometry` 新增可选字段 `refreshRateMilliHz`，范围为 `24000..360000`。
  - 只在原始帧 codec 中使用。
  - H.264 的 `fps` 仍保持 `1..60`。
- `StreamHello` 请求新增可选字段 `"codecs":["raw/rgba8888-tiles","video/avc"]`。
  - 来宾在响应的 `codec` 字段中返回实际选择。
  - 只有 `ro.vendor.wsa.gpu_p=1`，并且采集链路初始化成功时，才选择原始帧。
  - 选择原始帧时，响应还包含 `"tileSize":64,"pixelFormat":"R8G8B8A8_UNORM"`。
- 原始帧 codec 不再要求把画面尺寸向下取整到 16 像素；宿主直接提交客户区的实际物理像素尺寸。
- 新增控制消息 `DisplayTiming`，方向为宿主到来宾，频率不超过 1 Hz。
- 新增 `0x0032 RawTiles`，方向为来宾到宿主，使用 `0x5754`。每条负载不超过 1 MiB：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | u64 | `presentationTimeUs` |
| 8 | u32 | `frameSequence` |
| 12 | u32 | `geometryVersion` |
| 16 | u16 | `flags`：bit0 `FRAME_END`，bit1 `FULL_FRAME` |
| 18 | u16 | `tileCount` |
| 20 | `tileCount` × 8 字节 | 每个块的 `{u16 x, u16 y, u16 width, u16 height}` |
| 之后 | bytes | 按块顺序紧密排列的像素行，每行 `width × 4` 字节 |

- 一帧可以由多条 `RawTiles` 组成，所有消息使用相同的 `frameSequence`，最后一条带 `FRAME_END`。
- 如果开始接收新的 `frameSequence`，宿主丢弃尚未接收完整的旧帧。
- `geometryVersion` 不匹配时，宿主丢弃该帧；消息格式错误时，宿主以 `BAD_FRAME` 关闭连接。

#### 宿主侧

- 在 `host/src/wsa-c2-window` 中新增 `RawFramePipeline`，与 `HardwareDecoder` 并列，由 `StreamHello` 返回的 codec 决定使用哪一个。
- 每个窗口维护一份完整的 CPU 镜像，大小为 `w × h × 4`。
- 接收数据时直接写入镜像中的对应行，并记录变化区域。
- 收到 `FRAME_END` 后：
  1. 对变化区域调用 `UpdateSubresource`，写入 `R8G8B8A8_UNORM` 格式的 DEFAULT 纹理。
  2. 在下一次 vblank 通过现有的 `D3DRenderer::Present` 呈现。
  3. 先用 `CheckVideoProcessorFormat` 确认视频处理器支持 RGBA 输入；如果不支持，则用着色器复制。
- 统计项新增：
  - 呈现帧率与显示器刷新率之比
  - 重复帧和丢帧数量
  - P95 来宾合成到宿主呈现延迟
  - 每秒传输字节数
  - 每帧变化块数量
  - 宿主 CPU 使用率

#### 全帧带宽需求

全画面每帧都变化时，单个窗口需要的带宽如下。静态界面在发送首帧后接近 0。

| 画面尺寸 | 60 Hz | 120 Hz | 144 Hz |
|---|---|---|---|
| 720×1280 | 221 MB/s | 442 MB/s | 531 MB/s |
| 1920×1080 | 498 MB/s | 995 MB/s | 1.19 GB/s |
| 2560×1440 | 885 MB/s | 1.77 GB/s | 2.12 GB/s |
| 3840×2054（本机最大化） | 1.89 GB/s | 3.79 GB/s | 4.54 GB/s |

如果 P0.6 的实测吞吐量低于目标窗口所需带宽，可以依次采用：

1. 对变化块启用 LZ4，并在 `StreamHello` 中协商。
2. 宿主把数据直接接收到上传缓冲区，减少一次复制。
3. 对超过带宽的全帧场景，明确记录限制。

真正消除这部分带宽开销需要 E2。这个限制必须写入 E3 验收结论，不能隐藏。

#### 复制次数

| 位置 | 复制次数 | 说明 |
|---|---|---|
| 来宾 | 1 次 | 从 `Lock2` 映射读出，并写入 socket |
| 宿主 | 2 次 | socket 到 CPU 镜像，CPU 镜像到纹理上传 |

H.264 编码和解码都被完全移除。

### 5.6 媒体与编解码

- Intel ODM 没有提供 Android 媒体驱动，因此 MediaCodec 仍使用软件 Codec2。
- 软件 Codec2 的缓冲区使用 5.1 节中的 `CPU_ONLY` 或 `YUV` 类型。
- GPU-P 构建中保留 C3 H.264 路线，作为 E1 对照和 E3 失败时的回退。
- H.264 编码器的输入 Surface 使用 `GPU_LINEAR_CPU`。

### 5.7 构建与打包

- 产品配置只在 `WSA_GPU_P=1` 时：
  - 加入 Allocator、Mapper，以及只在 `userdebug` 中加入的 probe。
  - 加入 VINTF fragment 和 init rc。
  - 移除 Minigbm 和 drm_hwcomposer。
- `package-hyperv-aosp.sh` 校验新的产物，并在 manifest 中记录 `gralloc=wsa_dxg` 和刷新率模式列表。
- `probe-hyperv-e1.ps1` 增加 P0 和 E1 检查；新增 `probe-hyperv-e3.ps1`。
- 新增或修改步骤时，在同一提交中更新 [复现手册](reproduce.md)。

## 6. 实施阶段

### P0：可行性验证，决定是否继续方案 A

所有 P0 实验都在真实 Hyper-V Gen 2 GPU-P VM 和 `userdebug` 镜像中执行。结果写入 [交接记录](status.md)。

| 编号 | 实验 | 通过条件 | 失败时的处理 |
|---|---|---|---|
| P0.1 | 静态分析 Nexus：AHB 导入和 `VK_ANDROID_native_buffer` 两条路径会读取 `native_handle` 的哪些偏移；`SignalSynchronizationObjectFromSyncFile` 的参数结构；Vulkan 版本、内存类型和 YUV/外部格式能力 | 得到句柄字段要求和参数结构 | 改为 P0.4 的动态试探 |
| P0.2 | `wsa_dxg_probe` 用 Nexus 创建可导出的 VkImage，调用 `vkGetMemoryFdKHR` 导出 fd，再用 `QueryResourceInfoFromNtHandle` 查询 | 查询成功，私有数据大小合理 | 尝试 D3D12 备选后端；仍失败则转路线 C |
| P0.3 | 在第二个进程中通过 `OPAQUE_FD` 导入，由 GPU 写入并读回 | 像素一致 | 同上 |
| P0.4 | 构造 `native_handle`，令 `fd[0]` 为 P0.2 的 fd，再通过 `VkNativeBufferANDROID` 创建 VkImage 并渲染 | 不崩溃，渲染和读回都正确 | 按 P0.1 调整布局；仍失败则改用 D3D12 后端 |
| P0.5 | 在第三个进程中打开同一资源，用 `Lock2` 读取 LINEAR、HOST_VISIBLE 资源 | 读到 GPU 写入的像素 | Mapper 改为通过 Vulkan 导入并映射 |
| P0.6 | 扩展 `tools/vsock-echo.c`，测量来宾到宿主连续 30 秒发送 1 MiB 消息的吞吐量 | 记录 MB/s 和双方 CPU 使用率，并据此校准 5.5 节带宽表 | 加入 LZ4、限制全帧尺寸，或把该场景记录为 E2 前的限制 |
| P0.7 | 测试 Nexus 能否导入并采样 YUV AHB | 记录结论 | 采用 CPU 转换回退方案 |
| P0.8 | 主显示器使用 120/144 Hz 等 no-op 模式时，测量 SurfaceFlinger 和应用的实际帧率，以及虚拟显示器整数倍关系是否符合 F8 | 实测结果与 F8 一致 | 调整 5.4 节的刷新率策略 |

### P1：Gralloc 最小可用版本

实现 Allocator、Mapper 和句柄布局。通过条件：

- `VtsHalGraphicsAllocatorAidl_TargetTest` 和 `VtsHalGraphicsMapperStableC_TargetTest` 通过；如有豁免，记录原因。
- Native probe 的 AHB 测试通过。

### P2：同步适配

实现 `SignalSynchronizationObjectFromSyncFile`，并验证多进程生产者和消费者之间没有画面撕裂或长时间等待。

### P3：切换合成器和 SurfaceFlinger 后端

通过条件：

- Android 达到 `boot_completed`，渲染线程持续 10 分钟没有崩溃。
- SurfaceFlinger 和应用进程都加载 `vulkan.nexus.so` 和 `libdxg.so`，没有加载 SwiftShader。
- 主显示器能在多个刷新率模式之间切换。

### P4：E1 验收

按 [E1 验收步骤](verification.md#e1gpu-p-android-硬件渲染) 第 1–6 项执行，并在相同场景下与 C3 比较。此阶段显示链路仍使用 H.264。

### P5：E3

实现协议 v1.4、来宾原生采集和宿主 `RawFramePipeline`，然后执行 E3 验收和 C1/C3 回归。

1. **P5a：**实现跟随显示器的帧率。
2. **P5b：**实现 vsync 锁相，并分析节拍数据。

### P6：E2 研究

E2 定义保持不变。GPU-P 分配出的资源由宿主 GPU 显存管理器管理；只有出现受支持的导入 ABI 时，才重新评估 E2。

## 7. 验收与性能指标

### E1

- 通过 [验收手册](verification.md#e1gpu-p-android-硬件渲染) 中的现有项目。
- 在 C3 场景中运行 10 分钟，Nexus 不出现 SIGSEGV，渲染线程不崩溃。
- 记录来宾 CPU 使用率，并与 C3 基线比较。

### E3

本节阈值是初始门槛，需要在 P0.6 后校准。验收机的显示器分别设置为 60 Hz 和 120 Hz 各执行一次。

| 指标 | 通过条件 |
|---|---|
| 帧率跟随显示器 | 全动态画面持续 10 秒，呈现新帧数 / 显示器 vblank 数 ≥ 98%；按显示器刷新率计算，720×1280 全动态时在 60 Hz 下 ≥ 58.8 fps，在 120 Hz 下 ≥ 117.6 fps |
| 刷新率切换 | 运行时把显示器从 60 Hz 改为 120 Hz，或反向切换；5 秒内来宾实际帧率跟随，task 和输入不中断 |
| 延迟 | P95 来宾合成到宿主呈现 ≤ 2 个刷新周期 + 4 ms，例如 60 Hz 时约 37.3 ms，120 Hz 时约 20.7 ms |
| 静态界面 | 首个全帧之后，平均带宽 < 1 MB/s |
| 无编解码 | 来宾没有 AVC 编码器实例，宿主没有 H.264 MFT |
| 回归 | C3 双窗口、resize、全屏、输入、关闭，以及 B2/C1 回归全部通过 |
| 大窗口 | 1920×1080 全动态画面在 60/120 Hz 下的结果，按 P0.6 带宽分别记录为“达标”或“带宽受限” |

单显示器验收机不能验证不同刷新率显示器的混合场景，必须标为“未验证”，与现有跨屏 DPI 用例的处理方式相同。

## 8. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| Nexus 的句柄 ABI 未公开 | E1 无法启动 | P0.1 静态分析和 P0.4 动态验证；依次退到 D3D12 后端、WSA 布局逆向，最后转路线 C |
| Nexus 只接受 D3D 运行时格式的资源私有数据 | 首选分配后端不可用 | 只在 Allocator/Mapper 中加载 D3D12 运行时，应用进程仍使用 Nexus |
| 从其他进程对导出资源执行 `Lock2` 失败 | 无法采集画面，CPU lock 不可用 | Mapper 改用 Vulkan 导入和映射 |
| Nexus 不能采样 YUV | 视频播放不可用 | 在 `unlock` 时用 CPU 转成 RGBA |
| 等待 Fence 带来额外延迟 | 帧节奏不稳定 | 测量等待时间，必要时启用 0x47 快速路径 |
| hv_sock 带宽不足 | 高刷新率全动态画面帧率不足 | 传输变化块和 LZ4；记录限制；最终依赖 E2 |
| 不同刷新率显示器混合使用 | 主显示器的最小公倍数刷新率过高，或无法完全匹配 | 使用模式列表和最高刷新率回退；跨显示器移动时重建虚拟显示器代际；必要时再评估 Framework 补丁 |
| 显示器时钟与名义刷新率有微小偏差 | 周期性重复帧或跳帧 | P5b 的 `DisplayTiming` 锁相 |
| Intel 驱动更新改变 ABI | 构建产物失效 | 继续按 SHA-256 锁定驱动，并把 P0 测试纳入 E1 回归 |
| 宿主内存不足导致 `dxgmms2.sys` 0x139 蓝屏（SurfaceDual 已报告） | 宿主不稳定 | 限制显存预算和缓冲区数量，VM 内存按测量结果配置，并记录宿主可用内存 |
| 发行镜像包含 Intel/微软二进制文件 | 授权风险 | 在用户机器上构建时提取；发行前完成授权评估 |

## 9. 文档变更清单

- **本次：**
  - 新增本文。
  - 在 [实施计划](implementation.md) 中加入方案引用和 E3。
  - 在 [验收手册](verification.md) 中加入 E3。
  - 在 [架构](architecture.md) 中加入方案摘要。
  - 在 [交接记录](status.md) 中更新下一步。
- **实施时：**
  - [宿主桥协议](protocol.md) v1.4。
  - [复现手册](reproduce.md)。
  - 宿主与 WsaBridge 的 README。
