# kc_tee_guard

一个给荣耀（Honor）设备用的小型可加载内核模块：在已经 root 的设备上，阻止 Honor rootagent（`rootscan.ko`）把“本次开机已 root”的证据上报给 TEE，从而让：

- **密码保险箱**恢复正常：条目密码不再显示成字面 `NULL`，自动填充不再填 `NULL`；
- **平行空间**恢复正常：不再提示“本机已 Root，不可用”；
- 其它共用同一套 TEE rootagent 判定的荣耀安全功能，也可能一起恢复。

> 免责声明：仅面向自有设备的个人研究、调试与数据访问恢复。Root、加载第三方内核模块都会改变设备安全状态，风险自负；请遵守当地法律及设备保修/服务条款。本项目不会把你变成“未 root”设备，也不隐藏 root。

## 效果

| 项目 | root 后（未加载模块） | 加载 `kc_tee_guard` 后 |
|---|---|---|
| 密码保险箱密码 | 显示字面 `NULL` / 自动填充 `NULL`（约 10 分钟后出现） | 正常显示、正常填充 |
| 平行空间 | “本机已 Root，不可用” | 正常打开 |
| 其他 App 的 root 检测 | 正常 | 不变（本模块不做全局隐藏） |
| SELinux | enforcing | enforcing（不改） |

实测环境：荣耀 Magic7 Pro，Android 17，内核 `6.6.139-android15-8-g160d27909d27-abogki586174352-4k`，临时 root（KernelSU/Nova late-load）。验证覆盖：软重启前后、整机重启后重跑提权链，连续多轮 600s 周期均正常。

## 背景

荣耀密码保险箱的账号密码走 TEE 解密路径。临时 root 之后，系统里的 `rootscan.ko`（日志名 `rootagent-ca`）会周期性向 TEE rootagent 做一次“挑战 → 动态扫描 → 结果反馈”：

```
~600s 定时器
  └─ do_work()
       ├─ request_challenge()       TEEK cmd 2：向 TEE 取 challenge / 本轮扫描配置
       ├─ 动态扫描                  由 rscan.ko 检查内核代码、syscall hook、root 进程等
       └─ feedback_response()       TEEK cmd 3：加密并上传扫描结果

另外 eima.ko 的动态测量数据通过：
  send_eima_data()
       ├─ eima_request_challenge()  TEEK cmd 4
       └─ eima_send_response()      TEEK cmd 5：上传 EIMA 动态测量数据
```

TEE 一旦收到“内核/进程被改过”的证据，就把**本次开机**标记为 rooted。之后保险箱的密钥操作（HUKS/Keymaster）被拒绝，日志里能看到：

```
KmFinish invoking its TEE function failed, ret=0xfffffc18
DecryptForCCM: aesCCMEncryptDecrypt decrypt failed, ret: -1000!
```

最终解密失败，界面拿到空值，显示为字面 `NULL`。

### 为什么不能简单拦 TEEK 调用

最初尝试把 `TEEK_InvokeCommand` 全部拦成失败，结果 `request_challenge` 连续失败 3 次，`do_work` 进入失败收尾 `root_monitor_finalize()`：

- 调用 `TEEK_CloseSession` / `TEEK_FinalizeContext` 关闭 TEE session；
- 销毁共享内存；
- 删除 600s 定时器。

这样虽然 TEE 没收到扫描结果，但约 2 分钟后保险箱依然变 `NULL`，rootagent 还彻底停了。所以正确做法不是让它失败，而是让它“以为成功了”，同时不让 TEE 真正收到 root 证据。

## 原理

`kc_tee_guard.ko` 只在 `rootscan.ko` 的三个函数入口挂了 3 个 kprobe，命中后直接把返回值设为 0 并返回调用者：

| 函数 | 原本做什么 | 被 stub 后 |
|---|---|---|
| `request_challenge` | 调 TEEK cmd 2 拿 challenge 和扫描项 | 直接返回 0；不请求 TEE，不跑动态扫描 |
| `feedback_response` | 加密扫描结果并上传 TEEK cmd 3 | 直接返回 0；不上传，`do_work` 走成功收尾 |
| `send_eima_data` | EIMA 动态测量上传入口（cmd 4/5） | 直接返回 0；不上传 |

结果：

- `do_work` 拿到成功返回，打印 `do_work out!` 后正常结束，**不会**进入 `root_monitor_finalize()`；
- TEE session 保持存活，600s 定时器保持有效，不会出现 `antiroot is closing up`；
- TEE 永远收不到 root 证据，本次开机一直是未 rooted 状态；
- 因为没有调用 TEEK，也没有做动态扫描，实际 CPU 工作量比原流程更少。

实现细节：

- 三个函数是 `rootscan.ko` 的本地符号，但仍存在于 kallsyms；kprobe 直接按 `symbol_name` 查找，**不硬编码任何地址**；
- `pre_handler` 只做 `regs->regs[0] = 0; instruction_pointer_set(regs, regs->regs[30]); return 1;`；
- 不读写任何内核结构体，不依赖具体结构布局，所以源码本身跨内核版本可移植；
- 如果目标机型没有其中某个符号，`register_kprobe()` 会失败、`insmod` 返回错误，属于安全失败，不会半加载。

## 兼容性与限制

**可以工作的前提**

- 内核开启 kprobes，且当前进程有 root/`CAP_SYS_MODULE` 可以 `insmod`；
- 目标机型的 `rootscan.ko` 确实包含 `request_challenge`、`feedback_response`、`send_eima_data` 三个函数（本机实测的荣耀 rootagent 架构）；
- 必须在 TEE 收到 root 证据之前加载：建议获得 root 后立刻加载，最迟不要晚于开机后的第一轮 600s 周期（如果 root 之前 rootscan 已经正常跑过干净的一轮，不影响，下一轮被拦即可）。

**二进制与内核绑定**

内核模块加载会校验 vermagic、`CONFIG_MODVERSIONS` 符号 CRC 以及 `struct module` 布局。当前预编译的 ko 只匹配：

```
6.6.139-android15-8-g160d27909d27-abogki586174352-4k
```

其它荣耀机型/内核版本需要用同一份 `kc_tee_guard.c` 对着目标内核重新编译，不能直接复用这个二进制。

**它不做什么**

- 不隐藏 root、不改 SELinux、不拦截系统调用、不伪造其他属性；
- 不处理其它 App 自己的 root 检测逻辑；
- 不持久化：整机重启后模块消失，需要重新加载；软重启不会卸载已加载的内核模块。

## 资源占用

几乎可以忽略：

- 磁盘文件约 106 KB；
- 加载后核心镜像 `coresize` 约 12 KB；
- 没有模块线程、定时器、workqueue 或轮询；
- 只有 3 个 kprobe，仅在该荣耀 rootscan 定时器触发时被调用（实测约每 10 分钟一轮，3 个回调各一次），每次只写一行内核日志并返回，耗时微秒级；
- 不新增唤醒，待机期间完全不活动。

## 构建

准备与目标设备内核完全匹配的内核源码树或 kheaders（含 `.config` 和设备原版 `autoconf.h`）以及 `Module.symvers`，然后：

```sh
make -C /path/to/kernel-source M=$PWD ARCH=arm64 LLVM=1 modules
```

产物为 `kc_tee_guard.ko`。注意：

- 必须使用目标设备内核的 vermagic 和符号 CRC；
- 如果内核源码树的配置与设备不一致，会出现 `struct module` 大小不匹配（`Exec format error`）或符号 CRC 报错，需要恢复设备原 `.config` / `autoconf.h`。

## 使用

```sh
# 以 root 身份
insmod /data/adb/kc_tee_guard/kc_tee_guard.ko
cat /proc/modules | grep kc_tee_guard
dmesg | grep kc_guard
```

加载成功的 dmesg 会出现：

```
kc_guard: hooked request_challenge at ...
kc_guard: hooked feedback_response at ...
kc_guard: hooked send_eima_data at ...
kc_guard: armed (quiet rootagent mode)
```

之后每一轮 rootscan 周期（约 10 分钟）应看到：

```
rootagent-ca: do_work: 540: do_work status = 1
kc_guard: request_challenge -> 0
kc_guard: feedback_response -> 0
rootagent-ca: do_work: 598: do_work out!
kc_guard: send_eima_data(type=2) -> 0
```

如果看到 `antiroot is closing up`，说明走了失败收尾，TEE session 会被关闭并删除定时器，需要排查为什么没有命中 stub。

卸载：

```sh
rmmod kc_tee_guard
```

（注意：卸载后 rootscan 定时器会在下一轮恢复正常上报，TEE 可能会把本 boot 标成 rooted；整机重启后模块本来也不存在。）

## 验证记录

- 加载后连续三轮 600s 周期：01:30:41 / 01:40:47 / 01:50:53（第三轮在软重启后），均 `request_challenge -> 0`、`feedback_response -> 0`、`do_work out!`，EIMA `send_eima_data(type=2) -> 0`；无 `antiroot is closing up`、无 `root_monitor_finalize`；
- 整机重启后重跑提权链并加载：02:08:45 首轮同样正常；
- 保险箱密码显示、自动填充恢复正常；平行空间也不再提示“本机已 Root，不可用”；
- 期间 `/proc/root_scan` 为 0，SELinux `enforce=1`。

## 已知限制与注意

- 只在上述一台实机验证过；其它荣耀机型属于“按源码重编后大概率可用”，未实机验证；
- 荣耀后续 MagicOS 若修改 `rootscan.ko` 函数名或上报流程，需要重新分析适配；
- 该模块不会让设备的所有 root 检测失效，只是让 TEE rootagent 这一条判定保持“干净”；
- 不要把它用于未经授权的设备或规避他人系统的安全控制。

## 许可

本项目采用 **GPL-2.0-only**（见 `LICENSE`）。内核模块使用 `MODULE_LICENSE("GPL")`，并依赖内核 GPL-only 导出符号。
