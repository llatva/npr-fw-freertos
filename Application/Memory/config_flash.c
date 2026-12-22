/*
  ******************************************************************************
  * @file    config_flash.c
  * @brief   Configuration storage in flash memory implementation
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "config_flash.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "radio_core.h"

/* Original limits (global_variables.h, 70 cm build) */
#define CONF_DEF_FREQ_HD    17000
#define FREQ_MAX_RAW        30000

/* Private variables ---------------------------------------------------------*/
/* No static buffer - read directly from flash to save RAM */

/* Private function prototypes -----------------------------------------------*/
static void Config_LoadDefaults(void);
static int  Config_ApplyToGlobals(const FlashConfig_t *config);
static void Config_PostLoad(void);
static uint16_t Config_GenerateMacLS(void);
static void Config_CopyFromGlobals(FlashConfig_t *config);
static HAL_StatusTypeDef Config_Flash_ErasePage(uint32_t page);
static HAL_StatusTypeDef Config_Flash_WritePage(uint32_t addr, const FlashConfig_t *config);
static uint32_t Config_ImageSize(const FlashConfig_t *config);

/* Private functions ---------------------------------------------------------*/

/**
 * @brief Load factory default configuration
 */
static void Config_LoadDefaults(void)
{
    /* LAN defaults */
    LAN_conf_applied.LAN_modem_IP = 0xC0A80A01;        /* 192.168.10.1 */
    LAN_conf_applied.DHCP_range_start = 0xC0A80A10;    /* 192.168.10.16 */
    LAN_conf_applied.DHCP_range_size = 16;
    LAN_conf_applied.LAN_subnet_mask = 0xFFFFFF00;     /* 255.255.255.0 */
    LAN_conf_applied.LAN_def_route = 0;
    LAN_conf_applied.LAN_def_route_activ = 0;
    LAN_conf_applied.LAN_DNS_activ = 0;
    LAN_conf_applied.LAN_DNS_value = 0;
    LAN_conf_applied.DHCP_server_active = 0;
    
    /* Radio defaults */
    CONF_radio.modulation = 20;
    CONF_radio.default_state_ON_OFF = 0;
    CONF_radio.state_ON_OFF = 0;
    CONF_radio.master_FDD = 0;
    CONF_radio.long_preamble_duration_for_TA = 1000;
    
    /* Callsigns */
    strncpy(CONF_radio_my_callsign, "MYCALL", 15);
    CONF_radio_my_callsign[15] = '\0';
    strncpy(CONF_radio_master_callsign, "MASTER", 15);
    CONF_radio_master_callsign[15] = '\0';
    
    /* IP configuration */
    CONF_radio_IP_start = 0xC0A80A00;      /* 192.168.10.0 */
    CONF_radio_IP_size = 256;
    CONF_radio_IP_size_requested = 16;
    CONF_radio_static_IP_requested = 0;
    
    /* Signaling */
    CONF_signaling_period = 3;             /* 3 seconds */
    CONF_radio_timeout_small = 1000000;    /* 1 second */
    CONF_radio_network_ID = 0;
    CONF_frequency_HD = CONF_DEF_FREQ_HD;  /* 437.000 MHz */

    /* Identity */
    is_TDMA_master = 0;
    is_telnet_active = 0;
    CONF_transmission_method = 0;
    CONF_modem_MAC[4] = 0;                 /* assigned by Config_PostLoad() */
    CONF_modem_MAC[5] = 0;
}

/**
 * @brief Derive the LS 16 bits of the modem MAC (P1-8)
 * @note  The original takes them from ADC noise once and persists them. The STM32 96-bit
 *        unique ID is just as unique per board, needs no analog set-up and is stable, so
 *        it is hashed (FNV-1a) instead; the value is still persisted in the config.
 */
static uint16_t Config_GenerateMacLS(void)
{
    const uint8_t *uid = (const uint8_t *)UID_BASE;
    uint32_t h = 2166136261UL;
    uint16_t ls;

    for (int i = 0; i < 12; i++) {
        h ^= uid[i];
        h *= 16777619UL;
    }
    ls = (uint16_t)((h >> 16) ^ (h & 0xFFFF));
    return (ls == 0) ? 0x0001 : ls;                /* 0 means "not assigned" */
}

/**
 * @brief Post-load rules of the original (config_flash.cpp apply_config / NFPR_config_read)
 */
static void Config_PostLoad(void)
{
    /* Modulation: only the known set, else 24 (upper 2 bits are the band in the original) */
    uint8_t mod = CONF_radio.modulation & 0x3F;
    if (!(((mod >= 11) && (mod <= 14)) || ((mod >= 20) && (mod <= 24)))) {
        mod = 24;
    }
    CONF_radio.modulation = mod;

    /* Frequency range check */
    if (CONF_frequency_HD == 0 || CONF_frequency_HD > FREQ_MAX_RAW) {
        CONF_frequency_HD = CONF_DEF_FREQ_HD;
    }

    /* Network ID selects one of 16 sync words (P1-10) */
    CONF_radio_network_ID &= 0x0F;

    /* A DHCP-serving modem starts from the requested range; a client later gets the master's */
    if (LAN_conf_applied.DHCP_server_active == 1) {
        LAN_conf_applied.DHCP_range_start = CONF_radio_IP_start;
        LAN_conf_applied.DHCP_range_size = CONF_radio_IP_size_requested;
    }

    /* Radio is always OFF at this point; the TDMA task turns it on if default_state_ON_OFF */
    CONF_radio.state_ON_OFF = 0;

    /* Initial link state (P1-6): master is "connected", client starts unconnected on 0x7E */
    if (is_TDMA_master) {
        my_client_radio_connexion_state = 2;
    } else {
        my_client_radio_connexion_state = 1;
        my_radio_client_ID = 0x7E;
    }
}

/**
 * @brief Apply configuration to global variables
 */
static int Config_ApplyToGlobals(const FlashConfig_t *config)
{
    int resave = 0;

    /* LAN configuration */
    LAN_conf_applied.LAN_modem_IP = config->LAN_modem_IP;
    LAN_conf_applied.DHCP_range_start = config->DHCP_range_start;
    LAN_conf_applied.DHCP_range_size = config->DHCP_range_size;
    LAN_conf_applied.LAN_subnet_mask = config->LAN_subnet_mask;
    LAN_conf_applied.LAN_def_route = config->LAN_def_route;
    LAN_conf_applied.LAN_def_route_activ = config->LAN_def_route_activ;
    LAN_conf_applied.LAN_DNS_activ = config->LAN_DNS_activ;
    LAN_conf_applied.LAN_DNS_value = config->LAN_DNS_value;
    LAN_conf_applied.DHCP_server_active = config->DHCP_server_active;
    
    /* Radio configuration */
    CONF_radio.modulation = config->radio_modulation;
    CONF_radio.default_state_ON_OFF = config->radio_default_state_ON_OFF;
    CONF_radio.state_ON_OFF = 0;
    CONF_radio.master_FDD = config->radio_master_FDD;
    CONF_radio.long_preamble_duration_for_TA = config->radio_long_preamble_duration_for_TA;
    
    /* Callsigns */
    strncpy(CONF_radio_my_callsign, config->radio_my_callsign, 15);
    CONF_radio_my_callsign[15] = '\0';
    strncpy(CONF_radio_master_callsign, config->radio_master_callsign, 15);
    CONF_radio_master_callsign[15] = '\0';
    
    /* Radio address table (entries beyond the legacy 4 exist only in v3 images) */
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (i < CONFIG_LEGACY_TABLE_SIZE) {
            CONF_radio_addr_table_IP_begin[i] = config->radio_addr_table_IP_begin[i];
            CONF_radio_addr_table_IP_size[i] = config->radio_addr_table_IP_size[i];
            strncpy(CONF_radio_addr_table_callsign[i], config->radio_addr_table_callsign[i], 15);
        } else if (config->version >= 3) {
            int e = i - CONFIG_LEGACY_TABLE_SIZE;
            CONF_radio_addr_table_IP_begin[i] = config->radio_addr_table_IP_begin_ext[e];
            CONF_radio_addr_table_IP_size[i] = config->radio_addr_table_IP_size_ext[e];
            strncpy(CONF_radio_addr_table_callsign[i], config->radio_addr_table_callsign_ext[e], 15);
        } else {
            CONF_radio_addr_table_IP_begin[i] = 0;
            CONF_radio_addr_table_IP_size[i] = 0;
            CONF_radio_addr_table_callsign[i][0] = '\0';
        }
        CONF_radio_addr_table_callsign[i][15] = '\0';
    }
    
    /* IP configuration */
    CONF_radio_IP_start = config->radio_IP_start;
    CONF_radio_IP_size = config->radio_IP_size;
    CONF_radio_IP_size_requested = config->radio_IP_size_requested;
    CONF_radio_static_IP_requested = config->radio_static_IP_requested;
    
    /* Signaling */
    /* signaling_period / radio_timeout_small are modulation dependent and set by
     * Radio_ConfigureAll(); the stored values are kept for layout compatibility only. */
    CONF_radio_network_ID = config->radio_network_ID;
    CONF_frequency_HD = config->frequency_HD;
    CONF_freq_shift = config->freq_shift;
    CONF_radio_PA_PWR = config->radio_PA_PWR;
    CONF_master_down_IP = config->master_down_IP;
    is_telnet_routed = config->telnet_routed;

    /* Identity (v2). A v1 image has no such fields: master flag/telnet default to
     * "client"/"off" as before and the MAC is assigned (and persisted) below. */
    if (config->version >= 2) {
        is_TDMA_master = (config->is_master == 1);
        is_telnet_active = config->telnet_last_active ? 1 : 0;
        CONF_transmission_method = config->transmission_method;
    } else {
        is_TDMA_master = 0;
        is_telnet_active = 0;
        CONF_transmission_method = 0;
        resave = 1;
    }
    {
        uint16_t ls = (config->version >= 2) ? config->mac_ls_bytes : 0;
        if (ls == 0) {
            ls = Config_GenerateMacLS();
            resave = 1;
        }
        CONF_modem_MAC[4] = (uint8_t)(ls >> 8);
        CONF_modem_MAC[5] = (uint8_t)(ls & 0xFF);
    }
    return resave;
}

/**
 * @brief Copy global variables to configuration structure
 */
static void Config_CopyFromGlobals(FlashConfig_t *config)
{
    memset(config, 0xFF, sizeof(*config));         /* deterministic padding / reserved bytes */

    /* Header */
    config->magic = CONFIG_MAGIC_NUMBER;
    config->version = CONFIG_VERSION;
    
    /* LAN configuration */
    config->LAN_modem_IP = LAN_conf_applied.LAN_modem_IP;
    config->DHCP_range_start = LAN_conf_applied.DHCP_range_start;
    config->DHCP_range_size = LAN_conf_applied.DHCP_range_size;
    config->LAN_subnet_mask = LAN_conf_applied.LAN_subnet_mask;
    config->LAN_def_route = LAN_conf_applied.LAN_def_route;
    config->LAN_def_route_activ = LAN_conf_applied.LAN_def_route_activ;
    config->LAN_DNS_activ = LAN_conf_applied.LAN_DNS_activ;
    config->LAN_DNS_value = LAN_conf_applied.LAN_DNS_value;
    config->DHCP_server_active = LAN_conf_applied.DHCP_server_active;
    
    /* Radio configuration */
    config->radio_modulation = CONF_radio.modulation;
    config->radio_default_state_ON_OFF = CONF_radio.default_state_ON_OFF;
    config->radio_master_FDD = CONF_radio.master_FDD;
    config->radio_long_preamble_duration_for_TA = CONF_radio.long_preamble_duration_for_TA;
    
    /* Callsigns */
    strncpy(config->radio_my_callsign, CONF_radio_my_callsign, 15);
    config->radio_my_callsign[15] = '\0';
    strncpy(config->radio_master_callsign, CONF_radio_master_callsign, 15);
    config->radio_master_callsign[15] = '\0';
    
    /* Radio address table */
    for (int i = 0; i < RADIO_ADDR_TABLE_SIZE; i++) {
        if (i < CONFIG_LEGACY_TABLE_SIZE) {
            config->radio_addr_table_IP_begin[i] = CONF_radio_addr_table_IP_begin[i];
            config->radio_addr_table_IP_size[i] = CONF_radio_addr_table_IP_size[i];
            strncpy(config->radio_addr_table_callsign[i], CONF_radio_addr_table_callsign[i], 15);
            config->radio_addr_table_callsign[i][15] = '\0';
        } else {
            int e = i - CONFIG_LEGACY_TABLE_SIZE;
            config->radio_addr_table_IP_begin_ext[e] = CONF_radio_addr_table_IP_begin[i];
            config->radio_addr_table_IP_size_ext[e] = CONF_radio_addr_table_IP_size[i];
            strncpy(config->radio_addr_table_callsign_ext[e], CONF_radio_addr_table_callsign[i], 15);
            config->radio_addr_table_callsign_ext[e][15] = '\0';
        }
    }
    
    /* IP configuration */
    config->radio_IP_start = CONF_radio_IP_start;
    config->radio_IP_size = CONF_radio_IP_size;
    config->radio_IP_size_requested = CONF_radio_IP_size_requested;
    config->radio_static_IP_requested = CONF_radio_static_IP_requested;
    
    /* Signaling */
    config->signaling_period = CONF_signaling_period;
    config->radio_timeout_small = CONF_radio_timeout_small;
    config->radio_network_ID = CONF_radio_network_ID;
    config->frequency_HD = CONF_frequency_HD;
    config->freq_shift = CONF_freq_shift;
    config->radio_PA_PWR = CONF_radio_PA_PWR;
    config->master_down_IP = CONF_master_down_IP;
    config->telnet_routed = is_telnet_routed;
    config->is_master = is_TDMA_master ? 1 : 0;
    config->mac_ls_bytes = (uint16_t)((CONF_modem_MAC[4] << 8) | CONF_modem_MAC[5]);
    config->telnet_last_active = is_telnet_active ? 1 : 0;
    config->transmission_method = CONF_transmission_method;
    
    /* Calculate CRC */
    config->crc32 = Config_Calculate_CRC32(config);
}

/**
 * @brief Erase a flash page
 */
static HAL_StatusTypeDef Config_Flash_ErasePage(uint32_t page)
{
    HAL_StatusTypeDef status;
    FLASH_EraseInitTypeDef erase_init;
    uint32_t page_error = 0;
    
    /* Unlock flash */
    HAL_FLASH_Unlock();
    
    /* Configure erase */
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
    erase_init.Banks = FLASH_BANK_1;
    erase_init.Page = page;
    erase_init.NbPages = 1;
    
    /* Erase page */
    status = HAL_FLASHEx_Erase(&erase_init, &page_error);
    
    /* Lock flash */
    HAL_FLASH_Lock();
    
    return status;
}

/**
 * @brief Write configuration to flash page
 */
static HAL_StatusTypeDef Config_Flash_WritePage(uint32_t addr, const FlashConfig_t *config)
{
    HAL_StatusTypeDef status = HAL_OK;
    const uint8_t *src = (const uint8_t *)config;
    uint32_t num_words = (sizeof(FlashConfig_t) + 7) / 8;  /* Round up to 64-bit words */
    
    /* Unlock flash */
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    
    /* Write data as 64-bit words (memcpy: the packed struct is not 8-byte aligned,
     * and the last word is padded with erased-state 0xFF) */
    for (uint32_t i = 0; i < num_words && status == HAL_OK; i++) {
        uint64_t word = ~0ULL;
        uint32_t n = sizeof(FlashConfig_t) - (i * 8);
        memcpy(&word, src + (i * 8), (n < 8) ? n : 8);
        status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + (i * 8), word);
    }
    
    /* Lock flash */
    HAL_FLASH_Lock();
    
    return status;
}

/* Public functions ----------------------------------------------------------*/

/**
 * @brief Initialize flash configuration module
 */
HAL_StatusTypeDef Config_Flash_Init(void)
{
    /* Just verify flash is accessible */
    return HAL_OK;
}

/**
 * @brief Bytes covered by an image of this version: v1/v2 images end at CONFIG_V2_SIZE
 *        (the flash beyond is erased 0xFF and not part of their CRC).
 */
static uint32_t Config_ImageSize(const FlashConfig_t *config)
{
    return (config->version >= 3) ? (uint32_t)sizeof(FlashConfig_t) : CONFIG_V2_SIZE;
}

/**
 * @brief Calculate CRC32 of configuration data
 */
uint32_t Config_Calculate_CRC32(const FlashConfig_t *config)
{
    uint32_t crc = 0xFFFFFFFF;
    const uint8_t *data = (const uint8_t *)config;
    uint32_t size = Config_ImageSize(config);
    
    /* Calculate CRC over the image except the header */
    /* Skip first 12 bytes (magic, version, crc32) */
    for (size_t i = 12; i < size; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320;
            } else {
                crc >>= 1;
            }
        }
    }
    
    return ~crc;
}

/**
 * @brief Verify flash configuration integrity
 */
HAL_StatusTypeDef Config_Flash_Verify(uint32_t addr)
{
    const FlashConfig_t *config = (const FlashConfig_t *)addr;
    uint32_t calculated_crc;
    
    /* Check magic number */
    if (config->magic != CONFIG_MAGIC_NUMBER) {
        return HAL_ERROR;
    }
    
    /* Check version */
    if (config->version < CONFIG_VERSION_MIN || config->version > CONFIG_VERSION) {
        return HAL_ERROR;
    }
    
    /* Verify CRC */
    calculated_crc = Config_Calculate_CRC32(config);
    if (calculated_crc != config->crc32) {
        return HAL_ERROR;
    }
    
    return HAL_OK;
}

/**
 * @brief Load configuration from flash
 */
HAL_StatusTypeDef Config_Flash_Load(void)
{
    const FlashConfig_t *flash_config = NULL;
    HAL_StatusTypeDef result = HAL_OK;
    int resave = 0;
    int from_backup = 0;
    
    if (Config_Flash_Verify(FLASH_CONFIG_BASE_ADDR) == HAL_OK) {
        flash_config = (const FlashConfig_t *)FLASH_CONFIG_BASE_ADDR;
    } else if (Config_Flash_Verify(FLASH_CONFIG_BACKUP_ADDR) == HAL_OK) {
        flash_config = (const FlashConfig_t *)FLASH_CONFIG_BACKUP_ADDR;
        from_backup = 1;
    }
    
    if (flash_config != NULL) {
        resave = Config_ApplyToGlobals(flash_config);
        if (from_backup) resave = 1;             /* restore the main page from the backup */
    } else {
        /* No valid config found: factory defaults (+ new MAC), saved so the MAC persists */
        Config_LoadDefaults();
        CONF_modem_MAC[4] = (uint8_t)(Config_GenerateMacLS() >> 8);
        CONF_modem_MAC[5] = (uint8_t)(Config_GenerateMacLS() & 0xFF);
        resave = 1;
        result = HAL_ERROR;                      /* Indicate defaults were loaded */
    }

    Config_PostLoad();
    if (resave) {
        (void)Config_Flash_Save();               /* before the scheduler: radio is not running */
    }
    return result;
}

/**
 * @brief Save current configuration to flash
 */
HAL_StatusTypeDef Config_Flash_Save(void)
{
    HAL_StatusTypeDef status;
    FlashConfig_t temp_config;  /* Temporary buffer on stack */
    extern SemaphoreHandle_t xConfigMutex;
    int sched = (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING);
    int mutex_taken = 0;

    if (sched && xConfigMutex != NULL) {
        if (xSemaphoreTake(xConfigMutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
            return HAL_BUSY;
        }
        mutex_taken = 1;
    }

    /* Flash erase/program stalls instruction fetch (single-bank L432) for tens of ms,
     * which would delay the radio ISRs in the middle of a burst. Like the radio
     * reconfiguration paths, stop the radio around the write and restart it afterwards.
     * Interrupts stay enabled: HAL's flash timeouts need the tick. */
    if (sched) {
        Radio_OffIfNecessary(0);
    }

    Config_CopyFromGlobals(&temp_config);
    
    /* Erase and write main page */
    status = Config_Flash_ErasePage(FLASH_CONFIG_PAGE);
    if (status == HAL_OK) {
        status = Config_Flash_WritePage(FLASH_CONFIG_BASE_ADDR, &temp_config);
    }
    
    /* If main page write successful, also update backup */
    if (status == HAL_OK) {
        if (Config_Flash_ErasePage(FLASH_CONFIG_BACKUP_PAGE) == HAL_OK) {
            (void)Config_Flash_WritePage(FLASH_CONFIG_BACKUP_ADDR, &temp_config);
        }
    }

    if (sched) {
        Radio_RestartIfNecessary(0, 0, 0);
    }
    if (mutex_taken) {
        xSemaphoreGive(xConfigMutex);
    }
    return status;
}

/**
 * @brief Restore factory default configuration
 */
HAL_StatusTypeDef Config_Flash_FactoryReset(void)
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        Radio_OffIfNecessary(1);                   /* state flag must match the hardware */
    }

    /* Load defaults into global variables (the MAC LS bytes are re-derived, not cleared) */
    Config_LoadDefaults();
    CONF_modem_MAC[4] = (uint8_t)(Config_GenerateMacLS() >> 8);
    CONF_modem_MAC[5] = (uint8_t)(Config_GenerateMacLS() & 0xFF);
    Config_PostLoad();
    
    /* Save to flash */
    return Config_Flash_Save();
}
