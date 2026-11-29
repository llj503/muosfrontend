#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "muxshare.h"
#include <common/ui/orientation.h>
#include "ui/ui_muxdarkos.h"

#define DARKOS(NAME, UDATA) 1,
enum { ui_count_dynamic = E_SIZE(DARKOS_ELEMENTS) };
#undef DARKOS

#define DARKOS(NAME, UDATA) static int NAME##_original;
DARKOS_ELEMENTS
#undef DARKOS

#define JOY_BASE_PLAY "/sys/devices/platform/play_joystick/"
#define JOY_BASE_RK   "/sys/devices/platform/rk3562-joystick/"
#define FAN_CFG       "/home/ark/.config/fan.cfg"
#define LED_CFG       "/home/ark/.config/led.cfg"
#define PWR_LED_GPIO  "/sys/devices/platform/power-leds/gpio"
#define PANEL_PARAM   "/sys/module/rockchipdrm/parameters/bcs_"
#define BAT_LED_RED   "/sys/class/leds/red/battery_threshold"
#define BAT_LED_GREEN "/sys/class/leds/green/battery_threshold"
#define ZRAM_CONF     "/etc/zram.conf"
#define BP_CONF       "/etc/batteryplus/batteryplus.conf"
#define BP_DATA       "/home/ark/.config/batteryplus"

#define DARKOS_LED_MODES                                                                                               \
    "Joystick", "Scrolling", "Breathing", "Breathing_Red", "Breathing_Green", "Breathing_Blue",                        \
    "Breathing_Blue_Red", "Breathing_Green_Blue", "Breathing_Red_Green", "Breathing_Red_Green_Blue",                   \
    "Red_Green_Blue", "Blue_Red", "Blue", "Green_Blue", "Green", "Red_Green", "Red", "OFF"

// mcu_led 控制器模式字节，顺序与 dArkOS 的 ledEffects 表一致
static const char *led_mcu_mode_values[13] = {"3", "1", "2", "5", "4", "6", "7", "8", "19", "17", "18", "23", "24"};

static mux_dialogue save_dlg;

static lv_obj_t *ui_objects[ui_count_dynamic];
static lv_obj_t *ui_objects_value[ui_count_dynamic];
static lv_obj_t *ui_objects_glyph[ui_count_dynamic];
static lv_obj_t *ui_objects_panel[ui_count_dynamic];

static long long cpu_freqs[32];
static int cpu_freq_count;
static long long gpu_freqs[32];
static int gpu_freq_count;
static long long dmc_freqs[32];
static int dmc_freq_count;

static char *cpu_max_options[33];
static char *gpu_max_options[33];
static char *dmc_max_options[33];
static char *fan_options[5];
static char *switch_options[2];
static char *reset_options[2];
static char *power_led_options[3];
static char *led_bri_options[3];
static char *led_mode_options[18];
static char *led_mcu_mode_options[13];
static char *zram_size_options[5];
static char *zram_algo_options[4];
static char *bp_mode_options[2];
static char *bp_clear_options[2];
static char *sd_mode_options[2];
static char *loader_emmc_options[1];
static char *loader_tf_options[1];
static char *loader_action_options[4];
static char *joy_cal_options[2];
static char loader_emmc_text[64];
static char loader_tf_text[64];
static int loader_restore_ready;
static const long long zram_size_values[5] = {134217728LL, 268435456LL, 536870912LL, 1073741824LL, 2147483648LL};
static const char *zram_algo_values[4] = {"lzo", "lzo-rle", "lz4", "zstd"};
static char **led_mode_active;
static int led_mode_active_count;
static int led_mcu_type;
static char *core_options[4];
static char *panel_options[101];
static char *deadzone_options[181];
static char *batt_threshold_options[20];

static char cpu_labels[32][32];
static char gpu_labels[32][32];
static char dmc_labels[32][32];
static char panel_values[101][8];
static char deadzone_values[181][8];
static char batt_threshold_values[20][8];
static char core_values[4][8];

static const char *joy_base(void) {
    static const char *base = NULL;
    if (!base) base = file_exist(JOY_BASE_PLAY "adc_deadzone") ? JOY_BASE_PLAY : JOY_BASE_RK;
    return base;
}

static int read_int_file(const char *path, const int fallback) {
    FILE *fp = fopen(path, "r");
    if (!fp) return fallback;

    int value = fallback;
    if (fscanf(fp, "%d", &value) != 1) value = fallback;
    fclose(fp);
    return value;
}

static int cfg_value_int(const char *path, const char *key, const int fallback) {
    FILE *fp = fopen(path, "r");
    if (!fp) return fallback;

    const size_t key_len = strlen(key);
    int value = fallback;

    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, key_len) != 0 || line[key_len] != '=') continue;
        value = (int) strtol(line + key_len + 1, NULL, 10);
    }

    fclose(fp);
    return value;
}

static void cfg_value_str(const char *path, const char *key, char *out, const size_t out_size, const char *fallback) {
    snprintf(out, out_size, "%s", fallback);

    FILE *fp = fopen(path, "r");
    if (!fp) return;

    const size_t key_len = strlen(key);
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, key_len) != 0 || line[key_len] != '=') continue;
        char *value = line + key_len + 1;
        value[strcspn(value, "\r\n")] = '\0';
        snprintf(out, out_size, "%s", value);
    }

    fclose(fp);
}

static long long cfg_value_ll(const char *path, const char *key, const long long fallback) {
    long long value = fallback;

    FILE *fp = fopen(path, "r");
    if (!fp) return value;

    const size_t key_len = strlen(key);
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, key_len) != 0 || line[key_len] != '=') continue;
        value = strtoll(line + key_len + 1, NULL, 10);
    }

    fclose(fp);
    return value;
}

static int bp_service_enabled(void) {
    const char *const argv[] = {"systemctl", "is-enabled", "batteryplus.service", NULL};
    char *out = get_execute_result_argv(argv, -1);
    if (!out) return 0;

    net_trim(out);
    const int enabled = strcmp(out, "enabled") == 0;
    free(out);
    return enabled;
}

static void read_loader_version(const char *kind, char *out, const size_t out_size) {
    snprintf(out, out_size, "N/A");

    char command[160];
    snprintf(command, sizeof(command),
             "d=$(/usr/local/bin/loader-targets 2>/dev/null | awk '$1==\"%s\"{print $2}'); "
             "[ -n \"$d\" ] && /usr/local/bin/loader-version \"$d\"",
             kind);
    const char *const argv[] = {"/bin/sh", "-c", command, NULL};
    char *result = get_execute_result_argv(argv, -1);
    if (!result) return;

    net_trim(result);
    if (*result) snprintf(out, out_size, "%s", result);
    free(result);
}

static int sd2_card_present(void) {
    const char *const argv[] = {
        "/bin/sh", "-c",
        "root=$(findmnt -no SOURCE / 2>/dev/null); root=${root#/dev/}; root=${root%%p[0-9]*}; "
        "for d in /sys/block/mmcblk*; do [ -e \"$d\" ] || continue; "
        "n=${d##*/}; [ \"$n\" = \"$root\" ] && continue; case \"$n\" in *boot*) continue ;; esac; "
        "[ \"$(cat \"$d/device/type\" 2>/dev/null)\" = SD ] && echo \"$n\" && exit 0; done; exit 1",
        NULL
    };
    char *result = get_execute_result_argv(argv, -1);
    const int present = result && *result;
    free(result);
    return present;
}

static int loader_backup_present(void) {
    const char *const argv[] = {"/bin/sh", "-c", "/usr/local/bin/loader-restore --list 2>/dev/null | head -n1", NULL};
    char *result = get_execute_result_argv(argv, -1);
    const int present = result && *result;
    free(result);
    return present;
}

static int read_freq_list(const char *path, long long *values, const int max) {
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;

    int count = 0;
    long long value;
    while (count < max && fscanf(fp, "%lld", &value) == 1) {
        if (value > 0) values[count++] = value;
    }

    fclose(fp);

    for (int i = 1; i < count; i++) {
        const long long current = values[i];
        int j = i - 1;
        while (j >= 0 && values[j] > current) {
            values[j + 1] = values[j];
            j--;
        }
        values[j + 1] = current;
    }

    return count;
}

static void build_freq_options(
    char labels[][32], const long long *freqs, const int count, char **options, const char *default_label, const int mhz_div
) {
    options[0] = (char *) default_label;
    for (int i = 0; i < count; i++) {
        snprintf(labels[i], 32, "%lld MHz", freqs[i] / mhz_div);
        options[i + 1] = labels[i];
    }
}

static int freq_choice(const long long *freqs, const int count, const long long current) {
    if (count <= 0) return 0;
    if (current >= freqs[count - 1]) return 0;

    for (int i = 0; i < count; i++) {
        if (freqs[i] == current) return i + 1;
    }

    return 0;
}

static int config_freq_choice(const long long *freqs, const int count, const char *value) {
    const long long parsed = strtoll(value ? value : "", NULL, 10);
    if (parsed <= 0) return 0;
    return freq_choice(freqs, count, parsed);
}

static void set_devfreq_limit(const char *pattern, const long long value) {
    glob_t found = {0};
    if (glob(pattern, 0, NULL, &found) != 0) {
        globfree(&found);
        return;
    }

    for (size_t i = 0; i < found.gl_pathc; i++) {
        FILE *fp = fopen(found.gl_pathv[i], "w");
        if (fp) {
            fprintf(fp, "%lld", value);
            fclose(fp);
        }
    }

    globfree(&found);
}

static long long read_freq_max(const char *pattern) {
    glob_t found = {0};
    long long value = 0;

    if (glob(pattern, 0, NULL, &found) == 0 && found.gl_pathc > 0) {
        FILE *fp = fopen(found.gl_pathv[0], "r");
        if (fp) {
            if (fscanf(fp, "%lld", &value) != 1) value = 0;
            fclose(fp);
        }
    }

    globfree(&found);
    return value;
}

static int current_power_led(void) {
    char *buffer = read_all_char_from(PWR_LED_GPIO);
    if (!buffer) return 2;

    const int red = strstr(buffer, "red 1") != NULL;
    const int green = strstr(buffer, "green 1") != NULL;
    free(buffer);

    if (red) return 0;
    if (green) return 1;
    return 2;
}

static int current_fan_mode(void) {
    if (!file_exist(FAN_CFG)) return 0;

    char text[32];
    cfg_value_str(FAN_CFG, "MODE", text, sizeof(text), "smart");

    if (strcmp(text, "off") == 0) return 1;
    if (strcmp(text, "smart") == 0 || strcmp(text, "auto") == 0) return 0;

    const int pwm = cfg_value_int(FAN_CFG, "PWM", 255);
    if (pwm <= 120) return 2;
    if (pwm <= 220) return 3;
    return 4;
}

static void init_navigation_group(void) {
    for (int i = 0; i < 101; i++) {
        snprintf(panel_values[i], sizeof(panel_values[i]), "%d", i);
        panel_options[i] = panel_values[i];
    }

    for (int i = 0; i < 181; i++) {
        snprintf(deadzone_values[i], sizeof(deadzone_values[i]), "%d", i * 10);
        deadzone_options[i] = deadzone_values[i];
    }

    for (int i = 0; i < 20; i++) {
        snprintf(batt_threshold_values[i], sizeof(batt_threshold_values[i]), "%d%%", 5 + i * 5);
        batt_threshold_options[i] = batt_threshold_values[i];
    }

    for (int i = 0; i < 4; i++) {
        snprintf(core_values[i], sizeof(core_values[i]), "%d", i + 1);
        core_options[i] = core_values[i];
    }

    fan_options[0] = lang.muxdarkos.fan_smart;
    fan_options[1] = lang.muxdarkos.fan_off;
    fan_options[2] = lang.muxdarkos.fan_low;
    fan_options[3] = lang.muxdarkos.fan_medium;
    fan_options[4] = lang.muxdarkos.fan_high;

    switch_options[0] = lang.generic.disabled;
    switch_options[1] = lang.generic.enabled;

    reset_options[0] = lang.generic.disabled;
    reset_options[1] = lang.muxdarkos.panel_reset;

    power_led_options[0] = lang.muxdarkos.led_red;
    power_led_options[1] = lang.muxdarkos.led_green;
    power_led_options[2] = lang.generic.disabled;

    led_bri_options[0] = lang.muxdarkos.bri_low;
    led_bri_options[1] = lang.muxdarkos.bri_medium;
    led_bri_options[2] = lang.muxdarkos.bri_high;

    static const char *led_modes[] = {DARKOS_LED_MODES};
    for (int i = 0; i < 18; i++) led_mode_options[i] = (char *) led_modes[i];

    // /dev/spidev0.0 存在即 ws2812 灯带方案, 否则为 mcu_led 串口控制器
    led_mcu_type = !file_exist("/dev/spidev0.0");
    if (led_mcu_type) {
        led_mcu_mode_options[0] = lang.muxdarkos.ledm_red;
        led_mcu_mode_options[1] = lang.muxdarkos.ledm_green;
        led_mcu_mode_options[2] = lang.muxdarkos.ledm_blue;
        led_mcu_mode_options[3] = lang.muxdarkos.ledm_yellow;
        led_mcu_mode_options[4] = lang.muxdarkos.ledm_cyan;
        led_mcu_mode_options[5] = lang.muxdarkos.ledm_magenta;
        led_mcu_mode_options[6] = lang.muxdarkos.ledm_rainbow;
        led_mcu_mode_options[7] = lang.muxdarkos.ledm_scrolling;
        led_mcu_mode_options[8] = lang.muxdarkos.ledm_breathing_red;
        led_mcu_mode_options[9] = lang.muxdarkos.ledm_breathing_green;
        led_mcu_mode_options[10] = lang.muxdarkos.ledm_breathing_blue;
        led_mcu_mode_options[11] = lang.muxdarkos.ledm_breathing_rainbow;
        led_mcu_mode_options[12] = lang.muxdarkos.ledm_breathing_cycle;
        led_mode_active = led_mcu_mode_options;
        led_mode_active_count = 13;
    } else {
        led_mode_active = led_mode_options;
        led_mode_active_count = 18;
    }

    static const char *zram_sizes[] = {"128M", "256M", "512M", "1024M", "2048M"};
    for (int i = 0; i < 5; i++) zram_size_options[i] = (char *) zram_sizes[i];
    for (int i = 0; i < 4; i++) zram_algo_options[i] = (char *) zram_algo_values[i];
    bp_mode_options[0] = lang.muxdarkos.bp_mode_bp;
    bp_mode_options[1] = lang.muxdarkos.bp_mode_drv;
    bp_clear_options[0] = lang.generic.disabled;
    bp_clear_options[1] = lang.muxdarkos.bp_clear_action;

    sd_mode_options[0] = lang.muxdarkos.sd_main;
    sd_mode_options[1] = lang.muxdarkos.sd_sd2;

    read_loader_version("emmc", loader_emmc_text, sizeof(loader_emmc_text));
    read_loader_version("tf", loader_tf_text, sizeof(loader_tf_text));
    loader_emmc_options[0] = loader_emmc_text;
    loader_tf_options[0] = loader_tf_text;
    loader_restore_ready = loader_backup_present();

    int loader_action_count = 0;
    loader_action_options[loader_action_count++] = lang.generic.disabled;
    loader_action_options[loader_action_count++] = lang.muxdarkos.loader_update_emmc;
    loader_action_options[loader_action_count++] = lang.muxdarkos.loader_update_tf;
    if (loader_restore_ready) loader_action_options[loader_action_count++] = lang.muxdarkos.loader_restore;

    joy_cal_options[0] = lang.generic.disabled;
    joy_cal_options[1] = lang.muxdarkos.joy_cal_start;

    cpu_freq_count = read_freq_list("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies",
                                    cpu_freqs, 32);
    gpu_freq_count = read_freq_list("/sys/class/devfreq/ff320000.gpu/available_frequencies", gpu_freqs, 32);
    dmc_freq_count = read_freq_list("/sys/class/devfreq/dmc/available_frequencies", dmc_freqs, 32);

    build_freq_options(cpu_labels, cpu_freqs, cpu_freq_count, cpu_max_options, lang.muxdarkos.freq_default, 1000);
    build_freq_options(gpu_labels, gpu_freqs, gpu_freq_count, gpu_max_options, lang.muxdarkos.freq_default, 1000000);
    build_freq_options(dmc_labels, dmc_freqs, dmc_freq_count, dmc_max_options, lang.muxdarkos.freq_default, 1000000);

    INIT_OPTION_ITEM(-1, darkos, fan_mode, lang.muxdarkos.fan, "fan", fan_options, 5);
    INIT_OPTION_ITEM(-1, darkos, cpu_max, lang.muxdarkos.cpu_max, "cpu", cpu_max_options, cpu_freq_count + 1);
    INIT_OPTION_ITEM(-1, darkos, gpu_max, lang.muxdarkos.gpu_max, "gpu", gpu_max_options, gpu_freq_count + 1);
    INIT_OPTION_ITEM(-1, darkos, dmc_max, lang.muxdarkos.dmc_max, "dmc", dmc_max_options, dmc_freq_count + 1);
    INIT_OPTION_ITEM(-1, darkos, cpu_cores, lang.muxdarkos.cpu_cores, "cores", core_options, 4);
    INIT_OPTION_ITEM(-1, darkos, panel_contrast, lang.muxdarkos.contrast, "contrast", panel_options, 101);
    INIT_OPTION_ITEM(-1, darkos, panel_saturation, lang.muxdarkos.saturation, "saturation", panel_options, 101);
    INIT_OPTION_ITEM(-1, darkos, panel_hue, lang.muxdarkos.hue, "hue", panel_options, 101);
    INIT_OPTION_ITEM(-1, darkos, panel_reset, lang.muxdarkos.panel_reset, "reset", reset_options, 2);
    INIT_OPTION_ITEM(-1, darkos, joy_deadzone, lang.muxdarkos.deadzone, "deadzone", deadzone_options, 181);
    INIT_OPTION_ITEM(-1, darkos, swap_ab, lang.muxdarkos.swap_ab, "swapab", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, swap_xy, lang.muxdarkos.swap_xy, "swapxy", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, linear_triggers, lang.muxdarkos.linear_triggers, "trigger", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, power_led, lang.muxdarkos.power_led, "powerled", power_led_options, 3);
    INIT_OPTION_ITEM(-1, darkos, batt_threshold, lang.muxdarkos.batt_threshold, "batt", batt_threshold_options, 20);
    INIT_OPTION_ITEM(-1, darkos, joy_led, lang.muxdarkos.joy_led, "joyled", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, joy_led_mode, lang.muxdarkos.joy_led_mode, "ledmode", led_mode_active,
                     led_mode_active_count);
    INIT_OPTION_ITEM(-1, darkos, joy_led_bri, lang.muxdarkos.joy_led_bri, "ledbri", led_bri_options, 3);
    INIT_OPTION_ITEM(-1, darkos, zram, lang.muxdarkos.zram, "zram", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, zram_size, lang.muxdarkos.zram_size, "zramsize", zram_size_options, 5);
    INIT_OPTION_ITEM(-1, darkos, zram_algo, lang.muxdarkos.zram_algo, "zramalgo", zram_algo_options, 4);
    INIT_OPTION_ITEM(-1, darkos, bp, lang.muxdarkos.bp, "batteryplus", switch_options, 2);
    INIT_OPTION_ITEM(-1, darkos, bp_mode, lang.muxdarkos.bp_mode, "batterymode", bp_mode_options, 2);
    INIT_OPTION_ITEM(-1, darkos, bp_clear, lang.muxdarkos.bp_clear, "batteryclear", bp_clear_options, 2);
    INIT_OPTION_ITEM(-1, darkos, sd_mode, lang.muxdarkos.sd, "sdcard", sd_mode_options, 2);
    INIT_OPTION_ITEM(-1, darkos, loader_emmc, lang.muxdarkos.loader_emmc, "emmcldr", loader_emmc_options, 1);
    INIT_OPTION_ITEM(-1, darkos, loader_tf, lang.muxdarkos.loader_tf, "tfldr", loader_tf_options, 1);
    INIT_OPTION_ITEM(-1, darkos, loader_action, lang.muxdarkos.loader_action, "ldraction", loader_action_options,
                     loader_action_count);
    INIT_OPTION_ITEM(-1, darkos, joy_cal, lang.muxdarkos.joy_cal, "joycal", joy_cal_options, 2);

    reset_ui_groups();
    add_ui_groups(ui_objects, ui_objects_value, ui_objects_glyph, ui_objects_panel, 0);

    if (!file_exist("/sys/devices/platform/pwm-fan")) HIDE_OPTION_ITEM(darkos, fan_mode);
    if (cpu_freq_count <= 0) HIDE_OPTION_ITEM(darkos, cpu_max);
    if (!file_exist("/sys/devices/system/cpu/cpu1/online")) HIDE_OPTION_ITEM(darkos, cpu_cores);
    if (gpu_freq_count <= 0) HIDE_OPTION_ITEM(darkos, gpu_max);
    if (dmc_freq_count <= 0) HIDE_OPTION_ITEM(darkos, dmc_max);
    if (!file_exist(PANEL_PARAM "contrast")) {
        HIDE_OPTION_ITEM(darkos, panel_contrast);
        HIDE_OPTION_ITEM(darkos, panel_saturation);
        HIDE_OPTION_ITEM(darkos, panel_hue);
        HIDE_OPTION_ITEM(darkos, panel_reset);
    }
    if (!file_exist(JOY_BASE_PLAY "adc_deadzone") && !file_exist(JOY_BASE_RK "adc_deadzone")) {
        HIDE_OPTION_ITEM(darkos, joy_deadzone);
        HIDE_OPTION_ITEM(darkos, swap_ab);
        HIDE_OPTION_ITEM(darkos, swap_xy);
        HIDE_OPTION_ITEM(darkos, linear_triggers);
    }
    if (!file_exist(PWR_LED_GPIO)) HIDE_OPTION_ITEM(darkos, power_led);
    if (!file_exist(BAT_LED_RED)) HIDE_OPTION_ITEM(darkos, batt_threshold);
    if (!file_exist("/usr/local/bin/ledctl")) {
        HIDE_OPTION_ITEM(darkos, joy_led);
        HIDE_OPTION_ITEM(darkos, joy_led_mode);
        HIDE_OPTION_ITEM(darkos, joy_led_bri);
    }
    if (!file_exist(ZRAM_CONF) || !file_exist("/sys/block/zram0")) {
        HIDE_OPTION_ITEM(darkos, zram);
        HIDE_OPTION_ITEM(darkos, zram_size);
        HIDE_OPTION_ITEM(darkos, zram_algo);
    }
    if (!file_exist(BP_CONF)) {
        HIDE_OPTION_ITEM(darkos, bp);
        HIDE_OPTION_ITEM(darkos, bp_mode);
        HIDE_OPTION_ITEM(darkos, bp_clear);
    }
    if (!sd2_card_present()) HIDE_OPTION_ITEM(darkos, sd_mode);
    if (!file_exist("/usr/local/bin/loader-targets") || !file_exist("/usr/local/bin/loader-version")) {
        HIDE_OPTION_ITEM(darkos, loader_emmc);
        HIDE_OPTION_ITEM(darkos, loader_tf);
        HIDE_OPTION_ITEM(darkos, loader_action);
    }
}

static void restore_darkos_options(void) {
    lv_dropdown_set_selected(ui_dro_fan_mode_darkos, current_fan_mode());

    lv_dropdown_set_selected(ui_dro_cpu_max_darkos, config_freq_choice(cpu_freqs, cpu_freq_count, config.danger.cpu_max));
    lv_dropdown_set_selected(ui_dro_gpu_max_darkos, config_freq_choice(gpu_freqs, gpu_freq_count, config.danger.gpu_max));

    const long long dmc_max = read_freq_max("/sys/class/devfreq/*dmc*/max_freq");
    lv_dropdown_set_selected(ui_dro_dmc_max_darkos, freq_choice(dmc_freqs, dmc_freq_count, dmc_max));

    int cores = config.danger.online_cores;
    if (cores < 1 || cores > device.cpu.cores) cores = device.cpu.cores;
    lv_dropdown_set_selected(ui_dro_cpu_cores_darkos, cores - 1);

    lv_dropdown_set_selected(ui_dro_panel_contrast_darkos, read_int_file(PANEL_PARAM "contrast", 50));
    lv_dropdown_set_selected(ui_dro_panel_saturation_darkos, read_int_file(PANEL_PARAM "saturation", 50));
    lv_dropdown_set_selected(ui_dro_panel_hue_darkos, read_int_file(PANEL_PARAM "hue", 50));
    lv_dropdown_set_selected(ui_dro_panel_reset_darkos, 0);

    char joy_path[128];

    snprintf(joy_path, sizeof(joy_path), "%sadc_deadzone", joy_base());
    int deadzone = read_int_file(joy_path, 0);
    if (deadzone < 0) deadzone = 0;
    if (deadzone > 1800) deadzone = 1800;
    lv_dropdown_set_selected(ui_dro_joy_deadzone_darkos, (deadzone + 5) / 10);

    snprintf(joy_path, sizeof(joy_path), "%sswap_ab", joy_base());
    lv_dropdown_set_selected(ui_dro_swap_ab_darkos, read_int_file(joy_path, 0) ? 1 : 0);

    snprintf(joy_path, sizeof(joy_path), "%sswap_xy", joy_base());
    lv_dropdown_set_selected(ui_dro_swap_xy_darkos, read_int_file(joy_path, 0) ? 1 : 0);

    snprintf(joy_path, sizeof(joy_path), "%slinear_triggers", joy_base());
    lv_dropdown_set_selected(ui_dro_linear_triggers_darkos, read_int_file(joy_path, 1) ? 1 : 0);

    lv_dropdown_set_selected(ui_dro_power_led_darkos, current_power_led());

    int threshold = (read_int_file(BAT_LED_RED, 20) - 5) / 5;
    if (threshold < 0) threshold = 0;
    if (threshold > 19) threshold = 19;
    lv_dropdown_set_selected(ui_dro_batt_threshold_darkos, threshold);

    int mode_index = 0;
    int bri_index = 0;

    if (led_mcu_type) {
        char mode[16];
        cfg_value_str(LED_CFG, "MODE", mode, sizeof(mode), "3");
        for (int i = 0; i < led_mode_active_count; i++) {
            if (strcmp(mode, led_mcu_mode_values[i]) == 0) {
                mode_index = i;
                break;
            }
        }

        char bri[8];
        cfg_value_str(LED_CFG, "BRI", bri, sizeof(bri), "0");
        const int value = atoi(bri);
        if (value >= 0 && value < 3) bri_index = value;
    } else {
        char mode[32];
        cfg_value_str(LED_CFG, "WS_MODE", mode, sizeof(mode), "Joystick");
        for (int i = 0; i < led_mode_active_count; i++) {
            if (strcmp(mode, led_mode_options[i]) == 0) {
                mode_index = i;
                break;
            }
        }

        char bri[16];
        cfg_value_str(LED_CFG, "WS_BRI", bri, sizeof(bri), "HIGH");
        bri_index = 2;
        if (strcmp(bri, "LOW") == 0) bri_index = 0;
        else if (strcmp(bri, "MEDIUM") == 0) bri_index = 1;
    }

    lv_dropdown_set_selected(ui_dro_joy_led_darkos, cfg_value_int(LED_CFG, "ENABLED", 0) ? 1 : 0);
    lv_dropdown_set_selected(ui_dro_joy_led_mode_darkos, mode_index);
    lv_dropdown_set_selected(ui_dro_joy_led_bri_darkos, bri_index);

    lv_dropdown_set_selected(ui_dro_zram_darkos, cfg_value_int(ZRAM_CONF, "ENABLED", 0) ? 1 : 0);

    const long long zram_size = cfg_value_ll(ZRAM_CONF, "SIZE", 1073741824LL);
    int zram_size_index = 3;
    for (int i = 0; i < 5; i++) {
        if (zram_size_values[i] == zram_size) {
            zram_size_index = i;
            break;
        }
    }
    lv_dropdown_set_selected(ui_dro_zram_size_darkos, zram_size_index);

    char zram_algo[16];
    cfg_value_str(ZRAM_CONF, "ALGORITHM", zram_algo, sizeof(zram_algo), "lz4");
    int zram_algo_index = 2;
    for (int i = 0; i < 4; i++) {
        if (strcmp(zram_algo, zram_algo_values[i]) == 0) {
            zram_algo_index = i;
            break;
        }
    }
    lv_dropdown_set_selected(ui_dro_zram_algo_darkos, zram_algo_index);

    lv_dropdown_set_selected(ui_dro_bp_darkos, bp_service_enabled());

    char bp_mode[16];
    cfg_value_str(BP_CONF, "mode", bp_mode, sizeof(bp_mode), "voltage");
    lv_dropdown_set_selected(ui_dro_bp_mode_darkos, strcmp(bp_mode, "pmic") == 0 ? 1 : 0);
    lv_dropdown_set_selected(ui_dro_bp_clear_darkos, 0);

    int sd_mode = 0;
    {
        const char *const argv[] = {"/bin/sh", "-c", "grep -qs ' /roms2 ' /proc/mounts && echo sd2", NULL};
        char *result = get_execute_result_argv(argv, -1);
        if (result && *result) sd_mode = 1;
        free(result);
    }
    lv_dropdown_set_selected(ui_dro_sd_mode_darkos, sd_mode);

    lv_dropdown_set_selected(ui_dro_loader_action_darkos, 0);
    lv_dropdown_set_selected(ui_dro_joy_cal_darkos, 0);
}

static void init_dropdown_settings(void) {
#define DARKOS(NAME, UDATA) NAME##_original = (int) lv_dropdown_get_selected(ui_dro_##NAME##_darkos);
    DARKOS_ELEMENTS
#undef DARKOS
}

static int any_darkos_modified(void) {
#define DARKOS(NAME, UDATA)                                                                                            \
    if ((int) lv_dropdown_get_selected(ui_dro_##NAME##_darkos) != NAME##_original) return 1;
    DARKOS_ELEMENTS
#undef DARKOS
    return 0;
}

static void run_shell(const char *command) {
    const char *args[] = {"/bin/sh", "-c", command, NULL};
    run_exec(args, 3, 1, 0, NULL, NULL);
}

static void apply_fan(const int choice) {
    char command[64];
    switch (choice) {
        case 0: snprintf(command, sizeof(command), "/usr/local/bin/fanctl smart"); break;
        case 1: snprintf(command, sizeof(command), "/usr/local/bin/fanctl off"); break;
        case 2: snprintf(command, sizeof(command), "/usr/local/bin/fanctl set 100"); break;
        case 3: snprintf(command, sizeof(command), "/usr/local/bin/fanctl set 200"); break;
        default: snprintf(command, sizeof(command), "/usr/local/bin/fanctl set 255"); break;
    }
    run_shell(command);
}

static void apply_joy_led(void) {
    char command[128];
    const int mode_sel = (int) lv_dropdown_get_selected(ui_dro_joy_led_mode_darkos);
    const int bri_sel = (int) lv_dropdown_get_selected(ui_dro_joy_led_bri_darkos);

    if (led_mcu_type) {
        snprintf(command, sizeof(command), "/usr/local/bin/ledctl mode %s", led_mcu_mode_values[mode_sel]);
        run_shell(command);

        snprintf(command, sizeof(command), "/usr/local/bin/ledctl bri %d", bri_sel);
        run_shell(command);
    } else {
        snprintf(command, sizeof(command), "/usr/local/bin/ledctl mode %s", led_mode_options[mode_sel]);
        run_shell(command);

        static const char *bri_values[3] = {"LOW", "MEDIUM", "HIGH"};
        snprintf(command, sizeof(command), "/usr/local/bin/ledctl bri %s", bri_values[bri_sel]);
        run_shell(command);
    }

    run_shell(lv_dropdown_get_selected(ui_dro_joy_led_darkos) ? "/usr/local/bin/ledctl on"
                                                               : "/usr/local/bin/ledctl off");
}

static void save_darkos_options(void) {
    int danger_changed = 0;

    if (fan_mode_original != (int) lv_dropdown_get_selected(ui_dro_fan_mode_darkos)) {
        apply_fan((int) lv_dropdown_get_selected(ui_dro_fan_mode_darkos));
    }

    const int cpu_sel = (int) lv_dropdown_get_selected(ui_dro_cpu_max_darkos);
    if (cpu_max_original != cpu_sel && cpu_freq_count > 0) {
        char value[32] = "0";
        if (cpu_sel > 0) snprintf(value, sizeof(value), "%lld", cpu_freqs[cpu_sel - 1]);
        write_text_to_file_atomic(CONF_CONFIG_PATH "danger/cpu_max", CHAR, value);
        danger_changed = 1;
    }

    const int gpu_sel = (int) lv_dropdown_get_selected(ui_dro_gpu_max_darkos);
    if (gpu_max_original != gpu_sel && gpu_freq_count > 0) {
        char value[32] = "0";
        if (gpu_sel > 0) snprintf(value, sizeof(value), "%lld", gpu_freqs[gpu_sel - 1]);
        write_text_to_file_atomic(CONF_CONFIG_PATH "danger/gpu_max", CHAR, value);
        danger_changed = 1;
    }

    const int dmc_sel = (int) lv_dropdown_get_selected(ui_dro_dmc_max_darkos);
    if (dmc_max_original != dmc_sel && dmc_freq_count > 0) {
        set_devfreq_limit("/sys/class/devfreq/*dmc*/max_freq",
                          dmc_sel == 0 ? dmc_freqs[dmc_freq_count - 1] : dmc_freqs[dmc_sel - 1]);
    }

    const int cores_sel = (int) lv_dropdown_get_selected(ui_dro_cpu_cores_darkos);
    if (cpu_cores_original != cores_sel) {
        const int cores = cores_sel + 1;
        write_text_to_file_atomic(
            CONF_CONFIG_PATH "danger/online_cores", INT, cores >= device.cpu.cores ? 0 : cores
        );
        danger_changed = 1;
    }

    if (panel_contrast_original != (int) lv_dropdown_get_selected(ui_dro_panel_contrast_darkos)) {
        char command[96];
        snprintf(command, sizeof(command), "/usr/local/bin/panel_set.sh set_contrast %d",
                 (int) lv_dropdown_get_selected(ui_dro_panel_contrast_darkos));
        run_shell(command);
    }

    if (panel_saturation_original != (int) lv_dropdown_get_selected(ui_dro_panel_saturation_darkos)) {
        char command[96];
        snprintf(command, sizeof(command), "/usr/local/bin/panel_set.sh set_saturation %d",
                 (int) lv_dropdown_get_selected(ui_dro_panel_saturation_darkos));
        run_shell(command);
    }

    if (panel_hue_original != (int) lv_dropdown_get_selected(ui_dro_panel_hue_darkos)) {
        char command[96];
        snprintf(command, sizeof(command), "/usr/local/bin/panel_set.sh set_hue %d",
                 (int) lv_dropdown_get_selected(ui_dro_panel_hue_darkos));
        run_shell(command);
    }

    if ((int) lv_dropdown_get_selected(ui_dro_panel_reset_darkos) == 1) {
        run_shell("/usr/local/bin/panel_set.sh reset");
        lv_dropdown_set_selected(ui_dro_panel_reset_darkos, 0);
        panel_reset_original = 0;
    }

    if (joy_deadzone_original != (int) lv_dropdown_get_selected(ui_dro_joy_deadzone_darkos)) {
        char path[128];
        snprintf(path, sizeof(path), "%sadc_deadzone", joy_base());
        write_text_to_file(path, "w", INT, (int) lv_dropdown_get_selected(ui_dro_joy_deadzone_darkos) * 10);
    }

    if (swap_ab_original != (int) lv_dropdown_get_selected(ui_dro_swap_ab_darkos)) {
        char path[128];
        snprintf(path, sizeof(path), "%sswap_ab", joy_base());
        write_text_to_file(path, "w", INT, (int) lv_dropdown_get_selected(ui_dro_swap_ab_darkos));
    }

    if (swap_xy_original != (int) lv_dropdown_get_selected(ui_dro_swap_xy_darkos)) {
        char path[128];
        snprintf(path, sizeof(path), "%sswap_xy", joy_base());
        write_text_to_file(path, "w", INT, (int) lv_dropdown_get_selected(ui_dro_swap_xy_darkos));
    }

    if (linear_triggers_original != (int) lv_dropdown_get_selected(ui_dro_linear_triggers_darkos)) {
        char path[128];
        snprintf(path, sizeof(path), "%slinear_triggers", joy_base());
        write_text_to_file(path, "w", INT, (int) lv_dropdown_get_selected(ui_dro_linear_triggers_darkos));
    }

    if (power_led_original != (int) lv_dropdown_get_selected(ui_dro_power_led_darkos)) {
        const int sel = (int) lv_dropdown_get_selected(ui_dro_power_led_darkos);
        char command[160];
        snprintf(command, sizeof(command), "printf 'red %d\\ngreen %d\\n' > %s", sel == 0, sel == 1, PWR_LED_GPIO);
        run_shell(command);
    }

    if (batt_threshold_original != (int) lv_dropdown_get_selected(ui_dro_batt_threshold_darkos)) {
        const int value = 5 + (int) lv_dropdown_get_selected(ui_dro_batt_threshold_darkos) * 5;
        if (file_exist(BAT_LED_RED)) write_text_to_file(BAT_LED_RED, "w", INT, value);
        if (file_exist(BAT_LED_GREEN)) write_text_to_file(BAT_LED_GREEN, "w", INT, value);
    }

    if (joy_led_original != (int) lv_dropdown_get_selected(ui_dro_joy_led_darkos)
        || joy_led_mode_original != (int) lv_dropdown_get_selected(ui_dro_joy_led_mode_darkos)
        || joy_led_bri_original != (int) lv_dropdown_get_selected(ui_dro_joy_led_bri_darkos)) {
        apply_joy_led();
    }

    if (zram_original != (int) lv_dropdown_get_selected(ui_dro_zram_darkos)
        || zram_size_original != (int) lv_dropdown_get_selected(ui_dro_zram_size_darkos)
        || zram_algo_original != (int) lv_dropdown_get_selected(ui_dro_zram_algo_darkos)) {
        char command[256];
        snprintf(command, sizeof(command),
                 "printf 'ENABLED=%d\\nALGORITHM=%s\\nSIZE=%lld\\n' > " ZRAM_CONF
                 " && systemctl restart zram-swap.service",
                 (int) lv_dropdown_get_selected(ui_dro_zram_darkos),
                 zram_algo_values[lv_dropdown_get_selected(ui_dro_zram_algo_darkos)],
                 zram_size_values[lv_dropdown_get_selected(ui_dro_zram_size_darkos)]);
        run_shell(command);
    }

    if (bp_original != (int) lv_dropdown_get_selected(ui_dro_bp_darkos)) {
        run_shell(lv_dropdown_get_selected(ui_dro_bp_darkos) ? "systemctl enable --now batteryplus.service"
                                                             : "systemctl disable --now batteryplus.service");
    }

    if (bp_mode_original != (int) lv_dropdown_get_selected(ui_dro_bp_mode_darkos)) {
        char command[256];
        snprintf(command, sizeof(command), "sed -i 's/^mode=.*/mode=%s/' " BP_CONF,
                 lv_dropdown_get_selected(ui_dro_bp_mode_darkos) ? "pmic" : "voltage");
        run_shell(command);

        if (lv_dropdown_get_selected(ui_dro_bp_darkos)) run_shell("systemctl restart batteryplus.service");
    }

    if (lv_dropdown_get_selected(ui_dro_bp_clear_darkos) != 0) {
        run_shell("rm -f " BP_DATA "/*");
        if (lv_dropdown_get_selected(ui_dro_bp_darkos)) run_shell("systemctl restart batteryplus.service");
        lv_dropdown_set_selected(ui_dro_bp_clear_darkos, 0);
        bp_clear_original = 0;
    }

    if (sd_mode_original != (int) lv_dropdown_get_selected(ui_dro_sd_mode_darkos)) {
        char command[256];
        snprintf(command, sizeof(command),
                 "systemd-run --unit=muos-sdswitch --collect /bin/bash -c 'sleep 2; "
                 "/opt/muos/frontend/sd-switch.sh %s && systemctl restart muos-frontend'",
                 lv_dropdown_get_selected(ui_dro_sd_mode_darkos) ? "sd2" : "sd1");
        run_shell(command);
    }

    const int loader_action = (int) lv_dropdown_get_selected(ui_dro_loader_action_darkos);
    if (loader_action == 1) {
        run_shell("/usr/local/bin/loader-write 920 emmc backup");
    } else if (loader_action == 2) {
        run_shell("/usr/local/bin/loader-write 920 tf");
    } else if (loader_action == 3 && loader_restore_ready) {
        run_shell("/usr/local/bin/loader-restore");
    }
    if (loader_action != 0) {
        lv_dropdown_set_selected(ui_dro_loader_action_darkos, 0);
        loader_action_original = 0;
    }

    if (lv_dropdown_get_selected(ui_dro_joy_cal_darkos) != 0) {
        run_shell("systemd-run --unit=muos-ogage --collect /opt/muos/frontend/joystick-cal.sh");
        lv_dropdown_set_selected(ui_dro_joy_cal_darkos, 0);
        joy_cal_original = 0;
    }

    if (danger_changed) run_tweak_script(lang.generic.saving);
}

static void handle_option_prev(void) {
    if (dialogue_active(&save_dlg)) {
        if (swap_axis) {
            dialogue_navigate(&save_dlg, &theme, -1);
            play_sound(snd_navigate);
        }
        return;
    }

    if (msgbox_active) return;

    move_option(lv_group_get_focused(ui_group_value), -1);
}

static void handle_option_next(void) {
    if (dialogue_active(&save_dlg)) {
        if (swap_axis) {
            dialogue_navigate(&save_dlg, &theme, +1);
            play_sound(snd_navigate);
        }
        return;
    }

    if (msgbox_active) return;

    move_option(lv_group_get_focused(ui_group_value), +1);
}

static void handle_dpad_up(void) {
    if (dialogue_active(&save_dlg)) {
        if (!swap_axis) {
            dialogue_navigate(&save_dlg, &theme, -1);
            play_sound(snd_navigate);
        }
        return;
    }

    handle_list_nav_up();
}

static void handle_dpad_down(void) {
    if (dialogue_active(&save_dlg)) {
        if (!swap_axis) {
            dialogue_navigate(&save_dlg, &theme, +1);
            play_sound(snd_navigate);
        }
        return;
    }

    handle_list_nav_down();
}

static void handle_dpad_up_hold(void) {
    if (dialogue_active(&save_dlg)) {
        dialogue_handle_dpad_hold(&save_dlg, &theme, -1, !swap_axis);
        return;
    }

    handle_list_nav_up_hold();
}

static void handle_dpad_down_hold(void) {
    if (dialogue_active(&save_dlg)) {
        dialogue_handle_dpad_hold(&save_dlg, &theme, +1, !swap_axis);
        return;
    }

    handle_list_nav_down_hold();
}

static void show_help(void) {
    const struct help_msg help_messages[] = {
#define DARKOS(NAME, UDATA) {UDATA, lang.muxdarkos.help.NAME},
        DARKOS_ELEMENTS
#undef DARKOS
    };

    gen_help(current_item_index, help_messages, A_SIZE(help_messages), ui_group, items);
}

static void handle_a(void) {
    if (dialogue_active(&save_dlg)) {
        const mux_unsaved_opt opt = (mux_unsaved_opt) save_dlg.selected;

        dialogue_mark_silent(&save_dlg);
        dialogue_dismiss(&save_dlg);

        if (opt == mux_unsaved_save) save_darkos_options();

        play_sound(opt == mux_unsaved_save ? snd_confirm : snd_back);
        write_text_to_file(MUOS_PDI_LOAD, "w", CHAR, "darkos");

        mux_input_stop();
        return;
    }

    if (msgbox_active || hold_call) return;

    handle_option_next();
}

static void handle_b(void) {
    if (hold_call) return;

    if (dialogue_active(&save_dlg)) {
        dialogue_mark_cancelled(&save_dlg);
        dialogue_dismiss(&save_dlg);
        return;
    }

    if (msgbox_active) {
        handle_msgbox_dismiss();
        return;
    }

    if (any_darkos_modified()) {
        dialogue_open(&save_dlg, &theme);
        return;
    }

    play_sound(snd_back);
    write_text_to_file(MUOS_PDI_LOAD, "w", CHAR, "darkos");

    mux_input_stop();
}

static void handle_help(void) {
    if (msgbox_active || progress_onscreen != -1 || !ui_count_static || hold_call || dialogue_active(&save_dlg)) return;

    play_sound(snd_info_open);
    show_help();
}

static void handle_x(void) {
    orientation_handle_skip();
}

static void init_elements(void) {
    header_and_footer_setup();

    setup_nav((struct nav_bar[]) {{ui_lbl_nav_lr_glyph, "", 0},
                                  {ui_lbl_nav_lr, lang.generic.change, 0},
                                  {ui_lbl_nav_a_glyph, "", 0},
                                  {ui_lbl_nav_a, lang.generic.change, 0},
                                  {ui_lbl_nav_b_glyph, "", 0},
                                  {ui_lbl_nav_b, lang.generic.back, 0},
                                  {NULL, NULL, 0}});

#define DARKOS(NAME, UDATA) lv_obj_set_user_data(ui_lbl_##NAME##_darkos, UDATA);
    DARKOS_ELEMENTS
#undef DARKOS

    overlay_display();
}

int muxdarkos_main(void) {
    init_module(__func__);
    init_theme(1, 0);

    init_ui_common_screen(&theme, &device, &lang, lang.muxdarkos.title);
    init_muxdarkos(ui_pnl_content);

    lv_obj_set_user_data(ui_screen, mux_module);
    lv_label_set_text(ui_lbl_datetime, get_datetime());

    load_wallpaper(ui_screen, NULL, ui_img_wall, wall_general);

    init_fonts();
    init_navigation_group();
    init_elements();

    restore_darkos_options();
    init_dropdown_settings();

    dialogue_init_unsaved(
        &save_dlg, &theme, ui_screen, lang.generic.unsaved, NULL, lang.generic.save, lang.generic.discard,
        lang.generic.select, lang.generic.cancel
    );

    init_timer(ui_gen_refresh_task, NULL);
    gen_step_movement(0, +1, 2, 0, 0);

    mux_input_options input_opts = {
        .swap_axis = theme.misc.navigation_type == 1,
        .press_handler =
            {
                [mux_input_a] = handle_a,
                [mux_input_b] = handle_b,
                [mux_input_x] = handle_x,
                [mux_input_dpad_left] = handle_option_prev,
                [mux_input_dpad_right] = handle_option_next,
                [mux_input_dpad_up] = handle_dpad_up,
                [mux_input_dpad_down] = handle_dpad_down,
                [mux_input_l1] = handle_list_nav_page_up,
                [mux_input_r1] = handle_list_nav_page_down,
            },
        .release_handler =
            {
                [mux_input_menu] = handle_help,
            },
        .hold_handler = {
            [mux_input_dpad_left] = handle_option_prev,
            [mux_input_dpad_right] = handle_option_next,
            [mux_input_dpad_up] = handle_dpad_up_hold,
            [mux_input_dpad_down] = handle_dpad_down_hold,
            [mux_input_l1] = handle_list_nav_page_up,
            [mux_input_r1] = handle_list_nav_page_down,
        }
    };

    list_nav_set_callbacks(list_nav_cb_prev_nowrap, list_nav_cb_next_nowrap);
    init_input(&input_opts, 1);
    orientation_introduce(mux_module, lang.muxdarkos.title, lang.muxdarkos.overview);

    mux_input_task(&input_opts);

    return 0;
}