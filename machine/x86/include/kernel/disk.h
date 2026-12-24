#ifndef AEVUM_KERNEL_DISK_H
#define AEVUM_KERNEL_DISK_H

#include "kernel/types.h"

/*
 * 只读的盘识别：不写盘、不挂载、不引导。
 * 目的只有一个——让页面能说清"这块盘是什么、能不能引导"。
 */

#define DISK_MAX       4
#define DISK_MAX_PARTS 8

enum {
    DISK_KIND_UNKNOWN = 0,
    DISK_KIND_ESP     = 1,
    DISK_KIND_LINUX   = 2,
    DISK_KIND_LVM     = 3,
    DISK_KIND_RAID    = 4,
    DISK_KIND_OTHER   = 5,
    DISK_KIND_SWAP    = 6
};

/* table 字段取值 */
enum {
    DISK_TABLE_NONE = 0,
    DISK_TABLE_MBR  = 1,
    DISK_TABLE_GPT  = 2
};

/* src 字段取值：盘是从哪条总线认出来的。
 * 两种来源共用同一套分区解析，读取走 disk_read() 分派。 */
enum {
    DISK_SRC_ATA    = 0,
    DISK_SRC_VIRTIO = 1
};

struct disk_part {
    u32 lba;
    u32 sectors;
    u8  type;        /* MBR 类型字节；GPT 时为 0 */
    u8  active;      /* MBR 活动位 */
    u8  kind;        /* DISK_KIND_* */
    char fs[12];     /* 文件系统签名，认不出为 "?" */
};

struct disk_info {
    int  present;
    int  src;        /* DISK_SRC_* */
    int  channel;    /* ATA：0=primary 1=secondary；virtio：无意义 */
    int  slave;      /* ATA：0=master 1=slave；virtio：无意义 */
    char model[41];
    u32  sectors;    /* 盘容量扇区数；支持 LBA48 时取低 32 位 */
    int  lba48;      /* 盘报告支持 LBA48（virtio 恒为 1） */
    int  table;      /* DISK_TABLE_* */
    int  parts;
    int  has_esp;
    int  has_iso;
    struct disk_part part[DISK_MAX_PARTS];
};

/* 扫一遍 ATA 总线（primary master/slave、secondary master），返回找到的盘数。 */
int disk_probe_all(void);

/* 取第 i 块盘的识别结果；i 越界返回 0。 */
const struct disk_info *disk_get(int i);

/* 交棒：把第 i 块盘的引导扇区交给 BIOS 读入并跳转执行。
 * 成功不返回（盘上系统接管 CPU/屏幕）；只有失败才返回负数。 */
int disk_boot(int i);

#endif
