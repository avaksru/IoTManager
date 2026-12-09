# Патчит библиотеку esp32_smartdisplay, чтобы ошибки I2C тачпада GT911
# не приводили к abort() / перезагрузке устройства.
# Применяется автоматически перед сборкой через extra_scripts.

Import("env")
import os

project_dir = env.subst("$PROJECT_DIR")
env_name = env.subst("$PIOENV")
lib_src = os.path.join(project_dir, ".pio", "libdeps", env_name, "esp32_smartdisplay", "src")

if not os.path.isdir(lib_src):
    print("[patch_gt911] esp32_smartdisplay not found in libdeps, skip")
    Return()


def patch_file(path, marker, old, new):
    if not os.path.isfile(path):
        print(f"[patch_gt911] File not found: {path}")
        return

    with open(path, "r", encoding="utf-8") as f:
        text = f.read()

    if marker in text:
        print(f"[patch_gt911] Already patched: {path}")
        return

    if old not in text:
        print(f"[patch_gt911] Target text not found in: {path}")
        return

    backup = path + ".bak"
    if not os.path.isfile(backup):
        with open(backup, "w", encoding="utf-8") as f:
            f.write(text)

    text = text.replace(old, new)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    print(f"[patch_gt911] Patched: {path}")


touch_file = os.path.join(lib_src, "lvgl_touch_gt911_i2c.c")
smart_file = os.path.join(lib_src, "esp32_smartdisplay.c")

# Ensure FreeRTOS headers are available for vTaskDelay/pdMS_TO_TICKS
patch_file(
    touch_file,
    marker="#include <freertos/FreeRTOS.h>",
    old="""#include <driver/i2c.h>""",
    new="""#include <driver/i2c.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>""",
)

patch_file(
    touch_file,
    marker="extern bool otdisplay_touch_debug;",
    old="""void gt911_lvgl_touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_handle_t touch_handle = indev->user_data;

    uint16_t x[1];
    uint16_t y[1];
    uint8_t touch_cnt = 0;

    // Read touch controller data
    ESP_ERROR_CHECK(esp_lcd_touch_read_data(touch_handle));
    // Get coordinates
    bool pressed = esp_lcd_touch_get_coordinates(touch_handle, x, y, NULL, &touch_cnt, 1);
    if (pressed && touch_cnt > 0)
    {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
        log_v("Pressed at: (%d,%d)", data->point.x, data->point.y);
    }
    else
        data->state = LV_INDEV_STATE_RELEASED;
}""",
    new="""extern bool otdisplay_touch_debug;

void gt911_lvgl_touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_handle_t touch_handle = indev->user_data;

    uint16_t x[1];
    uint16_t y[1];
    uint8_t touch_cnt = 0;

    // Read touch controller data
    if (esp_lcd_touch_read_data(touch_handle) != ESP_OK)
    {
        log_e("GT911 read data failed, ignoring touch event");
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    // Get coordinates
    bool pressed = esp_lcd_touch_get_coordinates(touch_handle, x, y, NULL, &touch_cnt, 1);
    if (pressed && touch_cnt > 0)
    {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
        if (otdisplay_touch_debug)
            log_i("[GT911 raw] x:%d y:%d", data->point.x, data->point.y);
        log_v("Pressed at: (%d,%d)", data->point.x, data->point.y);
    }
    else
        data->state = LV_INDEV_STATE_RELEASED;
}""",
)

patch_file(
    touch_file,
    marker="GT911 touch controller init failed, disabling touch input",
    old="""    esp_lcd_touch_handle_t touch_handle;
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_gt911(io_handle, &touch_config, &touch_handle));""",
    new="""    esp_lcd_touch_handle_t touch_handle = NULL;
    esp_err_t res;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        res = esp_lcd_touch_new_i2c_gt911(io_handle, &touch_config, &touch_handle);
        if (res == ESP_OK)
            break;
        log_w("GT911 init attempt %d failed, retrying...", attempt + 1);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (res != ESP_OK)
    {
        log_e("GT911 touch controller init failed, disabling touch input");
        i2c_driver_delete(GT911_I2C_HOST);
        lv_indev_delete(indev);
        return NULL;
    }""",
)

patch_file(
    smart_file,
    marker="Touch input disabled due to initialization failure",
    old="""  // Setup touch
  indev = lvgl_touch_init();
  indev->disp = display;
  // Intercept callback
  driver_touch_read_cb = indev->read_cb;
  indev->read_cb = lvgl_touch_calibration_transform;
  lv_indev_enable(indev, true);""",
    new="""  // Setup touch
  indev = lvgl_touch_init();
  if (indev != NULL)
  {
    indev->disp = display;
    // Intercept callback
    driver_touch_read_cb = indev->read_cb;
    indev->read_cb = lvgl_touch_calibration_transform;
    lv_indev_enable(indev, true);
  }
  else
  {
    log_w("Touch input disabled due to initialization failure");
  }""",
)
