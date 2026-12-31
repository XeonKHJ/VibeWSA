// Standalone PIE executable compiled for arm64-v8a (EM_AARCH64) to verify
// GKI 6.18.32 kernel binfmt_misc -> ndk_translation_program_runner_binfmt_misc_arm64
// execution under SELinux Enforcing.
#include <sys/utsname.h>

#include <cstdio>
#include <cstdint>

#include "wsa_bench_core.h"

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    struct utsname uts{};
    uname(&uts);

    double flops = 0.0;
    const uint64_t neon_cs = wsa_bench::RunSimdF32x4Once(64, &flops);
    uint64_t ops = 0;
    const uint64_t int_cs = wsa_bench::RunIntBranchOnce(4, &ops);

    std::printf(
        "WSA_BINFMT_ARM64_EXEC_OK arch=%s simd=%s uts_machine=%s neon_cs=%016llx int_cs=%016llx\n",
        WSA_BENCH_ARCH_NAME,
        WSA_BENCH_SIMD_NAME,
        uts.machine,
        static_cast<unsigned long long>(neon_cs),
        static_cast<unsigned long long>(int_cs));
    return 0;
}
