/**
 * @file nor_flash.c
 * @brief 通用层（core）：对象/探测分发、读写擦调度、超时、特性。
 *
 * 约束（设计报告 §5.2）：本文件不出现任何芯片指令码与寄存器位号。
 * 所有指令都由 backend 的 ops 与描述符给出。
 */
#include <string.h>

#include "nor_flash_internal.h"

/* 内部状态位：SR1 的 BUSY / WEL 是跨厂商一致的两个位，允许 core 直接判读 */
#define NF_SR1_BUSY   0x01u
#define NF_SR1_WEL    0x02u

/* ------------------------------------------------------------------ */
/* 已注册后端清单：新增系列时只在这里加一行                             */
/* ------------------------------------------------------------------ */
extern const nf_backend_t w25q_backend;

static const nf_backend_t *const nf_backends[] = {
    &w25q_backend,
};

const nf_backend_t *const *nf_backends_begin(void)
{
    return &nf_backends[0];
}

const nf_backend_t *const *nf_backends_end(void)
{
    return &nf_backends[0] + (sizeof(nf_backends) / sizeof(nf_backends[0]));
}

/* ------------------------------------------------------------------ */
/* 静态实例池                                                          */
/* ------------------------------------------------------------------ */
static struct nor_flash nf_pool[NOR_FLASH_MAX_DEVICES];

static struct nor_flash *nf_pool_alloc(void)
{
    unsigned i;
    for (i = 0; i < NOR_FLASH_MAX_DEVICES; i++) {
        if (!(nf_pool[i].state & NF_ST_OPEN))
            return &nf_pool[i];
    }
    return NULL;
}

static int nf_is_valid(const nor_flash_t *dev)
{
    return dev != NULL && (dev->state & NF_ST_OPEN) != 0u;
}

/* ------------------------------------------------------------------ */
/* 延时与超时换算                                                      */
/* ------------------------------------------------------------------ */
void nf_delay_us(nor_flash_t *dev, uint32_t us)
{
    if (dev->bus.delay_us != NULL) {
        dev->bus.delay_us(dev->bus.ctx, us);
    } else {
        volatile uint32_t n = us;
        while (n--) { ; }
    }
}

void nf_delay_ms(nor_flash_t *dev, uint32_t ms)
{
    while (ms--)
        nf_delay_us(dev, 1000u);
}

uint32_t nf_timeout_ms(const nor_flash_t *dev, uint32_t base_ms)
{
    uint32_t scale = dev->timeout_scale ? dev->timeout_scale : 100u;
    uint64_t v = (uint64_t)base_ms * scale / 100u;
    v = v + v / 5u;                            /* +20% 余量 */
    if (v < 1u)
        v = 1u;
    if (v > 0xFFFFFFFFu)
        v = 0xFFFFFFFFu;
    return (uint32_t)v;
}

void nf_note_erase(nor_flash_t *dev)
{
    dev->last_op_erase = 1u;
    dev->state |= NF_ST_LAST_ERASE;
}

void nf_note_program(nor_flash_t *dev)
{
    dev->last_op_erase = 0u;
    dev->state &= ~NF_ST_LAST_ERASE;
}

/* ------------------------------------------------------------------ */
/* 总线事务原语                                                        */
/* ------------------------------------------------------------------ */
int nf_xfer_cmd(nor_flash_t *dev, uint8_t cmd,
                uint32_t addr, uint8_t addr_bytes,
                const uint8_t *tx, uint32_t txlen,
                uint8_t *rx, uint32_t rxlen,
                uint8_t dummy)
{
    const nor_flash_bus_t *b = &dev->bus;
    uint8_t hdr[6];
    uint32_t hlen = 0;
    int rc = NOR_FLASH_OK;

    hdr[hlen++] = cmd;
    if (addr_bytes == 4u)
        hdr[hlen++] = (uint8_t)(addr >> 24);
    if (addr_bytes != 0u) {
        hdr[hlen++] = (uint8_t)(addr >> 16);
        hdr[hlen++] = (uint8_t)(addr >> 8);
        hdr[hlen++] = (uint8_t)(addr);
    }
    while (dummy-- > 0u)
        hdr[hlen++] = 0xFFu;

    /* 一次 CS 事务：头 + 写数据 或 头 + 读数据 */
    b->cs(b->ctx, 1);
    if (b->xfer(b->ctx, hdr, NULL, hlen) != 0) {
        rc = NOR_FLASH_ERR_IO;
        goto out;
    }
    if (rx != NULL && rxlen > 0u) {
        if (b->xfer(b->ctx, NULL, rx, rxlen) != 0)
            rc = NOR_FLASH_ERR_IO;
    } else if (tx != NULL && txlen > 0u) {
        if (b->xfer(b->ctx, tx, NULL, txlen) != 0)
            rc = NOR_FLASH_ERR_IO;
    }
out:
    b->cs(b->ctx, 0);
    return rc;
}

int nf_cmd(nor_flash_t *dev, uint8_t cmd)
{
    return nf_xfer_cmd(dev, cmd, 0u, 0u, NULL, 0u, NULL, 0u, 0u);
}

/* ------------------------------------------------------------------ */
/* 探测辅助                                                            */
/* ------------------------------------------------------------------ */
const nf_desc_t *nf_find_desc(const nf_backend_t *b, const uint8_t jedec[3],
                              const char *hint)
{
    unsigned i;
    if (b == NULL || b->descs == NULL)
        return NULL;

    for (i = 0; i < b->desc_count; i++) {
        const nf_desc_t *d = &b->descs[i];
        unsigned k;

        if (hint != NULL && hint[0] != '\0') {
            if (strncmp(d->name, hint, 15) == 0)
                return d;
            continue;
        }
        for (k = 0; k < 3u; k++) {
            if (((jedec[k] ^ d->id[k]) & d->id_mask[k]) != 0u)
                break;
        }
        if (k == 3u)
            return d;

        for (k = 0; k < d->id_alt_count; k++) {
            unsigned j;
            if (d->id_alt == NULL)
                break;
            for (j = 0; j < 3u; j++) {
                if (((jedec[j] ^ d->id_alt[k][j]) & d->id_mask[j]) != 0u)
                    break;
            }
            if (j == 3u)
                return d;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* 配置默认值                                                          */
/* ------------------------------------------------------------------ */
void nor_flash_cfg_default(nor_flash_cfg_t *cfg)
{
    if (cfg == NULL)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->io_mode = NOR_FLASH_IO_MODE_DEFAULT;
    cfg->addr_mode = NOR_FLASH_ADDR_AUTO;
    cfg->timeout_scale = 100u;
}

/* ------------------------------------------------------------------ */
/* 状态寄存器访问原语                                                  */
/* ------------------------------------------------------------------ */
int nf_sr_read_raw(nor_flash_t *dev, uint8_t reg, uint8_t *val)
{
    uint8_t op;
    if (val == NULL)
        return NOR_FLASH_ERR_PARAM;
    switch (reg) {
    case NOR_FLASH_REG_SR1: op = dev->opmap.rdsr1; break;
    case NOR_FLASH_REG_SR2: op = dev->opmap.rdsr2; break;
    case NOR_FLASH_REG_SR3: op = dev->opmap.rdsr3; break;
    default: return NOR_FLASH_ERR_UNSUPPORTED;
    }
    if (op == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_xfer_cmd(dev, op, 0u, 0u, NULL, 0u, val, 1u, 0u);
}

int nf_sr_write_raw(nor_flash_t *dev, uint8_t reg, uint8_t val)
{
    uint8_t op;
    switch (reg) {
    case NOR_FLASH_REG_SR1: op = dev->opmap.wrsr1; break;
    case NOR_FLASH_REG_SR2: op = dev->opmap.wrsr2; break;
    case NOR_FLASH_REG_SR3: op = dev->opmap.wrsr3; break;
    default: return NOR_FLASH_ERR_UNSUPPORTED;
    }
    if (op == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_xfer_cmd(dev, op, 0u, 0u, &val, 1u, NULL, 0u, 0u);
}

int nf_sr_refresh(nor_flash_t *dev, uint8_t reg)
{
    uint8_t v;
    int rc;
    if (reg >= 3u)
        return NOR_FLASH_ERR_PARAM;
    rc = nf_sr_read_raw(dev, reg, &v);
    if (rc != NOR_FLASH_OK)
        return rc;
    dev->sr_cache[reg] = v;
    dev->sr_valid |= (uint8_t)(1u << reg);
    return NOR_FLASH_OK;
}

int nf_poll_sr1(nor_flash_t *dev, uint32_t timeout_ms)
{
    uint32_t elapsed_us = 0;
    uint32_t limit_us = timeout_ms * 1000u;
    uint32_t backoff_us;
    uint8_t sr;
    int rc;

    for (backoff_us = 100u; ; backoff_us += 100u) {
        uint32_t step;
        if (backoff_us > 1000u)
            backoff_us = 1000u;

        rc = nf_sr_read_raw(dev, NOR_FLASH_REG_SR1, &sr);
        if (rc != NOR_FLASH_OK)
            return rc;
        dev->sr_cache[NOR_FLASH_REG_SR1] = sr;
        dev->sr_valid |= (uint8_t)(1u << NOR_FLASH_REG_SR1);
        if ((sr & NF_SR1_BUSY) == 0u)
            return NOR_FLASH_OK;

        if (elapsed_us >= limit_us)
            break;
        step = backoff_us;
        if (step > limit_us - elapsed_us)
            step = limit_us - elapsed_us;
        nf_delay_us(dev, step);
        elapsed_us += step;
    }
    dev->state |= NF_ST_NEED_RECOVER;
    return NOR_FLASH_ERR_TIMEOUT;
}

int nf_write_enable(nor_flash_t *dev)
{
    uint8_t sr;
    if (dev->opmap.wren == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (nf_cmd(dev, dev->opmap.wren) != NOR_FLASH_OK)
        return NOR_FLASH_ERR_IO;
    if (nf_sr_read_raw(dev, NOR_FLASH_REG_SR1, &sr) != NOR_FLASH_OK)
        return NOR_FLASH_ERR_IO;
    if ((sr & NF_SR1_WEL) == 0u)
        return NOR_FLASH_ERR_PROTECTED;
    return NOR_FLASH_OK;
}

int nf_bit_get(const nor_flash_t *dev, nf_bitpos_t pos)
{
    if (pos.bit == NF_NO_BIT || pos.reg >= 3u)
        return 0;
    if (!(dev->sr_valid & (1u << pos.reg)))
        return 0;
    return (dev->sr_cache[pos.reg] >> pos.bit) & 1u;
}

int nf_bit_write(nor_flash_t *dev, nf_bitpos_t pos, uint8_t value)
{
    uint8_t cur = 0, next;
    int rc;

    if (pos.bit == NF_NO_BIT)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (pos.reg >= 3u)
        return NOR_FLASH_ERR_UNSUPPORTED;

    rc = nf_sr_read_raw(dev, pos.reg, &cur);
    if (rc != NOR_FLASH_OK)
        return rc;

    next = (uint8_t)((cur & ~(1u << pos.bit)) |
                     ((value ? 1u : 0u) << pos.bit));
    if (pos.reg == NOR_FLASH_REG_SR1) {
        /* WEL/BUSY 是只读状态位，写入时保持原值 */
        next = (uint8_t)((next & ~(NF_SR1_BUSY | NF_SR1_WEL)) |
                         (cur & (NF_SR1_BUSY | NF_SR1_WEL)));
    }

    rc = nf_write_enable(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_sr_write_raw(dev, pos.reg, next);
    if (rc != NOR_FLASH_OK)
        return rc;

    nf_delay_ms(dev, nf_timeout_ms(dev, dev->timing->t_w_max_ms));
    rc = nf_sr_read_raw(dev, pos.reg, &cur);
    if (rc != NOR_FLASH_OK)
        return rc;
    dev->sr_cache[pos.reg] = cur;
    dev->sr_valid |= (uint8_t)(1u << pos.reg);
    if (((cur >> pos.bit) & 1u) != (value ? 1u : 0u))
        return NOR_FLASH_ERR_PROTECTED;
    return NOR_FLASH_OK;
}

/* ------------------------------------------------------------------ */
/* 打开：映射合并与模式应用                                             */
/* ------------------------------------------------------------------ */
static void nf_merge_opmap(nor_flash_t *dev)
{
    const nf_opmap_t *base = dev->backend->default_opmap;
    const nf_opmap_t *ov = dev->desc->opmap;
    unsigned i;

    if (base != NULL)
        dev->opmap = *base;
    else
        memset(&dev->opmap, 0, sizeof(dev->opmap));

    if (ov != NULL) {
        /* 逐字节非 0 覆盖：型号表只需写要改的字段 */
        const unsigned char *s = (const unsigned char *)ov;
        unsigned char *d = (unsigned char *)&dev->opmap;
        for (i = 0; i < sizeof(dev->opmap); i++) {
            if (s[i] != 0u)
                d[i] = s[i];
        }
    }
}

/* 按当前地址宽度裁剪擦除粒度表与能力位 */
static void nf_apply_addr_caps(nor_flash_t *dev)
{
    unsigned i, o = 0;
    int is4b = nf_is_4b(dev);

    for (i = 0; i < 4u && dev->desc->erase[i] != 0u; i++) {
        uint32_t sz = dev->desc->erase[i];
        uint8_t op = 0;
        if (sz == 4096u)
            op = nf_pick_op(dev->opmap.se, dev->opmap.se_4b, is4b);
        else if (sz == 32768u)
            op = nf_pick_op(dev->opmap.be32, dev->opmap.be32_4b, is4b);
        else if (sz == 65536u)
            op = nf_pick_op(dev->opmap.be64, dev->opmap.be64_4b, is4b);
        if (op == 0u)
            continue;
        dev->erase_sizes[o++] = sz;
    }
    for (; o < 4u; o++)
        dev->erase_sizes[o] = 0u;

    if (!is4b)
        dev->caps &= ~(NOR_FLASH_CAP_4B_ADDR | NOR_FLASH_CAP_4B_OPCODE);
}

static int nf_apply_io_mode(nor_flash_t *dev, uint8_t io_mode)
{
    int rc;

    if (io_mode == NOR_FLASH_IO_SINGLE) {
        dev->io_mode = io_mode;
        return NOR_FLASH_OK;
    }
    if (io_mode == NOR_FLASH_IO_DUAL) {
        if (!(dev->caps & NOR_FLASH_CAP_DUAL_IO))
            return NOR_FLASH_ERR_UNSUPPORTED;
    } else if (io_mode == NOR_FLASH_IO_QUAD) {
        if (!(dev->caps & NOR_FLASH_CAP_QUAD))
            return NOR_FLASH_ERR_UNSUPPORTED;
        if (dev->regmap->qe.bit == NF_NO_BIT)
            return NOR_FLASH_ERR_UNSUPPORTED;
        if (!nf_bit_get(dev, dev->regmap->qe)) {
            rc = nf_bit_write(dev, dev->regmap->qe, 1u);
            if (rc != NOR_FLASH_OK)
                return rc;
        }
    } else {
        return NOR_FLASH_ERR_UNSUPPORTED;
    }

    dev->io_mode = io_mode;
    if (dev->backend->set_io_mode != NULL)
        return dev->backend->set_io_mode(dev, io_mode);
    return NOR_FLASH_OK;
}

int nor_flash_open(nor_flash_t **out, const nor_flash_bus_t *bus,
                   const nor_flash_cfg_t *cfg_in)
{
    nor_flash_cfg_t cfg;
    const nf_backend_t *const *it;
    const nf_backend_t *const *end;
    const nf_backend_t *const *p;
    struct nor_flash *dev;
    uint8_t id[3];
    int rc;
    int locked = 0;

    if (out == NULL)
        return NOR_FLASH_ERR_PARAM;
    *out = NULL;
    if (bus == NULL || bus->xfer == NULL || bus->cs == NULL ||
        bus->delay_us == NULL)
        return NOR_FLASH_ERR_PARAM;

    if (cfg_in != NULL)
        cfg = *cfg_in;
    else
        nor_flash_cfg_default(&cfg);
    if (cfg.timeout_scale == 0u)
        cfg.timeout_scale = 100u;

    dev = nf_pool_alloc();
    if (dev == NULL)
        return NOR_FLASH_ERR_NOMEM;

    memset(dev, 0, sizeof(*dev));
    dev->bus = *bus;
    dev->timeout_scale = cfg.timeout_scale;
    dev->verify_write = cfg.verify_write;
    dev->state = NF_ST_OPEN;

    if (dev->bus.lock != NULL) {
        if (dev->bus.lock(dev->bus.ctx) != 0) {
            dev->state = 0u;
            return NOR_FLASH_ERR_IO;
        }
        locked = 1;
    }

    /* 1. 上电稳定：保守 5 ms（覆盖三家 t_VSL 最大值 3 ms 并留余量） */
    nf_delay_ms(dev, 5u);

    /* 2. 先按"能读到的第一个后端"的 JEDEC 指令读 ID。
     *    此时还没有描述符，若注册段为空则直接失败。 */
    it = nf_backends_begin();
    end = nf_backends_end();
    p = it;
    if (p == NULL || p == end) {
        rc = NOR_FLASH_ERR_NOT_FOUND;
        goto fail;
    }

    /* 用第一个后端的默认 opmap 的 jedec_id 作为引导指令（3 字节） */
    rc = NOR_FLASH_ERR_IO;
    {
        const nf_opmap_t *boot = (*p)->default_opmap;
        uint8_t op = (boot != NULL) ? boot->jedec_id : 0u;
        int tries;
        if (op == 0u) {
            rc = NOR_FLASH_ERR_NOT_FOUND;
            goto fail;
        }
        for (tries = 0; tries < 3; tries++) {
            rc = nf_xfer_cmd(dev, op, 0u, 0u, NULL, 0u, id, 3u, 0u);
            if (rc != NOR_FLASH_OK)
                continue;
            if (id[0] == 0xFFu && id[1] == 0xFFu && id[2] == 0xFFu) {
                /* 总线悬空或器件未就绪：重试 */
                nf_delay_ms(dev, 1u);
                continue;
            }
            break;
        }
        if (rc != NOR_FLASH_OK || (id[0] == 0xFFu && id[1] == 0xFFu &&
                                   id[2] == 0xFFu)) {
            rc = NOR_FLASH_ERR_NOT_FOUND;
            goto fail;
        }
    }
    memcpy(dev->jedec, id, 3u);

    /* 3. 遍历已注册后端，探测 */
    rc = NOR_FLASH_ERR_NOT_FOUND;
    for (it = p; it < end; it++) {
        const nf_backend_t *b = *it;
        if (b == NULL || b->probe == NULL)
            continue;
        dev->desc = NULL;
        if (b->probe(dev, dev->jedec, cfg.part_hint) == NOR_FLASH_OK &&
            dev->desc != NULL) {
            dev->backend = b;
            rc = NOR_FLASH_OK;
            break;
        }
    }
    if (rc != NOR_FLASH_OK)
        goto fail;

    /* 4. 合并映射、裁剪能力 */
    dev->regmap = dev->desc->regmap ? dev->desc->regmap : dev->backend->default_regmap;
    dev->timing = dev->desc->timing ? dev->desc->timing : dev->backend->default_timing;
    if (dev->regmap == NULL || dev->timing == NULL) {
        rc = NOR_FLASH_ERR_NOT_FOUND;
        goto fail;
    }
    nf_merge_opmap(dev);
    dev->caps = dev->desc->caps;
    dev->addr_bytes = dev->desc->addr_bytes;
    nf_apply_addr_caps(dev);

    /* 5. 读状态寄存器建立缓存 */
    {
        uint8_t r, n = dev->regmap->sr_count;
        if (n > 3u)
            n = 3u;
        for (r = 0; r < n; r++) {
            dev->sr_valid &= (uint8_t)~(1u << r);
            (void)nf_sr_refresh(dev, r);
        }
    }

    /* 6. IO 模式（QE / 哑元） */
    rc = nf_apply_io_mode(dev, cfg.io_mode);
    if (rc != NOR_FLASH_OK)
        goto fail;

    /* 7. 地址模式：>16 MB 且支持 4B 时按 cfg.addr_mode 决定 */
    if (dev->desc->size > (16u << 20) &&
        (dev->desc->caps & NOR_FLASH_CAP_4B_ADDR)) {
        if (cfg.addr_mode == NOR_FLASH_ADDR_FORCE_4B) {
            dev->addr_bytes = 4u;
            if (dev->backend->set_addr_mode != NULL && dev->opmap.en4b != 0u) {
                rc = dev->backend->set_addr_mode(dev, 4u);
                if (rc != NOR_FLASH_OK)
                    goto fail;
                dev->state |= NF_ST_4B_RESIDENT;
            }
        } else if (cfg.addr_mode == NOR_FLASH_ADDR_AUTO) {
            dev->addr_bytes = 4u;       /* 走专用 4 字节指令码 */
        } else {
            dev->addr_bytes = 3u;       /* FORCE_3B：仅 16 MB 内可用 */
        }
        nf_apply_addr_caps(dev);
    }

    /* 8. 型号变体钩子 */
    if (dev->desc->variant_init != NULL) {
        rc = dev->desc->variant_init(dev);
        if (rc != NOR_FLASH_OK)
            goto fail;
    }

    if (locked)
        (void)dev->bus.unlock(dev->bus.ctx);
    *out = dev;
    return NOR_FLASH_OK;

fail:
    if (locked)
        (void)dev->bus.unlock(dev->bus.ctx);
    dev->state = 0u;
    dev->desc = NULL;
    return rc;
}

void nor_flash_close(nor_flash_t *dev)
{
    if (dev == NULL)
        return;
    dev->state = 0u;
    dev->desc = NULL;
    dev->backend = NULL;
    memset(&dev->bus, 0, sizeof(dev->bus));
}

/* ------------------------------------------------------------------ */
/* 信息查询                                                            */
/* ------------------------------------------------------------------ */
int nor_flash_get_info(const nor_flash_t *dev, nor_flash_info_t *info)
{
    unsigned i;
    if (!nf_is_valid(dev) || info == NULL)
        return NOR_FLASH_ERR_PARAM;
    memset(info, 0, sizeof(*info));
    strncpy(info->name, dev->desc->name, sizeof(info->name) - 1u);
    memcpy(info->jedec_id, dev->jedec, 3u);
    info->size = dev->desc->size;
    info->page_size = nf_page_size(dev);
    for (i = 0; i < 4u; i++)
        info->erase_sizes[i] = dev->erase_sizes[i];
    info->caps = dev->caps;
    info->addr_bytes = dev->addr_bytes;
    info->io_mode = dev->io_mode;
    info->sr_count = dev->regmap->sr_count;
    info->sec_count = dev->desc->sec_count;
    info->sec_size = dev->desc->sec_size;
    info->uid_bits = dev->desc->uid_bits;
    return NOR_FLASH_OK;
}

int nor_flash_read_jedec(nor_flash_t *dev, uint8_t id[3])
{
    if (!nf_is_valid(dev) || id == NULL)
        return NOR_FLASH_ERR_PARAM;
    if (dev->opmap.jedec_id == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return nf_xfer_cmd(dev, dev->opmap.jedec_id, 0u, 0u, NULL, 0u, id, 3u, 0u);
}

/* ------------------------------------------------------------------ */
/* 读 / 写 / 擦                                                        */
/* ------------------------------------------------------------------ */
static int nf_head_check(const nor_flash_t *dev)
{
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (dev->state & (NF_ST_POWER_DOWN | NF_ST_SUSPENDED))
        return NOR_FLASH_ERR_STATE;
    return NOR_FLASH_OK;
}

int nor_flash_read(nor_flash_t *dev, uint32_t addr, void *buf, uint32_t len)
{
    int rc = nf_head_check(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    if (buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (addr >= dev->desc->size || len > dev->desc->size - addr)
        return NOR_FLASH_ERR_PARAM;

    if (dev->state & NF_ST_NEED_RECOVER) {
        rc = nor_flash_reset(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
    }
    return dev->backend->read(dev, addr, buf, len);
}

int nor_flash_write(nor_flash_t *dev, uint32_t addr, const void *buf, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t page, remaining;
    int rc = nf_head_check(dev);

    if (rc != NOR_FLASH_OK)
        return rc;
    if (buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (addr >= dev->desc->size || len > dev->desc->size - addr)
        return NOR_FLASH_ERR_PARAM;
    if (dev->state & NF_ST_NEED_RECOVER) {
        rc = nor_flash_reset(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
    }

    page = nf_page_size(dev);
    remaining = len;
    while (remaining > 0u) {
        uint32_t off = addr % page;
        uint32_t chunk = page - off;
        if (chunk > remaining)
            chunk = remaining;

        rc = dev->backend->program_page(dev, addr, p, chunk);
        if (rc != NOR_FLASH_OK)
            return rc;
        rc = dev->backend->poll_ready(dev, nf_timeout_ms(dev, dev->timing->t_pp_max_us / 1000u));
        if (rc != NOR_FLASH_OK)
            return rc;
        {
            /* WEL 判据：正常完成的 PP 会清 WEL；被保护拒绝的 PP 不动它。
             * 这是三家通用、零成本的"指令是否被接受"探针。 */
            uint8_t sr;
            rc = nf_sr_read_raw(dev, NOR_FLASH_REG_SR1, &sr);
            if (rc != NOR_FLASH_OK)
                return rc;
            if (sr & NF_SR1_WEL)
                return NOR_FLASH_ERR_PROTECTED;
        }
        if (dev->desc->variant_check != NULL) {
            rc = dev->desc->variant_check(dev);
            if (rc != NOR_FLASH_OK)
                return rc;
        }
        if (dev->verify_write) {
            uint8_t tmp[32];
            uint32_t v = 0;
            while (v < chunk) {
                uint32_t n = chunk - v;
                if (n > sizeof(tmp))
                    n = sizeof(tmp);
                rc = dev->backend->read(dev, addr + v, tmp, n);
                if (rc != NOR_FLASH_OK)
                    return rc;
                if (memcmp(tmp, p + v, n) != 0)
                    return NOR_FLASH_ERR_VERIFY;
                v += n;
            }
        }
        addr += chunk;
        p += chunk;
        remaining -= chunk;
    }
    return NOR_FLASH_OK;
}

/* 擦除规划：从大到小贪心，仅使用当前模式下可用的粒度 */
int nor_flash_erase(nor_flash_t *dev, uint32_t addr, uint32_t len)
{
    int rc = nf_head_check(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    if (len == 0u || (addr & 0xFFFu) != 0u || (len & 0xFFFu) != 0u)
        return NOR_FLASH_ERR_ALIGN;
    if (addr >= dev->desc->size || len > dev->desc->size - addr)
        return NOR_FLASH_ERR_PARAM;

    while (len > 0u) {
        uint32_t unit = 0;
        unsigned i;
        for (i = 0; i < 4u && dev->erase_sizes[i] != 0u; i++) {
            uint32_t sz = dev->erase_sizes[i];
            if (len >= sz && (addr % sz) == 0u)
                unit = sz;            /* 升序表：取满足条件的最大粒度 */
        }
        if (unit == 0u)
            return NOR_FLASH_ERR_ALIGN;

        rc = dev->backend->erase_unit(dev, addr, unit);
        if (rc != NOR_FLASH_OK)
            return rc;
        {
            uint8_t sr;
            rc = nf_sr_read_raw(dev, NOR_FLASH_REG_SR1, &sr);
            if (rc != NOR_FLASH_OK)
                return rc;
            if (sr & NF_SR1_WEL)
                return NOR_FLASH_ERR_PROTECTED;
        }
        addr += unit;
        len -= unit;
    }
    return NOR_FLASH_OK;
}

int nor_flash_erase_chip(nor_flash_t *dev)
{
    int rc = nf_head_check(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_write_enable(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_cmd(dev, dev->opmap.ce);
    if (rc != NOR_FLASH_OK)
        return rc;
    nf_note_erase(dev);
    return dev->backend->poll_ready(dev, nf_timeout_ms(dev, dev->timing->t_ce_max_ms));
}

int nor_flash_update(nor_flash_t *dev, uint32_t addr, const void *buf, uint32_t len)
{
    uint32_t page = nf_page_size(dev);
    uint32_t start, end;
    int rc;

    if (!nf_is_valid(dev) || buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (addr >= dev->desc->size || len > dev->desc->size - addr)
        return NOR_FLASH_ERR_PARAM;

    start = addr & ~(page - 1u);
    end = (addr + len + page - 1u) & ~(page - 1u);
    rc = nor_flash_erase(dev, start, end - start);
    if (rc != NOR_FLASH_OK)
        return rc;
    return nor_flash_write(dev, addr, buf, len);
}

/* ------------------------------------------------------------------ */
/* 状态与恢复                                                          */
/* ------------------------------------------------------------------ */
int nor_flash_is_busy(nor_flash_t *dev, int *busy)
{
    uint8_t sr;
    if (!nf_is_valid(dev) || busy == NULL)
        return NOR_FLASH_ERR_PARAM;
    if (dev->state & NF_ST_POWER_DOWN)
        return NOR_FLASH_ERR_STATE;
    if (nf_sr_read_raw(dev, NOR_FLASH_REG_SR1, &sr) != NOR_FLASH_OK)
        return NOR_FLASH_ERR_IO;
    *busy = (sr & NF_SR1_BUSY) ? 1 : 0;
    return NOR_FLASH_OK;
}

int nor_flash_wait_ready(nor_flash_t *dev, uint32_t timeout_ms)
{
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (timeout_ms == 0u)
        timeout_ms = nf_timeout_ms(dev, dev->timing->t_be64_max_us / 1000u);
    return dev->backend->poll_ready(dev, timeout_ms);
}

int nor_flash_reset(nor_flash_t *dev)
{
    uint32_t t;
    int rc;

    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;

    if (dev->backend->reset != NULL) {
        rc = dev->backend->reset(dev);
        if (rc != NOR_FLASH_OK)
            return rc;
    } else {
        if (!(dev->caps & NOR_FLASH_CAP_RESET_SW))
            return NOR_FLASH_ERR_UNSUPPORTED;
        rc = nf_cmd(dev, dev->opmap.reset_en);
        if (rc == NOR_FLASH_OK)
            rc = nf_cmd(dev, dev->opmap.reset);
        if (rc != NOR_FLASH_OK)
            return rc;
    }

    t = (dev->state & NF_ST_LAST_ERASE) && (dev->timing->t_rst_erase_us != 0u)
            ? dev->timing->t_rst_erase_us
            : dev->timing->t_rst_us;
    nf_delay_us(dev, t);

    dev->state &= ~(NF_ST_NEED_RECOVER | NF_ST_SUSPENDED | NF_ST_POWER_DOWN);

    /* 4 字节常驻模式下复位会退回上电默认地址模式，需要重新进入 */
    if ((dev->state & NF_ST_4B_RESIDENT) && dev->opmap.en4b != 0u) {
        rc = nf_cmd(dev, dev->opmap.en4b);
        if (rc != NOR_FLASH_OK)
            return rc;
    }
    return NOR_FLASH_OK;
}

int nor_flash_power_down(nor_flash_t *dev)
{
    int rc;
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (dev->opmap.power_down == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    rc = nf_cmd(dev, dev->opmap.power_down);
    if (rc != NOR_FLASH_OK)
        return rc;
    nf_delay_us(dev, 3u);          /* tDP */
    dev->state |= NF_ST_POWER_DOWN;
    return NOR_FLASH_OK;
}

int nor_flash_wakeup(nor_flash_t *dev)
{
    int rc;
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (dev->opmap.release_pd == 0u)
        return NOR_FLASH_ERR_UNSUPPORTED;
    rc = nf_cmd(dev, dev->opmap.release_pd);
    if (rc != NOR_FLASH_OK)
        return rc;
    dev->state &= ~NF_ST_POWER_DOWN;
    nf_delay_us(dev, dev->timing->t_res_us);
    return NOR_FLASH_OK;
}

int nor_flash_suspend(nor_flash_t *dev)
{
    int rc;
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (!(dev->caps & NOR_FLASH_CAP_SUSPEND) || dev->backend->suspend == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    rc = dev->backend->suspend(dev);
    if (rc == NOR_FLASH_OK) {
        dev->state |= NF_ST_SUSPENDED;
        nf_delay_us(dev, dev->timing->t_sus_us);
    }
    return rc;
}

int nor_flash_resume(nor_flash_t *dev)
{
    int rc;
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (dev->backend->resume == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    rc = dev->backend->resume(dev);
    if (rc == NOR_FLASH_OK)
        dev->state &= ~NF_ST_SUSPENDED;
    return rc;
}

/* ------------------------------------------------------------------ */
/* 特性 / 寄存器 / UID / SFDP / 安全区 / ioctl                          */
/* ------------------------------------------------------------------ */
int nor_flash_reg_read(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t *val)
{
    if (!nf_is_valid(dev) || val == NULL)
        return NOR_FLASH_ERR_PARAM;
    if (reg >= NOR_FLASH_REG_CFG) {
        if (dev->backend->reg_read == NULL)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return dev->backend->reg_read(dev, reg, val);
    }
    {
        int rc = nf_sr_read_raw(dev, (uint8_t)reg, val);
        if (rc == NOR_FLASH_OK) {
            dev->sr_cache[reg] = *val;
            dev->sr_valid |= (uint8_t)(1u << reg);
        }
        return rc;
    }
}

int nor_flash_reg_write(nor_flash_t *dev, nor_flash_reg_t reg, uint8_t val)
{
    int rc;
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (reg >= NOR_FLASH_REG_CFG) {
        if (dev->backend->reg_write == NULL)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return dev->backend->reg_write(dev, reg, val);
    }
    rc = nf_write_enable(dev);
    if (rc != NOR_FLASH_OK)
        return rc;
    rc = nf_sr_write_raw(dev, (uint8_t)reg, val);
    if (rc != NOR_FLASH_OK)
        return rc;
    nf_delay_ms(dev, nf_timeout_ms(dev, dev->timing->t_w_max_ms));
    dev->sr_cache[reg] = val;
    dev->sr_valid |= (uint8_t)(1u << reg);
    return NOR_FLASH_OK;
}

int nor_flash_get_feature(nor_flash_t *dev, uint32_t feat, uint32_t *val)
{
    if (!nf_is_valid(dev) || val == NULL)
        return NOR_FLASH_ERR_PARAM;
    switch (feat) {
    case NOR_FLASH_FEAT_QE:
        if (dev->regmap->qe.bit == NF_NO_BIT)
            return NOR_FLASH_ERR_UNSUPPORTED;
        *val = (uint32_t)nf_bit_get(dev, dev->regmap->qe);
        return NOR_FLASH_OK;
    default:
        return NOR_FLASH_ERR_UNSUPPORTED;
    }
}

int nor_flash_set_feature(nor_flash_t *dev, uint32_t feat, uint32_t val)
{
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    switch (feat) {
    case NOR_FLASH_FEAT_QE:
        if (dev->regmap->qe.bit == NF_NO_BIT)
            return NOR_FLASH_ERR_UNSUPPORTED;
        return nf_bit_write(dev, dev->regmap->qe, (uint8_t)(val ? 1u : 0u));
    default:
        return NOR_FLASH_ERR_UNSUPPORTED;
    }
}

int nor_flash_read_uid(nor_flash_t *dev, uint8_t *buf, uint32_t *len)
{
    if (!nf_is_valid(dev) || buf == NULL || len == NULL)
        return NOR_FLASH_ERR_PARAM;
    if (!(dev->caps & NOR_FLASH_CAP_UID) || dev->backend->read_uid == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return dev->backend->read_uid(dev, buf, len);
}

int nor_flash_read_sfdp(nor_flash_t *dev, uint32_t off, void *buf, uint32_t len)
{
    if (!nf_is_valid(dev) || buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (!(dev->caps & NOR_FLASH_CAP_SFDP) || dev->backend->read_sfdp == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return dev->backend->read_sfdp(dev, off, buf, len);
}

int nor_flash_security_read(nor_flash_t *dev, uint8_t idx, uint32_t off,
                            void *buf, uint32_t len)
{
    if (!nf_is_valid(dev) || buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (!(dev->caps & NOR_FLASH_CAP_SECURITY) || dev->backend->security == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (idx >= dev->desc->sec_count || off >= dev->desc->sec_size ||
        len > dev->desc->sec_size - off)
        return NOR_FLASH_ERR_PARAM;
    return dev->backend->security(dev, 0u, idx, off, buf, len);
}

int nor_flash_security_write(nor_flash_t *dev, uint8_t idx, uint32_t off,
                             const void *buf, uint32_t len)
{
    if (!nf_is_valid(dev) || buf == NULL || len == 0u)
        return NOR_FLASH_ERR_PARAM;
    if (!(dev->caps & NOR_FLASH_CAP_SECURITY) || dev->backend->security == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (idx >= dev->desc->sec_count || off >= dev->desc->sec_size ||
        len > dev->desc->sec_size - off)
        return NOR_FLASH_ERR_PARAM;
    return dev->backend->security(dev, 1u, idx, off, (void *)buf, len);
}

int nor_flash_security_erase(nor_flash_t *dev, uint8_t idx)
{
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (!(dev->caps & NOR_FLASH_CAP_SECURITY) || dev->backend->security == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    if (idx >= dev->desc->sec_count)
        return NOR_FLASH_ERR_PARAM;
    return dev->backend->security(dev, 2u, idx, 0u, NULL, 0u);
}

int nor_flash_ioctl(nor_flash_t *dev, uint32_t cmd, void *arg)
{
    if (!nf_is_valid(dev))
        return NOR_FLASH_ERR_STATE;
    if (dev->backend->ioctl == NULL)
        return NOR_FLASH_ERR_UNSUPPORTED;
    return dev->backend->ioctl(dev, cmd, arg);
}
