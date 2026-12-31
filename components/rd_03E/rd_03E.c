/*
 * Rd-03E 驱动层实现
 *
 * 职责：
 *   - 初始化 UART（256000 / 8-N-1，RX=IO18）
 *   - 中断驱动接收：UART 驱动 ISR → 事件队列 → 搬运任务 → 本模块环形缓冲区
 *   - 从环形缓冲区里用帧解析状态机解析固定长度帧：
 *       AA + 距离(2B,小端,cm) + 手势(1B) + 55
 *   - 手势字节取值：0x00 无手势 / 0x01 有手势（见 rd_03E.h 的 rd_03e_gesture_t）
 *   - 只陈述硬件事实，不做业务判断
 *
 * 说明：
 *   - 帧为固定 5 字节，解析采用「逐字节状态机 + 帧头/帧尾校验」，
 *     对数据字节中偶发的 0xAA / 0x55 具有抗干扰性。
 *   - 兼容粘包（一次读完多帧）、断帧（跨多次调用继续解析）、
 *     校验异常（帧尾不是 0x55 丢弃并重新对齐帧头）。
 */

#include "rd_03E.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "rd_03e";

/* 串口硬件配置 */
#define RD_03E_UART_PORT        UART_NUM_1        /* 使用 UART1，避开调试串口 UART0 */
#define RD_03E_UART_RX_PIN      18                /* 芯片 RX 接 IO18（雷达 TX 上报数据），TX 不接 */
#define RD_03E_UART_BAUDRATE    256000

/* 帧格式常量 */
#define RD_03E_FRAME_HEAD       0xAA
#define RD_03E_FRAME_TAIL       0x55
#define RD_03E_FRAME_LEN        5                 /* 帧头 + 距离2 + 手势1 + 帧尾 */

/* 环形缓冲区：大小取 2 的幂，用掩码回绕；512 字节可放 100 帧左右 */
#define RD_03E_RING_SIZE        512
#define RD_03E_RING_MASK        (RD_03E_RING_SIZE - 1)

/* 断帧判定：状态机停在半帧、超过该时间没有新字节 → 判为断帧，复位状态机 */
#define RD_03E_FRAME_TIMEOUT_US (20 * 1000)

/* UART 事件队列深度 / 接收搬运任务参数 */
#define RD_03E_UART_QUEUE_LEN   16
#define RD_03E_RX_TASK_STACK    2048
#define RD_03E_RX_TASK_PRIO     6

/* 解析状态机状态 */
typedef enum {
    PARSE_WAIT_HEAD = 0,   /* 等待帧头 AA */
    PARSE_DIST_L,          /* 距离低字节 */
    PARSE_DIST_H,          /* 距离高字节 */
    PARSE_GESTURE,         /* 手势字节 */
    PARSE_TAIL,            /* 帧尾 55 */
} parse_state_t;

/*
 * 环形缓冲区：单生产者（rx 任务写 head）/ 单消费者（解析函数读 tail）。
 * 两边的下标更新都放在 taskENTER_CRITICAL 里 —— 都是任务上下文，
 * 不存在中断直接改这里的数据（中断只投递事件）。
 */
typedef struct {
    uint8_t  buf[RD_03E_RING_SIZE];
    volatile uint16_t head;      /* 写指针（下一个写入位置） */
    volatile uint16_t tail;      /* 读指针（下一个读取位置） */
    volatile uint32_t overflow;  /* 满时丢弃的字节数 */
} rd03e_ring_t;

static rd03e_ring_t  s_ring;
static QueueHandle_t s_uart_evt_queue = NULL;
static rd_03e_stats_t s_stats;
static rd_03e_target_t s_target;

/* 环形缓冲区与统计量的临界区锁（IDF 5.x 的临界区宏必须带 spinlock 参数） */
static portMUX_TYPE s_ring_mux = portMUX_INITIALIZER_UNLOCKED;

/*
 * 入队：把 rx 任务读到的一串字节塞进环形缓冲区。
 * 满了就丢弃新字节并计数（不覆盖未读数据，解析端不会读到半路被改写的内容）。
 */
static void ring_push(const uint8_t *data, size_t len)
{
    taskENTER_CRITICAL(&s_ring_mux);
    for (size_t i = 0; i < len; i++) {
        uint16_t next = (uint16_t)((s_ring.head + 1u) & RD_03E_RING_MASK);
        if (next == s_ring.tail) {
            s_ring.overflow++;
            continue;
        }
        s_ring.buf[s_ring.head] = data[i];
        s_ring.head = next;
        s_stats.rx_bytes++;
    }
    taskEXIT_CRITICAL(&s_ring_mux);
}

/*
 * 出队：取一个字节，返回 1 表示取到，0 表示缓冲区空。
 */
static int ring_pop(uint8_t *out)
{
    int ok = 0;

    taskENTER_CRITICAL(&s_ring_mux);
    if (s_ring.tail != s_ring.head) {
        *out = s_ring.buf[s_ring.tail];
        s_ring.tail = (uint16_t)((s_ring.tail + 1u) & RD_03E_RING_MASK);
        ok = 1;
    }
    taskEXIT_CRITICAL(&s_ring_mux);

    return ok;
}

/*
 * 接收搬运任务：阻塞等 UART 驱动的事件队列，拿到 UART_DATA 就把数据
 * 从驱动缓冲里读出来放进本模块的环形缓冲区。
 *
 * 说明：
 *   - 真正「中断驱动」的一环是 UART 驱动 ISR（硬件 FIFO 到达阈值 / RX 超时触发），
 *     ISR 把字节搬进驱动内部缓冲并往事件队列投 UART_DATA；本任务只是被事件唤醒
 *     的搬运工，不做忙等轮询。
 *   - UART_FIFO_OVF / UART_BUFFER_FULL 说明驱动这一层已经丢了数据，
 *     清空输入缓冲与事件队列后继续收，避免旧事件把后续事件堵死。
 */
static void rd03e_rx_task(void *arg)
{
    (void)arg;
    uart_event_t evt;
    uint8_t tmp[64];

    for (;;) {
        if (xQueueReceive(s_uart_evt_queue, &evt, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (evt.type == UART_DATA) {
            size_t left = evt.size;
            while (left > 0) {
                size_t want = (left > sizeof(tmp)) ? sizeof(tmp) : left;
                int n = uart_read_bytes(RD_03E_UART_PORT, tmp, want, 0);
                if (n <= 0) {
                    break;
                }
                ring_push(tmp, (size_t)n);
                left -= (size_t)n;
            }
        } else if (evt.type == UART_FIFO_OVF || evt.type == UART_BUFFER_FULL) {
            taskENTER_CRITICAL(&s_ring_mux);
            s_stats.dropped_events++;
            taskEXIT_CRITICAL(&s_ring_mux);
            uart_flush_input(RD_03E_UART_PORT);
            xQueueReset(s_uart_evt_queue);
        }
    }
}

/*
 * 初始化 Rd-03E 接收通路
 *
 * 分四步完成，缺一不可：
 *   1) 安装 UART 驱动并带事件队列（中断驱动的关键）
 *   2) 配置串口参数（256000 / 8-N-1，关流控）
 *   3) 绑定引脚（只接 RX = IO18，即芯片接收雷达上报的数据）
 *   4) 创建接收搬运任务
 *
 * 注：本函数应在系统上电初始化阶段调用一次即可（deep sleep 唤醒 = 复位重启，会重新走到这里）。
 */
void rd_03e_init(void)
{
    memset(&s_ring, 0, sizeof(s_ring));
    memset(&s_stats, 0, sizeof(s_stats));

    /*
     * 安装 UART 驱动，参数含义（按顺序）：
     *   port            = RD_03E_UART_PORT（UART1）
     *   rx_buffer_size  = 256：驱动内部环形缓冲大小（字节）。雷达持续发帧，缓冲太小会丢数据
     *   tx_buffer_size  = 0  ：本模块只读不写，不分配发送缓冲
     *   queue_size      = 16 ：事件队列深度（UART_DATA / UART_FIFO_OVF 等事件）
     *   queue           = &s_uart_evt_queue：驱动事件队列句柄
     *   intr_alloc_flags= 0  ：使用默认中断分配
     */
    ESP_ERROR_CHECK(uart_driver_install(RD_03E_UART_PORT, 256, 0,
                                        RD_03E_UART_QUEUE_LEN, &s_uart_evt_queue, 0));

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
    ESP_ERROR_CHECK(uart_param_config(RD_03E_UART_PORT, &cfg));

    /*
     * 绑定引脚，参数含义（按顺序）：tx, rx, rts, cts
     *   tx        = UART_PIN_NO_CHANGE：本模块只读不写，芯片 TX 不接
     *   rx        = RD_03E_UART_RX_PIN（IO18）：雷达 TX 接芯片 RX，芯片负责「接收」上报数据
     *   rts/cts   = UART_PIN_NO_CHANGE：无流控，不接
     */
    ESP_ERROR_CHECK(uart_set_pin(RD_03E_UART_PORT, UART_PIN_NO_CHANGE, RD_03E_UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    /* 创建接收搬运任务：只搬字节，不做解析（解析由 rd_03e_get_target 在业务侧按需消费） */
    BaseType_t ok = xTaskCreate(rd03e_rx_task, "rd03e_rx",
                                RD_03E_RX_TASK_STACK, NULL, RD_03E_RX_TASK_PRIO, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Rd-03E rx task create failed");
    }

    ESP_LOGI(TAG, "Rd-03E UART init done (baud=%d, RX=IO%d, ring=%dB)",
             RD_03E_UART_BAUDRATE, RD_03E_UART_RX_PIN, RD_03E_RING_SIZE);
}

/*
 * 尝试解析一帧雷达数据
 *
 * 设计要点：
 *   1) 「非阻塞 + 有状态」：本函数每次调用都把环形缓冲区里当前所有字节「喂」给状态机，
 *      不等待、不阻塞。因此上层必须周期性调用（如放进轮询循环或任务里）。
 *   2) 状态机的进度由三个 static 变量跨调用保留：
 *        - state   : 当前解析到哪一步
 *        - dist    : 已积累的距离值（低字节 + 高字节）
 *        - gesture : 已收到的手势字节
 *      用 static 是为了「每次调用接着上一次的进度继续」，而不是从头开始。
 *   3) 帧格式固定 5 字节：AA | 距离低 | 距离高 | 手势 | 55
 *      解析采用「帧头/帧尾校验」，即使距离或手势字节里偶发出现 0xAA/0x55，
 *      也会因为位置不对而被状态机自然跳过，具有抗干扰性。
 *   4) 断帧处理：状态机停在半帧、且超过 RD_03E_FRAME_TIMEOUT_US 没有新字节，
 *      说明这一帧永远不会补齐了（丢字节/线路被干扰），复位状态机重新找帧头；
 *      否则状态机会一直卡在「等下一个字节」的位置上。
 *
 * 返回值：
 *   - 1：本次调用解析出完整一帧，结果已写入 *out（out 为 NULL 时也照常解析，只是不返回结果）
 *   - 0：本次没有完整帧可解析（数据不足或还在帧中间）
 */
int rd_03e_get_target(rd_03e_target_t *out)
{
    static parse_state_t state = PARSE_WAIT_HEAD;  /* 状态机当前位置，初始：等帧头 */
    static uint16_t dist = 0;                      /* 本帧累积的距离值 */
    static uint8_t  gesture = 0;                   /* 本帧累积的手势字节 */
    static int64_t  last_byte_us = 0;              /* 上一个字节到达的时刻（断帧判定用） */
    uint8_t byte;

    /* ── 断帧检测：停在半帧超过超时时间 → 判为断帧，复位状态机 ── */
    if (state != PARSE_WAIT_HEAD) {
        if ((esp_timer_get_time() - last_byte_us) > RD_03E_FRAME_TIMEOUT_US) {
            taskENTER_CRITICAL(&s_ring_mux);
            s_stats.timeout_err++;
            taskEXIT_CRITICAL(&s_ring_mux);
            state = PARSE_WAIT_HEAD;
        }
    }

    /*
     * 把环形缓冲区里的字节逐个喂给状态机。
     * 缓冲区读空即返回 0（没有更多数据了）；解析出完整一帧立即返回 1，
     * 剩下的字节留在缓冲区里，下次调用继续消费（粘包就是这么处理的）。
     */
    while (ring_pop(&byte)) {
        last_byte_us = esp_timer_get_time();

        switch (state) {

        /* 状态 0：等待帧头 AA。不是 AA 就丢弃（可能是噪声或帧间无关字节） */
        case PARSE_WAIT_HEAD:
            if (byte == RD_03E_FRAME_HEAD) {
                state = PARSE_DIST_L;   /* 帧头命中，进入「读距离低字节」 */
            } else {
                taskENTER_CRITICAL(&s_ring_mux);
                s_stats.noise_bytes++;
                taskEXIT_CRITICAL(&s_ring_mux);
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
                taskENTER_CRITICAL(&s_ring_mux);
                s_stats.frames_ok++;
                taskEXIT_CRITICAL(&s_ring_mux);
                if (out != NULL) {
                    *out = s_target;
                }
                state = PARSE_WAIT_HEAD;   /* 复位状态机，准备解析下一帧 */
                return 1;                  /* 返回「有结果」 */
            }
            /*
             * 帧尾校验异常：说明这 5 个字节不是有效帧（可能是中途串入噪声/丢字节），
             * 丢弃当前积累的数据；这个字节本身有可能就是下一帧的帧头，顺手对齐。
             */
            taskENTER_CRITICAL(&s_ring_mux);
            s_stats.tail_err++;
            taskEXIT_CRITICAL(&s_ring_mux);
            state = (byte == RD_03E_FRAME_HEAD) ? PARSE_DIST_L : PARSE_WAIT_HEAD;
            break;
        }
    }

    return 0;   /* 本次调用没有完整帧可解析 */
}

/*
 * 读取接收统计快照（现场调试用）
 */
void rd_03e_get_stats(rd_03e_stats_t *out)
{
    if (out == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_ring_mux);
    *out = s_stats;
    out->overflow = s_ring.overflow;
    taskEXIT_CRITICAL(&s_ring_mux);
}
