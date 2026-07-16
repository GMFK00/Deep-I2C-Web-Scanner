#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#define DEFAULT_SDA_GPIO GPIO_NUM_21
#define DEFAULT_SCL_GPIO GPIO_NUM_22
#define I2C_CLOCK_HZ 100000
#define I2C_PROBE_TIMEOUT_MS 25
#define I2C_REGISTER_TIMEOUT_MS 50

#define AP_SSID "PCB-TESTE"
#define AP_PASSWORD "teste-pcb"
#define AP_CHANNEL 1
#define AP_MAX_CONNECTIONS 4

#define FIRST_I2C_ADDRESS 0x01
#define LAST_I2C_ADDRESS 0x7E
#define MAX_SCAN_RESULTS 126
#define LAST_ERROR_SIZE 192

typedef struct {
    uint8_t address;
    bool registers_read;
    uint8_t register_00;
    uint8_t register_01;
} scan_result_t;

static const char *TAG = "i2c_web_scanner";
static i2c_master_bus_handle_t s_i2c_bus;
static SemaphoreHandle_t s_scan_mutex;
static scan_result_t s_results[MAX_SCAN_RESULTS];
static size_t s_result_count;
static int s_sda_gpio = DEFAULT_SDA_GPIO;
static int s_scl_gpio = DEFAULT_SCL_GPIO;
static bool s_used_custom_pins;
static bool s_has_scanned;
static char s_last_error[LAST_ERROR_SIZE];

extern const uint8_t web_index_html_start[] asm("_binary_index_html_start");

static void set_error(const char *message)
{
    strlcpy(s_last_error, message, sizeof(s_last_error));
    ESP_LOGE(TAG, "%s", s_last_error);
}

static void clear_error(void)
{
    s_last_error[0] = '\0';
}

static bool is_flash_gpio(int pin)
{
    return pin >= 6 && pin <= 11;
}

static bool valid_i2c_pin(int pin)
{
    return GPIO_IS_VALID_OUTPUT_GPIO(pin) && !is_flash_gpio(pin);
}

static void delete_i2c_bus_locked(void)
{
    const int old_sda = s_sda_gpio;
    const int old_scl = s_scl_gpio;

    if (s_i2c_bus != NULL) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }
    if (GPIO_IS_VALID_GPIO(old_sda)) {
        gpio_set_direction((gpio_num_t)old_sda, GPIO_MODE_INPUT);
    }
    if (GPIO_IS_VALID_GPIO(old_scl)) {
        gpio_set_direction((gpio_num_t)old_scl, GPIO_MODE_INPUT);
    }
}

static esp_err_t create_i2c_bus_locked(int sda, int scl)
{
    delete_i2c_bus_locked();

    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = (gpio_num_t)sda,
        .scl_io_num = (gpio_num_t)scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&config, &s_i2c_bus);
    if (err == ESP_OK) {
        s_sda_gpio = sda;
        s_scl_gpio = scl;
    }
    return err;
}

static bool read_registers_00_01_locked(uint8_t address, uint8_t *value_00,
                                        uint8_t *value_01)
{
    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = I2C_CLOCK_HZ,
    };

    i2c_master_dev_handle_t device = NULL;
    if (i2c_master_bus_add_device(s_i2c_bus, &device_config, &device) != ESP_OK) {
        return false;
    }

    const uint8_t register_pointer = 0x00;
    uint8_t values[2] = {0};
    const esp_err_t err = i2c_master_transmit_receive(
        device, &register_pointer, sizeof(register_pointer), values,
        sizeof(values), I2C_REGISTER_TIMEOUT_MS);
    i2c_master_bus_rm_device(device);

    if (err != ESP_OK) {
        return false;
    }
    *value_00 = values[0];
    *value_01 = values[1];
    return true;
}

static bool scan_i2c_locked(int sda, int scl, bool custom_pins)
{
    clear_error();
    s_result_count = 0;
    s_has_scanned = false;

    if (sda == scl) {
        set_error("SDA e SCL precisam ser GPIOs diferentes");
        return false;
    }
    if (!valid_i2c_pin(sda) || !valid_i2c_pin(scl)) {
        set_error("Use GPIOs com capacidade de saida; GPIO6 a GPIO11 sao reservados para a flash");
        return false;
    }

    const esp_err_t bus_error = create_i2c_bus_locked(sda, scl);
    if (bus_error != ESP_OK) {
        snprintf(s_last_error, sizeof(s_last_error),
                 "Nao foi possivel iniciar I2C em SDA=%d/SCL=%d: %s", sda,
                 scl, esp_err_to_name(bus_error));
        ESP_LOGE(TAG, "%s", s_last_error);
        return false;
    }

    s_used_custom_pins = custom_pins;
    ESP_LOGI(TAG, "Scan iniciado: SDA=GPIO%d SCL=GPIO%d", sda, scl);

    // NACK e timeout sao resultados normais em um scanner. O driver do IDF 6
    // registra cada ausencia como erro; silenciamos apenas esse log durante a busca.
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    for (uint8_t address = FIRST_I2C_ADDRESS; address <= LAST_I2C_ADDRESS;
         ++address) {
        if (i2c_master_probe(s_i2c_bus, address, I2C_PROBE_TIMEOUT_MS) != ESP_OK) {
            continue;
        }

        scan_result_t *result = &s_results[s_result_count++];
        result->address = address;
        result->registers_read = read_registers_00_01_locked(
            address, &result->register_00, &result->register_01);

        if (result->registers_read) {
            ESP_LOGI(TAG, "0x%02X encontrado: reg00=0x%02X reg01=0x%02X",
                     address, result->register_00, result->register_01);
        } else {
            ESP_LOGI(TAG, "0x%02X encontrado; registradores 0x00/0x01 indisponiveis",
                     address);
        }
    }
    esp_log_level_set("i2c.master", ESP_LOG_ERROR);

    s_has_scanned = true;
    ESP_LOGI(TAG, "Scan concluido: %u dispositivo(s)",
             (unsigned)s_result_count);
    return true;
}

static char *status_json_locked(void)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddBoolToObject(root, "scanned", s_has_scanned);
    cJSON_AddBoolToObject(root, "customPins", s_used_custom_pins);
    cJSON_AddNumberToObject(root, "sda", s_sda_gpio);
    cJSON_AddNumberToObject(root, "scl", s_scl_gpio);
    cJSON_AddNumberToObject(root, "count", s_result_count);
    cJSON_AddStringToObject(root, "lastError", s_last_error);

    cJSON *devices = cJSON_AddArrayToObject(root, "devices");
    for (size_t i = 0; i < s_result_count; ++i) {
        cJSON *device = cJSON_CreateObject();
        cJSON_AddNumberToObject(device, "address", s_results[i].address);
        cJSON_AddBoolToObject(device, "registersRead",
                              s_results[i].registers_read);
        if (s_results[i].registers_read) {
            cJSON_AddNumberToObject(device, "register00",
                                    s_results[i].register_00);
            cJSON_AddNumberToObject(device, "register01",
                                    s_results[i].register_01);
        }
        cJSON_AddItemToArray(devices, device);
    }

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static esp_err_t send_json(httpd_req_t *request, const char *json,
                           const char *status)
{
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    if (status != NULL) {
        httpd_resp_set_status(request, status);
    }
    return httpd_resp_sendstr(request, json);
}

static esp_err_t send_error_json(httpd_req_t *request, const char *status,
                                 const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Memoria insuficiente");
    }
    cJSON_AddStringToObject(root, "error", message);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Memoria insuficiente");
    }
    const esp_err_t err = send_json(request, json, status);
    free(json);
    return err;
}

static bool get_query_value(httpd_req_t *request, const char *key, char *output,
                            size_t output_size)
{
    const size_t length = httpd_req_get_url_query_len(request);
    if (length == 0 || length > 127) {
        return false;
    }
    char query[128];
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    return httpd_query_key_value(query, key, output, output_size) == ESP_OK;
}

static bool parse_gpio(const char *text, int *gpio)
{
    char *end = NULL;
    const long value = strtol(text, &end, 10);
    if (text[0] == '\0' || end == NULL || *end != '\0' || value < 0 ||
        value >= GPIO_NUM_MAX) {
        return false;
    }
    *gpio = (int)value;
    return true;
}

static esp_err_t index_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, (const char *)web_index_html_start);
}

static esp_err_t status_handler(httpd_req_t *request)
{
    if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return send_error_json(request, "503 Service Unavailable", "Scanner ocupado");
    }
    char *json = status_json_locked();
    xSemaphoreGive(s_scan_mutex);
    if (json == NULL) {
        return send_error_json(request, "500 Internal Server Error",
                               "Memoria insuficiente");
    }
    const esp_err_t err = send_json(request, json, NULL);
    free(json);
    return err;
}

static esp_err_t scan_handler(httpd_req_t *request)
{
    char custom_text[4] = "0";
    get_query_value(request, "custom", custom_text, sizeof(custom_text));
    const bool custom = strcmp(custom_text, "1") == 0;
    int sda = DEFAULT_SDA_GPIO;
    int scl = DEFAULT_SCL_GPIO;

    if (custom) {
        char sda_text[8];
        char scl_text[8];
        if (!get_query_value(request, "sda", sda_text, sizeof(sda_text)) ||
            !get_query_value(request, "scl", scl_text, sizeof(scl_text)) ||
            !parse_gpio(sda_text, &sda) || !parse_gpio(scl_text, &scl)) {
            return send_error_json(request, "400 Bad Request",
                                   "Informe GPIOs SDA e SCL validos");
        }
    }

    if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return send_error_json(request, "503 Service Unavailable", "Scanner ocupado");
    }
    const bool success = scan_i2c_locked(sda, scl, custom);
    char error_copy[LAST_ERROR_SIZE];
    strlcpy(error_copy, s_last_error, sizeof(error_copy));
    char *json = success ? status_json_locked() : NULL;
    xSemaphoreGive(s_scan_mutex);

    if (!success) {
        return send_error_json(request, "400 Bad Request", error_copy);
    }
    if (json == NULL) {
        return send_error_json(request, "500 Internal Server Error",
                               "Memoria insuficiente");
    }
    const esp_err_t err = send_json(request, json, NULL);
    free(json);
    return err;
}

static void start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 4;

    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/scan", .method = HTTP_POST, .handler = scan_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    }
}

static void init_wifi_ap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));

    wifi_config_t config = {0};
    strlcpy((char *)config.ap.ssid, AP_SSID, sizeof(config.ap.ssid));
    strlcpy((char *)config.ap.password, AP_PASSWORD, sizeof(config.ap.password));
    config.ap.ssid_len = strlen(AP_SSID);
    config.ap.channel = AP_CHANNEL;
    config.ap.max_connection = AP_MAX_CONNECTIONS;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    s_scan_mutex = xSemaphoreCreateMutex();
    if (s_scan_mutex == NULL) {
        ESP_LOGE(TAG, "Nao foi possivel criar o mutex do scanner");
        abort();
    }

    // O barramento nao e iniciado nem varrido no boot. A acao ocorre somente
    // quando o usuario pressiona Scan na interface web.
    init_wifi_ap();
    start_web_server();
    ESP_LOGI(TAG, "Scanner pronto. Rede=%s senha=%s pagina=http://192.168.4.1",
             AP_SSID, AP_PASSWORD);
}
