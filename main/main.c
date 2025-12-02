// main.c
#include <string.h>
#include <inttypes.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "mqtt_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "wifi_mqtt";

// ===== WiFi config =====
#define WIFI_SSID      "AnhKul2"
#define WIFI_PASS      "0904155345"
#define MAX_RETRY      5

// ===== MQTT config =====
// For public test broker (no TLS): "mqtt://broker.hivemq.com:1883"
// For HiveMQ Cloud (TLS): "mqtts://<cluster>.s1.eu.hivemq.cloud:8883"
#define BROKER_URI     "mqtts://4c8dbb6a8aee4f00817bec69a4103bd9.s1.eu.hivemq.cloud:8883"
#define MQTT_CLIENT_ID "esp32-nguyen"
#define MQTT_TOPIC     "nguyen/esp32/test"
#define MQTT_QOS       0

static int s_retry_count = 0;
static esp_mqtt_client_handle_t s_mqtt = NULL;

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT connected");

        // Publish a retained greeting
        esp_mqtt_client_publish(s_mqtt, MQTT_TOPIC, "hello from esp32", 0, MQTT_QOS, true);

        // Subscribe example (optional)
        esp_mqtt_client_subscribe(s_mqtt, "nguyen/esp32/cmd", MQTT_QOS);
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT disconnected");
        break;

    case MQTT_EVENT_DATA: {
        // Print incoming messages
        char topic[128] = {0};
        char data[256]  = {0};
        int tlen = event->topic_len < sizeof(topic)-1 ? event->topic_len : sizeof(topic)-1;
        int dlen = event->data_len  < sizeof(data)-1  ? event->data_len  : sizeof(data)-1;
        memcpy(topic, event->topic, tlen);
        memcpy(data, event->data, dlen);
        topic[tlen] = '\0';
        data[dlen]  = '\0';
        ESP_LOGI(TAG, "Received on [%s]: %s", topic, data);
        break;
    }

    default:
        break;
    }
}

static void mqtt_start(void) {
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = BROKER_URI,
        .credentials.client_id = MQTT_CLIENT_ID,
        // For HiveMQ Cloud, also set:
        // .credentials.username = "<your-username>",
        // .credentials.authentication.password = "<your-password>",
        // .broker.verification.certificate = (const char *)hivemq_root_ca_pem, // see TLS section below
        // .network.disable_auto_reconnect = false,
    };

    s_mqtt = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt);
}

static void periodic_publish_task(void *arg) {
    int count = 0;
    while (1) {
        if (s_mqtt) {
            char msg[64];
            snprintf(msg, sizeof(msg), "tick %d", count++);
            int msg_id = esp_mqtt_client_publish(s_mqtt, MQTT_TOPIC, msg, 0, MQTT_QOS, false);
            ESP_LOGI(TAG, "Published msg_id=%d: %s", msg_id, msg);
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

// ===== WiFi event handler =====
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "WiFi started, connecting…");
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_count < MAX_RETRY) {
            s_retry_count++;
            ESP_LOGW(TAG, "Disconnected, retry %d/%d…", s_retry_count, MAX_RETRY);
            esp_wifi_connect();
        } else {
            ESP_LOGE(TAG, "Failed to connect after %d retries");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;

        // Start MQTT once we have IP
        mqtt_start();

        // Start periodic publisher task
        static bool started = false;
        if (!started) {
            started = true;
            xTaskCreate(periodic_publish_task, "pub_task", 4096, NULL, 5, NULL);
        }
    }
}

static void wifi_init_sta(void) {
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    assert(sta_netif);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wifi_config = {0};
    strcpy((char *)wifi_config.sta.ssid, WIFI_SSID);
    strcpy((char *)wifi_config.sta.password, WIFI_PASS);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_sta();
}
