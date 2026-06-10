// OV5640 Pinout for ESP32-S3-DevKitC-1 (N16R8)
// 请根据实际接线修改这些引脚定义

#ifndef CAMERA_PINOUT_H
#define CAMERA_PINOUT_H

// 标准 ESP32-S3 + OV5640 引脚映射
#define CAM_PIN_PWDN   -1    // 不使用（软件复位）
#define CAM_PIN_RESET  -1    // 不使用（软件复位）
#define CAM_PIN_XCLK   15    // XCLK
#define CAM_PIN_SIOD   4     // SDA (SCCB)
#define CAM_PIN_SIOC   5     // SCL (SCCB)

#define CAM_PIN_D7     16    // Y9
#define CAM_PIN_D6     17    // Y8
#define CAM_PIN_D5     18    // Y7
#define CAM_PIN_D4     12    // Y6
#define CAM_PIN_D3     10    // Y5
#define CAM_PIN_D2     8     // Y4
#define CAM_PIN_D1     9     // Y3
#define CAM_PIN_D0     11    // Y2

#define CAM_PIN_VSYNC  6     // VSYNC
#define CAM_PIN_HREF   7     // HREF
#define CAM_PIN_PCLK   13    // PCLK

#endif // CAMERA_PINOUT_H