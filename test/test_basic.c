/**
 * @file test_basic.c
 * @brief 冒烟测试：探测 / 读 / 写（跨页）/ 擦除规划 / 保护拒绝 / 特性
 *
 * 编译：gcc -std=c99 -Iinclude -Isrc src/nor_flash.c src/parts/w25q.c \
 *          test/mock_bus.c test/test_basic.c -o test_basic
 */
#include <stdio.h>
#include <string.h>

#include "nor_flash.h"
#include "./mock_bus.h"

static int fails = 0, checks = 0;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { fails++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static int open_with(uint8_t id0, uint8_t id1, uint8_t id2, uint32_t size,
                     mock_cfg_t *cfg, mock_flash_t **pm, nor_flash_t **pdev)
{
    nor_flash_bus_t bus;
    nor_flash_cfg_t c;
    int rc;

    memset(cfg, 0, sizeof(*cfg));
    cfg->jedec[0] = id0; cfg->jedec[1] = id1; cfg->jedec[2] = id2;
    cfg->size = size;
    cfg->page_size = 256;
    cfg->sr_count = 3;
    cfg->has_qe = 1;
    cfg->busy_ms = 1;

    *pm = mock_create(cfg);
    if (*pm == NULL) return -1;
    mock_bus(*pm, &bus, NULL);
    nor_flash_cfg_default(&c);
    rc = nor_flash_open(pdev, &bus, &c);
    /* 注意：bus 是栈上局部变量，nor_flash_open 会拷贝一份，所以此处安全 */
    return rc;
}

static void test_probe_and_info(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    nor_flash_info_t info;

    printf("[1] 探测 + 信息\n");
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(dev != NULL);
    if (dev == NULL) { mock_destroy(m); return; }

    CHECK(nor_flash_get_info(dev, &info) == NOR_FLASH_OK);
    CHECK(strcmp(info.name, "W25Q64JV") == 0);
    CHECK(info.size == (8u << 20));
    CHECK(info.page_size == 256);
    CHECK(info.erase_sizes[0] == 4096u && info.erase_sizes[1] == 32768u &&
          info.erase_sizes[2] == 65536u && info.erase_sizes[3] == 0u);
    CHECK(info.sr_count == 3);
    CHECK(info.addr_bytes == 3);
    CHECK(info.io_mode == NOR_FLASH_IO_SINGLE);
    CHECK(info.sec_count == 3 && info.sec_size == 256);
    CHECK(info.uid_bits == 64);
    CHECK(mock_rejected(m) == 0u);

    nor_flash_close(dev);
    mock_destroy(m);
}

static void test_read_write_erase(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    uint8_t buf[300], pat[300], rd[300];
    int i;

    printf("[2] 读 / 写（跨页）/ 擦\n");
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    if (dev == NULL) { mock_destroy(m); return; }

    for (i = 0; i < (int)sizeof(pat); i++) pat[i] = (uint8_t)(i * 7 + 1);
    memset(buf, 0, sizeof(buf));

    /* 起始地址故意压在页中间，覆盖 3 页 */
    rc = nor_flash_write(dev, 0x0F0u, pat, 300u);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(mock_pp_count(m) == 3u);          /* 0xF0..0x100, 0x100..0x200, 0x200..0x3BC */
    CHECK(mock_last_pp_len(m) <= 256u);
    CHECK(mock_rejected(m) == 0u);

    rc = nor_flash_read(dev, 0x0F0u, rd, 300u);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(memcmp(rd, pat, 300u) == 0);

    /* 擦除对齐检查 */
    CHECK(nor_flash_erase(dev, 0x1000u + 1u, 4096u) == NOR_FLASH_ERR_ALIGN);
    CHECK(nor_flash_erase(dev, 0x1000u, 100u) == NOR_FLASH_ERR_ALIGN);

    /* 64KB 对齐区间应一次性用 64K 块擦 */
    rc = nor_flash_erase(dev, 0x10000u, 0x10000u);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(mock_last_erase_unit(m) == 65536u);

    /* 跨 64K 块边界但非对齐的区间：应拆成 4K/32K/64K 混合 */
    rc = nor_flash_erase(dev, 0x10000u + 0xF000u, 0x2000u);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(mock_last_erase_unit(m) == 4096u);

    /* 全片擦除 */
    rc = nor_flash_erase_chip(dev);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(nor_flash_read(dev, 0u, rd, 16u) == NOR_FLASH_OK);
    for (i = 0; i < 16; i++) CHECK(rd[i] == 0xFFu);

    nor_flash_close(dev);
    mock_destroy(m);
}

static void test_protected(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    uint8_t pat[8] = { 1,2,3,4,5,6,7,8 };

    printf("[3] 写保护拒绝 -> ERR_PROTECTED\n");
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    if (dev == NULL) { mock_destroy(m); return; }

    mock_set_protected(m, 0x2000u, 0x1000u);
    rc = nor_flash_write(dev, 0x2000u, pat, 8u);
    CHECK(rc == NOR_FLASH_ERR_PROTECTED);
    CHECK(mock_rejected(m) >= 1u);

    mock_clear_protected(m);
    rc = nor_flash_write(dev, 0x2000u, pat, 8u);
    CHECK(rc == NOR_FLASH_OK);

    nor_flash_close(dev);
    mock_destroy(m);
}

static void test_features(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    uint32_t qe = 0;

    printf("[4] 特性：QE 读-改-写\n");
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    if (dev == NULL) { mock_destroy(m); return; }

    CHECK(nor_flash_get_feature(dev, NOR_FLASH_FEAT_QE, &qe) == NOR_FLASH_OK);
    CHECK(qe == 0u);

    /* 先写 SR1 的 BP 位，确认 QE 改写不会把它冲掉 */
    CHECK(nor_flash_reg_write(dev, NOR_FLASH_REG_SR1, 0x0Cu) == NOR_FLASH_OK);
    CHECK(nor_flash_set_feature(dev, NOR_FLASH_FEAT_QE, 1u) == NOR_FLASH_OK);
    CHECK(nor_flash_get_feature(dev, NOR_FLASH_FEAT_QE, &qe) == NOR_FLASH_OK);
    CHECK(qe == 1u);
    /* SR1 的 BP 位应保持（0x0C） */
    CHECK((mock_sr(m, 0) & 0x1Cu) == (0x0Cu & 0x1Cu));
    CHECK((mock_sr(m, 1) & 0x02u) == 0x02u);   /* QE = SR2 bit1 */

    nor_flash_close(dev);
    mock_destroy(m);
}

static void test_not_found_and_pool(void)
{
    mock_flash_t *m1, *m2, *m3; nor_flash_t *d1, *d2, *d3; mock_cfg_t cfg;
    int rc;

    printf("[5] 未识别 / 实例池上限\n");
    rc = open_with(0x12, 0x34, 0x56, 8u << 20, &cfg, &m1, &d1);
    CHECK(rc == NOR_FLASH_ERR_NOT_FOUND);
    CHECK(d1 == NULL);
    mock_destroy(m1);

    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m1, &d1);
    CHECK(rc == NOR_FLASH_OK);
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m2, &d2);
    CHECK(rc == (NOR_FLASH_MAX_DEVICES >= 2 ? NOR_FLASH_OK : NOR_FLASH_ERR_NOMEM));
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m3, &d3);
    CHECK(rc == NOR_FLASH_ERR_NOMEM);
    if (d1) nor_flash_close(d1);
    if (d2) nor_flash_close(d2);
    mock_destroy(m1); mock_destroy(m2); mock_destroy(m3);
}

static void test_4b(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    nor_flash_info_t info;
    uint8_t pat[16], rd[16];
    int i;

    printf("[6] 4 字节地址（W25Q256JV）\n");
    rc = open_with(0xEF, 0x40, 0x19, 32u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    if (dev == NULL) { mock_destroy(m); return; }

    CHECK(nor_flash_get_info(dev, &info) == NOR_FLASH_OK);
    CHECK(info.addr_bytes == 4u);
    /* 4B 模式没有 32K 指令码 -> 粒度表只剩 4K/64K */
    CHECK(info.erase_sizes[0] == 4096u && info.erase_sizes[1] == 65536u &&
          info.erase_sizes[2] == 0u);

    for (i = 0; i < 16; i++) pat[i] = (uint8_t)(i + 0xA0);
    rc = nor_flash_write(dev, 0x1F00000u, pat, 16u);   /* >16MB 的地址 */
    CHECK(rc == NOR_FLASH_OK);
    CHECK(nor_flash_read(dev, 0x1F00000u, rd, 16u) == NOR_FLASH_OK);
    CHECK(memcmp(rd, pat, 16u) == 0);

    nor_flash_close(dev);
    mock_destroy(m);
}

static void test_timeout_recover(void)
{
    mock_flash_t *m; nor_flash_t *dev; mock_cfg_t cfg; int rc;
    uint8_t rd[16], pat[4] = { 0xAA, 0x55, 0x11, 0x22 };

    printf("[7] 超时 -> NEED_RECOVER -> 自动复位恢复\n");
    rc = open_with(0xEF, 0x40, 0x17, 8u << 20, &cfg, &m, &dev);
    CHECK(rc == NOR_FLASH_OK);
    if (dev == NULL) { mock_destroy(m); return; }

    /* 人为把器件挂成"永远 BUSY"：wait_ready 必须超时 */
    mock_set_busy_ms(m, 0xFFFFFFFFu);
    rc = nor_flash_wait_ready(dev, 5u);
    CHECK(rc == NOR_FLASH_ERR_TIMEOUT);

    /* 正常路径：下一次访问应自动 reset 恢复（mock 的 66h/99h 会清 BUSY） */
    rc = nor_flash_write(dev, 0x4000u, pat, 4u);
    CHECK(rc == NOR_FLASH_OK);
    CHECK(nor_flash_read(dev, 0x4000u, rd, 4u) == NOR_FLASH_OK);
    CHECK(memcmp(rd, pat, 4u) == 0);

    /* 未恢复前直接读也应自动复位 */
    mock_set_busy_ms(m, 0xFFFFFFFFu);
    CHECK(nor_flash_wait_ready(dev, 2u) == NOR_FLASH_ERR_TIMEOUT);
    CHECK(nor_flash_read(dev, 0x4000u, rd, 4u) == NOR_FLASH_OK);
    CHECK(memcmp(rd, pat, 4u) == 0);

    nor_flash_close(dev);
    mock_destroy(m);
}

int main(void)
{
    test_probe_and_info();
    test_read_write_erase();
    test_protected();
    test_features();
    test_not_found_and_pool();
    test_4b();
    test_timeout_recover();
    printf("\n%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
