/**
 * @file TCA9548A.h
 * @brief Driver I2C para el switch/multiplexor I2C de 8 canales TI TCA9548A (ESP-IDF i2c_master).
 *
 * Controla el bus externo de expansión I2C2 (U12, TCA9548APWR) con dirección fija
 * 0x70 (A2=A1=A0=GND). El TCA9548A es un dispositivo de registro único: no utiliza
 * byte de dirección interna en las tramas de lectura o escritura.
 *
 * Incluye utilidades de bloqueo de bus (`tca9548a_bus_lock` / `unlock` + variantes
 * `_nolock`) para que múltiples tareas FreeRTOS puedan seleccionar un canal y operar
 * con el sensor downstream de forma atómica sin condiciones de carrera ni deadlocks.
 */

#ifndef TCA9548A_H
#define TCA9548A_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Configuración del bus I2C2 y sincronización (convención del proyecto)
 * ========================================================================= */
#define TCA9548A_I2C_ADDR_BASE          0x70    /**< Dirección 7 bits base (A2=A1=A0=GND) */
#define TCA9548A_I2C_ADDR_MAX           0x77    /**< Dirección 7 bits máxima (A2=A1=A0=VCC) */
#define TCA9548A_I2C_ADDR               TCA9548A_I2C_ADDR_BASE /**< U12 en la RTU: A0, A1 y A2 a GND -> 0x70 */

/* Standard-Mode (100 kHz) recomendado para bus externo con conectores/cables.
 * Si las líneas y pull-ups (RN1..RN4) cumplen Fast-Mode, se puede subir a 400000. */
#define TCA9548A_I2C_FREQ_HZ            100000
#define TCA9548A_I2C_TIMEOUT_MS         100
#define TCA9548A_PROBE_TIMEOUT_MS       50

/** Retardo mínimo sugerido tras energizar +3V3D para superar el reset RC (R65=10k, C32=100nF, tau=1ms) */
#define TCA9548A_POWER_ON_DELAY_MS      10

#ifndef USE_MUTEX
#define USE_MUTEX                       1
#endif

#ifndef I2C_MUTEX_TIMEOUT_MS
#define I2C_MUTEX_TIMEOUT_MS            100
#endif

/* Handles globales definidos en app_main.c y compartidos entre drivers */
extern i2c_master_dev_handle_t TCA9548A_dev;
extern SemaphoreHandle_t I2C2_Mutex;

/* =========================================================================
 * Máscaras del registro de control único (8 bits, Figura 7-6 / Tabla 7-2)
 * ========================================================================= */
#define TCA9548A_NUM_CHANNELS           8
#define TCA9548A_CH_MASK_NONE           0x00    /**< Todos los canales desconectados (default tras POR/RESET) */
#define TCA9548A_CH_MASK_ALL            0xFF    /**< Los 8 canales conectados simultáneamente */
#define TCA9548A_CH_MASK(ch)            ((uint8_t)(1U << (ch)))

/**
 * @brief Índice de canal downstream (SCn/SDn, 0 a 7).
 */
typedef enum {
    TCA9548A_CH_0 = 0,  /**< Canal 0: EXP_SCL0 / EXP_SDA0 */
    TCA9548A_CH_1 = 1,  /**< Canal 1: EXP_SCL1 / EXP_SDA1 */
    TCA9548A_CH_2 = 2,  /**< Canal 2: EXP_SCL2 / EXP_SDA2 */
    TCA9548A_CH_3 = 3,  /**< Canal 3: EXP_SCL3 / EXP_SDA3 */
    TCA9548A_CH_4 = 4,  /**< Canal 4: EXP_SCL4 / EXP_SDA4 */
    TCA9548A_CH_5 = 5,  /**< Canal 5: EXP_SCL5 / EXP_SDA5 */
    TCA9548A_CH_6 = 6,  /**< Canal 6: EXP_SCL6 / EXP_SDA6 */
    TCA9548A_CH_7 = 7,  /**< Canal 7: EXP_SCL7 / EXP_SDA7 */
    TCA9548A_CH_MAX
} tca9548a_channel_t;

/**
 * @brief Estructura de configuración inicial del switch TCA9548A.
 */
typedef struct {
    uint8_t initial_mask;     /**< Máscara inicial del registro de control (recomendado: TCA9548A_CH_MASK_NONE) */
    bool    verify_presence;  /**< true: verifica ACK en 0x70 mediante i2c_master_probe al configurar */
} tca9548a_config_t;

/* =========================================================================
 * Inicialización y configuración
 * ========================================================================= */

/**
 * @brief Registra el TCA9548A en el bus maestro I2C2 ya inicializado.
 *
 * @param[in] bus_handle Handle del bus I2C2 creado previamente en app_main.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_init(i2c_master_bus_handle_t bus_handle);

/**
 * @brief Verifica opcionalmente presencia del chip y escribe la máscara inicial de canales.
 *
 * @param[in] cfg Puntero a la configuración inicial.
 * @return ESP_OK en caso de éxito, ESP_ERR_NOT_FOUND si no responde ACK (cuando verify_presence=true),
 *         o código de error ESP-IDF.
 */
esp_err_t tca9548a_config(const tca9548a_config_t *cfg);

/**
 * @brief Comprueba si el TCA9548A responde ACK en la dirección 0x70 del bus I2C2.
 *
 * @param[in] timeout_ms Timeout en ms (si se pasa 0, usa TCA9548A_I2C_TIMEOUT_MS).
 * @return ESP_OK si respondió, ESP_ERR_NOT_FOUND si hubo NACK, o código de error ESP-IDF.
 */
esp_err_t tca9548a_probe(uint32_t timeout_ms);

/* =========================================================================
 * Control de canales (thread-safe con I2C2_Mutex)
 * ========================================================================= */

/**
 * @brief Habilita exclusivamente un canal (deshabilitando todos los demás).
 *
 * @param[in] ch Canal a seleccionar (TCA9548A_CH_0 .. TCA9548A_CH_7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_select_channel(tca9548a_channel_t ch);

/**
 * @brief Escribe directamente la máscara de 8 bits del registro de control.
 *
 * Cada bit en 1 habilita el canal SCn/SDn correspondiente. Permite conectar
 * varios canales en simultáneo o pasar TCA9548A_CH_MASK_NONE (0x00) para aislar todos.
 *
 * @param[in] mask Máscara de canales (bit 0 = CH0 .. bit 7 = CH7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_set_channels_mask(uint8_t mask);

/**
 * @brief Lee el contenido actual del registro de control (canales habilitados).
 *
 * @param[out] mask Puntero donde se almacena la máscara de 8 bits leída.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_get_channels_mask(uint8_t *mask);

/**
 * @brief Habilita un canal adicional sin desactivar los que ya estén activos (read-modify-write).
 *
 * Nota: Si se habilitan varios canales en simultáneo, tener en cuenta el paralelo
 * de pull-ups (RN1..RN4) y la suma de capacitancias de bus (máximo 400 pF).
 *
 * @param[in] ch Canal a habilitar (TCA9548A_CH_0 .. TCA9548A_CH_7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_enable_channel(tca9548a_channel_t ch);

/**
 * @brief Deshabilita un canal específico sin alterar el estado de los demás (read-modify-write).
 *
 * @param[in] ch Canal a deshabilitar (TCA9548A_CH_0 .. TCA9548A_CH_7).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_disable_channel(tca9548a_channel_t ch);

/**
 * @brief Desconecta todos los canales downstream (escribe 0x00, equivalente lógico a reset).
 *
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_disable_all(void);

/**
 * @brief Consulta si un canal determinado se encuentra actualmente habilitado.
 *
 * @param[in]  ch      Canal a consultar (TCA9548A_CH_0 .. TCA9548A_CH_7).
 * @param[out] enabled true si el canal está activo, false si está desconectado.
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_is_channel_enabled(tca9548a_channel_t ch, bool *enabled);

/**
 * @brief Escanea direcciones I2C válidas (0x08..0x77) en un canal específico.
 *
 * Guarda la máscara previa bajo I2C2_Mutex, selecciona exclusivamente `ch`,
 * omite la dirección del propio switch (0x70) para no reportarlo como sensor
 * downstream, almacena hasta `max_addrs` direcciones detectadas y restaura la
 * máscara previa antes de liberar el mutex.
 *
 * @param[in]  ch          Canal a escanear (TCA9548A_CH_0 .. TCA9548A_CH_7).
 * @param[out] found_addrs Arreglo donde se guardarán las direcciones de 7 bits encontradas.
 * @param[in]  max_addrs   Capacidad máxima del arreglo `found_addrs`.
 * @param[out] num_found   Cantidad de dispositivos almacenados (<= max_addrs).
 * @return ESP_OK en caso de éxito, o código de error ESP-IDF.
 */
esp_err_t tca9548a_scan_channel(tca9548a_channel_t ch,
                                uint8_t *found_addrs,
                                size_t max_addrs,
                                size_t *num_found);

/* =========================================================================
 * Bloqueo explícito de I2C2 para transacciones multi-paso con sensores
 * =========================================================================
 * Uso típico desde otra tarea (evita que otra tarea cambie el canal en medio
 * de la lectura de un sensor downstream sin usar mutex recursivo):
 *
 *   if (tca9548a_bus_lock(I2C_MUTEX_TIMEOUT_MS) == ESP_OK) {
 *       if (tca9548a_select_channel_nolock(TCA9548A_CH_2) == ESP_OK) {
 *           // ... leer/escribir el sensor conectado en EXP_SCL2/EXP_SDA2 ...
 *           tca9548a_disable_all_nolock();
 *       }
 *       tca9548a_bus_unlock();
 *   }
 */
esp_err_t tca9548a_bus_lock(uint32_t timeout_ms);
void      tca9548a_bus_unlock(void);
esp_err_t tca9548a_set_channels_mask_nolock(uint8_t mask);
esp_err_t tca9548a_select_channel_nolock(tca9548a_channel_t ch);
esp_err_t tca9548a_disable_all_nolock(void);

#ifdef __cplusplus
}
#endif

#endif /* TCA9548A_H */