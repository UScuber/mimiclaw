#include "tools/tool_oled.h"
#include "ui/oled_display.h"

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "cJSON.h"

static const char *json_get_string(cJSON *root, const char *key)
{
    cJSON *item = cJSON_GetObjectItem(root, key);
    if (item && cJSON_IsString(item)) return item->valuestring;
    return NULL;
}

static int json_get_int(cJSON *root, const char *key, int def)
{
    cJSON *item = cJSON_GetObjectItem(root, key);
    if (item && cJSON_IsNumber(item)) return item->valueint;
    return def;
}

static bool json_get_bool(cJSON *root, const char *key, bool def)
{
    cJSON *item = cJSON_GetObjectItem(root, key);
    if (item && cJSON_IsBool(item)) return cJSON_IsTrue(item);
    return def;
}

esp_err_t tool_oled_write_execute(const char *input_json, char *output, size_t output_size)
{
    cJSON *root = input_json ? cJSON_Parse(input_json) : NULL;
    const char *text = root ? json_get_string(root, "text") : NULL;
    int line = root ? json_get_int(root, "line", 0) : 0;
    bool clear = root ? json_get_bool(root, "clear", false) : false;
    bool wrote = false;

    /* Be tolerant to malformed/quoted CLI JSON: clear screen instead of hard fail. */
    if (!clear && (!text || !text[0])) {
        clear = true;
    }

    esp_err_t err = oled_display_init();
    if (err != ESP_OK) {
        snprintf(output, output_size,
                 "Error: OLED init failed (%s). Check I2C pins/address in mimi_config.h",
                 esp_err_to_name(err));
        if (root) cJSON_Delete(root);
        return err;
    }

    if (clear) {
        err = oled_display_clear();
        if (err != ESP_OK) {
            snprintf(output, output_size, "Error: OLED clear failed (%s)", esp_err_to_name(err));
            if (root) cJSON_Delete(root);
            return err;
        }
    }

    if (text && text[0]) {
        err = oled_display_write_line(line, text);
        if (err != ESP_OK) {
            snprintf(output, output_size, "Error: OLED write failed (%s)", esp_err_to_name(err));
            if (root) cJSON_Delete(root);
            return err;
        }
        wrote = true;
    }

    snprintf(output, output_size,
             "{\"ok\":true,\"line\":%d,\"clear\":%s,\"wrote\":%s}",
             line, clear ? "true" : "false", wrote ? "true" : "false");

    if (root) cJSON_Delete(root);
    return ESP_OK;
}
