#pragma once

#include <stdint.h>

#include "esp_lcd_st77916.h"

#ifdef __cplusplus
extern "C" {
#endif

// Waveshare's table for panels whose ID register 0x04 reads 00 02 7F 7F.
const st77916_lcd_init_cmd_t* ws185c_st77916_init_cmds_id0002(void);
uint16_t ws185c_st77916_init_cmds_id0002_count(void);

#ifdef __cplusplus
}
#endif
