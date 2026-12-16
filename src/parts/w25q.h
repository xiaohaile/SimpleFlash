/**
 * @file w25q.h
 * @brief Winbond W25Q 系列后端的型号扩展接口（唯一允许出现厂商指令码的头文件）。
 *
 * 使用方式：应用层在 include/nor_flash.h 之后按需包含本头文件，通过
 * nor_flash_ioctl() 调用 W25Q 特有功能。不包含本头文件不影响通用 API。
 */
#ifndef W25Q_H
#define W25Q_H

#include "nor_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* W25Q 系列 ioctl 命令（cmd 取值约定：0x5700 段）                       */
/* ------------------------------------------------------------------ */
#define W25Q_IOCTL_BLOCK_READ_LOCK   0x5701u   /**< arg: uint32_t addr -> 返回 0=锁定 1=未锁 */
#define W25Q_IOCTL_BLOCK_LOCK        0x5702u   /**< arg: uint32_t addr（需 WPS=1） */
#define W25Q_IOCTL_BLOCK_UNLOCK      0x5703u   /**< arg: uint32_t addr（需 WPS=1） */
#define W25Q_IOCTL_BLOCK_LOCK_GLOBAL 0x5704u   /**< arg: NULL，全部锁定 */
#define W25Q_IOCTL_BLOCK_UNLOCK_GLOBAL 0x5705u /**< arg: NULL，全部解锁 */
#define W25Q_IOCTL_SET_WPS           0x5706u   /**< arg: uint32_t 0/1，切换块锁选择位 */
#define W25Q_IOCTL_GET_SR3_WPS       0x5707u   /**< arg: uint32_t* 返回 WPS 当前值 */

/* ------------------------------------------------------------------ */
/* 型号级能力查询（返回 NOR_FLASH_CAP_* 之外的 W25Q 专有位）              */
/* ------------------------------------------------------------------ */
#define W25Q_CAP_BLOCK_LOCK_INDIV   (1u << 0)  /**< 支持 36h/39h/3Dh 独立块锁 */
#define W25Q_CAP_ADP_ADS            (1u << 1)  /**< SR3 有 ADP/ADS 位 */
#define W25Q_CAP_SRP1_IN_SR2        (1u << 2)  /**< SRP1 在 SR2.S8（80DV） */

#ifdef __cplusplus
}
#endif

#endif /* W25Q_H */
