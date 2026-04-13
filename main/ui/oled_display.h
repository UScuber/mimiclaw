#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t oled_display_init(void);
bool oled_display_ready(void);
esp_err_t oled_display_clear(void);
esp_err_t oled_display_write_line(int line, const char *text);
