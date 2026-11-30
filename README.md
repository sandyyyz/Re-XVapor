
# Re-XVapor: A Custom Operating System Based on xv6

## 项目简介

**Re-XVapor** 是一个正在开发中的类 Unix 操作系统，基于 [MIT xv6-riscv](https://github.com/mit-pdos/xv6-riscv) 深度改造而成。项目旨在探索和实现现代操作系统的核心功能，适配多核、多线程执行环境，具备良好的可移植性与模块化设计，适用于系统编程实验以及自定义内核功能开发。

截至目前：

- 实现并扩展了 **107 个系统调用**（含 `madvise(2)`、`mprotect(2)`、`mmap(2)` 家族、`clone(2)` 旗标集与 `epoll(7)` 家族）
- **RISC-V 与 LoongArch 双架构**：完整的 Linux 式 arch 抽象层，通用内核代码零架构分支
- **对称多处理（SMP）**：双架构均支持 `-smp 2` 多核启动、per-CPU 栈与 TLB 状态、硬件 ASID 隔离、**跨核 TLB shootdown IPI**（riscv SBI sPI / loongarch IOCSR 信箱）与 **ASID 池耗尽回收**（stop-the-world 重编号）
- 支持 `CLONE_VM` 跨进程地址空间共享（引用计数 mm、共享 brk）、`CLONE_FS`/`CLONE_FILES` 共享 cwd 与 fd 表、`mount(2)` 多盘挂载、内核线程与 futex
- 支持运行 **glibc** 和 **musl-busybox** 的常用命令，支持动态链接、共享库、现代 ELF 加载机制
- **25 项 / 266 检查点的自动化回归套件**在 双架构 × SMP=1/2 的全部四个组合下 **ALL GREEN**（`scripts/run-regression.sh`）
- 通过了 [libctest](https://github.com/sandyyyz/libctest) 框架的稳定性和功能性测试，并跑通了可移植版 [lmbench 3.0](docs/BENCHMARKS.md) 基准（`scripts/run-bench.sh`）

---

## 项目地址

- **GitHub**  
  [https://github.com/sandyyyz/Re-XVapor](https://github.com/sandyyyz/Re-XVapor)

- **GitLab (教育平台)**  
  [https://gitlab.eduxiji.net/T202510183995907/Re-XVapor](https://gitlab.eduxiji.net/T202510183995907/Re-XVapor/-/tree/develop?ref_type=heads)

---

## 项目特点

Re-XVapor 在 xv6 基础上完成了大量系统级功能扩展与重构，主要特性包括：

- [x] 多核调度与 HART/CPU 管理（双架构，含 per-ASID TLB 语义、跨核 shootdown IPI、ASID 池回收）
- [x] 进程家族树管理（支持 `getppid`、`waitpid`、`killpg` 等）
- [x] 支持内核级线程与 `clone` 系统调用（含跨进程 `CLONE_VM` 真共享地址空间、`CLONE_FS`/`CLONE_FILES` 共享 cwd/fd 表）
- [x] 支持 Futex，采用哈希表加速队列唤醒机制
- [x] 条件变量、信号量同步原语支持
- [x] 完善的信号机制：支持 signal mask、sigaction、信号队列等
- [x] 虚拟文件系统（VFS）架构 + ext4 文件系统挂载与访问（`mount(2)`/`umount2(2)` 多盘）
- [x] 支持用户态 ELF 动态链接，兼容 glibc/musl 程序
- [x] 支持管道、共享内存等进程间通信方式
- [x] 虚拟内存语义补全：`madvise(2)`（DONTNEED/WILLNEED）、`mprotect(2)` 属主规则（shmem detach、脏页写回）
- [x] 提供自动化系统调用表生成工具
- [x] 支持 QEMU 虚拟化运行，**RISC-V 和 LoongArch 双架构均已完整适配并通过回归**

---

## 内核架构设计

``` mermaid
graph TD
  A["硬件平台<br>RISC-V 或 LoongArch"]

  subgraph HAL["硬件抽象层（kernel/arch/riscv 与 kernel/arch/loongarch）"]
    B["时钟控制器"] 
    C["中断控制器"]
    D["串口驱动"]
    E["OpenSBI 接口 / 直启入口"]
  end

  subgraph Kernel["内核服务层"]
    F["进程线程调度器<br>(sched)"]
    G["虚拟内存管理<br>(mm)"]
    H["VFS 层 + ext4 支持<br>(fs)"]
    I["IPC 机制<br>信号/信号量/Futex"]
    J["系统调用接口<br>(syscall.c)"]
    K["ELF 加载器 + 动态链接"]
  end

  subgraph User["用户接口层"]
    L["用户空间库<br>libc 或 musl"]
    M["动态链接器<br>ld.so"]
    N["Shell + Busybox"]
    O["用户程序（测试/应用）"]
  end

  A --> B
  A --> C
  A --> D
  A --> E

  B --> F
  C --> F
  D --> F
  E --> F

  F --> G
  F --> H
  F --> I
  F --> J
  F --> K

  F -->|调度与唤醒| I
  I -->|Futex/信号| G
  H -->|挂载/访问| G
  K --> L
  J --> L
  L --> M
  M --> N
  M --> O


```
Re-XVapor 采用经典的宏内核结构，所有核心服务（进程调度、内存管理、文件系统、IPC 等）都运行在特权态中。

内核划分为三层：

- **硬件抽象层**：统一封装底层硬件接口，如中断控制器、串口、时钟等
- **内核服务层**：管理进程、内存、设备、系统调用等核心资源
- **用户接口层**：提供系统调用接口和用户初始化支持（支持 ELF 加载与动态链接）

整个内核功能模块高度模块化，便于增量开发、测试和维护。

---

## 目录结构

```

├── build/                  # 编译输出目录（切换 ARCH 前先 make clean）
├── docs/                   # 项目文档（FIXES.md 修复记录、ROADMAP.md 路线图）
│   └── image/              # 文档插图
├── kernel/
│   ├── arch/               # 架构层：riscv/ 与 loongarch/（入口、trap、vm、中断树、驱动）
│   ├── include/            # 内核头文件（arch.h 契约、proc、mm、thread 等）
│   ├── init/               # 启动与内核初始化（main.c：主/副核路径）
│   ├── proc/               # 进程/线程/调度（proc.c、thread.c、sched.c）
│   ├── mm/                 # 虚拟内存管理（VMA、mmap、shootdown.c 跨核 TLB 一致性）
│   ├── fs/                 # 文件系统（ext4 胶合层 + 隔离的 lwext4 源码）
│   ├── ipc/                # 信号、futex
│   ├── syscall/            # 系统调用分发与实现
│   ├── lock/               # 自旋锁与睡眠锁
│   └── lib/                # 内核通用库函数
├── scripts/                # 构建脚本、回归驱动（run-regression.sh、镜像生成）
├── user/                   # 用户空间程序源码
│   ├── init/               # 用户空间初始化程序（init）
│   ├── lib/                # 用户态兼容库
│   ├── src/                # 普通用户程序
│   └── test/               # 测试（regression/ 下 27 项回归测试源码）

````

---

## 开发路径

本项目最初基于 [MIT xv6-riscv](https://github.com/mit-pdos/xv6-riscv) 开发，逐步对其进行架构重构与功能增强，以下是从最初的单核、无线程、简化内核，到目前具备多核调度、现代 ELF 加载与 ext4 支持的完整演化过程。

---

### 第一阶段：基础内核功能增强

- [x] 支持内核线程 `clone()` 接口  
  ➤ 引入线程控制块（TCB）、实现与进程资源共享机制
- [x] 支持 Futex 原语与 hash-based 快速唤醒  
  ➤ 用于实现用户态高性能锁与条件同步
- [x] 信号机制初步支持  
  ➤ 包括 `kill`, `signal`, `sigaction`, `sigreturn` 以及 mask 控制
- [x] 条件变量与信号量支持  
  ➤ 用于替换原 `sleep-wakeup` 机制，支持更现代的同步语义
- [x] 多核支持与 CPU 启动  
  ➤ 支持通过 OpenSBI 管理 HART，完成多核调度框架搭建
- [x] 支持基本的 shell + musl-busybox 命令集

---

### 第二阶段：用户态与文件系统支持拓展

- [x] 虚拟文件系统（VFS）框架搭建  
  ➤ 支持多文件系统挂载，提供统一接口分发
- [x] 支持 ext4 文件系统读写（基于 lwext4）  
  ➤ 支持 inode 索引、块缓存、目录结构、文件内容访问
- [x] 支持 ELF 动态链接与用户态加载器  
  ➤ 加载 `.so`，支持 libc、musl 等通用运行时
- [x] 支持共享内存机制 `shmget`/`shmat`
- [x] 支持管道、socketpair，完善 IPC 接口集

---

### 第三阶段：开发工具链与测试支持

- [x] 自动生成 syscall 表（带注释/编号）  
  ➤ 通过脚本自动维护 `syscall.c`、`syscall.h`
- [x] 构建基础 libc 接口映射（如 printf、malloc 等）
- [x] 支持 libctest 框架与 oscomp/basic 测试
- [x] 文件系统镜像自动打包工具（mkfs）

---

### 第四阶段：系统模块重构与通用组件引入

- [x] 支持通用数据结构（如 `list.h`、`bitmap.h`、`rbtree.h`）
  ➤ 替换静态数组和 ad hoc 实现，提升可复用性与代码可读性
- [x] 引入 slab 分配器（kmalloc 之上的缓存分配）
- [x] 支持 LoongArch 架构完整适配与测试
- [x] 构建更丰富的用户态工具链（busybox `ls`/`cat`/`sh`、`/bin/true`、动态链接程序）
- [ ] 模块化构建系统，支持 feature-based build 配置
- [ ] 引入内核模块/驱动热插拔机制（Kernel Module Framework）

---

### 第五阶段：双架构化与 SMP（b10–b18）

- [x] Linux 式 `kernel/arch/` 抽象层重构（b10）
  ➤ 通用内核代码零架构分支：入口、trap、vm、线程模型（KSTACK/TRAPFRAME/trampoline）、中断树、驱动全部按 arch 契约分离
- [x] LoongArch 完整 bring-up（b10）
  ➤ 3 级页表、软件 TLB refill、fork/exec/wait、用户抢占、busybox shell + statx + poweroff
- [x] LoongArch virtio-pci 块设备（ECAM 扫描、BAR 分配、legacy transport）
- [x] `mount(2)` 多盘挂载与高内存 bank（b13/b14）
- [x] 双架构自动化回归（b15）：`scripts/run-regression.sh` 支持 `ARCH=`，22 项测试 / 214 检查点
- [x] LoongArch SMP（b16）：per-CPU trap/refill 栈、单调 `mmid` + `tlb_gen` TLB 一致性判定、boot-cpu tick、kstack 池锁
- [x] 双架构 per-ASID TLB（b17）：riscv satp 带 ASID + trampoline 同值跳写；loongarch CSR ASID
- [x] `CLONE_VM` 真共享地址空间（b18）：mm 指针化 + 引用计数 teardown、`arch_thread_tf_retarget` 跨表 trapframe 迁移、sharer 的 exec 换 mm
- [x] 回归矩阵 4/4 全绿：**riscv/loongarch × SMP=1/2 各 214/214**

---

### 第六阶段：语义补全与 SMP 深水区（b19–b25）

- [x] 变参 `panic()` 与 printf 宽度修饰符（b19）
  ➤ `%lu`/`%llu`/`%zu`/`%u`，内核诊断不再受限于裸 `%d`/`%x`
- [x] `CLONE_FILES` / `CLONE_FS`（b21）
  ➤ 引用计数的 fd 表与 fs_struct 共享，`sys_getcwd` 语义修正
- [x] `madvise(2)`（b22）
  ➤ `MADV_DONTNEED` 按页丢弃、`MADV_WILLNEED` 预读、hint no-op
- [x] extioi 中断路由均衡 + 信号子系统 SMP 双修（3ee51ec）
  ➤ PCIe INTx 路由到副核；t->lock/siglock AB-BA 死锁与 `thread_sleep` 丢失唤醒修复
- [x] brk 移入 mm_struct（b23）
  ➤ `CLONE_VM` 共享者共享 break；growproc 全程持 mm->lock
- [x] 跨核 TLB shootdown IPI（b24，路线图 B1）
  ➤ riscv SBI sPI（legacy 0.4 后备）/ loongarch IOCSR IPI；`mm_tlb_dirty()` 升级为同步射杀 + 有界等待
  ➤ 顺带定位并修复真 bug：mprotect(PROT_NONE) 的 PERM_DROP 双释放 shmem 页（freelist 双挂 → 活页被当空闲页弹出）
- [x] ASID 池回收（b25，路线图 B3）
  ➤ 耗尽时 stop-the-world（IPI park 全部 cpu + 全 TLB flush）→ 无锁重编号活 mm + bump tlb_gen → 恢复；不再永久降级 asid 0
- [x] exec 早期失败路径审计（b26，路线图 C4）
  ➤ ftable 槽泄漏与动态 exec 的 NFILE 泄漏修复；可失败步骤全部前置于 free_allother_threads_group + trapframe 迁移（huge-argv 崩溃窗口消除）；-errno 返回
- [x] riscv shootdown IPI 真实交付（b27）
  ➤ OpenSBI 1.3 sPI 返回 SUCCESS 但不投递 → legacy 0.1 send_ipi 优先；教训：timer tick 是 lazy backstop 会掩盖死 IPI，回归现查 "ack timeout" WARN 计数
- [x] 真 vfork（b29，路线图 A2）
  ➤ `CLONE_VM|CLONE_VFORK` 走 b18 共享（零拷贝）+ 允许 stack==0（子进程跑父栈即契约）+ 父进程按 waitpid 纪律挂起至子 exec/exit
- [x] kstack 池定容分析 + NTHREADS 64→128（b30，路线图 C3）
  ➤ 池 == tcb 上限（按构造不可能是瓶颈、无泄漏路径）；真正的旋钮是 NTHREADS 本身
- [x] wait4 统一 + set_robust_list（b31）
  ➤ `waitpid(-1, WNOHANG)` 修复（原对活子进程误报 ECHILD）；robust futex 退出遍历：OWNER_DIED + 唤醒等待者，pthread robust mutex 端到端恢复
- [x] epoll(7)（b32，水平触发）
  ➤ `epoll_create1`/`epoll_ctl`/`epoll_pwait` 复用 ppoll 就绪机制（fd_revents + ppoll_chan 切片睡眠）；管道端感知就绪（只读端不再报 POLLOUT，ppoll 同步修正）；mkdir 让出 asm-generic 20 号给 epoll
- [x] 回归矩阵 4/4 全绿：**riscv/loongarch × SMP=1/2 各 322/322**（27 项测试）
- [x] lmbench on loongarch + 唤醒优先级（b33）
  ➤ lmbench 子集双架构跑通；lat_udp 200ms（整 2 tick）根因：tick 抢占后的 CPU 忙转者仍排 FIFO 就绪队前部，事件唤醒线程每腿等满一个自旋片——`thread_wakeup_chan` 改**队头插入**，200383µs → 361µs（554×）；msync(227) 表桩静默 ENOSYS

---

### 长期目标

- ☑ ~~真 `vfork`（`CLONE_VM|CLONE_VFORK` 共享 mm + 父进程挂起至 child exec/exit，b29）~~
- ☑ ~~`epoll`（`epoll_create1`/`epoll_ctl`/`epoll_pwait`，水平触发，b31–b32）~~；wait4 任意/特定子进程统一 + `set_robust_list` 退出遍历（robust mutex EOWNERDEAD 端到端）—— [ROADMAP](docs/ROADMAP.md) 全部条目已清空（A/B/C 三组基础设施完成）
- ☑ ~~SMP 深水区：TLB shootdown IPI、中断路由均衡、ASID 池回收~~（b24/b25 完成）
- ☐ 实现完整的 TCP/IP 网络协议栈（或集成 lwIP）
- ☐ 移植到真实硬件（如 FPGA + RISC-V SoC）
- ☐ 支持图形界面（SDL/FrameBuffer 模拟实现）
- ☐ 提供远程调试接口 GDB stub + QEMU debug port 支持

---

### 开发节奏说明

本项目遵循模块化推进策略：每个阶段集中解决一类问题，例如“线程调度与同步机制”，“文件系统接入与挂载”，在实现基本功能后逐步优化性能与抽象能力，以确保内核保持可运行性和可测试性。


---


## 环境与配置

- RISC-V 交叉工具链：`riscv64-unknown-elf-` 或 `riscv64-linux-gnu-`
- LoongArch 交叉工具链：`loongarch64-linux-gnu-`（gcc-13/gcc-14 后缀均可自动探测）
- QEMU 8.2+（`qemu-system-riscv64` / `qemu-system-loongarch64`；低版本无法启动）

--- 
## 构建与运行

### 编译内核

```bash
make all                    # RISC-V（默认）
make all ARCH=loongarch     # LoongArch
make all SMP=1 CPUS=2       # 带副核支持的 SMP 内核（配 QEMU -smp 2）
```

> 切换 ARCH 前先 `make clean`（或 `rm -rf build`），残留的目标文件会交叉链接失败。

### 运行内核

```bash
make qemu                      # RISC-V，单核
make qemu ARCH=loongarch       # LoongArch，单核
make qemu SMP=1 CPUS=2         # 双核
```

### 自动化回归（推荐）

```bash
scripts/run-regression.sh                    # RISC-V，27 项测试 / 322 检查点
ARCH=loongarch scripts/run-regression.sh     # LoongArch
SMP=2 scripts/run-regression.sh              # 双核（两种架构均可组合）
```

脚本会重建内核、恢复 pristine 镜像、注入测试二进制与 glibc，并对输出逐项断言。

### 文档防腐校验

```bash
make doccheck       # 校验 README 数字（syscall 数/测试数）与树一致，刷新并核对 syscalls.md
```

### 性能基准（lmbench 3.0）

```bash
scripts/run-bench.sh         # 交叉编译可移植 lmbench 子集并跑一轮 QEMU 基准
```

结果与分析见 [BENCHMARKS.md](docs/BENCHMARKS.md)。

### 清理编译结果

```bash
make clean
```

---

## 文档目录（docs/）

### 系统基础

* [xv6 设计简析](docs/xv6.md)
* [RISC-V 架构基础](docs/riscv.md)
* [OpenSBI 简介](docs/sbi.md)
* [其他杂项](docs/misc.md)

### 内核设计（现状文档）

* **开发流程与规范**：[开发工作流（批次纪律、加 syscall/测试、调试技巧）](docs/dev-workflow.md)
* **内存与 SMP**：[TLB 一致性设计（mmid/tlb_gen、shootdown IPI、ASID 回收）](docs/mm-tlb.md)
* **锁**：[锁清单与持锁纪律](docs/locking.md)
* **架构移植**：[arch 抽象层契约（新架构移植指南）](docs/arch-port.md)
* **系统调用清单**：[Syscall Reference（自动生成）](docs/syscalls.md)

### 内核子系统设计（早期历史笔记，见各篇横幅）

* **进程管理**：[进程与线程调度](docs/proc&thread.md)
* **内存管理**：[基于 VMA 的内存管理](docs/vma.md)
* **文件系统**：

  * [虚拟文件系统](docs/vfs.md)
  * [Ext4 文件系统集成](docs/ext4.md)
  * [用户态 ELF 加载机制](docs/elf.md)
* **通信与同步**：

  * [条件变量](docs/cond.md)
  * [信号量](docs/semaphore.md)
  * [信号机制](docs/signal.md)
  * [Futex 原理与实现](docs/futex.md)
* **通用数据结构**
  * [通用链表](docs/list.md)
  * [通用队列](docs/queue.md)
  * [通用哈希表](docs/hash.md)
   
### 实验过程与调试记录

* [系统调用支持与自动生成工具](docs/syscall.md)
* [测试集支持过程（如 oscomp/basic）](docs/oscomp.md)
* [lmbench 性能基准与分析](docs/BENCHMARKS.md)
* [开发中遇到的问题与修复原始资料](docs/debug.md)
* [开发中遇到的问题与修复的总结](docs/debug_summary.md)
* [分批修复与功能记录（FIXES）](docs/FIXES.md)
* [后续路线图（ROADMAP）](docs/ROADMAP.md)
* [项目总体开发日志](docs/devlog.md)
---

## 设计幻灯片和演示视频

[**幻灯片和视频**](https://pan.baidu.com/s/11vAKy2br9p37ZwtR42LLcA?pwd=s3zw)

## 参考项目与资料

* [MIT xv6](https://github.com/mit-pdos/xv6-riscv)
* [Linux Kernel Source](https://github.com/torvalds/linux)
* [Operating Systems: Three Easy Pieces](https://pages.cs.wisc.edu/~remzi/OSTEP/)
* [riscv-sbi-doc](https://github.com/riscv-non-isa/riscv-sbi-doc)
* [OpenSBI 原理与入门](https://tinylab.org/introduction-to-riscv-sbi/)

此外，本项目中 **线程调度设计** 借鉴了往届项目 [LostWakeupOS](https://gitlab.eduxiji.net/202310336101112/LostWakeup.git)，特此致谢！

---

## 作者

**黄梓胜 - 吉林大学**

* 📧 邮箱：[huangzs2122@mails.jlu.edu.cn](mailto:huangzs2122@mails.jlu.edu.cn)
* 🔗 GitHub：[sandyyyz](https://github.com/sandyyyz)

欢迎交流、反馈与技术探讨！

