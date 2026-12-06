#ifndef RD_03E_H
#define RD_03E_H

#include <stdint.h>

/*
 * Rd-03E 驱动层接口
 *
 * 分层约定（与本项目 ld_1040 一致）：
 *   - 头文件只暴露「接口声明」，不暴露实现依赖（如 driver/uart.h）
 *   - 驱动层只陈述「硬件事实」（一帧里解析出的距离、手势），不做业务判断
 *
 * 一帧数据格式（共 5 字节）：
 *   AA + 距离低字节 + 距离高字节（小端，单位 cm） + 手势信息 + 55
 */

/* 一帧解析出的目标信息 */
typedef struct {
    uint16_t distance_cm;   /* 距离，单位 cm（小端：低字节在前） */
    uint8_t  gesture;       /* 手势信息原始字节，含义见下方枚举 */
} rd_03e_target_t;

/*
 * 手势字节取值（Rd-03E 协议：仅两个有效值）
 * 驱动层只陈述「硬件协议事实」，不对手势做业务判断，仅原样透出该字节。
 */
typedef enum {
    RD_03E_GESTURE_NONE     = 0x00,   /* 无手势 */
    RD_03E_GESTURE_DETECTED = 0x01,   /* 有手势 */
} rd_03e_gesture_t;

/*
 * 初始化 Rd-03E 串口：
 *   - 波特率 256000，8-N-1
 *   - RX = IO18（接收雷达上报的数据），TX 不接（只读不写）
 */
void rd_03e_init(void);

/*
 * 尝试解析一帧：
 *   有新的一帧数据被解析出来时，填充 out 并返回 1；
 *   否则返回 0（out 内容无效）。
 */
int rd_03e_get_target(rd_03e_target_t *out);

#endif /* RD_03E_H */
