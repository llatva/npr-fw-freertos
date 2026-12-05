/**
 ******************************************************************************
 * @file    firmware_version.h
 * @brief   Centralized firmware version definition
 ******************************************************************************
 */

#ifndef FIRMWARE_VERSION_H
#define FIRMWARE_VERSION_H

/* Semantic version components: major.minor.subminor */
#define FW_VERSION_MAJOR      1
#define FW_VERSION_MINOR      8
#define FW_VERSION_SUBMINOR   2

#define FW_VER_STR2(x) #x
#define FW_VER_STR(x) FW_VER_STR2(x)

#define FW_VERSION_SEMVER \
    FW_VER_STR(FW_VERSION_MAJOR) \
    "." FW_VER_STR(FW_VERSION_MINOR) \
    "." FW_VER_STR(FW_VERSION_SUBMINOR)

/* Product-facing firmware version string used by CLI/banner/SNMP outputs. */
#define FW_VERSION "NPR-FreeRTOS-fw-" FW_VERSION_SEMVER

#endif /* FIRMWARE_VERSION_H */
