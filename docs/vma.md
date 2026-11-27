## 使用基于VMA的内存管理

> **历史笔记**：本文写作于项目早期（双架构化 b10 / SMP b16 之前），是当时的
> 设计学习笔记，部分实现细节已与现状不符（锁序、SMP、TLB 一致性等经过
> b16–b25 多轮重做）。现状设计见 [mm-tlb.md](mm-tlb.md)、[locking.md](locking.md)、
> [arch-port.md](arch-port.md)，逐批演进记录见 [FIXES.md](FIXES.md)。


![vma](image/image-40.png)

1. 各进程共享的内存区域
- sigreturn 
- trampline

2. trapframe for each thread
3. vma  
- text
- heap
- anon or file (for mmap)
- interp (for dynamic link)

现在的问题就是如何管理各个线程的独有内存空间？

参照https://www.cnblogs.com/LoyenWang/p/12037658.html
