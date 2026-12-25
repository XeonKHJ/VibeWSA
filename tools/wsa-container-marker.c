#define _GNU_SOURCE

#include <dlfcn.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef __GLIBC__
#error "wsa-container-marker is intended for the WSL glibc environment"
#endif

static bool is_container_marker(const char* path) {
  return path != NULL &&
         (strcmp(path, "/.dockerenv") == 0 ||
          strcmp(path, "/run/.containerenv") == 0);
}

static void fill_stat(struct stat* result) {
  memset(result, 0, sizeof(*result));
  result->st_mode = S_IFREG | 0444;
  result->st_nlink = 1;
}

int stat(const char* path, struct stat* result) {
  static int (*real_stat)(const char*, struct stat*) = NULL;
  if (is_container_marker(path)) {
    fill_stat(result);
    return 0;
  }
  if (real_stat == NULL) {
    real_stat = dlsym(RTLD_NEXT, "stat");
  }
  return real_stat(path, result);
}

int lstat(const char* path, struct stat* result) {
  static int (*real_lstat)(const char*, struct stat*) = NULL;
  if (is_container_marker(path)) {
    fill_stat(result);
    return 0;
  }
  if (real_lstat == NULL) {
    real_lstat = dlsym(RTLD_NEXT, "lstat");
  }
  return real_lstat(path, result);
}

int fstatat(int dirfd, const char* path, struct stat* result, int flags) {
  static int (*real_fstatat)(int, const char*, struct stat*, int) = NULL;
  if (is_container_marker(path)) {
    fill_stat(result);
    return 0;
  }
  if (real_fstatat == NULL) {
    real_fstatat = dlsym(RTLD_NEXT, "fstatat");
  }
  return real_fstatat(dirfd, path, result, flags);
}

int access(const char* path, int mode) {
  static int (*real_access)(const char*, int) = NULL;
  if (is_container_marker(path)) {
    return 0;
  }
  if (real_access == NULL) {
    real_access = dlsym(RTLD_NEXT, "access");
  }
  return real_access(path, mode);
}

int faccessat(int dirfd, const char* path, int mode, int flags) {
  static int (*real_faccessat)(int, const char*, int, int) = NULL;
  if (is_container_marker(path)) {
    return 0;
  }
  if (real_faccessat == NULL) {
    real_faccessat = dlsym(RTLD_NEXT, "faccessat");
  }
  return real_faccessat(dirfd, path, mode, flags);
}

int initgroups(const char* user, gid_t group) {
  (void)user;
  (void)group;
  return 0;
}

int getgrnam_r(const char* name, struct group* grp, char* buffer,
               size_t buflen, struct group** result) {
  static int (*real_getgrnam_r)(const char*, struct group*, char*, size_t,
                                struct group**) = NULL;
  if (name != NULL && strcmp(name, "cvdnetwork") == 0) {
    static char* members[] = {NULL};
    (void)buffer;
    (void)buflen;
    memset(grp, 0, sizeof(*grp));
    grp->gr_name = "cvdnetwork";
    grp->gr_passwd = "x";
    grp->gr_gid = getegid();
    grp->gr_mem = members;
    *result = grp;
    return 0;
  }
  if (real_getgrnam_r == NULL) {
    real_getgrnam_r = dlsym(RTLD_NEXT, "getgrnam_r");
  }
  return real_getgrnam_r(name, grp, buffer, buflen, result);
}

struct group* getgrnam(const char* name) {
  static char* members[] = {NULL};
  static struct group fake_group = {
      .gr_name = "cvdnetwork",
      .gr_passwd = "x",
      .gr_gid = 0,
      .gr_mem = members,
  };
  static struct group* (*real_getgrnam)(const char*) = NULL;
  if (name != NULL && strcmp(name, "cvdnetwork") == 0) {
    static char* members[] = {NULL};
    fake_group.gr_gid = getegid();
    fake_group.gr_mem = members;
    return &fake_group;
  }
  if (real_getgrnam == NULL) {
    real_getgrnam = dlsym(RTLD_NEXT, "getgrnam");
  }
  return real_getgrnam(name);
}
