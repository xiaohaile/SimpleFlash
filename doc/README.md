# SimpleFlash —— 通用 SPI NOR Flash 驱动

平台无关的 SPI NOR Flash 驱动：核心层（`src/`）与 W25Q 后端只依赖 C 标准库，
不含任何 MCU 寄存器、HAL/LL、RTOS 绑定。移植时只需实现 `nor_flash_bus_t` 的
3 个必选回调，详见 [`porting.md`](porting.md)。

当前已录入 3 个 W25Q 型号描述符：W25Q80DV、W25Q64JV、W25Q256JV；
MX25L / GD25Q 等其他系列可按 `parts/` 结构扩展。

## 目录结构

```
SimpleFlash/
├── CMakeLists.txt                 可选 CMake 构建（生成 simpleflash 静态库）
├── include/nor_flash.h            唯一对外头文件（无指令码、无位号、无厂商常量）
├── src/
│   ├── nor_flash_internal.h       私有头：描述符/后端/虚表/原语声明（不对外）
│   ├── nor_flash.c                通用层：探测、页切分写、擦除规划、WEL 判据、超时恢复
│   └── parts/
│       ├── w25q.h                 W25Q 扩展接口（ioctl 命令号、W25Q 专有位）
│       └── w25q.c                 W25Q 系列后端（指令码、寄存器映射、时序、描述符表）
├── port/
│   └── nor_flash_port_template.c  通用移植样板（不参与库编译）
├── test/
│   ├── mock_bus.h / mock_bus.c    内存模拟器件（按指令集解析，不依赖硬件）
│   └── test_basic.c               冒烟测试：7 组 / 77 项检查
└── doc/
    ├── README.md                  本文件
    └── porting.md                 移植指南（回调用法、时序、自检清单）
```

分层与依赖方向：`port → include → src/nor_flash.c → src/parts/*.c`。
通用层只认 `nf_backend_t` 虚表，不知道 W25Q 的存在。

## 编译与测试

主机端冒烟测试（mock 设备，无需硬件）：

```bash
cd SimpleFlash
gcc -std=c99 -Wall -Wextra -Iinclude -Isrc \
    src/nor_flash.c src/parts/w25q.c \
    test/mock_bus.c test/test_basic.c -o /tmp/test_basic && /tmp/test_basic
```

预期输出：`77 checks, 0 failures`。

也可以使用 CMake：

```bash
cmake -S . -B build -DSIMPLEFLASH_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

嵌入到任意 MCU/主机工程时：

- 把 `include/`、`src/`（以及 `src/parts/`）加入头文件路径；
- 编译 `src/nor_flash.c`、`src/parts/w25q.c`；
- `test/`、`port/` 不要编译进产品（`port/nor_flash_port_template.c` 只是抄写样板）。

## 通用层做了什么

| 职责 | 位置 | 说明 |
|------|------|------|
| JEDEC 探测 | `nor_flash_open` | 上电等 5 ms → 9Fh 读 3 字节 → 遍历 `nf_backends[]` 的 `probe` |
| 描述符合并 | `nor_flash_open` | `backend->default_*` 被 `desc->*` 逐字段覆盖，得到该型号的 opmap/regmap/timing |
| 页切分写 | `nor_flash_write` | 跨页只算页内剩余长度，规避 PP 回卷；每页 WREN+PP+轮询 |
| 擦除规划 | `nor_flash_erase` | 升序取"能整除剩余区间"的最大粒度，减少指令条数 |
| 保护判定 | `nf_write_enable` / `nor_flash_write` / `nor_flash_erase` | 用 SR1.WEL 做探针：正常完成会清 WEL，被保护拒绝则保持 |
| 超时恢复 | `nf_poll_sr1` → `NF_ST_NEED_RECOVER` | 下次 read/write 前自动 `nor_flash_reset` |
| 4 字节地址 | `nor_flash_open` 第 7 步 | >16 MB 走 4B 专用码；FORCE_4B 走 EN4B 并置 `NF_ST_4B_RESIDENT` |

## W25Q 型号差异怎么落地的

全部收在 `src/parts/w25q.c` 的三张常量表里，**代码中不出现 `if (model == ...)`**：

| 差异类别 | 载体 | 例 |
|----------|------|----|
| 数值 | `nf_desc_t` | 容量、ID、`addr_bytes`、`caps`、`sec_count/sec_size/uid_bits` |
| 布局 | `w25q*_regmap` | SR 个数 2 vs 3；80DV 无 SR3 / 无 QE 位；256JV 的 ADP/ADS 在 SR3 |
| 指令 | `nf_opmap_t` | 80DV 覆盖表把 `rdsr3/wrsr3/en4b/ex4b/块锁` 置 0 表示"没有该码" |
| 能力 | `desc->caps` | 64JV/256JV 有 `BLOCK_LOCK`；256JV 有 `4B_ADDR \| 4B_OPCODE` |
| 时序 | `w25q*_timing` | `t_pp=3ms`；`t_se` 300/400 ms；`t_be64` 1/2 s；`t_ce` 6/100/400 s |

当前已录入 3 个型号描述符：W25Q80DV（`EF 40 14`）、W25Q64JV（`EF 40 17`）、
W25Q256JV（`EF 40 19`）。`-IM` 后缀（ID 第二字节 0x70）在 `w25q_probe` 里归并到同一描述符。

### 新增一个 W25Q 型号

只在 `w25q_descs[]` 里追加一条，选好 regmap/timing/opmap 引用即可，例如：

```c
{ .name = "W25Q128JV", .id = {0xEF, 0x40, 0x18}, .id_mask = {0xFF, 0xFF, 0xFF},
  .size = 16u << 20, .erase = {4096u, 32768u, 65536u, 0u},
  .addr_bytes = 3, .caps = NOR_FLASH_CAP_QUAD | NOR_FLASH_CAP_BLOCK_LOCK,
  .regmap = &w25q64jv_regmap, .timing = &w25q64jv_timing, .opmap = &w25q_default_opmap,
  .sec_count = 3, .sec_size = 256, .uid_bits = 64 },
```

若该型号的某个寄存器位位置不同，就近新增 `w25q*_regmap` 常量即可；不要改通用层。

### 新增一个新系列（MX25L / GD25Q）

1. 新建 `src/parts/mx25l.h` + `mx25l.c`，照 `w25q.c` 填 `nf_backend_t mx25l_backend`；
2. 在 `src/nor_flash.c` 的 `nf_backends[]` 里加一行 `&mx25l_backend`（这就是唯一的改动点）；
3. 重新编译。通用层、port 层、已有后端都不用动。

## W25Q 专有功能（ioctl）

用 `#include "w25q.h"` 后：

| 命令 | arg | 作用 |
|------|-----|------|
| `W25Q_IOCTL_BLOCK_READ_LOCK` | `uint32_t addr` | 查块锁状态 |
| `W25Q_IOCTL_BLOCK_LOCK` / `UNLOCK` | `uint32_t addr` | 单块加/解锁（需 WPS=1） |
| `W25Q_IOCTL_BLOCK_LOCK_GLOBAL` / `UNLOCK_GLOBAL` | `NULL` | 全片加/解锁 |
| `W25Q_IOCTL_SET_WPS` / `GET_SR3_WPS` | `uint32_t*` | 读写 WPS 位 |

## 注意事项

- `nor_flash_bus_t` 里的 `xfer` 必须支持 `tx == NULL`（只收），驱动读数据时按段发地址再收。
- 驱动不管理 SPI 时钟：`cfg.max_sclk_hz` 为 0 时仅采用描述符保守值，
  实际 SCK 频率由平台初始化决定，不得超过器件上限。
- 超时默认按手册最大值 ×`timeout_scale`%；高温或劣质供电建议调到 200%。
- `nor_flash_update` 会擦掉覆盖区间；若只想改几个字节，请自行读-改-写。
- `.timeout_scale` 为 0 时视同 100%。
- 具体移植步骤和回调契约见 [`porting.md`](porting.md)。
