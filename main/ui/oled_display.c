#include "ui/oled_display.h"
#include "mimi_config.h"

#include <string.h>
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "soc/soc_caps.h"
#include "ssd1306_fonts.h"

static const char *TAG = "oled";

#define OLED_VISIBLE_WIDTH   72
#define OLED_VISIBLE_HEIGHT  40
#define OLED_COL_OFFSET      28
#define OLED_PAGES           ((OLED_VISIBLE_HEIGHT + 7) / 8)
#define OLED_FB_BYTES        (OLED_VISIBLE_WIDTH * OLED_PAGES)
#define OLED_FONT_SIZE       12
#define OLED_CHAR_WIDTH      (OLED_FONT_SIZE / 2)
#define OLED_MAX_LINES       (OLED_VISIBLE_HEIGHT / OLED_FONT_SIZE)
#define OLED_MAX_LINE_CHARS  (OLED_VISIBLE_WIDTH / OLED_CHAR_WIDTH)
#define OLED_I2C_TIMEOUT_MS  1000

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static uint8_t s_fb[OLED_FB_BYTES];
static bool s_ready = false;
static i2c_port_num_t s_oled_port = MIMI_OLED_I2C_PORT;
static uint16_t s_oled_addr = MIMI_OLED_I2C_ADDR;

static esp_err_t oled_tx(const uint8_t *buf, size_t len)
{
    if (!s_dev) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = i2c_master_transmit(s_dev, buf, len, OLED_I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        return ESP_OK;
    }

    if ((err == ESP_ERR_INVALID_STATE || err == ESP_ERR_TIMEOUT) && s_bus) {
        i2c_master_bus_reset(s_bus);
        err = i2c_master_transmit(s_dev, buf, len, OLED_I2C_TIMEOUT_MS);
    }

    return err;
}

static esp_err_t oled_write_cmd(uint8_t cmd)
{
    uint8_t pkt[2] = {0x00, cmd};
    return oled_tx(pkt, sizeof(pkt));
}

static esp_err_t oled_write_cmds(const uint8_t *cmds, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        esp_err_t err = oled_write_cmd(cmds[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t oled_write_data(const uint8_t *data, size_t len)
{
    uint8_t pkt[1 + 16];
    pkt[0] = 0x40;

    while (len > 0) {
        size_t chunk = (len > 16) ? 16 : len;
        memcpy(&pkt[1], data, chunk);
        esp_err_t err = oled_tx(pkt, chunk + 1);
        if (err != ESP_OK) {
            return err;
        }
        data += chunk;
        len -= chunk;
    }

    return ESP_OK;
}

static void oled_set_pixel(int x, int y, bool on)
{
    if (x < 0 || x >= OLED_VISIBLE_WIDTH || y < 0 || y >= OLED_VISIBLE_HEIGHT) {
        return;
    }

    int page = y / 8;
    int idx = page * OLED_VISIBLE_WIDTH + x;
    uint8_t bit = (uint8_t)(1U << (y % 8));
    if (on) {
        s_fb[idx] |= bit;
    } else {
        s_fb[idx] &= (uint8_t)~bit;
    }
}

static void oled_clear_rect(int x1, int y1, int x2, int y2)
{
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= OLED_VISIBLE_WIDTH) x2 = OLED_VISIBLE_WIDTH - 1;
    if (y2 >= OLED_VISIBLE_HEIGHT) y2 = OLED_VISIBLE_HEIGHT - 1;

    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++) {
            oled_set_pixel(x, y, false);
        }
    }
}

static void oled_draw_char_6x12(int x, int y, char ch)
{
    unsigned char uch = (unsigned char)ch;
    if (uch < 32 || uch > 126) {
        uch = '?';
    }

    const uint8_t *glyph = c_chFont1206[uch - 32];

    for (int col = 0; col < 6; col++) {
        uint8_t upper = glyph[col * 2];
        uint8_t lower = glyph[col * 2 + 1];

        for (int bit = 0; bit < 8; bit++) {
            bool on = (upper & (0x80 >> bit)) != 0;
            oled_set_pixel(x + col, y + bit, on);
        }
        for (int bit = 0; bit < 4; bit++) {
            bool on = (lower & (0x80 >> bit)) != 0;
            oled_set_pixel(x + col, y + 8 + bit, on);
        }
    }
}

static esp_err_t oled_refresh(void)
{
    for (int page = 0; page < OLED_PAGES; page++) {
        uint8_t set_pos[3] = {
            (uint8_t)(0xB0 | page),
            (uint8_t)(0x00 | (OLED_COL_OFFSET & 0x0F)),
            (uint8_t)(0x10 | ((OLED_COL_OFFSET >> 4) & 0x0F)),
        };
        esp_err_t err = oled_write_cmds(set_pos, sizeof(set_pos));
        if (err != ESP_OK) {
            return err;
        }

        err = oled_write_data(&s_fb[page * OLED_VISIBLE_WIDTH], OLED_VISIBLE_WIDTH);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t oled_try_i2c_target(i2c_port_num_t port, uint16_t addr, bool *reused_bus)
{
    i2c_master_bus_handle_t bus = NULL;
    i2c_master_dev_handle_t dev = NULL;
    bool bus_owned = false;
    bool reused = false;

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = port,
        .sda_io_num = MIMI_OLED_I2C_SDA_GPIO,
        .scl_io_num = MIMI_OLED_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err == ESP_OK) {
        bus_owned = true;
    } else if (err == ESP_ERR_INVALID_STATE) {
        err = i2c_master_get_bus_handle(port, &bus);
        if (err == ESP_OK) {
            reused = true;
        }
    }
    if (err != ESP_OK) {
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = MIMI_OLED_I2C_FREQ_HZ,
    };
    err = i2c_master_bus_add_device(bus, &dev_cfg, &dev);
    if (err != ESP_OK) {
        if (bus_owned) {
            i2c_del_master_bus(bus);
        }
        return err;
    }

    err = i2c_master_probe(bus, addr, OLED_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        i2c_master_bus_rm_device(dev);
        if (bus_owned) {
            i2c_del_master_bus(bus);
        }
        return err;
    }

    s_bus = bus;
    s_dev = dev;
    s_oled_port = port;
    s_oled_addr = addr;
    if (reused_bus) {
        *reused_bus = reused;
    }
    return ESP_OK;
}

static esp_err_t oled_i2c_ensure(void)
{
    if (s_bus && s_dev) {
        return ESP_OK;
    }

    const uint16_t addr_candidates[] = {
        MIMI_OLED_I2C_ADDR,
        (MIMI_OLED_I2C_ADDR == 0x3C) ? 0x3D : 0x3C,
    };
    size_t addr_count = (addr_candidates[1] == addr_candidates[0]) ? 1 : 2;

    i2c_port_num_t port_candidates[SOC_HP_I2C_NUM];
    size_t port_count = 0;
    if (MIMI_OLED_I2C_PORT >= 0 && MIMI_OLED_I2C_PORT < SOC_HP_I2C_NUM) {
        port_candidates[port_count++] = MIMI_OLED_I2C_PORT;
    }
    for (int p = 0; p < SOC_HP_I2C_NUM; p++) {
        if (p == MIMI_OLED_I2C_PORT) {
            continue;
        }
        port_candidates[port_count++] = p;
    }

    esp_err_t last_err = ESP_ERR_NOT_FOUND;
    for (size_t pi = 0; pi < port_count; pi++) {
        for (size_t ai = 0; ai < addr_count; ai++) {
            bool reused_bus = false;
            esp_err_t err = oled_try_i2c_target(port_candidates[pi], addr_candidates[ai], &reused_bus);
            if (err == ESP_OK) {
                if (reused_bus) {
                    ESP_LOGW(TAG,
                             "Reusing existing I2C bus on port %d; verify pins SDA=%d SCL=%d",
                             s_oled_port, MIMI_OLED_I2C_SDA_GPIO, MIMI_OLED_I2C_SCL_GPIO);
                }
                if (s_oled_port != MIMI_OLED_I2C_PORT || s_oled_addr != MIMI_OLED_I2C_ADDR) {
                    ESP_LOGW(TAG,
                             "OLED detected via fallback (cfg port=%d addr=0x%02x -> active port=%d addr=0x%02x)",
                             MIMI_OLED_I2C_PORT, MIMI_OLED_I2C_ADDR,
                             s_oled_port, s_oled_addr);
                }
                return ESP_OK;
            }
            last_err = err;
        }
    }

    return last_err;
}

esp_err_t oled_display_init(void)
{
    if (s_ready && s_dev) {
        return ESP_OK;
    }

    if (!MIMI_OLED_ENABLED) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_err_t err = oled_i2c_ensure();
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "I2C init failed (cfg port=%d sda=%d scl=%d addr=0x%02x): %s",
                 MIMI_OLED_I2C_PORT, MIMI_OLED_I2C_SDA_GPIO,
                 MIMI_OLED_I2C_SCL_GPIO, MIMI_OLED_I2C_ADDR,
                 esp_err_to_name(err));
        return err;
    }

    const uint8_t init_cmds[] = {
        0xAE,       /* display off */
        0xD5, 0x80, /* clock divide */
        0xA8, 0x27, /* multiplex ratio (40px height) */
        0xD3, 0x00, /* display offset */
        0x40,       /* start line */
        0x8D, 0x14, /* charge pump on */
        0x20, 0x02, /* page addressing mode */
        0xA1,       /* segment remap */
        0xC8,       /* COM scan direction (matches expansion-board orientation) */
        0xDA, 0x12, /* COM pins */
        0x81, 0xCF, /* contrast */
        0xD9, 0xF1, /* pre-charge */
        0xDB, 0x40, /* vcomh */
        0xA4,       /* display follows RAM */
        0xA6,       /* normal display */
        0x2E,       /* stop scroll */
        0xAF,       /* display on */
    };

    err = oled_write_cmds(init_cmds, sizeof(init_cmds));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SSD1306 init sequence failed: %s", esp_err_to_name(err));
        return err;
    }

    memset(s_fb, 0, sizeof(s_fb));
    err = oled_refresh();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED clear/refresh failed: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "OLED ready (port=%d sda=%d scl=%d addr=0x%02x)",
             s_oled_port, MIMI_OLED_I2C_SDA_GPIO,
             MIMI_OLED_I2C_SCL_GPIO, s_oled_addr);
    return ESP_OK;
}

bool oled_display_ready(void)
{
    return s_ready && s_dev != NULL;
}

esp_err_t oled_display_clear(void)
{
    esp_err_t err = oled_display_init();
    if (err != ESP_OK) {
        return err;
    }

    memset(s_fb, 0, sizeof(s_fb));
    return oled_refresh();
}

esp_err_t oled_display_write_line(int line, const char *text)
{
    esp_err_t err = oled_display_init();
    if (err != ESP_OK) {
        return err;
    }

    if (line < 0 || line >= OLED_MAX_LINES) {
        return ESP_ERR_INVALID_ARG;
    }

    int y = line * OLED_FONT_SIZE;
    oled_clear_rect(0, y, OLED_VISIBLE_WIDTH - 1, y + OLED_FONT_SIZE - 1);

    if (text && text[0]) {
        char clipped[OLED_MAX_LINE_CHARS + 1];
        strncpy(clipped, text, OLED_MAX_LINE_CHARS);
        clipped[OLED_MAX_LINE_CHARS] = '\0';

        int x = 0;
        for (size_t i = 0; clipped[i] != '\0'; i++) {
            oled_draw_char_6x12(x, y, clipped[i]);
            x += OLED_CHAR_WIDTH;
            if (x > (OLED_VISIBLE_WIDTH - OLED_CHAR_WIDTH)) {
                break;
            }
        }
    }

    return oled_refresh();
}
