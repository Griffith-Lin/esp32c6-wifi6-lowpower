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
 *
 * 接收通路（中断驱动 + 环形缓冲区 + 帧解析状态机）：
 *
 *   UART1 硬件 FIFO
 *      │ RX 中断（UART 驱动 ISR，把字节搬进驱动内部缓冲并投递 UART_DATA 事件）
 *      ▼
 *   UART 事件队列 ──► rd03e_rx_task（高优先级搬运任务）
 *      │ ring_push()
 *      ▼
 *   本模块环形缓冲区（512 字节，单生产者/单消费者）
 *      │ ring_pop()（逐字节喂给状态机）
 *      ▼
 *   帧解析状态机（AA → 距离低 → 距离高 → 手势 → 55 校验）
 *      │
 *      ▼
 *   rd_03e_get_target()（应用层非阻塞调用，返回一帧硬件事实）
 *
 *   这套结构能兼容：
 *     · 粘包：一次读出多帧，状态机连续解析，直到缓冲区读空；
 *     · 断帧：一帧分几次到达时状态机暂停在半帧，下次接着解析；
 *     · 校验异常：帧尾不是 0x55 时丢弃本帧并重新对齐帧头；半帧超时
 *       （断帧长时间不续）也会复位状态机，避免状态机被一帧坏数据卡死；
 *     · 溢出：环形缓冲区满时丢弃新字节并计数，不会覆盖未读数据。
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
 * 接收统计（现场排查用：判断是线路噪声、帧尾校验错，还是缓冲区溢出）
 */
typedef struct {
    uint32_t rx_bytes;      /* 进入环形缓冲区的字节数 */
    uint32_t frames_ok;     /* 成功解析的完整帧数 */
    uint32_t noise_bytes;   /* 等待帧头期间丢弃的非 0xAA 字节数 */
    uint32_t tail_err;      /* 帧尾校验失败次数（帧尾不是 0x55） */
    uint32_t timeout_err;   /* 断帧超时次数（半帧超过 20ms 没有新字节） */
    uint32_t overflow;      /* 环形缓冲区满丢弃的字节数 */
    uint32_t dropped_events;/* UART 驱动缓冲/FIFO 溢出事件次数 */
} rd_03e_stats_t;

/*
 * 初始化 Rd-03E 接收通路：
 *   - 串口：UART1，波特率 256000，8-N-1
 *   - RX = IO18（接收雷达上报的数据），TX 不接（只读不写）
 *   - 安装 UART 驱动（中断驱动 + 事件队列）、创建接收搬运任务
 */
void rd_03e_init(void);

/*
 * 尝试解析一帧（非阻塞）：
 *   有新的一帧数据被解析出来时，填充 out 并返回 1；
 *   否则返回 0（out 内容无效）。
 */
int rd_03e_get_target(rd_03e_target_t *out);

/*
 * 读取接收统计快照（零初始化传 NULL 安全）
 */
void rd_03e_get_stats(rd_03e_stats_t *out);

#endif /* RD_03E_H */
