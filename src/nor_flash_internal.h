/**
 * @file nor_flash_internal.h
 * @brief 驱动内部接口：描述符 / 映射表 / 系列后端 / 实例结构。
 *
 * 私有头：只有 core（nor_flash.c）与 parts 目录下的 .c 包含；port 与上层不得包含。
 * 所有"厂商知识"（指令码、位号）只出现在 parts 目录下的 .c 的常量表里。
 */
#ifndef NOR_FLASH_INTERNAL_H
#define NOR_FLASH_INTERNAL_H

#include "nor_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================================================================== */
/* 1. 寄存器映射：位布局                                              */
/* ================================================================== */

#define NF_NO_BIT   0xFFu   /**< bit = NF_NO_BIT 表示"该位不存在" */
#define NF_NO_LSB   0xFFu   /**< lsb = NF_NO_LSB 表示"该字段不存在" */

typedef struct {
    uint8_t reg;    /**< 逻辑寄存器号（nor_flash_reg_t） */
    uint8_t bit;    /**< 寄存器内位号（0..7） */
} nf_bitpos_t;

typedef struct {
    uint8_t    sr_count;        /**< 状态寄存器个数 2/3 */
    uint8_t    has_cfg_reg;     /**< 是否有独立配置寄存器（Macronix 类） */
    uint8_t    page_size_shift; /**< 页大小 log2（256 B -> 8） */

    /* 写保护：仅用于描述/查询，不提供统一的"保护区间"API */
    nf_bitpos_t qe;             /**< 四线使能 */
    nf_bitpos_t srp;            /**< SRP0 / SRP */
    uint8_t     bp_lsb;         /**< BP 字段起始位 */
    uint8_t     bp_width;       /**< BP 字段位宽 3/4/5 */
    nf_bitpos_t tb;             /**< 保护方向位 */
    nf_bitpos_t cmp;            /**< 取反位 */
    nf_bitpos_t wps;            /**< 独立块锁选择位 */

    /* 安全区锁定位 LB0..LBn，连续 */
    uint8_t     lb_sr;          /**< LB 位所在寄存器（SR2） */
    uint8_t     lb_lsb;
    uint8_t     lb_count;

    /* 挂起 / 地址模式 / 哑元 */
    nf_bitpos_t sus;            /**< SUS / SUS1 */
    nf_bitpos_t sus2;           /**< SUS2（GD 64E/256E） */
    nf_bitpos_t adp;            /**< 上电地址模式位 */
    nf_bitpos_t ads;            /**< 当前地址模式位（只读） */
    nf_bitpos_t dc;             /**< 哑元配置位起始 */
    uint8_t     dc_width;       /**< 1 或 2（0 表示无 DC 位） */
} nf_regmap_t;

/* ================================================================== */
/* 2. 指令映射表                                                      */
/* ================================================================== */
/**
 * 约定：字段为 0 表示"该操作没有专用指令码"。
 * 3 字节指令在主字段，4 字节专用指令在 *_4b 字段。
 */
typedef struct {
    uint8_t wren, wrdi, wren_vol;
    uint8_t rdsr1, wrsr1, rdsr2, wrsr2, rdsr3, wrsr3;
    uint8_t read, fast_read, pp;
    uint8_t dual_out, dual_io, quad_out, quad_io, quad_pp;
    uint8_t se, be32, be64, ce;
    uint8_t suspend, resume, reset_en, reset, power_down, release_pd;
    uint8_t jedec_id, read_uid, read_sfdp;
    uint8_t en4b, ex4b;
    uint8_t read_4b, fast_read_4b, dual_out_4b, dual_io_4b;
    uint8_t quad_out_4b, quad_io_4b, pp_4b, quad_pp_4b;
    uint8_t se_4b, be32_4b, be64_4b;
    uint8_t sec_erase, sec_program, sec_read;
    uint8_t block_lock_global, block_unlock_global;
    uint8_t block_read_lock, block_lock, block_unlock;
} nf_opmap_t;

/* ================================================================== */
/* 3. 时序                                                             */
/* ================================================================== */
typedef struct {
    uint32_t t_vsl_us;          /**< 上电后首条指令前延时 */
    uint32_t t_puw_ms;          /**< 首次写指令前延时 */
    uint32_t t_pp_max_us;       /**< 页编程最大时间 */
    uint32_t t_se_max_us;       /**< 4K 扇区擦除最大时间 */
    uint32_t t_be32_max_us;     /**< 32K 块擦除最大时间 */
    uint32_t t_be64_max_us;     /**< 64K 块擦除最大时间 */
    uint32_t t_ce_max_ms;       /**< 片擦除最大时间 */
    uint32_t t_w_max_ms;        /**< 写状态寄存器最大时间 */
    uint32_t t_rst_us;          /**< 复位后恢复（非擦除期） */
    uint32_t t_rst_erase_us;    /**< 擦除期被复位后恢复；0 表示等同 t_rst_us */
    uint32_t t_res_us;          /**< 唤醒/释放掉电后 */
    uint32_t t_sus_us;          /**< 挂起后可发下条指令 */
    uint8_t  fmax_mhz;          /**< 低速档下允许的最高时钟（保守值） */
    uint8_t  dummy_fast;        /**< 0Bh fast read 的哑元字节数 */
    uint8_t  dummy_dual_io;     /**< BBh 的哑元字节数 */
    uint8_t  dummy_quad_io;     /**< EBh 的哑元字节数 */
} nf_timing_t;

/* ================================================================== */
/* 4. 型号描述符                                                      */
/* ================================================================== */
struct nor_flash;

typedef struct {
    const char  *name;          /**< 型号名，<=15 字节 */
    uint8_t      id[3];         /**< JEDEC 期望值（未掩码部分须全等） */
    uint8_t      id_mask[3];    /**< 掩码：0xFF=该字节必须相等 */
    uint8_t      id_alt_count;  /**< 备用 ID 组数（如 W25Q 的 -IM 后缀） */
    const uint8_t (*id_alt)[3]; /**< 备用 ID 组（同掩码比较） */

    uint32_t      size;         /**< 字节容量 */
    uint32_t      erase[4];     /**< 支持的擦除粒度，升序，0 结尾 */
    uint8_t       addr_bytes;   /**< 默认地址宽度（3/4） */
    uint32_t      caps;         /**< 能力位 */
    const nf_regmap_t *regmap;
    const nf_timing_t *timing;
    const nf_opmap_t  *opmap;   /**< 型号覆盖表；NULL 用系列默认 */

    uint8_t  sec_count;         /**< 安全寄存器个数，0=无 */
    uint16_t sec_size;          /**< 每个安全寄存器字节数 */
    uint8_t  uid_bits;          /**< 0/64/128 */

    /* 变体钩子：极少数"行为差异"，避免在公共代码里写型号分支 */
    int (*variant_init)(struct nor_flash *dev);
    int (*variant_check)(struct nor_flash *dev);
} nf_desc_t;

/* ================================================================== */
/* 5. 系列后端                                                        */
/* ================================================================== */
typedef struct {
    const char *name;
    const nf_desc_t   *descs;
    uint8_t            desc_count;
    const nf_opmap_t  *default_opmap;
    const nf_regmap_t *default_regmap;
    const nf_timing_t *default_timing;

    /** 必选：按 ID/hint 解析出 desc（匹配成功返回 0 并设置 dev->desc） */
    int (*probe)(nor_flash_t *dev, const uint8_t jedec[3], const char *hint);
    /** 必选：单次读事务（任意长度） */
    int (*read)(nor_flash_t *dev, uint32_t addr, void *buf, uint32_t len);
    /** 必选：单页编程（<=page_size，调用者已切分） */
    int (*program_page)(nor_flash_t *dev, uint32_t addr, const void *buf, uint32_t len);
    /** 必选：单单元擦除 + 等就绪 */
    int (*erase_unit)(nor_flash_t *dev, uint32_t addr, uint32_t unit);
    /** 必选：轮询直到空闲或超时 */
    int (*poll_ready)(nor_flash_t *dev, uint32_t timeout_ms);

    /* --- 可选，NULL = 不支持 --- */
    int (*reg_read)(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t *val);
    int (*reg_write)(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t val);
    int (*set_addr_mode)(nor_flash_t *dev, uint8_t addr_bytes);
    int (*set_io_mode)(nor_flash_t *dev, uint8_t io_mode);
    int (*reset)(nor_flash_t *dev);
    int (*power)(nor_flash_t *dev, int down);
    int (*suspend)(nor_flash_t *dev);
    int (*resume)(nor_flash_t *dev);
    int (*read_uid)(nor_flash_t *dev, uint8_t *buf, uint32_t *len);
    int (*read_sfdp)(nor_flash_t *dev, uint32_t off, void *buf, uint32_t len);
    /** 安全 OTP 区。op: 0=读 1=写 2=擦 */
    int (*security)(nor_flash_t *dev, uint8_t op, uint8_t idx,
                    uint32_t off, void *buf, uint32_t len);
    int (*ioctl)(nor_flash_t *dev, uint32_t cmd, void *arg);
} nf_backend_t;

/** 后端注册（显式清单方式：可移植，不依赖链接器脚本）。
 *  用法：NOR_FLASH_BACKEND_REGISTER(w25q);
 *  新增系列时在 nor_flash.c 的 nf_backends[] 里加一行。 */
#define NOR_FLASH_BACKEND_REGISTER(obj) \
    extern const nf_backend_t obj

/** 已注册后端清单（定义在 nor_flash.c） */
const nf_backend_t *const *nf_backends_begin(void);
const nf_backend_t *const *nf_backends_end(void);

/* ================================================================== */
/* 6. 设备实例                                                        */
/* ================================================================== */
#define NF_ST_OPEN         (1u << 0)   /**< 句柄已打开（池占用） */
#define NF_ST_POWER_DOWN   (1u << 1)   /**< 深掉电中 */
#define NF_ST_SUSPENDED    (1u << 2)   /**< 擦写挂起中 */
#define NF_ST_NEED_RECOVER (1u << 3)   /**< 上次超时，需 reset 恢复 */
#define NF_ST_4B_RESIDENT  (1u << 4)   /**< 已进入 4 字节常驻模式（EN4B） */
#define NF_ST_LAST_ERASE   (1u << 5)   /**< 最近一次操作是擦除 */

struct nor_flash {
    const nf_desc_t    *desc;          /**< 命中的型号描述符 */
    const nf_backend_t *backend;       /**< 命中的系列后端 */
    nf_opmap_t          opmap;         /**< 合并后的指令映射（含型号覆盖） */
    const nf_regmap_t  *regmap;        /**< 生效的寄存器映射 */
    const nf_timing_t  *timing;        /**< 生效的时序表 */
    uint32_t            caps;          /**< 生效能力位（已按地址模式裁剪） */
    uint8_t             io_mode;       /**< 当前 IO 模式 */
    uint8_t             addr_bytes;    /**< 当前地址宽度 */
    uint8_t             jedec[3];      /**< 实读 JEDEC ID */
    uint32_t            erase_sizes[4];/**< 当前模式下可用擦除粒度，0 结尾 */

    nor_flash_bus_t     bus;           /**< 总线虚表副本（含 ctx） */
    uint32_t            state;         /**< NF_ST_* 位集 */
    uint32_t            timeout_scale; /**< 超时倍率（100 = 手册最大值） */
    uint8_t             verify_write;
    uint8_t             sr_cache[3];   /**< SR1/SR2/SR3 缓存 */
    uint8_t             sr_valid;      /**< bit0..2 对应 SR1..SR3 是否有效 */
    uint8_t             last_op_erase; /**< 最近一次操作是否为擦除 */
    uint32_t            warn_count;    /**< 降级/告警计数 */
};

/* ------------------------------------------------------------------ */
/* 供 core/parts 共用的小工具（定义在 nor_flash.c）                     */
/* ------------------------------------------------------------------ */

/** 在指定后端里按 ID/hint 找描述符；hint 非空时按名字强制匹配 */
const nf_desc_t *nf_find_desc(const nf_backend_t *b,
                              const uint8_t jedec[3], const char *hint);

/** 读寄存器映射中某一位（依靠 sr_cache；需先刷新缓存） */
int  nf_bit_get(const nor_flash_t *dev, nf_bitpos_t pos);

/** 按寄存器映射读-改-写单个位（含 WREN、等待 tW、回读校验） */
int  nf_bit_write(nor_flash_t *dev, nf_bitpos_t pos, uint8_t value);

/** 刷新 sr_cache[reg]；返回底层错误码 */
int  nf_sr_refresh(nor_flash_t *dev, uint8_t reg);

/** 由后端调用：标记本次操作类型（决定复位后的恢复等待） */
void nf_note_erase(nor_flash_t *dev);
void nf_note_program(nor_flash_t *dev);

/** 当前是否 4 字节地址模式 */
static inline uint8_t nf_is_4b(const nor_flash_t *dev)
{
    return (dev->addr_bytes == 4u) ? 1u : 0u;
}

/** 3B/4B 指令码二选一；返回 0 表示当前模式下该操作没有可用指令码 */
static inline uint8_t nf_pick_op(uint8_t op3, uint8_t op4, int is4b)
{
    return is4b ? op4 : op3;
}

/** 页大小 */
static inline uint32_t nf_page_size(const nor_flash_t *dev)
{
    return 1u << dev->regmap->page_size_shift;
}

/* ================================================================== */
/* 7. 受限原语（core 导出，供 backend 组装指令用）                       */
/* ================================================================== */

/**
 * 一次完整的 CS 事务：cmd [addr][dummy][tx]/[rx]。
 *   cmd         指令字节
 *   addr_bytes  0 = 不带地址；3 或 4
 *   tx/rx       数据阶段：rx 非空为读方向，tx 非空为写方向
 * 返回 NOR_FLASH_OK / ERR_IO。
 */
int nf_xfer_cmd(nor_flash_t *dev, uint8_t cmd,
                uint32_t addr, uint8_t addr_bytes,
                const uint8_t *tx, uint32_t txlen,
                uint8_t *rx, uint32_t rxlen,
                uint8_t dummy);

/** 发送一条无参数短指令 */
int nf_cmd(nor_flash_t *dev, uint8_t cmd);

/** 读/写单个状态寄存器（按逻辑寄存器号；不带 WREN） */
int nf_sr_read_raw(nor_flash_t *dev, uint8_t reg, uint8_t *val);
int nf_sr_write_raw(nor_flash_t *dev, uint8_t reg, uint8_t val);

/** 轮询 SR1.BUSY 直到 0；超时置 NEED_RECOVER 并返回 ERR_TIMEOUT */
int nf_poll_sr1(nor_flash_t *dev, uint32_t timeout_ms);

/** 发 WREN 并回读 SR1 确认 WEL=1（否则 ERR_PROTECTED） */
int nf_write_enable(nor_flash_t *dev);

void     nf_delay_us(nor_flash_t *dev, uint32_t us);
void     nf_delay_ms(nor_flash_t *dev, uint32_t ms);
uint32_t nf_timeout_ms(const nor_flash_t *dev, uint32_t base_ms);

#ifdef __cplusplus
}
#endif

#endif /* NOR_FLASH_INTERNAL_H */
