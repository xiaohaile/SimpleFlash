/**
 * @file w25q.c
 * @brief Winbond W25Q 系列后端：指令序列、寄存器映射、型号描述符表。
 *
 * 规则（设计报告 §3.5）：本文件内不出现以型号名为条件的分支。
 * 型号差异全部落在描述符常量（regmap / timing / opmap 覆盖 / caps）里。
 */
#include <string.h>

#include "nor_flash_internal.h"
#include "w25q.h"

/* ================================================================== */
/* 0. W25Q 私有指令码（仅本文件可见）                                    */
/* ================================================================== */
#define W25Q_CMD_WREN          0x06u
#define W25Q_CMD_WRDI          0x04u
#define W25Q_CMD_WREN_VOL      0x50u   /* 易失状态寄存器写使能 */
#define W25Q_CMD_RDSR1         0x05u
#define W25Q_CMD_RDSR2         0x35u
#define W25Q_CMD_RDSR3         0x15u
#define W25Q_CMD_WRSR1         0x01u
#define W25Q_CMD_WRSR2         0x31u
#define W25Q_CMD_WRSR3         0x11u
#define W25Q_CMD_READ          0x03u
#define W25Q_CMD_FAST_READ     0x0Bu
#define W25Q_CMD_DUAL_OUT      0x3Bu
#define W25Q_CMD_DUAL_IO       0xBBu
#define W25Q_CMD_QUAD_OUT      0x6Bu
#define W25Q_CMD_QUAD_IO       0xEBu
#define W25Q_CMD_PP            0x02u
#define W25Q_CMD_QUAD_PP       0x32u
#define W25Q_CMD_SE            0x20u   /* 4KB */
#define W25Q_CMD_BE32          0x52u   /* 32KB */
#define W25Q_CMD_BE64          0xD8u   /* 64KB */
#define W25Q_CMD_CE            0xC7u
#define W25Q_CMD_SUSPEND       0x75u
#define W25Q_CMD_RESUME        0x7Au
#define W25Q_CMD_RST_EN        0x66u
#define W25Q_CMD_RST           0x99u
#define W25Q_CMD_POWER_DOWN    0xB9u
#define W25Q_CMD_RELEASE_PD    0xABu
#define W25Q_CMD_JEDEC_ID      0x9Fu
#define W25Q_CMD_READ_UID      0x4Bu
#define W25Q_CMD_READ_SFDP     0x5Au
#define W25Q_CMD_EN4B          0xB7u
#define W25Q_CMD_EX4B          0xE9u
#define W25Q_CMD_SEC_ERASE     0x44u
#define W25Q_CMD_SEC_PROGRAM   0x42u
#define W25Q_CMD_SEC_READ      0x48u
#define W25Q_CMD_GLOBAL_LOCK   0x7Eu
#define W25Q_CMD_GLOBAL_UNLOCK 0x98u
#define W25Q_CMD_BLOCK_READ    0x3Du
#define W25Q_CMD_BLOCK_LOCK    0x36u
#define W25Q_CMD_BLOCK_UNLOCK  0x39u

/* 4 字节专用指令码（W25Q256JV） */
#define W25Q_CMD_READ_4B       0x13u
#define W25Q_CMD_FAST_READ_4B  0x0Cu
#define W25Q_CMD_DUAL_OUT_4B   0x3Cu
#define W25Q_CMD_DUAL_IO_4B    0xBCu
#define W25Q_CMD_QUAD_OUT_4B   0x6Cu
#define W25Q_CMD_QUAD_IO_4B    0xECu
#define W25Q_CMD_PP_4B         0x12u
#define W25Q_CMD_QUAD_PP_4B    0x34u
#define W25Q_CMD_SE_4B         0x21u
#define W25Q_CMD_BE64_4B       0xDCu
/* 注意：W25Q256JV 没有 32KB 的 4 字节指令码（be32_4b = 0），
 * 通用层据此在 4B 模式下把 32KB 从可擦粒度中剔除。 */

/* 寄存器位号（寄存器内 bit 号，0 起） */
#define W25Q_SR1_BUSY  0u
#define W25Q_SR1_WEL   1u
#define W25Q_SR1_BP0   2u
#define W25Q_SR1_TB    5u
#define W25Q_SR1_SEC   6u
#define W25Q_SR1_SRP0  7u
#define W25Q_SR2_SRL   0u
#define W25Q_SR2_SRP1  0u   /* 80DV 的同一位置叫 SRP1 */
#define W25Q_SR2_QE    1u
#define W25Q_SR2_LB1   3u
#define W25Q_SR2_CMP   6u
#define W25Q_SR2_SUS   7u
#define W25Q_SR3_ADS   0u
#define W25Q_SR3_ADP   1u
#define W25Q_SR3_WPS   2u
#define W25Q_SR3_DRV0  5u
#define W25Q_SR3_DRV1  6u

/* 安全寄存器地址窗口：A15-8 = 0x10/0x20/0x30 选寄存器 0/1/2 */
#define W25Q_SEC_WINDOW(i)  ((uint32_t)((i) + 1u) << 8)

/* ================================================================== */
/* 1. 寄存器映射常量                                                   */
/* ================================================================== */

/* W25Q80DV：只有 SR1/SR2；SRP1 在 SR2.S8；BP2..0 */
static const nf_regmap_t w25q80dv_regmap = {
    .sr_count        = 2,
    .has_cfg_reg     = 0,
    .page_size_shift = 8,
    .qe              = { NOR_FLASH_REG_SR2, W25Q_SR2_QE },
    .srp             = { NOR_FLASH_REG_SR1, W25Q_SR1_SRP0 },
    .bp_lsb          = W25Q_SR1_BP0,
    .bp_width        = 3,
    .tb              = { NOR_FLASH_REG_SR1, W25Q_SR1_TB },
    .cmp             = { NOR_FLASH_REG_SR2, W25Q_SR2_CMP },
    .wps             = { 0xFFu, NF_NO_BIT },
    .lb_sr           = NOR_FLASH_REG_SR2,
    .lb_lsb          = W25Q_SR2_LB1,
    .lb_count        = 3,
    .sus             = { NOR_FLASH_REG_SR2, W25Q_SR2_SUS },
    .sus2            = { 0xFFu, NF_NO_BIT },
    .adp             = { 0xFFu, NF_NO_BIT },
    .ads             = { 0xFFu, NF_NO_BIT },
    .dc              = { 0xFFu, NF_NO_BIT },
    .dc_width        = 0,
};

/* W25Q64JV：三寄存器；SR1 有 SEC，BP2..0；SR3 有 WPS/DRV */
static const nf_regmap_t w25q64jv_regmap = {
    .sr_count        = 3,
    .has_cfg_reg     = 0,
    .page_size_shift = 8,
    .qe              = { NOR_FLASH_REG_SR2, W25Q_SR2_QE },
    .srp             = { NOR_FLASH_REG_SR1, W25Q_SR1_SRP0 },
    .bp_lsb          = W25Q_SR1_BP0,
    .bp_width        = 3,
    .tb              = { NOR_FLASH_REG_SR1, W25Q_SR1_TB },
    .cmp             = { NOR_FLASH_REG_SR2, W25Q_SR2_CMP },
    .wps             = { NOR_FLASH_REG_SR3, W25Q_SR3_WPS },
    .lb_sr           = NOR_FLASH_REG_SR2,
    .lb_lsb          = W25Q_SR2_LB1,
    .lb_count        = 3,
    .sus             = { NOR_FLASH_REG_SR2, W25Q_SR2_SUS },
    .sus2            = { 0xFFu, NF_NO_BIT },
    .adp             = { 0xFFu, NF_NO_BIT },
    .ads             = { 0xFFu, NF_NO_BIT },
    .dc              = { 0xFFu, NF_NO_BIT },
    .dc_width        = 0,
};

/* W25Q256JV：BP3..0（4 位），无 SEC，SR3 有 ADP/ADS */
static const nf_regmap_t w25q256jv_regmap = {
    .sr_count        = 3,
    .has_cfg_reg     = 0,
    .page_size_shift = 8,
    .qe              = { NOR_FLASH_REG_SR2, W25Q_SR2_QE },
    .srp             = { NOR_FLASH_REG_SR1, W25Q_SR1_SRP0 },
    .bp_lsb          = W25Q_SR1_BP0,
    .bp_width        = 4,
    .tb              = { NOR_FLASH_REG_SR1, W25Q_SR1_TB },
    .cmp             = { NOR_FLASH_REG_SR2, W25Q_SR2_CMP },
    .wps             = { NOR_FLASH_REG_SR3, W25Q_SR3_WPS },
    .lb_sr           = NOR_FLASH_REG_SR2,
    .lb_lsb          = W25Q_SR2_LB1,
    .lb_count        = 3,
    .sus             = { NOR_FLASH_REG_SR2, W25Q_SR2_SUS },
    .sus2            = { 0xFFu, NF_NO_BIT },
    .adp             = { NOR_FLASH_REG_SR3, W25Q_SR3_ADP },
    .ads             = { NOR_FLASH_REG_SR3, W25Q_SR3_ADS },
    .dc              = { 0xFFu, NF_NO_BIT },
    .dc_width        = 0,
};

/* ================================================================== */
/* 2. 时序常量（手册 AC / 时序表 max 值）                               */
/* ================================================================== */
static const nf_timing_t w25q80dv_timing = {
    .t_vsl_us         = 10,
    .t_puw_ms         = 5,
    .t_pp_max_us      = 3000,
    .t_se_max_us      = 300000,
    .t_be32_max_us    = 800000,
    .t_be64_max_us    = 1000000,
    .t_ce_max_ms      = 6000,
    .t_w_max_ms       = 15,
    .t_rst_us         = 30,
    .t_rst_erase_us   = 0,
    .t_res_us         = 3,
    .t_sus_us         = 20,
    .fmax_mhz         = 104,
    .dummy_fast       = 1,    /* 0Bh: 8 clk */
    .dummy_dual_io    = 1,    /* BBh: 1 字节 mode */
    .dummy_quad_io    = 1,    /* EBh: 1 字节 mode(4 clk) */
};

static const nf_timing_t w25q64jv_timing = {
    .t_vsl_us         = 20,
    .t_puw_ms         = 5,
    .t_pp_max_us      = 3000,
    .t_se_max_us      = 400000,
    .t_be32_max_us    = 1600000,
    .t_be64_max_us    = 2000000,
    .t_ce_max_ms      = 100000,
    .t_w_max_ms       = 15,
    .t_rst_us         = 30,
    .t_rst_erase_us   = 0,
    .t_res_us         = 3,
    .t_sus_us         = 20,
    .fmax_mhz         = 133,
    .dummy_fast       = 1,
    .dummy_dual_io    = 1,
    .dummy_quad_io    = 1,
};

static const nf_timing_t w25q256jv_timing = {
    .t_vsl_us         = 20,
    .t_puw_ms         = 5,
    .t_pp_max_us      = 3000,
    .t_se_max_us      = 400000,
    .t_be32_max_us    = 1600000,
    .t_be64_max_us    = 2000000,
    .t_ce_max_ms      = 400000,
    .t_w_max_ms       = 15,
    .t_rst_us         = 30,
    .t_rst_erase_us   = 0,
    .t_res_us         = 3,
    .t_sus_us         = 20,
    .fmax_mhz         = 133,
    .dummy_fast       = 1,
    .dummy_dual_io    = 1,
    .dummy_quad_io    = 1,
};

/* ================================================================== */
/* 3. 默认指令映射（3 字节指令集，W25Q 三型号共用）                      */
/* ================================================================== */
static const nf_opmap_t w25q_default_opmap = {
    .wren       = W25Q_CMD_WREN,
    .wrdi       = W25Q_CMD_WRDI,
    .wren_vol   = W25Q_CMD_WREN_VOL,
    .rdsr1      = W25Q_CMD_RDSR1,
    .wrsr1      = W25Q_CMD_WRSR1,
    .rdsr2      = W25Q_CMD_RDSR2,
    .wrsr2      = W25Q_CMD_WRSR2,
    .rdsr3      = W25Q_CMD_RDSR3,
    .wrsr3      = W25Q_CMD_WRSR3,
    .read       = W25Q_CMD_READ,
    .fast_read  = W25Q_CMD_FAST_READ,
    .pp         = W25Q_CMD_PP,
    .dual_out   = W25Q_CMD_DUAL_OUT,
    .dual_io    = W25Q_CMD_DUAL_IO,
    .quad_out   = W25Q_CMD_QUAD_OUT,
    .quad_io    = W25Q_CMD_QUAD_IO,
    .quad_pp    = W25Q_CMD_QUAD_PP,
    .se         = W25Q_CMD_SE,
    .be32       = W25Q_CMD_BE32,
    .be64       = W25Q_CMD_BE64,
    .ce         = W25Q_CMD_CE,
    .suspend    = W25Q_CMD_SUSPEND,
    .resume     = W25Q_CMD_RESUME,
    .reset_en   = W25Q_CMD_RST_EN,
    .reset      = W25Q_CMD_RST,
    .power_down = W25Q_CMD_POWER_DOWN,
    .release_pd = W25Q_CMD_RELEASE_PD,
    .jedec_id   = W25Q_CMD_JEDEC_ID,
    .read_uid   = W25Q_CMD_READ_UID,
    .read_sfdp  = W25Q_CMD_READ_SFDP,
    .en4b       = W25Q_CMD_EN4B,
    .ex4b       = W25Q_CMD_EX4B,
    .sec_erase  = W25Q_CMD_SEC_ERASE,
    .sec_program = W25Q_CMD_SEC_PROGRAM,
    .sec_read   = W25Q_CMD_SEC_READ,
    .block_lock_global   = W25Q_CMD_GLOBAL_LOCK,
    .block_unlock_global = W25Q_CMD_GLOBAL_UNLOCK,
    .block_read_lock     = W25Q_CMD_BLOCK_READ,
    .block_lock          = W25Q_CMD_BLOCK_LOCK,
    .block_unlock        = W25Q_CMD_BLOCK_UNLOCK,
    /* 4 字节专用指令码（仅 256JV 有效，其余型号在 3B 模式下用不到） */
    .read_4b      = W25Q_CMD_READ_4B,
    .fast_read_4b = W25Q_CMD_FAST_READ_4B,
    .dual_out_4b  = W25Q_CMD_DUAL_OUT_4B,
    .dual_io_4b   = W25Q_CMD_DUAL_IO_4B,
    .quad_out_4b  = W25Q_CMD_QUAD_OUT_4B,
    .quad_io_4b   = W25Q_CMD_QUAD_IO_4B,
    .pp_4b        = W25Q_CMD_PP_4B,
    .quad_pp_4b   = W25Q_CMD_QUAD_PP_4B,
    .se_4b        = W25Q_CMD_SE_4B,
    .be64_4b      = W25Q_CMD_BE64_4B,
    .be32_4b      = 0,        /* W25Q256JV 无 32KB 的 4 字节码 */
};

/* 型号级指令覆盖：80DV 只有 2 个状态寄存器，没有 SR3 读写指令 */
static const nf_opmap_t w25q80dv_opmap = {
    .rdsr3 = 0,               /* 0 = 该操作不存在 */
    .wrsr3 = 0,
    /* 80DV 没有独立块锁/4 字节，相关字段清 0 以免误用 */
    .en4b = 0,
    .ex4b = 0,
    .block_lock_global = 0,
    .block_unlock_global = 0,
    .block_read_lock = 0,
    .block_lock = 0,
    .block_unlock = 0,
};

/* ================================================================== */
/* 4. 型号描述符表                                                     */
/* ================================================================== */
#define W25Q_COMMON_CAPS \
    (NOR_FLASH_CAP_DUAL_IO | NOR_FLASH_CAP_QUAD | NOR_FLASH_CAP_SUSPEND | \
     NOR_FLASH_CAP_RESET_SW | NOR_FLASH_CAP_SFDP | NOR_FLASH_CAP_UID |     \
     NOR_FLASH_CAP_SECURITY)

static const nf_desc_t w25q_descs[] = {
    /* W25Q80DV：1MB，只有 SR1/SR2，无块锁/无 4B/无 DRV */
    {
        .name = "W25Q80DV",
        .id   = { 0xEFu, 0x40u, 0x14u },
        .id_mask = { 0xFFu, 0xFFu, 0xFFu },
        .size = 1u << 20,
        .erase = { 4096u, 32768u, 65536u, 0u },
        .addr_bytes = 3,
        .caps = W25Q_COMMON_CAPS,
        .regmap = &w25q80dv_regmap,
        .timing = &w25q80dv_timing,
        .opmap  = &w25q80dv_opmap,
        .sec_count = 3, .sec_size = 256, .uid_bits = 64,
    },
    /* W25Q64JV：8MB，三寄存器，-IQ/JQ 与 -IM/JM 两套 ID */
    {
        .name = "W25Q64JV",
        .id   = { 0xEFu, 0x40u, 0x17u },
        .id_mask = { 0xFFu, 0xFFu, 0xFFu },
        .size = 8u << 20,
        .erase = { 4096u, 32768u, 65536u, 0u },
        .addr_bytes = 3,
        .caps = W25Q_COMMON_CAPS | NOR_FLASH_CAP_BLOCK_LOCK,
        .regmap = &w25q64jv_regmap,
        .timing = &w25q64jv_timing,
        .opmap  = NULL,
        .sec_count = 3, .sec_size = 256, .uid_bits = 64,
    },
    /* W25Q256JV：32MB，BP 4 位，SR3 有 ADP/ADS，4 字节指令集 */
    {
        .name = "W25Q256JV",
        .id   = { 0xEFu, 0x40u, 0x19u },
        .id_mask = { 0xFFu, 0xFFu, 0xFFu },
        .size = 32u << 20,
        .erase = { 4096u, 32768u, 65536u, 0u },
        .addr_bytes = 4,
        .caps = W25Q_COMMON_CAPS | NOR_FLASH_CAP_BLOCK_LOCK |
                NOR_FLASH_CAP_4B_ADDR | NOR_FLASH_CAP_4B_OPCODE,
        .regmap = &w25q256jv_regmap,
        .timing = &w25q256jv_timing,
        .opmap  = NULL,
        .sec_count = 3, .sec_size = 256, .uid_bits = 64,
    },
};

/* ================================================================== */
/* 5. 后端 ops 实现                                                    */
/* ================================================================== */

/* 探测：本系列 desc 表里按 ID/hint 找型号。
 * 注意 W25Q 的 -IM/-JM 后缀第 2 字节为 0x70，与 -IQ/-JQ 的 0x40 仅差出厂 QE 值，
 * 指令集与容量一致，故归并到同一 desc，用"第 2 字节 40h 或 70h"匹配。 */
static int w25q_probe(nor_flash_t *dev, const uint8_t jedec[3],
                      const char *hint)
{
    unsigned i;
    const unsigned n = (unsigned)(sizeof(w25q_descs) / sizeof(w25q_descs[0]));

    /* hint 非空：按型号名精确匹配（夹具/仿真用） */
    if (hint != NULL && hint[0] != '\0') {
        for (i = 0; i < n; i++) {
            if (strncmp(w25q_descs[i].name, hint, 15) == 0) {
                dev->desc = &w25q_descs[i];
                return NOR_FLASH_OK;
            }
        }
        return NOR_FLASH_ERR_NOT_FOUND;
    }

    for (i = 0; i < n; i++) {
        const nf_desc_t *c = &w25q_descs[i];
        if (jedec[0] == c->id[0] &&
            (jedec[1] == c->id[1] || jedec[1] == 0x70u) &&
            jedec[2] == c->id[2]) {
            dev->desc = c;
            return NOR_FLASH_OK;
        }
    }
    return NOR_FLASH_ERR_NOT_FOUND;
}

/* 读：按当前 IO 模式与地址宽度选择指令码 */
static int w25q_read(nor_flash_t *dev, uint32_t addr, void *buf, uint32_t len)
{
    uint8_t *p = (uint8_t *)buf;
    int is4b = nf_is_4b(dev);
    uint8_t op, dummy;

    switch (dev->io_mode) {
    case NOR_FLASH_IO_QUAD:
        op = nf_pick_op(dev->opmap.quad_io, dev->opmap.quad_io_4b, is4b);
        dummy = dev->timing->dummy_quad_io;
        if (op == 0u) {
            op = nf_pick_op(dev->opmap.fast_read, dev->opmap.fast_read_4b, is4b);
            dummy = dev->timing->dummy_fast;
        }
        break;
    case NOR_FLASH_IO_DUAL:
        op = nf_pick_op(dev->opmap.dual_io, dev->opmap.dual_io_4b, is4b);
        dummy = dev->timing->dummy_dual_io;
        if (op == 0u) {
            op = nf_pick_op(dev->opmap.fast_read, dev->opmap.fast_read_4b, is4b);
            dummy = dev->timing->dummy_fast;
        }
        break;
    default:
        op = nf_pick_op(dev->opmap.fast_read, dev->opmap.fast_read_4b, is4b);
        dummy = dev->timing->dummy_fast;
        break;
    }
    if (op == 0u) {
        op = nf_pick_op(dev->opmap.read, dev->opmap.read_4b, is4b);
        dummy = 0;
    }
    if (op == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;

    return nf_xfer_cmd(dev, op, addr, dev->addr_bytes,
                       NULL, 0u, p, len, dummy);
}

/* 单页编程：WREN -> 回读 WEL -> PP，不做轮询（由 core 负责） */
static int w25q_program_page(nor_flash_t *dev, uint32_t addr,
                             const void *buf, uint32_t len)
{
    int is4b = nf_is_4b(dev);
    uint8_t op, dummy;
    int rc;

    op = nf_pick_op(dev->opmap.pp, dev->opmap.pp_4b, is4b);
    if (op == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;

    rc = nf_write_enable(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_xfer_cmd(dev, op, addr, dev->addr_bytes,
                     (const uint8_t *)buf, len, NULL, 0u, 0u);
    if (rc != NOR_FLASH_OK)
        return rc;
    nf_note_program(dev);
    (void)dummy;
    return NOR_FLASH_OK;
}

/* 单单元擦除 + 等就绪 */
static int w25q_erase_unit(nor_flash_t *dev, uint32_t addr, uint32_t unit)
{
    int is4b = nf_is_4b(dev);
    uint8_t op;
    uint32_t t_ms;
    int rc;

    if (unit == 4096u) {
        op = nf_pick_op(dev->opmap.se, dev->opmap.se_4b, is4b);
        t_ms = dev->timing->t_se_max_us / 1000u;
    } else if (unit == 32768u) {
        op = nf_pick_op(dev->opmap.be32, dev->opmap.be32_4b, is4b);
        t_ms = dev->timing->t_be32_max_us / 1000u;
    } else if (unit == 65536u) {
        op = nf_pick_op(dev->opmap.be64, dev->opmap.be64_4b, is4b);
        t_ms = dev->timing->t_be64_max_us / 1000u;
    } else {
        return NOR_FLASH_ERR_UNSUPPORTED;
    }
    if (op == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;

    rc = nf_write_enable(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_xfer_cmd(dev, op, addr, dev->addr_bytes, NULL, 0u, NULL, 0u, 0u);
    if (rc != NOR_FLASH_OK)
        return rc;
    nf_note_erase(dev);
    return dev->backend->poll_ready(dev, nf_timeout_ms(dev, t_ms));
}

/* 轮询：等 SR1.BUSY 清零 */
static int w25q_poll_ready(nor_flash_t *dev, uint32_t timeout_ms)
{
    return nf_poll_sr1(dev, timeout_ms);
}

/* 地址模式切换（仅 256JV 类有效） */
static int w25q_set_addr_mode(nor_flash_t *dev, uint8_t addr_bytes)
{
    if (addr_bytes == 4u) {
        if (dev->opmap.en4b == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        dev->addr_bytes = 4u;
        return nf_cmd(dev, dev->opmap.en4b);
    }
    if (addr_bytes == 3u) {
        if (dev->opmap.ex4b == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        dev->addr_bytes = 3u;
        return nf_cmd(dev, dev->opmap.ex4b);
    }
    return NOR_FLASH_ERR_PARAM;
}

/* IO 模式设置（本系列不需要额外动作：QE 由 core 处理） */
static int w25q_set_io_mode(nor_flash_t *dev, uint8_t io_mode)
{
    (void)dev;
    (void)io_mode;
    return NOR_FLASH_OK;
}

/* 软复位：66h + 99h */
static int w25q_reset(nor_flash_t *dev)
{
    int rc;
    if (dev->opmap.reset_en == 0u || dev->opmap.reset == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    rc = nf_cmd(dev, dev->opmap.reset_en);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_cmd(dev, dev->opmap.reset);
    if (rc != NOR_FLASH_OK)
        return rc;
    return NOR_FLASH_OK;    /* 等待由 core 按 t_rst 做 */
}

/* 深掉电 / 唤醒 */
static int w25q_power(nor_flash_t *dev, int down)
{
    if (down) {
        if (dev->opmap.power_down == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return nf_cmd(dev, dev->opmap.power_down);
    }
    if (dev->opmap.release_pd == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_cmd(dev, dev->opmap.release_pd);
}

/* 挂起 / 恢复 */
static int w25q_suspend(nor_flash_t *dev)
{
    if (dev->opmap.suspend == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_cmd(dev, dev->opmap.suspend);
}
static int w25q_resume(nor_flash_t *dev)
{
    if (dev->opmap.resume == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_cmd(dev, dev->opmap.resume);
}

/* UID：4Bh + 4 字节哑元 + 8 字节 */
static int w25q_read_uid(nor_flash_t *dev, uint8_t *buf, uint32_t *len)
{
    uint32_t need = dev->desc->uid_bits / 8u;
    if (dev->opmap.read_uid == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (*len < need)
        return NOR_FLASH_ERR_PARAM;
    if (nf_xfer_cmd(dev, dev->opmap.read_uid, 0u, 0u,
                    NULL, 0u, buf, need, 4u) != NOR_FLASH_OK)
        return NOR_FLASH_ERR_IO;
    *len = need;
    return NOR_FLASH_OK;
}

/* SFDP：5Ah + 3 字节地址 + 8 clk 哑元 + 数据 */
static int w25q_read_sfdp(nor_flash_t *dev, uint32_t off, void *buf,
                          uint32_t len)
{
    if (dev->opmap.read_sfdp == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_xfer_cmd(dev, dev->opmap.read_sfdp, off, 3u,
                       NULL, 0u, (uint8_t *)buf, len, 1u);
}

/* 安全寄存器：地址窗口法，A15-8 = 0x10/0x20/0x30 选寄存器 */
static int w25q_security(nor_flash_t *dev, uint8_t op, uint8_t idx,
                         uint32_t off, void *buf, uint32_t len)
{
    uint32_t addr = W25Q_SEC_WINDOW(idx) | (off & 0xFFu);
    int rc;

    if (idx >= dev->desc->sec_count || off + len > dev->desc->sec_size)
        return NOR_FLASH_ERR_PARAM;

    switch (op) {
    case 0u:    /* 读 */
        if (dev->opmap.sec_read == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return nf_xfer_cmd(dev, dev->opmap.sec_read, addr, 3u,
                           NULL, 0u, (uint8_t *)buf, len, 1u);
    case 1u:    /* 写（OTP 编程，不可擦除已写位） */
        if (dev->opmap.sec_program == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        rc = nf_write_enable(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
        rc = nf_xfer_cmd(dev, dev->opmap.sec_program, addr, 3u,
                         (const uint8_t *)buf, len, NULL, 0u, 0u);
        if (rc != NOR_FLASH_OK)
            return rc;
        nf_note_program(dev);
        return dev->backend->poll_ready(dev, nf_timeout_ms(dev, 10u));
    case 2u:    /* 擦 */
        if (dev->opmap.sec_erase == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        rc = nf_write_enable(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
        rc = nf_xfer_cmd(dev, dev->opmap.sec_erase, addr, 3u,
                         NULL, 0u, NULL, 0u, 0u);
        if (rc != NOR_FLASH_OK)
            return rc;
        nf_note_erase(dev);
        return dev->backend->poll_ready(dev, nf_timeout_ms(dev, 300u));
    default:
        return NOR_FLASH_ERR_PARAM;
    }
}

/* ioctl：块锁 / WPS */
static int w25q_ioctl(nor_flash_t *dev, uint32_t cmd, void *arg)
{
    switch (cmd) {
    case W25Q_IOCTL_BLOCK_READ_LOCK: {
        uint32_t addr = (uint32_t)(uintptr_t)arg;
        uint8_t v = 0;
        if (dev->opmap.block_read_lock == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        if (nf_xfer_cmd(dev, dev->opmap.block_read_lock, addr, dev->addr_bytes,
                        NULL, 0u, &v, 1u, 0u) != NOR_FLASH_OK)
            return NOR_FLASH_ERR_IO;
        return (v & 1u) ? NOR_FLASH_OK : NOR_FLASH_OK;  /* 语义见头文件 */
    }
    case W25Q_IOCTL_BLOCK_LOCK:
    case W25Q_IOCTL_BLOCK_UNLOCK: {
        uint32_t addr = (uint32_t)(uintptr_t)arg;
        uint8_t op = (cmd == W25Q_IOCTL_BLOCK_LOCK) ? dev->opmap.block_lock
                                                    : dev->opmap.block_unlock;
        int rc;
        if (op == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        rc = nf_write_enable(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
        rc = nf_xfer_cmd(dev, op, addr, dev->addr_bytes, NULL, 0u, NULL, 0u, 0u);
        if (rc != NOR_FLASH_OK)
            return NOR_FLASH_ERR_IO;
        return dev->backend->poll_ready(dev, nf_timeout_ms(dev, 10u));
    }
    case W25Q_IOCTL_BLOCK_LOCK_GLOBAL:
    case W25Q_IOCTL_BLOCK_UNLOCK_GLOBAL: {
        uint8_t op = (cmd == W25Q_IOCTL_BLOCK_LOCK_GLOBAL)
                         ? dev->opmap.block_lock_global
                         : dev->opmap.block_unlock_global;
        if (op == 0u)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return nf_cmd(dev, op);
    }
    case W25Q_IOCTL_SET_WPS: {
        uint32_t v = (uint32_t)(uintptr_t)arg;
        if (dev->regmap->wps.bit == NF_NO_BIT)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return nf_bit_write(dev, dev->regmap->wps, (uint8_t)(v ? 1u : 0u));
    }
    case W25Q_IOCTL_GET_SR3_WPS: {
        if (dev->regmap->wps.bit == NF_NO_BIT || arg == NULL)
            return NOR_FLASH_ERR_UNSUPPORTED;
        *(uint32_t *)arg = (uint32_t)nf_bit_get(dev, dev->regmap->wps);
        return NOR_FLASH_OK;
    }
    default:
        return NOR_FLASH_ERR_UNSUPPORTED;
    }
}

/* ================================================================== */
/* 6. 后端注册                                                         */
/* ================================================================== */
const nf_backend_t w25q_backend = {
    .name = "w25q",
    .descs = w25q_descs,
    .desc_count = (uint8_t)(sizeof(w25q_descs) / sizeof(w25q_descs[0])),
    .default_opmap = &w25q_default_opmap,
    .default_regmap = &w25q80dv_regmap,   /* 仅作兜底；每个 desc 都自带 regmap */
    .default_timing = &w25q64jv_timing,
    .probe        = w25q_probe,
    .read         = w25q_read,
    .program_page = w25q_program_page,
    .erase_unit   = w25q_erase_unit,
    .poll_ready   = w25q_poll_ready,
    .set_addr_mode = w25q_set_addr_mode,
    .set_io_mode  = w25q_set_io_mode,
    .reset        = w25q_reset,
    .power        = w25q_power,
    .suspend      = w25q_suspend,
    .resume       = w25q_resume,
    .read_uid     = w25q_read_uid,
    .read_sfdp    = w25q_read_sfdp,
    .security     = w25q_security,
    .ioctl        = w25q_ioctl,
};


