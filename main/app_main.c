#include <stdlib.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "driver/i2c_types.h"
#include "esp_log.h"
#include "hal/gpio_types.h"

/* Módulos de aplicación y sistema */
#include "app_config.h"
#include "wifi_manager.h"
#include "fota_service.h"
#include "uart_console.h"
#include "irq_manager.h"
#include "gpio_defs.h"

/* Drivers de periféricos conectados al bus interno I2C1 */
#include "BQ25628.h"
#include "bq27441.h"
#include "DS3231M.h"
#include "TCA8418.h"
#include "PCAL6408A.h"
#include "TPL0401B.h"
#include "TCA9548A.h"

static const char *TAG = "RTU_MAIN";

/* 0 = DevKit suelta sin placa RTU (saltea I2C/drivers/IRQ).
 * 1 = PCB final RTU con periféricos soldados. */
#define RTU_HW_PERIPHERALS_ENABLE 0


//Declaración de Mutex / Semáforos
SemaphoreHandle_t I2C1_Mutex = NULL;
SemaphoreHandle_t I2C2_Mutex = NULL;

// Declaracion de dispositivos
i2c_master_dev_handle_t BQ25628_dev = NULL;         // Cargador de bateria
i2c_master_dev_handle_t BQ27441_bus_handler = NULL; // Fuel gauge
BQ27441_ctx_t BQ27441_driver_dev;                   // Contexto del driver del fuel gauge
i2c_master_dev_handle_t DS3231M_dev = NULL;         // RTC
i2c_master_dev_handle_t TCA8418_dev = NULL;         // Controlador de teclado matricial
i2c_master_dev_handle_t TPL0401_dev = NULL;         // Potenciometro digital
i2c_master_dev_handle_t PCAL6408A_dev = NULL;       // Expansor GPIO de 8 bits (0x20)
i2c_master_dev_handle_t TCA9548A_dev = NULL;        // Switch I2C de 8 canales (0x70)

// Estructuras de configuracion
bq25628_config_t charger_config;
BQ27441_config_t fuel_gauge_config;

// Estructuras de estado del sistema
battery_info_t battery_info;
bq25628_adc_data_t charger_info;


// Declaración y configuración del manejador maestro I2C1
i2c_master_bus_handle_t I2C1_Handler;
i2c_master_bus_config_t I2C1_bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C1_MASTER_PORT,
        .scl_io_num = I2C1_SCL_PIN,
        .sda_io_num = I2C1_SDA_PIN,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,
    };


// Declaración y configuración del manejador maestro I2C2 (expansión externa de la RTU)
i2c_master_bus_handle_t I2C2_Handler;
i2c_master_bus_config_t I2C2_bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C2_MASTER_PORT,
        .scl_io_num = I2C2_SCL_PIN,
        .sda_io_num = I2C2_SDA_PIN,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, /* Confirmar pull-ups externos en I2C2_SCL/SDA */
    };


void app_main(void){
	ESP_LOGI(TAG, "=== Iniciando RTU AgroConnect ===\n");


    #if RTU_HW_PERIPHERALS_ENABLE



	// Creacion de mutex/semaforos
	I2C1_Mutex = xSemaphoreCreateMutex();
    configASSERT(I2C1_Mutex != NULL);   /* Detiene la ejecución si no hubo RAM para crear el Mutex */

    I2C2_Mutex = xSemaphoreCreateMutex();
    configASSERT(I2C2_Mutex != NULL);

	// Inicializar bus I2C1 maestro y periféricos asociados
    ESP_ERROR_CHECK(i2c_new_master_bus(&I2C1_bus_cfg, &I2C1_Handler));

    //Registrar e inicializar los periféricos conectados a I2C1
    ESP_ERROR_CHECK(bq25628_init(I2C1_Handler, &charger_config));
    ESP_ERROR_CHECK(BQ27441_initialization (I2C1_Handler, &BQ27441_driver_dev, &fuel_gauge_config));
    ESP_ERROR_CHECK(ds3231m_init(I2C1_Handler));
    ESP_ERROR_CHECK(tca8418_init(I2C1_Handler));

    //Inicializar bus I2C2 y perifericos asociados
    ESP_ERROR_CHECK(i2c_new_master_bus(&I2C2_bus_cfg, &I2C2_Handler));

    //Registrar e inicializar los periféricos conectados a I2C2
    ESP_ERROR_CHECK(tca9548a_init(I2C2_Handler));


    /*Configurar parámetros operativos del RTC DS3231M */
    ds3231m_config_t rtc_cfg = {
        .enable_osc_on_vbat = true,     /* Mantiene el reloj corriendo con la pila de respaldo en cortes */
        .enable_32khz_out   = false,    /* Deshabilita salida 32.768 kHz para minimizar consumo en batería */
        .int_pin_alarm_mode = true,     /* Usa pin INT/SQW como salida de interrupción por alarma */
        .enable_sqw_on_vbat = false,    /* No genera onda cuadrada cuando opera respaldado por batería */
        .enable_alarm1_int  = false,    /* Interrupción de Alarma 1 apagada en el arranque */
        .enable_alarm2_int  = false,    /* Interrupción de Alarma 2 apagada en el arranque */
    };
    ESP_ERROR_CHECK(ds3231m_config(&rtc_cfg));

    /*Verificar si el RTC perdió alimentación (bandera OSF) para saber si la hora es válida */
    bool rtc_osc_stopped = false;
    ESP_ERROR_CHECK(ds3231m_is_oscillator_stopped(&rtc_osc_stopped));
    if (rtc_osc_stopped) {
        ESP_LOGW(TAG, "RTC sin hora valida (OSF=1). Pendiente de sincronizacion SNTP.");
    } else {
        ds3231m_time_t fecha_actual;
        if (ds3231m_get_time(&fecha_actual) == ESP_OK) {
            ESP_LOGI(TAG, "Fecha/Hora RTC: %02u/%02u/%04u %02u:%02u:%02u",
                     fecha_actual.date, fecha_actual.month, fecha_actual.year,
                     fecha_actual.hours, fecha_actual.minutes, fecha_actual.seconds);
        }
    }

    //Configurar matriz física de la RTU: 2 filas (ROW0..1) x 6 columnas (COL0..5)
    tca8418_config_t keypad_cfg = {
        .rows_mask           = 0x03,    /* 0b00000011 -> Habilita ROW0 y ROW1 en modo matriz */
        .cols_mask           = 0x003F,  /* 0b0000111111 -> Habilita COL0 a COL5 en modo matriz */
        .enable_key_int      = true,    /* Genera interrupción física BUT_INT al presionar/soltar */
        .enable_gpi_int      = false,   /* No se usan interrupciones en pines auxiliares */
        .enable_overflow_int = true,    /* Avisa si la FIFO de 10 teclas llega a desbordar */
        .int_deassert_50us   = true,    /* Pulso de 50 us si quedan teclas pendientes (ideal flanco) */
        .overflow_wrap       = true,    /* Si se llena la FIFO, conserva las 10 más recientes */
        .enable_debounce     = true,    /* Activa filtro antirrebote por hardware */
        .enable_pullups      = true,    /* Activa pull-ups internos (~100 kOhm) en entradas */
    };
    ESP_ERROR_CHECK(tca8418_config(&keypad_cfg));


    //Inicializar y configurar el expansor GPIO PCAL6408A (0x20)
    ESP_ERROR_CHECK(pcal6408a_init(I2C1_Handler));
    pcal6408a_config_t gpio_exp_cfg = {
        .dir_mask            = 0x00,                            /* P0..P7 configurados como salidas (0 = Output) */
        .initial_output      = (1U << RTU_EXP_PIN_DSP_RST),     /* DSP_RST en alto (inactivo); relés, buzzer y expansiones apagados (0) */
        .open_drain_outputs  = false,                           /* Etapa de salida Push-Pull */
        .polarity_inv_mask   = 0x00,                            /* Sin inversión de polaridad */
        .input_latch_mask    = 0x00,                            /* Sin latch de entrada (todos son salidas) */
        .pull_enable_mask    = 0x00,                            /* Resistencias internas desconectadas en modo salida */
        .pull_up_select_mask = 0xFF,                            /* Valor por defecto (100 kOhm pull-up) */
        .int_mask            = 0xFF,                            /* Todas las interrupciones enmascaradas */
        .drive_strength      = PCAL6408A_DRIVE_0_50X,           /* 0.5x de corriente: suficiente para MOSFETs/LEDs y reduce ruido SSN */
    };
    ESP_ERROR_CHECK(pcal6408a_config(&gpio_exp_cfg));


    // Inicializar y configurar el switch I2C TCA9548A (0x70) para multiplexar los periféricos externos
    tca9548a_config_t mux_cfg = {
        .initial_mask    = TCA9548A_CH_MASK_NONE, /* Todos los canales aislados al arrancar */
        .verify_presence = false,                 /* Cambiar a false si EXP_ON arranca apagado */
    };
    ESP_ERROR_CHECK(tca9548a_config(&mux_cfg));


    // Inicializar manejador de interrupciones y asignar GPIOs
    ESP_ERROR_CHECK(irq_manager_init());
    ESP_ERROR_CHECK(irq_manager_register_gpio(CHARGER_INT_PIN, GPIO_INTR_NEGEDGE, GPIO_FLOATING, IRQ_SRC_CHARGER_INT));
    ESP_ERROR_CHECK(irq_manager_register_gpio(FUELG_INT_PIN, GPIO_INTR_NEGEDGE, GPIO_FLOATING, IRQ_SRC_FUEL_GAUGE_INT));
    ESP_ERROR_CHECK(irq_manager_register_gpio(TECLADO_INT_PIN, GPIO_INTR_NEGEDGE, GPIO_FLOATING, IRQ_SRC_BUTTON_INT));



    #else
    ESP_LOGW(TAG, "Modo DevKit sin placa RTU: I2C1, I2C2, drivers e IRQ omitidos.");
    #endif


    ESP_LOGI(TAG, "=== HOLA DESDE LA ESP32 S3 ===\n");

    // 1. Inicializar la memoria no volátil (NVS)
    ESP_ERROR_CHECK(app_config_init_nvs());

    // 2. Inicializar la pila TCP/IP, eventos y controlador Wi-Fi
    ESP_ERROR_CHECK(wifi_manager_init());

    // 3. Evaluar credenciales almacenadas e intentar enlace
    app_config_t config;
    bool config_presente = app_config_cargar(&config);

    if (config_presente && app_config_validar(&config)) {
        ESP_LOGI(TAG, "Configuración válida en memoria. Conectando a red Wi-Fi: %s", config.ssid);

        if (wifi_manager_conectar_sta(&config)) {
            ESP_LOGI(TAG, "¡Conexión Wi-Fi establecida con éxito!");

            // La imagen se confirma cuando el cliente TLS recibe una respuesta válida del servidor.
            fota_service_iniciar();
        } else {
            ESP_LOGW(TAG, "Fallo crítico al conectar a Wi-Fi. Activando portal cautivo AP...");
            wifi_manager_iniciar_ap();
        }
    } else {
        ESP_LOGW(TAG, "Configuración no encontrada o inválida. Activando portal cautivo AP...");
        wifi_manager_iniciar_ap();
    }

    // 4. Iniciar monitor UART en background (escucha comando 'config')
    ESP_ERROR_CHECK(uart_console_iniciar());

    ESP_LOGI(TAG, "Sistema inicializado en su totalidad.");
}
