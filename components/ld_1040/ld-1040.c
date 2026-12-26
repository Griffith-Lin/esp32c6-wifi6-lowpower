// 驱动层

//这两个称为驱动头
#include "ld-1040.h"
#include "driver/gpio.h"


//初始化
void ld_1040_init(void)
{
    gpio_config_t gpio_config_tt = {0};             
    gpio_config_tt.intr_type=GPIO_INTR_DISABLE;
    gpio_config_tt.mode=GPIO_MODE_INPUT;
    gpio_config_tt.pin_bit_mask=1ULL<<3;//此处是位掩码
    gpio_config_tt.pull_down_en=0;   // IO3 有外部下拉，无需内部下拉
    gpio_config_tt.pull_up_en=0;
    gpio_config(&gpio_config_tt);
}

// 读取雷达输出电平，返回「是否检测到人体」这一硬件事实（不承载业务判断）
int ld_1040_is_person_detected(void)
{
    return gpio_get_level(GPIO_NUM_3);
}
