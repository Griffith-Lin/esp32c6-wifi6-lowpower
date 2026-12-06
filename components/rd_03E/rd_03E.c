/*
 * Rd-03E 驱动层实现
 *
 * 职责：
 *   - 初始化 UART（256000 / 8-N-1，TX=IO18）
 *   - 从字节流中解析固定长度帧：AA + 距离(2B,小端,cm) + 手势(1B) + 55
 *   - 手势字节取值：0x00 无手势 / 0x01 有手势（见 rd_03E.h 的 rd_03e_gesture_t）
 *   - 只陈述硬件事实，不做业务判断
 *
 * 说明：
 *   - 帧为固定 5 字节，解析采用「逐字节状态机 + 帧头/帧尾校验」，
 *     对数据字节中偶发的 0xAA / 0x55 具有抗干扰性。
 */

#include "rd_03E.h"

#include "driver/uart.h"
#include "esp_log.h"

static const char *TAG = "rd_03e";

/* 串口硬件配置 */
#define RD_03E_UART_PORT        UART_NUM_1        /* 使用 UART1，避开调试串口 UART0 */
#define RD_03E_UART_RX_PIN      18                /* 芯片 RX 接 IO18（雷达 TX 上报数据），TX 不接 */
#define RD_03E_UART_BAUDRATE    256000

/* 帧格式常量 */
#define RD_03E_FRAME_HEAD       0xAA
#define RD_03E_FRAME_TAIL       0x55
#define RD_03E_FRAME_LEN        5                 /* 帧头 + 距离2 + 手势1 + 帧尾 */

/* 解析状态机状态 */
typedef enum {
    PARSE_WAIT_HEAD = 0,   /* 等待帧头 AA */
    PARSE_DIST_L,          /* 距离低字节 */
    PARSE_DIST_H,          /* 距离高字节 */
    PARSE_GESTURE,         /* 手势字节 */
    PARSE_TAIL,            /* 帧尾 55 */
} parse_state_t;

/* 最近解析出的一帧 */
static rd_03e_target_t s_target;

/*
 * 初始化 Rd-03E 串口
 *
 * 分三步完成，缺一不可：
 *   1) 组装串口参数（256000 / 8-N-1，关流控）
 *   2) 安装驱动（分配接收缓冲）
 *   3) 绑定引脚（只接 RX = IO18，即芯片接收雷达上报的数据）
 *
 * 注：本函数应在进入 deep sleep 之前、系统上电初始化阶段调用一次即可。
 */
void rd_03e_init(void)
{
    /*
     * 串口参数结构体 uart_config_t，逐字段说明：
     *   baud_rate  : 波特率 256000 —— Rd-03E 出厂默认波特率
     *   data_bits  : 数据位 8 位（UART_DATA_8_BITS）
     *   parity     : 无校验（UART_PARITY_DISABLE）
     *   stop_bits  : 1 个停止位（UART_STOP_BITS_1）
     *   flow_ctrl  : 关闭硬件流控（UART_HW_FLOWCTRL_DISABLE，RTS/CTS 不接）
     *   source_clk : 时钟源用默认（UART_SCLK_DEFAULT）
     */
    uart_config_t cfg = {
        .baud_rate  = RD_03E_UART_BAUDRATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    /*
     * 安装 UART 驱动，参数含义（按顺序）：
     *   port            = RD_03E_UART_PORT（UART1）
     *   rx_buffer_size  = 256：接收缓冲区大小（字节）。雷达持续发帧，缓冲太小会丢数据
     *   tx_buffer_size  = 0  ：本模块只读不写，不分配发送缓冲
     *   queue_size      = 0  ：不使用 UART 事件队列（不依赖中断回调）
     *   queue           = NULL：同上
     *   intr_alloc_flags= 0  ：使用默认中断分配
     */
    ESP_ERROR_CHECK(uart_driver_install(RD_03E_UART_PORT, 256, 0, 0, NULL, 0));

    /* 把上面的参数结构体应用到 UART 硬件 */
    ESP_ERROR_CHECK(uart_param_config(RD_03E_UART_PORT, &cfg));

    /*
     * 绑定引脚，参数含义（按顺序）：tx, rx, rts, cts
     *   tx        = UART_PIN_NO_CHANGE：本模块只读不写，芯片 TX 不接
     *   rx        = RD_03E_UART_RX_PIN（IO18）：雷达 TX 接芯片 RX，芯片负责「接收」上报数据
     *   rts/cts   = UART_PIN_NO_CHANGE：无流控，不接
     */
    ESP_ERROR_CHECK(uart_set_pin(RD_03E_UART_PORT, UART_PIN_NO_CHANGE, RD_03E_UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    /* 初始化完成日志 */
    ESP_LOGI(TAG, "Rd-03E UART init done (baud=%d, RX=IO%d)",
             RD_03E_UART_BAUDRATE, RD_03E_UART_RX_PIN);
}

/*
 * 尝试解析一帧雷达数据
 *
 * 设计要点：
 *   1) 「非阻塞 + 有状态」：本函数每次调用只把 UART 接收缓冲里的字节「喂」给状态机，
 *      不等待、不阻塞。因此上层必须周期性调用（如放进轮询循环或任务里），
 *      否则数据会堆积在缓冲里得不到解析。
 *   2) 状态机的进度由三个 static 变量跨调用保留：
 *        - state   : 当前解析到哪一步
 *        - dist    : 已积累的距离值（低字节 + 高字节）
 *        - gesture : 已收到的手势字节
 *      用 static 是为了「每次调用接着上一次的进度继续」，而不是从头开始。
 *   3) 帧格式固定 5 字节：AA | 距离低 | 距离高 | 手势 | 55
 *      解析采用「帧头/帧尾校验」，即使距离或手势字节里偶发出现 0xAA/0x55，
 *      也会因为位置不对而被状态机自然跳过，具有抗干扰性。
 *
 * 返回值：
 *   - 1：本次调用解析出完整一帧，结果已写入 *out（out 为 NULL 时也照常解析，只是不返回结果）
 *   - 0：本次没有完整帧可解析（数据不足或还在帧中间）
 */
int rd_03e_get_target(rd_03e_target_t *out)
{
    uint8_t byte;
    static parse_state_t state = PARSE_WAIT_HEAD;  /* 状态机当前位置，初始：等帧头 */
    static uint16_t dist = 0;                      /* 本帧累积的距离值 */
    static uint8_t  gesture = 0;                   /* 本帧累积的手势字节 */

    /*
     * 循环读取接收缓冲里的所有字节，逐字节喂给状态机。
     * uart_read_bytes(..., len=1, tick=0) 是「非阻塞读一个字节」：
     *   - 返回 1 表示读到一个字节，继续处理；
     *   - 返回 <1 表示缓冲已空，跳出循环。
     */
    while (uart_read_bytes(RD_03E_UART_PORT, &byte, 1, 0) == 1) {
        switch (state) {

        /* 状态 0：等待帧头 AA。不是 AA 就丢弃（可能是噪声或帧间无关字节） */
        case PARSE_WAIT_HEAD:
            if (byte == RD_03E_FRAME_HEAD) {
                state = PARSE_DIST_L;   /* 帧头命中，进入「读距离低字节」 */
            }
            break;

        /* 状态 1：读距离低字节（小端，低字节在前） */
        case PARSE_DIST_L:
            dist = byte;                /* 先存入低 8 位 */
            state = PARSE_DIST_H;       /* 进入「读距离高字节」 */
            break;

        /* 状态 2：读距离高字节，拼成 16 位距离值（小端：高字节左移 8 位） */
        case PARSE_DIST_H:
            dist |= ((uint16_t)byte << 8);
            state = PARSE_GESTURE;      /* 进入「读手势字节」 */
            break;

        /* 状态 3：读手势字节（0x00 无手势 / 0x01 有手势） */
        case PARSE_GESTURE:
            gesture = byte;
            state = PARSE_TAIL;         /* 进入「读帧尾」 */
            break;

        /* 状态 4：读帧尾 55，校验整帧 */
        case PARSE_TAIL:
            if (byte == RD_03E_FRAME_TAIL) {
                /* 帧尾命中 → 完整一帧解析成功，把结果写入输出结构体 */
                s_target.distance_cm = dist;
                s_target.gesture     = gesture;
                if (out != NULL) {
                    *out = s_target;
                }
                state = PARSE_WAIT_HEAD;   /* 复位状态机，准备解析下一帧 */
                return 1;                  /* 返回「有结果」 */
            }
            /*
             * 帧尾校验失败：说明这 5 个字节不是有效帧（可能是中途串入噪声），
             * 丢弃当前积累的数据，从头开始找下一帧的帧头 AA。
             */
            state = PARSE_WAIT_HEAD;
            break;
        }
    }

    return 0;   /* 本次调用没有完整帧可解析 */
}
