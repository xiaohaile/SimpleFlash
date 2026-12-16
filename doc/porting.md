# SimpleFlash 移植指南

本库的平台相关代码只有 `nor_flash_bus_t` 里的回调，核心层（`src/`）与 W25Q 后端
不含任何 MCU、寄存器、HAL 或 RTOS 依赖。移植时**不需要修改** `include/` 与 `src/`。

## 1. 目录

```
SimpleFlash/
├── include/nor_flash.h              唯一对外头文件
├── src/                             核心层 + parts 后端（平台无关）
├── port/nor_flash_port_template.c   移植样板（不编译进库）
├── test/                            主机端内存模拟测试
├── doc/README.md                    设计/结构说明
└── doc/porting.md                   本文件
```

## 2. 对接步骤

1. 把 `include/`、`src/` 加入工程头文件路径；编译 `src/nor_flash.c`、`src/parts/w25q.c`。
2. 实现平台能力：
   - SPI 全双工收发（8-bit、MSB first、Mode 0：空闲时 SCK 为低电平，在上升沿采样）；
   - 片选引脚控制（低电平选中，拉高释放）；
   - 微秒级忙等延时（精度 ±20% 即可；不得阻塞调度器或进入低功耗）。
3. 填写 `nor_flash_bus_t`（或者复制 `port/nor_flash_port_template.c` 改造后调用
   `nor_flash_port_bind()`）：

```c
static int  my_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
static void my_cs(void *ctx, int active);
static void my_delay_us(void *ctx, uint32_t us);

nor_flash_bus_t bus = {
    .ctx      = /* 平台上下文，可为 NULL */,
    .xfer     = my_xfer,
    .cs       = my_cs,
    .delay_us = my_delay_us,
    .lock     = NULL,        /* 可选 */
    .unlock   = NULL,        /* 可选 */
    .wp       = NULL,        /* 可选：硬件 WP 引脚 */
    .reset    = NULL,        /* 可选：硬件 RESET 引脚 */
};
```

4. 调用 `nor_flash_open()` 探测并打开器件，结束后 `nor_flash_close()`。

## 3. 回调契约（必读）

### 3.1 `xfer(ctx, tx, rx, len)`

- 必须支持 `tx == NULL`（只接收，例如读数据阶段发送 dummy 字节）和
  `rx == NULL`（只发送，例如发指令/地址阶段）。
- 当某一侧为 `NULL` 时，平台应发送 dummy 字节（通常为 `0xFF`）以产生时钟，
  并丢弃另一侧收到的数据。
- 返回 `0` 表示成功，非 `0` 表示失败；驱动会将其映射为 `NOR_FLASH_ERR_IO`。
- 一次调用内 `len` 可大可小；256 字节页写会被拆成多条命令，驱动不会传入超出
  单条 SPI 事务的范围，但平台侧可不限制长度。

### 3.2 `cs(ctx, active)`

- `active = 1`：CS 拉低选中器件；`active = 0`：CS 拉高释放。
- 驱动会在命令序列前后自行调用，不要在 `xfer()` 内部私自翻转 CS。
- 不得改变 SCK 极性或相位。

### 3.3 `delay_us(ctx, us)`

- 纯忙等，微秒级精度 ±20% 即可，常用于上电延时、命令间延时和轮询间隔。
- 不得睡眠/让出调度器；调用频率较高，需保证可重入。
- 驱动内部大延时可能达到数百毫秒级，需支持较大的 `us`（分段循环即可）。

### 3.4 可选回调

| 回调 | 为 NULL 时 | 用途 |
|------|-----------|------|
| `lock/unlock` | 不加锁 | 多任务/中断与主循环共用 SPI 总线时，进入/退出临界区；成功返回 0 |
| `wp(active)` | 忽略 | 控制硬件写保护引脚（WP#）：`active=1` 表示有效（拉低） |
| `reset(active)` | 忽略 | 控制硬件复位引脚（RST#）：`active=1` 表示有效 |

> 如果平台没有 WP/RST 引脚，保持为 `NULL` 即可；软件复位命令（0x66/0x99）
> 不依赖 `reset` 回调。

## 4. 初始化配置

```c
nor_flash_cfg_t cfg;
nor_flash_cfg_default(&cfg);       /* SINGLE / AUTO 地址 / 100% 超时 */
cfg.io_mode = NOR_FLASH_IO_SINGLE; /* 可选 DUAL / QUAD，需器件支持 */
cfg.addr_mode = NOR_FLASH_ADDR_AUTO;
cfg.timeout_scale = 100u;          /* 高温/劣质供电可调到 200 */

nor_flash_t *dev = NULL;
int rc = nor_flash_open(&dev, &bus, &cfg);
```

```c
switch (rc) {
case NOR_FLASH_OK:             break;
case NOR_FLASH_ERR_IO:         /* 检查 SPI 接线、片选、时钟与延时 */ break;
case NOR_FLASH_ERR_NOT_FOUND:  /* JEDEC ID 不在描述符表，需新增型号 */ break;
case NOR_FLASH_ERR_NOMEM:      /* 调大 NOR_FLASH_MAX_DEVICES */ break;
default:                       break;
}
```

- `nor_flash_open()` 会拷贝 `nor_flash_bus_t` 内容，因此 `bus` 可以定义在栈上。
- `cfg.max_sclk_hz` 设为 0 表示使用描述符中的保守值；**驱动不会切换时钟**，
  SPI 实际速率由平台自身初始化决定。
- 打开后可用 `nor_flash_get_info()` 读取识别结果（型号、容量、页大小、能力位等）。

## 5. 时序与超时提示

- 上电后驱动会自动延时 5 ms 再读 JEDEC ID；若器件电源爬升慢，可在调用
  `nor_flash_open()` 前自行增加延时。
- 擦除/写入等待时间来自描述符时序表，`timeout_scale` 按百分比缩放。
- 发生超时后驱动进入 `NEED_RECOVER` 状态，下一次读写前会自动执行软件复位。

## 6. 可选：多实例与并发

- 静态实例池大小由 `NOR_FLASH_MAX_DEVICES` 决定（默认 2），可通过
  `target_compile_definitions` 或 `-D` 覆盖。
- 多个任务/中断并发访问同一 SPI 总线时，需实现 `lock/unlock`（临界区或互斥量），
  并在 `xfer()` 内部确认平台传输本身是原子的。

## 7. 自检清单

- [ ] SPI Mode 0、8-bit、MSB first 与平台配置一致
- [ ] `cs()` 在每条命令边界正确拉低/拉高，命令间留有高电平时间（由驱动延时保证）
- [ ] `xfer()` 支持 `tx == NULL` 与 `rx == NULL`
- [ ] `delay_us()` 为非阻塞调度之外的真实忙等，精度满足要求
- [ ] 平台 SPI 时钟不超过器件上限，且不超过配置的保守值
- [ ] 主循环/任务中调用 `nor_flash_open()` 后，能读到正确 JEDEC ID
- [ ] 在不同地址执行擦除、跨页写入、回读校验均通过
