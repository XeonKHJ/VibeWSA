#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define WAIT_SECONDS 30

static void emit_file(const char* marker, const char* path) {
  char buffer[4096];
  char last_byte = '\n';
  bool wrote_data = false;
  int descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    printf("%s_READ_ERROR=%d\n", marker, errno);
    return;
  }

  printf("%s_BEGIN\n", marker);
  for (;;) {
    ssize_t length = read(descriptor, buffer, sizeof(buffer));
    if (length <= 0) {
      break;
    }
    fwrite(buffer, 1, (size_t)length, stdout);
    last_byte = buffer[length - 1];
    wrote_data = true;
    if (length < (ssize_t)sizeof(buffer)) {
      break;
    }
  }
  if (!wrote_data || last_byte != '\n') {
    putchar('\n');
  }
  printf("%s_END\n", marker);
  close(descriptor);
}

static int entry_count(const char* path) {
  DIR* directory = opendir(path);
  if (directory == NULL) {
    return -1;
  }

  int count = 0;
  struct dirent* entry;
  while ((entry = readdir(directory)) != NULL) {
    if (strcmp(entry->d_name, ".") != 0 &&
        strcmp(entry->d_name, "..") != 0) {
      ++count;
    }
  }
  closedir(directory);
  return count;
}

static bool path_exists(const char* path) {
  struct stat status;
  return stat(path, &status) == 0;
}

static void emit_vmbus_entries(void) {
  DIR* directory = opendir("/sys/bus/vmbus/devices");
  if (directory == NULL) {
    printf("WSA_B1_VMBUS_READ_ERROR=%d\n", errno);
    return;
  }

  struct dirent* entry;
  printf("WSA_B1_VMBUS_DEVICES_BEGIN\n");
  while ((entry = readdir(directory)) != NULL) {
    if (strcmp(entry->d_name, ".") != 0 &&
        strcmp(entry->d_name, "..") != 0) {
      printf("WSA_B1_VMBUS_DEVICE=%s\n", entry->d_name);
    }
  }
  printf("WSA_B1_VMBUS_DEVICES_END\n");
  closedir(directory);
}

static void mount_required(const char* source, const char* target,
                           const char* type) {
  mkdir(target, 0755);
  if (mount(source, target, type, 0, NULL) != 0 && errno != EBUSY) {
    printf("WSA_B1_MOUNT_FAIL=%s path=%s errno=%d\n", type, target, errno);
  }
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);

  mkdir("/dev", 0755);
  mount_required("devtmpfs", "/dev", "devtmpfs");

  int console = open("/dev/console", O_RDWR | O_CLOEXEC);
  if (console >= 0) {
    dup2(console, STDIN_FILENO);
    dup2(console, STDOUT_FILENO);
    dup2(console, STDERR_FILENO);
    if (console > STDERR_FILENO) {
      close(console);
    }
  }

  printf("WSA_B1_PHASE=EARLY_USERSPACE pid=%ld\n", (long)getpid());
  printf("WSA_B1_UID=%ld gid=%ld\n", (long)getuid(), (long)getgid());

  mount_required("proc", "/proc", "proc");
  mount_required("sysfs", "/sys", "sysfs");

  emit_file("WSA_B1_KERNEL", "/proc/version");
  emit_file("WSA_B1_CMDLINE", "/proc/cmdline");

  bool efi_ok = path_exists("/sys/firmware/efi");
  printf("WSA_B1_UEFI=%s firmware=%s\n",
         efi_ok ? "PASS" : "FAIL",
         efi_ok ? "/sys/firmware/efi" : "missing");

  int vmbus_count = -1;
  for (int second = 0; second < WAIT_SECONDS; ++second) {
    vmbus_count = entry_count("/sys/bus/vmbus/devices");
    if (vmbus_count > 0) {
      break;
    }
    sleep(1);
  }
  printf("WSA_B1_VMBUS=%s count=%d\n",
         vmbus_count > 0 ? "PASS" : "FAIL", vmbus_count);
  if (vmbus_count > 0) {
    emit_vmbus_entries();
  }

  bool system_disk = false;
  bool data_disk = false;
  for (int second = 0; second < WAIT_SECONDS; ++second) {
    system_disk = path_exists("/sys/block/sda");
    data_disk = path_exists("/sys/block/sdb");
    if (system_disk && data_disk) {
      break;
    }
    sleep(1);
  }

  printf("WSA_B1_DISKS=%s system=%s data=%s\n",
         system_disk && data_disk ? "PASS" : "FAIL",
         system_disk ? "sda" : "missing",
         data_disk ? "sdb" : "missing");
  emit_file("WSA_B1_PARTITIONS", "/proc/partitions");

  bool passed = efi_ok && vmbus_count > 0 && system_disk && data_disk;
  printf("WSA_B1_RESULT=%s reason=%s\n",
         passed ? "PASS" : "FAIL",
         passed ? "uefi_kernel_vmbus_two_disks_early_userspace"
                : "see_preceding_markers");

  for (;;) {
    pause();
  }
}
