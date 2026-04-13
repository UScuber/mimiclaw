#include "tools/tool_discord_channel.h"
#include "discord/discord_bot.h"
#include "mimi_config.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "cJSON.h"

static const char *json_get_string(cJSON *root, const char *key)
{
    cJSON *item = cJSON_GetObjectItem(root, key);
    if (item && cJSON_IsString(item)) return item->valuestring;
    return NULL;
}

static void write_error(char *output, size_t output_size, const char *msg)
{
    snprintf(output, output_size, "{\"ok\":false,\"error\":\"%s\"}", msg ? msg : "error");
}

static bool discord_channel_registered(const char *channel_id)
{
    if (!channel_id || !channel_id[0]) return false;

    discord_channel_t chans[MIMI_DISCORD_MAX_CHANNELS] = {0};
    size_t count = 0;
    if (discord_get_channels(chans, MIMI_DISCORD_MAX_CHANNELS, &count) != ESP_OK) {
        return false;
    }

    for (size_t i = 0; i < count; i++) {
        if (strcmp(chans[i].id, channel_id) == 0) {
            return true;
        }
    }
    return false;
}

static esp_err_t write_discord_channel_list(char *output, size_t output_size)
{
    discord_channel_t chans[MIMI_DISCORD_MAX_CHANNELS] = {0};
    size_t count = 0;
    esp_err_t err = discord_get_channels(chans, MIMI_DISCORD_MAX_CHANNELS, &count);
    if (err != ESP_OK) {
        write_error(output, output_size, "failed to list discord channels");
        return err;
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        write_error(output, output_size, "out of memory");
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "command", "discord_channel_list");
    cJSON_AddNumberToObject(resp, "count", (double)count);

    cJSON *arr = cJSON_AddArrayToObject(resp, "channels");
    if (!arr) {
        cJSON_Delete(resp);
        write_error(output, output_size, "out of memory");
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) {
            cJSON_Delete(resp);
            write_error(output, output_size, "out of memory");
            return ESP_ERR_NO_MEM;
        }

        char last_seen[32] = {0};
        snprintf(last_seen, sizeof(last_seen), "%" PRIu64, chans[i].last_seen);

        cJSON_AddStringToObject(item, "id", chans[i].id);
        cJSON_AddStringToObject(item, "last_seen", last_seen);
        cJSON_AddItemToArray(arr, item);
    }

    char *json = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    if (!json) {
        write_error(output, output_size, "out of memory");
        return ESP_ERR_NO_MEM;
    }

    snprintf(output, output_size, "%s", json);
    free(json);
    return ESP_OK;
}

esp_err_t tool_discord_channel_execute(const char *input_json, char *output, size_t output_size)
{
    cJSON *root = input_json ? cJSON_Parse(input_json) : NULL;
    const char *command = root ? json_get_string(root, "command") : NULL;
    const char *channel_id = root ? json_get_string(root, "channel_id") : NULL;

    if (!command || !command[0]) {
        write_error(output, output_size, "missing command");
        if (root) cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(command, "discord_channel_add") == 0) {
        if (!channel_id || !channel_id[0]) {
            write_error(output, output_size, "missing channel_id");
            if (root) cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }

        bool already_registered = discord_channel_registered(channel_id);
        esp_err_t err = discord_add_channel(channel_id);
        if (err != ESP_OK) {
            if (err == ESP_ERR_NO_MEM) {
                write_error(output, output_size, "discord channel slots full");
            } else {
                write_error(output, output_size, "failed to add discord channel");
            }
            if (root) cJSON_Delete(root);
            return err;
        }

        snprintf(output, output_size,
                 "{\"ok\":true,\"command\":\"discord_channel_add\",\"channel_id\":\"%s\",\"already_registered\":%s}",
                 channel_id, already_registered ? "true" : "false");
        if (root) cJSON_Delete(root);
        return ESP_OK;
    }

    if (strcmp(command, "discord_channel_remove") == 0) {
        if (!channel_id || !channel_id[0]) {
            write_error(output, output_size, "missing channel_id");
            if (root) cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }

        esp_err_t err = discord_remove_channel(channel_id);
        if (err != ESP_OK) {
            if (err == ESP_ERR_NOT_FOUND) {
                write_error(output, output_size, "discord channel not found");
            } else {
                write_error(output, output_size, "failed to remove discord channel");
            }
            if (root) cJSON_Delete(root);
            return err;
        }

        snprintf(output, output_size,
                 "{\"ok\":true,\"command\":\"discord_channel_remove\",\"channel_id\":\"%s\"}",
                 channel_id);
        if (root) cJSON_Delete(root);
        return ESP_OK;
    }

    if (strcmp(command, "discord_channel_list") == 0) {
        esp_err_t err = write_discord_channel_list(output, output_size);
        if (root) cJSON_Delete(root);
        return err;
    }

    if (strcmp(command, "discord_channel_clear") == 0) {
        esp_err_t err = discord_clear_channels();
        if (err != ESP_OK) {
            write_error(output, output_size, "failed to clear discord channels");
            if (root) cJSON_Delete(root);
            return err;
        }

        snprintf(output, output_size,
                 "{\"ok\":true,\"command\":\"discord_channel_clear\"}");
        if (root) cJSON_Delete(root);
        return ESP_OK;
    }

    write_error(output, output_size, "unsupported command");
    if (root) cJSON_Delete(root);
    return ESP_ERR_INVALID_ARG;
}
