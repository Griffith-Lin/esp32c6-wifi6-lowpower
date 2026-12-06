/*
 * main.c —— 应用层入口
 *
 * 职责：负责组装各模块并启动主流程和初始化驱动层，不写具体业务逻辑（那是应用层干的事）。
 * 业务状态机（唤醒判断、读传感器、睡眠策略）在 app.c 中。
 */

#include "app.h"
#include "ld-1040.h"
#include "rd_03E.h"
#include "rd_03E.h"


void app_main(void)
{
    /* 初始化驱动层 */
    ld_1040_init();
    rd_03e_init();
    
    /*进入应用层状态机*/
    app_run();
}
