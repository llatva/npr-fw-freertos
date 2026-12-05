#include <stdint.h>
#include "stm32l432xx.h"

#define APP_BASE_ADDR             0x08002000UL
#define APP_FLASH_LIMIT_ADDR      0x0803F800UL
#define SYS_DFU_ROM_BASE_ADDR     0x1FFF0000UL

#define SRAM_START_ADDR           0x20000000UL
#define SRAM_END_ADDR             0x20010000UL

/* DFU force input: pull PA15 low during reset to force ROM DFU mode. */
#define DFU_BUTTON_PORT           GPIOA
#define DFU_BUTTON_PIN            15u
#define DFU_BUTTON_ACTIVE_LOW     1u

/* Status LED: PB1 (same board LED used by application). */
#define DFU_LED_PORT              GPIOB
#define DFU_LED_PIN               1u

typedef void (*entry_fn_t)(void);

static uint32_t flash_read_u32(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

static void irq_quiesce(void)
{
    uint32_t i;

    __disable_irq();

    for (i = 0u; i < 8u; ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFUL;
        NVIC->ICPR[i] = 0xFFFFFFFFUL;
    }

    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;
}

static int is_valid_stack_pointer(uint32_t sp)
{
    if ((sp < SRAM_START_ADDR) || (sp > SRAM_END_ADDR)) {
        return 0;
    }

    if ((sp & 0x3u) != 0u) {
        return 0;
    }

    return 1;
}

static int is_valid_reset_pointer(uint32_t reset_addr)
{
    uint32_t reset_thumb = reset_addr & ~1u;

    if ((reset_addr & 1u) == 0u) {
        return 0;
    }

    if ((reset_thumb < APP_BASE_ADDR) || (reset_thumb >= APP_FLASH_LIMIT_ADDR)) {
        return 0;
    }

    return 1;
}

static int app_is_valid(void)
{
    uint32_t app_sp = flash_read_u32(APP_BASE_ADDR + 0u);
    uint32_t app_reset = flash_read_u32(APP_BASE_ADDR + 4u);

    if (!is_valid_stack_pointer(app_sp)) {
        return 0;
    }

    if (!is_valid_reset_pointer(app_reset)) {
        return 0;
    }

    return 1;
}

static void jump_to_vector_table(uint32_t vector_base)
{
    uint32_t new_msp = *(volatile uint32_t *)(vector_base + 0u);
    uint32_t reset_addr = *(volatile uint32_t *)(vector_base + 4u);
    entry_fn_t entry = (entry_fn_t)reset_addr;

    irq_quiesce();
    SCB->VTOR = vector_base;
    __DSB();
    __ISB();
    __set_MSP(new_msp);
    __enable_irq();
    __DSB();
    __ISB();
    entry();

    while (1) {
    }
}

static void dfu_button_init(void)
{
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOAEN;
    DFU_BUTTON_PORT->MODER &= ~(3u << (DFU_BUTTON_PIN * 2u));
    DFU_BUTTON_PORT->PUPDR &= ~(3u << (DFU_BUTTON_PIN * 2u));
    DFU_BUTTON_PORT->PUPDR |= (1u << (DFU_BUTTON_PIN * 2u));
}

static int dfu_button_pressed(void)
{
    uint32_t active_level = (DFU_BUTTON_ACTIVE_LOW == 1u) ? 0u : 1u;

    for (volatile uint32_t settle = 0u; settle < 20000u; ++settle) {
        __NOP();
    }

    return (((DFU_BUTTON_PORT->IDR >> DFU_BUTTON_PIN) & 1u) == active_level) ? 1 : 0;
}

static void dfu_led_init(void)
{
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOBEN;
    DFU_LED_PORT->MODER &= ~(3u << (DFU_LED_PIN * 2u));
    DFU_LED_PORT->MODER |= (1u << (DFU_LED_PIN * 2u));
    DFU_LED_PORT->OTYPER &= ~(1u << DFU_LED_PIN);
    DFU_LED_PORT->OSPEEDR &= ~(3u << (DFU_LED_PIN * 2u));
    DFU_LED_PORT->OSPEEDR |= (1u << (DFU_LED_PIN * 2u));
    DFU_LED_PORT->ODR &= ~(1u << DFU_LED_PIN);
}

static void dfu_led_set(int on)
{
    if (on) {
        DFU_LED_PORT->ODR |= (1u << DFU_LED_PIN);
    } else {
        DFU_LED_PORT->ODR &= ~(1u << DFU_LED_PIN);
    }
}

static void jump_to_system_dfu(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN;
    SYSCFG->MEMRMP = (SYSCFG->MEMRMP & ~SYSCFG_MEMRMP_MEM_MODE) | 0x1u;
    jump_to_vector_table(SYS_DFU_ROM_BASE_ADDR);
}

void Reset_Handler(void)
{
    dfu_led_init();
    dfu_button_init();

    if (app_is_valid() && !dfu_button_pressed()) {
        dfu_led_set(0);
        jump_to_vector_table(APP_BASE_ADDR);
    }

    dfu_led_set(1);
    jump_to_system_dfu();

    while (1) {
    }
}

__attribute__((section(".isr_vector"), used))
const uint32_t g_vector_table[] = {
    0x20010000UL,
    (uint32_t)Reset_Handler,
    0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
    0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
    0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
    0U, 0U, 0U,
};

int main(void)
{
    return 0;
}
