#include "sensor_service.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "driver/i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define I2C_PORT I2C_NUM_0
#define I2C_SDA_GPIO 21
#define I2C_SCL_GPIO 22
#define I2C_FREQ_HZ 100000
#define INA219_ADDR 0x40
#define INA219_REG_CONFIG 0x00
#define INA219_REG_BUS_VOLTAGE 0x02
#define INA219_REG_POWER 0x03
#define INA219_REG_CURRENT 0x04
#define INA219_REG_CALIBRATION 0x05
#define INA219_CALIBRATION_32V_2A 4096
#define INA219_CONFIG_32V_2A 0x399F
#define INA219_CURRENT_LSB_MA 0.1f
#define INA219_POWER_LSB_MW 2.0f
#define BMP280_ADDR_PRIMARY 0x76
#define BMP280_ADDR_SECONDARY 0x77
#define BMP280_CHIP_ID 0x58
#define BME280_CHIP_ID 0x60
#define BMP280_REG_CALIB 0x88
#define BMP280_REG_ID 0xD0
#define BMP280_REG_CONFIG 0xF5
#define BMP280_REG_CTRL_MEAS 0xF4
#define BMP280_REG_DATA 0xF7
#define SEA_LEVEL_PRESSURE_HPA 1013.25f

typedef struct {
    uint16_t dig_t1;
    int16_t dig_t2;
    int16_t dig_t3;
    uint16_t dig_p1;
    int16_t dig_p2;
    int16_t dig_p3;
    int16_t dig_p4;
    int16_t dig_p5;
    int16_t dig_p6;
    int16_t dig_p7;
    int16_t dig_p8;
    int16_t dig_p9;
    int32_t t_fine;
    bool loaded;
} bmp280_calib_t;

static const char *TAG = "sensor_service";
static float s_current_accumulator_ma;
static uint32_t s_current_count;
static bool s_i2c_ready;
static uint8_t s_i2c_device_count;
static bool s_ina219_detected;
static bool s_bmp280_detected;
static uint8_t s_bmp280_addr;
static bmp280_calib_t s_bmp280_calib;

static bool i2c_probe(uint8_t addr)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    if (cmd == NULL) {
        return false;
    }

    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_stop(cmd);
    esp_err_t err = i2c_master_cmd_begin(I2C_PORT, cmd, pdMS_TO_TICKS(40));
    i2c_cmd_link_delete(cmd);
    return err == ESP_OK;
}

static esp_err_t i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_write_read_device(I2C_PORT, addr, &reg, 1, data, len, pdMS_TO_TICKS(80));
}

static esp_err_t i2c_write_reg8(uint8_t addr, uint8_t reg, uint8_t value)
{
    uint8_t data[] = {reg, value};
    return i2c_master_write_to_device(I2C_PORT, addr, data, sizeof(data), pdMS_TO_TICKS(80));
}

static esp_err_t i2c_write_reg16_be(uint8_t addr, uint8_t reg, uint16_t value)
{
    uint8_t data[] = {reg, (uint8_t)(value >> 8), (uint8_t)value};
    return i2c_master_write_to_device(I2C_PORT, addr, data, sizeof(data), pdMS_TO_TICKS(80));
}

static esp_err_t i2c_read_u16_be(uint8_t addr, uint8_t reg, uint16_t *value)
{
    uint8_t data[2] = {0};
    esp_err_t err = i2c_read_reg(addr, reg, data, sizeof(data));
    if (err == ESP_OK) {
        *value = ((uint16_t)data[0] << 8) | data[1];
    }
    return err;
}

static uint16_t u16_le(const uint8_t *data)
{
    return ((uint16_t)data[1] << 8) | data[0];
}

static int16_t s16_le(const uint8_t *data)
{
    return (int16_t)u16_le(data);
}

static esp_err_t ina219_configure(void)
{
    esp_err_t err = i2c_write_reg16_be(INA219_ADDR, INA219_REG_CALIBRATION, INA219_CALIBRATION_32V_2A);
    if (err != ESP_OK) {
        return err;
    }
    return i2c_write_reg16_be(INA219_ADDR, INA219_REG_CONFIG, INA219_CONFIG_32V_2A);
}

static esp_err_t ina219_read(sensor_sample_t *sample)
{
    uint16_t bus_raw = 0;
    uint16_t current_raw = 0;
    uint16_t power_raw = 0;

    esp_err_t err = i2c_read_u16_be(INA219_ADDR, INA219_REG_BUS_VOLTAGE, &bus_raw);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_read_u16_be(INA219_ADDR, INA219_REG_CURRENT, &current_raw);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_read_u16_be(INA219_ADDR, INA219_REG_POWER, &power_raw);
    if (err != ESP_OK) {
        return err;
    }

    sample->voltage_v = (float)((bus_raw >> 3) * 4) / 1000.0f;
    sample->current_ma = (float)((int16_t)current_raw) * INA219_CURRENT_LSB_MA;
    sample->power_mw = (float)power_raw * INA219_POWER_LSB_MW;
    return ESP_OK;
}

static esp_err_t bmp280_load_calibration(uint8_t addr)
{
    uint8_t data[24] = {0};
    esp_err_t err = i2c_read_reg(addr, BMP280_REG_CALIB, data, sizeof(data));
    if (err != ESP_OK) {
        return err;
    }

    s_bmp280_calib.dig_t1 = u16_le(&data[0]);
    s_bmp280_calib.dig_t2 = s16_le(&data[2]);
    s_bmp280_calib.dig_t3 = s16_le(&data[4]);
    s_bmp280_calib.dig_p1 = u16_le(&data[6]);
    s_bmp280_calib.dig_p2 = s16_le(&data[8]);
    s_bmp280_calib.dig_p3 = s16_le(&data[10]);
    s_bmp280_calib.dig_p4 = s16_le(&data[12]);
    s_bmp280_calib.dig_p5 = s16_le(&data[14]);
    s_bmp280_calib.dig_p6 = s16_le(&data[16]);
    s_bmp280_calib.dig_p7 = s16_le(&data[18]);
    s_bmp280_calib.dig_p8 = s16_le(&data[20]);
    s_bmp280_calib.dig_p9 = s16_le(&data[22]);
    s_bmp280_calib.loaded = s_bmp280_calib.dig_t1 != 0 && s_bmp280_calib.dig_p1 != 0;
    return s_bmp280_calib.loaded ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t bmp280_configure(uint8_t addr)
{
    esp_err_t err = bmp280_load_calibration(addr);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_write_reg8(addr, BMP280_REG_CONFIG, 0xA0);
    if (err != ESP_OK) {
        return err;
    }

    return i2c_write_reg8(addr, BMP280_REG_CTRL_MEAS, 0x27);
}

static esp_err_t bmp280_read(sensor_sample_t *sample)
{
    if (!s_bmp280_calib.loaded || s_bmp280_addr == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t data[6] = {0};
    esp_err_t err = i2c_read_reg(s_bmp280_addr, BMP280_REG_DATA, data, sizeof(data));
    if (err != ESP_OK) {
        return err;
    }

    int32_t adc_p = ((int32_t)data[0] << 12) | ((int32_t)data[1] << 4) | ((int32_t)data[2] >> 4);
    int32_t adc_t = ((int32_t)data[3] << 12) | ((int32_t)data[4] << 4) | ((int32_t)data[5] >> 4);
    if (adc_t == 0x80000 || adc_p == 0x80000) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    int32_t var1 = ((((adc_t >> 3) - ((int32_t)s_bmp280_calib.dig_t1 << 1))) *
                    ((int32_t)s_bmp280_calib.dig_t2)) >>
                   11;
    int32_t var2 = (((((adc_t >> 4) - ((int32_t)s_bmp280_calib.dig_t1)) *
                       ((adc_t >> 4) - ((int32_t)s_bmp280_calib.dig_t1))) >>
                      12) *
                     ((int32_t)s_bmp280_calib.dig_t3)) >>
                    14;
    s_bmp280_calib.t_fine = var1 + var2;
    sample->temperature_c = (float)((s_bmp280_calib.t_fine * 5 + 128) >> 8) / 100.0f;

    int64_t p_var1 = (int64_t)s_bmp280_calib.t_fine - 128000;
    int64_t p_var2 = p_var1 * p_var1 * (int64_t)s_bmp280_calib.dig_p6;
    p_var2 = p_var2 + ((p_var1 * (int64_t)s_bmp280_calib.dig_p5) << 17);
    p_var2 = p_var2 + (((int64_t)s_bmp280_calib.dig_p4) << 35);
    p_var1 = ((p_var1 * p_var1 * (int64_t)s_bmp280_calib.dig_p3) >> 8) +
             ((p_var1 * (int64_t)s_bmp280_calib.dig_p2) << 12);
    p_var1 = (((((int64_t)1) << 47) + p_var1)) * ((int64_t)s_bmp280_calib.dig_p1) >> 33;
    if (p_var1 == 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    int64_t pressure = 1048576 - adc_p;
    pressure = (((pressure << 31) - p_var2) * 3125) / p_var1;
    p_var1 = (((int64_t)s_bmp280_calib.dig_p9) * (pressure >> 13) * (pressure >> 13)) >> 25;
    p_var2 = (((int64_t)s_bmp280_calib.dig_p8) * pressure) >> 19;
    pressure = ((pressure + p_var1 + p_var2) >> 8) + (((int64_t)s_bmp280_calib.dig_p7) << 4);

    float pressure_pa = (float)pressure / 256.0f;
    sample->pressure_hpa = pressure_pa / 100.0f;
    sample->altitude_m = 44330.0f * (1.0f - powf(sample->pressure_hpa / SEA_LEVEL_PRESSURE_HPA, 0.1903f));
    return ESP_OK;
}

static bool detect_bmp280_at(uint8_t addr)
{
    uint8_t bmp_id = 0;
    if (!i2c_probe(addr) || i2c_read_reg(addr, BMP280_REG_ID, &bmp_id, 1) != ESP_OK) {
        return false;
    }

    return bmp_id == BMP280_CHIP_ID || bmp_id == BME280_CHIP_ID;
}

static void scan_i2c_bus(bool log_result)
{
    s_i2c_device_count = 0;
    s_ina219_detected = false;
    s_bmp280_detected = false;
    s_bmp280_addr = 0;
    memset(&s_bmp280_calib, 0, sizeof(s_bmp280_calib));

    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        if (i2c_probe(addr)) {
            s_i2c_device_count++;
        }
    }

    s_ina219_detected = i2c_probe(INA219_ADDR);
    if (s_ina219_detected && ina219_configure() != ESP_OK) {
        s_ina219_detected = false;
    }

    if (detect_bmp280_at(BMP280_ADDR_PRIMARY)) {
        s_bmp280_addr = BMP280_ADDR_PRIMARY;
    } else if (detect_bmp280_at(BMP280_ADDR_SECONDARY)) {
        s_bmp280_addr = BMP280_ADDR_SECONDARY;
    }

    if (s_bmp280_addr != 0 && bmp280_configure(s_bmp280_addr) == ESP_OK) {
        s_bmp280_detected = true;
    }

    if (log_result) {
        ESP_LOGI(TAG, "I2C scan: devices=%u ina219=%s bmp280=%s addr=0x%02x",
                 s_i2c_device_count,
                 s_ina219_detected ? "yes" : "no",
                 s_bmp280_detected ? "yes" : "no",
                 s_bmp280_addr);
    }
}

esp_err_t sensor_service_init(void)
{
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_FREQ_HZ,
    };

    esp_err_t err = i2c_param_config(I2C_PORT, &conf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "I2C param config failed: %s", esp_err_to_name(err));
        return ESP_OK;
    }

    err = i2c_driver_install(I2C_PORT, conf.mode, 0, 0, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "I2C driver install failed, using fallback telemetry: %s", esp_err_to_name(err));
        return ESP_OK;
    }

    s_i2c_ready = true;
    scan_i2c_bus(true);
    ESP_LOGI(TAG, "I2C ready on SDA=%d SCL=%d", I2C_SDA_GPIO, I2C_SCL_GPIO);
    return ESP_OK;
}

esp_err_t sensor_service_read(sensor_sample_t *out_sample)
{
    if (out_sample == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out_sample, 0, sizeof(*out_sample));

    if (!s_i2c_ready) {
        return ESP_OK;
    }

    if (s_ina219_detected && ina219_read(out_sample) != ESP_OK) {
        s_ina219_detected = false;
    }

    if (s_bmp280_detected && bmp280_read(out_sample) != ESP_OK) {
        s_bmp280_detected = false;
    }

    if (!s_ina219_detected || !s_bmp280_detected) {
        static int64_t s_last_rescan_ms;
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms - s_last_rescan_ms > 10000) {
            s_last_rescan_ms = now_ms;
            scan_i2c_bus(true);
            if (s_ina219_detected) {
                (void)ina219_read(out_sample);
            }
            if (s_bmp280_detected) {
                (void)bmp280_read(out_sample);
            }
        }
    }

    out_sample->i2c_device_count = s_i2c_device_count;
    out_sample->ina219_detected = s_ina219_detected;
    out_sample->bmp280_detected = s_bmp280_detected;
    out_sample->valid = s_ina219_detected || s_bmp280_detected;

    if (s_ina219_detected) {
        s_current_accumulator_ma += out_sample->current_ma;
        s_current_count++;
        out_sample->avg_current_ma = s_current_accumulator_ma / (float)s_current_count;
    }

    return ESP_OK;
}
