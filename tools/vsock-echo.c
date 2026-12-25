// Development-only AF_VSOCK echo listener used to verify the Hyper-V socket
// transport independently of the WSA bridge. Build as a static Linux binary,
// push to a userdebug guest and run as root:
//   gcc -static -O2 -Wall -o vsock-echo tools/vsock-echo.c
#include <errno.h>
#include <linux/vm_sockets.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv) {
  unsigned int port = argc > 1 ? (unsigned int)strtoul(argv[1], NULL, 0) : 50000;
  int listener = socket(AF_VSOCK, SOCK_STREAM, 0);
  if (listener < 0) {
    printf("socket failed errno=%d (%s)\n", errno, strerror(errno));
    return 1;
  }
  struct sockaddr_vm addr = {0};
  addr.svm_family = AF_VSOCK;
  addr.svm_port = port;
  addr.svm_cid = VMADDR_CID_ANY;
  if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 4) != 0) {
    printf("bind/listen failed errno=%d (%s)\n", errno, strerror(errno));
    return 1;
  }
  struct sockaddr_vm local = {0};
  socklen_t local_len = sizeof(local);
  getsockname(listener, (struct sockaddr *)&local, &local_len);
  printf("listening cid=%u port=%u\n", local.svm_cid, local.svm_port);
  fflush(stdout);

  for (;;) {
    struct sockaddr_vm peer = {0};
    socklen_t peer_len = sizeof(peer);
    int conn = accept(listener, (struct sockaddr *)&peer, &peer_len);
    if (conn < 0) {
      printf("accept failed errno=%d (%s)\n", errno, strerror(errno));
      return 1;
    }
    local_len = sizeof(local);
    getsockname(conn, (struct sockaddr *)&local, &local_len);
    printf("accepted peer_cid=%u peer_port=%u local_cid=%u local_port=%u\n",
           peer.svm_cid, peer.svm_port, local.svm_cid, local.svm_port);
    fflush(stdout);
    char buffer[65536];
    for (;;) {
      ssize_t n = read(conn, buffer, sizeof(buffer));
      if (n == 0) {
        printf("peer closed (eof)\n");
        break;
      }
      if (n < 0) {
        printf("read failed errno=%d (%s)\n", errno, strerror(errno));
        break;
      }
      if (n >= 4 && memcmp(buffer, "quit", 4) == 0) {
        printf("closing on request\n");
        break;
      }
      if (n >= 4 && memcmp(buffer, "exit", 4) == 0) {
        printf("exiting on request\n");
        fflush(stdout);
        _exit(0);
      }
      ssize_t written = 0;
      while (written < n) {
        ssize_t w = write(conn, buffer + written, (size_t)(n - written));
        if (w <= 0) {
          printf("write failed errno=%d (%s)\n", errno, strerror(errno));
          break;
        }
        written += w;
      }
    }
    fflush(stdout);
    close(conn);
  }
}
