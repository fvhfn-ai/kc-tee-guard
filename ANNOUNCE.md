# 发布文案草稿

## 一句话标题候选

1. `kc_tee_guard`：让荣耀密码保险箱在 root 后不再显示 NULL
2. 荣耀 root 后密码保险箱 NULL？写了一个 3 个 kprobe 的小内核模块
3. 不隐藏 root，只让荣耀 TEE rootagent “保持安静”

## 短版（适合动态 / 帖子 / Release 简介）

荣耀设备 root 之后，密码保险箱的密码会变成字面 `NULL`，自动填充也填 `NULL`，平行空间还会提示“本机已 Root，不可用”。

原因是 `rootscan.ko` 每 10 分钟左右会通过 `request_challenge → 动态扫描 → feedback_response` 把 root 证据上报给 TEE rootagent，TEE 随即把本次开机标成 rooted，保险箱的 TEE 解密路径就被切断了。

`kc_tee_guard` 是一个很小的可加载内核模块：用 3 个 kprobe 在 `rootscan.ko` 的 `request_challenge`、`feedback_response`、`send_eima_data` 入口直接返回成功，让扫描/上报流程安静地“假成功”，但不把 root 证据交给 TEE；同时保留 TEE session 和 10 分钟定时器，不走会让状态更糟的 `root_monitor_finalize`。

效果：密码保险箱恢复正常，自动填充恢复正常，平行空间也一起恢复。模块没有线程/定时器/轮询，常驻内核约 12 KB，每 10 分钟只触发 3 次回调，基本零占用；不改 SELinux、不隐藏 root、不持久化。

注意：预编译 ko 与内核版本/vermagic/符号 CRC 强绑定，其它机型需要用同一份源码对着目标内核重新编译。

## 长版（适合 README / 详细说明帖）

> 标题：荣耀 root 后密码保险箱显示 NULL 的原因与一个小修复

如果你在荣耀手机上 root 之后打开「密码保险箱」，可能会发现账号还在，但密码全部变成字面 `NULL`，自动填充也会填 `NULL`；同时「平行空间」可能提示本机已 Root 不可用。

这不是数据丢失，而是荣耀的 TEE 反 root 判定：系统里的 `rootscan.ko`（日志里叫 `rootagent-ca`）大约每 10 分钟会跑一轮：

1. `request_challenge()`：向 TEE rootagent 请求 challenge 和本轮扫描配置；
2. 动态扫描：`rscan.ko` 检查内核代码、syscall hook、root 进程等；
3. `feedback_response()`：把扫描结果加密后上传给 TEE（TEEK cmd 3）；
4. 另外 `eima.ko` 的动态测量数据通过 `send_eima_data()` → `eima_request_challenge` / `eima_send_response` 上传（cmd 4/5）。

TEE 收到 root 证据后，会把**本次开机**标记为 rooted，之后密码保险箱的 TEE 解密路径（HUKS/Keymaster）被拒绝，最终就显示成 `NULL`。

一个反直觉的点：不能直接把 `TEEK_InvokeCommand` 全部拦成失败。那样 `request_challenge` 连续失败 3 次后，`do_work` 会进入失败收尾 `root_monitor_finalize()`，关闭 TEE session、销毁共享内存并删掉定时器；大约 2 分钟后保险箱照样变 `NULL`，而且 rootagent 彻底停了。

最终方案是 `kc_tee_guard`：只在 `rootscan.ko` 的三个函数入口挂 kprobe，命中后直接把返回值设成 0 返回调用者：

- `request_challenge` → 0：不请求 TEE、不触发动态扫描；
- `feedback_response` → 0：不上传扫描结果，`do_work` 走成功收尾 `do_work out!`；
- `send_eima_data` → 0：EIMA 动态测量也不上传。

这样 rootscan 认为每轮都成功，不会 finalize，TEE session 和 600s 定时器继续活着；TEE 永远收不到 root 证据，本 boot 一直保持未 rooted，保险箱、自动填充，以及共用同一 TEE 判定的平行空间都恢复正常。

实现上只有三个 kprobe，按符号名查找，不硬编码地址、不读写内核结构体；没有自己的线程/定时器，只在那 10 分钟一次的回调里各执行一次，资源占用基本可以忽略。它不改 SELinux、不隐藏 root，也不处理其它 App 自己的 root 检测。

⚠️ 限制：预编译的 `.ko` 必须匹配目标内核的 vermagic / 符号 CRC / 模块布局，不能跨内核版本直接用；其它荣耀机型需要用同一份 `kc_tee_guard.c` 重新编译，并确认其 `rootscan.ko` 也有这三个函数。仅建议在自有设备上研究和恢复个人数据使用，root 和加载第三方内核模块风险自负。

## Release Notes 模板

```
## kc_tee_guard v0.1.0

- 新增内核模块 kc_tee_guard：3 个 kprobe 短路 rootscan.ko 的 request_challenge / feedback_response / send_eima_data
- 修复：root 后荣耀密码保险箱密码显示 NULL、自动填充 NULL
- 修复：平行空间提示“本机已 Root，不可用”
- 保留 TEE session 与 ~600s 定时器，不触发 root_monitor_finalize
- 资源占用：文件 ~106KB，常驻内核 ~12KB，无独立线程/定时器
- 预编译 ko 仅匹配内核：6.6.139-android15-8-g160d27909d27-abogki586174352-4k
- 其它内核请使用源码重新编译
```

## 常见问答

**Q：这是隐藏 root 的模块吗？**
A：不是。它只让荣耀 rootagent 这条 TEE 上报链路保持“干净”，不隐藏 root、不改 SELinux，其它 root 检测依旧可能检测到 root。

**Q：为什么别的荣耀机型不能直接用这个 ko？**
A：内核模块有 vermagic、符号版本 CRC 和 `struct module` 布局校验，必须和目标内核完全一致。源码是通用的，但每个内核版本要单独编译。

**Q：会耗电/占内存吗？**
A：基本不会。没有线程/定时器/轮询，只有 3 个 kprobe，每 ~10 分钟被荣耀自己的定时器触发一次。

**Q：重启后还有效吗？**
A：整机重启后模块会消失，需要重新 insmod；软重启不影响已经加载的内核模块。
