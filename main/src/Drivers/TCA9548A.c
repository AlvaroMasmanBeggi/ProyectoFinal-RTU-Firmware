/**
 * @file TCA9548A.c
 * @brief Implementación del driver I2C para el switch/multiplexor TI TCA9548A.
 */

#include "TCA9548A.h"
#include "esp_log.h"

static const char *TAG = "TCA9548A";

/* Handle del bus I2C2 guardado en tca9548a_init() para sondas (probe/scan).
 * Nota: TCA9548A_dev e I2C2_Mutex se definen en app_main.c (Opción A del proyecto). */
static i2c_master_bus_handle_t s_bus_handle = NULL;

/* =========================================================================
 * Helpers internos de sincronización y acceso crudo (registro único)
 * ========================================================================= */

static inline esp_err_t tca9548a_lock(uint32_t timeout_ms)
{
#if USE_MUTEX
    if (I2C2_Mutex == NULL) {
        ESP_LOGE(TAG, "I2C2_Mutex no inicializado");
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(I2C2_Mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "Timeout esperando I2C2_Mutex");
        return ESP_ERR_TIMEOUT;
    }
#else
    (void)timeout_ms;
#endif
    return ESP_OK;
}

static inline void tca9548a_unlock(void)
{
#if USE_MUTEX
    if (I2C2_Mutex != NULL) {
        xSemaphoreGive(I2C2_Mutex);
    }
#endif
}

/**
 * Escritura directa de 1 byte al registro de control (sin dirección de sub-registro).
 * Al finalizar con STOP, el TCA9548A actualiza las llaves SCn/SDn (Sección 7.5.4).
 */
static esp_err_t tca9548a_write_raw_nolock(uint8_t mask)
{
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit(TCA9548A_dev, &mask, 1, TCA9548A_I2C_TIMEOUT_MS);
}

/**
 * Lectura directa de 1 byte desde el registro de control (sin escritura previa).
 */
static esp_err_t tca9548a_read_raw_nolock(uint8_t *mask)
{
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (mask == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return i2c_master_receive(TCA9548A_dev, mask, 1, TCA9548A_I2C_TIMEOUT_MS);
}

/* =========================================================================
 * Inicialización y configuración
 * ========================================================================= */

esp_err_t tca9548a_init(i2c_master_bus_handle_t bus_handle)
{
    if (bus_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (TCA9548A_dev != NULL) {
        s_bus_handle = bus_handle;
        return ESP_OK;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = TCA9548A_I2C_ADDR,
        .scl_speed_hz    = TCA9548A_I2C_FREQ_HZ,
    };

    esp_err_t err = i2c_master_bus_add_device(bus_handle, &dev_cfg, &TCA9548A_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error registrando TCA9548A (0x%02X) en I2C2: %s",
                 TCA9548A_I2C_ADDR, esp_err_to_name(err));
        return err;
    }

    s_bus_handle = bus_handle;
    ESP_LOGI(TAG, "TCA9548A registrado en I2C2 (addr=0x%02X, clk=%u Hz)",
             TCA9548A_I2C_ADDR, TCA9548A_I2C_FREQ_HZ);
    return ESP_OK;
}

esp_err_t tca9548a_probe(uint32_t timeout_ms)
{
    if (s_bus_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    int probe_to = (timeout_ms == 0) ? TCA9548A_I2C_TIMEOUT_MS : (int)timeout_ms;

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_master_probe(s_bus_handle, TCA9548A_I2C_ADDR, probe_to);
    tca9548a_unlock();
    return err;
}

esp_err_t tca9548a_config(const tca9548a_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (TCA9548A_dev == NULL || s_bus_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    if (cfg->verify_presence) {
        err = i2c_master_probe(s_bus_handle, TCA9548A_I2C_ADDR, TCA9548A_I2C_TIMEOUT_MS);
        if (err != ESP_OK) {
            tca9548a_unlock();
            ESP_LOGE(TAG, "TCA9548A no responde en 0x%02X (%s). Verificar +3V3D/EXP_ON y pull-ups I2C2.",
                     TCA9548A_I2C_ADDR, esp_err_to_name(err));
            return err;
        }
    }

    err = tca9548a_write_raw_nolock(cfg->initial_mask);
    tca9548a_unlock();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error escribiendo máscara inicial 0x%02X: %s",
                 cfg->initial_mask, esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "TCA9548A configurado (máscara inicial=0x%02X)", cfg->initial_mask);
    return ESP_OK;
}

/* =========================================================================
 * Bloqueo explícito y primitivas _nolock para uso compuesto
 * ========================================================================= */

esp_err_t tca9548a_bus_lock(uint32_t timeout_ms)
{
    return tca9548a_lock(timeout_ms);
}

void tca9548a_bus_unlock(void)
{
    tca9548a_unlock();
}

esp_err_t tca9548a_set_channels_mask_nolock(uint8_t mask)
{
    return tca9548a_write_raw_nolock(mask);
}

esp_err_t tca9548a_select_channel_nolock(tca9548a_channel_t ch)
{
    if (ch >= TCA9548A_CH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    return tca9548a_write_raw_nolock(TCA9548A_CH_MASK(ch));
}

esp_err_t tca9548a_disable_all_nolock(void)
{
    return tca9548a_write_raw_nolock(TCA9548A_CH_MASK_NONE);
}

/* =========================================================================
 * Control de canales (protegido por I2C2_Mutex)
 * ========================================================================= */

esp_err_t tca9548a_set_channels_mask(uint8_t mask)
{
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    err = tca9548a_write_raw_nolock(mask);
    tca9548a_unlock();
    return err;
}

esp_err_t tca9548a_select_channel(tca9548a_channel_t ch)
{
    if (ch >= TCA9548A_CH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    return tca9548a_set_channels_mask(TCA9548A_CH_MASK(ch));
}

esp_err_t tca9548a_get_channels_mask(uint8_t *mask)
{
    if (mask == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    err = tca9548a_read_raw_nolock(mask);
    tca9548a_unlock();
    return err;
}

esp_err_t tca9548a_enable_channel(tca9548a_channel_t ch)
{
    if (ch >= TCA9548A_CH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t curr_mask = 0;
    err = tca9548a_read_raw_nolock(&curr_mask);
    if (err == ESP_OK) {
        uint8_t new_mask = (uint8_t)(curr_mask | TCA9548A_CH_MASK(ch));
        if (new_mask != curr_mask) {
            err = tca9548a_write_raw_nolock(new_mask);
        }
    }

    tca9548a_unlock();
    return err;
}

esp_err_t tca9548a_disable_channel(tca9548a_channel_t ch)
{
    if (ch >= TCA9548A_CH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (TCA9548A_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t curr_mask = 0;
    err = tca9548a_read_raw_nolock(&curr_mask);
    if (err == ESP_OK) {
        uint8_t new_mask = (uint8_t)(curr_mask & (uint8_t)(~TCA9548A_CH_MASK(ch)));
        if (new_mask != curr_mask) {
            err = tca9548a_write_raw_nolock(new_mask);
        }
    }

    tca9548a_unlock();
    return err;
}

esp_err_t tca9548a_disable_all(void)
{
    return tca9548a_set_channels_mask(TCA9548A_CH_MASK_NONE);
}

esp_err_t tca9548a_is_channel_enabled(tca9548a_channel_t ch, bool *enabled)
{
    if (ch >= TCA9548A_CH_MAX || enabled == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t mask = 0;
    esp_err_t err = tca9548a_get_channels_mask(&mask);
    if (err != ESP_OK) {
        return err;
    }

    *enabled = ((mask & TCA9548A_CH_MASK(ch)) != 0U);
    return ESP_OK;
}

esp_err_t tca9548a_scan_channel(tca9548a_channel_t ch,
                                uint8_t *found_addrs,
                                size_t max_addrs,
                                size_t *num_found)
{
    if (ch >= TCA9548A_CH_MAX || num_found == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (max_addrs > 0 && found_addrs == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (TCA9548A_dev == NULL || s_bus_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    *num_found = 0;

    esp_err_t err = tca9548a_lock(I2C_MUTEX_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t prev_mask = 0;
    err = tca9548a_read_raw_nolock(&prev_mask);
    if (err != ESP_OK) {
        tca9548a_unlock();
        return err;
    }

    err = tca9548a_write_raw_nolock(TCA9548A_CH_MASK(ch));
    if (err != ESP_OK) {
        tca9548a_unlock();
        return err;
    }

    size_t stored = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        /* Omitir la propia dirección del switch upstream (0x70) */
        if (addr == TCA9548A_I2C_ADDR) {
            continue;
        }
        if (i2c_master_probe(s_bus_handle, addr, TCA9548A_PROBE_TIMEOUT_MS) == ESP_OK) {
            if (found_addrs != NULL && stored < max_addrs) {
                found_addrs[stored] = addr;
                stored++;
            }
        }
    }

    *num_found = stored;

    esp_err_t restore_err = tca9548a_write_raw_nolock(prev_mask);
    if (restore_err != ESP_OK) {
        ESP_LOGW(TAG, "No se pudo restaurar la máscara previa 0x%02X: %s",
                 prev_mask, esp_err_to_name(restore_err));
    }

    tca9548a_unlock();
    return ESP_OK;
}