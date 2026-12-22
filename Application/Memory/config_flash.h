/*
  ******************************************************************************
  * @file    config_flash.h
  * @brief   Configuration storage in flash memory
  ******************************************************************************
  * @attention
  *
  * Stores NPR-70 configuration in the last pages of flash memory
  * STM32L432KC has 256KB flash (128 pages of 2KB each)
  * We use the last 2 pages (254-255) for configuration storage
  *
  ******************************************************************************
  */

#ifndef CONFIG_FLASH_H
#define CONFIG_FLASH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32l4xx_hal.h"
#include "app_common.h"
#include <stdint.h>
#include <string.h>

/* Exported defines ----------------------------------------------------------*/
/* STM32L432KC Flash organization:
 * - Total: 256KB (0x08000000 - 0x0803FFFF)
 * - Page size: 2KB (2048 bytes)
 * - Total pages: 128 (0-127)
 * - We use last 2 pages for config (pages 126-127). The linker script ends the
 *   application FLASH region at 0x0803F000 and reserves both pages as CONFIG, so a
 *   growing image can never overlap (or be erased by) a config save.
 */
#ifndef FLASH_PAGE_SIZE
 #define FLASH_PAGE_SIZE         2048
#endif
#define FLASH_CONFIG_PAGE       126     /* Page 126 for main config */
#define FLASH_CONFIG_BACKUP_PAGE 127    /* Page 127 for backup */
#define FLASH_CONFIG_BASE_ADDR  (FLASH_BASE + (FLASH_CONFIG_PAGE * FLASH_PAGE_SIZE))
#define FLASH_CONFIG_BACKUP_ADDR (FLASH_BASE + (FLASH_CONFIG_BACKUP_PAGE * FLASH_PAGE_SIZE))

/* Magic number to verify valid configuration */
#define CONFIG_MAGIC_NUMBER     0x4E505237  /* "NPR7" */
#define CONFIG_VERSION          3           /* v3: radio address table entries 4.. appended after the v2 layout */
#define CONFIG_VERSION_MIN      1           /* v1/v2 images load unchanged (v2 fields live in 'reserved') */

/* The v1/v2 layout (CONFIG_V2_SIZE bytes) is frozen with 4 address table entries; later
 * entries are appended, so no field ever moves and old images stay readable. */
#define CONFIG_LEGACY_TABLE_SIZE  4
#define CONFIG_EXT_TABLE_SIZE     (RADIO_ADDR_TABLE_SIZE - CONFIG_LEGACY_TABLE_SIZE)
#define CONFIG_V2_SIZE            268U

/* Exported types ------------------------------------------------------------*/

/**
 * @brief Configuration structure stored in flash
 * 
 * This structure contains all user-configurable parameters that should
 * persist across reboots. Total size should be < 2KB (one flash page)
 */
typedef struct __attribute__((packed)) {
    /* Header */
    uint32_t magic;                     /* Magic number for validation */
    uint32_t version;                   /* Configuration version */
    uint32_t crc32;                     /* CRC32 of config data (excluding header) */
    
    /* LAN Configuration */
    uint32_t LAN_modem_IP;
    uint32_t DHCP_range_start;
    uint32_t DHCP_range_size;
    uint32_t LAN_subnet_mask;
    uint32_t LAN_def_route;
    uint8_t LAN_def_route_activ;
    uint8_t LAN_DNS_activ;
    uint32_t LAN_DNS_value;
    uint8_t DHCP_server_active;
    
    /* Radio Configuration */
    uint8_t radio_modulation;
    uint8_t radio_default_state_ON_OFF;
    uint8_t radio_master_FDD;
    uint16_t radio_long_preamble_duration_for_TA;
    uint8_t radio_network_ID;
    uint16_t frequency_HD;              /* Frequency offset in 100Hz units */
    int16_t freq_shift;                 /* Frequency shift in kHz */
    uint8_t radio_PA_PWR;               /* RF power (0-127) */
    uint32_t master_down_IP;            /* Master FDD down IP address */
    
    /* System Configuration */
    uint8_t telnet_routed;              /* Telnet routing flag */
    
    /* Radio Callsigns */
    char radio_my_callsign[16];
    char radio_master_callsign[16];
    
    /* Radio Address Table: entries 0..3 (entries 4.. are in the v3 extension below) */
    uint32_t radio_addr_table_IP_begin[CONFIG_LEGACY_TABLE_SIZE];
    uint32_t radio_addr_table_IP_size[CONFIG_LEGACY_TABLE_SIZE];
    char radio_addr_table_callsign[CONFIG_LEGACY_TABLE_SIZE][16];
    
    /* IP Configuration */
    uint32_t radio_IP_start;
    uint32_t radio_IP_size;
    uint32_t radio_IP_size_requested;
    uint8_t radio_static_IP_requested;
    
    /* Signaling */
    int32_t signaling_period;           /* Signaling period in seconds */
    uint32_t radio_timeout_small;       /* Radio timeout in microseconds */
    
    /* v2 additions (carved out of the former 'reserved' area, so v1 images stay readable;
     * for a v1 image these bytes are undefined and must be ignored) */
    uint8_t  is_master;                 /* TDMA master (1) / client (0) */
    uint16_t mac_ls_bytes;              /* LS 16 bits of the modem MAC (0 = not yet assigned) */
    uint8_t  telnet_last_active;
    uint8_t  transmission_method;

    uint8_t reserved[59];               /* Reserved for future use */

    /* ---- end of the v1/v2 layout (CONFIG_V2_SIZE bytes) ---- */

    /* v3: radio address table entries CONFIG_LEGACY_TABLE_SIZE.. (ignored for v1/v2 images) */
    uint32_t radio_addr_table_IP_begin_ext[CONFIG_EXT_TABLE_SIZE];
    uint32_t radio_addr_table_IP_size_ext[CONFIG_EXT_TABLE_SIZE];
    char radio_addr_table_callsign_ext[CONFIG_EXT_TABLE_SIZE][16];
    
} FlashConfig_t;

_Static_assert(CONFIG_EXT_TABLE_SIZE >= 1, "RADIO_ADDR_TABLE_SIZE must exceed CONFIG_LEGACY_TABLE_SIZE");
_Static_assert(__builtin_offsetof(FlashConfig_t, radio_addr_table_IP_begin_ext) == CONFIG_V2_SIZE,
               "v1/v2 flash config layout changed");
_Static_assert(sizeof(FlashConfig_t) <= FLASH_PAGE_SIZE, "flash config exceeds one page");

/* Exported functions --------------------------------------------------------*/

/**
 * @brief Initialize flash configuration module
 * @return HAL_OK if successful, HAL_ERROR otherwise
 */
HAL_StatusTypeDef Config_Flash_Init(void);

/**
 * @brief Load configuration from flash
 * @return HAL_OK if valid config loaded, HAL_ERROR if using defaults
 */
HAL_StatusTypeDef Config_Flash_Load(void);

/**
 * @brief Save current configuration to flash
 * @return HAL_OK if successful, HAL_ERROR otherwise
 */
HAL_StatusTypeDef Config_Flash_Save(void);

/**
 * @brief Restore factory default configuration
 * @return HAL_OK if successful, HAL_ERROR otherwise
 */
HAL_StatusTypeDef Config_Flash_FactoryReset(void);

/**
 * @brief Verify flash configuration integrity
 * @param addr Flash address to verify
 * @return HAL_OK if valid, HAL_ERROR otherwise
 */
HAL_StatusTypeDef Config_Flash_Verify(uint32_t addr);

/**
 * @brief Calculate CRC32 of configuration data
 * @param config Pointer to configuration structure
 * @return CRC32 value
 */
uint32_t Config_Calculate_CRC32(const FlashConfig_t *config);

#ifdef __cplusplus
}
#endif

#endif /* CONFIG_FLASH_H */
