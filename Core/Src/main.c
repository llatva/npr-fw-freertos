/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body for NPR-70 FreeRTOS port
  ******************************************************************************
  * @attention
  *
  * NPR-70 Modem Firmware - FreeRTOS Port
  * 
  * This is the main entry point for the NPR-70 modem firmware running on
  * FreeRTOS 11.3.0 with STM32 HAL drivers.
  *
  * Architecture:
  * - FreeRTOS tasks: Radio (RX dequeue), TDMA (radio housekeeping), Signaling, Ethernet,
  *   DHCP/ARP, SNMP, Telnet, Serial CLI, Watchdog, Monitor
  * - The Si4463 state machine runs in EXTI3/TIM2 interrupts (radio_core.c), SPI1 is owned by it
  * - Mutex-protected SPI3 bus (W5500 + external SRAM)
  * - Lock-free FIFOs radio <-> tasks, one queue (radio -> Ethernet)
  *
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include "event_groups.h"

/* Private includes ----------------------------------------------------------*/
#include "app_common.h"
#include "task_radio_combined.h"
#include "task_tdma.h"
#include "task_signaling.h"
#include "task_ethernet.h"
#include "task_dhcp_arp.h"
#include "task_snmp.h"
#include "task_telnet.h"
#include "task_http.h"
#include "task_serial_cli.h"
#include "task_monitor.h"
#include "w5500_driver.h"
#include "radio_core.h"
#include "ext_sram_driver.h"
#include "pkt_store.h"
#include "config_flash.h"
#include "watchdog.h"
#include <stdio.h>

/* Bring-up staging (set with `make rebuild BRINGUP_STAGE=n`):
 *   0 = clock + USART2 only, polled echo + heartbeat, no FreeRTOS
 *   1 = + FreeRTOS scheduler with only the serial CLI task
 *   2 = + TIM2, watchdog init, globals, mutexes, queue, event group, flash config
 *   3 = + SPI1/SPI3, external SRAM and W5500 init
 *   4 = full firmware (radio core + all tasks)
 */
#ifndef BRINGUP_STAGE
#define BRINGUP_STAGE 4
#endif

/* Private typedef -----------------------------------------------------------*/

/* Private define ------------------------------------------------------------*/

/* Private macro -------------------------------------------------------------*/

/* Private variables ---------------------------------------------------------*/

/* HAL Peripheral handles */
SPI_HandleTypeDef hspi1;  /* SI4463 Radio */
SPI_HandleTypeDef hspi3;  /* W5500 Ethernet + External SRAM (SPI3 on L432KC) */
TIM_HandleTypeDef htim2;  /* TDMA timing (1 MHz) */
UART_HandleTypeDef huart2; /* Debug UART */

/* Driver handles (global so they can be accessed from other modules) */
static W5500_Context_t hw5500;
ExtSRAM_Context_t hsram;  /* Non-static so it can be accessed from app_common.c */

/* FreeRTOS handles - will be initialized in main() */
// Task handles
TaskHandle_t xRadioISRHandlerTask = NULL; /* Radio RX task handle (name kept from the old split design) */
TaskHandle_t xTDMATask = NULL;
TaskHandle_t xSignalingTask = NULL;
TaskHandle_t xEthernetTask = NULL;
TaskHandle_t xDHCPARPTask = NULL;
TaskHandle_t xSNMPTask = NULL;
TaskHandle_t xTelnetTask = NULL;
TaskHandle_t xSerialCLITask = NULL;
TaskHandle_t xWatchdogTask = NULL;

// Queue handles
QueueHandle_t xEthernetTxQueue = NULL;

// Mutex handles
SemaphoreHandle_t xSPI1Mutex = NULL;
SemaphoreHandle_t xSPI3Mutex = NULL;
SemaphoreHandle_t xConfigMutex = NULL;

// Event group handles
EventGroupHandle_t xSystemEvents = NULL;

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static volatile uint8_t g_msi_pll_locked = 0;   /* 1 = MSI trimmed by LSE (MSIPLLEN) */
static void MX_GPIO_Init(void);
static void MX_SPI1_Init(void);
static void MX_SPI3_Init(void);
static void MX_TIM2_Init(void);
static void MX_USART2_UART_Init(void);

/* Task function prototypes - Implemented in Application/Tasks/ */
extern void vRadioTask(void *pvParameters);
extern void vTDMATask(void *pvParameters);
extern void vSignalingTask(void *pvParameters);
extern void vDHCPARPTask(void *pvParameters);
extern void vSNMPTask(void *pvParameters);
extern void vTelnetTask(void *pvParameters);

/* Watchdog task - local implementation */
static void vWatchdogTask(void *pvParameters);

/* Private user code ---------------------------------------------------------*/

/**
  * @brief Watchdog monitoring task
  * @param pvParameters Not used
  */
static void vWatchdogTask(void *pvParameters)
{
    (void)pvParameters;
    TickType_t xLastWakeTime = xTaskGetTickCount();
    
    uint8_t reported = 0;

    /* Tasks that check in from their main loop (armed by the first check-in, so slow
     * boot work such as the Si4463 bring-up is not judged). Signaling is not monitored:
     * its period (6 s default) is longer than the IWDG timeout. */
    Watchdog_RegisterTask(xRadioISRHandlerTask, "Radio", 2000);
    Watchdog_RegisterTask(xTDMATask, "TDMA", 2000);
    Watchdog_RegisterTask(xEthernetTask, "Ethernet", 2000);
    
    for (;;) {
        /* Feed the IWDG only while every monitored task is alive; otherwise let it
         * expire and reset the unit (a hung radio/Ethernet task must not stay hung). */
        if (Watchdog_CheckTasks() == HAL_OK) {
            Watchdog_Refresh();
            reported = 0;
        } else if (!reported) {
            /* Buffer in SRAM2 keeps this task's small stack free for printf */
            static char msg[192] __attribute__((section(".sram2")));
            reported = 1;
            (void)Watchdog_GetStatus(msg, sizeof(msg));
            printf("WATCHDOG: task stalled, IWDG no longer fed\r\n%s", msg);
        }
        
        /* Every 250 ms: keeps the IWDG fed even if its real timeout is shorter than the
         * configured 4 s (seen: unit resetting well under 1 s after the IWDG start). */
        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(250));
    }
}

/* Private user code ---------------------------------------------------------*/

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{
  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* Configure the system clock */
  SystemClock_Config();

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
#if BRINGUP_STAGE < 4
  /* Radio ISR path is not initialised before stage 4 */
  HAL_NVIC_DisableIRQ(SI4463_INT_EXTI_IRQn);
#endif
#if BRINGUP_STAGE >= 3
  MX_SPI1_Init();
  MX_SPI3_Init();
#endif
#if BRINGUP_STAGE >= 2
  MX_TIM2_Init();
#endif
  MX_USART2_UART_Init();

  /* Print boot banner using centralized firmware version string. */
  printf("\r\n\r\nNPR-70, %s\r\n", FW_VERSION);
  printf("Build: %s %s\r\n", __DATE__, __TIME__);
  printf("Serial: 921600 baud, 8N1\r\n");
  printf("Clock: 80 MHz, MSI %s\r\n", g_msi_pll_locked ? "locked to LSE (accurate)" : "free-running (no LSE crystal: TDMA timing is only +-1 %)");
  printf("=================================\r\n");
  printf("Boot: HAL Init OK\r\n");
  printf("Boot: BRINGUP_STAGE=%d\r\n", BRINGUP_STAGE);
  printf("Reset cause:%s%s%s%s%s%s\r\n",
         (RCC->CSR & RCC_CSR_IWDGRSTF) ? " IWDG" : "", (RCC->CSR & RCC_CSR_WWDGRSTF) ? " WWDG" : "",
         (RCC->CSR & RCC_CSR_SFTRSTF) ? " SOFTWARE" : "", (RCC->CSR & RCC_CSR_BORRSTF) ? " BOR/POR" : "",
         (RCC->CSR & RCC_CSR_PINRSTF) ? " PIN" : "", (RCC->CSR & RCC_CSR_LPWRRSTF) ? " LOWPOWER" : "");
  extern volatile uint32_t g_noinit_uptime_ms, g_noinit_magic;
  if (g_noinit_magic == 0xB007C0DEU) {
    printf("Previous run lasted %lu ms\r\n", (unsigned long)g_noinit_uptime_ms);
  } else {
    printf("Previous run: no record (power-up)\r\n");
  }
  g_noinit_magic = 0;
  RCC->CSR |= RCC_CSR_RMVF;

#if BRINGUP_STAGE == 0
  /* Stage 0: no RTOS. Heartbeat once a second and echo received characters (polled). */
  {
    uint32_t last = HAL_GetTick();
    uint32_t beats = 0;
    for (;;) {
      uint8_t c;
      if (HAL_UART_Receive(&huart2, &c, 1, 10) == HAL_OK) {
        HAL_UART_Transmit(&huart2, &c, 1, 100);
      }
      if ((HAL_GetTick() - last) >= 1000U) {
        last += 1000U;
        HAL_GPIO_TogglePin(GPIOA, LED_CONNECTED_PIN);
        printf("alive %lu\r\n", (unsigned long)++beats);
      }
    }
  }
#endif

#if BRINGUP_STAGE >= 2
  /* Start TIM2 for microsecond timing */
  HAL_TIM_Base_Start_IT(&htim2);
  printf("Boot: TIM2 started\r\n");

  /* Initialize watchdog (hardware only, task monitoring starts after scheduler) */
  Watchdog_Init();
  printf("Boot: Watchdog initialized\r\n");

  /* Initialize is_SRAM_ext to default before use */
  is_SRAM_ext = 0;  /* Default: no SRAM detected yet */

  /* Initialize application globals (before FreeRTOS) */
  InitializeGlobalVariables();
  printf("Boot: Global variables initialized\r\n");

  /* Create FreeRTOS synchronization primitives FIRST */
  /* Create Mutexes (needed for driver init) */
  xSPI1Mutex = xSemaphoreCreateMutex();
  if (xSPI1Mutex == NULL) {
    printf("FATAL: Failed to create SPI1 mutex!\r\n");
    Error_Handler();
  }
  xSPI3Mutex = xSemaphoreCreateMutex();
  if (xSPI3Mutex == NULL) {
    printf("FATAL: Failed to create SPI3 mutex!\r\n");
    Error_Handler();
  }
  xConfigMutex = xSemaphoreCreateMutex();
  if (xConfigMutex == NULL) {
    printf("FATAL: Failed to create Config mutex!\r\n");
    Error_Handler();
  }
  printf("Boot: Mutexes created\r\n");
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 3
  /* External SRAM (optional): holds the radio -> LAN packet slots when present */
  printf("Boot: Checking for external SRAM...\r\n");
  hsram.hspi = &hspi3;
  hsram.cs_port = GPIOB;
  hsram.cs_pin = GPIO_PIN_0;
  hsram.spi_mutex = xSPI3Mutex;
  
  HAL_StatusTypeDef sram_init_status = ExtSRAM_Init(&hsram);
  HAL_StatusTypeDef sram_test_status = HAL_ERROR;
  
  if (sram_init_status == HAL_OK) {
    /* SRAM initialized, now test read/write functionality */
    printf("Boot: External SRAM init OK, testing read/write...\r\n");
    sram_test_status = ExtSRAM_Test(&hsram);
  }
  
  /* External SRAM is OPTIONAL (as in the original firmware) */
  if (sram_init_status == HAL_OK && sram_test_status == HAL_OK) {
    printf("Boot: External SRAM detected, testing the packet pool region...\r\n");
  } else {
    printf("Boot: No external SRAM (init=%d test=%d) - using internal buffers\r\n",
           (int)sram_init_status, (int)sram_test_status);
  }
  /* Radio -> LAN packet slots: external SRAM if it passes the full pool test, else a small
   * internal pool (pkt_store.h). is_SRAM_ext reports the backend actually in use. */
  is_SRAM_ext = (uint8_t)PktStore_Init(&hsram, sram_init_status == HAL_OK && sram_test_status == HAL_OK);

#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 2
  /* Radio RX/TX paths use lock-free FIFOs owned by radio_core.c (no FreeRTOS queues) */
  /* Radio -> Ethernet hand-off carries slot descriptors; the payload stays in the packet store */
  printf("Boot: Creating queues (EthTx=%u descriptors)...\r\n", (unsigned)PKT_DESC_QUEUE_DEPTH);

  xEthernetTxQueue = xQueueCreate(PKT_DESC_QUEUE_DEPTH, sizeof(PktDesc_t));
  if (xEthernetTxQueue == NULL) {
    printf("FATAL: Failed to create EthernetTx queue!\r\n");
    Error_Handler();
  }
  printf("Boot: Queues created\r\n");
  
  /* Create Event Groups */
  xSystemEvents = xEventGroupCreate();
  if (xSystemEvents == NULL) {
    printf("FATAL: Failed to create event group!\r\n");
    Error_Handler();
  }
  printf("Boot: Event groups created\r\n");

  /* Initialize and load configuration from flash (before scheduler starts) */
  Config_Flash_Init();
  printf("Boot: Config flash initialized\r\n");
  if (Config_Flash_Load() == HAL_OK) {
    /* Configuration loaded successfully from flash */
    printf("Boot: Config loaded from flash\r\n");
  } else {
    /* Using factory defaults (first boot or corrupted config) */
    printf("Boot: Using factory defaults\r\n");
  }

#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 3
  /* W5500 Ethernet configuration */
  hw5500.hspi = &hspi3;
  hw5500.cs_port = GPIOA;
  hw5500.cs_pin = GPIO_PIN_11;
  hw5500.int_port = GPIOA;
  hw5500.int_pin = GPIO_PIN_8;
  hw5500.spi_mutex = xSPI3Mutex;
  
  /* External SRAM already initialized earlier (before queue creation) */
  /* Configuration structure was set up then */

  /* Initialize hardware drivers (now mutexes exist) */
  /* Note: Hardware may not be present - continue boot even if init fails */
  printf("Boot: Initializing W5500...\r\n");
  HAL_StatusTypeDef w5500_status = W5500_Init(&hw5500);
  if (w5500_status != HAL_OK) {
    printf("WARNING: W5500 init failed (not present?)\r\n");
    /* Don't call Error_Handler - allow boot to continue for debugging */
  } else {
    printf("Boot: W5500 OK\r\n");
    
    /* Skip socket configuration - will be done by tasks after scheduler starts
     * (socket config uses mutex which requires scheduler running)
     */
    #if 0
    /* Configure W5500 application sockets (DHCP, SNMP, Telnet) */
    if (W5500_ConfigureAppSockets(&hw5500) != HAL_OK) {
      printf("WARNING: W5500 socket config failed!\r\n");
    } else {
      printf("Boot: W5500 sockets configured\r\n");
    }
    #endif
  }
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 4
  /* Radio core: direct-register SPI1, TIM2 compare channels, EXTI3. The Si4463 itself is
   * reset and configured by the TDMA task once the scheduler runs (blocking, ~1.5 s). */
  printf("Boot: Initializing radio core...\r\n");
  Radio_CoreInit();

  /* External SRAM already initialized earlier */
  /* This was moved before queue creation to determine buffer sizes */
  
  /* Initialize task-specific modules */
  printf("Boot: Initializing task modules...\r\n");
  
  printf("  - RadioISRTask_Init...\r\n");
  RadioTask_Init(&hw5500);
  
  printf("  - TDMATask_Init...\r\n");
  TDMATask_Init();
  
  printf("  - SignalingTask_Init...\r\n");
  SignalingTask_Init();
  
  printf("  - EthernetTask_Init...\r\n");
  EthernetTask_Init(&hw5500);
  printf("  - DHCPARPTask_Init...\r\n");
  DHCPARPTask_Init(&hw5500);

  printf("  - SNMPTask_Init...\r\n");
  SNMPTask_Init(&hw5500);
  
  printf("  - TelnetTask_Init...\r\n");
  TelnetTask_Init(&hw5500);
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 1
#if BRINGUP_STAGE >= 4
  printf("  - HTTPTask_Init...\r\n");
  HTTPTask_Init(&hw5500);
#endif

  printf("  - SerialCLI_Init...\r\n");
  SerialCLI_Init(&huart2);
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 4
  printf("  - MonitorTask_Init...\r\n");
  MonitorTask_Init();
  
  printf("Boot: Task modules initialized\r\n");
#endif /* BRINGUP_STAGE */

  /* Create FreeRTOS tasks */
  printf("Boot: Creating FreeRTOS tasks...\r\n");
  
#if BRINGUP_STAGE >= 4
  /* Radio tasks - highest priority for timing-critical TDMA */
  /* Stack reduced conservatively by 10-15% based on typical usage patterns */
  if (xTaskCreate(vRadioTask, "Radio", 320, NULL, PRIORITY_RADIO_ISR_HANDLER, &xRadioISRHandlerTask) != pdPASS) {
    printf("FATAL: Failed to create Radio task!\r\n");
    Error_Handler();
  }
  if (xTaskCreate(vTDMATask, "TDMA", 320, NULL, PRIORITY_TDMA, &xTDMATask) != pdPASS) {
    printf("FATAL: Failed to create TDMA task!\r\n");
    Error_Handler();
  }
  if (xTaskCreate(vSignalingTask, "Signaling", 320, NULL, PRIORITY_SIGNALING, &xSignalingTask) != pdPASS) {
    printf("FATAL: Failed to create Signaling task!\r\n");
    Error_Handler();
  }
  
  /* Combined Ethernet task (RX+TX) */
  if (xTaskCreate(vEthernetTask, "Ethernet", 224, NULL, PRIORITY_ETH_RX, &xEthernetTask) != pdPASS) {
    printf("FATAL: Failed to create Ethernet task!\r\n");
    Error_Handler();
  }
  /* Combined NetworkMgmt task (DHCP/ARP + SNMP) */
  /* DHCP/ARP task */
  if (xTaskCreate(vDHCPARPTask, "DHCP/ARP", 144, NULL, PRIORITY_DHCP_ARP, NULL) != pdPASS) {
    printf("FATAL: Failed to create DHCP/ARP task!\\r\\n");
    Error_Handler();
  }
  if (xTaskCreate(vSNMPTask, "SNMP", 160, NULL, PRIORITY_DHCP_ARP, &xSNMPTask) != pdPASS) {
    printf("FATAL: Failed to create SNMP task!\r\n");
    Error_Handler();
  }
  if (xTaskCreate(vTelnetTask, "Telnet", TELNET_TASK_STACK_SIZE, NULL, PRIORITY_TELNET, &xTelnetTask) != pdPASS) {
    printf("FATAL: Failed to create Telnet task!\r\n");
    Error_Handler();
  }
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 1
#if BRINGUP_STAGE >= 4
  if (xTaskCreate(vHTTPTask, "HTTP", HTTP_TASK_STACK_WORDS, NULL, PRIORITY_TELNET, NULL) != pdPASS) {
    printf("FATAL: Failed to create HTTP task!\r\n");
    Error_Handler();
  }
#endif

  /* Serial CLI task - interactive USB console */
  if (xTaskCreate(vSerialCLITask, "SerialCLI", SERIAL_CLI_TASK_STACK_SIZE, NULL, SERIAL_CLI_TASK_PRIORITY, &xSerialCLITask) != pdPASS) {
    printf("FATAL: Failed to create SerialCLI task!\r\n");
    Error_Handler();
  }
  
#endif /* BRINGUP_STAGE */

#if BRINGUP_STAGE >= 4
  /* Watchdog task - lowest priority, runs periodically */
  if (xTaskCreate(vWatchdogTask, "Watchdog", 256, NULL, tskIDLE_PRIORITY + 1, &xWatchdogTask) != pdPASS) {
    printf("FATAL: Failed to create Watchdog task!\r\n");
    Error_Handler();
  }
  
#endif /* BRINGUP_STAGE */

  /* Monitor task - lowest priority, periodic health checks */
  /* Note: MonitorTask_Init already created the task, no xTaskCreate needed here */
  
  printf("Boot: All tasks created, heap free=%u\r\n", (unsigned int)xPortGetFreeHeapSize());

  /* Start scheduler */
  printf("Boot: Starting FreeRTOS scheduler...\r\n\r\n");
  vTaskStartScheduler();

  /* We should never get here as control is now taken by the scheduler */
  /* Infinite loop */
  while (1)
  {
  }
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  if (HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_MSI;
  RCC_OscInitStruct.MSIState = RCC_MSI_ON;
  RCC_OscInitStruct.MSICalibrationValue = 0;
  RCC_OscInitStruct.MSIClockRange = RCC_MSIRANGE_6;  /* 4 MHz */
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_MSI;
  RCC_OscInitStruct.PLL.PLLM = 1;
  RCC_OscInitStruct.PLL.PLLN = 40;  /* 4MHz * 40 / 1 = 160 MHz VCO */
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV7;
  RCC_OscInitStruct.PLL.PLLQ = RCC_PLLQ_DIV2;
  RCC_OscInitStruct.PLL.PLLR = RCC_PLLR_DIV2;  /* 160 MHz / 2 = 80 MHz */
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;  /* 80 MHz */
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;   /* 80 MHz */
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;   /* 80 MHz */

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_4) != HAL_OK)
  {
    Error_Handler();
  }

  /* MSI PLL mode (P2-8): the 4 MHz MSI that feeds the 80 MHz PLL is only good to ~1 % over
   * temperature, far outside the TDMA timing budget. With the 32.768 kHz crystal (LSE) the MSI
   * is locked to it, which brings the whole clock tree (and TIM2, the radio timebase) to
   * crystal accuracy. Without a crystal (LSE never ready) we stay on the free-running MSI. */
  __HAL_RCC_PWR_CLK_ENABLE();
  HAL_PWR_EnableBkUpAccess();
  __HAL_RCC_LSE_CONFIG(RCC_LSE_ON);
  {
    uint32_t t0 = HAL_GetTick();
    while (!__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) && (HAL_GetTick() - t0) < 1500U) { }
  }
  if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY)) {
    HAL_RCCEx_EnableMSIPLLMode();
    g_msi_pll_locked = 1;
  } else {
    __HAL_RCC_LSE_CONFIG(RCC_LSE_OFF);
  }
}

/**
  * @brief SPI1 Initialization Function (SI4463 Radio)
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_8;  /* 80MHz/8 = 10MHz */
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 7;
  hspi1.Init.CRCLength = SPI_CRC_LENGTH_DATASIZE;
  hspi1.Init.NSSPMode = SPI_NSS_PULSE_DISABLE;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief SPI3 Initialization Function (W5500 + External SRAM)
  * @param None
  * @retval None
  */
static void MX_SPI3_Init(void)
{
  hspi3.Instance = SPI3;
  hspi3.Init.Mode = SPI_MODE_MASTER;
  hspi3.Init.Direction = SPI_DIRECTION_2LINES;
  hspi3.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi3.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi3.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi3.Init.NSS = SPI_NSS_SOFT;
  hspi3.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_4;  /* 80MHz/4 = 20MHz */
  hspi3.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi3.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi3.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi3.Init.CRCPolynomial = 7;
  hspi3.Init.CRCLength = SPI_CRC_LENGTH_DATASIZE;
  hspi3.Init.NSSPMode = SPI_NSS_PULSE_DISABLE;
  if (HAL_SPI_Init(&hspi3) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief TIM2 Initialization Function (TDMA Timing - 1 MHz)
  * @param None
  * @retval None
  */
static void MX_TIM2_Init(void)
{
  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 79;  /* 80MHz / (79+1) = 1MHz = 1μs resolution */
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 0xFFFFFFFF;  /* 32-bit timer, max period */
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  /* AutoReloadPreload not available in mbed HAL version - skip it */
  /* htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE; */
  if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  
  /* Start the timer */
  HAL_TIM_Base_Start(&htim2);
}

/**
  * @brief USART2 Initialization Function (Serial CLI - 921600 baud like original mbed code)
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 921600;  /* Same as original NPR-70 mbed firmware */
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  huart2.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart2.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /* Initial output levels. SI4463 SDN is driven by SI4463_Init(); CS lines idle high. */
  HAL_GPIO_WritePin(GPIOA, SI4463_CS_PIN|SI4463_SDN_PIN|W5500_CS_PIN, GPIO_PIN_SET);
  HAL_GPIO_WritePin(GPIOA, PTT_PA_PIN|LED_CONNECTED_PIN, GPIO_PIN_RESET);  /* PA keyed OFF */
  HAL_GPIO_WritePin(GPIOB, EXT_SRAM_CS_PIN, GPIO_PIN_SET);
  HAL_GPIO_WritePin(GPIOB, LED_RX_PIN, GPIO_PIN_RESET);

  /* GPIOA outputs: SI4463 CS/SDN, W5500 CS (PA11), PTT_PA (PA9), connected LED (PA12) */
  GPIO_InitStruct.Pin = SI4463_CS_PIN|SI4463_SDN_PIN|W5500_CS_PIN|PTT_PA_PIN|LED_CONNECTED_PIN;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /* GPIOB outputs: external SRAM CS (PB0), RX LED (PB1) */
  GPIO_InitStruct.Pin = EXT_SRAM_CS_PIN|LED_RX_PIN;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* PA10 FDD trigger: input by default (original: G_FDD_trig_pin->input()) */
  GPIO_InitStruct.Pin = FDD_TRIG_PIN;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(FDD_TRIG_PORT, &GPIO_InitStruct);

  /* SI4463 nIRQ (PA3 -> EXTI3), active low */
  GPIO_InitStruct.Pin = SI4463_INT_PIN;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(SI4463_INT_PORT, &GPIO_InitStruct);

  /* W5500 INT (PA8) is polled by the Ethernet task; plain input (no EXTI9_5 consumer yet) */
  GPIO_InitStruct.Pin = W5500_INT_PIN;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(W5500_INT_PORT, &GPIO_InitStruct);

  /* EXTI3 = PA3 (SI4463). Priority 5 == configMAX_SYSCALL_INTERRUPT_PRIORITY, FromISR APIs allowed. */
  HAL_NVIC_SetPriority(SI4463_INT_EXTI_IRQn, 5, 0);
  HAL_NVIC_EnableIRQ(SI4463_INT_EXTI_IRQn);
}

/* ============================================================================ */
/* HAL Callbacks                                                                */
/* ============================================================================ */

/* Note: HAL_TIM_PeriodElapsedCallback (TIM6 HAL tick + TIM2 overflow) lives in
 * stm32l4xx_hal_timebase_tim.c. SysTick is reserved for FreeRTOS. */

/* ============================================================================ */
/* Task Implementations - Placeholder stubs for now                             */
/* ============================================================================ */

/* Note: vRadioISRHandlerTask is implemented in Application/Tasks/task_radio_isr.c */
/* Note: vRadioProcessingTask is implemented in Application/Tasks/task_radio_processing.c */
/* Note: vTDMATask is implemented in Application/Tasks/task_tdma.c */
/* Note: vEthernetRxTask is implemented in Application/Tasks/task_ethernet_rx.c */
/* Note: vEthernetTxTask is implemented in Application/Tasks/task_ethernet_tx.c */
/* Note: vDHCPARPTask is implemented in Application/Tasks/task_dhcp_arp.c */
/* Note: vSNMPTask is implemented in Application/Tasks/task_snmp.c */
/* Note: vTelnetTask is implemented in Application/Tasks/task_telnet.c */

/* ============================================================================ */
/* FreeRTOS Callback Hooks                                                     */
/* ============================================================================ */

/**
  * @brief  FreeRTOS application malloc failed hook
  */
void vApplicationMallocFailedHook(void)
{
  /* Called if a call to pvPortMalloc() fails because there is insufficient
     free memory available in the FreeRTOS heap. Print diagnostics and halt
     so we can inspect the serial output. */
  size_t free_heap = xPortGetFreeHeapSize();
  printf("vApplicationMallocFailedHook: pvPortMalloc failed, free heap=%u\r\n", (unsigned int)free_heap);
  /* Wait in a loop to allow serial output to be observed */
  for (;;) {
    __BKPT(0);
  }
}

/**
  * @brief  FreeRTOS application stack overflow hook
  */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
  (void) xTask;
  /* Report stack overflow info then halt */
  /* Polled raw output: printf would run on the already overflowed stack. */
  __disable_irq();
  const char *msg = "\r\nSTACK OVERFLOW in task: ";
  for (; *msg; msg++) { while (!(USART2->ISR & USART_ISR_TXE)) { } USART2->TDR = (uint8_t)*msg; }
  for (msg = pcTaskName ? pcTaskName : "?"; *msg; msg++) { while (!(USART2->ISR & USART_ISR_TXE)) { } USART2->TDR = (uint8_t)*msg; }
  for (;;) {
    __BKPT(0);
  }
}

/**
  * @brief  Configure timer for runtime stats
  */
void vConfigureTimerForRunTimeStats(void)
{
  /* Use TIM2 counter for runtime stats - already running at 1MHz from MX_TIM2_Init() */
}

/**
  * @brief  Get runtime counter value
  */
uint32_t ulGetRunTimeCounterValue(void)
{
  /* Return current TIM2 counter value (1 MHz, 1μs resolution) */
  return __HAL_TIM_GET_COUNTER(&htim2);
}

/**
  * @brief  FreeRTOS application idle hook
  */
void vApplicationIdleHook(void)
{
  /* Called on each iteration of the idle task */
  /* Can be used for low priority background tasks or power saving */
}

/**
  * @brief  Get idle task memory (for static allocation if enabled)
  */
void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                    StackType_t **ppxIdleTaskStackBuffer,
                                    uint16_t *pulIdleTaskStackSize)
{
  static StaticTask_t xIdleTaskTCB;
  static StackType_t uxIdleTaskStack[configMINIMAL_STACK_SIZE];

  *ppxIdleTaskTCBBuffer = &xIdleTaskTCB;
  *ppxIdleTaskStackBuffer = uxIdleTaskStack;
  *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}

/**
  * @brief  Get timer task memory (for static allocation if enabled)
  */
void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                     StackType_t **ppxTimerTaskStackBuffer,
                                     uint16_t *pulTimerTaskStackSize)
{
  static StaticTask_t xTimerTaskTCB;
  static StackType_t uxTimerTaskStack[configTIMER_TASK_STACK_DEPTH];

  *ppxTimerTaskTCBBuffer = &xTimerTaskTCB;
  *ppxTimerTaskStackBuffer = uxTimerTaskStack;
  *pulTimerTaskStackSize = configTIMER_TASK_STACK_DEPTH;
}

/* ============================================================================ */
/* Error Handler                                                                */
/* ============================================================================ */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  
  /* Ensure GPIO clocks are enabled for LED (safe to call multiple times) */
  __HAL_RCC_GPIOB_CLK_ENABLE();
  
  /* Configure LED pin if not already done */
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  GPIO_InitStruct.Pin = LED_RX_PIN;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LED_RX_PORT, &GPIO_InitStruct);
  
  while (1)
  {
    /* Toggle LED to indicate error */
    HAL_GPIO_TogglePin(LED_RX_PORT, LED_RX_PIN);
    for(volatile uint32_t i = 0; i < 1000000; i++);
  }
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
}
#endif /* USE_FULL_ASSERT */

/************************ (C) COPYRIGHT NPR-70 FreeRTOS Port *****END OF FILE****/
