// encoding UTF-8
/******************************************************************************
;  *       @型号                 : MC32P7351
;  *       @创建日期             : 2022.12.16
;  *       @公司/作者            : sinomcu.com-FAE
;  *       @晟矽微技术支持       : 2048615934
;  *       @晟矽微官网           : http://www.sinomcu.com/
;  *       @版权                 : 2022 sinomcu.com公司版权所有.
;  *----------------------摘要描述---------------------------------
;  *       @模块                 : main（主程序）
;  *       @职责                 : 按键/挡位状态机、60s 自动换向、15min 自动关机、
;  *                               充电检测与升压 PWM 调节、低功耗休眠唤醒
;  *       @上下文               : key_scan() 在 T3 中断每 10ms 跑一次，其余在主循环顺序执行
;  *       @依赖                 : user.h（定长类型、常量宏、全局变量 extern 声明）
;  *                               芯片寄存器定义（mc32-common.h / MC32P7351.h，经 user.h 引入）
;  *       @注意                 : 1) 中断与主循环共享的变量必须 volatile，跨字节读写的 uint32_t
;  *                                  在主循环侧要用临界区；
;  *                               2) 主循环单次迭代约 55~90ms，阻塞延时（delay_ms）只允许在主循环用；
;  *                               3) 本文件不写浮点、不动态分配，中断里只做计数和标志位操作
******************************************************************************/

#include "user.h"

/* ===================================================
 * 全局变量
 * 全部集中在这里定义（user.h 只做 extern 声明）。
 * 中断与主循环共享的变量一律 volatile；>8 位且会被中断改写的，读写前用临界区。
 * =================================================== */

/* ---------------- 按键 ---------------- */
volatile uint8_t key_event;       /* 按键事件（KEY_EVENT_*）：key_scan() 在 T3 ISR 写，key_event_process() 读后清 0 */
volatile uint8_t key_last_id;     /* 上一次消抖确认的键值（KEY_ID_*）：key_scan() 读写，key_wake_state_init() 预置 */
volatile uint8_t key_debounce_id; /* 消抖中的候选键值（KEY_ID_*）：key_scan() 读写 */
volatile uint8_t key_debounce_count;  /* 消抖计数（单位：10ms 扫描拍）：key_scan() 读写，到 KEY_FILTER_TIMES 才认 */
volatile uint8_t key_hold_count;      /* 按住时长（单位：10ms 拍）：key_scan() 累加，key_wake_state_init() 预置 */
volatile uint8_t key_hold_fired;      /* 本次按下是否已发过长按事件：key_scan() 读写，松开时清 0 */
volatile uint16_t motor_dir_delay_ms; /* 换向死区倒计时（单位：ms，0 = 不在换向）：主循环写、T3 ISR 递减 */
volatile uint8_t pending_key_event;   /* 换向期间排队的长按事件（最多 1 个）：key_event_process() 读写 */
/* 换向期间排队的短按次数（上限 PENDING_PRESS_MAX_COUNT）：key_event_process() 读写 */
volatile uint8_t pending_press_count;
volatile uint8_t gear_index; /* 当前挡位（GEAR_1~GEAR_3）：key_event_process() 写，device_power_on() 复位 */

/* ---------------- ADC / 计时 ---------------- */
volatile uint8_t i;                     /* 通用循环计数（多处 for 循环共用，保留原名） */
volatile uint16_t adc_value;            /* 最近一次 ADC 读数（0 ~ ADC_FULL_SCALE）：adc_read_value() 的返回值写入 */
volatile uint32_t turn_dir_elapsed_ms;  /* 距上次换向的计时（单位：ms）：T3 ISR 累加，motor_turn_scan_process() 清零 */
volatile uint32_t run_elapsed_ms;       /* 开机总时长（单位：ms）：T3 ISR 累加，auto_shutdown_scan_process() 判 15min */
volatile uint32_t battery_adc_value;    /* 电池分压电压的 ADC 值：battery_scan_process() 每轮取第 1 个样本，main() 读 */
volatile uint16_t charger_adc_value;    /* 充电口电压的 ADC 值（滑动平均）：battery_scan_process() 写，main() 读 */
volatile uint32_t charge_pwm_max_value; /* 升压 PWM 最大占空比寄存器值（= CHARGE_PWM_PERIOD + 1）：main() 刷新 */
volatile uint16_t charge_pwm_last_value;   /* 上一次写入 T2DATA 的占空比值：main() 读写 */
volatile uint16_t charge_pwm_target_value; /* 由电池/充电口电压算出的目标占空比：main() 计算、滤波、限幅 */
volatile uint16_t charge_pwm_history[CHARGE_PWM_FILTER_LEN]; /* 目标占空比的滑动滤波窗口：main() 读写 */
volatile uint8_t charge_pwm_history_index;                   /* 滤波窗口下标：main() 读写 */
volatile uint16_t battery_comp_adc_value;                    /* 电池 ADC 值 + 压差补偿后的值：main() 写，参与升压公式 */
volatile uint8_t over_charge_count;  /* 连续判到过充保护电压的次数：battery_scan_process() 读写 */
volatile uint8_t full_charge_count;  /* 判到满电后的连续确认次数：battery_scan_process() 读写 */
volatile uint32_t charge_elapsed_ms; /* 充电累计时长（单位：ms）：T3 ISR 累加，battery_scan_process() 判 3h07min */

/* ---------------- 中断服务程序保存的寄存器 ---------------- */
/* 名字保持 abuf/statusbuf：timer3_isr() 里的 __asm 直接引用汇编符号 _abuf/_statusbuf */
uint8_t abuf;      /* 中断入口保存的累加器 A（_abuf） */
uint8_t statusbuf; /* 中断入口保存的状态寄存器 PFLAG（_statusbuf） */

/* ---------------- 标志位容器 ---------------- */
volatile bit_flag system_flags; /* 系统开关/充电状态位（is_device_open 等） */
volatile bit_flag motor_flags;  /* 电机方向/按键松开门槛位（is_motor_reverse 等） */
volatile bit_flag power_flags;  /* 低电/关机状态位（maybe_low_battery 等） */

/* ---------------- 充电指示灯呼吸效果 ---------------- */
/* 只在 T3 中断里用，所以 static（user.h 里不声明），加 volatile 防止编译器把循环内的读改写优化掉 */
static volatile uint8_t breath_pwm_duty;     /* 当前呼吸亮度（0 ~ PWM_MAX_LEVEL）：ISR 读写 */
static volatile uint8_t breath_pwm_counter;  /* 软件 PWM 周期计数（100us 一拍）：ISR 读写 */
static volatile uint8_t breath_step_counter; /* 呼吸步进计数（每 20ms 走一步）：ISR 读写 */
static volatile uint8_t breath_direction;    /* 呼吸方向：0 = 渐亮，1 = 渐暗：ISR 读写 */
static volatile uint8_t breath_led_on;       /* 当前软件 PWM 输出电平（1 = 点亮）：ISR 读写 */

/* ---------------- 中断专用计数（只在 T3 ISR 里读写，主循环不访问） ---------------- */
static volatile uint8_t tick_count_1ms;          /* 100us → 1ms 的分频计数：ISR 读写 */
static volatile uint8_t key_scan_count;          /* 按键扫描分频（1ms → 10ms）：ISR 读写 */
static volatile uint16_t low_battery_count;      /* 低电量报警连续确认（单位：ms）：ISR 读写 */
static volatile uint16_t shutdown_confirm_count; /* 低压关机连续确认（单位：ms）：ISR 读写 */

/************************************************
;  *    @函数名    : delay_ms
;  *    @返回        : 无
;  *    @说明        : 毫秒级阻塞延时。内层是固定拍数的空循环，按 FCPU = 8MHz 标定，
;  *                 1ms/10ms/100ms 的实测误差都在 1% 以内。
;  *    @注意        : 只在主循环里用，ISR 里禁止调用；每 1ms 喂一次狗，
;  *                 所以单次延时超过看门狗周期的调用也不会复位。
;  ***********************************************/
void delay_ms(uint16_t xms)
{
    while (xms) {
        uint16_t i = DELAY_LOOP_COUNT_PER_MS;
        while (i--) {
            Nop();
        }
        xms--; /* 把 -- 操作放在 while() 判断条件外面，更省空间 */

        __asm;
        clrwdt; /* 喂狗 */
        __endasm;
    }
}

/************************************************
;  *    @函数名    : clear_ram
;  *    @返回        : 无
;  *    @说明        : 上电/唤醒后整块清 RAM。8 位核复位后 RAM 内容不确定，
;  *                 不先清就把随机值当成了 flag/计时器初值，可能出现“一上电就关机”之类的怪现象。
;  *    @注意        : 必须在 GIE = 0 时调用（system_init() 已保证）；FSR0/INDF0 是内核间接寻址寄存器，
;  *                 这里按 RAM_CLEAR_END_ADDR 清 0x00~0xFF 共 256 字节，超出就是别的 bank，不要动。
;  ***********************************************/
void clear_ram(void)
{
    for (FSR0 = 0; FSR0 < RAM_CLEAR_END_ADDR; FSR0++) {
        INDF0 = 0x00;
    }
    FSR0 = RAM_CLEAR_END_ADDR;
    INDF0 = 0x00;
}

/************************************************
;  *    @函数名    : adc_init
;  *    @返回        : 无
;  *    @说明        : ADC 引脚与全局配置初始化。P00（充电检测）和 P02（电池分压）都要改成模拟输入，
;  *                 并清掉休眠前置的内部下拉——否则唤醒后 P00 上还挂着下拉，
;  *                 “有没有插充电器”会被判成没有，直接又睡回去。
;  *    @注意        : ADEN 最后才置 1；采样率/参考电压/采样时间只改 user.h 的 ADC_CR*_INIT。
;  ***********************************************/
void adc_init(void)
{
    // 检测是否有充电的引脚：
    P00OE = 0; // 输入模式
    P00DC = 1; // 模拟模式

    // 检测电池降压后的电压的引脚：
    P02OE = 0; // 输入模式
    P02DC = 1; // 模拟模式

    P00PD = 0; // 清掉休眠前置的内部下拉（否则唤醒后判断"有没有插充电器"会偏低）
    P02PD = 0;

    ADCR0 = ADC_CR0_INIT; // 12位精度、不启用ADC转换，不使能ADC
    ADCR1 = ADC_CR1_INIT; // 125K采样（最高精度）  内部3V参考电压
    ADCR2 = ADC_CR2_INIT; // ADC采样时间为15个ADC时钟
    ADEN = 1;             // 使能ADC
}

/************************************************
;  *    @函数名    : adc_select_pin
;  *    @返回        : 无
;  *    @说明        : 切换 ADC 采样通道。ADCR0 的通道选择位在 bit7~bit4，切换后 ADC 输入要重新建立，
;  *                 所以固定延时 ADC_CHANNEL_SWITCH_DELAY_MS 再返回，否则第一枪会读到上一个通道的残留。
;  *    @注意        : 延时是阻塞的，只在主循环调用；传参只能是 ADC_PIN_P00_AN0 / ADC_PIN_P02_AN1。
;  ***********************************************/
void adc_select_pin(uint8_t adc_pin)
{
    // 根据传参，切换成对应的通道
    switch (adc_pin) {
    case ADC_PIN_P00_AN0:                                                // 检测是否有充电的引脚
        ADCR0 &= ~(ADC_CHANNEL_SELECT_MASK << ADC_CHANNEL_SELECT_SHIFT); // 清空寄存器的通道选择位
        ADCR0 |= ADC_CHANNEL_AN0_BITS;                                   // 清空后的通道就是 AIN0--P00

        break;

    case ADC_PIN_P02_AN1:                                                // 检测电池分压后的引脚
        ADCR0 &= ~(ADC_CHANNEL_SELECT_MASK << ADC_CHANNEL_SELECT_SHIFT); // 清空寄存器的通道选择位
        ADCR0 |= ADC_CHANNEL_AN1_BITS;                                   // AIN1--P02;

        break;

    default:
        break;
    }

    delay_ms(ADC_CHANNEL_SWITCH_DELAY_MS); // 切换adc检测的引脚后，要延时一段时间，等待adc稳定，防止意料之外的检测结果
}

/************************************************
;  *    @函数名    : adc_read_value
;  *    @返回        : 12 位 ADC 结果（0 ~ ADC_FULL_SCALE）
;  *    @说明        : 单通道过采样取平均。采 ADC_OVERSAMPLE_COUNT(20) 次，丢掉切换通道后的前
;  *                 ADC_OVERSAMPLE_SKIP_COUNT(2) 次，再去掉一个最大值、一个最小值（滤掉电机/加热
;  *                 开关瞬间的毛刺），剩 16 个求和后右移 ADC_OVERSAMPLE_AVG_SHIFT(4) 位取平均。
;  *    @注意        : 求和必须用 uint32_t：16 × 4095 ≈ 6.5 万，16 位会溢出；
;  *                 全程阻塞等 ADEOC，只在主循环调用，ISR 里禁止调用。
;  ***********************************************/
uint16_t adc_read_value(void)
{
    uint8_t i = 0; // adc采集次数的计数
    uint16_t adc_sample_value = 0;
    uint32_t adc_sample_sum = 0;
    uint16_t adc_sample_max = 0;
    uint16_t adc_sample_min = 0xFFFF;

    // 采集20次，去掉前两次采样，再去掉一个最大值和一个最小值，再取平均值
    for (i = 0; i < ADC_OVERSAMPLE_COUNT; i++) {
        ADEOC = 0; // 清除ADC转换完成标志位，启动AD转换
        while (!ADEOC)
            ;                    // 等待转换完成
        adc_sample_value = ADRH; // 取出转换后的值
        adc_sample_value = adc_sample_value << 4 | (ADRL & 0x0F);
        if (i < ADC_OVERSAMPLE_SKIP_COUNT)
            continue; // 丢弃前两次采样的
        if (adc_sample_value > adc_sample_max)
            adc_sample_max = adc_sample_value; // 最大
        if (adc_sample_value < adc_sample_min)
            adc_sample_min = adc_sample_value; // 最小
        adc_sample_sum += adc_sample_value;
    }
    adc_sample_sum -= adc_sample_max;                                // 去掉一个最大
    adc_sample_sum -= adc_sample_min;                                // 去掉一个最小
    adc_sample_value = (adc_sample_sum >> ADC_OVERSAMPLE_AVG_SHIFT); // 除以16，取平均值

// 用7361仿真板进行调试时，这里采集到的ad值要加上193，才接近7351芯片采集到的ad值
#ifdef USE_7361_BOARD
    for (i = 0; i < 193; i++) {
        if (adc_sample_value < ADC_FULL_SCALE) {
            adc_sample_value++;
        }
    }
#endif // #ifdef USE_7361_BOARD

#ifdef USE_7361_CHIP
    // 用7361芯片进行调试时，采集到的ad值只需要加上 14，便接近7351芯片采集到的ad值
    for (i = 0; i < 14; i++) {
        if (adc_sample_value < ADC_FULL_SCALE) {
            adc_sample_value++;
        }
    }
#endif // #ifdef USE_7361_CHIP

    return adc_sample_value;
}

/************************************************
;  *    @函数名    : system_init
;  *    @返回        : 无
;  *    @说明        : 系统初始化：先清 RAM，再配 IO、三路 PWM 定时器、T3 节拍、按键引脚和 ADC。
;  *                 顺序不能乱——清 RAM 必须在其它全局变量初始化之前，T3 中断随最后的 GIE = 1 放行。
;  *    @注意        : 只在 main() 开头和低功耗唤醒后调用；所有寄存器初值都来自 user.h 的宏，
;  *                 换板/换配置优先改宏，不要在这里散写数字。
;  ***********************************************/
void system_init(void)
{
    GIE = 0;
    clear_ram();
    // IO_Init();
    {
        // IOP0 P0 端口数据寄存器：
        IOP0 = IO_PORT_INIT_VALUE; // 不点亮LED
        OEP0 = IO_DIR_P0_INIT;     // io口方向 1:out  0:in
        PUP0 = 0x00;               // io口上拉电阻   1:enable  0:disable
        PDP0 = 0x00;               // io口下拉电阻   1:enable  0:disable
        ADIOS0 = 0x00;             // io类型选择  1:模拟输入  0:通用io

        // IOP1 P1 端口数据寄存器
        IOP1 = IO_PORT_INIT_VALUE; // 不点亮LED
        OEP1 = IO_DIR_P1_INIT;     // io口方向 1:out  0:in
        PUP1 = 0x00;               // io口上拉电阻   1:enable  0:disable
        PDP1 = 0x00;               // io口下拉电阻   1:enable  0:disable
        ADIOS1 = 0x00;             // io类型选择  1:模拟输入  0:通用io

        // IOP2 = 0x00; // io口数据位
        // OEP2 = 0xFF; // io口方向 1:out  0:in
        // PUP2 = 0x00; // io口上拉电阻   1:enable  0:disable
        // PDP2 = 0x00; // io口下拉电阻   1:enable  0:disablea

        PMOD = 0x00;        // P00、P01、P13 io端口值从寄存器读，推挽输出
        DRVCR = DRVCR_INIT; // 普通驱动
    }

    // timer0_pwm_config();
    {
        T0LOAD = MOTOR_PWM_PERIOD;
        // T0DATA = 80; // 占空比 == T0DATA / T0LOAD （占空比等到调节转速和方向时再调节）
        T0DATA = MOTOR_PWM_FULL_DUTY; // 100%占空比（确保大于TxLOAD的值就可以）
        PWM0EC = 0;                   // 禁止PWM输出
        T0CR = MOTOR_PWM_T0CR_INIT;   // 使能定时器，时钟源为FCPU，2分频
    }
    // timer1_pwm_config();
    {
        // ====================================================
        // 接近15.645KHz版本，前提条件：FCPU = FOSC / 4
        // T1CR |= 0x02; // 4分频
        T1LOAD = MOTOR_PWM_PERIOD;
        // T1DATA = 25; // 占空比 == T1DATA / T1LOAD
        T1DATA = MOTOR_PWM_FULL_DUTY; // 100%占空比（确保大于TxLOAD的值就可以）
        PWM1EC = 0;                   // 禁止PWM1输出
        T1CR = MOTOR_PWM_T1CR_INIT;   // 使能定时器，时钟源为FCPU，2分频
    }
    // timer2_pwm_config();
    {
        // 时钟源选择：FTMR，由TMR配置时钟源
        T2CKS0 = 1;
        T2CKS1 = 0;
        // 定时器高频时钟 FTMR 频率选择 FHOSC：
        // TMRCKS0 = 0;
        // TMRCKS1 = 1;
        // 定时器高频时钟 FTMR 频率选择 FHOSC / 2 ：
        TMRCKS0 = 0;
        TMRCKS1 = 0;

        // T2CKS0 = 0;
        // T2CKS1 = 0;

        T2LOAD = CHARGE_PWM_PERIOD; //
        // T2LOAD = 255; //
        T2DATA = 0;
        PWM2EC = 0; // 禁止PWM输出
        // PWM2EC = 1;	 // 使能PWM输出
        T2EN = 1;
    }

    // 初始化定时器 3
    T3LOAD = T3_COUNT_1MS; //
    T3CR = T3_CR_INIT;     // 使能定时器，时钟源选择FCPU，32分频
    T3IE = 1;

    // key_config();
    {
        P11PD = 1; // 下拉
        P11OE = 0; // 输入模式
        /*
            之前的io配置，默认将io配置为输出模式，输出低电平，
            会在低功耗唤醒之后观察到有一段低电平出现，不影响程序功能
        */
    }

    adc_init();

    GIE = 1;

    delay_ms(1); // 等待系统稳定
}

/************************************************
;  *    @函数名    : key_scan
;  *    @返回        : 无
;  *    @说明        : 按键扫描状态机（T3 中断里每 KEY_SCAN_PERIOD_MS = 10ms 调一次）。
;  *                 先做 KEY_FILTER_TIMES 拍消抖，再区分短按/长按：
;  *                 按住 < KEY_LONG_TICKS 是短按（松手时发事件），按住 >= KEY_LONG_TICKS 是长按
;  *                 （到阈值立刻发事件，松手不再补短按），两者之间没有空档。
;  *    @注意        : 只在这里写 key_event，其它地方只读；is_key_released 是"先见松开"门槛——
;  *                 没有它就可能在 P11 一直为高（按键没按但引脚被拉高）时误开机。
;  ***********************************************/
void key_scan(void)
{
    uint8_t cur_key_id = KEY_ID_NONE;

    if (1 == KEY_MODE_PIN) // 高电平表示按键按下
    {
        cur_key_id = KEY_ID_MODE;
    } else {
        is_key_released = 1; // 见过一次松开，才允许开始累计按下时间（防止 P11 一直为高时误开机）
    }

    if (cur_key_id != key_debounce_id) {
        // 如果有按键按下/松开
        key_debounce_count = 0;
        key_debounce_id = cur_key_id;
        return;
    }

    if (key_debounce_count < KEY_FILTER_TIMES) {
        // 如果检测到相同的按键按下/松开
        // 防止计数溢出
        key_debounce_count++;
        return;
    }

    // 滤波/消抖完成后，执行到这里
    if (cur_key_id != key_last_id) {
        if (KEY_ID_NONE == cur_key_id) {
            // 按键松开：没发过长按的，按短按处理；已经发过长按的不再补发
            if (0 == key_hold_fired && KEY_ID_MODE == key_last_id) {
                key_event = KEY_EVENT_MODE_PRESS;
            }

            key_hold_fired = 0;
            key_hold_count = 0;
        } else if (KEY_ID_MODE == cur_key_id) {
            // 新的按下：从 0 开始累计按住时间
            key_hold_count = 0;
            key_hold_fired = 0;
        }

        key_last_id = cur_key_id;
        return;
    }

    if (KEY_ID_MODE == cur_key_id && is_key_released) {
        // 按住不放：累计按住时间，到阈值就发长按事件
        if (key_hold_count < KEY_LONG_TICKS) {
            key_hold_count++;
        }

        if (key_hold_count >= KEY_LONG_TICKS && 0 == key_hold_fired) {
            key_hold_fired = 1;
            key_event = KEY_EVENT_MODE_HOLD;
        }
    }
}

/************************************************
;  *    @函数名    : device_shutdown
;  *    @返回        : 无
;  *    @说明        : 所有关机路径的唯一出口。先和中断里的换向倒计时互斥地清状态，再关 PWM，
;  *                 否则可能出现"刚清零、中断又把目标那一路打开"的竞态；同时丢掉挂起的按键事件，
;  *                 避免关机后又被它重新开机。
;  *    @注意        : 调用后设备处于"关机 + 电机两路 PWM 都关"的确定状态。任何新增的关机路径都必须
;  *                 走这里，不要各自复制一份关 PWM 的代码——原程序的"假关机"就是这么来的。
;  ***********************************************/
void device_shutdown(void)
{
    // 先和中断里的换向倒计时互斥地清状态，再关 PWM，
    // 否则可能出现"刚清零中断又把目标那一路打开"的竞态
    SYS_ENTER_CRITICAL_SECTION();
    motor_dir_delay_ms = 0;
    turn_dir_elapsed_ms = 0;
    pending_key_event = KEY_EVENT_NONE; // 丢掉挂起的按键事件，避免关机后又被它重新开机
    pending_press_count = 0;
    key_event = KEY_EVENT_NONE;
    SYS_EXIT_CRITICAL_SECTION();

    HEATING_OFF(); // 关闭加热
    PWM0EC = 0;
    PWM1EC = 0;

    is_low_battery = 0;
    LED_RED_OFF();
    LED_GREEN_OFF();
    is_device_open = 0;
}

/************************************************
;  *    @函数名    : motor_switch_direction
;  *    @返回        : 无
;  *    @说明        : 换向：先关两路 PWM，把目标方向记下来并启动 DIR_SWITCH_DELAY_MS 倒计时，
;  *                 到点由 T3 中断把目标那一路打开——这段死区是给电机放电/停转用的，
;  *                 少了它会听到"打嗝"声、电流冲击也大。
;  *                 所有关机/开机路径都会先把 motor_dir_delay_ms 清 0，所以不会出现
;  *                 "设备开着却两路 PWM 都关"的稳定状态。
;  *    @注意        : 参数只能是 0（正转/PWM0）或 1（反转/PWM1）；倒计时由中断递减，别处不要再写它。
;  ***********************************************/
void motor_switch_direction(uint8_t target_rev)
{
    PWM0EC = 0;
    PWM1EC = 0;
    motor_target_reverse = target_rev;

    SYS_ENTER_CRITICAL_SECTION();
    motor_dir_delay_ms = DIR_SWITCH_DELAY_MS;
    SYS_EXIT_CRITICAL_SECTION();
}

/************************************************
;  *    @函数名    : device_power_on
;  *    @返回        : 无
;  *    @说明        : 开机：和原程序一致——先走反转（PWM1/P17）、加热打开、进入 1 挡。
;  *                 开机时把换向倒计时、换向计时、开机计时一起清零，保证自动换向和 15min 自动关机
;  *                 都从这一刻重新算。
;  *    @注意        : 只有本函数会把 is_device_open 置 1；gear_index 复位靠这条不变式，别在别处乱写。
;  ***********************************************/
void device_power_on(void)
{
    // 先清掉可能残留的换向倒计时和开机计时（和中断互斥），再直接开反转那一路
    SYS_ENTER_CRITICAL_SECTION();
    motor_dir_delay_ms = 0;
    turn_dir_elapsed_ms = 0;
    run_elapsed_ms = 0; // 15min 计时和"开机 3s 屏蔽"都从这一刻重新算
    SYS_EXIT_CRITICAL_SECTION();

    LED_RED_OFF();
    LED_GREEN_OFF();

    is_device_open = 1;
    is_motor_reverse = 1;
    motor_target_reverse = 1;
    PWM0EC = 0;
    PWM1EC = 1;
    HEATING_ON();
    gear_index = GEAR_1;
}

/************************************************
;  *    @函数名    : key_event_process
;  *    @返回        : 无
;  *    @说明        : 消费按键事件并执行挡位动作。短按排队计数、长按排队一个，等换向死区结束后再处理；
;  *                 换向倒计时没走完时按键先排队，等目标那一路 PWM 打开后再处理——
;  *                 原程序在这里会把换挡状态清掉，导致两路 PWM 永久关闭，这是"假关机"的根因。
;  *    @注意        : 1) key_event 的"读 + 清"必须在同一个临界区里完成，否则会漏事件；
;  *                 2) 排队短按有上限 PENDING_PRESS_MAX_COUNT，到顶后静默丢弃；
;  *                 3) 设备没开时只有长按才开机（短按无动作，和原程序一致）。
;  ***********************************************/
void key_event_process(void)
{
    uint8_t key_event_value;
    uint16_t dir_delay_ms;

    // 关中断把中断里产生的事件搬进"待处理"变量（读+清一步完成，避免漏事件/被覆盖）
    SYS_ENTER_CRITICAL_SECTION();
    key_event_value = key_event;
    if (KEY_EVENT_NONE != key_event_value) {
        if (KEY_EVENT_MODE_PRESS == key_event_value) {
            // 短按排进计数里：换向死区内连按两下时两下都要算，不能只留最后一个
            if (pending_press_count < PENDING_PRESS_MAX_COUNT) // 上限 5 下，防止异常情况下计数溢出
            {
                pending_press_count++;
            }
        } else {
            pending_key_event = key_event_value; // 长按最多排一个
        }

        key_event = KEY_EVENT_NONE;
    }
    dir_delay_ms = motor_dir_delay_ms;
    SYS_EXIT_CRITICAL_SECTION();

    // 换向倒计时没走完：按键先排队，等目标那一路 PWM 打开后再处理
    // （原程序在这里会把换挡状态清掉，导致两路 PWM 永久关闭 —— "假关机"的根）
    if (dir_delay_ms) {
        return;
    }

    if (KEY_EVENT_NONE == pending_key_event && 0 == pending_press_count) {
        return;
    }

    SYS_ENTER_CRITICAL_SECTION();
    if (KEY_EVENT_NONE != pending_key_event) {
        key_event_value = pending_key_event;
        pending_key_event = KEY_EVENT_NONE;
    } else {
        pending_press_count--;
        key_event_value = KEY_EVENT_MODE_PRESS;
    }
    turn_dir_elapsed_ms = 0; // 重置切换方向的计数
    SYS_EXIT_CRITICAL_SECTION();

    if (is_device_open) {
        // 设备已经在运行：短按/长按都是"切挡"，功能和原程序一致
        if (GEAR_1 == gear_index) {
            gear_index = GEAR_2;
            motor_switch_direction(!is_motor_reverse); // 切到 2 挡：停 1s 后反向
        } else if (GEAR_2 == gear_index) {
            gear_index = GEAR_3;
            HEATING_OFF(); // 切到 3 挡：关加热
        } else {
            device_shutdown(); // 3 挡再按一下：关机
        }
    } else {
        // 设备没有在运行：只有长按才开机（短按无动作，和原程序一致）
        if (KEY_EVENT_MODE_HOLD == key_event_value && 0 == is_charging) {
            device_power_on();
        }
    }
}

/************************************************
;  *    @函数名    : battery_scan_process
;  *    @返回        : 无
;  *    @说明        : 一轮电池/充电扫描，约 90ms。前半轮切到电池分压通道：取首个样本做 battery_adc_value，
;  *                 并按"10 次里 8 次"确认满电 / 需要快充 / 低压关机 / 低电报警；
;  *                 后半轮切到充电口通道：滑动平均出 charger_adc_value，并确认充电器插入/拔出。
;  *                 每采一次都调一次 key_event_process()，让按键在长扫描期间也能及时响应。
;  *    @注意        : 充电时"充满"只能由本函数置位，is_charging 也只能在这里清零（别的路径清了会漏关 PWM）；
;  *                 开机后 OPEN_BLANK_MS 内不做低压判定，躲开开机瞬间"加热+电机"的负载压降。
;  ***********************************************/
void battery_scan_process(void)
{
    uint8_t filter_count = 0;      // 计数值，用于检测电池是否满电，也是用于检测是否插入/拔出充电器的计数值
    uint8_t need_charge_count = 0; // 计数值，用于检测是否要快速充电

    battery_adc_value = 0;
    charger_adc_value = 0;

    adc_select_pin(ADC_PIN_P02_AN1);     // 切换到检测电池降压后的电压的检测引脚
    for (i = 0; i < ADC_SCAN_COUNT; i++) // 每55ms进入一次，循环内每次间隔约4.8ms
    {
        adc_value = adc_read_value();

        if (i == 0) {
            battery_adc_value = adc_value;
        }

        if (is_charging) {
            // 如果检测到充满电（可能触发了电池保护板的过充保护），直接输出较低的PWM
            if (adc_value >= ADCDETECT_BAT_FULL + ADCDETECT_BAT_NULL_EX) {
                // T2DATA = 10; // 触发过充保护后会一直进入这里，充电电流维持在0.03不变，此时电池两端电压在12-13V
                T2DATA = 0;
                over_charge_count++;
            }

            if (adc_value >= ADCDETECT_BAT_FULL) // 检测电池是否满电
            {
                filter_count++;
            } else if (adc_value < ADCDETECT_BAT_WILL_FULL) // 检测是否要快速充电
            {
                need_charge_count++;
            }

            // if (charge_elapsed_ms >= ((uint32_t)3 * 10 * 1000) && 0 == is_breath_disabled) // TEST ONLY   30 s
            if (charge_elapsed_ms >= CHARGE_FULL_DISPLAY_MS && 0 == is_breath_disabled) // 3h7min
            {
                // 如果充电已经累计了一定时间
                is_breath_disabled = 1;     // 不使能充电时的呼吸灯
                is_battery_nearly_full = 1; // 标记电池即将充满电
                LED_RED_OFF();              // 关闭充电时的呼吸灯
                LED_GREEN_ON();             // 点亮绿灯，表示充满电
            }

            if (filter_count >= BATTERY_FILTER_COUNT || over_charge_count >= OVER_CHARGE_FILTER_COUNT) {
                // 如果在充电时，电池之前需要充电，现在检测到充满电
                full_charge_count++;
                if (full_charge_count >= FULL_CHARGE_CONFIRM_COUNT ||
                    over_charge_count >= OVER_CHARGE_FILTER_COUNT) // 5.5s或者是连续触发了若干次过充保护
                {
                    full_charge_count = 0; //

                    PWM2EC = 0; // 关闭控制升压电路的pwm
                    T2DATA = 0;
                    // is_charging = 0; // 不能给这个标志位清零（交给充电扫描来清零）
                    is_battery_need_charge = 0;
                    is_battery_full = 1;

                    LED_RED_OFF();  // 关闭充电时的呼吸灯
                    LED_GREEN_ON(); // 点亮绿灯，表示充满电
                    break;
                }
            } else if (need_charge_count >= NEED_CHARGE_FILTER_COUNT) {
                // 如果在充电，且电池需要充电（电池电量小于 ADCDETECT_BAT_WILL_FULL，电池将要满电的电压）
                // 根据当前的电池电压来决定要输出多大的PWM，电池电压越小，PWM占空比也要小，否则充电电流会过大
                // LED_FULL_CHARGE_OFF(); // 关闭充满电的指示灯
                is_battery_need_charge = 1;
                is_battery_full = 0;
                break;
            }
        } // if (is_charging)
        else // 如果未在充电，检测电池是否需要充电
        {
            // if (adc_value <= ADCDETECT_BAT_FULL - 130)
            if (adc_value <= ADCDETECT_BAT_FULL - ((ADCDETECT_BAT_FULL - ADCDETECT_BAT_WILL_FULL) / 2)) {
                filter_count++;
            }

            if (filter_count >= BATTERY_FILTER_COUNT) {
                // 如果未在充电，且电池需要充电（电池电量小于 满电-死区电量 ）
                is_battery_need_charge = 1;
                is_battery_full = 0;
                break;
            }

            {
                /* 开机后先屏蔽 OPEN_BLANK_MS：这段时间既不做低电压关机判定，也不做低电量报警判定，
                   避免开机瞬间"加热+电机"的负载压降被误判成电池没电。
                   比较放在关中断里做，省掉一次 uint32_t 快照拷贝（ROM 只剩几十字） */
                SYS_ENTER_CRITICAL_SECTION();

                if (is_device_open && run_elapsed_ms >= OPEN_BLANK_MS) {
                    if (adc_value < SHUT_DOWN_AD_VAL) /* 采集到的ad值小于关机对应的ad值 */
                    {
                        maybe_need_shutdown = 1;
                    } else if (adc_value < LOW_BATTERY_AD_VAL) {
                        // 检测电池是否处于低电量：
                        maybe_low_battery = 1;
                        maybe_need_shutdown = 0;
                    } else {
                        maybe_low_battery = 0;
                        maybe_need_shutdown = 0;
                    }
                } else {
                    // 设备没开 / 还在开机屏蔽期内：两个标志都清掉
                    maybe_low_battery = 0;
                    maybe_need_shutdown = 0;
                }

                SYS_EXIT_CRITICAL_SECTION();
            }

            // 如果真的到了关机对应的电压
            if (is_shutdown_needed && is_device_open) {
                is_shutdown_needed = 0;
                device_shutdown();
            }
        }

        key_event_process();
    } // for (i = 0; i < ADC_SCAN_COUNT; i++)

    filter_count = 0;
    adc_select_pin(ADC_PIN_P00_AN0); // 切换到检测充电的电压检测引脚(检测到的充电电压 == USB-C口电压 / 2)
    for (i = 0; i < ADC_SCAN_COUNT; i++) {
        adc_value = adc_read_value();

        if (charger_adc_value != 0) {
            charger_adc_value += adc_value;
            charger_adc_value /= 2;
        } else {
            charger_adc_value += adc_value;
        }

        if (is_charging) {
            // 如果正在充电，检测是否拔出了充电线
            if (adc_value < ADCDETECT_CHARING_THRESHOLD) {
                filter_count++;
            }

            if (filter_count >= BATTERY_FILTER_COUNT) {
                // 如果在充电时，检测到拔出了充电线
                is_charging = 0;
                LED_GREEN_OFF();
                LED_RED_OFF(); // 关闭充电时的呼吸灯
                PWM2EC = 0;    // 关闭控制升压电路的pwm
                T2DATA = 0;

                is_breath_disabled = 0; // 清空该标志位
                break;
            } // if (filter_count >= BATTERY_FILTER_COUNT)

            if (0 == is_device_open) { // 如果设备未开启

                if (0 == is_battery_full && 0 == is_battery_nearly_full) {
                    // 如果未满电 或者是 没有接近满电
                    LED_GREEN_OFF(); // 关闭满电指示灯
                }
            }
        } else {
            // 如果不在充电，检测是否插入了充电线
            if (adc_value >= ADCDETECT_CHARING_THRESHOLD) {
                filter_count++;
            }

            if (filter_count >= BATTERY_FILTER_COUNT) {
                // 确认是插入充电线后，无论处于什么状态，都变为关机状态
                full_charge_count = 0;
                over_charge_count = 0;

                is_charging = 1;
                PWM2EC = 1; // 开启控制升压电路的pwm

                device_shutdown(); // 关加热、关电机 PWM、清换向状态
                break;
            } // if (filter_count >= BATTERY_FILTER_COUNT)
        }

        key_event_process();
    } // for (i = 0; i < ADC_SCAN_COUNT; i++)
}

/************************************************
;  *    @函数名    : motor_turn_scan_process
;  *    @返回        : 无
;  *    @说明        : 60s 自动换向：只有"设备开着、没在换向、而且电机确实有一路在输出"才计时并换向；
;  *                 否则只清计数、绝不主动打开 PWM（原程序在"两路都关"时会把电机重新开起来）。
;  *    @注意        : 两个被中断改写的变量必须关中断一次取快照，避免读到半新半旧的值。
;  ***********************************************/
void motor_turn_scan_process(void)
{
    uint8_t timeout;
    uint16_t dir_delay_ms;

    // 关中断取一次快照：dir_delay 是 uint16_t、60s 计时是 uint32_t，避免读到半新半旧的值。
    // 32 位计时只在这里比一次阈值（不拷贝到局部变量），省 ROM
    SYS_ENTER_CRITICAL_SECTION();
    dir_delay_ms = motor_dir_delay_ms;
    timeout = (turn_dir_elapsed_ms >= AUTO_TURN_DIR_MS) ? 1 : 0;
    SYS_EXIT_CRITICAL_SECTION();

    // 只有"设备开着、没在换向、而且电机确实有一路在输出"才允许换向；
    // 否则只清计数、绝不主动打开 PWM（原程序在"两路都关"时会把电机重新开起来）
    if (is_device_open && 0 == dir_delay_ms && (PWM0EC || PWM1EC)) {
        // 设备运行时，才开始计时并判断是否要转向
        if (timeout) {
            motor_switch_direction(!is_motor_reverse); // 到点换向：先停 DIR_SWITCH_DELAY_MS，再开另一路

            SYS_ENTER_CRITICAL_SECTION();
            turn_dir_elapsed_ms = 0;
            SYS_EXIT_CRITICAL_SECTION();
        }
    } else {
        // 设备未运行 / 正在换向 / 电机没有输出：清空计数值
        SYS_ENTER_CRITICAL_SECTION();
        turn_dir_elapsed_ms = 0;
        SYS_EXIT_CRITICAL_SECTION();
    }
}

/************************************************
;  *    @函数名    : auto_shutdown_scan_process
;  *    @返回        : 无
;  *    @说明        : 15min 自动关机。计时只按"开机时长"累计，不因切挡/换向重置；
;  *                 设备没开时把计时清 0，下一次开机从 0 开始。
;  *    @注意        : 计时由 T3 ISR 累加，本函数只读快照再判断，不要在这里直接写 run_elapsed_ms。
;  ***********************************************/
void auto_shutdown_scan_process(void)
{
    if (is_device_open) {
        // 如果设备开启，开始计时，15min后自动关机；比较放在关中断里做，省一次快照拷贝
        SYS_ENTER_CRITICAL_SECTION();

        if (run_elapsed_ms >= AUTO_SHUTDOWN_MS) {
            SYS_EXIT_CRITICAL_SECTION();
            device_shutdown(); // 如果超过了15min，关机
            return;
        }

        SYS_EXIT_CRITICAL_SECTION();
    } else {
        // 如果设备未开启，清空计时
        SYS_ENTER_CRITICAL_SECTION();
        run_elapsed_ms = 0;
        SYS_EXIT_CRITICAL_SECTION();
    }
}

/************************************************
;  *    @函数名    : key_wake_state_init
;  *    @返回        : 无
;  *    @说明        : 低功耗被唤醒后重建按键状态。按键唤醒时预置 WAKE_KEY_PRESET_TICKS 拍抵扣 WDT 的
;  *                 约 1s 唤醒等待，避免用户"等完唤醒再按 1s"；不是按键唤醒（例如插了充电器）时
;  *                 按键状态按"松开"初始化。
;  *    @注意        : 必须整段关中断：这些变量同时被 T3 ISR 的 key_scan() 读写。
;  ***********************************************/
void key_wake_state_init(void)
{
    SYS_ENTER_CRITICAL_SECTION();

    // 先按"松开"初始化（也覆盖"插充电器唤醒"的情况）
    key_hold_count = 0;
    key_hold_fired = 0;
    key_last_id = KEY_ID_NONE;
    key_debounce_id = KEY_ID_NONE;
    key_debounce_count = 0;
    is_key_released = 1;

    if (1 == P11D) {
        // 按键唤醒：预置 60 拍（600ms），抵扣 WDT 的约 1s 唤醒等待
        key_hold_count = WAKE_KEY_PRESET_TICKS;
        key_last_id = KEY_ID_MODE;
        key_debounce_id = KEY_ID_MODE;
        key_debounce_count = KEY_FILTER_TIMES;
    }

    SYS_EXIT_CRITICAL_SECTION();
}

/************************************************
;  *    @函数名    : low_power_scan_process
;  *    @返回        : 无
;  *    @说明        : 低功耗休眠。只有"没开机、没充电、按键没按"才进：关中断、停所有定时器和 PWM、
;  *                 关 ADC/高速时钟后执行 Stop；被按键或充电器唤醒后重新初始化，并回查一次唤醒原因，
;  *                 原因不成立（没按键也没插充电器）就再睡回去。
;  *    @注意        : 进 Stop 前必须把换向倒计时清 0（GIE 已关，和中断互斥）；
;  *                 唤醒后先 clear_ram() 再 system_init()，所以睡前的全局变量状态一律不要指望能保留。
;  ***********************************************/
void low_power_scan_process(void)
{
    if (is_device_open || // 如果设备已经启动，不进入低功耗
        is_charging ||    // 如果正在充电，不进入低功耗，因为还需要输出PWM来控制充电
        (1 == P11D))      // 如果检测到 开关/模式 按键按下，不进入低功耗(交给按键事件处理函数来判断是否要开机)
    {
        return;
    }

label:
    GIE = 0;  // 禁用所有中断
    T0EN = 0; // 关闭定时器和PWM输出
    T1EN = 0;
    T2EN = 0;
    T3EN = 0;

    PWM0EC = 0;
    PWM1EC = 0;
    PWM2EC = 0;
    T2DATA = 0;
    ADEN = 0;               // 不使能ad
    motor_dir_delay_ms = 0; // 睡前清掉换向倒计时（这里 GIE 已关，和中断互斥）

    LED_RED_OFF();
    LED_GREEN_OFF();

    P11PD = 1;
    P11OE = 0; // 输入模式

    // 配置充电检测引脚
    P00PD = 1;
    P00OE = 0;

    HFEN = 0; // 关闭高速时钟
    LFEN = 1;

    Nop();
    Nop();
    Stop();
    Nop();
    Nop();

    HFEN = 1; // 开启高速时钟
    // 唤醒后，重新初始化
    clear_ram();

    adc_init();
    adc_select_pin(ADC_PIN_P00_AN0);
    adc_value = adc_read_value();
    // 如果按下开机按键/插入充电器，不会满足条件：
    if (adc_value < ADCDETECT_CHARING_THRESHOLD && P11D == 0) {
        // 如果没有按下开机按键、没有插入充电器
        // 关闭ADC，继续进入休眠：
        // ADEN = 0; //
        goto label;
    }

    system_init();
    key_wake_state_init(); // 唤醒后初始化按键状态（含抵扣 WDT 的约 1s 唤醒等待）
}

/************************************************
;  *    @函数名    : main
;  *    @返回        : 无（不返回）
;  *    @说明        : 主循环调度：按键事件 → 电池/充电扫描 → 自动换向 → 自动关机 → 充电 PWM 调节 →
;  *                 低电闪灯 → 低功耗。上电先测一次电池是否装好（拔掉电池时电池端只有充电口电压），
;  *                 没装就红灯 1Hz 闪烁提示并跳过后续逻辑。
;  *    @注意        : 1) 每次循环约 55~90ms，所有 1ms 计时都在 T3 中断里累加，主循环只读；
;  *                 2) 充电 PWM 调节全是经验标定值，改标定只改 user.h 的 CHARGE_* 宏；
;  *                 3) delay_ms 是阻塞的，只在本函数（主循环）里用；
;  *                 4) 喂狗放在 while(1) 末尾，长延时（delay_ms）内部也会喂狗。
;  ***********************************************/
void main(void)
{
    system_init();

    // 上电时检测电池是否正确安装:
    PWM2EC = 1; // 打开控制升压电路的pwm
    T2DATA = CHARGE_PWM_BOOT_DUTY;
    adc_select_pin(ADC_PIN_P02_AN1);     // 切换到检测电池降压后的电压的检测引脚
    for (i = 0; i < ADC_SCAN_COUNT; i++) // 每55ms进入一次，循环内每次间隔约4.8ms
    {
        adc_value = adc_read_value();
        if (adc_value >= ADCDETECT_BAT_FULL + ADCDETECT_BAT_NULL_EX) {
            is_battery_missing = 1;
        }
    }
    PWM2EC = 0; // 关闭控制升压电路的pwm
    T2DATA = 0;

    while (1) {
#if 1

        if (is_battery_missing) {
            // 如果电池为空，让对应的LED闪烁
            // LED_CHARGING_PIN = LED_ON;
            LED_RED_ON();
            delay_ms(BATTERY_MISSING_BLINK_MS);
            // LED_CHARGING_PIN = LED_OFF;
            LED_RED_OFF();
            delay_ms(BATTERY_MISSING_BLINK_MS);
            continue;
        }

        key_event_process();    // 按键事件处理函数，扫描在中断服务函数内执行
        battery_scan_process(); // 充电扫描和处理函数(约占用89ms)

        motor_turn_scan_process();
        auto_shutdown_scan_process(); // 自动关机检测和处理函数

        // 根据电池电压和充电口的电压来调节控制充电的PWM占空比
        // |-- 在充电时检测电池是否为空，如果为空，让绿灯快闪
        if (is_charging) {
            charge_pwm_last_value = T2DATA;                 // 读出上一次PWM占空比对应的值
            charge_pwm_max_value = (CHARGE_PWM_PERIOD + 1); // 读出PWM占空比设定的、最大的值

            /*
                修改电压差值，电压差值 = 203 - (battery_adc_value * 122 / 1000)

                推导过程：
                在充电时测得，充电电流1.1A左右，压差为-30(ad值)时，电池一侧电压为7.8V(ad值：1917)
                             充电电流1.1A左右，压差为0(ad值)时，电池一侧电压为6.8V(ad值：1671)
                假设x轴为电压对应的ad值，y轴为压差对应的ad值，建立参考坐标系
                根据这两个测试点，发现x轴正向增长，y轴负向增长，画出的斜线向下，斜率为负，求出斜率
                    k = Δy/Δx = (0 - 30) / (1917 - 1671)，约为 -0.122
                建立公式：y = kx + b，代入，解得 b 约为 203 （四舍五入是204）
                y = kx + b ==> 压差 = -0.122 * 充电时的电池电压 + 203
                转换成单片机可以计算的形式：压差 = 203 - (充电时的电池电压 * 122 / 1000)
            */

            /*
                检测电池电压 1M上拉、470K下拉
                检测电池电压的分压系数 == 470K / (470K + 1M)
                约为 0.31972789115646258503401360544218
            */
#if 1
            battery_comp_adc_value = battery_adc_value;
            if (battery_adc_value <= CHARGE_COMP_ADC_6_5V) // 如果检测电池电压小于 6.5V
            {
                battery_comp_adc_value += CHARGE_COMP_ADD_6_5V;
            } else if (battery_adc_value <= CHARGE_COMP_ADC_7_0V) // 如果检测电池电压小于 7.0V
            {
                // battery_comp_adc_value += 250; // 0.8-0.9A
                battery_comp_adc_value += CHARGE_COMP_ADD_7_0V;
            } else if (battery_adc_value <= CHARGE_COMP_ADC_7_3V) // 如果检测电池电压小于 7.3V
            {
                // battery_comp_adc_value += 120; // 1.05A
                battery_comp_adc_value += CHARGE_COMP_ADD_7_3V;   //
            } else if (battery_adc_value <= CHARGE_COMP_ADC_7_6V) // 如果检测电池电压小于 7.62V
            {
                battery_comp_adc_value += CHARGE_COMP_ADD_7_6V;
            } else // 如果在充电时检测到电池电压大于
            {
                battery_comp_adc_value -=
                    ((uint32_t)battery_adc_value * CHARGE_COMP_SLOPE_NUM / CHARGE_COMP_SLOPE_DEN - CHARGE_COMP_OFFSET);
            }

            {
                uint8_t adjust_index;
                for (adjust_index = 0; adjust_index < CHARGE_COMP_REDUCE_ITER; adjust_index++) {
                    if (battery_comp_adc_value > CHARGE_COMP_MIN_VALUE) {
                        battery_comp_adc_value--;
                    }
                }
            }

            // if (battery_adc_value >= 3579) // 8.2V及以上 , 降低电流
            if (battery_adc_value >= CHARGE_COMP_ADC_8_3V) // 8.30V及以上 , 降低电流
            {
                uint16_t adjust_count;
                for (adjust_count = 0; adjust_count < CHARGE_COMP_REDUCE_ITER_HIGH;
                     adjust_count++) // 会在800mA以上，800mA附近±100mA
                {
                    if (battery_comp_adc_value > CHARGE_COMP_MIN_VALUE) {
                        battery_comp_adc_value--;
                    }
                }
            }
#endif

            /*
                升压公式：Vo = Vi / (1 - D)

                通过PWM来控制升压，这里假设当前PWM占空比寄存器的值 为 D，PWM占空比寄存器可以到的最大的值 为 1
                Vo = Vi / (PWM占空比寄存器可以到的最大的值 - 当前PWM占空比寄存器的值)
                当前PWM占空比越大，Vo也越大，充电的电流也会越大

                (PWM占空比寄存器可以到的最大的值 - 当前PWM占空比寄存器的值) = Vi / Vo
                当前PWM占空比寄存器的值 = PWM占空比寄存器可以到的最大的值 - Vi / Vo

                这里检测到的充电电压的ad值 == USB-C口电压 / 2[上下拉电阻分压] / 参考电压[3V，那么这里就是除以3] * 4096[ad转换精度，12位-->0~4096]
                即，这里检测到的充电电压的ad值 == USB-C口电压 / 2 / 3 * 4096
                检测到的电池电压的ad值 == 电池电压 * 0.18 / 3V参考电压 * 4096 == 电池电压 * 220 / 1220 / 3V参考电压 * 4096
                (电池的分压电阻： 上拉220K，下拉1M，分压系数： 220 / 1220)

                检测充电电压和检测电池电压使用的不是同一个分压系数，要一起运算时，这里将充电电压的ad再 * 2 * 220 / 1220
                即 (charger_adc_value * 22 / 61)

                再代回公式：当前PWM占空比寄存器的值 = PWM占空比寄存器可以到的最大的值 - Vi / Vo
                当前PWM占空比寄存器的值 = PWM占空比寄存器可以到的最大的值 - 充电电压 / 充电时电池两侧的电压
                charge_pwm_target_value = charge_pwm_max_value - 充电电压 / 充电时电池两侧的电压
                转换成单片机可以计算的形式：
                charge_pwm_target_value = charge_pwm_max_value -
                    (charger_adc_value * 22 / 61) / battery_comp_adc_value，
                但是 charge_pwm_max_value 的值不是1，不符合 Vo = Vi / (1 - D)
                这里要改成 charge_pwm_target_value = charge_pwm_max_value -
                    charge_pwm_max_value * (charger_adc_value * 22 / 61) / battery_comp_adc_value
            */
            // D = 1 - (Vi / Vo)
            // charge_pwm_target_value = charge_pwm_max_value -
            //     (charger_adc_value * charge_pwm_max_value * 22 / 61) / battery_comp_adc_value;
            charge_pwm_target_value = charge_pwm_max_value - (charger_adc_value * charge_pwm_max_value *
                                                              CHARGE_PWM_DIV_NUM / CHARGE_PWM_DIV_DEN) /
                                                                 battery_comp_adc_value;

            // charger_adc_value 改成了 adc_initial_charging_val，只使用刚插入充电头时对应的ad值来代入公式：
            // charge_pwm_target_value = charge_pwm_max_value -
            //     ((uint32_t)adc_initial_charging_val * charge_pwm_max_value * CHARGE_PWM_DIV_NUM / CHARGE_PWM_DIV_DEN) /
            //             battery_comp_adc_value;

            if (charge_pwm_target_value >= charge_pwm_max_value) {
                // 如果PWM占空比对应的值 大于 最大占空比对应的值，说明计算溢出（可能是电池电压过小），按0处理
                charge_pwm_target_value = 0;
            }

            // 滤波操作，一开始 charge_pwm_target_value 会很小，采集多次后趋于一个平均值：
            charge_pwm_history_index++;
            charge_pwm_history_index &= CHARGE_PWM_FILTER_MASK;
            charge_pwm_history[charge_pwm_history_index] =
                (charge_pwm_history[charge_pwm_history_index] + charge_pwm_target_value) >> 1;
            charge_pwm_target_value = 0;
            for (i = 0; i < CHARGE_PWM_FILTER_LEN; i++) {
                charge_pwm_target_value += charge_pwm_history[i];
            }
            charge_pwm_target_value >>= CHARGE_PWM_FILTER_SHIFT;

            {
                /*
                    如果差值过大，则快速调节，如果差值过小，则慢速调节，
                    防止电流突变，导致不同的板子最终充电电流不一致
                */
                static uint8_t adjust_interval_count;
                adjust_interval_count++;

                if (charge_pwm_target_value > charge_pwm_last_value) {
                    if ((charge_pwm_target_value - charge_pwm_last_value) > CHARGE_PWM_FAST_STEP_LIMIT ||
                        adjust_interval_count >= CHARGE_PWM_ADJUST_INTERVAL) {
                        charge_pwm_last_value++;
                        adjust_interval_count = 0;
                    }
                } else if (charge_pwm_target_value < charge_pwm_last_value) {
                    if ((charge_pwm_last_value - charge_pwm_target_value) > CHARGE_PWM_FAST_STEP_LIMIT ||
                        adjust_interval_count >= CHARGE_PWM_ADJUST_INTERVAL) {
                        charge_pwm_last_value--;
                        adjust_interval_count = 0;
                    }
                }
            }

            T2DATA = charge_pwm_last_value;
        }

        if (is_low_battery) {
            // 工作时检测到低电量
            // LED_CHARGING_ON();
            LED_RED_ON();
            for (i = 0; i < LOW_BATTERY_BLINK_LOOP_COUNT; i++) {
                key_event_process();
                delay_ms(LOW_BATTERY_BLINK_STEP_MS);
            }

            // LED_CHARGING_OFF();
            LED_RED_OFF();
            for (i = 0; i < LOW_BATTERY_BLINK_LOOP_COUNT; i++) {
                key_event_process();
                delay_ms(LOW_BATTERY_BLINK_STEP_MS);
            }
        }

        low_power_scan_process(); // 低功耗

#endif
        __asm;
        CLRWDT; // 喂狗指令
        __endasm;

    } // while (1)
}

/************************************************
;  *    @函数名    : timer3_isr
;  *    @返回        : 无
;  *    @说明        : T3 定时器中断，100us 一次。入口/出口用 __asm 保存/恢复累加器和状态寄存器；
;  *                 每 TICK_1MS_DIV(10) 次进 1ms 逻辑（按键扫描、换向倒计时、两个运行计时、
;  *                 低电确认、关机确认、充电计时），呼吸灯 PWM 则每个中断都跑一次。
;  *    @注意        : 1) 中断里只做计数、标志位和 GPIO，禁止延时/滤波/浮点；
;  *                 2) 和主循环共享的 >8 位变量，主循环侧要关中断读快照；
;  *                 3) 呼吸灯只在充电且未满电、未禁用时刷新，其它情况不碰 LED 引脚。
;  ***********************************************/
void timer3_isr(void) __interrupt
{
    __asm;
    movra _abuf;
    swapar _PFLAG;
    movra _statusbuf;
    __endasm;
    //=======外部中断0(由开关按键触发，该中断只用于唤醒单片机)=================
    // if (INT0IF & INT0IE)
    // {
    //     INT0IF = 0;
    // }

    if (T3IF & T3IE) {
        {
            tick_count_1ms++;
            if (tick_count_1ms >= TICK_1MS_DIV) {
                tick_count_1ms = 0;
                // T3 中断本身是 100us，累计 10 次才走到这里，所以下面的节拍是 1ms
                { // 按键扫描
                    key_scan_count++;
                    if (key_scan_count >= KEY_SCAN_PERIOD_MS) {
                        key_scan_count = 0;
                        key_scan();
                    }
                } // 按键扫描

                { // 换向倒计时：关掉当前那一路后，DIR_SWITCH_DELAY_MS 到点再把目标那一路打开
                    // 这里不判 is_device_open：所有关机/开机路径都会先关中断把 motor_dir_delay_ms 清 0
                    if (motor_dir_delay_ms) {
                        motor_dir_delay_ms--;

                        if (0 == motor_dir_delay_ms) {
                            if (motor_target_reverse) {
                                PWM1EC = 1;
                            } else {
                                PWM0EC = 1;
                            }

                            is_motor_reverse = motor_target_reverse;
                        }
                    }
                }

                if (is_device_open) {
                    turn_dir_elapsed_ms++; // 会在 motor_turn_scan_process() 内处理并清零
                    run_elapsed_ms++;      // 会在 auto_shutdown_scan_process() 内处理并清零
                }

                { // 低电量检测
                    if (maybe_low_battery) {
                        low_battery_count++;
                        if (low_battery_count >= LOW_BATTERY_CONFIRM_MS) // xx ms
                        {
                            low_battery_count = 0;
                            is_low_battery = 1;
                        }
                    } else {
                        low_battery_count = 0;
                    }
                } // 低电量检测

                { // 关机电量检测
                    if (maybe_need_shutdown) {
                        shutdown_confirm_count++;
                        if (shutdown_confirm_count >= SHUT_DOWN_CONFIRM_MS) // 低电压关机确认时间
                        {
                            shutdown_confirm_count = 0;
                            is_shutdown_needed = 1;
                        }
                    } else {
                        shutdown_confirm_count = 0;
                        is_shutdown_needed = 0;
                    }
                } // 关机电量检测

                { // 充电累计时间计数（3h07min 充满显示用）
                    if (is_charging) {
                        charge_elapsed_ms++;
                    } else {
                        charge_elapsed_ms = 0;
                    }
                } // 充电累计时间计数
            }
        }

        // 呼吸灯控制：
        if (is_charging && 0 == is_battery_full && 0 == is_breath_disabled) {
            // PWM控制
            if (breath_pwm_counter < breath_pwm_duty) {
                breath_led_on = 1; // LED亮
            } else {
                breath_led_on = 0; // LED灭
            }

            // PWM周期计数（PWM_MAX_LEVEL 级，计满后归零，100us 一拍 → 周期 10ms）
            breath_pwm_counter++;
            if (breath_pwm_counter >= PWM_MAX_LEVEL) {
                breath_pwm_counter = 0;
            }

            // 呼吸效果控制（每 BREATH_PERIOD 拍 = 20ms 改变一次亮度）
            breath_step_counter++;
            if (breath_step_counter >= BREATH_PERIOD) {
                breath_step_counter = 0;

                // 根据方向调整PWM占空比
                if (breath_direction == 0) {
                    // 渐亮
                    breath_pwm_duty++;
                    if (breath_pwm_duty >= PWM_MAX_LEVEL) {
                        breath_pwm_duty = PWM_MAX_LEVEL;
                        breath_direction = 1; // 切换到渐暗
                    }
                } else {
                    // 渐暗
                    if (breath_pwm_duty > 0) {
                        breath_pwm_duty--;
                    } else {
                        breath_pwm_duty = 0;
                        breath_direction = 0; // 切换到渐亮
                    }
                }
            }

            // 输出LED状态
            // LED_SET(breath_led_on);  // 假设这是控制LED的函数
            if (breath_led_on) {
                // LED_CHARGING_PIN = LED_ON;
                LED_RED_ON();
            } else {
                // LED_CHARGING_PIN = LED_OFF;
                LED_RED_OFF();
            }
        }

        T3IF = 0;
    }

    __asm;
    swapar _statusbuf;
    movra _PFLAG;
    swapr _abuf;
    swapar _abuf;
    __endasm;
}

/**************************** end of file *********************************************/
