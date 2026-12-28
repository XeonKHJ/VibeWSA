#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#define WAIT_SECONDS 10

static int g_kmsg_fd = -1;
static int g_hvc_fd = -1;

static void write_fd(int fd, const char* data, size_t len) {
  while (len > 0) {
    ssize_t n = write(fd, data, len);
    if (n <= 0) break;
    data += n;
    len -= (size_t)n;
  }
}

static void log_line(const char* fmt, ...) {
  char buf[4096];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
  if (g_hvc_fd >= 0) write_fd(g_hvc_fd, buf, len);
  if (g_kmsg_fd >= 0) {
    char kbuf[4104];
    int kn = snprintf(kbuf, sizeof(kbuf), "<2>%.*s", (int)len, buf);
    if (kn > 0) write_fd(g_kmsg_fd, kbuf, (size_t)kn);
  }
}

static bool mknod_from_sysfs(const char* dev_path, const char* sysfs_dev_file,
                             mode_t type_mode) {
  int fd = open(sysfs_dev_file, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  char buf[64] = {0};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0) return false;
  unsigned int maj = 0, min = 0;
  if (sscanf(buf, "%u:%u", &maj, &min) != 2) return false;
  unlink(dev_path);
  return mknod(dev_path, type_mode | 0600, makedev(maj, min)) == 0;
}

static void emit_file(const char* marker, const char* path) {
  char buffer[4096];
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    log_line("%s_READ_ERROR=%d\n", marker, errno);
    return;
  }
  log_line("%s_BEGIN\n", marker);
  for (;;) {
    ssize_t len = read(fd, buffer, sizeof(buffer) - 1);
    if (len <= 0) break;
    buffer[len] = '\0';
    char* p = buffer;
    while (*p) {
      char* nl = strchr(p, '\n');
      if (nl) {
        *nl = '\0';
        log_line("%s\n", p);
        p = nl + 1;
      } else {
        log_line("%s\n", p);
        break;
      }
    }
    if (len < (ssize_t)(sizeof(buffer) - 1)) break;
  }
  log_line("%s_END\n", marker);
  close(fd);
}

static int entry_count(const char* path) {
  DIR* dir = opendir(path);
  if (dir == NULL) return -1;
  int count = 0;
  struct dirent* entry;
  while ((entry = readdir(dir)) != NULL) {
    if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
      ++count;
    }
  }
  closedir(dir);
  return count;
}

static bool path_exists(const char* path) {
  struct stat st;
  return stat(path, &st) == 0;
}

static void mount_required(const char* source, const char* target,
                           const char* type) {
  mkdir(target, 0755);
  mount(source, target, type, 0, NULL);
}

static void load_module(const char* path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  syscall(__NR_finit_module, fd, "", 0);
  close(fd);
}

static void emit_virtio_entries(void) {
  DIR* dir = opendir("/sys/bus/virtio/devices");
  if (dir == NULL) {
    log_line("WSA_B1_VIRTIO_READ_ERROR=%d\n", errno);
    return;
  }
  struct dirent* entry;
  log_line("WSA_B1_VIRTIO_DEVICES_BEGIN\n");
  while ((entry = readdir(dir)) != NULL) {
    if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
      log_line("WSA_B1_VIRTIO_DEVICE=%s\n", entry->d_name);
    }
  }
  log_line("WSA_B1_VIRTIO_DEVICES_END\n");
  closedir(dir);
}

int main(void) {
  mkdir("/dev", 0755);
  mount_required("tmpfs", "/dev", "tmpfs");
  mount_required("proc", "/proc", "proc");
  mount_required("sysfs", "/sys", "sysfs");

  if (mknod_from_sysfs("/dev/kmsg", "/sys/class/mem/kmsg/dev", S_IFCHR)) {
    g_kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
  }

  const char* modules[] = {
      "/lib/modules/virtio_pci_legacy_dev.ko",
      "/lib/modules/virtio_pci_modern_dev.ko",
      "/lib/modules/virtio_pci.ko",
      "/lib/modules/virtio_console.ko",
      "/lib/modules/virtio_blk.ko",
  };
  for (size_t i = 0; i < sizeof(modules) / sizeof(modules[0]); ++i) {
    load_module(modules[i]);
  }

  int virtio_count = -1;
  bool hvc0_sysfs = false;
  bool system_disk = false;
  bool data_disk = false;
  for (int iter = 0; iter < WAIT_SECONDS * 10; ++iter) {
    virtio_count = entry_count("/sys/bus/virtio/devices");
    hvc0_sysfs = path_exists("/sys/class/tty/hvc0/dev");
    system_disk = path_exists("/sys/block/vda");
    data_disk = path_exists("/sys/block/vdb");
    if (virtio_count > 0 && hvc0_sysfs && system_disk && data_disk) {
      break;
    }
    usleep(100000);
  }

  bool hvc0_ok = false;
  if (hvc0_sysfs && mknod_from_sysfs("/dev/hvc0", "/sys/class/tty/hvc0/dev", S_IFCHR)) {
    g_hvc_fd = open("/dev/hvc0", O_WRONLY | O_CLOEXEC);
    hvc0_ok = (g_hvc_fd >= 0);
  }

  log_line("WSA_B1_PHASE=EARLY_USERSPACE pid=%ld\n", (long)getpid());
  log_line("WSA_B1_UID=%ld gid=%ld\n", (long)getuid(), (long)getgid());
  emit_file("WSA_B1_KERNEL", "/proc/version");
  emit_file("WSA_B1_CMDLINE", "/proc/cmdline");

  log_line("WSA_B1_VIRTIO=%s count=%d\n",
           virtio_count > 0 ? "PASS" : "FAIL", virtio_count);
  if (virtio_count > 0) {
    emit_virtio_entries();
  }
  log_line("WSA_B1_CONSOLE=%s device=%s\n",
           hvc0_ok ? "PASS" : "FAIL",
           hvc0_ok ? "/dev/hvc0" : "missing");
  log_line("WSA_B1_DISKS=%s system=%s data=%s\n",
           (system_disk && data_disk) ? "PASS" : "FAIL",
           system_disk ? "vda" : "missing",
           data_disk ? "vdb" : "missing");
  emit_file("WSA_B1_PARTITIONS", "/proc/partitions");

  bool passed = virtio_count > 0 && hvc0_ok && system_disk && data_disk;
  log_line("WSA_B1_RESULT=%s reason=%s\n",
           passed ? "PASS" : "FAIL",
           passed ? "whp_direct_kernel_virtio_two_disks_early_userspace"
                  : "see_preceding_markers");

  if (g_hvc_fd >= 0) close(g_hvc_fd);
  if (g_kmsg_fd >= 0) close(g_kmsg_fd);
  sync();
  usleep(200000);
  reboot(RB_POWER_OFF);
  for (;;) {
    pause();
  }
}
