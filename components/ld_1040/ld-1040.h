#ifndef LD_1040_H
#define LD_1040_H

/*
STM32 里 任何头文件里都能 include 其它头文件，是因为 Keil 的魔法棒中c/c++ -> Include Path 这个功能把所有头文件目录摊平共享；
ESP-IDF 没有这个全局摊平，而是用「组件隔离 + 依赖可见性」管理，私有依赖不传递，所以实现用的驱动头必须收敛到 .c 里。
*/


void ld_1040_init(void);

/* 读取雷达输出：检测到人体返回 1，无人返回 0（只陈述硬件状态，不做业务判断） */
int ld_1040_is_person_detected(void);

#endif /* LD_1040_H */
