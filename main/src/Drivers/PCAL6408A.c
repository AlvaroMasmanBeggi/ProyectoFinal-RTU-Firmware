/**
 * @file PCAL6408A.c
 * @brief Implementación del driver I2C para el expansor GPIO NXP PCAL6408A.
 *
 * Gestiona transacciones I2C protegidas mediante Mutex de FreeRTOS sobre el bus I2C1,
 * actualización atómica a nivel de bit (read-modify-write) y secuencia de inicialización
 * libre de transitorios en las salidas de control de la RTU.
 */

#include "PCAL6408A.h"

/* Tiempo máximo de espera (ms) para completar una transferencia física I2C */
#define PCAL6408A_I2C_TIMEOUT_MS    100

/* Nota: La variable global `i2c_master_dev_handle_t PCAL6408A_dev = NULL;` se define
 * en app_main.c siguiendo la convención de dispositivos del bus I2C1 del proyecto. */

/* =========================================================================
 * Funciones auxiliares internas (Sincronización Mutex y primitivas I2C)
 * ========================================================================= */

/**
 * @brief Adquiere el semáforo Mutex compartido del bus I2C1 antes de transmitir.
 *
 * Evita colisiones en el bus I2C1 cuando distintas tareas acceden simultáneamente
 * al cargador BQ25628, fuel gauge BQ27441, RTC DS3231M, teclado TCA8418 o expansor GPIO.
 *
 * @return true si obtuvo el Mutex (o si USE_MUTEX == 0), false si expiró el timeout.
 */
static inline bool pcal6408a_lock(void)
{
#if USE_MUTEX
    if (I2C1_Mutex != NULL) {
        return (xSemaphoreTake(I2C1_Mutex, pdMS_TO_TICKS(I2C_MUTEX_TIMEOUT_MS)) == pdTRUE);
    }
#endif
    return true;
}

/**
 * @brief Libera el semáforo Mutex del bus I2C1 al finalizar la transacción.
 */
static inline void pcal6408a_unlock(void)
{
#if USE_MUTEX
    if (I2C1_Mutex != NULL) {
        xSemaphoreGive(I2C1_Mutex);
    }
#endif
}

/**
 * @brief Verifica que la dirección del registro (Command Byte) sea válida según Tabla 6.
 *
 * @param[in] reg      Dirección de registro a validar.
 * @param[in] is_write true si se intenta escribir (0x00 y 0x46 son solo lectura).
 * @return true si el registro existe y soporta la operación solicitada.
 */
static bool pcal6408a_is_valid_reg(uint8_t reg, bool is_write)
{
    switch (reg) {
        case PCAL6408A_REG_INPUT_PORT:
        case PCAL6408A_REG_INT_STATUS:
            return !is_write;   /* Registros estrictamente de solo lectura */

        case PCAL6408A_REG_OUTPUT_PORT:
        case PCAL6408A_REG_POLARITY_INV:
        case PCAL6408A_REG_CONFIG:
        case PCAL6408A_REG_DRIVE_STRENGTH_0:
        case PCAL6408A_REG_DRIVE_STRENGTH_1:
        case PCAL6408A_REG_INPUT_LATCH:
        case PCAL6408A_REG_PULL_ENABLE:
        case PCAL6408A_REG_PULL_SELECT:
        case PCAL6408A_REG_INT_MASK:
        case PCAL6408A_REG_OUTPUT_CONFIG:
            return true;        /* Registros de lectura/escritura */

        default:
            return false;       /* Direcciones reservadas */
    }
}

/**
 * @brief Escribe un byte en un registro interno del PCAL6408A (Figura 11/12 del datasheet).
 *
 * Secuencia I2C generada:
 * [START] -> [Addr+W (0x40)] -> [Command Byte (reg)] -> [Data (val)] -> [STOP]
 *
 * @param[in] reg Dirección del registro destino.
 * @param[in] val Valor de 8 bits a escribir.
 * @return ESP_OK si la transferencia fue exitosa, o código de error ESP-IDF.
 */
static esp_err_t pcal6408a_write_reg(uint8_t reg, uint8_t val)
{
    if (PCAL6408A_dev == NULL || !pcal6408a_is_valid_reg(reg, true)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t tx_buf[2] = { reg, val };

    if (!pcal6408a_lock()) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t ret = i2c_master_transmit(PCAL6408A_dev, tx_buf, sizeof(tx_buf), PCAL6408A_I2C_TIMEOUT_MS);

    pcal6408a_unlock();
    return ret;
}

/**
 * @brief Lee un byte desde un registro interno del PCAL6408A (Figura 13 del datasheet).
 *
 * Secuencia I2C generada:
 * [START] -> [Addr+W (0x40)] -> [reg] -> [REPEATED START] -> [Addr+R (0x41)] -> [Data + NACK] -> [STOP]
 *
 * @param[in]  reg Dirección del registro a leer.
 * @param[out] val Puntero donde se almacenará el byte leído.
 * @return ESP_OK si la lectura fue exitosa, o código de error ESP-IDF.
 */
static esp_err_t pcal6408a_read_reg(uint8_t reg, uint8_t *val)
{
    if (PCAL6408A_dev == NULL || val == NULL || !pcal6408a_is_valid_reg(reg, false)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!pcal6408a_lock()) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t ret = i2c_master_transmit_receive(
        PCAL6408A_dev,
        &reg,
        1,
        val,
        1,
        PCAL6408A_I2C_TIMEOUT_MS
    );

    pcal6408a_unlock();
    return ret;
}

/**
 * @brief Ejecuta una modificación atómica a nivel de bit (Read-Modify-Write) bajo un único Mutex.
 *
 * Mantener el Mutex tomado durante toda la lectura + modificación + escritura garantiza que
 * dos tareas concurrentes (ej. una activando RELE1 y otra conmutando RFID_LED) nunca se
 * pisen sus cambios entre sí.
 *
 * @param[in] reg   Dirección del registro R/W a actualizar.
 * @param[in] mask  Máscara de bits a modificar (1 en las posiciones afectadas).
 * @param[in] value Nuevos valores alineados con `mask`.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
static esp_err_t pcal6408a_update_reg_bits(uint8_t reg, uint8_t mask, uint8_t value)
{
    if (PCAL6408A_dev == NULL || !pcal6408a_is_valid_reg(reg, true)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!pcal6408a_lock()) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t current = 0;
    esp_err_t ret = i2c_master_transmit_receive(
        PCAL6408A_dev,
        &reg,
        1,
        &current,
        1,
        PCAL6408A_I2C_TIMEOUT_MS
    );

    if (ret == ESP_OK) {
        /* Limpiamos los bits indicados por `mask` y aplicamos los nuevos bits de `value` */
        uint8_t updated = (uint8_t)((current & ~mask) | (value & mask));
        uint8_t tx_buf[2] = { reg, updated };
        ret = i2c_master_transmit(PCAL6408A_dev, tx_buf, sizeof(tx_buf), PCAL6408A_I2C_TIMEOUT_MS);
    }

    pcal6408a_unlock();
    return ret;
}

/* =========================================================================
 * Funciones públicas del driver
 * ========================================================================= */

esp_err_t pcal6408a_init(i2c_master_bus_handle_t bus_handle)
{
    if (bus_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Configuración del dispositivo esclavo en el controlador maestro ESP-IDF */
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = PCAL6408A_I2C_ADDR,
        .scl_speed_hz    = PCAL6408A_I2C_FREQ_HZ,
    };

    /* Registra el PCAL6408A en I2C1 y almacena su handle global en PCAL6408A_dev */
    return i2c_master_bus_add_device(bus_handle, &dev_cfg, &PCAL6408A_dev);
}

esp_err_t pcal6408a_config(const pcal6408a_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret;

    /* 1. Configurar etapa de salida (Push-Pull = 0x00, Open-Drain = 0x01) en 0x4F.
     *    Según Sección 7.4.11 del datasheet, este registro debe programarse ANTES
     *    de configurar los pines como salidas en el registro Configuration (0x03). */
    uint8_t out_cfg = cfg->open_drain_outputs ? PCAL6408A_OUT_CFG_ODEN : 0x00U;
    ret = pcal6408a_write_reg(PCAL6408A_REG_OUTPUT_CONFIG, out_cfg);
    if (ret != ESP_OK) return ret;

    /* 2. Configurar fuerza de corriente de salida (Drive Strength) en 0x40 (P0..3) y 0x41 (P4..7).
     *    Cada pin ocupa 2 bits: replicamos el valor de 2 bits en las 4 posiciones del byte. */
    uint8_t ds_bits = ((uint8_t)cfg->drive_strength & 0x03U);
    uint8_t ds_byte = (uint8_t)((ds_bits << 6) | (ds_bits << 4) | (ds_bits << 2) | ds_bits);

    ret = pcal6408a_write_reg(PCAL6408A_REG_DRIVE_STRENGTH_0, ds_byte);
    if (ret != ESP_OK) return ret;

    ret = pcal6408a_write_reg(PCAL6408A_REG_DRIVE_STRENGTH_1, ds_byte);
    if (ret != ESP_OK) return ret;

    /* 3. Configurar resistencias internas pull-up / pull-down (~100 kOhm) */
    ret = pcal6408a_write_reg(PCAL6408A_REG_PULL_SELECT, cfg->pull_up_select_mask);
    if (ret != ESP_OK) return ret;

    ret = pcal6408a_write_reg(PCAL6408A_REG_PULL_ENABLE, cfg->pull_enable_mask);
    if (ret != ESP_OK) return ret;

    /* 4. Configurar polaridad, latch de entrada y máscara de interrupciones */
    ret = pcal6408a_write_reg(PCAL6408A_REG_POLARITY_INV, cfg->polarity_inv_mask);
    if (ret != ESP_OK) return ret;

    ret = pcal6408a_write_reg(PCAL6408A_REG_INPUT_LATCH, cfg->input_latch_mask);
    if (ret != ESP_OK) return ret;

    ret = pcal6408a_write_reg(PCAL6408A_REG_INT_MASK, cfg->int_mask);
    if (ret != ESP_OK) return ret;

    /* 5. Precargar los niveles lógicos iniciales en Output port (0x01) ANTES de activar salidas.
     *    Como en reset Output port vale 0xFF, escribir primero initial_output evita que
     *    relés o buzzers se activen momentáneamente al pasar de entrada Hi-Z a salida. */
    ret = pcal6408a_write_reg(PCAL6408A_REG_OUTPUT_PORT, cfg->initial_output);
    if (ret != ESP_OK) return ret;

    /* 6. Finalmente configurar dirección de los pines en Configuration (0x03):
     *    1 = Entrada (alta impedancia), 0 = Salida */
    return pcal6408a_write_reg(PCAL6408A_REG_CONFIG, cfg->dir_mask);
}

esp_err_t pcal6408a_set_pin_direction(pcal6408a_pin_t pin, bool is_input)
{
    if (pin >= PCAL6408A_PIN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t mask = (uint8_t)(1U << pin);
    uint8_t val  = is_input ? mask : 0x00U;
    return pcal6408a_update_reg_bits(PCAL6408A_REG_CONFIG, mask, val);
}

esp_err_t pcal6408a_write_pin(pcal6408a_pin_t pin, bool level)
{
    if (pin >= PCAL6408A_PIN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Nota: En el PCAL6408A, leer 0x01 devuelve siempre el valor escrito en el latch de salida
     * (no el estado eléctrico externo), por lo que read-modify-write es seguro ante cargas. */
    uint8_t mask = (uint8_t)(1U << pin);
    uint8_t val  = level ? mask : 0x00U;
    return pcal6408a_update_reg_bits(PCAL6408A_REG_OUTPUT_PORT, mask, val);
}

esp_err_t pcal6408a_toggle_pin(pcal6408a_pin_t pin)
{
    if (pin >= PCAL6408A_PIN_MAX || PCAL6408A_dev == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!pcal6408a_lock()) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t reg = PCAL6408A_REG_OUTPUT_PORT;
    uint8_t current = 0;
    esp_err_t ret = i2c_master_transmit_receive(
        PCAL6408A_dev,
        &reg,
        1,
        &current,
        1,
        PCAL6408A_I2C_TIMEOUT_MS
    );

    if (ret == ESP_OK) {
        /* Operación XOR sobre el bit del pin seleccionado */
        uint8_t updated = (uint8_t)(current ^ (1U << pin));
        uint8_t tx_buf[2] = { reg, updated };
        ret = i2c_master_transmit(PCAL6408A_dev, tx_buf, sizeof(tx_buf), PCAL6408A_I2C_TIMEOUT_MS);
    }

    pcal6408a_unlock();
    return ret;
}

esp_err_t pcal6408a_write_port(uint8_t port_mask)
{
    return pcal6408a_write_reg(PCAL6408A_REG_OUTPUT_PORT, port_mask);
}

esp_err_t pcal6408a_read_output_port(uint8_t *port_mask)
{
    return pcal6408a_read_reg(PCAL6408A_REG_OUTPUT_PORT, port_mask);
}

esp_err_t pcal6408a_read_pin(pcal6408a_pin_t pin, bool *level)
{
    if (pin >= PCAL6408A_PIN_MAX || level == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t port_val = 0;
    esp_err_t ret = pcal6408a_read_reg(PCAL6408A_REG_INPUT_PORT, &port_val);
    if (ret != ESP_OK) {
        return ret;
    }

    *level = ((port_val & (1U << pin)) != 0);
    return ESP_OK;
}

esp_err_t pcal6408a_read_port(uint8_t *port_mask)
{
    return pcal6408a_read_reg(PCAL6408A_REG_INPUT_PORT, port_mask);
}

esp_err_t pcal6408a_set_pin_pull(pcal6408a_pin_t pin, pcal6408a_pull_mode_t pull_mode)
{
    if (pin >= PCAL6408A_PIN_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t mask = (uint8_t)(1U << pin);
    esp_err_t ret;

    if (pull_mode == PCAL6408A_PULL_NONE) {
        /* Desconecta la resistencia interna poniendo el bit correspondiente en 0 en 0x43 */
        return pcal6408a_update_reg_bits(PCAL6408A_REG_PULL_ENABLE, mask, 0x00U);
    }

    /* 1. Seleccionar Pull-Up (1) o Pull-Down (0) en 0x44 antes de conectar la resistencia */
    uint8_t sel_val = (pull_mode == PCAL6408A_PULL_UP) ? mask : 0x00U;
    ret = pcal6408a_update_reg_bits(PCAL6408A_REG_PULL_SELECT, mask, sel_val);
    if (ret != ESP_OK) {
        return ret;
    }

    /* 2. Conectar la resistencia interna poniendo el bit en 1 en 0x43 */
    return pcal6408a_update_reg_bits(PCAL6408A_REG_PULL_ENABLE, mask, mask);
}

esp_err_t pcal6408a_set_pin_drive_strength(pcal6408a_pin_t pin, pcal6408a_drive_strength_t strength)
{
    if (pin >= PCAL6408A_PIN_MAX || strength > PCAL6408A_DRIVE_1_00X) {
        return ESP_ERR_INVALID_ARG;
    }

    /* P0..P3 residen en 0x40 (2 bits por pin); P4..P7 residen en 0x41 (2 bits por pin) */
    uint8_t reg   = (pin < PCAL6408A_PIN_4) ? PCAL6408A_REG_DRIVE_STRENGTH_0
                                            : PCAL6408A_REG_DRIVE_STRENGTH_1;
    uint8_t shift = (uint8_t)((pin & 0x03U) * 2U);
    uint8_t mask  = (uint8_t)(0x03U << shift);
    uint8_t val   = (uint8_t)(((uint8_t)strength & 0x03U) << shift);

    return pcal6408a_update_reg_bits(reg, mask, val);
}

esp_err_t pcal6408a_get_interrupt_status(uint8_t *status_mask)
{
    return pcal6408a_read_reg(PCAL6408A_REG_INT_STATUS, status_mask);
}