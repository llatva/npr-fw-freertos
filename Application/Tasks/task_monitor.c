/**
  ******************************************************************************
  * @file    task_monitor.c
  * @brief   System Monitor Task Implementation
  *          Periodic health checks: temperature monitoring, recalibration,
  *          stack monitoring, LED status update
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2024 STMicroelectronics / F4HDK NPR-70 Project
  * SPDX-License-Identifier: GPL-3.0-or-later
  *
  ******************************************************************************
  */

#include "task_monitor.h"
#include "app_common.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>

/* Private variables ---------------------------------------------------------*/
static MonitorStats_t stats = {0};

/* Low-heap warning threshold in bytes. */
#define MONITOR_LOW_HEAP_THRESHOLD_BYTES 1024U
#define MONITOR_LOW_STACK_WORDS          24U

/* Private function prototypes -----------------------------------------------*/
static void CheckStackUsage(void);
static void CheckHeapUsage(void);

/**
 * @brief Initialize Monitor Task
 */
int MonitorTask_Init(void)
{
    BaseType_t result;

    /* Create monitor task */
    result = xTaskCreate(
        vMonitorTask,
        "Monitor",
        MONITOR_TASK_STACK_SIZE,
        NULL,
        MONITOR_TASK_PRIORITY,
        NULL
    );
    
    if (result != pdPASS) {
        return -1;
    }
    
    return 0;
}

/**
 * @brief Monitor Task main function
 * @param argument: Not used
 */
void vMonitorTask(void *argument)
{
    (void)argument;
    
    /* Wait for system to stabilize */
    vTaskDelay(pdMS_TO_TICKS(5000));
    
    for (;;) {
        /* Monitor stack usage */
        CheckStackUsage();

        /* Monitor heap pressure and min-watermark drift */
        CheckHeapUsage();
        
        /* Update statistics */
        stats.check_count++;
        
        /* Sleep for check period */
        vTaskDelay(pdMS_TO_TICKS(MONITOR_CHECK_PERIOD_MS));
    }
}

/**
 * @brief Check stack usage for all tasks
 */
static void CheckStackUsage(void)
{
    /* Snapshot buffer lives in SRAM2 so the (small) monitor stack and heap are not charged. */
    static TaskStatus_t task_stats[16] __attribute__((section(".sram2")));
    static uint8_t reported_once = 0;
    UBaseType_t stack_free = uxTaskGetStackHighWaterMark(NULL);
    UBaseType_t count = uxTaskGetNumberOfTasks();
    uint8_t low = 0;

    if (stats.min_stack_free == 0 || stack_free < stats.min_stack_free) {
        stats.min_stack_free = stack_free;
    }
    if (count > 16U) {
        count = 16U;
    }
    count = uxTaskGetSystemState(task_stats, count, NULL);

    /* Warn when any task has come within 24 words (96 bytes) of overflowing */
    for (UBaseType_t i = 0; i < count; i++) {
        if (task_stats[i].usStackHighWaterMark < MONITOR_LOW_STACK_WORDS) {
            low = 1;
        }
    }
    if (low || !reported_once) {
        reported_once = 1;
        printf("[Monitor] heap free=%u min=%u; stack words free:",
               (unsigned int)xPortGetFreeHeapSize(), (unsigned int)xPortGetMinimumEverFreeHeapSize());
        for (UBaseType_t i = 0; i < count; i++) {
            printf(" %s=%u", task_stats[i].pcTaskName, (unsigned int)task_stats[i].usStackHighWaterMark);
        }
        printf("%s\r\n", low ? "  <-- LOW STACK" : "");
    }
}

/**
 * @brief Check heap usage and emit warning when low
 */
static void CheckHeapUsage(void)
{
    size_t free_heap = xPortGetFreeHeapSize();

    if (stats.min_heap_free == 0 || free_heap < stats.min_heap_free) {
        stats.min_heap_free = (uint32_t)free_heap;
    }

    if (free_heap < MONITOR_LOW_HEAP_THRESHOLD_BYTES) {
        stats.low_heap_warn_count++;
        printf("[Monitor] WARNING: low heap=%u bytes (min=%u)\r\n",
               (unsigned int)free_heap,
               (unsigned int)stats.min_heap_free);
    }
}

/**
 * @brief Get monitor task statistics
 */
void MonitorTask_GetStats(MonitorStats_t *stats_out)
{
    if (stats_out != NULL) {
        stats_out->check_count = stats.check_count;
        stats_out->recal_count = stats.recal_count;
        stats_out->last_temperature = stats.last_temperature;
        stats_out->min_stack_free = stats.min_stack_free;
        stats_out->min_heap_free = stats.min_heap_free;
        stats_out->low_heap_warn_count = stats.low_heap_warn_count;
    }
}
