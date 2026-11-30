#ifndef MCP23S17T_H
#define MCP23S17T_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_err.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"

#define USE_MUTEX       1
#define MUTEX_TIMEOUT   100

extern SemaphoreHandle_t SPI1_Mutex;

/**
 * @brief Configuración de hardware para la interfaz SPI hacia el MCP23S17T.
 */
typedef struct {
    spi_host_device_t spi_host;     // Host SPI previamente inicializado
    gpio_num_t        cs_io_num;	// Pin de CS (Chip Select)
} lcd_config_t;

/**
 * @brief Registra el MCP23S17T en el bus SPI, configura GPA[7:0] y GPB[2:0] como salidas
 *        y ejecuta la secuencia de inicialización en modo paralelo de 8 bits
 *
 * @param[in] config Puntero a la estructura de configuración del bus y pin CS.
 *
 * @return
 *      - ESP_OK: Display inicializado y listo para operar.
 *      - ESP_ERR_INVALID_ARG: Puntero config nulo o GPIO de CS inválido.
 *      - ESP_ERR_INVALID_STATE: El driver ya fue inicializado previamente.
 *      - ESP_ERR_TIMEOUT: No se pudo adquirir el mutex del bus SPI.
 *      - Otros códigos de error propios de spi_bus_add_device() o spi_device_polling_transmit().
 */
esp_err_t lcd_init(const lcd_config_t *config);

/**
 * @brief Borra todo el contenido de la pantalla y retorna el cursor a la posición (0, 0).
 */
esp_err_t lcd_clear(void);

/**
 * @brief Retorna el cursor a la posición inicial (0, 0) sin borrar la memoria.
 */
esp_err_t lcd_home(void);

/**
 * @brief Posiciona el cursor en una columna y fila específicas del display 20x4.
 *
 * @param[in] col Columna destino (0 a 19).
 * @param[in] row Fila destino (0 a 3).
 */
esp_err_t lcd_set_cursor(uint8_t col, uint8_t row);

/**
 * @brief Escribe un único carácter ASCII en la posición actual del cursor.
 *
 * @param[in] ch Carácter a mostrar.
 */
esp_err_t lcd_write_char(char ch);

/**
 * @brief Escribe una cadena de texto terminada en nulo a partir de la posición actual.
 *        Mantiene tomado el mutex del bus SPI durante toda la escritura de la cadena.
 *
 * @param[in] str Puntero a la cadena de caracteres.
 */
esp_err_t lcd_write_string(const char *str);

/**
 * @brief Posiciona el cursor y escribe una cadena de texto de forma atómica bajo una
 *        única toma del mutex del bus SPI.
 *
 * @param[in] col Columna inicial (0 a 19).
 * @param[in] row Fila destino (0 a 3).
 * @param[in] str Puntero a la cadena de caracteres terminada en nulo.
 */
esp_err_t lcd_write_at(uint8_t col, uint8_t row, const char *str);

/**
 * @brief Configura el encendido del display y la visibilidad/parpadeo del cursor.
 *
 * @param[in] display_on true para encender los caracteres en pantalla, false para apagarlos.
 * @param[in] cursor_on  true para mostrar el guion bajo de cursor.
 * @param[in] blink_on   true para habilitar el parpadeo del bloque de cursor.
 */
esp_err_t lcd_display_control(bool display_on, bool cursor_on, bool blink_on);

/**
 * @brief Carga un carácter personalizado de 5x8 píxeles en la memoria CGRAM del display.
 *
 * @param[in] location Índice en CGRAM (0 a 7).
 * @param[in] charmap  Arreglo de 8 bytes con el mapa de filas del carácter (bits [4:0]).
 */
esp_err_t lcd_create_char(uint8_t location, const uint8_t charmap[8]);

#endif
