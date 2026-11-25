/*
 * Copyright (c) AVAKS
 * SPDX-License-Identifier: Apache-2.0
 *
 * Chip driver for EON SPI NOR flash chips (EN25QH/EN25QE/... families, JEDEC
 * manufacturer ID 0x1C) for the prebuilt ESP-IDF 5.1.4 libraries used by the
 * PlatformIO esp32c6_* environments (arduino-esp32 3.0.1).
 *
 * Почему это нужно: в ESP-IDF нет чип-драйвера для флешек EON. Generic
 * catch-all драйвер включает Quad-Enable по соглашению «16-битный статус»
 * (WRSR 0x01 / RDSR 0x05, бит 9), но у EON бит QE лежит в Status
 * Register-2, который читается RDSR2 (0x35) и пишется WRSR2 (0x31).
 * Предкомпилированные либы инициализируют загрузочную флешку в режиме
 * QIO @ 80 MHz (CONFIG_ESPTOOLPY_FLASHMODE_QIO), из-за чего ранний старт
 * падает: "assert failed: do_core_init startup.c:350 (flash_ret == ESP_OK)"
 * и устройство циклично перезагружается.
 *
 * Как работает: esp_flash_init() при каждом поиске драйвера читает
 * глобальный указатель `esp_flash_registered_chips`. Этот файл определяет
 * его заново с расширенным списком (EON первым, штатные драйверы за ним).
 * Данный символ — единственная глобальная экспорт-точка
 * libspi_flash.a(spi_flash_chip_drivers.c.obj), поэтому линкер оставляет
 * наше определение и не включает встроенный список вообще (ошибки
 * дублирования символов не будет; проверить можно по firmware.map).
 *
 * ВАЖНО: колбэки чип-драйвера вызываются при отключённом кэше флеша
 * (запись/стирание NVS и т.п.), поэтому все функции размещаются в IRAM,
 * а все данные — в DRAM (.iram1 / .dram1).
 */

#include "esp_attr.h"

#include "spi_flash_chip_driver.h"
#include "spi_flash_chip_generic.h"
#include "spi_flash/spi_flash_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Штатные драйверы, скомпилированные внутри libspi_flash.a (IDF v5.1.4).
 * Явные extern-объявления фиксируют точные имена символов из архива.
 * ВНИМАНИЕ: esp_flash_chip_mxic_opi НЕ включаем — у не-OPI ESP32-C6 он
 * является заглушкой (probe в flash-text, при вызове падает), в штатном
 * списке IDF он стоит ПОСЛЕ boya/th и для quad-чипов до него не доходит.
 */
extern const spi_flash_chip_t esp_flash_chip_issi;
extern const spi_flash_chip_t esp_flash_chip_gd;
extern const spi_flash_chip_t esp_flash_chip_mxic;
extern const spi_flash_chip_t esp_flash_chip_winbond;
extern const spi_flash_chip_t esp_flash_chip_boya;
extern const spi_flash_chip_t esp_flash_chip_th;
extern const spi_flash_chip_t esp_flash_chip_generic;

/* Хелперы Winbond корректно работают с 4-байтовой адресацией (>=32MB). */
extern esp_err_t spi_flash_chip_winbond_read(esp_flash_t *chip, void *buffer, uint32_t address, uint32_t length);
extern esp_err_t spi_flash_chip_winbond_page_program(esp_flash_t *chip, const void *buffer, uint32_t address, uint32_t length);
extern esp_err_t spi_flash_chip_winbond_erase_sector(esp_flash_t *chip, uint32_t start_address);
extern esp_err_t spi_flash_chip_winbond_erase_block(esp_flash_t *chip, uint32_t start_address);

/*
 * JEDEC-константы для справки (probe теперь универсальный - захватывает
 * любой чип до 16 MiB):
 *   EON  (Zhuhai Eon)      0x1C: EN25QH64A = 0x1C7017;
 *   Boya                   0x68: BY25Q64AS = 0x684017 (тип 0x40);
 *   Winbond 0xEF, GD 0xC8, MXIC 0xC2, ISSI 0x9D, XMC 0x20 и прочие -
 *   захватываются так же.
 */
#define EON_MAX_CAPACITY 0x18
/* Quad Enable: бит 1 Status Register-2 (EON EN25QH/EN25QE, Boya BY25). */
#define EON_SR2_QE_BIT   (1UL << 1)

DRAM_ATTR static const char eon_chip_name[] = "avaks";

IRAM_ATTR static esp_err_t spi_flash_chip_eon_probe(esp_flash_t *chip, uint32_t flash_id)
{
    (void)chip;
    /* Универсальный захват: любой SPI-NOR чип ёмкостью до 16 MiB
     * (3-байтовая адресация) гарантированно проходит через наш set_io_mode:
     * QE задаётся «слоёно» (WRSR2 0x31 -> 16-битный WRSR 0x01), при неудаче
     * API-доступ понижается до DIO. Специфичные штатные драйверы (4-байтовая
     * адресация, >16 MiB) остаются в списке после нашего.
     *  - EON: mfr 0x1C, семейства EN25 (EN25QH64A = 0x1C7017);
     *  - Boya: mfr 0x68, тип 0x40 (BY25Q64AS = 0x684017); на части модулей
     *    стоит маркировка «EON», но чип опрашивается как Boya;
     *  - Winbond/GD/MXIC/XMC/ISSI и прочие — захватываются так же.
     */
    if ((flash_id & 0xFFFF) == 0x0000 || (flash_id & 0xFFFF) == 0xFFFF) {
        /* Мусорный/непрочитанный id - не захватываем. */
        return ESP_ERR_NOT_FOUND;
    }
    if ((flash_id & 0xFF) > EON_MAX_CAPACITY) {
        /* >16 MiB требует 4-байтовой адресации - оставляем штатные драйверы. */
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

IRAM_ATTR static spi_flash_caps_t spi_flash_chip_eon_get_caps(esp_flash_t *chip)
{
    (void)chip;
    spi_flash_caps_t caps = 0;
    /* До 16 MiB (3-байтовая адресация); чтение уникального id поддерживается. */
    caps |= SPI_FLASH_CHIP_CAP_UNIQUE_ID;
    return caps;
}

IRAM_ATTR static esp_err_t spi_flash_chip_eon_set_io_mode(esp_flash_t *chip)
{
    if (!esp_flash_is_quad_mode(chip)) {
        /* QE нужен только для quad-режимов. */
        return ESP_OK;
    }
    esp_err_t ret;

    /*
     * Путь 1 (правильный для EON EN25QH/EN25QE, Boya BY25, GD и др.):
     * QE = бит 1 SR2, запись WRSR2 (0x31), чтение RDSR2 (0x35).
     * Обязательно перепроверяем прочитанное: некоторые чипы на
     * неподдерживаемый 0x35 отвечают 0xFF (выглядит как «QE уже включён»),
     * поэтому дополнительно читаем SR1 (0x05) - у живого чипа там не 0xFF.
     */
    ret = spi_flash_common_set_io_mode(chip,
                                       spi_flash_common_write_status_8b_wrsr2,
                                       spi_flash_common_read_status_8b_rdsr2,
                                       EON_SR2_QE_BIT);
    if (ret == ESP_OK) {
        uint32_t sr2 = 0;
        uint32_t sr1 = 0;
        ret = spi_flash_common_read_status_8b_rdsr2(chip, &sr2);
        if (ret == ESP_OK) {
            ret = spi_flash_common_read_status_8b_rdsr(chip, &sr1);
        }
        if (ret == ESP_OK && (sr2 & 0x2) && sr2 != 0xFF && sr1 != 0xFF) {
            return ESP_OK;
        }
    }

    /*
     * Путь 2 (Winbond/GD 25LQ/FM/Puya и др.): «generic»-соглашение -
     * 16-битный статус, запись WRSR (0x01), QE = бит 9, проверка RDSR (0x05)
     * + RDSR2 (0x35). Дополнительно проверяем, что SR1 через 0x05 разумный.
     */
    ret = spi_flash_chip_generic_set_io_mode(chip);
    if (ret == ESP_OK) {
        uint32_t sr1 = 0;
        ret = spi_flash_common_read_status_8b_rdsr(chip, &sr1);
        if (ret == ESP_OK && sr1 != 0xFF) {
            return ESP_OK;
        }
    }

    /*
     * Ни один путь QE не подтвердил. Вместо падения всей инициализации
     * флеша понижаем режим API-доступа до DIO: исполнение кода это не
     * затрагивает (инструкции читаются в режиме из заголовка образа), а
     * host перенастраивается на каждое чтение (config_host_io_mode).
     */
    chip->read_mode = SPI_FLASH_DIO;
    return ESP_OK;
}

IRAM_ATTR static esp_err_t spi_flash_chip_eon_get_io_mode(esp_flash_t *chip, esp_flash_io_mode_t *out_io_mode)
{
    uint32_t sr;
    /* У EON EN25QH/EN25QE бит QE - бит 1 SR2 (RDSR2 0x35), как у GD. */
    esp_err_t ret = spi_flash_common_read_status_8b_rdsr2(chip, &sr);
    if (ret != ESP_OK) {
        return ret;
    }
    *out_io_mode = (sr & EON_SR2_QE_BIT) ? SPI_FLASH_QOUT : 0;
    return ESP_OK;
}

DRAM_ATTR const spi_flash_chip_t esp_flash_chip_eon = {
    .name = eon_chip_name,
    .timeout = &spi_flash_chip_generic_timeout,
    .probe = spi_flash_chip_eon_probe,
    .reset = spi_flash_chip_generic_reset,
    .detect_size = spi_flash_chip_generic_detect_size,
    .erase_chip = spi_flash_chip_generic_erase_chip,
    .erase_sector = spi_flash_chip_winbond_erase_sector,
    .erase_block = spi_flash_chip_winbond_erase_block,
    .sector_size = 4 * 1024,
    .block_erase_size = 64 * 1024,

    .get_chip_write_protect = spi_flash_chip_generic_get_write_protect,
    .set_chip_write_protect = spi_flash_chip_generic_set_write_protect,

    .num_protectable_regions = 0,
    .protectable_regions = NULL,
    .get_protected_regions = NULL,
    .set_protected_regions = NULL,

    .read = spi_flash_chip_winbond_read,
    .write = spi_flash_chip_generic_write,
    .program_page = spi_flash_chip_winbond_page_program,
    .page_size = 256,
    .write_encrypted = spi_flash_chip_generic_write_encrypted,

    .wait_idle = spi_flash_chip_generic_wait_idle,
    .set_io_mode = spi_flash_chip_eon_set_io_mode,
    .get_io_mode = spi_flash_chip_eon_get_io_mode,

    .read_reg = spi_flash_chip_generic_read_reg,
    .yield = spi_flash_chip_generic_yield,
    .sus_setup = spi_flash_chip_generic_suspend_cmd_conf,
    .read_unique_id = spi_flash_chip_generic_read_unique_id,
    .get_chip_caps = spi_flash_chip_eon_get_caps,
    .config_host_io_mode = spi_flash_chip_generic_config_host_io_mode,
};

/*
 * Расширенный список зарегистрированных чип-драйверов: EON первым, затем
 * штатные драйверы IDF, generic catch-all - последним. Доступ к списку
 * идёт через переопределённый ниже указатель.
 */
DRAM_ATTR const spi_flash_chip_t *eon_registered_chips[] = {
    &esp_flash_chip_eon,
    &esp_flash_chip_issi,
    &esp_flash_chip_gd,
    &esp_flash_chip_mxic,
    &esp_flash_chip_winbond,
    &esp_flash_chip_boya,
    &esp_flash_chip_th,
    &esp_flash_chip_generic, /* catch-all, должен быть последним */
    NULL,
};

/*
 * Тот же символ и тип, что и указатель в libspi_flash.a
 * (spi_flash_chip_drivers.c.obj). Этот объект кроме данного символа больше
 * ничего глобального не экспортирует, поэтому наше определение полностью
 * замещает встроенный список во время линковки.
 */
DRAM_ATTR const spi_flash_chip_t **esp_flash_registered_chips = eon_registered_chips;

#ifdef __cplusplus
}
#endif
