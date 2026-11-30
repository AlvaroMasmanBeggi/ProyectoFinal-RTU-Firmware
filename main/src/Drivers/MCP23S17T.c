#include "MCP23S17T.h"

static spi_device_handle_t s_lcd_spi = NULL;

/**
 * @brief Envía una trama SPI (Opcode 0x40, A2:A0 = 000).
 */
static esp_err_t mcp23s17_write_raw(uint8_t reg_addr, const uint8_t *data, size_t len){
    uint8_t tx_buf[4];
    tx_buf[0] = 0x40;       // Opcode escritura MCP23S17T con A2:A0 = 000
    tx_buf[1] = reg_addr;
    memcpy(&tx_buf[2], data, len);

    spi_transaction_t trans = {
        .length    = (len + 2U) * 8U,
        .tx_buffer = tx_buf,
    };

    return spi_device_polling_transmit(s_lcd_spi, &trans);
}

/**
 * @brief Envía un byte (instrucción o dato) al display mediante 3 escrituras SPI:
 *        1) Estabiliza D[7:0] en OLATA y RS (con RW=0, E=0) en OLATB (secuencial, SEQOP=0).
 *        2) Sube el flanco de Enable (E=1) en OLATB.
 *        3) Baja Enable (E=0) en OLATB para capturar el dato y espera el tiempo de ejecución.
 */
static esp_err_t lcd_send_byte_unlocked(uint8_t value, bool is_data){
    uint8_t ctrl_base = is_data ? 0x02U : 0x00U;    // GPB0 (RW) = 0, GPB1 (RS) = is_data, GPB2 (E) = 0
    uint8_t ctrl_en   = ctrl_base | 0x04U;          // GPB2 (E) = 1
    uint8_t port_pair[2] = { value, ctrl_base };    // OLATA (0x14) = value, OLATB (0x15) = ctrl_base

    // 1. Escribe OLATA y OLATB de forma secuencial dejando datos y RS estables antes de E=1
    esp_err_t ret = mcp23s17_write_raw(0x14, port_pair, 2);
    if (ret != ESP_OK) return ret;

    // 2. Pulso Enable en alto (GPB2 = 1)
    ret = mcp23s17_write_raw(0x15, &ctrl_en, 1);
    if (ret != ESP_OK) return ret;

    esp_rom_delay_us(2);    // Ancho mínimo de pulso E > 450 ns

    // 3. Flanco descendente de Enable (GPB2 = 0) para latchear
    ret = mcp23s17_write_raw(0x15, &ctrl_base, 1);
    if (ret != ESP_OK) return ret;

    // Tiempo de ejecución estándar de instrucción/escritura DDRAM (> 37 us)
    esp_rom_delay_us(45);
    return ESP_OK;
}

static esp_err_t lcd_lock_bus(void){
	#if USE_MUTEX
    	if (SPI1_Mutex == NULL || xSemaphoreTake(SPI1_Mutex, pdMS_TO_TICKS(MUTEX_TIMEOUT)) != pdTRUE) return ESP_ERR_TIMEOUT;
     #endif
     return ESP_OK;
}

static void lcd_unlock_bus(void){
	#if USE_MUTEX
    	xSemaphoreGive(SPI1_Mutex);
    #endif
}

esp_err_t lcd_init(const lcd_config_t *config){
    if (config == NULL || !GPIO_IS_VALID_OUTPUT_GPIO(config->cs_io_num)) return ESP_ERR_INVALID_ARG;

    if (s_lcd_spi != NULL) return ESP_ERR_INVALID_STATE;

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = 4 * 1000 * 1000,  // 4 MHz (compatible con MCP23S17T y TXS0104E)
        .mode           = 0,                // SPI Mode 0 (CPOL=0, CPHA=0)
        .spics_io_num   = config->cs_io_num,
        .queue_size     = 1,
    };

    esp_err_t ret = spi_bus_add_device(config->spi_host, &dev_cfg, &s_lcd_spi);
    if (ret != ESP_OK) return ret;

    ret = lcd_lock_bus();
    if (ret != ESP_OK) {
        spi_bus_remove_device(s_lcd_spi);
        s_lcd_spi = NULL;
        return ret;
    }

    // Fuerza BANK=0, SEQOP=0, HAEN=0 en IOCON (0x0A) por si el ESP32 sufrió un reset
    uint8_t iocon_val = 0x00;
    ret = mcp23s17_write_raw(0x0A, &iocon_val, 1);
    if (ret != ESP_OK) goto cleanup;

    // Configura direcciones: IODIRA (0x00) = 0x00 (D0..D7 salidas), IODIRB (0x01) = 0xF8 (GPB[2:0] salidas)
    uint8_t iodir_pair[2] = { 0x00, 0xF8 };
    ret = mcp23s17_write_raw(0x00, iodir_pair, 2);
    if (ret != ESP_OK) goto cleanup;

    // Inicializa salidas en 0 (E=0, RS=0, RW=0, D[7:0]=0x00)
    uint8_t init_latches[2] = { 0x00, 0x00 };
    ret = mcp23s17_write_raw(0x14, init_latches, 2);
    if (ret != ESP_OK) goto cleanup;

    // Espera de estabilización tras encendido del LCD (> 40 ms)
    vTaskDelay(pdMS_TO_TICKS(50));

    // Secuencia de reset por instrucción HD44780 (3x Function Set 8-bit)
    ret = lcd_send_byte_unlocked(0x30, false);
    if (ret != ESP_OK) goto cleanup;
    vTaskDelay(pdMS_TO_TICKS(5));          // Espera > 4.1 ms

    ret = lcd_send_byte_unlocked(0x30, false);
    if (ret != ESP_OK) goto cleanup;
    esp_rom_delay_us(150);                  // Espera > 100 us

    ret = lcd_send_byte_unlocked(0x30, false);
    if (ret != ESP_OK) goto cleanup;
    esp_rom_delay_us(150);

    // Configuración operativa: bus 8 bits, 2+ líneas, fuente 5x8 (0x38)
    ret = lcd_send_byte_unlocked(0x38, false);
    if (ret != ESP_OK) goto cleanup;

    // Apaga display durante limpieza (0x08)
    ret = lcd_send_byte_unlocked(0x08, false);
    if (ret != ESP_OK) goto cleanup;

    // Limpia pantalla (0x01) -> requiere > 1.52 ms
    ret = lcd_send_byte_unlocked(0x01, false);
    if (ret != ESP_OK) goto cleanup;
    vTaskDelay(pdMS_TO_TICKS(2));

    // Entry Mode: incremento automático de cursor a la derecha, sin desplazamiento (0x06)
    ret = lcd_send_byte_unlocked(0x06, false);
    if (ret != ESP_OK) goto cleanup;

    // Enciende display sin cursor ni parpadeo (0x0C)
    ret = lcd_send_byte_unlocked(0x0C, false);

cleanup:
    lcd_unlock_bus();
    if (ret != ESP_OK) {
        spi_bus_remove_device(s_lcd_spi);
        s_lcd_spi = NULL;
    }
    return ret;
}

esp_err_t lcd_clear(void){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked(0x01, false);
    if (ret == ESP_OK) vTaskDelay(pdMS_TO_TICKS(2));      // Clear Display tarda ~1.52 ms

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_home(void){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked(0x02, false);
    if (ret == ESP_OK) vTaskDelay(pdMS_TO_TICKS(2));      // Return Home tarda ~1.52 ms

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_set_cursor(uint8_t col, uint8_t row){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (col >= 20U || row >= 4U) return ESP_ERR_INVALID_ARG;

    static const uint8_t row_offsets[4] = { 0x00, 0x40, 0x14, 0x54 };
    uint8_t ddram_cmd = 0x80U | (row_offsets[row] + col);

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked(ddram_cmd, false);

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_write_char(char ch){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked((uint8_t)ch, true);

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_write_string(const char *str){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (str == NULL) return ESP_ERR_INVALID_ARG;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    while (*str != '\0') {
        ret = lcd_send_byte_unlocked((uint8_t)(*str++), true);
        if (ret != ESP_OK) break;
    }

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_write_at(uint8_t col, uint8_t row, const char *str){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (str == NULL || col >= 20U || row >= 4U) return ESP_ERR_INVALID_ARG;

    static const uint8_t row_offsets[4] = { 0x00, 0x40, 0x14, 0x54 };
    uint8_t ddram_cmd = 0x80U | (row_offsets[row] + col);

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked(ddram_cmd, false);
    while (ret == ESP_OK && *str != '\0') {
        ret = lcd_send_byte_unlocked((uint8_t)(*str++), true);
    }

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_display_control(bool display_on, bool cursor_on, bool blink_on){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;

    uint8_t cmd = 0x08U;
    if (display_on) cmd |= 0x04U;
    if (cursor_on)  cmd |= 0x02U;
    if (blink_on)   cmd |= 0x01U;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    ret = lcd_send_byte_unlocked(cmd, false);

    lcd_unlock_bus();
    return ret;
}

esp_err_t lcd_create_char(uint8_t location, const uint8_t charmap[8]){
    if (s_lcd_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (location >= 8U || charmap == NULL) return ESP_ERR_INVALID_ARG;

    esp_err_t ret = lcd_lock_bus();
    if (ret != ESP_OK) return ret;

    // Dirección base en CGRAM: 0x40 | (location << 3)
    ret = lcd_send_byte_unlocked(0x40U | (location << 3U), false);
    for (uint8_t i = 0; i < 8U && ret == ESP_OK; i++) {
        ret = lcd_send_byte_unlocked(charmap[i] & 0x1FU, true);
    }

    // Restaura el puntero de dirección a DDRAM (0, 0)
    if (ret == ESP_OK) ret = lcd_send_byte_unlocked(0x80U, false);

    lcd_unlock_bus();
    return ret;
}
