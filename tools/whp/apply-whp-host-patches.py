#!/usr/bin/env python3
"""Idempotently apply WSA WHP runtime patches to exported gfxstream and crosvm trees."""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys


def replace_once(path: Path, old: str, new: str, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    if new in text:
        print(f"SKIP  {label} (already applied)")
        return
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected 1 anchor in {path}, found {count}")
    path.write_text(text.replace(old, new, 1), encoding="utf-8", newline="\n")
    print(f"PATCH {label}")


def patch_gfxstream(gfx_root: Path, repo_whp_dir: Path) -> None:
    sink_src_dir = repo_whp_dir / "gfxstream"
    vk_dir = gfx_root / "host" / "vulkan"
    for name in ("wsa_zerocopy_sink.h", "wsa_zerocopy_sink.cpp"):
        shutil.copy2(sink_src_dir / name, vk_dir / name)
        print(f"COPY  gfxstream/host/vulkan/{name}")

    # 1. Relax -Wall/-Werror under clang-cl on Windows in host/CMakeLists.txt
    replace_once(
        gfx_root / "host" / "CMakeLists.txt",
        """target_compile_options(
    gfxstream_backend_static
    PRIVATE
    -Wall
    -Wextra
    -Werror
    -Wno-missing-field-initializers""",
        """target_compile_options(
    gfxstream_backend_static
    PRIVATE
    -Wextra
    -Wno-missing-field-initializers""",
        "gfxstream host/CMakeLists.txt clang-cl warnings",
    )

    # 2. Add wsa_zerocopy_sink.cpp and relax -Wall/-Werror in host/vulkan/CMakeLists.txt
    replace_once(
        vk_dir / "CMakeLists.txt",
        """            vulkan_handle_mapping.cpp
            vulkan_stream.cpp
            )""",
        """            vulkan_handle_mapping.cpp
            vulkan_stream.cpp
            wsa_zerocopy_sink.cpp
            )""",
        "gfxstream host/vulkan/CMakeLists.txt add wsa_zerocopy_sink.cpp",
    )
    replace_once(
        vk_dir / "CMakeLists.txt",
        """target_compile_options(gfxstream-vulkan-server
    PRIVATE
    -Wall
    -Wextra
    -Werror
    -Wno-missing-field-initializers""",
        """target_compile_options(gfxstream-vulkan-server
    PRIVATE
    -Wextra
    -Wno-missing-field-initializers""",
        "gfxstream host/vulkan/CMakeLists.txt clang-cl warnings",
    )

    # 3. Enable VK_KHR_external_semaphore_win32 + VK_KHR_timeline_semaphore in vk_common_operations.cpp
    replace_once(
        vk_dir / "vk_common_operations.cpp",
        """    if (emulation->mDeviceInfo.robustness2Features) {
        selectedDeviceExtensionNames.emplace(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    }

    std::vector<const char*> selectedDeviceExtensionNamesC;""",
        """    if (emulation->mDeviceInfo.robustness2Features) {
        selectedDeviceExtensionNames.emplace(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    }

#ifdef VK_USE_PLATFORM_WIN32_KHR
    bool enableWsaTimelineSem = false;
    if (vk_util::extensionSupported(emulation->mDeviceInfo.extensions,
                                    VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME) &&
        vk_util::extensionSupported(emulation->mDeviceInfo.extensions,
                                    VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) {
        selectedDeviceExtensionNames.emplace(VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME);
        selectedDeviceExtensionNames.emplace(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
        selectedDeviceExtensionNames.emplace(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        enableWsaTimelineSem = true;
        GFXSTREAM_INFO("Enabling Win32 external timeline semaphore extensions for WSA zero-copy.");
    }
#endif

    std::vector<const char*> selectedDeviceExtensionNamesC;""",
        "gfxstream vk_common_operations.cpp enable Win32 external timeline semaphore extensions",
    )
    replace_once(
        vk_dir / "vk_common_operations.cpp",
        """    VkPhysicalDeviceFeatures2 physicalDeviceFeatures = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
    };
    vk_append_struct(&deviceCiChain, &physicalDeviceFeatures);

    std::unique_ptr<VkPhysicalDeviceSamplerYcbcrConversionFeatures> samplerYcbcrConversionFeatures =""",
        """    VkPhysicalDeviceFeatures2 physicalDeviceFeatures = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
    };
    vk_append_struct(&deviceCiChain, &physicalDeviceFeatures);

#ifdef VK_USE_PLATFORM_WIN32_KHR
    VkPhysicalDeviceTimelineSemaphoreFeaturesKHR wsaTimelineSemFeatures = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES_KHR,
        .pNext = nullptr,
        .timelineSemaphore = VK_TRUE,
    };
    if (enableWsaTimelineSem) {
        vk_append_struct(&deviceCiChain, &wsaTimelineSemFeatures);
    }
#endif

    std::unique_ptr<VkPhysicalDeviceSamplerYcbcrConversionFeatures> samplerYcbcrConversionFeatures =""",
        "gfxstream vk_common_operations.cpp enable timelineSemaphore feature",
    )

    # 4. Wire WsaZeroCopySink into DisplayVk
    replace_once(
        vk_dir / "display_vk.h",
        """struct ColorBufferVkImageInfo;

class DisplayVk : public Display {""",
        """struct ColorBufferVkImageInfo;
class WsaZeroCopySink;

class DisplayVk : public Display {""",
        "gfxstream display_vk.h forward declare WsaZeroCopySink",
    )
    replace_once(
        vk_dir / "display_vk.h",
        """    std::unique_ptr<SwapChainStateVk> m_swapChainStateVk;
    bool m_needToRecreateSwapChain = true;""",
        """    std::unique_ptr<SwapChainStateVk> m_swapChainStateVk;
    std::unique_ptr<WsaZeroCopySink> m_wsaZeroCopySink;
    bool m_needToRecreateSwapChain = true;""",
        "gfxstream display_vk.h add m_wsaZeroCopySink member",
    )
    replace_once(
        vk_dir / "display_vk.cpp",
        """#include "display_vk.h" """,
        """#include "display_vk.h" """,
        "noop",
    ) if False else None
    replace_once(
        vk_dir / "display_vk.cpp",
        """#include "display_vk.h"\n""",
        """#include "display_vk.h"\n#include "wsa_zerocopy_sink.h"\n""",
        "gfxstream display_vk.cpp include wsa_zerocopy_sink.h",
    )
    replace_once(
        vk_dir / "display_vk.cpp",
        """        m_debugUtilsHelper.addDebugLabel(res->m_completeFence,
                                         "DisplayVk:imageBorrowResources:Fence%d", i);
    }
}

DisplayVk::~DisplayVk() {
    destroySwapchain();""",
        """        m_debugUtilsHelper.addDebugLabel(res->m_completeFence,
                                         "DisplayVk:imageBorrowResources:Fence%d", i);
    }

    if (WsaZeroCopySink::isEnabled()) {
        m_wsaZeroCopySink = std::make_unique<WsaZeroCopySink>(
            m_vk, m_vkPhysicalDevice, m_vkDevice, m_compositorQueueFamilyIndex,
            m_compositorVkQueue, m_compositorVkQueueLock, m_vkCommandPool);
    }
}

DisplayVk::~DisplayVk() {
    m_wsaZeroCopySink.reset();
    destroySwapchain();""",
        "gfxstream display_vk.cpp construct/destroy WsaZeroCopySink",
    )
    replace_once(
        vk_dir / "display_vk.cpp",
        """DisplayVk::PostResult DisplayVk::post(const Post& postCmd) {
    auto completedFuture = std::async(std::launch::deferred, [] {}).share();""",
        """DisplayVk::PostResult DisplayVk::post(const Post& postCmd) {
    if (m_wsaZeroCopySink) {
        return m_wsaZeroCopySink->post(postCmd);
    }

    auto completedFuture = std::async(std::launch::deferred, [] {}).share();""",
        "gfxstream display_vk.cpp hook DisplayVk::post",
    )


def patch_crosvm(crosvm_root: Path) -> None:
    # 1. Fix Windows vhost-user net empty-workers panic (0xe0000097)
    replace_once(
        crosvm_root / "devices" / "device_virtio_net" / "src" / "vhost_user" / "sys" / "windows.rs",
        """    if backend.workers.get(idx).is_some() {
        warn!("Starting new queue handler without stopping old handler");
        backend.stop_queue(idx)?;
    }""",
        """    if backend.workers.get(idx).and_then(|w| w.as_ref()).is_some() {
        warn!("Starting new queue handler without stopping old handler");
        backend.stop_queue(idx)?;
    }""",
        "crosvm device_virtio_net Windows empty-workers guard",
    )

    # 2. Add multi-instance user-accessible server named pipe helper in base/src/sys/windows/named_pipes.rs
    replace_once(
        crosvm_root / "base" / "src" / "sys" / "windows" / "named_pipes.rs",
        """/// Creates a PipeConnection for the client end of a named pipe with the given path and pipe""",
        """/// Creates a multi-instance server named pipe accessible by same-user Medium Integrity clients.
pub fn create_multi_instance_server_pipe(
    pipe_name: &str,
    framing_mode: &FramingMode,
    blocking_mode: &BlockingMode,
    timeout: u64,
    buffer_size: usize,
    overlapped: bool,
) -> Result<PipeConnection> {
    let c_pipe_name = CString::new(pipe_name).unwrap();
    let mut open_mode_flags = PIPE_ACCESS_DUPLEX;
    if overlapped {
        open_mode_flags |= FILE_FLAG_OVERLAPPED;
    }
    // SAFETY: valid CString, null security attributes defaults to current user token DACL,
    // and return value is checked against INVALID_HANDLE_VALUE.
    let server_handle = unsafe {
        CreateNamedPipeA(
            c_pipe_name.as_ptr(),
            open_mode_flags,
            framing_mode.to_pipetype()
                | framing_mode.to_readmode()
                | DWORD::from(blocking_mode)
                | PIPE_REJECT_REMOTE_CLIENTS,
            255, // PIPE_UNLIMITED_INSTANCES
            buffer_size as DWORD,
            buffer_size as DWORD,
            timeout as DWORD,
            ptr::null_mut(),
        )
    };
    if server_handle == INVALID_HANDLE_VALUE {
        Err(io::Error::last_os_error())
    } else {
        // SAFETY: server_handle is valid and uniquely owned.
        unsafe {
            Ok(PipeConnection {
                handle: SafeDescriptor::from_raw_descriptor(server_handle),
                framing_mode: *framing_mode,
                blocking_mode: *blocking_mode,
            })
        }
    }
}

/// Creates a PipeConnection for the client end of a named pipe with the given path and pipe""",
        "crosvm base named_pipes create_multi_instance_server_pipe",
    )

    # 3. Add host->guest AF_VSOCK Named Pipe support + host EOF OP_SHUTDOWN fix in vsock.rs
    vsock_path = crosvm_root / "devices" / "device_virtio_vsock" / "src" / "sys" / "windows" / "vsock.rs"
    # Fix upstream Windows crosvm RX packet overflow: Linux 6.x virtio-vsock allocates 4096B sk_buff RX
    # descriptors minus skb_shared_info/headroom (~3648B writable), so 4096B payload + 44B header fails with WriteZero.
    replace_once(
        vsock_path,
        "const TEMP_READ_BUF_SIZE_BYTES: usize = 4 * KB;",
        "const TEMP_READ_BUF_SIZE_BYTES: usize = 3 * KB;",
        "crosvm vsock.rs cap TEMP_READ_BUF_SIZE_BYTES to 3KB for Linux 6.x sk_buff RX descriptors",
    )
    replace_once(
        vsock_path,
        """use std::sync::Arc;""",
        """use std::sync::atomic::AtomicU32;
use std::sync::atomic::Ordering as AtomicOrdering;
use std::sync::Arc;
use std::sync::Mutex as StdMutex;""",
        "crosvm vsock.rs imports",
    )
    replace_once(
        vsock_path,
        """struct Worker {
    _mem: GuestMemory,
    host_guid: Option<String>,
    guest_cid: u64,
    // Map of host port to a VsockConnection.
    connections: VsockConnectionMap,
    connection_event: Event,
    device_event_queue_tx: mpsc::Sender<virtio_vsock_event>,
    device_event_queue_rx: Option<mpsc::Receiver<virtio_vsock_event>>,
    send_protocol_reset: bool,
}""",
        """struct Worker {
    _mem: GuestMemory,
    host_guid: Option<String>,
    guest_cid: u64,
    // Map of host port to a VsockConnection.
    connections: VsockConnectionMap,
    // Host-initiated connections awaiting VIRTIO_VSOCK_OP_RESPONSE from guest.
    pending_host_connections: RwLock<HashMap<PortPair, (PipeConnection, usize)>>,
    // Newly accepted host named pipe connections waiting to send OP_REQUEST on rx_queue.
    incoming_host_pipes: Arc<StdMutex<Vec<(PortPair, PipeConnection)>>>,
    connection_event: Event,
    device_event_queue_tx: mpsc::Sender<virtio_vsock_event>,
    device_event_queue_rx: Option<mpsc::Receiver<virtio_vsock_event>>,
    send_protocol_reset: bool,
}""",
        "crosvm vsock.rs Worker host->guest fields",
    )
    replace_once(
        vsock_path,
        """        Worker {
            _mem: mem,
            host_guid,
            guest_cid,
            connections: existing_connections.unwrap_or_default(),
            connection_event: Event::new().unwrap(),
            device_event_queue_tx,
            device_event_queue_rx: Some(device_event_queue_rx),
            send_protocol_reset,
        }""",
        """        Worker {
            _mem: mem,
            host_guid,
            guest_cid,
            connections: existing_connections.unwrap_or_default(),
            pending_host_connections: RwLock::new(HashMap::new()),
            incoming_host_pipes: Arc::new(StdMutex::new(Vec::new())),
            connection_event: Event::new().unwrap(),
            device_event_queue_tx,
            device_event_queue_rx: Some(device_event_queue_rx),
            send_protocol_reset,
        }""",
        "crosvm vsock.rs Worker::new init",
    )
    replace_once(
        vsock_path,
        """            for port in ports {
                if port.host == CONNECTION_EVENT_PORT_NUM {
                    // New connection event. Setup futures again.
                    if let Err(e) = self.connection_event.reset() {
                        error!("vsock: port: {}: could not reset connection_event.", port);
                        return Err(VsockError::ResetEventObject(e));
                    }
                    continue 'connections_changed;
                }""",
        """            for port in ports {
                if port.host == CONNECTION_EVENT_PORT_NUM {
                    // New connection event. Reset first so concurrent accepts aren't lost.
                    if let Err(e) = self.connection_event.reset() {
                        error!("vsock: port: {}: could not reset connection_event.", port);
                        return Err(VsockError::ResetEventObject(e));
                    }
                    let incoming: Vec<(PortPair, PipeConnection)> = {
                        let mut guard = self.incoming_host_pipes.lock().unwrap();
                        std::mem::take(&mut *guard)
                    };
                    for (new_pair, pipe_conn) in incoming {
                        let buf_alloc = Self::calculate_buf_alloc_from_pipe(&pipe_conn, new_pair);
                        self.pending_host_connections
                            .lock()
                            .await
                            .insert(new_pair, (pipe_conn, buf_alloc));
                        let req_hdr = virtio_vsock_hdr {
                            src_cid: 2.into(),
                            dst_cid: self.guest_cid.into(),
                            src_port: Le32::from(new_pair.host),
                            dst_port: Le32::from(new_pair.guest),
                            len: 0.into(),
                            type_: TYPE_STREAM_SOCKET.into(),
                            op: vsock_op::VIRTIO_VSOCK_OP_REQUEST.into(),
                            buf_alloc: Le32::from(buf_alloc as u32),
                            fwd_cnt: 0.into(),
                            ..Default::default()
                        };
                        let mut recv_queue_lock = recv_queue.lock().await;
                        let write_fut = self
                            .write_bytes_to_queue(
                                &mut recv_queue_lock,
                                &mut rx_queue_evt,
                                req_hdr.as_bytes(),
                            )
                            .fuse();
                        pin_mut!(write_fut);
                        select_biased! {
                            _w = write_fut => {},
                            _ = stop_rx => {
                                return Ok(());
                            }
                        }
                        info!("vsock: host->guest OP_REQUEST sent for {}", new_pair);
                    }
                    continue 'connections_changed;
                }""",
        "crosvm vsock.rs process_rx_queue drain incoming host->guest pipes",
    )
    replace_once(
        vsock_path,
        """                let peer_free_buf_size =
                    connection.peer_buf_alloc - (connection.tx_cnt - connection.peer_recv_cnt);""",
        """                let peer_free_buf_size = connection
                    .peer_buf_alloc
                    .saturating_sub(connection.tx_cnt.saturating_sub(connection.peer_recv_cnt));""",
        "crosvm vsock.rs saturating_sub on peer_free_buf_size",
    )
    replace_once(
        vsock_path,
        """                let data_size = match pipe_connection.get_overlapped_result(&mut *overlapped) {
                    Ok(size) => size as usize,
                    Err(e) => {
                        error!("vsock: port {}: Failed to read from pipe {}", port, e);
                        // TODO(b/237278629): Close the connection if we fail to read.
                        continue 'connections_changed;
                    }
                };""",
        """                let data_size = match pipe_connection.get_overlapped_result(&mut *overlapped) {
                    Ok(size) => size as usize,
                    Err(e) => {
                        info!("vsock: port {}: host pipe closed/error ({}), sending OP_SHUTDOWN", port, e);
                        let gport = guest_port;
                        connections.remove(&port);
                        drop(connections);
                        let shutdown_hdr = virtio_vsock_hdr {
                            src_cid: 2.into(),
                            dst_cid: self.guest_cid.into(),
                            src_port: Le32::from(port.host),
                            dst_port: gport,
                            len: 0.into(),
                            type_: TYPE_STREAM_SOCKET.into(),
                            op: vsock_op::VIRTIO_VSOCK_OP_SHUTDOWN.into(),
                            flags: Le32::from(3u32), // SHUTDOWN_RCV | SHUTDOWN_SEND
                            ..Default::default()
                        };
                        let mut recv_queue_lock = recv_queue.lock().await;
                        let write_fut = self
                            .write_bytes_to_queue(
                                &mut recv_queue_lock,
                                &mut rx_queue_evt,
                                shutdown_hdr.as_bytes(),
                            )
                            .fuse();
                        pin_mut!(write_fut);
                        select_biased! {
                            _w = write_fut => {},
                            _ = stop_rx => {
                                return Ok(());
                            }
                        }
                        continue 'connections_changed;
                    }
                };""",
        "crosvm vsock.rs send OP_SHUTDOWN on host pipe EOF",
    )
    replace_once(
        vsock_path,
        """                unsafe {
                    match pipe_connection.read_overlapped(&mut buffer[..], &mut *overlapped) {
                        Ok(()) => {}
                        Err(e) => {
                            error!("vsock: port {}: Failed to read from pipe {}", port, e);
                        }
                    }
                }""",
        """                let rearms_ok = unsafe {
                    pipe_connection.read_overlapped(&mut buffer[..], &mut *overlapped)
                };
                if let Err(e) = rearms_ok {
                    info!("vsock: port {}: host pipe closed on re-read ({}), sending OP_SHUTDOWN", port, e);
                    let gport = guest_port;
                    connections.remove(&port);
                    drop(connections);
                    let shutdown_hdr = virtio_vsock_hdr {
                        src_cid: 2.into(),
                        dst_cid: self.guest_cid.into(),
                        src_port: Le32::from(port.host),
                        dst_port: gport,
                        len: 0.into(),
                        type_: TYPE_STREAM_SOCKET.into(),
                        op: vsock_op::VIRTIO_VSOCK_OP_SHUTDOWN.into(),
                        flags: Le32::from(3u32),
                        ..Default::default()
                    };
                    let mut recv_queue_lock = recv_queue.lock().await;
                    let write_fut = self
                        .write_bytes_to_queue(
                            &mut recv_queue_lock,
                            &mut rx_queue_evt,
                            shutdown_hdr.as_bytes(),
                        )
                        .fuse();
                    pin_mut!(write_fut);
                    select_biased! {
                        _w = write_fut => {},
                        _ = stop_rx => {
                            return Ok(());
                        }
                    }
                    continue 'connections_changed;
                }""",
        "crosvm vsock.rs send OP_SHUTDOWN on re-read EOF",
    )
    replace_once(
        vsock_path,
        """            vsock_op::VIRTIO_VSOCK_OP_RESPONSE => {
                // TODO(b/237811512): Implement this for host-initiated connections
            }
            vsock_op::VIRTIO_VSOCK_OP_RST => {
                // TODO(b/237811512): Implement this for host-initiated connections
            }""",
        """            vsock_op::VIRTIO_VSOCK_OP_RESPONSE => {
                let pending = self.pending_host_connections.lock().await.remove(&port);
                if let Some((mut pipe_connection, buf_alloc)) = pending {
                    let mut overlapped_wrapper =
                        Box::new(OverlappedWrapper::new(/* include_event= */ true).unwrap());
                    let mut buffer = Box::new([0u8; TEMP_READ_BUF_SIZE_BYTES]);
                    let read_res = unsafe {
                        pipe_connection.read_overlapped(&mut buffer[..], &mut overlapped_wrapper)
                    };
                    if let Err(e) = read_res {
                        info!("vsock: port {}: host pipe closed before guest response ({})", port, e);
                        let shutdown_hdr = virtio_vsock_hdr {
                            src_cid: { header.dst_cid },
                            dst_cid: { header.src_cid },
                            src_port: { header.dst_port },
                            dst_port: { header.src_port },
                            len: 0.into(),
                            type_: TYPE_STREAM_SOCKET.into(),
                            op: vsock_op::VIRTIO_VSOCK_OP_RST.into(),
                            ..Default::default()
                        };
                        let _ = self
                            .write_bytes_to_queue(
                                &mut *send_queue.lock().await,
                                rx_queue_evt,
                                shutdown_hdr.as_bytes(),
                            )
                            .await;
                        is_open = false;
                    } else {
                        let connection = VsockConnection {
                            guest_port: header.src_port,
                            pipe: pipe_connection,
                            overlapped: overlapped_wrapper,
                            peer_buf_alloc: header.buf_alloc.to_native() as usize,
                            peer_recv_cnt: header.fwd_cnt.to_native() as usize,
                            buf_alloc,
                            buffer,
                            recv_cnt: 0,
                            prev_recv_cnt: 0,
                            tx_cnt: 0,
                            is_buffer_full: false,
                        };
                        self.connections.lock().await.insert(port, connection);
                        let _ = self.connection_event.signal();
                        info!("vsock: host->guest port {} established", port);
                    }
                } else {
                    warn!("vsock: port {}: unexpected OP_RESPONSE with no pending connection", port);
                }
            }
            vsock_op::VIRTIO_VSOCK_OP_RST => {
                let removed_pending = self.pending_host_connections.lock().await.remove(&port).is_some();
                let removed_active = self.connections.lock().await.remove(&port).is_some();
                if removed_pending || removed_active {
                    let _ = self.connection_event.signal();
                    info!("vsock: port {}: reset by guest", port);
                }
                is_open = false;
            }""",
        "crosvm vsock.rs handle OP_RESPONSE and OP_RST for host->guest connections",
    )
    replace_once(
        vsock_path,
        """    fn run(
        mut self,
        rx_queue: Queue,
        tx_queue: Queue,
        event_queue: Queue,
        kill_evt: Event,
    ) -> Result<Option<(PausedQueues, VsockConnectionMap)>> {""",
        """    fn start_host_listeners(&self, stop_evt: &Event) -> Vec<std::thread::JoinHandle<()>> {
        let mut handles = Vec::new();
        let guid = match &self.host_guid {
            Some(g) => g.clone(),
            None => return handles,
        };
        let ports_env = match std::env::var("WSA_VSOCK_HOST_PORTS") {
            Ok(v) if !v.trim().is_empty() => v,
            _ => return handles,
        };
        let next_host_port = Arc::new(AtomicU32::new(40000));
        for tok in ports_env.split(',') {
            let guest_port: u32 = match tok.trim().parse() {
                Ok(p) if p > 0 => p,
                _ => continue,
            };
            let pipe_name = format!("\\\\\\\\.\\\\pipe\\\\{guid}\\\\vsock-guest-{guest_port}");
            let incoming = self.incoming_host_pipes.clone();
            let conn_evt = match self.connection_event.try_clone() {
                Ok(e) => e,
                Err(e) => {
                    error!("vsock: failed to clone connection_event for listener: {}", e);
                    continue;
                }
            };
            let exit_evt = match stop_evt.try_clone() {
                Ok(e) => e,
                Err(e) => {
                    error!("vsock: failed to clone stop_evt for listener: {}", e);
                    continue;
                }
            };
            let port_alloc = next_host_port.clone();
            info!("vsock: starting host->guest listener on {}", pipe_name);
            handles.push(std::thread::spawn(move || loop {
                let mut pipe = match named_pipes::create_multi_instance_server_pipe(
                    &pipe_name,
                    &FramingMode::Byte,
                    &BlockingMode::Wait,
                    0,
                    DEFAULT_BUF_ALLOC_BYTES,
                    true,
                ) {
                    Ok(p) => p,
                    Err(e) => {
                        error!("vsock: create_multi_instance_server_pipe({}) failed: {}", pipe_name, e);
                        std::thread::sleep(std::time::Duration::from_millis(200));
                        continue;
                    }
                };
                match pipe.wait_for_client_connection_overlapped_blocking(&exit_evt) {
                    Ok(()) => {
                        let raw = port_alloc.fetch_add(1, AtomicOrdering::Relaxed);
                        let host_port = 40000 + (raw.wrapping_sub(40000) % 25000);
                        let pair = PortPair {
                            host: host_port,
                            guest: guest_port,
                        };
                        incoming.lock().unwrap().push((pair, pipe));
                        let _ = conn_evt.signal();
                    }
                    Err(e) if e.kind() == io::ErrorKind::Interrupted => {
                        break;
                    }
                    Err(e) => {
                        error!("vsock: wait_for_client_connection({}) error: {}", pipe_name, e);
                        std::thread::sleep(std::time::Duration::from_millis(50));
                    }
                }
            }));
        }
        handles
    }

    fn run(
        mut self,
        rx_queue: Queue,
        tx_queue: Queue,
        event_queue: Queue,
        kill_evt: Event,
    ) -> Result<Option<(PausedQueues, VsockConnectionMap)>> {""",
        "crosvm vsock.rs add start_host_listeners",
    )
    replace_once(
        vsock_path,
        """        let rx_queue_evt = rx_queue""",
        """        let listener_stop_evt = Event::new().expect("failed to create vsock listener stop event");
        let host_listener_handles = self.start_host_listeners(&listener_stop_evt);

        let rx_queue_evt = rx_queue""",
        "crosvm vsock.rs start host listeners in Worker::run",
    )
    replace_once(
        vsock_path,
        """        // At this point, a request to stop this worker has been sent or an error has happened in""",
        """        let _ = listener_stop_evt.signal();
        for h in host_listener_handles {
            let _ = h.join();
        }

        // At this point, a request to stop this worker has been sent or an error has happened in""",
        "crosvm vsock.rs join host listeners on exit",
    )

    # 4. Unique EDID serial_id per scanout in devices/src/virtio/gpu/edid.rs
    edid_path = crosvm_root / "devices" / "src" / "virtio" / "gpu" / "edid.rs"
    replace_once(
        edid_path,
        """        populate_header(&mut edid);""",
        """        populate_header(&mut edid, info.serial_id);""",
        "crosvm edid.rs pass serial_id to populate_header",
    )
    replace_once(
        edid_path,
        """    width_millimeters: u16,
    height_millimeters: u16,
}

impl DisplayInfo {
    /// Only width, height and refresh rate are required for the graphics stack to work, so instead
    /// of pulling actual numbers from the system, we just use some typical values to populate other
    /// fields for now.
    pub fn new(params: &GpuDisplayParameters) -> Self {""",
        """    width_millimeters: u16,
    height_millimeters: u16,
    serial_id: u32,
}

impl DisplayInfo {
    /// Only width, height and refresh rate are required for the graphics stack to work, so instead
    /// of pulling actual numbers from the system, we just use some typical values to populate other
    /// fields for now.
    pub fn new(params: &GpuDisplayParameters) -> Self {
        Self::new_with_scanout_id(params, 0)
    }

    pub fn new_with_scanout_id(params: &GpuDisplayParameters, scanout_id: u32) -> Self {""",
        "crosvm edid.rs add DisplayInfo::new_with_scanout_id",
    )
    replace_once(
        edid_path,
        """            width_millimeters,
            height_millimeters,
        }
    }""",
        """            width_millimeters,
            height_millimeters,
            serial_id: scanout_id.saturating_add(1),
        }
    }""",
        "crosvm edid.rs set serial_id",
    )
    replace_once(
        edid_path,
        """fn populate_header(edid: &mut [u8]) {""",
        """fn populate_header(edid: &mut [u8], serial_id: u32) {""",
        "crosvm edid.rs populate_header signature",
    )
    replace_once(
        edid_path,
        """    let manufacture_product_id: u16 = 1;
    edid[10..12].copy_from_slice(&manufacture_product_id.to_le_bytes());

    let serial_id: u32 = 1;
    edid[12..16].copy_from_slice(&serial_id.to_le_bytes());""",
        """    let manufacture_product_id: u16 = 1;
    edid[10..12].copy_from_slice(&manufacture_product_id.to_le_bytes());

    edid[12..16].copy_from_slice(&serial_id.to_le_bytes());""",
        "crosvm edid.rs use per-scanout serial_id",
    )
    replace_once(
        edid_path,
        """fn populate_standard_timings(edid: &mut [u8]) -> VirtioGpuResult {
    let resolutions = [
        Resolution::new(1440, 900),
        Resolution::new(1600, 900),
        Resolution::new(800, 600),
        Resolution::new(1680, 1050),
        Resolution::new(1856, 1392),
        Resolution::new(1280, 1024),
        Resolution::new(1400, 1050),
        Resolution::new(1920, 1200),
    ];

    // Index 0 is horizontal pixels / 8 - 31
    // Index 1 is a combination of the refresh_rate - 60 (so we are setting to 0, for now) and two
    // bits for the aspect ratio.
    for (index, r) in resolutions.iter().enumerate() {
        edid[0x26 + (index * 2)] = (r.width / 8 - 31) as u8;
        let ar_bits = match r.get_aspect_ratio() {
            (8, 5) => 0x0,
            (4, 3) => 0x1,
            (5, 4) => 0x2,
            (16, 9) => 0x3,
            (x, y) => return Err(ErrEdid(format!("Unsupported aspect ratio: {x} {y}"))),
        };
        edid[0x27 + (index * 2)] = ar_bits;
    }
    Ok(OkNoData)
}""",
        """fn populate_standard_timings(edid: &mut [u8]) -> VirtioGpuResult {
    // Mark all 8 legacy standard timing slots unused (0x01, 0x01 per VESA E-EDID 1.4)
    // so DRM/HWC3 only sees the exact requested detailed timing mode and never falls back to 1920x1200.
    edid[0x26..0x36].fill(0x01);
    Ok(OkNoData)
}""",
        "crosvm edid.rs omit synthetic standard timings so only exact requested mode is advertised",
    )
    replace_once(
        edid_path,
        """    let htotal = info.width() + (info.horizontal_blanking as u32);
    let vtotal = info.height() + (info.vertical_blanking as u32);
    let mut clock: u16 = ((info.refresh_rate * htotal * vtotal) / 10000) as u16;
    // Round to nearest 10khz.
    clock = ((clock + 5) / 10) * 10;
    edid_block[0..2].copy_from_slice(&clock.to_le_bytes());""",
        """    let htotal = info.width() + (info.horizontal_blanking as u32);
    let vtotal = info.height() + (info.vertical_blanking as u32);
    let clock_u64 = ((info.refresh_rate as u64) * (htotal as u64) * (vtotal as u64)) / 10000;
    if clock_u64 > 65530 || info.width() > 4095 || info.height() > 4095 {
        // Mode exceeds 18-byte legacy DTD 16-bit pixel clock (e.g. 3840x2160@120Hz = 1166.88 MHz).
        // Emit a valid VESA Dummy Descriptor (tag 0x10) so DRM selects the 24-bit DisplayID Type I timing block.
        edid_block.fill(0);
        edid_block[3] = 0x10;
        return;
    }
    let mut clock: u16 = clock_u64 as u16;
    // Round to nearest 10khz.
    clock = ((clock + 5) / 10) * 10;
    edid_block[0..2].copy_from_slice(&clock.to_le_bytes());""",
        "crosvm edid.rs guard legacy 16-bit DTD clock overflow for 4K@120Hz",
    )
    replace_once(
        edid_path,
        """    let htotal = info.width() + (info.horizontal_blanking as u32);
    let vtotal = info.height() + (info.vertical_blanking as u32);
    let clock = info
        .refresh_rate
        .checked_mul(htotal)
        .and_then(|x| x.checked_mul(vtotal))
        .map(|x| x / 10000)""",
        """    let htotal = info.width() + (info.horizontal_blanking as u32);
    let vtotal = info.height() + (info.vertical_blanking as u32);
    let clock = (info.refresh_rate as u64)
        .checked_mul(htotal as u64)
        .and_then(|x| x.checked_mul(vtotal as u64))
        .map(|x| (x / 10000) as u32)""",
        "crosvm edid.rs use u64 pixel clock math in DisplayID Type I timing block",
    )
    vm_gpu_win_path = crosvm_root / "vm_control" / "src" / "sys" / "windows" / "gpu.rs"
    replace_once(
        vm_gpu_win_path,
        """    fn get_virtual_display_size(&self) -> (u32, u32) {
        self.get_virtual_display_size_4k_uhd(vm_control_product::is_4k_uhd_enabled())
    }""",
        """    fn get_virtual_display_size(&self) -> (u32, u32) {
        // Enable native 4K UHD (3840x2160) soft maximum for Windows WHP high-DPI displays.
        self.get_virtual_display_size_4k_uhd(true)
    }""",
        "crosvm vm_control windows gpu.rs enable native 4K UHD (3840x2160) soft maximum",
    )

    # 5. Multi-scanout zero-copy routing + dynamic resize/add/list helpers in virtio_gpu.rs
    vgpu_path = crosvm_root / "devices" / "src" / "virtio" / "gpu" / "virtio_gpu.rs"
    replace_once(
        vgpu_path,
        """pub fn to_rutabaga_descriptor(s: SafeDescriptor) -> RutabagaDescriptor {""",
        """#[cfg(windows)]
mod wsa_gfxstream_bridge {
    use std::sync::OnceLock;
    use winapi::um::libloaderapi::GetModuleHandleA;
    use winapi::um::libloaderapi::GetProcAddress;

    type BindFn = unsafe extern "C" fn(u32, u32);
    type SingleFn = unsafe extern "C" fn(u32);

    struct Fns {
        bind: Option<BindFn>,
        unbind: Option<SingleFn>,
        remove: Option<SingleFn>,
    }

    static FNS: OnceLock<Fns> = OnceLock::new();

    fn get_fns() -> &'static Fns {
        FNS.get_or_init(|| unsafe {
            let hmod = GetModuleHandleA(b"gfxstream_backend.dll\\0".as_ptr() as *const i8);
            if hmod.is_null() {
                return Fns { bind: None, unbind: None, remove: None };
            }
            let bind_p = GetProcAddress(hmod, b"gfxstream_wsa_bind_resource_scanout\\0".as_ptr() as *const i8);
            let unbind_p = GetProcAddress(hmod, b"gfxstream_wsa_unbind_resource\\0".as_ptr() as *const i8);
            let remove_p = GetProcAddress(hmod, b"gfxstream_wsa_remove_scanout\\0".as_ptr() as *const i8);
            Fns {
                bind: if bind_p.is_null() { None } else { Some(std::mem::transmute(bind_p)) },
                unbind: if unbind_p.is_null() { None } else { Some(std::mem::transmute(unbind_p)) },
                remove: if remove_p.is_null() { None } else { Some(std::mem::transmute(remove_p)) },
            }
        })
    }

    pub fn bind_resource_scanout(resource_id: u32, scanout_id: u32) {
        if let Some(f) = get_fns().bind {
            unsafe { f(resource_id, scanout_id); }
        }
    }

    pub fn unbind_resource(resource_id: u32) {
        if let Some(f) = get_fns().unbind {
            unsafe { f(resource_id); }
        }
    }

    pub fn remove_scanout(scanout_id: u32) {
        if let Some(f) = get_fns().remove {
            unsafe { f(scanout_id); }
        }
    }
}

pub fn to_rutabaga_descriptor(s: SafeDescriptor) -> RutabagaDescriptor {""",
        "crosvm virtio_gpu.rs add wsa_gfxstream_bridge",
    )
    replace_once(
        vgpu_path,
        """    /// Removes the specified displays from the device.
    fn remove_displays(&mut self, display_ids: Vec<u32>) -> GpuControlResult {
        for display_id in display_ids {
            if let Some(mut scanout) = self.scanouts.remove(&display_id) {
                scanout.release_surface(&self.display);
            } else {
                return GpuControlResult::NoSuchDisplay { display_id };
            }
        }

        self.scanouts_updated.store(true, Ordering::Relaxed);
        GpuControlResult::DisplaysUpdated
    }""",
        """    /// Connects one new display and returns its allocated scanout_id.
    pub fn add_display_returning_id(
        &mut self,
        display_params: DisplayParameters,
    ) -> std::result::Result<u32, String> {
        if self.scanouts.len() >= VIRTIO_GPU_MAX_SCANOUTS {
            return Err(format!("too many displays (max {})", VIRTIO_GPU_MAX_SCANOUTS));
        }
        let new_scanout_id = (0..VIRTIO_GPU_MAX_SCANOUTS as u32)
            .find(|id| !self.scanouts.contains_key(id))
            .ok_or_else(|| "no free scanout id".to_string())?;
        self.scanouts.insert(
            new_scanout_id,
            VirtioGpuScanout::new_primary(new_scanout_id, display_params),
        );
        self.scanouts_updated.store(true, Ordering::Relaxed);
        Ok(new_scanout_id)
    }

    /// Resizes an existing display in place and triggers VIRTIO_GPU_EVENT_DISPLAY.
    pub fn resize_display(
        &mut self,
        display_id: u32,
        width: u32,
        height: u32,
        dpi: u32,
        refresh_rate: u32,
    ) -> GpuControlResult {
        match self.scanouts.get_mut(&display_id) {
            Some(scanout) => {
                scanout.width = width;
                scanout.height = height;
                if let Some(params) = scanout.display_params.as_mut() {
                    params.mode = DisplayMode::Windowed(width, height);
                    if dpi > 0 {
                        params.dpi = (dpi, dpi);
                    }
                    if refresh_rate > 0 {
                        params.refresh_rate = refresh_rate;
                    }
                }
                self.scanouts_updated.store(true, Ordering::Relaxed);
                GpuControlResult::DisplaysUpdated
            }
            None => GpuControlResult::NoSuchDisplay { display_id },
        }
    }

    /// Returns `(scanout_id, width, height, dpi, refresh_rate)` for all active displays.
    pub fn list_display_summaries(&self) -> Vec<(u32, u32, u32, u32, u32)> {
        self.scanouts
            .iter()
            .map(|(id, scanout)| {
                let (dpi, rr) = scanout
                    .display_params
                    .as_ref()
                    .map(|p| (p.horizontal_dpi(), p.refresh_rate))
                    .unwrap_or((320, 60));
                (*id, scanout.width, scanout.height, dpi, rr)
            })
            .collect()
    }

    /// Removes the specified displays from the device.
    fn remove_displays(&mut self, display_ids: Vec<u32>) -> GpuControlResult {
        for display_id in display_ids {
            if let Some(mut scanout) = self.scanouts.remove(&display_id) {
                scanout.release_surface(&self.display);
                #[cfg(windows)]
                wsa_gfxstream_bridge::remove_scanout(display_id);
            } else {
                return GpuControlResult::NoSuchDisplay { display_id };
            }
        }

        self.scanouts_updated.store(true, Ordering::Relaxed);
        GpuControlResult::DisplaysUpdated
    }""",
        "crosvm virtio_gpu.rs add dynamic display helpers and remove_scanout notify",
    )
    replace_once(
        vgpu_path,
        """        #[cfg(windows)]
        match self.rutabaga.resource_flush(resource_id) {""",
        """        #[cfg(windows)]
        {
            if let Some(nz) = NonZeroU32::new(resource_id) {
                for (&scanout_id, scanout) in self.scanouts.iter() {
                    if scanout.resource_id == Some(nz) {
                        wsa_gfxstream_bridge::bind_resource_scanout(resource_id, scanout_id);
                        break;
                    }
                }
            }
        }

        #[cfg(windows)]
        match self.rutabaga.resource_flush(resource_id) {""",
        "crosvm virtio_gpu.rs bind resource scanout before flush",
    )
    replace_once(
        vgpu_path,
        """        self.rutabaga.unref_resource(resource_id)?;
        Ok(OkNoData)""",
        """        #[cfg(windows)]
        wsa_gfxstream_bridge::unbind_resource(resource_id);
        self.rutabaga.unref_resource(resource_id)?;
        Ok(OkNoData)""",
        "crosvm virtio_gpu.rs unbind resource on unref",
    )
    replace_once(
        vgpu_path,
        """            Some(scanout) => {
                // Primary scanouts should always have display params.
                let params = scanout.display_params.as_ref().unwrap();
                DisplayInfo::new(params)
            }""",
        """            Some(scanout) => {
                // Primary scanouts should always have display params.
                let params = scanout.display_params.as_ref().unwrap();
                DisplayInfo::new_with_scanout_id(params, scanout_id)
            }""",
        "crosvm virtio_gpu.rs pass scanout_id into DisplayInfo EDID",
    )
    replace_once(
        vgpu_path,
        """                    .map_or((0, 0, false), |scanout| {
                        (scanout.width, scanout.height, true)
                    })""",
        """                    .map_or((0, 0, false), |scanout| {
                        // Always derive GET_DISPLAY_INFO from display_params (matching GET_EDID)
                        // so an in-flight old-size SET_SCANOUT rect during resize cannot shrink
                        // GET_DISPLAY_INFO below the new EDID mode and cause DRM to filter it out.
                        let (w, h) = scanout
                            .display_params
                            .as_ref()
                            .map(|p| p.get_virtual_display_size())
                            .unwrap_or((scanout.width, scanout.height));
                        (w, h, true)
                    })""",
        "crosvm virtio_gpu.rs keep display_info consistent with display_params EDID during resize",
    )
    replace_once(
        vgpu_path,
        """        scanout.resource_id = Some(resource_id);

        Ok(OkNoData)""",
        """        #[cfg(windows)]
        if matches!(scanout_type, SurfaceType::Scanout) {
            wsa_gfxstream_bridge::bind_resource_scanout(resource_id.get(), scanout_id);
        }
        scanout.resource_id = Some(resource_id);

        Ok(OkNoData)""",
        "crosvm virtio_gpu.rs bind resource scanout in update_scanout_resource",
    )

    # 6. Expose WSA_DISPLAY_CTRL_PIPE JSON-lines display hotplug/resize control in BOTH
    #    gpu/mod.rs (single-process Frontend helper) AND vhost_user_backend/gpu/sys/windows.rs (run-mp)
    gpu_mod_path = crosvm_root / "devices" / "src" / "virtio" / "gpu" / "mod.rs"
    replace_once(
        gpu_mod_path,
        """    pub fn process_gpu_control_command(&mut self, cmd: GpuControlCommand) -> GpuControlResult {
        self.virtio_gpu.process_gpu_control_command(cmd)
    }""",
        """    pub fn process_gpu_control_command(&mut self, cmd: GpuControlCommand) -> GpuControlResult {
        self.virtio_gpu.process_gpu_control_command(cmd)
    }

    #[cfg(windows)]
    pub fn handle_wsa_display_ctrl_json(&mut self, json_line: &str) -> (String, bool) {
        let mut needs_config_interrupt = false;
        let reply = match serde_json::from_str::<serde_json::Value>(json_line) {
            Ok(v) => {
                let cmd = v.get("cmd").and_then(|c| c.as_str()).unwrap_or("");
                match cmd {
                    "add" => {
                        let width = v.get("width").and_then(|x| x.as_u64()).unwrap_or(960) as u32;
                        let height = v.get("height").and_then(|x| x.as_u64()).unwrap_or(640) as u32;
                        let dpi = v.get("dpi").and_then(|x| x.as_u64()).unwrap_or(160) as u32;
                        let refresh_rate = v.get("refresh_rate").and_then(|x| x.as_u64()).unwrap_or(60) as u32;
                        let hidden = v.get("hidden").and_then(|x| x.as_bool()).unwrap_or(true);
                        let params = vm_control::gpu::DisplayParameters::new(
                            vm_control::gpu::DisplayMode::Windowed(width, height),
                            hidden,
                            refresh_rate,
                            dpi,
                            dpi,
                        );
                        match self.virtio_gpu.add_display_returning_id(params) {
                            Ok(scanout_id) => {
                                needs_config_interrupt = true;
                                serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                            }
                            Err(err) => serde_json::json!({"ok": false, "error": err}).to_string(),
                        }
                    }
                    "resize" => {
                        let scanout_id = v.get("scanout_id").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                        let width = v.get("width").and_then(|x| x.as_u64()).unwrap_or(960) as u32;
                        let height = v.get("height").and_then(|x| x.as_u64()).unwrap_or(640) as u32;
                        let dpi = v.get("dpi").and_then(|x| x.as_u64()).unwrap_or(160) as u32;
                        let refresh_rate = v.get("refresh_rate").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                        match self.virtio_gpu.resize_display(scanout_id, width, height, dpi, refresh_rate) {
                            GpuControlResult::DisplaysUpdated => {
                                needs_config_interrupt = true;
                                serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                            }
                            other => serde_json::json!({"ok": false, "error": format!("{}", other)}).to_string(),
                        }
                    }
                    "remove" => {
                        let scanout_id = v.get("scanout_id").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                        match self.virtio_gpu.process_gpu_control_command(
                            GpuControlCommand::RemoveDisplays { display_ids: vec![scanout_id] }
                        ) {
                            GpuControlResult::DisplaysUpdated => {
                                needs_config_interrupt = true;
                                serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                            }
                            other => serde_json::json!({"ok": false, "error": format!("{}", other)}).to_string(),
                        }
                    }
                    "list" => {
                        let displays: Vec<serde_json::Value> = self
                            .virtio_gpu
                            .list_display_summaries()
                            .into_iter()
                            .map(|(id, w, h, dpi, rr)| serde_json::json!({
                                "scanout_id": id,
                                "width": w,
                                "height": h,
                                "dpi": dpi,
                                "refresh_rate": rr,
                            }))
                            .collect();
                        serde_json::json!({"ok": true, "displays": displays}).to_string()
                    }
                    other => serde_json::json!({"ok": false, "error": format!("unknown cmd: {}", other)}).to_string(),
                }
            }
            Err(e) => serde_json::json!({"ok": false, "error": format!("invalid json: {}", e)}).to_string(),
        };
        (reply, needs_config_interrupt)
    }""",
        "crosvm gpu/mod.rs add Frontend::handle_wsa_display_ctrl_json",
    )
    vugpu_win_path = crosvm_root / "devices" / "src" / "virtio" / "vhost_user_backend" / "gpu" / "sys" / "windows.rs"
    replace_once(
        vugpu_win_path,
        """async fn run_gpu_control_command_handler(""",
        """struct WsaDisplayCtrlReq {
    json_line: String,
    resp_tx: std::sync::mpsc::Sender<String>,
}

async fn run_wsa_display_ctrl_handler(
    wsa_evt: EventAsync,
    req_rx: std::sync::mpsc::Receiver<WsaDisplayCtrlReq>,
    state: Rc<RefCell<gpu::Frontend>>,
    interrupt: Interrupt,
) {
    loop {
        if let Err(e) = wsa_evt.next_val().await {
            error!("WSA display ctrl event failed: {:?}", e);
            break;
        }
        while let Ok(req) = req_rx.try_recv() {
            let (reply, changed) = state
                .borrow_mut()
                .handle_wsa_display_ctrl_json(&req.json_line);
            if changed {
                info!("WSA display ctrl: signaling display config change");
                interrupt.signal_config_changed();
            }
            let _ = req.resp_tx.send(reply);
        }
    }
}

async fn run_gpu_control_command_handler(""",
        "crosvm vhost_user_backend/gpu/sys/windows.rs add run_wsa_display_ctrl_handler",
    )
    replace_once(
        vugpu_win_path,
        """        let task = self.ex.spawn_local(run_gpu_control_command_handler(
            AsyncTube::new(
                &self.ex,
                self.gpu
                    .borrow_mut()
                    .gpu_control_tube
                    .take()
                    .expect("gpu control tube must exist"),
            )
            .expect("gpu control tube creation"),
            state,
            interrupt,
        ));
        self.platform_worker_tx
            .unbounded_send(task)
            .context("sending the run_gpu_control_command_handler task")?;

        Ok(())""",
        """        let task = self.ex.spawn_local(run_gpu_control_command_handler(
            AsyncTube::new(
                &self.ex,
                self.gpu
                    .borrow_mut()
                    .gpu_control_tube
                    .take()
                    .expect("gpu control tube must exist"),
            )
            .expect("gpu control tube creation"),
            state.clone(),
            interrupt.clone(),
        ));
        self.platform_worker_tx
            .unbounded_send(task)
            .context("sending the run_gpu_control_command_handler task")?;

        if let Ok(pipe_name) = std::env::var("WSA_DISPLAY_CTRL_PIPE") {
            if !pipe_name.trim().is_empty() {
                let evt = Event::new().context("failed to create wsa display ctrl event")?;
                let evt_clone = evt.try_clone().context("failed to clone wsa display ctrl event")?;
                let (req_tx, req_rx) = std::sync::mpsc::channel::<WsaDisplayCtrlReq>();
                info!("vhost-user gpu: starting WSA_DISPLAY_CTRL_PIPE server on {}", pipe_name);
                std::thread::spawn(move || {
                    use std::io::BufRead;
                    use std::io::Write;
                    loop {
                        let pipe = match base::named_pipes::create_multi_instance_server_pipe(
                            &pipe_name,
                            &base::named_pipes::FramingMode::Byte,
                            &base::named_pipes::BlockingMode::Wait,
                            0,
                            64 * 1024,
                            false,
                        ) {
                            Ok(p) => p,
                            Err(e) => {
                                error!("wsa_display_ctrl pipe create failed: {}", e);
                                std::thread::sleep(std::time::Duration::from_millis(200));
                                continue;
                            }
                        };
                        if let Err(e) = pipe.wait_for_client_connection() {
                            error!("wsa_display_ctrl wait_for_client_connection failed: {}", e);
                            continue;
                        }
                        let mut writer = match pipe.try_clone() {
                            Ok(p) => p,
                            Err(_) => continue,
                        };
                        let mut reader = std::io::BufReader::new(pipe);
                        let mut line = String::new();
                        while let Ok(n) = reader.read_line(&mut line) {
                            if n == 0 {
                                break;
                            }
                            let trimmed = line.trim().to_string();
                            line.clear();
                            if trimmed.is_empty() {
                                continue;
                            }
                            let (resp_tx, resp_rx) = std::sync::mpsc::channel::<String>();
                            if req_tx.send(WsaDisplayCtrlReq { json_line: trimmed, resp_tx }).is_err() {
                                return;
                            }
                            let _ = evt_clone.signal();
                            let reply = resp_rx
                                .recv()
                                .unwrap_or_else(|_| r#"{"ok":false,"error":"worker_stopped"}"#.to_string());
                            if writeln!(writer, "{}", reply).is_err() {
                                break;
                            }
                        }
                    }
                });
                let wsa_evt = EventAsync::new(evt, &self.ex)
                    .context("failed to wrap wsa display ctrl event in EventAsync")?;
                let wsa_task = self.ex.spawn_local(run_wsa_display_ctrl_handler(
                    wsa_evt,
                    req_rx,
                    state,
                    interrupt,
                ));
                self.platform_worker_tx
                    .unbounded_send(wsa_task)
                    .context("sending run_wsa_display_ctrl_handler task")?;
            }
        }

        Ok(())""",
        "crosvm vhost_user_backend/gpu/sys/windows.rs start WSA_DISPLAY_CTRL_PIPE worker",
    )
    replace_once(
        gpu_mod_path,
        """    VirtioGpuPoll,
    #[cfg(windows)]
    DisplayDescriptorRequest,
}""",
        """    VirtioGpuPoll,
    #[cfg(windows)]
    DisplayDescriptorRequest,
    #[cfg(windows)]
    WsaDisplayCtrl,
}

#[cfg(windows)]
struct WsaDisplayCtrlReq {
    json_line: String,
    resp_tx: mpsc::Sender<String>,
}""",
        "crosvm gpu/mod.rs add WsaDisplayCtrl token and request struct",
    )
    replace_once(
        gpu_mod_path,
        """        self.resource_bridges
            .add_to_wait_context(&mut event_manager.wait_ctx);""",
        """        #[cfg(windows)]
        let wsa_display_ctrl: Option<(Event, mpsc::Receiver<WsaDisplayCtrlReq>)> =
            match std::env::var("WSA_DISPLAY_CTRL_PIPE") {
                Ok(pipe_name) if !pipe_name.trim().is_empty() => {
                    let evt = Event::new().context("failed to create wsa display ctrl event")?;
                    let evt_clone = evt.try_clone().context("failed to clone wsa display ctrl event")?;
                    let (req_tx, req_rx) = mpsc::channel::<WsaDisplayCtrlReq>();
                    info!("virtio-gpu: starting WSA_DISPLAY_CTRL_PIPE server on {}", pipe_name);
                    std::thread::spawn(move || {
                        use std::io::BufRead;
                        use std::io::Write;
                        loop {
                            let mut pipe = match base::named_pipes::create_multi_instance_server_pipe(
                                &pipe_name,
                                &base::named_pipes::FramingMode::Byte,
                                &base::named_pipes::BlockingMode::Wait,
                                0,
                                64 * 1024,
                                false,
                            ) {
                                Ok(p) => p,
                                Err(e) => {
                                    error!("wsa_display_ctrl pipe create failed: {}", e);
                                    std::thread::sleep(std::time::Duration::from_millis(200));
                                    continue;
                                }
                            };
                            if let Err(e) = pipe.wait_for_client_connection() {
                                error!("wsa_display_ctrl wait_for_client_connection failed: {}", e);
                                continue;
                            }
                            let pipe_writer = match pipe.try_clone() {
                                Ok(p) => p,
                                Err(_) => continue,
                            };
                            let mut writer = pipe_writer;
                            let mut reader = std::io::BufReader::new(pipe);
                            let mut line = String::new();
                            while let Ok(n) = reader.read_line(&mut line) {
                                if n == 0 {
                                    break;
                                }
                                let trimmed = line.trim().to_string();
                                line.clear();
                                if trimmed.is_empty() {
                                    continue;
                                }
                                let (resp_tx, resp_rx) = mpsc::channel::<String>();
                                if req_tx.send(WsaDisplayCtrlReq { json_line: trimmed, resp_tx }).is_err() {
                                    return;
                                }
                                let _ = evt_clone.signal();
                                let reply = resp_rx
                                    .recv()
                                    .unwrap_or_else(|_| r#"{"ok":false,"error":"worker_stopped"}"#.to_string());
                                if writeln!(writer, "{}", reply).is_err() {
                                    break;
                                }
                            }
                        }
                    });
                    Some((evt, req_rx))
                }
                _ => None,
            };
        #[cfg(windows)]
        if let Some((ref evt, _)) = wsa_display_ctrl {
            event_manager
                .add(evt, WorkerToken::WsaDisplayCtrl)
                .context("failed adding wsa display ctrl event to WaitContext")?;
        }

        self.resource_bridges
            .add_to_wait_context(&mut event_manager.wait_ctx);""",
        "crosvm gpu/mod.rs start WSA_DISPLAY_CTRL_PIPE listener",
    )
    replace_once(
        gpu_mod_path,
        """                    WorkerToken::GpuControl => {""",
        """                    #[cfg(windows)]
                    WorkerToken::WsaDisplayCtrl => {
                        if let Some((ref evt, ref req_rx)) = wsa_display_ctrl {
                            let _ = evt.wait();
                            while let Ok(req) = req_rx.try_recv() {
                                let reply = match serde_json::from_str::<serde_json::Value>(&req.json_line) {
                                    Ok(v) => {
                                        let cmd = v.get("cmd").and_then(|c| c.as_str()).unwrap_or("");
                                        match cmd {
                                            "add" => {
                                                let width = v.get("width").and_then(|x| x.as_u64()).unwrap_or(960) as u32;
                                                let height = v.get("height").and_then(|x| x.as_u64()).unwrap_or(640) as u32;
                                                let dpi = v.get("dpi").and_then(|x| x.as_u64()).unwrap_or(160) as u32;
                                                let refresh_rate = v.get("refresh_rate").and_then(|x| x.as_u64()).unwrap_or(60) as u32;
                                                let hidden = v.get("hidden").and_then(|x| x.as_bool()).unwrap_or(true);
                                                let params = vm_control::gpu::DisplayParameters::new(
                                                    vm_control::gpu::DisplayMode::Windowed(width, height),
                                                    hidden,
                                                    refresh_rate,
                                                    dpi,
                                                    dpi,
                                                );
                                                match self.state.virtio_gpu.add_display_returning_id(params) {
                                                    Ok(scanout_id) => {
                                                        needs_config_interrupt = true;
                                                        serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                                                    }
                                                    Err(err) => serde_json::json!({"ok": false, "error": err}).to_string(),
                                                }
                                            }
                                            "resize" => {
                                                let scanout_id = v.get("scanout_id").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                                                let width = v.get("width").and_then(|x| x.as_u64()).unwrap_or(960) as u32;
                                                let height = v.get("height").and_then(|x| x.as_u64()).unwrap_or(640) as u32;
                                                let dpi = v.get("dpi").and_then(|x| x.as_u64()).unwrap_or(160) as u32;
                                                let refresh_rate = v.get("refresh_rate").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                                                match self.state.virtio_gpu.resize_display(scanout_id, width, height, dpi, refresh_rate) {
                                                    GpuControlResult::DisplaysUpdated => {
                                                        needs_config_interrupt = true;
                                                        serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                                                    }
                                                    other => serde_json::json!({"ok": false, "error": format!("{}", other)}).to_string(),
                                                }
                                            }
                                            "remove" => {
                                                let scanout_id = v.get("scanout_id").and_then(|x| x.as_u64()).unwrap_or(0) as u32;
                                                match self.state.virtio_gpu.process_gpu_control_command(
                                                    GpuControlCommand::RemoveDisplays { display_ids: vec![scanout_id] }
                                                ) {
                                                    GpuControlResult::DisplaysUpdated => {
                                                        needs_config_interrupt = true;
                                                        serde_json::json!({"ok": true, "scanout_id": scanout_id}).to_string()
                                                    }
                                                    other => serde_json::json!({"ok": false, "error": format!("{}", other)}).to_string(),
                                                }
                                            }
                                            "list" => {
                                                let displays: Vec<serde_json::Value> = self
                                                    .state
                                                    .virtio_gpu
                                                    .list_display_summaries()
                                                    .into_iter()
                                                    .map(|(id, w, h, dpi, rr)| serde_json::json!({
                                                        "scanout_id": id,
                                                        "width": w,
                                                        "height": h,
                                                        "dpi": dpi,
                                                        "refresh_rate": rr,
                                                    }))
                                                    .collect();
                                                serde_json::json!({"ok": true, "displays": displays}).to_string()
                                            }
                                            other => serde_json::json!({"ok": false, "error": format!("unknown cmd: {}", other)}).to_string(),
                                        }
                                    }
                                    Err(e) => serde_json::json!({"ok": false, "error": format!("invalid json: {}", e)}).to_string(),
                                };
                                let _ = req.resp_tx.send(reply);
                            }
                        }
                    }
                    WorkerToken::GpuControl => {""",
        "crosvm gpu/mod.rs handle WsaDisplayCtrl events",
    )

    # 7. Prevent Windows virtio-input busy loop & GB-scale log spam when a hidden/closed pipe returns ERROR_NO_DATA/BROKEN_PIPE
    input_mod = crosvm_root / "devices" / "src" / "virtio" / "input" / "mod.rs"
    replace_once(
        input_mod,
        """                    Token::InputEventsAvailable => match self.event_source.receive_events() {
                        Err(e) => error!("error receiving events: {}", e),
                        Ok(_cnt) => eventq_needs_interrupt |= self.send_events(),
                    },""",
        """                    Token::InputEventsAvailable => match self.event_source.receive_events() {
                        Err(e) => {
                            warn!("input event source for '{}' disconnected ({}); detaching", self.name, e);
                            let _ = wait_ctx.delete(&self.event_source);
                        }
                        Ok(_cnt) => eventq_needs_interrupt |= self.send_events(),
                    },""",
        "crosvm virtio-input detach disconnected event source on Windows",
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", required=True, help="Directory containing exported crosvm/ and gfxstream/")
    args = parser.parse_args()

    src_root = Path(args.src_root).resolve()
    repo_whp_dir = Path(__file__).resolve().parent

    gfx_root = src_root / "gfxstream"
    crosvm_root = src_root / "crosvm"
    if not (gfx_root / "CMakeLists.txt").is_file():
        raise SystemExit(f"Invalid gfxstream root: {gfx_root}")
    if not (crosvm_root / "Cargo.toml").is_file():
        raise SystemExit(f"Invalid crosvm root: {crosvm_root}")

    patch_gfxstream(gfx_root, repo_whp_dir)
    patch_crosvm(crosvm_root)
    print("DONE  all WHP host patches applied cleanly.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
