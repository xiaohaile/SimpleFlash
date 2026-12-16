/**
 * @file nor_flash.h
 * @brief SPI NOR Flash 通用驱动 —— 唯一对外头文件。
 *
 * 设计约定（见设计报告 §4.4）：
 *   1. 本头文件只描述"语义"，不出现任何指令码、寄存器位号、厂商常量；
 *   2. 不支持的功能返回 NOR_FLASH_ERR_UNSUPPORTED，而不是悄悄做错；
 *   3. 不做隐式副作用：read/write/erase 互不自动联动；
 *   4. 不做动态内存：实例来自编译期确定的静态池（NOR_FLASH_MAX_DEVICES）。
 */
#ifndef NOR_FLASH_H
#define NOR_FLASH_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* 编译期配置（可由编译命令 -D 覆盖）                                    */
/* ------------------------------------------------------------------ */
#ifndef NOR_FLASH_MAX_DEVICES
#define NOR_FLASH_MAX_DEVICES   2u      /**< 同时打开的器件数上限 */
#endif

#ifndef NOR_FLASH_IO_MODE_DEFAULT
#define NOR_FLASH_IO_MODE_DEFAULT  0u   /**< 0=SINGLE 1=DUAL 2=QUAD */
#endif

/* IO 模式取值 */
#define NOR_FLASH_IO_SINGLE     0u
#define NOR_FLASH_IO_DUAL       1u
#define NOR_FLASH_IO_QUAD       2u

/* 地址模式策略 */
#define NOR_FLASH_ADDR_AUTO     0u      /**< ≤16 MB 用 3 字节；否则用 4 字节 */
#define NOR_FLASH_ADDR_FORCE_3B 1u
#define NOR_FLASH_ADDR_FORCE_4B 2u      /**< 4 字节常驻模式（EN4B） */

/* 限流返回值（open 时部分配置未能生效，器件本身仍可用） */
#ifndef NOR_FLASH_FEAT_SET_LIMITED
#define NOR_FLASH_FEAT_SET_LIMITED  1
#endif

/* ------------------------------------------------------------------ */
/* 类型与错误码                                                        */
/* ------------------------------------------------------------------ */
typedef struct nor_flash nor_flash_t;   /**< 不透明句柄 */

typedef enum {
    NOR_FLASH_OK              =  0,
    NOR_FLASH_ERR_PARAM       = -1,     /**< 空指针、长度 0、地址越界 */
    NOR_FLASH_ERR_UNSUPPORTED = -2,     /**< 该型号/该模式不支持此操作 */
    NOR_FLASH_ERR_TIMEOUT     = -3,     /**< 轮询 BUSY 超时 */
    NOR_FLASH_ERR_IO          = -4,     /**< 总线收发失败（port 上报） */
    NOR_FLASH_ERR_NOT_FOUND   = -5,     /**< 未识别到已知型号 */
    NOR_FLASH_ERR_PROTECTED   = -6,     /**< 目标区域被写保护，擦写被拒绝 */
    NOR_FLASH_ERR_ALIGN       = -7,     /**< 地址/长度不满足擦除对齐 */
    NOR_FLASH_ERR_STATE       = -8,     /**< 未就绪：忙、挂起中、掉电中、句柄未打开 */
    NOR_FLASH_ERR_VERIFY      = -9,     /**< 回读校验不一致（可选开启） */
    NOR_FLASH_ERR_NOMEM       = -10,    /**< 实例池耗尽 */
} nor_flash_err_t;

/* ------------------------------------------------------------------ */
/* 总线抽象：移植层唯一需要实现的东西                                    */
/* ------------------------------------------------------------------ */
typedef struct {
    void *ctx;                          /**< port 私有的上下文指针 */
    /**
     * 全双工收发。一次调用内 tx/rx 任一可为 NULL（只发/只收）。
     * len 为字节数。返回 0 成功，非 0 失败（驱动映射为 ERR_IO）。
     */
    int  (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
    /** 片选：1 = 拉低选中，0 = 拉高释放。不得改变 SCK 极性/相位。 */
    void (*cs)(void *ctx, int active);
    /** 微秒级忙等延时（精度 ±20% 即可，不得让出调度）。 */
    void (*delay_us)(void *ctx, uint32_t us);
    /* --- 以下可选，无则填 NULL --- */
    int  (*lock)(void *ctx);            /**< 互斥进入（成功返回 0） */
    int  (*unlock)(void *ctx);
    void (*wp)(void *ctx, int active);  /**< 硬件写保护引脚 */
    void (*reset)(void *ctx, int active);/**< 硬件复位引脚 */
} nor_flash_bus_t;

/* ------------------------------------------------------------------ */
/* 打开配置                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t  io_mode;        /**< 期望的工作模式：SINGLE/DUAL/QUAD */
    uint32_t max_sclk_hz;    /**< 0 = 用描述符的保守值（低速档上限） */
    uint8_t  addr_mode;      /**< AUTO / FORCE_3B / FORCE_4B */
    uint32_t timeout_scale;  /**< 超时倍率百分比，100 = 手册最大值；0 视同 100 */
    uint8_t  verify_write;   /**< 1 = 每次写后回读比对（调试/产线用） */
    const char *part_hint;   /**< 非空时按型号名强制匹配（ID 被改写的夹具/仿真） */
} nor_flash_cfg_t;

/** 填充一份推荐配置（SINGLE / 保守时钟 / AUTO 地址 / 100% 超时） */
void nor_flash_cfg_default(nor_flash_cfg_t *cfg);

/* ------------------------------------------------------------------ */
/* 能力位                                                              */
/* ------------------------------------------------------------------ */
#define NOR_FLASH_CAP_DUAL_IO     (1u << 0)
#define NOR_FLASH_CAP_QUAD        (1u << 1)
#define NOR_FLASH_CAP_4B_ADDR     (1u << 2)   /**< 支持 4 字节地址 */
#define NOR_FLASH_CAP_4B_OPCODE   (1u << 3)   /**< 有专用 4 字节指令集 */
#define NOR_FLASH_CAP_SUSPEND     (1u << 4)
#define NOR_FLASH_CAP_RESET_SW    (1u << 5)
#define NOR_FLASH_CAP_SFDP        (1u << 6)
#define NOR_FLASH_CAP_UID         (1u << 7)
#define NOR_FLASH_CAP_SECURITY    (1u << 8)
#define NOR_FLASH_CAP_BLOCK_LOCK  (1u << 9)   /**< 独立块/扇区锁 */
#define NOR_FLASH_CAP_QPI         (1u << 10)
#define NOR_FLASH_CAP_DTR         (1u << 11)

/* ------------------------------------------------------------------ */
/* 只读信息                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    char     name[16];         /**< 例 "W25Q64JV" */
    uint8_t  jedec_id[3];      /**< 实际读到的 9Fh 三字节 */
    uint32_t size;             /**< 字节容量 */
    uint32_t page_size;        /**< 256 */
    uint32_t erase_sizes[4];   /**< 当前模式下实际支持的擦除粒度，升序，0 结尾 */
    uint32_t caps;             /**< 当前生效的能力位（已剔除不支持项） */
    uint8_t  addr_bytes;       /**< 当前生效地址宽度：3 或 4 */
    uint8_t  io_mode;          /**< 当前生效 IO 模式 */
    uint8_t  sr_count;         /**< 状态寄存器个数（2/3） */
    uint8_t  sec_count;        /**< 安全寄存器个数，0 = 无 */
    uint16_t sec_size;         /**< 每个安全寄存器字节数 */
    uint8_t  uid_bits;         /**< 0/64/128 */
} nor_flash_info_t;

/* 逻辑寄存器编号（位定义见器件手册，不跨厂商统一） */
typedef enum {
    NOR_FLASH_REG_SR1 = 0,
    NOR_FLASH_REG_SR2 = 1,
    NOR_FLASH_REG_SR3 = 2,
    NOR_FLASH_REG_CFG = 3,     /**< 仅部分厂商有；其余返回 UNSUPPORTED */
} nor_flash_reg_t;

/* 语义化特性项 */
typedef enum {
    NOR_FLASH_FEAT_QE = 0,          /**< 1=四线使能 */
    NOR_FLASH_FEAT_DRV_STRENGTH,    /**< 0..3，0=最强（100%） */
    NOR_FLASH_FEAT_DUMMY_PROFILE,   /**< 0=低速档, 1=高速档 */
    NOR_FLASH_FEAT_VENDOR_BASE = 0x100,
} nor_flash_feature_t;

/* 安全寄存器读写方向（供 nor_flash_security_* 内部使用，不对外） */

/* ------------------------------------------------------------------ */
/* 公开 API                                                            */
/* ------------------------------------------------------------------ */

/** 探测并打开器件。成功写入 *out；失败 *out = NULL 并返回错误码。 */
int  nor_flash_open(nor_flash_t **out, const nor_flash_bus_t *bus,
                    const nor_flash_cfg_t *cfg);
/** 归还实例池槽位，不改变芯片状态（不自动掉电）。 */
void nor_flash_close(nor_flash_t *dev);

/** 任意地址、任意长度读（无页/扇区边界限制）。 */
int  nor_flash_read(nor_flash_t *dev, uint32_t addr, void *buf, uint32_t len);
/** 任意地址、任意长度写，不擦除；内部按页切分并逐页 WREN+PP+轮询。 */
int  nor_flash_write(nor_flash_t *dev, uint32_t addr, const void *buf, uint32_t len);
/** 按粒度最优组合擦除 [addr, addr+len)；要求 4 KB 对齐（否则 ERR_ALIGN）。 */
int  nor_flash_erase(nor_flash_t *dev, uint32_t addr, uint32_t len);
/** 整片擦除。超时按型号 tCE。 */
int  nor_flash_erase_chip(nor_flash_t *dev);
/** 便捷：擦除覆盖范围 + 写入。注意：会擦掉区间外同扇区的数据。 */
int  nor_flash_update(nor_flash_t *dev, uint32_t addr, const void *buf, uint32_t len);

int  nor_flash_is_busy(nor_flash_t *dev, int *busy);
int  nor_flash_wait_ready(nor_flash_t *dev, uint32_t timeout_ms);
int  nor_flash_reset(nor_flash_t *dev);
int  nor_flash_power_down(nor_flash_t *dev);
int  nor_flash_wakeup(nor_flash_t *dev);
int  nor_flash_suspend(nor_flash_t *dev);
int  nor_flash_resume(nor_flash_t *dev);

int  nor_flash_get_info(const nor_flash_t *dev, nor_flash_info_t *info);
int  nor_flash_read_jedec(nor_flash_t *dev, uint8_t id[3]);
/** 读唯一 ID：*len 入参为缓冲大小，出参为实际长度（W25Q 8 字节 / GD 16 字节）。 */
int  nor_flash_read_uid(nor_flash_t *dev, uint8_t *buf, uint32_t *len);
int  nor_flash_read_sfdp(nor_flash_t *dev, uint32_t off, void *buf, uint32_t len);

int  nor_flash_reg_read(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t *val);
int  nor_flash_reg_write(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t val);
int  nor_flash_get_feature(nor_flash_t *dev, uint32_t feat, uint32_t *val);
int  nor_flash_set_feature(nor_flash_t *dev, uint32_t feat, uint32_t val);

int  nor_flash_security_read(nor_flash_t *dev, uint8_t idx, uint32_t off,
                             void *buf, uint32_t len);
int  nor_flash_security_write(nor_flash_t *dev, uint8_t idx, uint32_t off,
                              const void *buf, uint32_t len);
int  nor_flash_security_erase(nor_flash_t *dev, uint8_t idx);

int  nor_flash_ioctl(nor_flash_t *dev, uint32_t cmd, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* NOR_FLASH_H */
