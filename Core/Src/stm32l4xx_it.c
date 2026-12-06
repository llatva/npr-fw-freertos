/**
  ******************************************************************************
  * @file    stm32l4xx_it.c
  * @brief   Interrupt Service Routines
  ******************************************************************************
  * @attention
  *
  * NPR-70 FreeRTOS Port - Interrupt Handlers
  *
  ******************************************************************************
  */

#include "main.h"
#include "stm32l4xx_it.h"
#include "FreeRTOS.h"
#include "task.h"
#include "radio_core.h"

/******************************************************************************/
/*           Cortex-M4 Processor Interruption and Exception Handlers          */
/******************************************************************************/

/**
  * @brief This function handles Non maskable interrupt.
  */
void NMI_Handler(void)
{
  while (1)
  {
  }
}

/* Fault diagnostics: print the stacked registers on USART2 (polled, no interrupts) and halt. */
static void Fault_PutS(const char *str)
{
  while (*str) {
    while ((USART2->ISR & USART_ISR_TXE) == 0) { }
    USART2->TDR = (uint8_t)*str++;
  }
}

static void Fault_PutHex(const char *label, uint32_t v)
{
  char buf[11];
  Fault_PutS(label);
  for (int i = 0; i < 8; i++) {
    uint32_t n = (v >> (28 - 4 * i)) & 0xFU;
    buf[i] = (char)(n < 10 ? '0' + n : 'A' + n - 10);
  }
  buf[8] = '\r'; buf[9] = '\n'; buf[10] = 0;
  Fault_PutS(buf);
}

void Fault_Report(const uint32_t *stack)
{
  __disable_irq();
  Fault_PutS("\r\n*** FAULT ***\r\n");
  Fault_PutHex("PC   =", stack[6]);
  Fault_PutHex("LR   =", stack[5]);
  Fault_PutHex("SP   =", (uint32_t)stack);
  Fault_PutHex("CFSR =", SCB->CFSR);
  Fault_PutHex("HFSR =", SCB->HFSR);
  Fault_PutHex("BFAR =", SCB->BFAR);
  Fault_PutHex("MMFAR=", SCB->MMFAR);
  for (;;) { }
}

#define FAULT_HANDLER(name) \
  __attribute__((naked)) void name(void) { \
    __asm volatile ("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b Fault_Report\n"); \
  }

FAULT_HANDLER(HardFault_Handler)
FAULT_HANDLER(MemManage_Handler)
FAULT_HANDLER(BusFault_Handler)
FAULT_HANDLER(UsageFault_Handler)

/* Stall locator: TIM6 (HAL tick) runs at priority 4, above the FreeRTOS-maskable range, so it still
 * fires when a lower-priority interrupt storms or a task spins with the RTOS tick starved. If the
 * FreeRTOS tick count has not advanced for 1 s it reports where the CPU was and what is pending. */
void Stall_Check(const uint32_t *stack)
{
  static uint32_t ms = 0, last_os = 0xFFFFFFFFU;
  static uint8_t reports = 0;

  if (++ms < 1000U) { return; }
  ms = 0;
  if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) { return; }

  uint32_t os = (uint32_t)xTaskGetTickCount();   /* plain read: no priority assert, unlike the FromISR API */
  if (os != last_os) { last_os = os; reports = 0; return; }
  if (reports >= 3U) { return; }
  reports++;
  Fault_PutS("\r\n*** STALL: RTOS tick frozen ***\r\n");
  Fault_PutHex("PC     =", stack[6]);
  Fault_PutHex("LR     =", stack[5]);
  Fault_PutHex("xPSR   =", stack[7]);          /* low 9 bits != 0: interrupted an ISR */
  Fault_PutHex("ICSR   =", SCB->ICSR);
  Fault_PutHex("ISPR0  =", NVIC->ISPR[0]);
  Fault_PutHex("ISPR1  =", NVIC->ISPR[1]);
  Fault_PutHex("IABR0  =", NVIC->IABR[0]);
  Fault_PutHex("IABR1  =", NVIC->IABR[1]);
  Fault_PutHex("BASEPRI=", __get_BASEPRI());
}

extern void TIM6_HalTickIRQ(void);
__attribute__((naked)) void TIM6_DAC_IRQHandler(void)
{
  __asm volatile (
    "tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n"
    "push {r4, lr}\n bl Stall_Check\n bl TIM6_HalTickIRQ\n pop {r4, pc}\n");
}

/**
  * @brief This function handles Debug monitor.
  */
void DebugMon_Handler(void)
{
}

/******************************************************************************/
/* STM32L4xx Peripheral Interrupt Handlers                                    */
/* Add here the Interrupt Handlers for the used peripherals.                  */
/* For the available peripheral interrupt handler names,                      */
/* please refer to the startup file (startup_stm32l4xx.s).                    */
/******************************************************************************/

/**
  * @brief This function handles TIM2 global interrupt.
  */
void TIM2_IRQHandler(void)
{
  Radio_TimerIRQ();            /* CC1..CC4 = former mbed Timeouts (flags cleared there) */
  HAL_TIM_IRQHandler(&htim2);  /* update/overflow */
}

/**
  * @brief This function handles EXTI line3 interrupt (SI4463 radio).
  */
void EXTI3_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_3);
}

/**
  * @brief This function handles EXTI line[9:5] interrupts (W5500).
  */
void EXTI15_10_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_10);   /* FDD trigger (master FDD up) */
}

void EXTI9_5_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_8);
}

/**
  * @brief This function handles USART2 global interrupt.
  */
void USART2_IRQHandler(void)
{
  HAL_UART_IRQHandler(&huart2);
}
