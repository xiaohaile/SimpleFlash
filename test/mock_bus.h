/**
 * @file mock_bus.h
 * @brief 内存模拟的 SPI NOR 器件：按指令集解析、维护状态寄存器与阵列。
 *
 * 用途：不依赖硬件地跑驱动逻辑（页切分、擦除规划、保护判定、超时…）。
 * 只模拟三家共有的指令语义，型号差异通过 mock_cfg 注入。
 */
#ifndef MOCK_BUS_H
#define MOCK_BUS_H

#include <stdint.h>
#include <stddef.h>

#define MOCK_MAX_SIZE   (32u * 1024u * 1024u)   /**< 32 MB 上限，按需 malloc */

typedef struct mock_flash mock_flash_t;

typedef struct {
    uint8_t  jedec[3];      /**< 9Fh 返回的 ID */
    uint32_t size;          /**< 字节 */
    uint32_t page_size;     /**< 256 */
    uint8_t  sr_count;      /**< 2 或 3 */
    uint8_t  has_qe;        /**< 1 = SR2 bit1 为 QE */
    uint8_t  busy_forever;  /**< 1 = 从不释放 BUSY（测超时） */
    uint32_t busy_ms;       /**< 每次写/擦的 BUSY 持续（模拟时间，ms） */
} mock_cfg_t;

mock_flash_t *mock_create(const mock_cfg_t *cfg);
void          mock_destroy(mock_flash_t *m);

/** 查询内部状态：WEL / BUSY / SR 值 / 被拒绝的操作计数 */
uint8_t  mock_sr(const mock_flash_t *m, int idx);
uint32_t mock_rejected(const mock_flash_t *m);
uint32_t mock_pp_count(const mock_flash_t *m);
uint32_t mock_erase_count(const mock_flash_t *m);
uint32_t mock_last_pp_len(const mock_flash_t *m);
uint32_t mock_last_erase_unit(const mock_flash_t *m);
/** 运行期设置 BUSY 持续时间（模拟时间，ms）；设 0xFFFFFFFF 即"永远 BUSY" */
void     mock_set_busy_ms(mock_flash_t *m, uint32_t ms);
/** 打开/关闭"写保护"：被保护区间内 PP/擦除会被静默拒绝 */
void     mock_set_protected(mock_flash_t *m, uint32_t addr, uint32_t len);
void     mock_clear_protected(mock_flash_t *m);
/** 直接访问阵列（用于断言） */
uint8_t *mock_array(mock_flash_t *m);
/** 取总线虚表（供 nor_flash_open 使用） */
void     mock_bus(mock_flash_t *m, void *bus_out, void **ctx_out);

#endif /* MOCK_BUS_H */
