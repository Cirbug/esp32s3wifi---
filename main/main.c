#include <stdio.h>
#include <string.h>
#include <sys/param.h>
#include <stdbool.h>

#include "sdkconfig.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "driver/gpio.h"

#include "esp_camera.h"
#include "mdns.h"
#include "camera_pinout.h"

static const char *TAG = "wifi_camera";

// ── WiFi 配置 ──
#define WIFI_SSID       CONFIG_WIFI_SSID
#define WIFI_PASSWORD   CONFIG_WIFI_PASSWORD
#define WIFI_MAX_RETRY  CONFIG_WIFI_MAXIMUM_RETRY
#define MDNS_HOSTNAME   CONFIG_MDNS_HOSTNAME

static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static int s_retry_num = 0;
static char s_ip_addr[16] = {0};

// ── 帧队列 ──
#define FB_QUEUE_SIZE 3
static QueueHandle_t s_fb_queue = NULL;

// ── 嵌入式 HTML（手机适配） ──
static const char INDEX_HTML[] =
"<!DOCTYPE html>\n"
"<html lang=\"zh-CN\">\n"
"<head>\n"
"<meta charset=\"UTF-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0, user-scalable=no\">\n"
"<title>ESP32-S3 WiFi Camera</title>\n"
"<style>\n"
"* { margin:0; padding:0; box-sizing:border-box; }\n"
"body { background:#1a1a2e; color:#eee; font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif; display:flex; flex-direction:column; align-items:center; min-height:100vh; padding:10px; }\n"
".header { text-align:center; padding:10px 0; width:100%; max-width:800px; }\n"
".header h1 { font-size:1.3rem; color:#e94560; margin-bottom:4px; }\n"
".header p { font-size:0.75rem; color:#888; }\n"
".stream-container { width:100%; max-width:800px; background:#16213e; border-radius:12px; overflow:hidden; box-shadow:0 4px 20px rgba(0,0,0,0.3); margin-bottom:12px; }\n"
".stream-container img { width:100%; display:block; }\n"
".controls { display:flex; gap:8px; flex-wrap:wrap; justify-content:center; padding:8px 0; width:100%; max-width:800px; }\n"
".btn { padding:10px 20px; border:none; border-radius:8px; font-size:0.9rem; cursor:pointer; transition:all 0.2s; background:#0f3460; color:#eee; min-width:60px; }\n"
".btn:hover { background:#e94560; }\n"
".btn.active { background:#e94560; }\n"
".status { font-size:0.7rem; color:#666; text-align:center; width:100%; max-width:800px; padding-bottom:20px; }\n"
".res-control { display:flex; gap:8px; flex-wrap:wrap; justify-content:center; padding:8px 0; width:100%; max-width:800px; }\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<div class=\"header\"><h1>ESP32-S3 WiFi Camera</h1><p>OV5640 | MJPEG Live Stream</p></div>\n"
"<div class=\"stream-container\"><img id=\"stream\" src=\"/stream\" alt=\"Loading...\"></div>\n"
"<div class=\"controls\">"
"<button class=\"btn\" onclick=\"toggleFullscreen()\">Fullscreen</button>"
"<button class=\"btn\" onclick=\"refreshStream()\">Refresh</button>"
"</div>\n"
"<div class=\"res-control\">"
"<button class=\"btn\" onclick=\"setResolution('QVGA')\">320x240</button>"
"<button class=\"btn\" onclick=\"setResolution('VGA')\">640x480</button>"
"<button class=\"btn\" onclick=\"setResolution('SVGA')\">800x600</button>"
"<button class=\"btn\" onclick=\"setResolution('XGA')\">1024x768</button>"
"</div>\n"
"<div class=\"status\" id=\"status\">Ready</div>\n"
"<script>\n"
"var s=document.getElementById('stream');\n"
"var e=document.getElementById('status');\n"
"function toggleFullscreen(){\n"
" if(!document.fullscreenElement){\n"
"  var el=document.querySelector('.stream-container');\n"
"  if(el.requestFullscreen)el.requestFullscreen();\n"
"  else if(el.webkitRequestFullscreen)el.webkitRequestFullscreen();\n"
" }else{\n"
"  if(document.exitFullscreen)document.exitFullscreen();\n"
"  else if(document.webkitExitFullscreen)document.webkitExitFullscreen();\n"
" }\n"
"}\n"
"function refreshStream(){\n"
" s.src=''; setTimeout(function(){s.src='/stream?'+Date.now();},100);\n"
" e.textContent='Refreshing...';\n"
"}\n"
"function setResolution(r){\n"
" var x=new XMLHttpRequest();\n"
" x.open('GET','/control?resolution='+r,true);\n"
" x.onload=function(){\n"
"  if(x.status==200){e.textContent='Resolution: '+r; refreshStream();}\n"
"  else{e.textContent='Failed';}\n"
" };\n"
" x.onerror=function(){e.textContent='Request failed';};\n"
" x.send();\n"
"}\n"
"s.onload=function(){e.textContent='Streaming...';};\n"
"s.onerror=function(){\n"
" e.textContent='Connection lost, retrying...';\n"
" setTimeout(function(){s.src='/stream?'+Date.now();},2000);\n"
"};\n"
"setTimeout(function(){s.src='/stream?'+Date.now();},500);\n"
"</script>\n"
"</body>\n"
"</html>";

// ── 摄像头初始化 ──
static camera_config_t camera_config = {
    .pin_pwdn      = CAM_PIN_PWDN,
    .pin_reset     = CAM_PIN_RESET,
    .pin_xclk      = CAM_PIN_XCLK,
    .pin_sccb_sda  = CAM_PIN_SIOD,
    .pin_sccb_scl  = CAM_PIN_SIOC,

    .pin_d7        = CAM_PIN_D7,
    .pin_d6        = CAM_PIN_D6,
    .pin_d5        = CAM_PIN_D5,
    .pin_d4        = CAM_PIN_D4,
    .pin_d3        = CAM_PIN_D3,
    .pin_d2        = CAM_PIN_D2,
    .pin_d1        = CAM_PIN_D1,
    .pin_d0        = CAM_PIN_D0,
    .pin_vsync     = CAM_PIN_VSYNC,
    .pin_href      = CAM_PIN_HREF,
    .pin_pclk      = CAM_PIN_PCLK,

    .xclk_freq_hz  = 20000000,
    .ledc_timer    = LEDC_TIMER_0,
    .ledc_channel  = LEDC_CHANNEL_0,

    .pixel_format  = PIXFORMAT_JPEG,
    .frame_size    = FRAMESIZE_SVGA,
    .jpeg_quality  = 12,
    .fb_count      = 3,
    .fb_location   = CAMERA_FB_IN_PSRAM,
    .grab_mode     = CAMERA_GRAB_WHEN_EMPTY,
};

static esp_err_t init_camera(void)
{
    esp_err_t err = esp_camera_init(&camera_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: 0x%x", err);
        return err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s) {
        s->set_brightness(s, 0);
        s->set_contrast(s, 0);
        s->set_saturation(s, 0);
        s->set_whitebal(s, 1);
        s->set_awb_gain(s, 1);
        s->set_wb_mode(s, 0);
        s->set_exposure_ctrl(s, 1);
        s->set_aec2(s, 0);
        s->set_gain_ctrl(s, 1);
        s->set_agc_gain(s, 0);
        s->set_gainceiling(s, (gainceiling_t)0);
        s->set_bpc(s, 0);
        s->set_wpc(s, 1);
        s->set_raw_gma(s, 1);
        s->set_lenc(s, 1);
        s->set_hmirror(s, 0);
        s->set_vflip(s, 0);
        s->set_dcw(s, 1);
        s->set_colorbar(s, 0);
    }

    ESP_LOGI(TAG, "Camera initialized");
    return ESP_OK;
}

// ── WiFi 事件处理 ──
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    }
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_num < WIFI_MAX_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGI(TAG, "WiFi reconnect %d/%d", s_retry_num, WIFI_MAX_RETRY);
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            ESP_LOGE(TAG, "WiFi connection failed");
        }
    }
    else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_addr, sizeof(s_ip_addr),
                 IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "WiFi connected, IP: %s", s_ip_addr);
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t init_wifi_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    assert(sta_netif);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", WIFI_SSID);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", WIFI_PASSWORD);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi STA started, connecting to SSID: %s", WIFI_SSID);

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "WiFi connected!");
        return ESP_OK;
    } else if (bits & WIFI_FAIL_BIT) {
        ESP_LOGE(TAG, "WiFi connection failed!");
        return ESP_FAIL;
    }
    return ESP_FAIL;
}

// ── 分辨率映射 ──
typedef struct {
    const char *name;
    framesize_t frame_size;
} resolution_map_t;

static const resolution_map_t resolution_map[] = {
    {"QVGA", FRAMESIZE_QVGA},
    {"VGA",  FRAMESIZE_VGA},
    {"SVGA", FRAMESIZE_SVGA},
    {"XGA",  FRAMESIZE_XGA},
    {NULL, FRAMESIZE_SVGA}
};

static bool set_camera_resolution(framesize_t frame_size)
{
    sensor_t *s = esp_camera_sensor_get();
    if (!s) return false;
    int ret = s->set_framesize(s, frame_size);
    return (ret == 0);
}

// ── 摄像头采集任务 ──
static void camera_capture_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Capture task started");
    while (1) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            ESP_LOGE(TAG, "Failed to get frame");
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (xQueueSend(s_fb_queue, &fb, 0) != pdPASS) {
            ESP_LOGW(TAG, "Frame queue full, dropping frame");
            esp_camera_fb_return(fb);
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ── HTTP Handlers ──

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, INDEX_HTML, strlen(INDEX_HTML));
    return ESP_OK;
}

static esp_err_t stream_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "MJPEG client connected");

    httpd_resp_set_type(req, "multipart/x-mixed-replace; boundary=frame");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    httpd_resp_set_hdr(req, "Expires", "0");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char part_buf[128];
    camera_fb_t *fb = NULL;

    while (1) {
        if (xQueueReceive(s_fb_queue, &fb, pdMS_TO_TICKS(500)) != pdPASS) {
            continue;
        }

        if (fb && fb->buf && fb->len > 0) {
            size_t hdr_len = snprintf(part_buf, sizeof(part_buf),
                "\r\n--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                (unsigned int)fb->len);

            if (httpd_resp_send_chunk(req, part_buf, hdr_len) != ESP_OK) {
                esp_camera_fb_return(fb);
                break;
            }

            if (httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len) != ESP_OK) {
                esp_camera_fb_return(fb);
                break;
            }

            if (httpd_resp_send_chunk(req, "\r\n", 2) != ESP_OK) {
                esp_camera_fb_return(fb);
                break;
            }
        }

        if (fb) {
            esp_camera_fb_return(fb);
        }
    }

    ESP_LOGI(TAG, "MJPEG client disconnected");
    return ESP_OK;
}

static esp_err_t control_handler(httpd_req_t *req)
{
    char buf[64] = {0};
    httpd_resp_set_type(req, "text/plain; charset=utf-8");

    size_t query_len = httpd_req_get_url_query_len(req) + 1;
    if (query_len <= 1) {
        httpd_resp_sendstr(req, "no query");
        return ESP_OK;
    }

    char *query = malloc(query_len);
    if (!query) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    if (httpd_req_get_url_query_str(req, query, query_len) != ESP_OK) {
        free(query);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    if (httpd_query_key_value(query, "resolution", buf, sizeof(buf)) == ESP_OK) {
        framesize_t target = FRAMESIZE_SVGA;
        int i;
        for (i = 0; resolution_map[i].name != NULL; i++) {
            if (strcmp(buf, resolution_map[i].name) == 0) {
                target = resolution_map[i].frame_size;
                break;
            }
        }

        if (set_camera_resolution(target)) {
            int w = 0, h = 0;
            switch (target) {
                case FRAMESIZE_QVGA: w=320; h=240; break;
                case FRAMESIZE_VGA:  w=640; h=480; break;
                case FRAMESIZE_SVGA: w=800; h=600; break;
                case FRAMESIZE_XGA:  w=1024; h=768; break;
                default: break;
            }
            snprintf(buf, sizeof(buf), "OK: %dx%d", w, h);
            ESP_LOGI(TAG, "%s", buf);
        } else {
            snprintf(buf, sizeof(buf), "FAIL");
        }
    } else {
        snprintf(buf, sizeof(buf), "unknown command");
    }

    free(query);
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    char resp[256];
    snprintf(resp, sizeof(resp),
        "{\"ip\":\"%s\",\"ssid\":\"%s\",\"uptime_ms\":%lld}",
        s_ip_addr, WIFI_SSID, esp_timer_get_time() / 1000);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

static httpd_handle_t start_http_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 8;
    config.max_resp_headers = 16;
    config.stack_size = 8192;
    config.recv_wait_timeout = 5;
    config.send_wait_timeout = 5;
    config.core_id = 1;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed");
        return NULL;
    }

    httpd_uri_t uri_index = {
        .uri = "/", .method = HTTP_GET,
        .handler = index_handler, .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &uri_index);

    httpd_uri_t uri_stream = {
        .uri = "/stream", .method = HTTP_GET,
        .handler = stream_handler, .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &uri_stream);

    httpd_uri_t uri_control = {
        .uri = "/control", .method = HTTP_GET,
        .handler = control_handler, .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &uri_control);

    httpd_uri_t uri_status = {
        .uri = "/status", .method = HTTP_GET,
        .handler = status_handler, .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &uri_status);

    return server;
}

// ── 主入口 ──
void app_main(void)
{
    ESP_LOGI(TAG, "======================================");
    ESP_LOGI(TAG, "  ESP32-S3 WiFi Camera System");
    ESP_LOGI(TAG, "  Chip: ESP32-S3, Sensor: OV5640");
    ESP_LOGI(TAG, "  Resolution: 800x600 (SVGA)");
    ESP_LOGI(TAG, "======================================");

    // Init NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Create frame buffer queue
    s_fb_queue = xQueueCreate(FB_QUEUE_SIZE, sizeof(camera_fb_t *));
    if (!s_fb_queue) {
        ESP_LOGE(TAG, "Failed to create frame queue");
        return;
    }

    // Init camera
    ESP_LOGI(TAG, "Initializing camera...");
    if (init_camera() != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed, check wiring");
        return;
    }

    // Start capture task
    xTaskCreatePinnedToCore(camera_capture_task, "capture", 4096, NULL, 5, NULL, 0);
    ESP_LOGI(TAG, "Capture task started");

    // Connect WiFi
    ESP_LOGI(TAG, "Connecting WiFi: %s ...", WIFI_SSID);
    if (init_wifi_sta() != ESP_OK) {
        ESP_LOGE(TAG, "WiFi connection failed");
        return;
    }

    // Start mDNS
    ESP_LOGI(TAG, "Starting mDNS: %s.local ...", MDNS_HOSTNAME);
    esp_err_t mdns_err = mdns_init();
    if (mdns_err == ESP_OK) {
        mdns_hostname_set(MDNS_HOSTNAME);
        mdns_instance_name_set("ESP32-S3 WiFi Camera");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        ESP_LOGI(TAG, "mDNS started: http://%s.local", MDNS_HOSTNAME);
    } else {
        ESP_LOGW(TAG, "mDNS init failed: 0x%x", mdns_err);
    }

    // Start HTTP server
    ESP_LOGI(TAG, "Starting HTTP server...");
    httpd_handle_t server = start_http_server();
    if (!server) {
        ESP_LOGE(TAG, "HTTP server start failed");
        return;
    }

    ESP_LOGI(TAG, "======================================");
    ESP_LOGI(TAG, "  System Ready!");
    ESP_LOGI(TAG, "  Open in browser: http://%s", s_ip_addr);
    ESP_LOGI(TAG, "  or: http://%s.local", MDNS_HOSTNAME);
    ESP_LOGI(TAG, "======================================");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}