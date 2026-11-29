/**
 * @file PCAL6408A.h
 * @brief Driver I2C para el expansor GPIO de 8 bits NXP PCAL6408A (ESP-IDF i2c_master).
 *
 * Implementa el control de dirección (entrada/salida), lectura y escritura a nivel
 * de puerto completo (8 bits) o pin individual (P0..P7), configuración de etapa de
 * salida (Push-Pull / Open-Drain), fuerza de corriente (Drive Strength), resistencias
 * internas pull-up/pull-down de 100 kOhm, latch de entradas e interrupciones.
 */

#ifndef PCAL6408A_H
#define PCAL6408A_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Configuración del bus I2C1 y sincronización (convención del proyecto)
 * ========================================================================= */
#define PCAL6408A_I2C_ADDR_LOW          0x20    /**< Dirección 7 bits con ADDR = GND (usada en la RTU) */
#define PCAL6408A_I2C_ADDR_HIGH         0x21    /**< Dirección 7 bits con ADDR = VDD(P) */
#define PCAL6408A_I2C_ADDR              PCAL6408A_I2C_ADDR_LOW
#define PCAL6408A_I2C_FREQ_HZ           400000  /**< Frecuencia Fast-Mode I2C (400 kHz) */

#ifndef USE_MUTEX
#define USE_MUTEX                       1
#endif

#ifndef I2C_MUTEX_TIMEOUT_MS
#define I2C_MUTEX_TIMEOUT_MS            100
#endif

/* Handles globales definidos en app_main.c y compartidos entre drivers */
extern i2c_master_dev_handle_t PCAL6408A_dev;
extern SemaphoreHandle_t I2C1_Mutex;

/* =========================================================================
 * Mapa de registros internos del PCAL6408A (Tabla 6 del datasheet)
 * ========================================================================= */
#define PCAL6408A_REG_INPUT_PORT        0x00    /**< Entrada de puerto (Solo lectura, refleja nivel lógico del pin) */
#define PCAL6408A_REG_OUTPUT_PORT       0x01    /**< Salida de puerto (R/W, default 0xFF) */
#define PCAL6408A_REG_POLARITY_INV      0x02    /**< Inversión de polaridad en entradas (R/W, 1=Invierte, default 0x00) */
#define PCAL6408A_REG_CONFIG            0x03    /**< Configuración de dirección (R/W, 1=Entrada Hi-Z, 0=Salida, default 0xFF) */

/* Registros extendidos Agile I/O */
#define PCAL6408A_REG_DRIVE_STRENGTH_0  0x40    /**< Fuerza de corriente de salida para P0..P3 (2 bits/pin, default 0xFF) */
#define PCAL6408A_REG_DRIVE_STRENGTH_1  0x41    /**< Fuerza de corriente de salida para P4..P7 (2 bits/pin, default 0xFF) */
#define PCAL6408A_REG_INPUT_LATCH       0x42    /**< Habilitación de latch en entradas (R/W, 1=Latch, default 0x00) */
#define PCAL6408A_REG_PULL_ENABLE       0x43    /**< Habilitación de pull-up/pull-down interno (R/W, 1=Activo, default 0x00) */
#define PCAL6408A_REG_PULL_SELECT       0x44    /**< Selección pull-up (1) o pull-down (0) de 100 kOhm (R/W, default 0xFF) */
#define PCAL6408A_REG_INT_MASK          0x45    /**< Máscara de interrupción (R/W, 1=Enmascarada, 0=Habilitada, default 0xFF) */
#define PCAL6408A_REG_INT_STATUS        0x46    /**< Estado de fuente de interrupción (Solo lectura, default 0x00) */
#define PCAL6408A_REG_OUTPUT_CONFIG     0x4F    /**< Etapa de salida del banco (R/W, Bit 0 ODEN: 0=Push-Pull, 1=Open-Drain) */

/* Máscara del registro Output port configuration (0x4F) */
#define PCAL6408A_OUT_CFG_ODEN          (1U << 0) /**< 0: Salidas Push-Pull (Q1 y Q2 activos), 1: Open-Drain (solo Q2) */

/* =========================================================================
 * Definición de pines físicos y alias funcionales de la RTU
 * ========================================================================= */

/**
 * @brief Índice de pin del puerto P (0 a 7).
 */
typedef enum {
    PCAL6408A_PIN_0 = 0,
    PCAL6408A_PIN_1 = 1,
    PCAL6408A_PIN_2 = 2,
    PCAL6408A_PIN_3 = 3,
    PCAL6408A_PIN_4 = 4,
    PCAL6408A_PIN_5 = 5,
    PCAL6408A_PIN_6 = 6,
    PCAL6408A_PIN_7 = 7,
    PCAL6408A_PIN_MAX
} pcal6408a_pin_t;

/* Alias semánticos según el esquemático del bloque GPIO I2C Expander de la RTU */
#define RTU_EXP_PIN_RELE1               PCAL6408A_PIN_0 /**< P0: Activación bobina Relé 1 */
#define RTU_EXP_PIN_RELE2               PCAL6408A_PIN_1 /**< P1: Activación bobina Relé 2 */
#define RTU_EXP_PIN_EXP_ON              PCAL6408A_PIN_2 /**< P2: Habilitación de alimentación bus expansión I2C2 */
#define RTU_EXP_PIN_RFID_LED            PCAL6408A_PIN_3 /**< P3: Control de LED del lector RFID Wiegand */
#define RTU_EXP_PIN_RFID_BEP            PCAL6408A_PIN_4 /**< P4: Control de buzzer del lector RFID Wiegand */
#define RTU_EXP_PIN_DSP_RST             PCAL6408A_PIN_5 /**< P5: Reset por hardware del display (activo en bajo) */
#define RTU_EXP_PIN_SPIE_ON             PCAL6408A_PIN_6 /**< P6: Habilitación de alimentación módulo expansión SPI */
#define RTU_EXP_PIN_LTE_SLEEP           PCAL6408A_PIN_7 /**< P7: Control de modo bajo consumo (Sleep) del módem / Rinho */

/**
 * @brief Niveles programables de corriente de salida (Sección 7.4.5 del datasheet).
 */
typedef enum {
    PCAL6408A_DRIVE_0_25X = 0x00,   /**< 00b: 0.25x de la capacidad máxima de corriente */
    PCAL6408A_DRIVE_0_50X = 0x01,   /**< 01b: 0.50x de la capacidad máxima de corriente */
    PCAL6408A_DRIVE_0_75X = 0x02,   /**< 10b: 0.75x de la capacidad máxima de corriente */
    PCAL6408A_DRIVE_1_00X = 0x03    /**< 11b: 1.00x capacidad nominal completa (default) */
} pcal6408a_drive_strength_t;

/**
 * @brief Configuración de resistencias internas (~100 kOhm) por pin.
 */
typedef enum {
    PCAL6408A_PULL_NONE = 0,        /**< Entrada flotante (resistencias internas desconectadas) */
    PCAL6408A_PULL_UP   = 1,        /**< Resistencia pull-up interna de ~100 kOhm hacia VDD(P) */
    PCAL6408A_PULL_DOWN = 2         /**< Resistencia pull-down interna de ~100 kOhm hacia VSS */
} pcal6408a_pull_mode_t;

/**
 * @brief Estructura de configuración inicial del expansor PCAL6408A.
 */
typedef struct {
    uint8_t                    dir_mask;            /**< Dirección por bit: 1 = Entrada, 0 = Salida (ej. 0x00 todas salidas) */
    uint8_t                    initial_output;      /**< Nivel lógico inicial en salidas antes de habilitar drivers (0x01) */
    bool                       open_drain_outputs;  /**< false: Push-Pull (recomendado), true: Open-Drain en todo el puerto */
    uint8_t                    polarity_inv_mask;   /**< 1 = Invierte polaridad lógica de entrada (0x02) */
    uint8_t                    input_latch_mask;    /**< 1 = Retiene cambio de entrada hasta leer 0x00 (0x42) */
    uint8_t                    pull_enable_mask;    /**< 1 = Habilita resistencia interna en el pin (0x43) */
    uint8_t                    pull_up_select_mask; /**< 1 = Pull-up 100 kOhm, 0 = Pull-down 100 kOhm (0x44) */
    uint8_t                    int_mask;            /**< 1 = Interrupción enmascarada, 0 = Habilitada (0x45) */
    pcal6408a_drive_strength_t drive_strength;      /**< Fuerza de corriente de salida aplicada a los 8 pines */
} pcal6408a_config_t;

/* =========================================================================
 * Prototipos de funciones públicas
 * ========================================================================= */

/**
 * @brief Registra el PCAL6408A en el bus maestro I2C1 ya inicializado.
 *
 * @param[in] bus_handle Handle del bus I2C1 creado previamente en app_main.
 * @return ESP_OK si se registró correctamente, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_init(i2c_master_bus_handle_t bus_handle);

/**
 * @brief Configura el expansor completo de forma segura sin glitches en las salidas.
 *
 * Aplica la secuencia recomendada por NXP: primero configura la etapa de salida
 * (Push-Pull/Open-Drain), fuerza de corriente, pull-ups, máscaras de interrupción y
 * los valores iniciales del registro Output (0x01), y recién al final cambia la
 * dirección en Configuration (0x03).
 *
 * @param[in] cfg Puntero a la estructura de configuración operativa.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_config(const pcal6408a_config_t *cfg);

/**
 * @brief Configura individualmente un pin como entrada o salida.
 *
 * @param[in] pin      Pin a modificar (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @param[in] is_input true para entrada en alta impedancia, false para salida.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_set_pin_direction(pcal6408a_pin_t pin, bool is_input);

/**
 * @brief Establece el nivel lógico (alto o bajo) de un pin configurado como salida.
 *
 * Realiza una operación atómica read-modify-write protegida por Mutex sobre el
 * registro Output port (0x01) sin afectar el estado de los demás pines.
 *
 * @param[in] pin   Pin de salida (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @param[in] level true para nivel alto (VDD(P) = 3.3V), false para nivel bajo (GND).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_write_pin(pcal6408a_pin_t pin, bool level);

/**
 * @brief Invierte (conmuta) el estado lógico actual de un pin de salida.
 *
 * @param[in] pin Pin de salida a conmutar (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_toggle_pin(pcal6408a_pin_t pin);

/**
 * @brief Escribe simultáneamente los 8 bits del registro Output port (0x01).
 *
 * @param[in] port_mask Máscara de 8 bits (bit 0 = P0 .. bit 7 = P7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_write_port(uint8_t port_mask);

/**
 * @brief Lee el valor almacenado actualmente en el registro Output port (0x01).
 *
 * @param[out] port_mask Puntero donde se almacenará el byte del latch de salida.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_read_output_port(uint8_t *port_mask);

/**
 * @brief Lee el nivel lógico físico presente en un pin del puerto P (registro 0x00).
 *
 * @param[in]  pin   Pin a consultar (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @param[out] level true si el pin está en nivel alto, false si está en nivel bajo.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_read_pin(pcal6408a_pin_t pin, bool *level);

/**
 * @brief Lee simultáneamente el estado lógico físico de los 8 pines (registro 0x00).
 *
 * @param[out] port_mask Puntero donde se volcarán los 8 bits leídos (bit 0 = P0 .. bit 7 = P7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_read_port(uint8_t *port_mask);

/**
 * @brief Configura la resistencia interna pull-up o pull-down (~100 kOhm) de un pin.
 *
 * @param[in] pin       Pin a configurar (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @param[in] pull_mode Modo deseado: PCAL6408A_PULL_NONE, PULL_UP o PULL_DOWN.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_set_pin_pull(pcal6408a_pin_t pin, pcal6408a_pull_mode_t pull_mode);

/**
 * @brief Ajusta la fuerza de corriente (Drive Strength) de un pin individual.
 *
 * Útil para suavizar flancos de conmutación y reducir ruido electromagnético (SSN).
 *
 * @param[in] pin      Pin a configurar (PCAL6408A_PIN_0 .. PCAL6408A_PIN_7).
 * @param[in] strength Nivel de corriente (0.25x, 0.50x, 0.75x o 1.00x).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_set_pin_drive_strength(pcal6408a_pin_t pin, pcal6408a_drive_strength_t strength);

/**
 * @brief Lee el registro Interrupt status (0x46) para identificar qué pines dispararon INT.
 *
 * Nota: En el PCAL6408A, la bandera y la línea física INT se limpian automáticamente
 * al leer el registro Input port (0x00) mediante pcal6408a_read_port().
 *
 * @param[out] status_mask Puntero donde se guardará la máscara de bits que generaron interrupción.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t pcal6408a_get_interrupt_status(uint8_t *status_mask);

#ifdef __cplusplus
}
#endif

#endif /* PCAL6408A_H */