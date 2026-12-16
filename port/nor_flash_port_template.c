/**
 * @file nor_flash_port_template.c
 * @brief 通用移植样板：不依赖任何 MCU / SDK，仅演示如何对接 nor_flash_bus_t。
 *
 * 使用方式：
 *   1. 复制本文件为项目的 nor_flash_port.c；
 *   2. 把下方 3 个 PLAT_* 宏换成平台实现（HAL/LL、寄存器、软件 SPI、Linux spidev 等）；
 *   3. 按需实现 lock/unlock/wp/reset；
 *   4. 调用 nor_flash_port_bind(&bus, ctx) 后交给 nor_flash_open()。
 *
 * 本文件是参考样板，默认不参与 SimpleFlash 库编译。
 */
#include <stdint.h>
#include "nor_flash.h"

/* ------------------------------------------------------------------ */
/* 平台适配点：只需实现这 3 个能力（可用宏映射到平台 API）             */
/* ------------------------------------------------------------------ */

/** 全双工收发，8bit/字、MSB first、SPI Mode 0（CPOL=0, CPHA=0）。
 *  @param tx 发送缓冲，可为 NULL（只收）
 *  @param rx 接收缓冲，可为 NULL（只发）
 *  @param len 字节数
 *  @return 0 成功，非 0 失败（驱动映射为 NOR_FLASH_ERR_IO） */
#ifndef PLAT_SPI_XFER
#define PLAT_SPI_XFER(ctx, tx, rx, len)   (nf_plat_spi_xfer((ctx), (tx), (rx), (len)))
#endif

/** 片选控制：active=1 时把 CS 拉低选中器件，active=0 时拉高释放。 */
#ifndef PLAT_CS_SET
#define PLAT_CS_SET(ctx, active)          (nf_plat_cs_set((ctx), (active)))
#endif

/** 微秒级忙等延时（精度约 ±20% 即可，不得让出调度/休眠）。 */
#ifndef PLAT_DELAY_US
#define PLAT_DELAY_US(us)                 (nf_plat_delay_us((us)))
#endif

/* 平台钩子声明：由使用者在板级文件中实现 */
extern int  nf_plat_spi_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
extern void nf_plat_cs_set(void *ctx, int active);
extern void nf_plat_delay_us(uint32_t us);

/* ------------------------------------------------------------------ */
/* 适配到 nor_flash_bus_t（通常无需修改）                              */
/* ------------------------------------------------------------------ */

static int port_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
    return PLAT_SPI_XFER(ctx, tx, rx, len);
}

static void port_cs(void *ctx, int active)
{
    PLAT_CS_SET(ctx, active);
}

static void port_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    PLAT_DELAY_US(us);
}

/* 可选：多任务/中断共享 SPI 总线时实现互斥，裸机单上下文可直接填 NULL */
static int port_lock(void *ctx)
{
    (void)ctx;
    return 0;
}

static int port_unlock(void *ctx)
{
    (void)ctx;
    return 0;
}

/**
 * 把平台能力绑定到 nor_flash_bus_t。
 * @param bus 由调用者持有（nor_flash_open 会拷贝内容，栈上变量也可）
 * @param ctx 平台私有上下文，原样传给上述回调；可为 NULL
 */
void nor_flash_port_bind(nor_flash_bus_t *bus, void *ctx)
{
    if (bus == NULL)
        return;

    bus->ctx      = ctx;
    bus->xfer     = port_xfer;
    bus->cs       = port_cs;
    bus->delay_us = port_delay_us;
    bus->lock     = port_lock;   /* 无并发时可改为 NULL */
    bus->unlock   = port_unlock;
    bus->wp       = NULL;        /* 有硬件 WP 引脚时接入 */
    bus->reset    = NULL;        /* 有硬件 RESET 引脚时接入 */
}
