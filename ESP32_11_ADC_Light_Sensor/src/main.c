/**
 * ==========================================================================
 * PROGRAM 11: ADC Light Sensor + Potensiometer → LED Brightness Control
 * ==========================================================================
 * Modul 04 - ADC | Praktikum Sistem Embedded
 * 
 * Deskripsi:
 *   Program ini membaca DUA input analog secara bersamaan:
 *     1. Potensiometer → mengatur batas MAKSIMUM kecerahan LED (manual)
 *     2. LDR (Light Dependent Resistor) → auto-adjust kecerahan LED
 *        berdasarkan cahaya lingkungan sekitar
 *   
 *   Logika:
 *     - Potensio menentukan level max brightness (0-100%)
 *     - LDR mendeteksi cahaya: gelap → LED terang, terang → LED redup
 *     - Brightness akhir = potensio_level × ldr_factor
 *   
 *   Rangkaian:
 *     Potensiometer:
 *       VCC(3.3V) ──[POT Wiper]── GPIO34 (ADC)
 *       GND ──────────────────────┘
 *
 *     LDR (voltage divider):
 *       3.3V ──[LDR]──┬──[R=10kΩ]── GND
 *                      │
 *                   GPIO35 (ADC)
 *
 *     LED:
 *       GPIO2 ──[R=220Ω]──[LED]── GND
 *
 * Klasifikasi Level Cahaya:
 *   - GELAP  : < 10 lux    → LED nyala terang
 *   - REDUP  : 10-100 lux  → LED cukup terang
 *   - NORMAL : 100-500 lux → LED redup
 *   - TERANG : > 500 lux   → LED hampir mati
 * ==========================================================================
 */

#include <stdio.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/ledc.h"
#include "esp_log.h"

static const char *TAG = "LDR_POT";

/* ====== Konfigurasi ADC Channel ====== */
#if CONFIG_IDF_TARGET_ESP32
    /* Potensiometer */
    #define POT_CHANNEL     ADC_CHANNEL_6       /* GPIO34 */
    #define POT_GPIO        34
    /* LDR */
    #define LDR_CHANNEL     ADC_CHANNEL_7       /* GPIO35 */
    #define LDR_GPIO        35
    /* LED */
    #define LED_GPIO        2
#elif CONFIG_IDF_TARGET_ESP32S2 || CONFIG_IDF_TARGET_ESP32S3
    /* Potensiometer */
    #define POT_CHANNEL     ADC_CHANNEL_3       /* GPIO4 */
    #define POT_GPIO        4
    /* LDR */
    #define LDR_CHANNEL     ADC_CHANNEL_4       /* GPIO5 */
    #define LDR_GPIO        5
    /* LED */
    #define LED_GPIO        2
#else
    #define POT_CHANNEL     ADC_CHANNEL_6
    #define POT_GPIO        34
    #define LDR_CHANNEL     ADC_CHANNEL_7
    #define LDR_GPIO        35
    #define LED_GPIO        2
#endif

#define ADC_ATTEN       ADC_ATTEN_DB_12

/* ====== Konfigurasi Hardware ====== */
#define R_DIVIDER       10000.0f    /* Resistor pembagi LDR: 10kΩ */
#define V_SUPPLY        3300.0f     /* Tegangan supply: 3.3V (dalam mV) */

/* Konstanta konversi LDR ke Lux */
#define LDR_K           500000.0f
#define LDR_GAMMA       0.7f

/* Ambang batas klasifikasi (lux) */
#define LUX_DARK        10.0f
#define LUX_DIM         100.0f
#define LUX_NORMAL      500.0f

/* ====== Konfigurasi LEDC (PWM) untuk LED ====== */
#define LEDC_TIMER          LEDC_TIMER_0
#define LEDC_MODE           LEDC_LOW_SPEED_MODE
#define LEDC_CHANNEL        LEDC_CHANNEL_0
#define LEDC_DUTY_RES       LEDC_TIMER_10_BIT   /* Resolusi 10-bit: 0-1023 */
#define LEDC_FREQUENCY      5000                 /* 5kHz PWM */
#define LEDC_MAX_DUTY       1023                 /* (2^10) - 1 */

/* Interval & sampling */
#define READ_INTERVAL_MS    500
#define NUM_SAMPLES         8

/* ====== Handle global ====== */
static adc_oneshot_unit_handle_t adc_handle;
static adc_cali_handle_t cali_handle = NULL;

/**
 * @brief Inisialisasi kalibrasi ADC
 */
static bool adc_calibration_init(void)
{
    esp_err_t ret;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    ESP_LOGI(TAG, "Kalibrasi: menggunakan Curve Fitting");
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id  = ADC_UNIT_1,
        .atten    = ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_cali_create_scheme_curve_fitting(&cali_config, &cali_handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    ESP_LOGI(TAG, "Kalibrasi: menggunakan Line Fitting");
    adc_cali_line_fitting_config_t cali_config = {
        .unit_id  = ADC_UNIT_1,
        .atten    = ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_cali_create_scheme_line_fitting(&cali_config, &cali_handle);
#else
    ESP_LOGW(TAG, "Kalibrasi tidak didukung pada platform ini");
    return false;
#endif

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Kalibrasi ADC berhasil");
        return true;
    } else {
        ESP_LOGW(TAG, "Kalibrasi ADC gagal: %s", esp_err_to_name(ret));
        return false;
    }
}

/**
 * @brief Inisialisasi LEDC PWM untuk LED
 */
static void led_pwm_init(void)
{
    /* Konfigurasi Timer LEDC */
    ledc_timer_config_t timer_conf = {
        .speed_mode      = LEDC_MODE,
        .timer_num       = LEDC_TIMER,
        .duty_resolution = LEDC_DUTY_RES,
        .freq_hz         = LEDC_FREQUENCY,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_conf));

    /* Konfigurasi Channel LEDC */
    ledc_channel_config_t channel_conf = {
        .speed_mode = LEDC_MODE,
        .channel    = LEDC_CHANNEL,
        .timer_sel  = LEDC_TIMER,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = LED_GPIO,
        .duty       = 0,
        .hpoint     = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_conf));

    ESP_LOGI(TAG, "LED PWM diinisialisasi pada GPIO%d", LED_GPIO);
}

/**
 * @brief Set kecerahan LED (0-1023)
 */
static void led_set_brightness(uint32_t duty)
{
    if (duty > LEDC_MAX_DUTY) duty = LEDC_MAX_DUTY;
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, duty);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL);
}

/**
 * @brief Baca ADC dengan multi-sampling (rata-rata)
 */
static int adc_read_avg(adc_channel_t channel)
{
    int raw_sum = 0;
    for (int i = 0; i < NUM_SAMPLES; i++) {
        int adc_raw;
        adc_oneshot_read(adc_handle, channel, &adc_raw);
        raw_sum += adc_raw;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return raw_sum / NUM_SAMPLES;
}

/**
 * @brief Hitung resistansi LDR dari tegangan (voltage divider)
 */
static float calculate_ldr_resistance(float voltage_mv)
{
    if (voltage_mv <= 0) return 999999.0f;
    return R_DIVIDER * (V_SUPPLY - voltage_mv) / voltage_mv;
}

/**
 * @brief Estimasi lux dari resistansi LDR
 */
static float estimate_lux(float resistance)
{
    if (resistance <= 0) return 9999.0f;
    return LDR_K / powf(resistance, LDR_GAMMA);
}

/**
 * @brief Klasifikasi level cahaya → string
 */
static const char* classify_light(float lux)
{
    if (lux < LUX_DARK)    return "GELAP ";
    if (lux < LUX_DIM)     return "REDUP ";
    if (lux < LUX_NORMAL)  return "NORMAL";
    return "TERANG";
}

/**
 * @brief Hitung faktor LDR (0.0 - 1.0)
 *        Gelap → faktor tinggi (LED terang)
 *        Terang → faktor rendah (LED redup)
 */
static float calculate_ldr_factor(float lux)
{
    /* Skala logaritmik: 1 lux → 1.0, 1000 lux → 0.0 */
    if (lux <= 1.0f) return 1.0f;
    if (lux >= 1000.0f) return 0.0f;

    /* Inverse logaritmik: semakin terang, semakin kecil faktor */
    float factor = 1.0f - (log10f(lux) / 3.0f);  /* 3.0 = log10(1000) */
    if (factor < 0.0f) factor = 0.0f;
    if (factor > 1.0f) factor = 1.0f;
    return factor;
}

/**
 * @brief Tampilkan bar visual
 */
static void print_bar(const char *label, float value, float max_val, int width)
{
    int filled = (int)(value * width / max_val);
    if (filled < 0) filled = 0;
    if (filled > width) filled = width;

    printf("  %s [", label);
    for (int i = 0; i < width; i++) {
        if (i < filled) printf("█");
        else printf("░");
    }
    printf("] %3d%%\n", (int)(value * 100.0f / max_val));
}

/* ====== MAIN ====== */
void app_main(void)
{
    /* ====== INISIALISASI ADC ====== */
    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = ADC_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_cfg, &adc_handle));

    /* Konfigurasi channel Potensiometer */
    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten    = ADC_ATTEN,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, POT_CHANNEL, &chan_cfg));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, LDR_CHANNEL, &chan_cfg));

    /* Inisialisasi kalibrasi */
    bool cali_ok = adc_calibration_init();

    /* Inisialisasi LED PWM */
    led_pwm_init();

    /* Cetak info */
    ESP_LOGI(TAG, "╔════════════════════════════════════════╗");
    ESP_LOGI(TAG, "║  LED Brightness: Potensio + LDR       ║");
    ESP_LOGI(TAG, "╠════════════════════════════════════════╣");
    ESP_LOGI(TAG, "║  POTENSIO : GPIO%d (ADC1_CH%d)         ║", POT_GPIO, POT_CHANNEL);
    ESP_LOGI(TAG, "║  LDR      : GPIO%d (ADC1_CH%d)         ║", LDR_GPIO, LDR_CHANNEL);
    ESP_LOGI(TAG, "║  LED (PWM): GPIO%d                     ║", LED_GPIO);
    ESP_LOGI(TAG, "║  Kalibrasi: %-3s                       ║", cali_ok ? "Ya" : "Tidak");
    ESP_LOGI(TAG, "╠════════════════════════════════════════╣");
    ESP_LOGI(TAG, "║  Potensio → Max brightness (manual)   ║");
    ESP_LOGI(TAG, "║  LDR → Auto-adjust (gelap=terang)     ║");
    ESP_LOGI(TAG, "║  LED = Potensio × LDR_factor          ║");
    ESP_LOGI(TAG, "╚════════════════════════════════════════╝");

    int counter = 0;

    /* ====== LOOP UTAMA ====== */
    while (1) {
        /* --- Baca Potensiometer --- */
        int pot_raw = adc_read_avg(POT_CHANNEL);
        int pot_mv = 0;
        if (cali_ok) {
            adc_cali_raw_to_voltage(cali_handle, pot_raw, &pot_mv);
        }
        /* Potensio level: 0.0 - 1.0 */
        float pot_level = pot_raw / 4095.0f;

        /* --- Baca LDR --- */
        int ldr_raw = adc_read_avg(LDR_CHANNEL);
        int ldr_mv = 0;
        if (cali_ok) {
            adc_cali_raw_to_voltage(cali_handle, ldr_raw, &ldr_mv);
        }

        /* Hitung resistansi LDR & estimasi lux */
        float r_ldr = calculate_ldr_resistance((float)ldr_mv);
        float lux = estimate_lux(r_ldr);
        const char *level = classify_light(lux);

        /* Faktor LDR: gelap=1.0, terang=0.0 */
        float ldr_factor = calculate_ldr_factor(lux);

        /* --- Hitung brightness akhir --- */
        float brightness = pot_level * ldr_factor;
        uint32_t led_duty = (uint32_t)(brightness * LEDC_MAX_DUTY);

        /* Set LED brightness */
        led_set_brightness(led_duty);

        /* --- Tampilkan hasil --- */
        counter++;
        printf("\n[%04d] ─────────────────────────────────────\n", counter);
        printf("  POTENSIO : Raw=%4d | %4d mV | Level=%3d%%\n",
               pot_raw, pot_mv, (int)(pot_level * 100));
        printf("  LDR      : Raw=%4d | %4d mV | R=%.0fΩ | %.1f lux | %s\n",
               ldr_raw, ldr_mv, r_ldr, lux, level);
        printf("  LDR Factor: %.2f (gelap=1.0, terang=0.0)\n", ldr_factor);
        printf("  ─────────────────────────────────────────\n");
        printf("  LED DUTY : %d/%d (%.0f%%)\n",
               (int)led_duty, LEDC_MAX_DUTY, brightness * 100);

        /* Bar visual */
        print_bar("POT ", pot_level, 1.0f, 20);
        print_bar("LDR ", ldr_factor, 1.0f, 20);
        print_bar("LED ", brightness, 1.0f, 20);

        vTaskDelay(pdMS_TO_TICKS(READ_INTERVAL_MS));
    }
}
