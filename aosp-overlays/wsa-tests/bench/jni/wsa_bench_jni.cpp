#define VK_NO_PROTOTYPES
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "wsa_bench_core.h"

#define BENCH_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "WsaBench", __VA_ARGS__)
#define BENCH_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "WsaBench", __VA_ARGS__)

namespace {

double ReadSelfVmRssMb() {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            unsigned long kb = 0;
            if (std::sscanf(line.c_str() + 6, "%lu", &kb) == 1) {
                return static_cast<double>(kb) / 1024.0;
            }
        }
    }
    return 0.0;
}

bool IsNativeBridgeLoadedInSelf() {
    std::ifstream in("/proc/self/maps");
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("libndk_translation") != std::string::npos ||
            line.find("libberberis") != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Dynamic NDK Vulkan + AHardwareBuffer loader (works identically on x86_64 &
// arm64-v8a NativeBridge -> libndk_translation_proxy_libvulkan.so -> ranchu)
// ---------------------------------------------------------------------------
std::string ProbeVulkanHardwareJson() {
    void* vk_lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!vk_lib) {
        return "{\"ok\":false,\"error\":\"dlopen_libvulkan_failed\"}";
    }
    void* nw_lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (!nw_lib) {
        nw_lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    }

    auto pfn_get_inst_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(vk_lib, "vkGetInstanceProcAddr"));
    auto pfn_create_inst = pfn_get_inst_proc
        ? reinterpret_cast<PFN_vkCreateInstance>(pfn_get_inst_proc(VK_NULL_HANDLE, "vkCreateInstance"))
        : nullptr;
    if (!pfn_create_inst) {
        dlclose(vk_lib);
        if (nw_lib) dlclose(nw_lib);
        return "{\"ok\":false,\"error\":\"missing_vkCreateInstance\"}";
    }

    using PfnAhbAllocate = int (*)(const AHardwareBuffer_Desc*, AHardwareBuffer**);
    using PfnAhbRelease = void (*)(AHardwareBuffer*);
    auto pfn_ahb_alloc = nw_lib ? reinterpret_cast<PfnAhbAllocate>(dlsym(nw_lib, "AHardwareBuffer_allocate")) : nullptr;
    auto pfn_ahb_rel = nw_lib ? reinterpret_cast<PfnAhbRelease>(dlsym(nw_lib, "AHardwareBuffer_release")) : nullptr;

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "WsaBench";
    app.applicationVersion = 1;
    app.pEngineName = "wsa_bench";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance instance = VK_NULL_HANDLE;
    VkResult res = pfn_create_inst(&ici, nullptr, &instance);
    if (res != VK_SUCCESS || instance == VK_NULL_HANDLE) {
        dlclose(vk_lib);
        if (nw_lib) dlclose(nw_lib);
        char err[128];
        std::snprintf(err, sizeof(err), "{\"ok\":false,\"error\":\"vkCreateInstance=%d\"}", static_cast<int>(res));
        return err;
    }

    auto pfn_destroy_inst = reinterpret_cast<PFN_vkDestroyInstance>(pfn_get_inst_proc(instance, "vkDestroyInstance"));
    auto pfn_enum_devs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(pfn_get_inst_proc(instance, "vkEnumeratePhysicalDevices"));
    auto pfn_get_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(pfn_get_inst_proc(instance, "vkGetPhysicalDeviceProperties"));
    auto pfn_get_qfs = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(pfn_get_inst_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto pfn_enum_exts = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(pfn_get_inst_proc(instance, "vkEnumerateDeviceExtensionProperties"));
    auto pfn_create_dev = reinterpret_cast<PFN_vkCreateDevice>(pfn_get_inst_proc(instance, "vkCreateDevice"));
    auto pfn_get_dev_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(pfn_get_inst_proc(instance, "vkGetDeviceProcAddr"));

    auto cleanup_libs = [&]() {
        if (pfn_destroy_inst && instance != VK_NULL_HANDLE) {
            pfn_destroy_inst(instance, nullptr);
        }
        dlclose(vk_lib);
        if (nw_lib) dlclose(nw_lib);
    };

    uint32_t dev_count = 0;
    res = pfn_enum_devs ? pfn_enum_devs(instance, &dev_count, nullptr) : VK_ERROR_INITIALIZATION_FAILED;
    if (res != VK_SUCCESS || dev_count == 0) {
        cleanup_libs();
        return "{\"ok\":false,\"error\":\"no_physical_devices\"}";
    }

    std::vector<VkPhysicalDevice> devs(dev_count);
    pfn_enum_devs(instance, &dev_count, devs.data());

    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties chosen_props{};
    uint32_t graphics_qf = UINT32_MAX;

    for (VkPhysicalDevice pd : devs) {
        VkPhysicalDeviceProperties props{};
        pfn_get_props(pd, &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            continue;
        }
        uint32_t qf_count = 0;
        pfn_get_qfs(pd, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        pfn_get_qfs(pd, &qf_count, qfs.data());
        for (uint32_t q = 0; q < qf_count; ++q) {
            if (qfs[q].queueCount > 0 && (qfs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                chosen = pd;
                chosen_props = props;
                graphics_qf = q;
                break;
            }
        }
        if (chosen != VK_NULL_HANDLE) {
            break;
        }
    }

    if (chosen == VK_NULL_HANDLE) {
        cleanup_libs();
        return "{\"ok\":false,\"error\":\"no_hardware_gpu_device\"}";
    }

    uint32_t ext_count = 0;
    pfn_enum_exts(chosen, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> exts(ext_count);
    pfn_enum_exts(chosen, nullptr, &ext_count, exts.data());
    bool has_ahb = false;
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) == 0) {
            has_ahb = true;
            break;
        }
    }

    bool ahb_import_ok = false;
    if (has_ahb && pfn_create_dev && pfn_get_dev_proc && pfn_ahb_alloc && pfn_ahb_rel) {
        const float prio = 1.0f;
        const char* enabled_exts[] = {
            VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
            VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
            VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
            VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME,
            VK_KHR_MAINTENANCE1_EXTENSION_NAME,
            "VK_KHR_bind_memory2",
            "VK_KHR_get_memory_requirements2",
        };
        std::vector<const char*> active_exts;
        for (const char* req : enabled_exts) {
            for (const auto& avail : exts) {
                if (std::strcmp(req, avail.extensionName) == 0) {
                    active_exts.push_back(req);
                    break;
                }
            }
        }

        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = graphics_qf;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<uint32_t>(active_exts.size());
        dci.ppEnabledExtensionNames = active_exts.data();

        VkDevice device = VK_NULL_HANDLE;
        if (pfn_create_dev(chosen, &dci, nullptr, &device) == VK_SUCCESS && device != VK_NULL_HANDLE) {
            auto pfn_ahb_props = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
                pfn_get_dev_proc(device, "vkGetAndroidHardwareBufferPropertiesANDROID"));
            auto pfn_destroy_dev = reinterpret_cast<PFN_vkDestroyDevice>(
                pfn_get_dev_proc(device, "vkDestroyDevice"));
            AHardwareBuffer_Desc desc{};
            desc.width = 64;
            desc.height = 64;
            desc.layers = 1;
            desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
            desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
            AHardwareBuffer* ahb = nullptr;
            if (pfn_ahb_props && pfn_ahb_alloc(&desc, &ahb) == 0 && ahb != nullptr) {
                VkAndroidHardwareBufferPropertiesANDROID ahb_props{};
                ahb_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
                if (pfn_ahb_props(device, ahb, &ahb_props) == VK_SUCCESS && ahb_props.allocationSize > 0) {
                    ahb_import_ok = true;
                }
                pfn_ahb_rel(ahb);
            }
            if (pfn_destroy_dev) {
                pfn_destroy_dev(device, nullptr);
            }
        }
    }

    cleanup_libs();

    std::ostringstream oss;
    oss << "{\"ok\":" << ((has_ahb && ahb_import_ok) ? "true" : "false")
        << ",\"arch\":\"" << WSA_BENCH_ARCH_NAME << "\""
        << ",\"device_name\":\"" << EscapeJsonString(chosen_props.deviceName) << "\""
        << ",\"vendor_id\":" << chosen_props.vendorID
        << ",\"device_type\":" << static_cast<int>(chosen_props.deviceType)
        << ",\"ahb_ext\":" << (has_ahb ? "true" : "false")
        << ",\"ahb_props_ok\":" << (ahb_import_ok ? "true" : "false") << "}";
    return oss.str();
}

// ---------------------------------------------------------------------------
// Dynamic NDK OpenGL ES 3.0 dispatch table + Shared 27-Cube 3D Scene State
// ---------------------------------------------------------------------------
struct Gles3Api {
    void* handle = nullptr;
    const GLubyte* (*GetString)(GLenum) = nullptr;
    GLuint (*CreateShader)(GLenum) = nullptr;
    void (*ShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*) = nullptr;
    void (*CompileShader)(GLuint) = nullptr;
    void (*GetShaderiv)(GLuint, GLenum, GLint*) = nullptr;
    void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*) = nullptr;
    void (*DeleteShader)(GLuint) = nullptr;
    GLuint (*CreateProgram)() = nullptr;
    void (*AttachShader)(GLuint, GLuint) = nullptr;
    void (*LinkProgram)(GLuint) = nullptr;
    GLint (*GetUniformLocation)(GLuint, const GLchar*) = nullptr;
    void (*GenVertexArrays)(GLsizei, GLuint*) = nullptr;
    void (*BindVertexArray)(GLuint) = nullptr;
    void (*GenBuffers)(GLsizei, GLuint*) = nullptr;
    void (*BindBuffer)(GLenum, GLuint) = nullptr;
    void (*BufferData)(GLenum, GLsizeiptr, const void*, GLenum) = nullptr;
    void (*EnableVertexAttribArray)(GLuint) = nullptr;
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*) = nullptr;
    void (*Enable)(GLenum) = nullptr;
    void (*DepthFunc)(GLenum) = nullptr;
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei) = nullptr;
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = nullptr;
    void (*Clear)(GLbitfield) = nullptr;
    void (*UseProgram)(GLuint) = nullptr;
    void (*UniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*) = nullptr;
    void (*Uniform1f)(GLint, GLfloat) = nullptr;
    void (*Uniform3f)(GLint, GLfloat, GLfloat, GLfloat) = nullptr;
    void (*DrawArrays)(GLenum, GLint, GLsizei) = nullptr;

    bool Load() {
        if (handle && DrawArrays) {
            return true;
        }
        handle = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            handle = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!handle) {
            return false;
        }
        auto sym = [&](const char* name) { return dlsym(handle, name); };
        GetString = reinterpret_cast<decltype(GetString)>(sym("glGetString"));
        CreateShader = reinterpret_cast<decltype(CreateShader)>(sym("glCreateShader"));
        ShaderSource = reinterpret_cast<decltype(ShaderSource)>(sym("glShaderSource"));
        CompileShader = reinterpret_cast<decltype(CompileShader)>(sym("glCompileShader"));
        GetShaderiv = reinterpret_cast<decltype(GetShaderiv)>(sym("glGetShaderiv"));
        GetShaderInfoLog = reinterpret_cast<decltype(GetShaderInfoLog)>(sym("glGetShaderInfoLog"));
        DeleteShader = reinterpret_cast<decltype(DeleteShader)>(sym("glDeleteShader"));
        CreateProgram = reinterpret_cast<decltype(CreateProgram)>(sym("glCreateProgram"));
        AttachShader = reinterpret_cast<decltype(AttachShader)>(sym("glAttachShader"));
        LinkProgram = reinterpret_cast<decltype(LinkProgram)>(sym("glLinkProgram"));
        GetUniformLocation = reinterpret_cast<decltype(GetUniformLocation)>(sym("glGetUniformLocation"));
        GenVertexArrays = reinterpret_cast<decltype(GenVertexArrays)>(sym("glGenVertexArrays"));
        BindVertexArray = reinterpret_cast<decltype(BindVertexArray)>(sym("glBindVertexArray"));
        GenBuffers = reinterpret_cast<decltype(GenBuffers)>(sym("glGenBuffers"));
        BindBuffer = reinterpret_cast<decltype(BindBuffer)>(sym("glBindBuffer"));
        BufferData = reinterpret_cast<decltype(BufferData)>(sym("glBufferData"));
        EnableVertexAttribArray = reinterpret_cast<decltype(EnableVertexAttribArray)>(sym("glEnableVertexAttribArray"));
        VertexAttribPointer = reinterpret_cast<decltype(VertexAttribPointer)>(sym("glVertexAttribPointer"));
        Enable = reinterpret_cast<decltype(Enable)>(sym("glEnable"));
        DepthFunc = reinterpret_cast<decltype(DepthFunc)>(sym("glDepthFunc"));
        Viewport = reinterpret_cast<decltype(Viewport)>(sym("glViewport"));
        ClearColor = reinterpret_cast<decltype(ClearColor)>(sym("glClearColor"));
        Clear = reinterpret_cast<decltype(Clear)>(sym("glClear"));
        UseProgram = reinterpret_cast<decltype(UseProgram)>(sym("glUseProgram"));
        UniformMatrix4fv = reinterpret_cast<decltype(UniformMatrix4fv)>(sym("glUniformMatrix4fv"));
        Uniform1f = reinterpret_cast<decltype(Uniform1f)>(sym("glUniform1f"));
        Uniform3f = reinterpret_cast<decltype(Uniform3f)>(sym("glUniform3f"));
        DrawArrays = reinterpret_cast<decltype(DrawArrays)>(sym("glDrawArrays"));
        return GetString && CreateProgram && GenVertexArrays && DrawArrays;
    }
};

struct GlBenchState {
    Gles3Api api;
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLsizei vertex_count = 0;
    GLint loc_mvp = -1;
    GLint loc_model = -1;
    GLint loc_time = -1;
    GLint loc_tint = -1;
    int width = 1280;
    int height = 720;
    std::string renderer;
    std::string vendor;
    std::string version;
};

GlBenchState g_gl;

static constexpr const char* kGles3Vs =
    "#version 300 es\n"
    "uniform mat4 uMvp;\n"
    "uniform mat4 uModel;\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec3 aNormal;\n"
    "layout(location = 2) in vec3 aColor;\n"
    "out vec3 vWorldNormal;\n"
    "out vec3 vLocalPos;\n"
    "out vec3 vColor;\n"
    "void main() {\n"
    "  gl_Position = uMvp * vec4(aPos, 1.0);\n"
    "  vWorldNormal = normalize(mat3(uModel) * aNormal);\n"
    "  vLocalPos = aPos;\n"
    "  vColor = aColor;\n"
    "}\n";

static constexpr const char* kGles3Fs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform float uTime;\n"
    "uniform vec3 uTint;\n"
    "in vec3 vWorldNormal;\n"
    "in vec3 vLocalPos;\n"
    "in vec3 vColor;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "  vec3 L = normalize(vec3(0.45, 0.75, 0.55));\n"
    "  float ndl = clamp(dot(normalize(vWorldNormal), L), 0.0, 1.0);\n"
    "  float wave = 0.0;\n"
    "  for (int i = 1; i <= 8; ++i) {\n"
    "    float fi = float(i);\n"
    "    wave += sin(vLocalPos.x * 4.5 * fi + uTime * 2.1) * cos(vLocalPos.y * 4.5 * fi - uTime * 1.3);\n"
    "  }\n"
    "  float lit = 0.28 + 0.68 * ndl + 0.04 * wave;\n"
    "  vec3 base = mix(vColor, vColor * uTint, 0.45);\n"
    "  fragColor = vec4(clamp(base * lit, 0.0, 1.0), 1.0);\n"
    "}\n";

GLuint CompileGlShader(GLenum type, const char* src) {
    GLuint sh = g_gl.api.CreateShader(type);
    g_gl.api.ShaderSource(sh, 1, &src, nullptr);
    g_gl.api.CompileShader(sh);
    GLint ok = 0;
    g_gl.api.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        g_gl.api.GetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
        BENCH_LOGE("GL shader compile failed: %s", log);
        g_gl.api.DeleteShader(sh);
        return 0;
    }
    return sh;
}

std::string InitGlScene() {
    if (!g_gl.api.Load()) {
        return "{\"error\":\"dlopen_libGLESv3_failed\"}";
    }
    const char* rend = reinterpret_cast<const char*>(g_gl.api.GetString(GL_RENDERER));
    const char* vend = reinterpret_cast<const char*>(g_gl.api.GetString(GL_VENDOR));
    const char* ver = reinterpret_cast<const char*>(g_gl.api.GetString(GL_VERSION));
    g_gl.renderer = rend ? rend : "";
    g_gl.vendor = vend ? vend : "";
    g_gl.version = ver ? ver : "";

    GLuint vs = CompileGlShader(GL_VERTEX_SHADER, kGles3Vs);
    GLuint fs = CompileGlShader(GL_FRAGMENT_SHADER, kGles3Fs);
    g_gl.program = g_gl.api.CreateProgram();
    g_gl.api.AttachShader(g_gl.program, vs);
    g_gl.api.AttachShader(g_gl.program, fs);
    g_gl.api.LinkProgram(g_gl.program);
    g_gl.api.DeleteShader(vs);
    g_gl.api.DeleteShader(fs);

    g_gl.loc_mvp = g_gl.api.GetUniformLocation(g_gl.program, "uMvp");
    g_gl.loc_model = g_gl.api.GetUniformLocation(g_gl.program, "uModel");
    g_gl.loc_time = g_gl.api.GetUniformLocation(g_gl.program, "uTime");
    g_gl.loc_tint = g_gl.api.GetUniformLocation(g_gl.program, "uTint");

    const std::vector<float> verts = wsa_bench::BuildBenchmarkSceneVertices();
    g_gl.vertex_count = static_cast<GLsizei>(verts.size() / 9);

    g_gl.api.GenVertexArrays(1, &g_gl.vao);
    g_gl.api.BindVertexArray(g_gl.vao);
    g_gl.api.GenBuffers(1, &g_gl.vbo);
    g_gl.api.BindBuffer(GL_ARRAY_BUFFER, g_gl.vbo);
    g_gl.api.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(verts.size() * sizeof(float)), verts.data(), GL_STATIC_DRAW);

    const GLsizei stride = 9 * sizeof(float);
    g_gl.api.EnableVertexAttribArray(0);
    g_gl.api.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(0));
    g_gl.api.EnableVertexAttribArray(1);
    g_gl.api.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(3 * sizeof(float)));
    g_gl.api.EnableVertexAttribArray(2);
    g_gl.api.VertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(6 * sizeof(float)));
    g_gl.api.BindVertexArray(0);

    g_gl.api.Enable(GL_DEPTH_TEST);
    g_gl.api.DepthFunc(GL_LEQUAL);

    std::ostringstream oss;
    oss << "{\"arch\":\"" << WSA_BENCH_ARCH_NAME << "\""
        << ",\"renderer\":\"" << EscapeJsonString(g_gl.renderer) << "\""
        << ",\"vendor\":\"" << EscapeJsonString(g_gl.vendor) << "\""
        << ",\"version\":\"" << EscapeJsonString(g_gl.version) << "\"}";
    const std::string info = oss.str();
    BENCH_LOGI("WSA_GUEST_GL_INFO=%s", info.c_str());
    return info;
}

void DrawGlScene(float time_sec, float extra_yaw, float extra_pitch, float zoom_z, float tr, float tg, float tb) {
    if (!g_gl.api.DrawArrays) {
        return;
    }
    g_gl.api.Viewport(0, 0, g_gl.width, g_gl.height);
    g_gl.api.ClearColor(0.06f, 0.09f, 0.14f, 1.0f);
    g_gl.api.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!g_gl.program) {
        return;
    }

    float mvp[16], model[16];
    const float aspect = static_cast<float>(std::max(1, g_gl.width)) / static_cast<float>(std::max(1, g_gl.height));
    wsa_bench::ComputeSceneMvp(time_sec, aspect, extra_yaw, extra_pitch, zoom_z, mvp, model);

    g_gl.api.UseProgram(g_gl.program);
    g_gl.api.UniformMatrix4fv(g_gl.loc_mvp, 1, GL_FALSE, mvp);
    g_gl.api.UniformMatrix4fv(g_gl.loc_model, 1, GL_FALSE, model);
    g_gl.api.Uniform1f(g_gl.loc_time, time_sec);
    g_gl.api.Uniform3f(g_gl.loc_tint, tr, tg, tb);
    g_gl.api.BindVertexArray(g_gl.vao);
    g_gl.api.DrawArrays(GL_TRIANGLES, 0, g_gl.vertex_count);
    g_gl.api.BindVertexArray(0);
}

std::string NativeAbiInfoJson() {
    const double rss_mb = ReadSelfVmRssMb();
    const bool nb = IsNativeBridgeLoadedInSelf();
    const char* zver = zlibVersion();
    char buf[384];
    std::snprintf(
        buf,
        sizeof(buf),
        "{\"arch\":\"%s\",\"simd\":\"%s\",\"ptr_bits\":%d,\"native_bridge_loaded\":%s,\"rss_mb\":%.2f,\"zlib\":\"%s\"}",
        WSA_BENCH_ARCH_NAME,
        WSA_BENCH_SIMD_NAME,
        static_cast<int>(sizeof(void*) * 8),
        nb ? "true" : "false",
        rss_mb,
        zver ? zver : "");
    BENCH_LOGI("WSA_GUEST_ABI_INFO=%s", buf);
    return buf;
}

std::string NativeRunCpuJson(int samples) {
    const double rss_before = ReadSelfVmRssMb();
    const bool nb = IsNativeBridgeLoadedInSelf();
    const auto suite = wsa_bench::RunCpuBenchmarkSuite(std::max(1, samples));
    const double rss_after = ReadSelfVmRssMb();
    const std::string suite_json = wsa_bench::FormatCpuSuiteJson(suite);

    std::ostringstream oss;
    oss << "{\"platform\":\"wsa_" << WSA_BENCH_ARCH_NAME << "\""
        << ",\"native_bridge_loaded\":" << (nb ? "true" : "false")
        << ",\"rss_before_mb\":" << rss_before
        << ",\"rss_after_mb\":" << rss_after
        << ",\"suite\":" << suite_json << "}";
    const std::string out = oss.str();
    BENCH_LOGI("WSA_GUEST_BENCH_CPU_JSON=%s", out.c_str());
    return out;
}

std::string NativeHashSeedJson(const std::string& text) {
    uint8_t digest[32]{};
    wsa_bench::detail::Sha256Compute(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
    const uLong crc = crc32(0L, reinterpret_cast<const Bytef*>(text.data()), static_cast<uInt>(text.size()));
    char hex[17]{};
    for (int i = 0; i < 8; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    const float tr = 0.45f + (static_cast<float>(digest[0]) / 255.0f) * 0.9f;
    const float tg = 0.45f + (static_cast<float>(digest[1]) / 255.0f) * 0.9f;
    const float tb = 0.45f + (static_cast<float>(digest[2]) / 255.0f) * 0.9f;
    char out[256];
    std::snprintf(
        out,
        sizeof(out),
        "{\"arch\":\"%s\",\"sha256_prefix\":\"%s\",\"zlib_crc32\":\"%08lx\",\"tint\":[%.3f,%.3f,%.3f]}",
        WSA_BENCH_ARCH_NAME,
        hex,
        static_cast<unsigned long>(crc),
        tr,
        tg,
        tb);
    BENCH_LOGI("WSA_ARM64_SEED_HASH=%s", out);
    return out;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_org_wsa_bench_BenchActivity_nativeGetAbiInfo(JNIEnv* env, jclass) {
    return env->NewStringUTF(NativeAbiInfoJson().c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_bench_BenchActivity_nativeRunCpuSuite(JNIEnv* env, jclass, jint samples) {
    return env->NewStringUTF(NativeRunCpuJson(static_cast<int>(samples)).c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_bench_BenchActivity_nativeVerifyVulkan(JNIEnv* env, jclass) {
    const std::string r = ProbeVulkanHardwareJson();
    BENCH_LOGI("WSA_GUEST_VULKAN_JSON=%s", r.c_str());
    return env->NewStringUTF(r.c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_bench_BenchActivity_nativeGlInit(JNIEnv* env, jclass) {
    return env->NewStringUTF(InitGlScene().c_str());
}

JNIEXPORT void JNICALL
Java_org_wsa_bench_BenchActivity_nativeGlResize(JNIEnv*, jclass, jint w, jint h) {
    g_gl.width = std::max(1, static_cast<int>(w));
    g_gl.height = std::max(1, static_cast<int>(h));
}

JNIEXPORT void JNICALL
Java_org_wsa_bench_BenchActivity_nativeGlDrawFrame(JNIEnv*, jclass, jfloat time_sec) {
    DrawGlScene(time_sec, 0.0f, 0.0f, -5.2f, 1.0f, 1.0f, 1.0f);
}

JNIEXPORT jstring JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeGetAbiInfo(JNIEnv* env, jclass) {
    return env->NewStringUTF(NativeAbiInfoJson().c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeRunNeonStep(JNIEnv* env, jclass) {
    double flops = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t cs = wsa_bench::RunSimdF32x4Once(256, &flops);
    const double ms = wsa_bench::ElapsedMs(t0, std::chrono::steady_clock::now());
    const double gflops = (flops / 1e9) / std::max(1e-9, ms / 1000.0);
    char buf[256];
    std::snprintf(
        buf,
        sizeof(buf),
        "{\"arch\":\"%s\",\"simd\":\"%s\",\"elapsed_ms\":%.3f,\"gflops\":%.2f,\"checksum\":\"%016llx\",\"rss_mb\":%.2f}",
        WSA_BENCH_ARCH_NAME,
        WSA_BENCH_SIMD_NAME,
        ms,
        gflops,
        static_cast<unsigned long long>(cs),
        ReadSelfVmRssMb());
    BENCH_LOGI("WSA_ARM64_NEON_STEP=%s", buf);
    return env->NewStringUTF(buf);
}

JNIEXPORT jstring JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeVerifyVulkan(JNIEnv* env, jclass) {
    const std::string r = ProbeVulkanHardwareJson();
    BENCH_LOGI("WSA_ARM64_VULKAN=%s", r.c_str());
    return env->NewStringUTF(r.c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeHashSeed(JNIEnv* env, jclass, jstring jtext) {
    const char* raw = jtext ? env->GetStringUTFChars(jtext, nullptr) : "";
    const std::string s(raw ? raw : "");
    if (jtext && raw) {
        env->ReleaseStringUTFChars(jtext, raw);
    }
    return env->NewStringUTF(NativeHashSeedJson(s).c_str());
}

JNIEXPORT jstring JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeGlInit(JNIEnv* env, jclass) {
    return env->NewStringUTF(InitGlScene().c_str());
}

JNIEXPORT void JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeGlResize(JNIEnv*, jclass, jint w, jint h) {
    g_gl.width = std::max(1, static_cast<int>(w));
    g_gl.height = std::max(1, static_cast<int>(h));
}

JNIEXPORT void JNICALL
Java_org_wsa_arm64_showcase_ShowcaseActivity_nativeGlDrawInteractive(
    JNIEnv*,
    jclass,
    jfloat time_sec,
    jfloat yaw,
    jfloat pitch,
    jfloat zoom_z,
    jfloat tr,
    jfloat tg,
    jfloat tb) {
    DrawGlScene(time_sec, yaw, pitch, zoom_z, tr, tg, tb);
}

}  // extern "C"
