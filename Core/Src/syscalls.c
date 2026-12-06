/**
  ******************************************************************************
  * @file    syscalls.c
  * @brief   System calls for newlib (printf retargeting to UART2)
  ******************************************************************************
  */

#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <errno.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/unistd.h>

/* External UART handle from main.c */
extern UART_HandleTypeDef huart2;

/**
 * @brief Raw USART2 console output, safe to call from several tasks.
 * HAL_UART_Transmit returns HAL_BUSY (dropping the text) when another task is mid-transmit,
 * so output is polled straight to the data register under a mutex once the scheduler runs.
 * In ISRs / with interrupts masked it just polls, unserialised.
 */
void Console_Write(const uint8_t *data, uint32_t len)
{
    static SemaphoreHandle_t mutex = NULL;
    static StaticSemaphore_t mutex_buf;
    uint8_t locked = 0;

    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && __get_IPSR() == 0 && __get_PRIMASK() == 0) {
        if (mutex == NULL) {
            taskENTER_CRITICAL();
            if (mutex == NULL) { mutex = xSemaphoreCreateMutexStatic(&mutex_buf); }
            taskEXIT_CRITICAL();
        }
        locked = (xSemaphoreTake(mutex, portMAX_DELAY) == pdTRUE);
    }
    for (uint32_t i = 0; i < len; i++) {
        while ((USART2->ISR & UART_FLAG_TXE) == 0) {}
        USART2->TDR = data[i];
    }
    if (locked) { xSemaphoreGive(mutex); }
}

/**
 * @brief Redirect printf to UART2
 */
int _write(int file, char *ptr, int len)
{
    if (file == STDOUT_FILENO || file == STDERR_FILENO) {
        Console_Write((const uint8_t *)ptr, (uint32_t)len);
        return len;
    }
    errno = EBADF;
    return -1;
}

/**
 * @brief Dummy implementations for newlib
 */
int _close(int file)
{
    return -1;
}

int _fstat(int file, struct stat *st)
{
    st->st_mode = S_IFCHR;
    return 0;
}

int _isatty(int file)
{
    return 1;
}

int _lseek(int file, int ptr, int dir)
{
    return 0;
}

int _read(int file, char *ptr, int len)
{
    return 0;
}
