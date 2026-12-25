# 锁定源码清单

这里保存由 `repo manifest -r` 生成的 AOSP revision 锁定清单。它只记录项目坐标和固定 commit，不包含 AOSP 源码、构建缓存或二进制产物。

源码 checkout 使用 `/home/<user>/aosp/src` 等 WSL Linux 路径；重新生成当前基线时，在该 checkout 根目录运行：

```bash
repo manifest -r -o /path/to/wsa/manifests/android-17.0.0_r2.lock.xml
sha256sum /path/to/wsa/manifests/android-17.0.0_r2.lock.xml
```

manifest 上的标签或任一 revision 变化时，必须同步更新架构/交接记录并重新执行受影响的验收。
