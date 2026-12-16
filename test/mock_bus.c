/**
 * @file mock_bus.c
 * @brief 内存模拟的 SPI NOR 器件，模型 = "整帧（一次 CS 内）离线解码"。
 *
 * 关键点：驱动的调用序列恒为
 *      cs(1) → xfer(tx=头) → [xfer(tx=数据) 或 xfer(rx=数据)] → cs(0)
 * 所以 mock 不能在 xfer(rx) 时才知道数据长度。做法：
 *   - 头（指令/地址/哑元）里的指令决定了"读还是写"；
 *   - 读：首次 xfer(rx,len) 时解析帧并把 len 字节填进 rx；
 *   - 写：cs(0) 时解析帧。
 * 两种路径共用一次 mock_decode()。
 */
#include <stdlib.h>
#include <string.h>

#include "mock_bus.h"
#include "../include/nor_flash.h"

#define CMD_WREN      0x06u
#define CMD_WRDI      0x04u
#define CMD_RDSR1     0x05u
#define CMD_RDSR2     0x35u
#define CMD_RDSR3     0x15u
#define CMD_WRSR1     0x01u
#define CMD_WRSR2     0x31u
#define CMD_PP        0x02u
#define CMD_SE        0x20u
#define CMD_BE32      0x52u
#define CMD_BE64      0xD8u
#define CMD_CE        0xC7u
#define CMD_RST_EN    0x66u
#define CMD_RST       0x99u
#define CMD_JEDEC     0x9Fu
#define CMD_READ      0x03u
#define CMD_FAST      0x0Bu
#define CMD_DIO       0xBBu
#define CMD_QIO       0xEBu
#define CMD_4B_READ   0x13u
#define CMD_4B_FAST   0x0Cu
#define CMD_4B_DIO    0xBCu
#define CMD_4B_QIO    0xECu
#define CMD_4B_PP     0x12u
#define CMD_4B_SE     0x21u
#define CMD_4B_BE32   0x5Cu
#define CMD_4B_BE64   0xDCu

struct mock_flash {
    mock_cfg_t cfg;
    uint8_t   *mem;
    uint8_t    sr[3];
    uint8_t    wel;
    uint32_t   busy_ms;
    uint32_t   rejected;
    uint32_t   pp_count;
    uint32_t   erase_count;
    uint32_t   last_pp_len;
    uint32_t   last_erase_unit;
    uint32_t   prot_addr, prot_len;
    int        in_cs;
    uint8_t    buf[4096];
    uint32_t   buflen;
};

static uint32_t be(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0, i;
    for (i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}

/* 是"读数据"类指令吗？返回 1..4 = 地址字节数，-1 = 不是数据读 */
static int is_read_cmd(uint8_t op, uint32_t *hdr, uint32_t *dummy)
{
    switch (op) {
    case CMD_READ: case CMD_DIO:
        *hdr = 4u; *dummy = 0u; return 3;
    case CMD_FAST: case CMD_QIO:
        *hdr = 5u; *dummy = 1u; return 3;
    case CMD_4B_READ: case CMD_4B_DIO:
        *hdr = 5u; *dummy = 0u; return 4;
    case CMD_4B_FAST: case CMD_4B_QIO:
        *hdr = 6u; *dummy = 1u; return 4;
    default:
        return -1;
    }
}

/* 解码当前帧。rx_len 非 0 表示这是读帧，需要回填 rx_len 字节数据。 */
static void mock_decode(mock_flash_t *m, uint8_t *rx, uint32_t rx_len)
{
    uint8_t  op;
    uint32_t a3, addr, hdr, dlen, i;

    if (m->buflen == 0u)
        return;
    op = m->buf[0];

    switch (op) {
    case CMD_WREN: m->wel = 1u; return;
    case CMD_WRDI: m->wel = 0u; return;
    case CMD_RDSR1: case CMD_RDSR2: case CMD_RDSR3: {
        int idx = (op == CMD_RDSR1) ? 0 : (op == CMD_RDSR2 ? 1 : 2);
        uint8_t v;
        if (idx >= m->cfg.sr_count) { m->rejected++; return; }
        v = m->sr[idx];
        if (op == CMD_RDSR1)
            v = (uint8_t)((m->sr[0] & ~0x03u) | (m->busy_ms ? 1u : 0u) |
                          (m->wel ? 2u : 0u));
        for (i = 0; i < rx_len; i++) rx[i] = v;
        return;
    }
    case CMD_WRSR1: case CMD_WRSR2: {
        int idx = (op == CMD_WRSR1) ? 0 : 1;
        if (idx >= m->cfg.sr_count || m->buflen < 2u) { m->rejected++; return; }
        if (!m->wel) { m->rejected++; return; }
        m->sr[idx] = m->buf[1];
        if (idx == 0)
            m->sr[0] = (uint8_t)((m->sr[0] & ~0x03u) | (m->buf[1] & 0x03u));
        m->wel = 0u;
        m->busy_ms = 1u;
        return;
    }
    case CMD_JEDEC:
        if (rx_len >= 3u) {
            rx[0] = m->cfg.jedec[0];
            rx[1] = m->cfg.jedec[1];
            rx[2] = m->cfg.jedec[2];
        }
        return;
    case CMD_READ: case CMD_FAST: case CMD_DIO: case CMD_QIO:
    case CMD_4B_READ: case CMD_4B_FAST: case CMD_4B_DIO: case CMD_4B_QIO: {
        uint32_t dummy;
        a3 = (uint32_t)is_read_cmd(op, &hdr, &dummy);
        if (m->buflen < 1u + a3) { m->rejected++; return; }
        addr = be(m->buf + 1, a3);
        for (i = 0; i < rx_len; i++)
            rx[i] = (addr + i < m->cfg.size) ? m->mem[addr + i] : 0xFFu;
        return;
    }
    case CMD_PP: case CMD_4B_PP: {
        a3 = (op == CMD_4B_PP) ? 4u : 3u;
        if (m->busy_ms || !m->wel || m->buflen < 1u + a3 + 1u) {
            m->rejected++;
            return;
        }
        addr = be(m->buf + 1, a3);
        hdr = 1u + a3;
        dlen = m->buflen - hdr;
        m->pp_count++;
        m->last_pp_len = dlen;
        if (m->prot_len != 0u && addr >= m->prot_addr &&
            addr < m->prot_addr + m->prot_len) {
            m->rejected++;
            return;
        }
        for (i = 0; i < dlen; i++) {
            uint32_t a = addr + i;
            if (a < m->cfg.size)
                m->mem[a] &= m->buf[hdr + i];
        }
        m->wel = 0u;
        m->busy_ms = m->cfg.busy_ms ? m->cfg.busy_ms : 1u;
        return;
    }
    case CMD_SE: case CMD_BE32: case CMD_BE64:
    case CMD_4B_SE: case CMD_4B_BE32: case CMD_4B_BE64: {
        uint32_t unit;
        a3 = (op == CMD_4B_SE || op == CMD_4B_BE32 || op == CMD_4B_BE64) ? 4u : 3u;
        if (m->busy_ms || !m->wel || m->buflen < 1u + a3) {
            m->rejected++;
            return;
        }
        addr = be(m->buf + 1, a3);
        if (op == CMD_SE || op == CMD_4B_SE) unit = 4096u;
        else if (op == CMD_BE32 || op == CMD_4B_BE32) unit = 32768u;
        else unit = 65536u;
        m->erase_count++;
        m->last_erase_unit = unit;
        if (m->prot_len != 0u && addr >= m->prot_addr &&
            addr < m->prot_addr + m->prot_len) {
            m->rejected++;
            return;
        }
        if (addr < m->cfg.size) {
            uint32_t n = (addr + unit <= m->cfg.size) ? unit : (m->cfg.size - addr);
            memset(m->mem + addr, 0xFF, n);
        }
        m->wel = 0u;
        m->busy_ms = m->cfg.busy_ms ? m->cfg.busy_ms : 1u;
        return;
    }
    case CMD_CE:
        if (!m->wel) { m->rejected++; return; }
        memset(m->mem, 0xFF, m->cfg.size);
        m->wel = 0u;
        m->erase_count++;
        m->last_erase_unit = m->cfg.size;
        m->busy_ms = m->cfg.busy_ms ? m->cfg.busy_ms : 1u;
        return;
    case CMD_RST_EN:
    case CMD_RST:
        m->wel = 0u;
        m->busy_ms = 0u;
        return;
    case 0x75u: case 0x7Au: case 0xB9u: case 0xABu:
    case 0x4Bu: case 0x5Au: case 0xB7u: case 0xE9u:
        return;                       /* 简化：接受不做事 */
    default:
        m->rejected++;
        return;
    }
}

static int mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
    mock_flash_t *m = (mock_flash_t *)ctx;
    uint32_t i;

    if (tx != NULL) {
        for (i = 0; i < len; i++) {
            if (m->buflen < sizeof(m->buf))
                m->buf[m->buflen++] = tx[i];
        }
        return 0;
    }
    if (rx != NULL) {
        mock_decode(m, rx, len);      /* 读帧：在此刻解析并填数据 */
        m->buflen = 0;                /* 该帧已消费 */
    }
    return 0;
}

static void mock_cs(void *ctx, int active)
{
    mock_flash_t *m = (mock_flash_t *)ctx;
    if (active) {
        m->in_cs = 1;
        m->buflen = 0;
    } else if (m->in_cs) {
        m->in_cs = 0;
        if (m->buflen > 0u) {         /* 只发帧：在 CS 释放时解码 */
            mock_decode(m, NULL, 0u);
            m->buflen = 0;
        }
    }
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    mock_flash_t *m = (mock_flash_t *)ctx;
    uint32_t ms = us / 1000u;
    if (ms == 0u && us > 0u)
        ms = 1u;
    if (m->busy_ms > ms) m->busy_ms -= ms;
    else                 m->busy_ms = 0u;
}

/* ------------------------- 对外 API ------------------------- */
mock_flash_t *mock_create(const mock_cfg_t *cfg)
{
    mock_flash_t *m = (mock_flash_t *)calloc(1, sizeof(*m));
    if (m == NULL) return NULL;
    m->cfg = *cfg;
    if (m->cfg.size == 0u) m->cfg.size = 8u << 20;
    if (m->cfg.page_size == 0u) m->cfg.page_size = 256u;
    m->mem = (uint8_t *)malloc(m->cfg.size);
    if (m->mem == NULL) { free(m); return NULL; }
    memset(m->mem, 0xFF, m->cfg.size);
    return m;
}

void mock_destroy(mock_flash_t *m)
{
    if (m == NULL) return;
    free(m->mem);
    free(m);
}

uint8_t  mock_sr(const mock_flash_t *m, int idx) { return m->sr[idx]; }
uint32_t mock_rejected(const mock_flash_t *m) { return m->rejected; }
uint32_t mock_pp_count(const mock_flash_t *m) { return m->pp_count; }
uint32_t mock_erase_count(const mock_flash_t *m) { return m->erase_count; }
uint32_t mock_last_pp_len(const mock_flash_t *m) { return m->last_pp_len; }
uint32_t mock_last_erase_unit(const mock_flash_t *m) { return m->last_erase_unit; }
uint8_t *mock_array(mock_flash_t *m) { return m->mem; }

void mock_set_protected(mock_flash_t *m, uint32_t addr, uint32_t len)
{
    m->prot_addr = addr; m->prot_len = len;
}
void mock_clear_protected(mock_flash_t *m) { m->prot_len = 0u; }
void mock_set_busy_ms(mock_flash_t *m, uint32_t ms) { m->busy_ms = ms; }

void mock_bus(mock_flash_t *m, void *bus_out, void **ctx_out)
{
    nor_flash_bus_t *b = (nor_flash_bus_t *)bus_out;
    memset(b, 0, sizeof(*b));
    b->ctx = m;
    b->xfer = mock_xfer;
    b->cs = mock_cs;
    b->delay_us = mock_delay_us;
    if (ctx_out != NULL) *ctx_out = m;
}
