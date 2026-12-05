/* 
 * UART Register-Level Test (Bypass HAL)
 * 
 * Purpose: Test UART transmission using direct register writes
 * to determine if problem is HAL-specific or hardware-level
 * 
 * Add this to main.c after MX_GPIO_Init() if UART via HAL doesn't work
 */

#include "stm32l4xx.h"

/**
 * Direct register-based UART initialization and test
 * Does NOT use HAL_UART_Init() - uses direct register writes
 */
void test_uart_direct_registers(void)
{
    // Step 1: Enable clocks
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;  // Enable USART2 clock
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOAEN;   // Enable GPIOA clock
    
    // Step 2: Configure PA2 (TX) as alternate function AF7
    GPIOA->MODER &= ~(GPIO_MODER_MODE2);      // Clear mode bits
    GPIOA->MODER |= (2 << GPIO_MODER_MODE2_Pos);  // AF mode (2)
    GPIOA->AFR[0] &= ~(GPIO_AFRL_AFSEL2);     // Clear AF bits  
    GPIOA->AFR[0] |= (7 << GPIO_AFRL_AFSEL2_Pos);  // AF7 for USART2_TX
    GPIOA->OTYPER &= ~(GPIO_OTYPER_OT2);      // Push-pull output
    GPIOA->OSPEEDR |= (3 << GPIO_OSPEEDR_OSPEED2_Pos);  // Very high speed
    GPIOA->PUPDR &= ~(GPIO_PUPDR_PUPD2);      // No pull-up/down
    
    // Step 3: Configure PA15 (RX) as alternate function AF3
    GPIOA->MODER &= ~(GPIO_MODER_MODE15);     // Clear mode bits
    GPIOA->MODER |= (2 << GPIO_MODER_MODE15_Pos); // AF mode (2)
    GPIOA->AFR[1] &= ~(GPIO_AFRH_AFSEL15);    // Clear AF bits
    GPIOA->AFR[1] |= (3 << GPIO_AFRH_AFSEL15_Pos);  // AF3 for USART2_RX
    GPIOA->OSPEEDR |= (3 << GPIO_OSPEEDR_OSPEED15_Pos);  // Very high speed
    GPIOA->PUPDR &= ~(GPIO_PUPDR_PUPD15);     // Clear pull bits
    GPIOA->PUPDR |= (1 << GPIO_PUPDR_PUPD15_Pos);  // Pull-up for RX
    
    // Step 4: Configure UART registers directly
    // Disable UART first
    USART2->CR1 = 0;
    
    // Set baud rate: PCLK1 = 74 MHz
    // BRR = PCLK1 / (16 * 921600) = 74000000 / 14745600 = 5.01
    // So BRR = 5 (and we get 925,000 baud with 0.37% error)
    USART2->BRR = 5;
    
    // Configure CR1 (Control Register 1)
    // UE=1 (UART enable)
    // TE=1 (Transmitter enable)
    // RE=1 (Receiver enable)
    // M=0  (8-bit word length)
    // PCE=0 (No parity)
    USART2->CR1 = (USART_CR1_UE | USART_CR1_TE | USART_CR1_RE);
    
    // Configure CR2 (Control Register 2)
    // STOP=0 (1 stop bit)
    USART2->CR2 = 0;
    
    // Configure CR3 (Control Register 3)
    // RTSE=0, CTSE=0 (No flow control)
    USART2->CR3 = 0;
    
    // Step 5: Send test message
    const char test_msg[] = "UART Direct Register Test - 921600 baud\r\n";
    for (int i = 0; test_msg[i] != '\0'; i++) {
        // Wait for transmit empty flag
        while (!(USART2->ISR & USART_ISR_TXE));
        
        // Send character
        USART2->TDR = (uint8_t)test_msg[i];
    }
    
    // Wait for last character to finish transmitting
    while (!(USART2->ISR & USART_ISR_TC));
}

/**
 * Simple single-character UART transmit (after initialization)
 */
void uart_putchar_direct(char c)
{
    // Wait for transmit empty
    while (!(USART2->ISR & USART_ISR_TXE));
    
    // Send character
    USART2->TDR = (uint8_t)c;
}

/**
 * Wait until transmit complete
 */
void uart_wait_complete(void)
{
    while (!(USART2->ISR & USART_ISR_TC));
}

/* 
 * HOW TO USE IN main():
 * 
 * 1. After MX_GPIO_Init() and before MX_USART2_UART_Init():
 * 
 *    test_uart_direct_registers();
 *    
 * 2. Then try printf() or manual uart_putchar_direct() calls
 * 
 * 3. If direct register test works but HAL doesn't:
 *    - Problem is in HAL_UART_Init()
 *    - We can use direct registers for UART instead
 * 
 * 4. If direct register test ALSO doesn't work:
 *    - Problem is GPIO configuration or UART peripheral itself
 *    - Need to check PA2/PA15 alternate function configuration
 *    - May need to verify MCU is not defective
 */

// ============================================================================
// DIAGNOSIS FLOWCHART:
// ============================================================================
//
// If direct register initialization works:
//   -> Problem is specifically in HAL_UART_Init() 
//   -> Can use direct register code in production
//   -> Or debug why HAL is failing
//
// If direct register initialization doesn't work:
//   -> Problem is GPIO or UART peripheral
//   -> Check PA2/PA15 are on correct port (GPIOA)
//   -> Check AF numbers are correct (AF7 for TX, AF3 for RX)
//   -> Check for hardware issues
//
// ============================================================================
