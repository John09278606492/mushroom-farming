// Types used in function signatures in cam.ino (Arduino puts its generated
// function prototypes before the sketch's own code, so they live here).
#pragma once
#include "esp_camera.h"

// One JPEG photo. buf belongs to the camera (fb) or, when the JPEG was made
// on the ESP32, to us (converted).
struct Photo {
  uint8_t *buf = nullptr;
  size_t len = 0;
  camera_fb_t *fb = nullptr;
  bool converted = false;
};
