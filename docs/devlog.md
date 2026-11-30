
---

### 1. 项目概述（Project Overview）

## 项目概述

本操作系统最初基于 MIT 的教学操作系统 xv6 开发，目标是逐步扩展其功能并向现代 Unix/Linux 内核行为靠拢。主要特性包括：

- 多线程支持（thread API）
- 兼容 POSIX 的信号系统
- futex支持
- 多进程调度与 syscalls 接入
- ELF 可执行文件加载
- 支持现代ext4文件系统
- musl / glibc 动态链接器兼容
- 用户空间堆栈、trapframe 恢复等完整上下文切换逻辑

---

### 2. 演化路线图（Evolution Timeline）

``` mermaid
timeline
    title Re-XVapor 演化路线

    section 阶段一：xv6 基础重构
      学习xv6-riscv整体架构和具体实现: 2025-01-01
      移除用户空间程序与简化系统调用逻辑: 2025-01-25
      添加通用数据结构支持: 2025-01-30

    section 阶段二：线程系统实现
      引入 TCB 支持多线程: 2025-02-15
      实现 thread scheduler 与 join/exit/wakeup: 2025-03-20

    section 阶段三：ext4 文件系统支持
      引入 VFS 框架: 2025-04-17
      集成 lwext4 支持 ext4: 2025-05-16

    section 阶段四：POSIX 信号机制支持
      实现 sigaction/sigreturn 等 syscall: 2025-05-25
      支持用户态信号栈构建与恢复: 2025-06-04

    section 阶段五：兼容性增强
      支持 ELF 动态段解析与 auxv 构造: 2025-06-17
      支持动态链接器与 glibc busybox: 2025-06-25

    section 阶段六：现代应用与测试
      支持大赛 basic 测例: 2025-06-26
      支持 busybox 与 libctest: 2025-06-26

    section 阶段七：调试与稳定性提升
      修复死锁与页表问题: 2025-06-30
      增加日志与调试宏: 2025-06-30


```
## 演化阶段

### 阶段一：xv6 基础重构
- 移除原始 xv6 的用户空间程序与简化系统调用逻辑
- 添加一些通用的数据结构，为后续实现系统功能提供便利

### 阶段二：线程系统实现
- 引入 tcb（thread control block）结构体
- 支持一个进程中包含多个线程
- 自研 thread scheduler 与 join/exit/wakeup 逻辑

### 阶段三：ext4文件系统支持
- 引入vfs
- 移植lwext4

### 阶段四：POSIX 信号机制支持
- 实现 sigaction、sigprocmask、sigpending、sigreturn 等系统调用
- 支持信号 handler 的用户栈构建与上下文恢复
- 兼容 glibc/musl 提供的信号行为

### 阶段五：兼容性增强
- 支持动态链接器（libc.so）加载并运行 glibc busybox
- 支持完整 ELF 动态段解析、auxv 启动参数构造

### 阶段六：支持一些现代应用与测试样例
- 支持大赛basic测例
- 支持busybox测例
- 支持libctest

### 阶段七：调试与稳定性提升
- 修复内核死锁、信号丢失、页表映射混乱等问题
- 增加日志系统、调试宏（DEBUG_SIGNAL、DEBUG_TRAP等）

### 阶段八：双架构化与 SMP（b10–b18）
- Linux 式 kernel/arch/ 抽象层重构：通用代码零架构分支
- LoongArch 完整 bring-up：3 级页表、软件 TLB refill、virtio-pci 块设备
- mount(2) 多盘挂载与高内存 bank
- LoongArch SMP：per-CPU trap/refill 栈、mmid + tlb_gen TLB 一致性判定
- 双架构 per-ASID TLB（riscv satp ASID / loongarch CSR ASID）
- CLONE_VM 真共享地址空间：mm 指针化 + 引用计数、跨表 trapframe 迁移
- 自动化回归矩阵：双架构 × SMP=1/2 四组合全绿

### 阶段九：语义补全与 SMP 深水区（b19–b25）
- 变参 panic 与 printf 宽度修饰符
- CLONE_FILES / CLONE_FS 引用计数共享；madvise(2)
- extioi 中断路由均衡；信号子系统 SMP 死锁与丢失唤醒修复
- brk 移入 mm_struct（CLONE_VM 共享 break）
- 跨核 TLB shootdown IPI（riscv SBI sPI / loongarch IOCSR 信箱），
  并修复 mprotect(PROT_NONE) 双释放 shmem 页的分配器损坏链
- ASID 池耗尽回收：stop-the-world 重编号活 mm，不再永久降级 asid 0
- 回归矩阵扩至 25 项测试 / 266 检查点，四组合全绿

### 阶段十：exec 审计、IPI 交付与真 vfork（b26–b29）
- exec 早期失败路径审计：ftable 槽泄漏、动态 exec 的 NFILE 泄漏、
  trapframe 迁移后的崩溃窗口（huge-argv 在最后一步失败会走已断链的
  返回路径）——重排为"全部可失败步骤先于 free+transfer"
- riscv IPI 交付修复：OpenSBI 1.3 的 sPI 返回 SBI_SUCCESS 但不投递，
  改 legacy 0.1 send_ipi 优先（教训：timer tick 是 lazy backstop，
  会把死 IPI 伪装成绿矩阵——回归现查 "ack timeout" WARN 计数）
- 真 vfork（A2）：CLONE_VM|CLONE_VFORK 走 b18 共享（零拷贝）、
  允许 stack==0（子进程跑在父栈上即契约本身）、父进程按 waitpid
  纪律在 do_clone 内挂起至子 exec（b18 分离，父映像完好）或退出；
  thread_sleep 返回时重新持有传入锁（非 xv6 约定）是循环写法的坑
- kstack 池定容分析（C3）：池 == tcb 上限（按构造不可能是瓶颈），
  真正的旋钮 NTHREADS 64→128（双架构多线程余量）
- 回归矩阵 26 项测试 / 282 检查点，四组合全绿 + 0 WARN

### 阶段十一：语义收尾（b31–b32）
- wait4 统一：pid==-1 任意子进程 + 特定 pid 单实现（修复
  waitpid(-1, WNOHANG) 对活子进程误报 ECHILD），-ECHILD 返回
- set_robust_list：线程退出遍历 robust 链表，OWNER_DIED + 唤醒，
  pthread robust mutex EOWNERDEAD 端到端
- epoll（水平触发）：注册集 + fd_revents 扫描 + ppoll_chan 切片
  睡眠；EPOLL_CTL 常量对调坑（Linux ADD=1/DEL=2/MOD=3）与
  pipeready 管道级不分端问题（fd_revents 端感知修正）
- mkdir 让出 asm-generic 20 号（epoll_create1）；27 项测试 /
  322 检查点，四组合全绿 + 0 WARN

### 阶段十二：loongarch 上的 lmbench（b33）
- lmbench 子集移植到 loongarch（Makefile ARCH 分支、
  -mno-lsx/-mno-lasx、-D_GNU_SOURCE；run-bench.sh 支持双架构）
- lat_udp 200ms（整 2 tick）问题：微秒级探针链（rdtime.d 时间戳
  + 调度器/唤醒/恢复三点点位）定位为**唤醒优先级缺失**——
  benchmp 中介进程 l_overhead 的 gettimeofday 忙转被 tick 抢占
  后仍排在 FIFO 就绪队列前部，事件唤醒的 IPC 线程每腿等一整
  个自旋时间片；修复为 thread_wakeup_chan 队头插入
  （tcb_q_change_state_front），lat_udp 200383µs → 361µs（554×）
- 试错记录：need_resched 无条件让出（usertrapret 内 yield）是
  错误方案——发送方在到达自身睡眠点前被排到队尾，忙转者照样
  烧满一个片（实测正好 100ms 一拍）；乒乓对的天然睡眠点即是
  让出点，队头插入是唯一需要的改动
- msync(227) 表桩静默返回 ENOSYS（lat_pagefault 故意探测它，
  全套日志曾刷 70031 行 WARN）

---

### 3. 架构设计（System Architecture）

``` mermaid
graph TD
  A["硬件平台<br>RISC-V 或 LoongArch"]

  subgraph HAL["硬件抽象层"]
    B["时钟控制器"] 
    C["中断控制器"] 
    D["串口驱动"]
    E["OpenSBI 接口"]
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
## 系统架构

当前系统由以下核心模块组成：

- **内核层**
  - Trap/Exception 处理：trap.c
  - 线程调度：thread.c / scheduler.c
  - 信号系统：signal.c / signal.h
  - 虚拟内存系统：vm.c / pagetable.c
  - 文件系统：fs.c / file.c

- **用户层**
  - libc 实现：syscall stub / uapi
  - ELF loader 支持 musl / glibc 动态链接器
  - 用户线程栈自动构造与返回机制

模块之间通过结构体（如 proc、tcb、sigaction、sigpending）协作。

---

### 4. 关键改动与设计点（Design Highlights）

## 关键设计点

### 4.1 信号处理机制
- 支持默认处理、自定义 handler、忽略信号三种方式
- 通过信号 frame 构造完整的 ucontext，在 handler 返回后恢复上下文
- 支持 siginfo 与 SA_SIGINFO 行为（传入 handler 的额外参数）

### 4.2 Trap/信号切换流程
- 用户程序 trap → 内核检测 pending 信号 → 构建 signal frame → 切回用户 signal handler
- handler 返回后触发 sigreturn → 内核恢复上下文 → 继续执行原用户程序

### 4.3 支持 musl/glibc 的兼容性
- 实现 auxv、AT_SYSINFO、AT_ENTRY 等传参机制
- 处理 __restore_rt / __libc_start_main 的特殊调用

### 4.4 用户空间工具链适配
- 通过交叉编译方式构建 busybox+musl/glibc 二进制
- 自动生成 syscall stub 与动态链接入口

---

### 5. 问题记录与解决方案（Issues and Fixes）

## 遇到的问题与解决

开发中遇到的大大小小的bug不计其数，只选择一些难以调试或者具有代表性的bug进行列举和总结。  

> **debug原始资料见：
[debug.md](debug.md)**  

> **debug总结见
[debug_summary](debug_summary.md)**


### Bug #1 scheduler中空指针引用
- *描述*

---

### 6. 后续规划（Future Work）

## 后续目标

- [ ] 支持loongarch
- [ ] 支持更多测例
- [ ] 引入网络栈
- [ ] 支持多设备多文件系统挂载

---

### 7. 附录与参考（Appendix / References）

## 参考资料

- [xv6 book](https://pdos.csail.mit.edu/6.828/2023/xv6/book-rev11.pdf)
- [man7.org - signal(7)](https://man7.org/linux/man-pages/man7/signal.7.html)
- [musl source code](https://git.musl-libc.org/cgit/musl/)
- glibc `ucontext.h` 源码与 ABI 说明

---
