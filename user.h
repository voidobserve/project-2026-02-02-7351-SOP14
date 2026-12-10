// encoding UTF-8
/******************************************************************************
;  *       @型号                 : MC32P7351
;  *       @创建日期             : 2022.12.16
;  *       @公司/作者            : sinomcu.com-FAE
;  *       @晟矽微技术支持       : 2048615934
;  *       @晟矽微官网           : http://www.sinomcu.com/
;  *       @版权                 : 2022 sinomcu.com公司版权所有.
;  *---------------------- 摘要描述 ---------------------------------
;  * 全工程唯一的公共头文件：定长类型、全部常量/魔数宏、全局变量的 extern 声明。
;  * 本文件不放任何变量定义——变量定义集中写在 MC32P7351.c 开头的“全局变量”区，
;  * 这样头文件被多个 .c 包含时也不会重复定义。
;  * 原工程用宏给出的定长类型，这里改成等价的 typedef（该工具链没有可用的 stdint.h）。
******************************************************************************/
#ifndef USER
#define USER
#include "mc32-common.h"
#include "MC32P7351.h"

/* ===================================================
 * 定长类型
 * 8 位核：int = 16 位、long = 32 位，与工程里原有的旧类型别名一一对应。
 * =================================================== */
typedef unsigned char uint8_t;  /* 8 位无符号 */
typedef unsigned int uint16_t;  /* 16 位无符号 */
typedef unsigned long uint32_t; /* 32 位无符号 */

/* ===================================================
 * 位操作常量
 * =================================================== */
#define DEF_SET_BIT0 0x01
#define DEF_SET_BIT1 0x02
#define DEF_SET_BIT2 0x04
#define DEF_SET_BIT3 0x08
#define DEF_SET_BIT4 0x10
#define DEF_SET_BIT5 0x20
#define DEF_SET_BIT6 0x40
#define DEF_SET_BIT7 0x80

#define DEF_CLR_BIT0 0xFE
#define DEF_CLR_BIT1 0xFD
#define DEF_CLR_BIT2 0xFB
#define DEF_CLR_BIT3 0xF7
#define DEF_CLR_BIT4 0xEF
#define DEF_CLR_BIT5 0xDF
#define DEF_CLR_BIT6 0xBF
#define DEF_CLR_BIT7 0x7F

/* ===================================================
 * 芯片 / 仿真板选择（当前：真实 7351）
 * USE_7351_CHIP  ：真实 7351，ADC 结果不做补偿（当前配置）
 * USE_7361_CHIP  ：用 7361 芯片调试，ADC 结果补偿 +14
 * USE_7361_BOARD ：用 7361 仿真板调试，ADC 结果补偿 +193
 * =================================================== */
#define USE_7351_CHIP

/* ===================================================
 * 时基与主循环节拍
 * T3 中断：FCPU(8MHz) / 32 = 250kHz → 25 个计数溢出一次 = 100us（见 T3_COUNT_1MS）；
 * 所有“多少 ms”的计时都从这 100us 节拍分频累加，节拍整体偏快/偏慢先查配置字 FCPUS，
 * 不要改这里的分频。
 * =================================================== */
#define TICK_1MS_DIV            (10)  /* T3 中断 100us × 10 = 1ms：中断里每 10 次进 1ms 逻辑 */
#define KEY_SCAN_PERIOD_MS      (10)  /* 按键扫描周期：10 × 1ms = 10ms，ISR 按此节拍调 key_scan() */
#define DELAY_LOOP_COUNT_PER_MS (572) /* delay_ms 内层空循环次数：FCPU = 8MHz 实测约 1ms */

/* ===================================================
 * ADC 配置
 * 内部 3V 参考、12 位结果（0 ~ ADC_FULL_SCALE）；P00 测充电口（1/2 分压）、P02 测电池分压。
 * ADCR0：0x0A = 0b0000_1010 → 12 位精度、不启动转换、暂不使能 ADC（ADEN 在 adc_init() 最后单独打开）
 * ADCR1：0xE1 → 采样时钟 125kHz（最高精度）+ 内部 3V 参考电压
 * ADCR2：0xFF → ADC 采样时间 15 个 ADC 时钟（原厂例程值，改小会牺牲精度）
 * =================================================== */
#define ADC_CR0_INIT (0x0A)
#define ADC_CR1_INIT (0xE1)
#define ADC_CR2_INIT (0xFF)

#define ADC_CHANNEL_SELECT_MASK  (0x0F)                             /* ADCR0 通道选择位掩码（bit7~bit4） */
#define ADC_CHANNEL_SELECT_SHIFT (4)                                /* 通道选择位的起始位号 */
#define ADC_CHANNEL_AN0_BITS     (0x00 << ADC_CHANNEL_SELECT_SHIFT) /* AN0 = P00：充电口电压（1/2 分压） */
#define ADC_CHANNEL_AN1_BITS     (0x01 << ADC_CHANNEL_SELECT_SHIFT) /* AN1 = P02：电池分压 */

#define ADC_CHANNEL_SWITCH_DELAY_MS (1)    /* 切换通道后等 ADC 稳定的时间，单位 ms（不够会读到上一通道的残留） */
#define ADC_OVERSAMPLE_COUNT        (20)   /* 单次读数采 20 个样本 */
#define ADC_OVERSAMPLE_SKIP_COUNT   (2)    /* 丢掉切换通道后的前 2 个样本（通道切换后的头两次不稳） */
#define ADC_OVERSAMPLE_AVG_SHIFT    (4)    /* 20 - 2(丢弃) - 2(最大最小各去 1) = 16 个有效样本，求和后右移 4 位取平均 */
#define ADC_FULL_SCALE              (4095) /* 12 位满量程 */
#define ADC_SCAN_COUNT              (10)   /* 每轮扫描采 10 次，用“10 次里 8 次满足”的方式确认状态 */

/* ===================================================
 * 电池 / 充电检测阈值
 * 电池分压：1M 上拉 + 470K 下拉 → 分压系数 470K / (470K + 1M) ≈ 0.3197；
 * 12 位、内部 3V 参考下 1 个 ad 值 ≈ 2.29mV 电池电压。
 * =================================================== */
#define ADCDETECT_CHARING_THRESHOLD 2048 /* 充电口电压 ad 阈值：≥ 认为插了充电器，< 认为拔出 */

#define BAT_FIX_VAL (1773 / 1000) /* 电池电压修正系数（原工程保留；定义后走下面第一组满电阈值） */

#ifdef BAT_FIX_VAL
// #define ADCDETECT_BAT_FULL (3720) //  (3720--对应8.52V)
// #define ADCDETECT_BAT_FULL (3666) //  (3666--对应8.4V,但是实际测得在8.51-8.52V才停止)
// #define ADCDETECT_BAT_FULL (3613) // 计算得出是8.27V， 是在3666的基础上减去一定值（补偿）,实际测得是8.36V
// #define ADCDETECT_BAT_FULL (3626) //  实际测试是8.37
// #define ADCDETECT_BAT_FULL (3639) //  实际测试是8.39V
#define ADCDETECT_BAT_FULL (3642) //  计算是8.34V, 实际测试是8.40 V
// #define ADCDETECT_BAT_FULL (3644) //  实际测试是8.41V
// #define ADCDETECT_BAT_FULL (3647) //  实际测试是 8.41V
#define ADCDETECT_BAT_NULL_EX   (280)  /* 空电池判断的附加量：ad ≥ 满电 + 该值 认为没装电池 */
#define ADCDETECT_BAT_WILL_FULL (3472) // (1958) 电池“将要满电”的 ad 值，用于判快充段
#define ADCVAL_REF_BAT_6_0_V    (2618) // (1477) 6.0V 参考 ad 值

#else

#define ADCDETECT_BAT_FULL      (2098)
// #define ADCDETECT_BAT_FULL (2083)	   // 充电时，检测电池是否充满电的adc值 充电时电池电压+压差==8.40V,实际充到电池实际的电压在8.24V认为满电
// #define ADCDETECT_BAT_FULL (2112)	   // 充电时，检测电池是否充满电的adc值 8.58V (8.42还未检测充满，用电源来模拟--是在8.6V左右检测到充满)
// #define ADCDETECT_BAT_FULL (2075)	   // 充电时，检测电池是否充满电的adc值 8.44V（直接用分压系数来算是8.427845），实际是充到8.28V后，认为满电
#define ADCDETECT_BAT_WILL_FULL (1958) // 电池将要满电的adc值
// #define ADCDETECT_BAT_EMPTY 1352	   // 电池为空，那么充电时只有充电的电压（5.5V电池电压）

// #define ADCVAL_REF_BAT_6_7_V 1647 // 电池电压6.7V对应的ad值
// #define ADCVAL_REF_BAT_6_4_V 1573 // 电池电压6.4V对应的ad值
// #define ADCVAL_REF_BAT_6_5_V 1597 // 电池电压6.5V对应的ad值
// #define ADCVAL_REF_BAT_5_7_V 1403 // 电池电压5.7V对应的ad值 （实际是5.52V左右，电池保护板先断开了，实际上还没有检测到这个值就保护了）
#define ADCVAL_REF_BAT_6_0_V    1477   // 电池电压6.0V对应的ad值

#endif

// #define ONE_CYCLE_TIME_MS 89 // 一次主循环的耗时，单位：ms

/* ===================================================
 * 低电量 / 低压关机判定
 * =================================================== */
// 分压系数：470K / (470K + 1M)
// #define LOW_BATTERY_AD_VAL (3055) // 低电量对应的ad值 (3055,对应7V)
// #define LOW_BATTERY_AD_VAL (2837) // 低电量对应的ad值 (2837,对应6.5V)
// #define LOW_BATTERY_AD_VAL (2985) // 低电量对应的ad值 (2985,对应6.84V)
#define LOW_BATTERY_AD_VAL (2837) /* 低电量报警阈值：对应 6.5V（实测） */
// #define LOW_BATTERY_AD_VAL (2794) // 低电量对应的ad值 (2794,对应6.4V)

// #define SHUT_DOWN_AD_VAL (2794) // 关机电压对应的ad值(2794,对应6.4V，实际测试是在6.45~6.46V左右关机)
// #define SHUT_DOWN_AD_VAL (2750) // 关机电压对应的ad值(2750,对应6.3V)
#define SHUT_DOWN_AD_VAL (2707) /* 低压关机阈值：对应 6.2V（实测） */

#define OPEN_BLANK_MS          (3000) /* 开机后先屏蔽低压关机/低电报警的时间，单位 ms（躲开开机瞬间的负载压降） */
#define SHUT_DOWN_CONFIRM_MS   (3000) /* 低于关机阈值需连续确认的时间，单位 ms */
#define LOW_BATTERY_CONFIRM_MS (5000) /* 低于低电阈值需连续确认的时间，单位 ms（防瞬间压降误报） */

/* ===================================================
 * 充电相关配置
 * =================================================== */
// #define TMP_BAT_VAL_FIX 55 // 额外固定增益

/*
	充电时电池电压 ad 与未充电时电池电压 ad 的差值（ADC_BAT_DIFF_VAL 的标定说明）：
	检测电池电压 1M上拉、470K下拉，分压系数 == 470K / (470K + 1M) ≈ 0.31972789115646；
	内部 3V 参考、12 位精度（0~4096）时，1 单位 ad 值 ≈ 0.0022907663 V 电池电压。
*/
// #define ADC_BAT_DIFF_VAL (55) // 测得充电时 xxA
// #define ADC_BAT_DIFF_VAL (65) //
// #define ADC_BAT_DIFF_VAL (75) //

#define ADC_BAT_DIFF_VAL (100) //
// #define ADC_BAT_DIFF_VAL (105) //
// #define ADC_BAT_DIFF_VAL (110) // 1.0-1.3AX

// #define ADC_BAT_DIFF_VAL (120) //
// #define ADC_BAT_DIFF_VAL (130) //
#define WAIT_CIRCUIT_STABLIZE_TIMES (5) // 等待电路稳定时间,单位:ms
// #define WAIT_CIRCUIT_STABLIZE_TIMES (10) // 等待电路稳定时间

// 旧的“按电压查表加固定补偿”方案已废弃，补偿量改由 CHARGE_COMP_ADD_* 宏给出：
// 6.5V→+37、7.0V→+27、7.3V→+16、7.6V→+0（表内值都以 TMP_BAT_VAL_FIX = 55 为基准）

/* 电池状态确认（每轮 ADC_SCAN_COUNT 次采样做一次“几次里几次”的判定） */
#define BATTERY_FILTER_COUNT      (8)   /* 一轮 10 次采样里至少 8 次满足才确认（约 38ms 的窗口） */
#define OVER_CHARGE_FILTER_COUNT  (8)   /* 连续 8 次判到“过充保护电压”→ 认为已充满（不必再等满电确认） */
#define NEED_CHARGE_FILTER_COUNT  (8)   /* 连续 8 次判到“需要快充”→ 置 is_battery_need_charge */
#define FULL_CHARGE_CONFIRM_COUNT (100) /* 满电后再连续确认的次数：100 × 主循环约 55ms ≈ 5.5s */
/* 充电累计 3h07min 后判“接近充满”：关呼吸灯、绿灯常亮（实测满充时长，别随便改小） */
#define CHARGE_FULL_DISPLAY_MS ((uint32_t)3 * 60 * 60 * 1000 + (uint32_t)7 * 60 * 1000)

/* ===================================================
 * 充电电流标定（原 main() 里的经验值）
 * 目标：恒流充电 1.1A 左右。做法是把电池 ad 值折算成“充电时电池两侧电压”的等效 ad：
 *   压差 = 203 - (充电时的电池电压ad值 * 122 / 1000)
 *   （两点拟合：7.8V/1917ad → 压差 -30，6.8V/1671ad → 压差 0，斜率约 -0.122，截距约 203）
 * 低压段直接加固定补偿量，高压段按斜率减补偿量，8.3V 以上再额外减一档（降低充电电流）。
 * 实测 ad：6.5V → 2837、7.0V → 3056、7.3V → 3188、7.6V → 3326、8.3V → 3623
 * =================================================== */
#define CHARGE_COMP_ADC_6_5V         (2837) /* 电池电压 6.5V 对应的 ad 值（实测） */
#define CHARGE_COMP_ADC_7_0V         (3056) /* 电池电压 7.0V 对应的 ad 值（实测） */
#define CHARGE_COMP_ADC_7_3V         (3188) /* 电池电压 7.3V 对应的 ad 值（实测） */
#define CHARGE_COMP_ADC_7_6V         (3326) /* 电池电压 7.6V 对应的 ad 值（实测） */
#define CHARGE_COMP_ADC_8_3V         (3623) /* 电池电压 8.3V 对应的 ad 值：达到后要降低充电电流 */
#define CHARGE_COMP_ADD_6_5V         (310)  /* ≤6.5V 段的压差补偿量（经验值） */
#define CHARGE_COMP_ADD_7_0V         (290)  /* ≤7.0V 段的压差补偿量（原注释 250 对应 0.8~0.9A，现用 290） */
#define CHARGE_COMP_ADD_7_3V         (250)  /* ≤7.3V 段的压差补偿量（原注释 120 对应 1.05A） */
#define CHARGE_COMP_ADD_7_6V         (200)  /* ≤7.6V 段的压差补偿量 */
#define CHARGE_COMP_SLOPE_NUM        (157)  /* 高压段压差斜率分母 1000 的分子：k = -157/1000（实测标定） */
#define CHARGE_COMP_SLOPE_DEN        (1000) /* 高压段压差斜率的分母 */
#define CHARGE_COMP_OFFSET           (522)  /* 高压段拟合直线的截距项（对应 y = kx + b 里的 b 的换算值） */
#define CHARGE_COMP_MIN_VALUE        (2)    /* 压差补偿量下限：减到 2 就不再减（保留保底充电电流） */
#define CHARGE_COMP_REDUCE_ITER      (50)   /* 常规段把补偿量往下修的循环次数（每循环减 1） */
#define CHARGE_COMP_REDUCE_ITER_HIGH (260)  /* 8.3V 以上再额外减的循环次数（把充电电流降到 800mA 附近） */

/* ===================================================
 * 升压 PWM 调节（充电时写 T2DATA）
 * 升压公式 Vo = Vi / (1 - D)，D = T2DATA / (T2LOAD + 1)：
 *   T2DATA = (T2LOAD + 1) - (充电口ad * (T2LOAD + 1) * 分压换算) / 电池等效ad
 * 分压换算：充电口 ad 与电池 ad 量纲不同，理论折算比值 = 2 * 220/1220 = 22/61 ≈ 0.3607；
 *   实测标定后代码用 CHARGE_PWM_DIV_NUM / CHARGE_PWM_DIV_DEN = 94/147 ≈ 0.6395。
 *   两个比值不可互换，换板重新标定时只改这一对宏。
 * =================================================== */
#define CHARGE_PWM_DIV_NUM         (94)   /* 升压公式分压换算分子 */
#define CHARGE_PWM_DIV_DEN         (147)  /* 升压公式分压换算分母 */
#define CHARGE_PWM_FILTER_LEN      (8)    /* 目标占空比滑动滤波窗口长度（取 2 的幂） */
#define CHARGE_PWM_FILTER_MASK     (0x07) /* 窗口下标掩码 = CHARGE_PWM_FILTER_LEN - 1 */
#define CHARGE_PWM_FILTER_SHIFT    (3)    /* 8 个样本求和后右移 3 位 = 除以 8 */
#define CHARGE_PWM_FAST_STEP_LIMIT (2)    /* 目标值与当前值相差超过 2 时快速跟随（防止电流突变） */
#define CHARGE_PWM_ADJUST_INTERVAL (10)   /* 差值小于等于 2 时，每 10 次主循环才走 1 步（慢速调节） */

/* ===================================================
 * 机械按键
 * 检测开关/模式按键的引脚：高电平 = 按下（P11 内部下拉，外部无阻容，软件消抖）
 * =================================================== */
// 定义按键对应的键值(id)
enum
{
    KEY_ID_NONE = 0,
    KEY_ID_MODE,
    // KEY_ID_HEAT,
};

/* 按键事件：写入 key_event，key_event_process() 取走后清零 */
enum
{
    KEY_EVENT_NONE = 0, /* 无事件 */
    // KEY_EVENT_HEAT_PRESS,  /* 加热键短按（未使用） */
    KEY_EVENT_MODE_PRESS, /* 开关/模式键短按（松手时触发） */
    KEY_EVENT_MODE_HOLD,  /* 开关/模式键长按（到 KEY_LONG_TICKS 触发） */
};

// 检测开关与模式按键的引脚
#define KEY_MODE_PIN P11D
// 检测加热的引脚
// #define KEY_HEAT_PIN P11D

// 如果只消抖2次，会过滤不掉抖动
#define KEY_FILTER_TIMES (3) /* 消抖次数：3 × KEY_SCAN_PERIOD_MS(10ms) = 30ms */

#define KEY_LONG_TICKS        (96) /* 长按判定拍数（96+4 拍 ≈ 1.00s；须 > WAKE_KEY_PRESET_TICKS） */
#define WAKE_KEY_PRESET_TICKS (60) /* 低功耗被按键唤醒时预置的按住拍数（抵扣 WDT 约 1s 的唤醒等待） */

#define PENDING_PRESS_MAX_COUNT (5) /* 换向死区内最多排队 5 次短按（1s 死区里人手最多按 3~4 下） */

/* ===================================================
 * LED / 加热相关配置
 * =================================================== */
// 驱动指示灯的引脚定义
#define LED_RED_PIN   P14D // 红灯
#define LED_GREEN_PIN P04D // 绿灯

#define CONTROL_HEAT_PIN P12D // 驱动控制加热的引脚
#define LED_ON           0    // LED点亮时，对应的驱动电平
#define LED_OFF          1    // LED熄灭时，对应的驱动电平

#define LED_RED_ON()                                                                                                   \
    {                                                                                                                  \
        do {                                                                                                           \
            LED_RED_PIN = LED_ON;                                                                                      \
        } while (0);                                                                                                   \
    }
#define LED_RED_OFF()                                                                                                  \
    {                                                                                                                  \
        do {                                                                                                           \
            LED_RED_PIN = LED_OFF;                                                                                     \
        } while (0);                                                                                                   \
    }
#define LED_GREEN_ON()                                                                                                 \
    {                                                                                                                  \
        do {                                                                                                           \
            LED_GREEN_PIN = LED_ON;                                                                                    \
        } while (0);                                                                                                   \
    }
#define LED_GREEN_OFF()                                                                                                \
    {                                                                                                                  \
        do {                                                                                                           \
            LED_GREEN_PIN = LED_OFF;                                                                                   \
        } while (0);                                                                                                   \
    }

/*实际测得给高电平为加热*/
#define HEATING_ON()                                                                                                   \
    {                                                                                                                  \
        do {                                                                                                           \
            CONTROL_HEAT_PIN = 1;                                                                                      \
        } while (0);                                                                                                   \
    }
#define HEATING_OFF()                                                                                                  \
    {                                                                                                                  \
        do {                                                                                                           \
            CONTROL_HEAT_PIN = 0;                                                                                      \
        } while (0);                                                                                                   \
    }

/* 电池 / 低电提示闪灯 */
#define BATTERY_MISSING_BLINK_MS     (500) /* 电池未装时红灯 1Hz 闪烁的半周期，单位 ms */
#define LOW_BATTERY_BLINK_LOOP_COUNT (20)  /* 低电报警：红灯亮/灭各循环的次数 */
#define LOW_BATTERY_BLINK_STEP_MS    (10)  /* 低电报警闪灯每步延时，单位 ms（20 × 10 = 200ms 一个半周期） */

// 定义adc检测的引脚，用在adc切换检测引脚
enum
{
    ADC_PIN_P00_AN0 = 1, // 检测是否有充电的电压
    ADC_PIN_P02_AN1,     // 检测电池分压后的电压的引脚
};

// 挡位（1/2/3 挡，功能和原程序一致）
enum
{
    GEAR_1 = 1,
    GEAR_2,
    GEAR_3,
};

// 定义按键的状态
enum
{
    KEY_NONE = 0,
    KEY_HEAT_PRESS,   // 控制加热的按键按下
    KEY_CHANGE_PRESS, // 控制模式的按键按下
    KEY_POWER_PRESS,  // 电源按键按下
};

/* ===================================================
 * RAM 清零
 * =================================================== */
#define RAM_CLEAR_END_ADDR (0xFF) /* 清 0x00~0xFF 共 256 字节；循环只到 0xFE，0xFF 再单独写一次 */

/* ===================================================
 * IO / 定时器 / PWM 初值（system_init() 里写寄存器）
 * 电机 PWM：T0/T1 时钟源 FCPU、2 分频，重载 172 → 约 23.3kHz（FCPU = 8MHz）
 * 充电升压 PWM：T2 时钟源 FTMR（FHOSC / 2），周期值 209
 * =================================================== */
#define MOTOR_PWM_PERIOD     ((uint8_t)(172 - 1)) /* T0LOAD/T1LOAD：重载值 172-1，占空比 = TxDATA / TxLOAD */
#define MOTOR_PWM_FULL_DUTY  (255)                /* T0DATA/T1DATA 初值：100% 占空比（必须大于重载值） */
#define MOTOR_PWM_T0CR_INIT  (0x81)               /* T0CR：使能 T0、时钟源 FCPU、2 分频 */
#define MOTOR_PWM_T1CR_INIT  (0x81)               /* T1CR：使能 T1、时钟源 FCPU、2 分频 */
#define CHARGE_PWM_PERIOD    (209)                /* T2LOAD：升压 PWM 周期值，占空比 = T2DATA / (T2LOAD + 1) */
#define CHARGE_PWM_BOOT_DUTY (100)                /* 上电测“电池是否装好”时先给的升压占空比 */
#define T3_COUNT_1MS         (25 - 1)             /* T3LOAD：250kHz 下 25 次计数 = 100us 中断一次（重载 25-1） */
#define T3_CR_INIT           (0x85)               /* T3CR：使能 T3、时钟源 FCPU、32 分频 */
#define DRVCR_INIT           (0x80)               /* DRVCR：0x80 → 普通驱动能力 */
#define IO_PORT_INIT_VALUE   (0x01 << 4)          /* IOP0/IOP1 初值：bit4=1 → 对应 LED 灭（LED 低电平点亮） */
#define IO_DIR_P0_INIT       (0x3F)               /* OEP0：1 = 输出；P0 只用到 P00~P05 */
#define IO_DIR_P1_INIT       (0xFF)               /* OEP1：8 位全输出 */

/* ===================================================
 * 充电指示灯呼吸效果
 * 中断里跑 100us 一拍的软件 PWM，计满 PWM_MAX_LEVEL 为 10ms 周期；
 * 每 BREATH_PERIOD 拍（= 20ms）改变一次亮度，形成呼吸效果。
 * =================================================== */
#define PWM_MAX_LEVEL 100 /* PWM等级数（亮度级别），也是软件 PWM 的周期计数上限 */
#define BREATH_PERIOD 200 /* 呼吸步进周期（单位：100us 中断拍）= 20ms 改变一次亮度 */

/* ===================================================
 * 换向延时 / 运行计时
 * 换向：先关两路 PWM，等 1s 让电机放电，再由中断打开另一路；
 * 换向期间来的按键事件排队等待，不会把状态机打断（原程序“假关机”的根因）
 * =================================================== */
#define DIR_SWITCH_DELAY_MS (1000)                     /* 换向死区（两路 PWM 都关、等电机放电），单位 ms */
#define AUTO_TURN_DIR_MS    ((uint32_t)60 * 1000)      /* 运行中每 60s 自动换向一次，单位 ms */
#define AUTO_SHUTDOWN_MS    ((uint32_t)15 * 60 * 1000) /* 单次开机最长 15min，到点自动关机，单位 ms */

/* ===================================================
 * 标志位容器
 * bit_flag 是“一个字节 + 8 个位域”的联合，用来把 8 个布尔状态压进 1 个 RAM 字节。
 * 位域读改写不是原子的，凡是中断和主循环都会改的标志位，读改写要走临界区。
 * =================================================== */
typedef union
{
    unsigned char byte;
    struct
    {
        uint8_t bit0 : 1;
        uint8_t bit1 : 1;
        uint8_t bit2 : 1;
        uint8_t bit3 : 1;
        uint8_t bit4 : 1;
        uint8_t bit5 : 1;
        uint8_t bit6 : 1;
        uint8_t bit7 : 1;
    } bits;
} bit_flag;

/* 系统状态位（system_flags） */
#define is_device_open system_flags.bits.bit0 /* 设备是否开机：0 = 未开机，1 = 开机 */
// #define is_heating system_flags.bits.bit1            // 加热是否工作（未使用）
#define is_charging system_flags.bits.bit2 /* 是否处于充电状态（插着充电器） */
// #define is_motor_direction system_flags.bits.bit3    // 正转/反转（未使用，方向在 motor_flags 里）
#define is_battery_need_charge system_flags.bits.bit4 /* 电池是否需要充电（决定充电电流档位） */
#define is_battery_full        system_flags.bits.bit5 /* 电池是否满电 */
#define is_battery_nearly_full system_flags.bits.bit7 /* 是否已充电 3h07min（关闭呼吸灯、常亮绿灯） */

/* 电机方向 / 按键门槛位（motor_flags） */
#define is_motor_reverse     motor_flags.bits.bit0 /* 电机当前方向：0 = 正转(PWM0/P16)，1 = 反转(PWM1/P17) */
#define motor_target_reverse motor_flags.bits.bit1 /* 换向倒计时结束后要打开的方向（0 = 正转，1 = 反转） */
#define is_low_battery       motor_flags.bits.bit2 /* 是否检测到低电量（主循环闪灯提示） */
#define is_key_released      motor_flags.bits.bit3 /* 是否见过按键松开（防止 P11 一直为高时误开机） */

/* 低电 / 关机位（power_flags） */
#define is_breath_disabled  power_flags.bits.bit0 /* 是否关闭充电时的呼吸灯 */
#define maybe_low_battery   power_flags.bits.bit2 /* 可能低电量（等 ISR 连续确认） */
#define maybe_need_shutdown power_flags.bits.bit3 /* 可能需要关机（等 ISR 连续确认） */
#define is_shutdown_needed  power_flags.bits.bit4 /* 已确认需要低压关机（由主循环执行） */
#define is_battery_missing  power_flags.bits.bit7 /* 是否检测到没装电池（上电红灯 1Hz 闪烁） */

/* ===================================================
 * 全局变量（extern 声明）
 * 变量定义全部在 MC32P7351.c 开头的“全局变量”区：
 * 头文件只声明，多个 .c 包含本文件时不会重复定义。
 * 注释写清 单位 / 用途 / 谁写谁读。
 * =================================================== */

/* ---------------- 按键 ---------------- */
extern volatile uint8_t key_event;   /* 按键事件（KEY_EVENT_*）：key_scan()(T3 ISR) 写，key_event_process() 读后清 */
extern volatile uint8_t key_last_id; /* 上一次消抖确认的键值（KEY_ID_*）：key_scan() 读写；key_wake_state_init() 预置 */
extern volatile uint8_t key_debounce_id;    /* 消抖中的候选键值（KEY_ID_*）：key_scan() 读写 */
extern volatile uint8_t key_debounce_count; /* 消抖计数（单位：10ms 扫描拍）：key_scan() 读写，到 KEY_FILTER_TIMES 才认 */
extern volatile uint8_t key_hold_count;     /* 按住时长（单位：10ms 拍）：key_scan() 累加，key_wake_state_init() 预置 */
extern volatile uint8_t key_hold_fired;     /* 本次按下是否已发过长按事件：key_scan() 读写，松开时清 0 */
extern volatile uint16_t motor_dir_delay_ms; /* 换向死区倒计时（单位：ms，0 = 不在换向）：主循环写、T3 ISR 递减 */
extern volatile uint8_t pending_key_event;   /* 换向期间排队的长按事件（最多 1 个）：key_event_process() 读写 */
/* 换向期间排队的短按次数（上限 PENDING_PRESS_MAX_COUNT）：key_event_process() 读写 */
extern volatile uint8_t pending_press_count;
extern volatile uint8_t gear_index; /* 当前挡位（GEAR_1~GEAR_3）：key_event_process() 写，device_power_on() 复位 */

/* ---------------- ADC / 计时 ---------------- */
extern volatile uint8_t i;          /* 通用循环计数（多处 for 循环共用，保留原名） */
extern volatile uint16_t adc_value; /* 最近一次 ADC 读数（0 ~ ADC_FULL_SCALE）：adc_read_value() 返回后由调用者写入 */
/* 距上次换向的计时（单位：ms）：T3 ISR 累加，motor_turn_scan_process() 清零 */
extern volatile uint32_t turn_dir_elapsed_ms;
extern volatile uint32_t run_elapsed_ms; /* 开机总时长（单位：ms）：T3 ISR 累加，auto_shutdown_scan_process() 判 15min */
/* 电池分压电压的 ADC 值：battery_scan_process() 每轮取第 1 个样本，main() 读 */
extern volatile uint32_t battery_adc_value;
extern volatile uint16_t charger_adc_value; /* 充电口电压的 ADC 值（滑动平均）：battery_scan_process() 写，main() 读 */
extern volatile uint32_t charge_pwm_max_value; /* 升压 PWM 最大占空比寄存器值（= CHARGE_PWM_PERIOD + 1）：main() 刷新 */
extern volatile uint16_t charge_pwm_last_value;   /* 上一次写入 T2DATA 的占空比值：main() 读写 */
extern volatile uint16_t charge_pwm_target_value; /* 由电池/充电口电压算出的目标占空比：main() 计算、滤波、限幅 */
extern volatile uint16_t charge_pwm_history[CHARGE_PWM_FILTER_LEN]; /* 目标占空比的滑动滤波窗口：main() 读写 */
extern volatile uint8_t charge_pwm_history_index;                   /* 滤波窗口下标：main() 读写 */
extern volatile uint16_t battery_comp_adc_value; /* 电池 ADC 值 + 压差补偿后的值：main() 写，参与升压公式 */
extern volatile uint8_t over_charge_count;       /* 连续判到过充保护电压的次数：battery_scan_process() 读写 */
extern volatile uint8_t full_charge_count;       /* 判到满电后的连续确认次数：battery_scan_process() 读写 */
extern volatile uint32_t charge_elapsed_ms; /* 充电累计时长（单位：ms）：T3 ISR 累加，battery_scan_process() 判 3h07min */

/* ---------------- 中断服务程序保存的寄存器 ---------------- */
/* 名字必须保持 abuf/statusbuf：timer3_isr() 里的 __asm 直接引用 _abuf/_statusbuf */
extern uint8_t abuf;      /* 中断入口保存的累加器 A（汇编符号 _abuf） */
extern uint8_t statusbuf; /* 中断入口保存的状态寄存器 PFLAG（汇编符号 _statusbuf） */

/* ---------------- 标志位容器 ---------------- */
extern volatile bit_flag system_flags; /* 系统开关/充电状态位（is_device_open 等） */
extern volatile bit_flag motor_flags;  /* 电机方向/按键松开门槛位（is_motor_reverse 等） */
extern volatile bit_flag power_flags;  /* 低电/关机状态位（maybe_low_battery 等） */

/* ===================================================
 * 临界区：8 位核读写“会被中断改写的 >8 位变量”时必须关中断，
 * 否则可能读到半新半旧的值（例如 uint32_t 计数器跨字节更新时被 1ms 中断打断）
 * 只在主循环里用，不要在中断函数里用；不要嵌套
 * =================================================== */
#define SYS_ENTER_CRITICAL_SECTION()                                                                                   \
    do {                                                                                                               \
        GIE = 0;                                                                                                       \
    } while (0)
#define SYS_EXIT_CRITICAL_SECTION()                                                                                    \
    do {                                                                                                               \
        GIE = 1;                                                                                                       \
    } while (0)

/* ===================================================
 * 函数声明
 * =================================================== */
void delay_ms(uint16_t xms); /* 毫秒级阻塞延时，只在主循环里用 */

#endif
/**************************** end of file *********************************************/
