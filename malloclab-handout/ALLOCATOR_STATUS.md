# Malloc Lab 当前实现现状（截至 2025-12-29）

> 目标：把当前 `mm.c` 的实现状态、关键设计点、已验证情况、已知限制和下一步可改进方向记录下来，方便后续继续迭代。

## 1. 当前 allocator 结构概览

- **对齐**：8-byte 对齐（块大小按 8 向上取整）
- **块格式**：边界标记（boundary tags）
  - 每个块都有 `header` 和 `footer`
  - `header/footer` 中编码：`size | alloc_bit`
- **空闲块额外字段**：空闲块 payload 前部存双向链表指针
  - `pred` / `succ`（用 `void*`）
  - 这使得**最小空闲块**需要容纳：`header + footer + pred + succ`
- **空闲组织方式**：
  - **分离空闲链表 (segregated free lists)**，一共 `LISTMAX = 16` 个 size class
  - 按块大小映射到桶（大致按 16B 起、逐级倍增的区间）

## 2. 分配 / 释放策略

### 2.1 `mm_malloc`

- **asize 计算**：
  - 先包含开销（header+footer）并按 8 对齐
  - 再保证 `asize >= MINFREE`（确保即使分割后余块仍能放下 free-list 指针）
- **查找策略**：
  - 从 `list_index(asize)` 对应桶开始向更大的桶扫描
  - 每个桶内采用“有限步 best-fit”
    - `BEST_FIT_STEPS = 8`
    - 只检查该桶链表前 8 个节点，在可容纳的块里挑最小的
    - 如果遇到 **exact-fit** 立即返回
- **放置策略**：
  - 从空闲链表移除命中的 free block
  - 若剩余空间 `>= MINFREE` 则**分割**：
    - 前半部分变成 allocated block
    - 后半部分变成 free block，并立即 coalesce（以防与后邻居相接）后插回对应桶

### 2.2 `mm_free`

- 标记为 free（写 header/footer）
- `coalesce`（立即合并）
- 将合并后的块插入对应 size class 的空闲链表头

### 2.3 `coalesce`

- 仍然是经典 4 种情况合并：
  - prev alloc / next alloc
  - prev alloc / next free
  - prev free / next alloc
  - prev free / next free
- **显式链表一致性**：
  - 合并涉及到相邻 free 块时，会先从空闲链表中 `remove_free` 这些旧节点
  - 再形成新 free 块，最后由调用方 `insert_free`

## 3. `realloc` 当前行为

优先级（从高到低）：

1. `ptr == NULL` → 退化为 `mm_malloc(size)`
2. `size == 0` → `mm_free(ptr)` 并返回 `NULL`
3. **缩小**：
   - 如果 `asize <= oldsize`：尽量原地完成
   - 若可分割出 `>= MINFREE` 的余块：创建新 free 块 → coalesce → 插入空闲链表
4. **扩容（原地）**：
   - 若 next block 是 free 且合并后足够：移除 next free 节点 → 合并 → 必要时再分割余块并插回
   - 若 next block 是 epilogue（堆尾）：尝试直接 `mem_sbrk` 扩堆并原地增长（避免 malloc+copy+free）
5. **兜底**：`mm_malloc` 新块 → `memcpy` → `mm_free` 旧块

## 4. 已验证情况

- 本地（当前环境）因为缺少 32-bit libc headers，原始 `Makefile` 的 `-m32` 会导致编译失败。
- 采用 `make CFLAGS='-Wall -O2'` 能在 64-bit 环境构建并运行 driver。
- 已通过提供的 short traces：
  - `./mdriver -V -f short1-bal.rep` → valid = yes
  - `./mdriver -V -f short2-bal.rep` → valid = yes

> 说明：short trace 只能证明基础正确性；性能与更多 corner case 需要用完整 traces 验证。

## 5. 已知风险 / 注意点

- **指针宽度**：driver 的 `IS_ALIGNED` 在 64-bit 下用 `unsigned int` cast 会有 warning（driver 自身问题）；allocator 内部 pred/succ 使用 `void*`，已按 32/64-bit 兼容处理。
- **边界标记成本**：allocated block 也保留 footer，空间利用率会受影响（但实现最稳）。
- **分桶策略较粗**：当前 `LISTMAX=16` 且映射为近似指数桶，可能对碎片/吞吐的权衡还没调优。
- **best-fit 步数固定**：`BEST_FIT_STEPS=8` 是一个经验值，不一定对所有 traces 最优。

## 6. 可改进方向（建议优先级）

### A. 先跑完整 traces 收集数据（必要前置）
- 在目标评测环境（能 `-m32`）跑完整 trace suite，记录：util、thru、perf index、错误情况。

### B. 调参（低风险收益高）
- 调 `BEST_FIT_STEPS`：4/8/16 做对比，找 throughput 与 util 的更优平衡点。
- 调 `CHUNKSIZE`：对吞吐和外部碎片会有明显影响。
- 调 `LISTMAX` 与 `list_index` 的映射（更细的低端桶通常对 util 更友好）。

### C. `realloc` 深度优化（中风险收益中高）
- 当前已支持“向后合并”和“堆尾扩容”，还可以尝试：
  - 向后合并不够时：若 next 是 epilogue，扩堆后再合并（更 aggressive）
  - 尝试向前合并（需要 `memmove`，但可能减少一次重新分配）

### D. 减少 footer（高收益高风险）
- 使用“prev_alloc 位”去掉 allocated block 的 footer：
  - 利用 header 低位记录前块是否 allocated
  - coalesce 时无需读取前块 footer
  - 空间利用率通常会明显提升
- 风险点：实现复杂度上升，容易写错边界条件。

### E. 加调试检查（开发期强烈建议）
- 增加 `mm_checkheap(int verbose)`（只在 debug/本地用）
  - 检查：块对齐、header/footer 一致性、free list 中块确实是 free、free list 无重复/环、相邻 free 块不应未合并等

## 7. 快速复现命令（本机）

- 构建（绕过 -m32）：
  - `make clean && make CFLAGS='-Wall -O2'`
- 运行 short traces：
  - `./mdriver -V -f short1-bal.rep`
  - `./mdriver -V -f short2-bal.rep`
