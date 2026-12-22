#include "gpio_s31.h"

#include "time_s31.h"
#include "timg_s31.h"

#define IO_MUX_BASE 0x20582000u
#define GPIO_BASE 0x20583000u

#define GPIO_OUT_W1TS (GPIO_BASE + 0x08u)
#define GPIO_OUT_W1TC (GPIO_BASE + 0x0cu)
#define GPIO_ENABLE_W1TS (GPIO_BASE + 0x38u)
#define GPIO_IN (GPIO_BASE + 0x64u)

#define GPIO_OUT1_W1TS (GPIO_BASE + 0x14u)
#define GPIO_OUT1_W1TC (GPIO_BASE + 0x18u)
#define GPIO_ENABLE1_W1TS (GPIO_BASE + 0x44u)
#define GPIO_IN1 (GPIO_BASE + 0x68u)

#define IO_MUX_MCU_SEL_S 12u
#define IO_MUX_MCU_SEL_V 0x7u
#define IO_MUX_FUN_IE (1u << 9)

/* GEN_GPIO 那一路的 CPU 中断号，与 main.c 里武装 TIMG 时用的是同一个 */
#define S31_TIMG_CPU_INT 16u

/* WS2812 位时序，单位是 80 MHz 周期数：位周期 100 周期 = 1.25 us */
#define WS_T0H 28u
#define WS_T1H 56u
#define WS_BIT 100u

static u32 gpio_reg_read(u32 reg)
{
    return *(volatile u32 *)reg;
}

static void gpio_reg_write(u32 reg, u32 value)
{
    *(volatile u32 *)reg = value;
}

void s31_gpio_out_init(u32 pin)
{
    u32 reg = IO_MUX_BASE + 4u * pin;
    u32 value = gpio_reg_read(reg);

    value &= ~(IO_MUX_MCU_SEL_V << IO_MUX_MCU_SEL_S);
    value |= 1u << IO_MUX_MCU_SEL_S; /* MCU_SEL = 1：引脚交给 GPIO 外设 */
    value |= IO_MUX_FUN_IE;          /* 输入使能：输出时也能回读引脚电平 */
    gpio_reg_write(reg, value);

    if (pin < 32u)
        gpio_reg_write(GPIO_ENABLE_W1TS, 1u << pin);
    else
        gpio_reg_write(GPIO_ENABLE1_W1TS, 1u << (pin - 32u));
}

void s31_gpio_set(u32 pin, int level)
{
    if (pin < 32u) {
        if (level)
            gpio_reg_write(GPIO_OUT_W1TS, 1u << pin);
        else
            gpio_reg_write(GPIO_OUT_W1TC, 1u << pin);
    } else {
        if (level)
            gpio_reg_write(GPIO_OUT1_W1TS, 1u << (pin - 32u));
        else
            gpio_reg_write(GPIO_OUT1_W1TC, 1u << (pin - 32u));
    }
}

u32 s31_gpio_get(u32 pin)
{
    u32 bits = (pin < 32u) ? gpio_reg_read(GPIO_IN) : gpio_reg_read(GPIO_IN1);

    if (pin < 32u)
        return (bits >> pin) & 1u;
    return (bits >> (pin - 32u)) & 1u;
}

/*
 * 位内时序不用"空转多少次"：编译器一换次数就变，周期数是硬件给的。
 * 也不用"相对延时"：GPIO 写走外设总线，实测单次要 22 周期，
 * 相对延时会把这段总线延迟叠加到每一位上（实测 178 周期/位，T0H 被拉到 0.63 us，
 * 超出"0"码 0.5 us 上限，灯珠可能判成"1"）。
 * 改成绝对周期排点：位起点 t0，拉高后等到 t0+H，拉低后等到 t0+100。
 * 位周期因此恒为 100 周期（1.25 us），只有高电平相位会被写延迟吃掉几个周期。
 */
static inline u32 ws_cyc(void)
{
    u32 v;

    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static inline void ws_spin_until(u32 deadline)
{
    while ((int)(ws_cyc() - deadline) < 0)
        ;
}

void s31_ws2812_send(u32 pin, const u32 *grb, u32 count)
{
    u32 set_reg = (pin < 32u) ? GPIO_OUT_W1TS : GPIO_OUT1_W1TS;
    u32 clr_reg = (pin < 32u) ? GPIO_OUT_W1TC : GPIO_OUT1_W1TC;
    u32 mask = (pin < 32u) ? (1u << pin) : (1u << (pin - 32u));
    u32 i;

    /* 帧内不允许被打断，否则那一位会被拉长成"1"或造成灯珠判位失败 */
    s31_clic_irq_mask(S31_TIMG_CPU_INT);

    for (i = 0; i < count; i++) {
        u32 value = grb[i];
        u32 b;

        for (b = 0; b < 24u; b++) {
            u32 bit = (value >> (23u - b)) & 1u;
            u32 t0 = ws_cyc();

            gpio_reg_write(set_reg, mask);
            ws_spin_until(t0 + (bit ? WS_T1H : WS_T0H));

            gpio_reg_write(clr_reg, mask);
            ws_spin_until(t0 + WS_BIT);
        }
    }

    s31_clic_irq_unmask(S31_TIMG_CPU_INT);

    /* 复位低电平至少 50 us，这里给 80 us 留余量 */
    s31_busy_wait_us(80u);
}
