#include "unity.h"
#include "kvm_board_logic.h"
#include <limits.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static kvm_board_logic_config_t make_valid_config(void)
{
    kvm_board_logic_config_t cfg;
    kvm_board_logic_config_default(&cfg);
    cfg.pins.a0 = 20;
    cfg.pins.a1 = 21;
    cfg.pins.e_power = 22;
    cfg.pins.e_reset = 23;
    cfg.pins.kvm_btn[0] = 46;
    cfg.pins.kvm_btn[1] = 19;
    cfg.pins.kvm_btn[2] = 15;
    cfg.pins.kvm_btn[3] = 14;
    cfg.pins.led_ch[0] = 32;
    cfg.pins.led_ch[1] = 33;
    cfg.pins.led_ch[2] = 47;
    cfg.pins.led_ch[3] = 48;
    cfg.reserved_gpio_mask = (1ULL << 18); /* USB VBUS sense */
    return cfg;
}

static kvm_board_logic_config_t make_pc_led_config(void)
{
    kvm_board_logic_config_t cfg = make_valid_config();
    cfg.pins.pc_pwr_led = 6;
    cfg.pins.pc_hdd_led = 54;
    return cfg;
}

static void test_default_config_is_fail_closed(void)
{
    kvm_board_logic_config_t cfg;
    kvm_board_logic_config_default(NULL); /* safe no-op */
    kvm_board_logic_config_default(&cfg);

    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.a0);
    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.a1);
    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.e_power);
    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.e_reset);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(-1, cfg.pins.kvm_btn[i]);
        TEST_ASSERT_EQUAL_INT(-1, cfg.pins.led_ch[i]);
    }
    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.pc_pwr_led);
    TEST_ASSERT_EQUAL_INT(-1, cfg.pins.pc_hdd_led);
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_POWER_MS, cfg.max_power_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_RESET_MS, cfg.max_reset_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_FORCE_MS, cfg.max_force_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_DEFAULT_HARD_MAX_KVM_MS, cfg.max_kvm_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_DEFAULT_PC_LED_SETTLE_US, cfg.pc_led_settle_us);
    TEST_ASSERT_TRUE(cfg.led_active_low);
    TEST_ASSERT_FALSE(cfg.led_input_pullup);
    TEST_ASSERT_TRUE(cfg.pc_led_active_high);
    TEST_ASSERT_FALSE(cfg.allow_jtag_inputs);
    TEST_ASSERT_EQUAL_UINT64(0u, cfg.reserved_gpio_mask);

    kvm_board_logic_t b;
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(NULL, &cfg));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, NULL));
    TEST_ASSERT_FALSE(kvm_board_logic_has_pc_led(NULL));
}

static void test_pin_validation_rejects_bad_pins_duplicates_and_reserved(void)
{
    kvm_board_logic_t b;
    kvm_board_logic_config_t valid = make_valid_config();
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &valid));
    TEST_ASSERT_TRUE(b.initialized);
    TEST_ASSERT_EQUAL_UINT8(1u, b.current_channel);
    TEST_ASSERT_FALSE(b.has_active_line);
    TEST_ASSERT_FALSE(kvm_board_logic_has_pc_led(&b));

    /* Provisional 14-GPIO layout from docs/HANDOFF.md §3.2 initializes cleanly. */
    {
        kvm_board_logic_config_t p14 = make_pc_led_config();
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &p14));
        TEST_ASSERT_TRUE(kvm_board_logic_has_pc_led(&b));
    }

    /* Any required pin slot left -1 or > 54 must fail. */
    for (int slot = 0; slot < 12; slot++) {
        const int bad_vals[] = { -1, -5, KVM_BOARD_GPIO_MAX + 1 };
        for (size_t k = 0; k < sizeof(bad_vals) / sizeof(bad_vals[0]); k++) {
            kvm_board_logic_config_t cfg = make_valid_config();
            int *fields[12] = {
                &cfg.pins.a0, &cfg.pins.a1, &cfg.pins.e_power, &cfg.pins.e_reset,
                &cfg.pins.kvm_btn[0], &cfg.pins.kvm_btn[1],
                &cfg.pins.kvm_btn[2], &cfg.pins.kvm_btn[3],
                &cfg.pins.led_ch[0], &cfg.pins.led_ch[1],
                &cfg.pins.led_ch[2], &cfg.pins.led_ch[3],
            };
            *fields[slot] = bad_vals[k];
            TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
        }
    }

    /* Duplicate between output/output, output/input, and input/input must fail. */
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.kvm_btn[0] = cfg.pins.a0;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.kvm_btn[3] = cfg.pins.kvm_btn[1];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.led_ch[3] = cfg.pins.e_power;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.led_ch[0] = cfg.pins.led_ch[1];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }

    /* Hardware-reserved ESP32-P4-ETH pins (all 37 pins) must fail everywhere even when reserved_gpio_mask=0. */
    static const int k_reserved[] = {
        0, 1,
        7, 8,
        9, 10, 11, 12, 13,
        16, 17,
        24, 25, 26, 27,
        28, 29, 30, 31,
        34, 35, 36, 37, 38,
        39, 40, 41, 42, 43, 44,
        45,
        49, 50, 51, 52,
        53
    };
    uint64_t expected_fixed_mask = 0u;
    for (size_t i = 0; i < sizeof(k_reserved) / sizeof(k_reserved[0]); i++) {
        expected_fixed_mask |= (1ULL << (uint32_t)k_reserved[i]);

        kvm_board_logic_config_t cfg_out = make_valid_config();
        cfg_out.reserved_gpio_mask = 0u;
        cfg_out.pins.e_power = k_reserved[i];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg_out));

        kvm_board_logic_config_t cfg_btn = make_valid_config();
        cfg_btn.reserved_gpio_mask = 0u;
        cfg_btn.pins.kvm_btn[2] = k_reserved[i];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg_btn));

        kvm_board_logic_config_t cfg_in = make_valid_config();
        cfg_in.reserved_gpio_mask = 0u;
        cfg_in.pins.led_ch[0] = k_reserved[i];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg_in));
    }
    TEST_ASSERT_EQUAL_UINT64(expected_fixed_mask, kvm_board_logic_fixed_reserved_mask());

    /* Verify exact bitmask equality across all 55 GPIOs (0..54). */
    const uint64_t actual_fixed = kvm_board_logic_fixed_reserved_mask();
    const uint64_t actual_out_forbidden = kvm_board_logic_output_forbidden_mask();
    const uint64_t expected_out_forbidden =
        (1ULL << 2) | (1ULL << 3) | (1ULL << 4) | (1ULL << 5) | (1ULL << 32) | (1ULL << 33);
    TEST_ASSERT_EQUAL_UINT64(expected_out_forbidden, actual_out_forbidden);
    for (int g = 0; g <= KVM_BOARD_GPIO_MAX; g++) {
        uint64_t bit = 1ULL << (uint32_t)g;
        TEST_ASSERT_EQUAL((expected_fixed_mask & bit) != 0u, (actual_fixed & bit) != 0u);
        TEST_ASSERT_EQUAL((expected_out_forbidden & bit) != 0u, (actual_out_forbidden & bit) != 0u);
    }

    /* Upper valid GPIO bound (54) works on outputs too. */
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.e_power = 54;
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));
    }

    /* Custom reserved_gpio_mask (GPIO18 USB VBUS / GPIO6) must fail on both output and LED input. */
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.reserved_gpio_mask |= (1ULL << 6);
        cfg.pins.e_reset = 6;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.led_ch[2] = 18;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }

    /* Caution pins 2..5 (JTAG) & 32..33 (at-reset active) forbidden on ALL outputs (ATX & KVM_BTN1..4). */
    static const int k_caution[] = { 2, 3, 4, 5, 32, 33 };
    for (size_t i = 0; i < sizeof(k_caution) / sizeof(k_caution[0]); i++) {
        for (int btn = 0; btn < 4; btn++) {
            kvm_board_logic_config_t cfg_out = make_valid_config();
            cfg_out.allow_jtag_inputs = true; /* JTAG outputs STILL forbidden! */
            cfg_out.pins.led_ch[0] = 6;
            cfg_out.pins.led_ch[1] = 54;
            cfg_out.pins.kvm_btn[btn] = k_caution[i];
            TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg_out));
        }
    }
    for (int jtag = 2; jtag <= 5; jtag++) {
        kvm_board_logic_config_t cfg_in = make_valid_config();
        cfg_in.pins.led_ch[1] = jtag;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg_in));
        cfg_in.allow_jtag_inputs = true;
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg_in));
    }
}

static void test_optional_pc_led_config_and_prepare_read(void)
{
    kvm_board_logic_t b;

    /* Partial configuration (only one PC LED pin assigned) must fail closed. */
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.pc_pwr_led = 6;
        cfg.pins.pc_hdd_led = -1;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.pc_pwr_led = -1;
        cfg.pins.pc_hdd_led = 54;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        cfg.pins.pc_pwr_led = 6;
        cfg.pins.pc_hdd_led = -5;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }

    /* Invalid / duplicate / reserved PC LED pins fail. */
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pins.pc_hdd_led = cfg.pins.pc_pwr_led;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pins.pc_pwr_led = cfg.pins.led_ch[2];
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pins.pc_pwr_led = 18; /* reserved_gpio_mask */
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pins.pc_hdd_led = 55; /* > GPIO_MAX */
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pc_led_settle_us = 0u; /* zero settle wait rejected when PC LED configured */
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }
    {
        kvm_board_logic_config_t cfg = make_pc_led_config();
        cfg.pc_led_settle_us = KVM_BOARD_MAX_PC_LED_SETTLE_US + 500u;
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));
        TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_MAX_PC_LED_SETTLE_US, b.config.pc_led_settle_us);
    }

    /* prepare_read_pc_led fails (-1) when PC LED is unconfigured or args invalid. */
    {
        kvm_board_logic_config_t cfg = make_valid_config();
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));
        bool ta0, ta1, ra0, ra1;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 1u, &ta0, &ta1, &ra0, &ra1));
    }

    /* Happy path + BUSY + ERR_ADDR + decode_pc_led. */
    kvm_board_logic_config_t pc_cfg = make_pc_led_config();
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &pc_cfg));

    bool ta0 = false, ta1 = false, ra0 = false, ra1 = false;
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(NULL, 1u, &ta0, &ta1, &ra0, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 0u, &ta0, &ta1, &ra0, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 5u, &ta0, &ta1, &ra0, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 2u, NULL, &ta1, &ra0, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 2u, &ta0, NULL, &ra0, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 2u, &ta0, &ta1, NULL, &ra1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_prepare_read_pc_led(&b, 2u, &ta0, &ta1, &ra0, NULL));

    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_set_addr(&b, 3u, &ra0, &ra1)); /* ch3: A0=0, A1=1 */
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_prepare_read_pc_led(&b, 2u, &ta0, &ta1, &ra0, &ra1)); /* ch2: A0=1, A1=0 */
    TEST_ASSERT_TRUE(ta0);
    TEST_ASSERT_FALSE(ta1);
    TEST_ASSERT_FALSE(ra0);
    TEST_ASSERT_TRUE(ra1);
    TEST_ASSERT_EQUAL_UINT8(3u, b.current_channel);

    /* Any active line -> KVM_BOARD_ERR_BUSY. */
    uint64_t base_us = 0u, alarm_us = 0u;
    int gpio = -1;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_KVM_2, 100u, 100u,
                                                          &base_us, &alarm_us, &gpio));
    TEST_ASSERT_EQUAL_INT(KVM_BOARD_ERR_BUSY,
                          kvm_board_logic_prepare_read_pc_led(&b, 4u, &ta0, &ta1, &ra0, &ra1));
    bool released = false;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_KVM_2, &released, &gpio));

    /* Unknown current_channel -> KVM_BOARD_ERR_ADDR. */
    b.current_channel = KVM_BOARD_CH_UNKNOWN;
    TEST_ASSERT_EQUAL_INT(KVM_BOARD_ERR_ADDR,
                          kvm_board_logic_prepare_read_pc_led(&b, 1u, &ta0, &ta1, &ra0, &ra1));

    bool out_pwr = false, out_hdd = false;
    kvm_board_logic_decode_pc_led(true, false, true, &out_pwr, &out_hdd);
    TEST_ASSERT_TRUE(out_pwr);
    TEST_ASSERT_FALSE(out_hdd);
    kvm_board_logic_decode_pc_led(true, false, false, &out_pwr, &out_hdd);
    TEST_ASSERT_FALSE(out_pwr);
    TEST_ASSERT_TRUE(out_hdd);
    kvm_board_logic_decode_pc_led(false, true, true, NULL, NULL); /* safe no-op */
}

static void test_caps_validation_and_hard_clamping(void)
{
    kvm_board_logic_t b;
    for (int zero_idx = 0; zero_idx < 4; zero_idx++) {
        kvm_board_logic_config_t cfg = make_valid_config();
        if (zero_idx == 0) cfg.max_power_ms = 0u;
        if (zero_idx == 1) cfg.max_reset_ms = 0u;
        if (zero_idx == 2) cfg.max_force_ms = 0u;
        if (zero_idx == 3) cfg.max_kvm_ms = 0u;
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_init(&b, &cfg));
    }

    kvm_board_logic_config_t over = make_valid_config();
    over.max_power_ms = KVM_ATX_HARD_MAX_POWER_MS + 1u;
    over.max_reset_ms = KVM_ATX_HARD_MAX_RESET_MS + 1u;
    over.max_force_ms = KVM_ATX_HARD_MAX_FORCE_MS + 1u;
    over.max_kvm_ms = KVM_BOARD_HARD_MAX_KVM_CAP_MS + 1u;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &over));
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_POWER_MS, b.config.max_power_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_RESET_MS, b.config.max_reset_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_FORCE_MS, b.config.max_force_ms);
    TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_HARD_MAX_KVM_CAP_MS, b.config.max_kvm_ms);

    /* Exact boundary tests (hard_max - 1, hard_max, hard_max + 1) in init(). */
    {
        kvm_board_logic_config_t minus1 = make_valid_config();
        minus1.max_power_ms = KVM_ATX_HARD_MAX_POWER_MS - 1u;
        minus1.max_reset_ms = KVM_ATX_HARD_MAX_RESET_MS - 1u;
        minus1.max_force_ms = KVM_ATX_HARD_MAX_FORCE_MS - 1u;
        minus1.max_kvm_ms = KVM_BOARD_HARD_MAX_KVM_CAP_MS - 1u;
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &minus1));
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_POWER_MS - 1u, b.config.max_power_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_RESET_MS - 1u, b.config.max_reset_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_FORCE_MS - 1u, b.config.max_force_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_HARD_MAX_KVM_CAP_MS - 1u, b.config.max_kvm_ms);

        kvm_board_logic_config_t exact = make_valid_config();
        exact.max_power_ms = KVM_ATX_HARD_MAX_POWER_MS;
        exact.max_reset_ms = KVM_ATX_HARD_MAX_RESET_MS;
        exact.max_force_ms = KVM_ATX_HARD_MAX_FORCE_MS;
        exact.max_kvm_ms = KVM_BOARD_HARD_MAX_KVM_CAP_MS;
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &exact));
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_POWER_MS, b.config.max_power_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_RESET_MS, b.config.max_reset_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_ATX_HARD_MAX_FORCE_MS, b.config.max_force_ms);
        TEST_ASSERT_EQUAL_UINT32(KVM_BOARD_HARD_MAX_KVM_CAP_MS, b.config.max_kvm_ms);
    }

    const struct {
        kvm_board_line_t line;
        uint32_t expected_cap;
        int expected_gpio;
    } cases[] = {
        { KVM_BOARD_LINE_POWER,       KVM_ATX_HARD_MAX_POWER_MS,     over.pins.e_power },
        { KVM_BOARD_LINE_RESET,       KVM_ATX_HARD_MAX_RESET_MS,     over.pins.e_reset },
        { KVM_BOARD_LINE_POWER_FORCE, KVM_ATX_HARD_MAX_FORCE_MS,     over.pins.e_power },
        { KVM_BOARD_LINE_KVM_1,       KVM_BOARD_HARD_MAX_KVM_CAP_MS, over.pins.kvm_btn[0] },
        { KVM_BOARD_LINE_KVM_2,       KVM_BOARD_HARD_MAX_KVM_CAP_MS, over.pins.kvm_btn[1] },
        { KVM_BOARD_LINE_KVM_3,       KVM_BOARD_HARD_MAX_KVM_CAP_MS, over.pins.kvm_btn[2] },
        { KVM_BOARD_LINE_KVM_4,       KVM_BOARD_HARD_MAX_KVM_CAP_MS, over.pins.kvm_btn[3] },
    };

    uint64_t t = 1000u;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t base_us = 0u, alarm_us = 0u;
        int gpio = -1;
        bool released = false;
        int rel_gpio = -1;

        /* requested_max_ms == 0 clamps to cap */
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, cases[i].line, 0u, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_INT(cases[i].expected_gpio, gpio);
        TEST_ASSERT_EQUAL_UINT64((uint64_t)cases[i].expected_cap * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, cases[i].line, &released, &rel_gpio));
        TEST_ASSERT_TRUE(released);
        TEST_ASSERT_EQUAL_INT(cases[i].expected_gpio, rel_gpio);
        t = alarm_us + 10u;

        /* requested_max_ms == cap - 1 preserves cap - 1 */
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, cases[i].line,
                                                              cases[i].expected_cap - 1u, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_UINT64((uint64_t)(cases[i].expected_cap - 1u) * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, cases[i].line, &released, &rel_gpio));
        t = alarm_us + 10u;

        /* requested_max_ms == cap preserves cap */
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, cases[i].line,
                                                              cases[i].expected_cap, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_UINT64((uint64_t)cases[i].expected_cap * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, cases[i].line, &released, &rel_gpio));
        t = alarm_us + 10u;

        /* requested_max_ms == cap + 1 clamps to cap */
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, cases[i].line,
                                                              cases[i].expected_cap + 1u, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_UINT64((uint64_t)cases[i].expected_cap * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, cases[i].line, &released, &rel_gpio));
        t = alarm_us + 10u;
    }

    /* Custom smaller board caps also clamp at cap - 1 / cap / cap + 1. */
    kvm_board_logic_config_t custom = make_valid_config();
    custom.max_power_ms = 300u;
    custom.max_reset_ms = 120u;
    custom.max_force_ms = 2500u;
    custom.max_kvm_ms = 600u;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &custom));
    const struct {
        kvm_board_line_t line;
        uint32_t cap;
    } custom_cases[] = {
        { KVM_BOARD_LINE_POWER,       300u },
        { KVM_BOARD_LINE_RESET,       120u },
        { KVM_BOARD_LINE_POWER_FORCE, 2500u },
        { KVM_BOARD_LINE_KVM_1,       600u },
        { KVM_BOARD_LINE_KVM_2,       600u },
        { KVM_BOARD_LINE_KVM_3,       600u },
        { KVM_BOARD_LINE_KVM_4,       600u },
    };
    t = 1000u;
    for (size_t i = 0; i < sizeof(custom_cases) / sizeof(custom_cases[0]); i++) {
        uint64_t base_us = 0u, alarm_us = 0u;
        int gpio = -1;
        bool released = false;
        int rel_gpio = -1;

        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, custom_cases[i].line,
                                                              custom_cases[i].cap - 1u, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_UINT64((uint64_t)(custom_cases[i].cap - 1u) * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, custom_cases[i].line, &released, &rel_gpio));
        t = alarm_us + 10u;

        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, custom_cases[i].line,
                                                              custom_cases[i].cap + 1u, t,
                                                              &base_us, &alarm_us, &gpio));
        TEST_ASSERT_EQUAL_UINT64((uint64_t)custom_cases[i].cap * 1000ULL, alarm_us - base_us);
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, custom_cases[i].line, &released, &rel_gpio));
        t = alarm_us + 10u;
    }

    /* Shorter request honors requested_max_ms cleanly. */
    uint64_t base_us = 0u, alarm_us = 0u;
    int gpio = -1;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER, 50u, t,
                                                          &base_us, &alarm_us, &gpio));
    TEST_ASSERT_EQUAL_UINT64(50000ULL, alarm_us - base_us);
}

static void test_mutual_exclusion_addr_guard_and_shared_power_pin(void)
{
    bool a0 = true, a1 = true;
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_channel_to_addr(0u, &a0, &a1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_channel_to_addr(5u, &a0, &a1));
    for (uint8_t ch = 1u; ch <= 4u; ch++) {
        TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_channel_to_addr(ch, &a0, &a1));
        TEST_ASSERT_EQUAL((ch - 1u) & 1u, a0 ? 1u : 0u);
        TEST_ASSERT_EQUAL(((ch - 1u) >> 1) & 1u, a1 ? 1u : 0u);
    }

    kvm_board_logic_t b;
    memset(&b, 0, sizeof(b));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_set_addr(&b, 1u, &a0, &a1));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER, 100u, 10u, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_release_all(&b, NULL));

    kvm_board_logic_config_t cfg = make_valid_config();
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_set_addr(&b, 3u, &a0, &a1));
    TEST_ASSERT_FALSE(a0);
    TEST_ASSERT_TRUE(a1);
    TEST_ASSERT_EQUAL_UINT8(3u, b.current_channel);

    uint64_t base_us = 0u, alarm_us = 0u;
    int gpio = -1;
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_COUNT, 10u, 100u,
                                                           &base_us, &alarm_us, &gpio));
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_COUNT, NULL, NULL));

    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER_FORCE, 1000u, 100u,
                                                          &base_us, &alarm_us, &gpio));
    TEST_ASSERT_TRUE(b.has_active_line);

    /* Mutual exclusion: EVERY other line (ATX + KVM_1..4) fails while active, set_addr fails and retains ch=3. */
    for (int l = 0; l < (int)KVM_BOARD_LINE_COUNT; l++) {
        TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_assert(&b, (kvm_board_line_t)l, 100u, 200u,
                                                               &base_us, &alarm_us, &gpio));
    }
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_set_addr(&b, 2u, &a0, &a1));
    TEST_ASSERT_EQUAL_UINT8(3u, b.current_channel);

    /* Releasing wrong line (including POWER while POWER_FORCE owns e_power) must NOT release! */
    bool released = true;
    int rel_gpio = 0;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER, &released, &rel_gpio));
    TEST_ASSERT_FALSE(released);
    TEST_ASSERT_EQUAL_INT(-1, rel_gpio);
    TEST_ASSERT_TRUE(b.has_active_line);

    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_RESET, &released, &rel_gpio));
    TEST_ASSERT_FALSE(released);
    TEST_ASSERT_TRUE(b.has_active_line);

    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_KVM_1, &released, &rel_gpio));
    TEST_ASSERT_FALSE(released);
    TEST_ASSERT_TRUE(b.has_active_line);

    /* Correct release frees line and allows subsequent set_addr. */
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER_FORCE, &released, &rel_gpio));
    TEST_ASSERT_TRUE(released);
    TEST_ASSERT_EQUAL_INT(cfg.pins.e_power, rel_gpio);
    TEST_ASSERT_FALSE(b.has_active_line);

    /* Idempotent second release_line returns released=false. */
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER_FORCE, &released, &rel_gpio));
    TEST_ASSERT_FALSE(released);
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_set_addr(&b, 4u, &a0, &a1));
    TEST_ASSERT_TRUE(a0);
    TEST_ASSERT_TRUE(a1);
}

static void test_monotonic_alarm_tokens_and_isr_races(void)
{
    kvm_board_logic_t b;
    kvm_board_logic_config_t cfg = make_valid_config();
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));

    /* Arm long POWER_FORCE (5000 ms), then release early at t=11 ms. */
    uint64_t base1 = 0u, alarm1 = 0u;
    int gpio1 = -1;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER_FORCE, 5000u, 1000u,
                                                          &base1, &alarm1, &gpio1));
    TEST_ASSERT_EQUAL_UINT64(1000u, base1);
    TEST_ASSERT_EQUAL_UINT64(5001000u, alarm1);

    bool released = false;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER_FORCE, &released, &gpio1));
    TEST_ASSERT_TRUE(released);

    /* Even with hardware raw count still at 11000 < alarm1, next base advances past alarm1! */
    uint64_t base2 = 0u, alarm2 = 0u;
    int gpio2 = -1;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_RESET, 100u, 11000u,
                                                          &base2, &alarm2, &gpio2));
    TEST_ASSERT_EQUAL_UINT64(alarm1 + 1ULL, base2);
    TEST_ASSERT_EQUAL_UINT64(alarm1 + 1ULL + 100000ULL, alarm2);
    TEST_ASSERT_TRUE(alarm2 > alarm1);

    /* Stale ISR delivering alarm1 or 0 must NOT release RESET. */
    int isr_gpio = -1;
    TEST_ASSERT_FALSE(kvm_board_logic_on_timer_alarm(&b, 0u, &isr_gpio));
    TEST_ASSERT_FALSE(kvm_board_logic_on_timer_alarm(&b, alarm1, &isr_gpio));
    TEST_ASSERT_FALSE(kvm_board_logic_on_timer_alarm(&b, alarm2 + 1ULL, &isr_gpio));
    TEST_ASSERT_TRUE(b.has_active_line);
    TEST_ASSERT_EQUAL_INT(-1, isr_gpio);

    /* Valid ISR matching alarm2 auto-releases RESET cleanly. */
    TEST_ASSERT_TRUE(kvm_board_logic_on_timer_alarm(&b, alarm2, &isr_gpio));
    TEST_ASSERT_EQUAL_INT(cfg.pins.e_reset, isr_gpio);
    TEST_ASSERT_FALSE(b.has_active_line);

    /* Duplicate ISR delivery and post-auto-release task release_line are safe no-ops. */
    TEST_ASSERT_FALSE(kvm_board_logic_on_timer_alarm(&b, alarm2, &isr_gpio));
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_RESET, &released, &gpio2));
    TEST_ASSERT_FALSE(released);

    /* release_all invalidates active token and returns all 6 release pins (e_power, e_reset, kvm_btn[0..3]). */
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_KVM_3, 150u, alarm2 + 500u,
                                                          &base2, &alarm2, &gpio2));
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[2], gpio2);
    int all_gpios[KVM_BOARD_NUM_RELEASE_PINS];
    for (size_t i = 0; i < KVM_BOARD_NUM_RELEASE_PINS; i++) {
        all_gpios[i] = -1;
    }
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_all(&b, all_gpios));
    TEST_ASSERT_EQUAL_INT(cfg.pins.e_power, all_gpios[0]);
    TEST_ASSERT_EQUAL_INT(cfg.pins.e_reset, all_gpios[1]);
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[0], all_gpios[2]);
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[1], all_gpios[3]);
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[2], all_gpios[4]);
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[3], all_gpios[5]);
    TEST_ASSERT_FALSE(b.has_active_line);
    TEST_ASSERT_FALSE(kvm_board_logic_on_timer_alarm(&b, alarm2, &isr_gpio));

    /* Exact base_us boundary: now_us == last_alarm_us -> last_alarm_us + 1; now_us > last_alarm_us -> now_us. */
    uint64_t prev_alarm = alarm2;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_KVM_1, 100u, prev_alarm,
                                                          &base2, &alarm2, &gpio2));
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[0], gpio2);
    TEST_ASSERT_EQUAL_UINT64(prev_alarm + 1ULL, base2);
    TEST_ASSERT_EQUAL_UINT64(prev_alarm + 1ULL + 100000ULL, alarm2);
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_KVM_1, &released, &gpio2));

    prev_alarm = alarm2;
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_KVM_4, 100u, prev_alarm + 5ULL,
                                                          &base2, &alarm2, &gpio2));
    TEST_ASSERT_EQUAL_INT(cfg.pins.kvm_btn[3], gpio2);
    TEST_ASSERT_EQUAL_UINT64(prev_alarm + 5ULL, base2);
    TEST_ASSERT_EQUAL_UINT64(prev_alarm + 5ULL + 100000ULL, alarm2);
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_KVM_4, &released, &gpio2));

    /* Near UINT64_MAX overflow boundary: max_base + 1 fails, max_base succeeds with alarm == UINT64_MAX. */
    const uint64_t dur_us = 50ULL * 1000ULL;
    const uint64_t max_safe_now = UINT64_MAX - dur_us;
    TEST_ASSERT_EQUAL_INT(-1, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER, 50u,
                                                           max_safe_now + 1ULL,
                                                           &base2, &alarm2, &gpio2));
    TEST_ASSERT_FALSE(b.has_active_line);

    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_begin_assert(&b, KVM_BOARD_LINE_POWER, 50u,
                                                          max_safe_now,
                                                          &base2, &alarm2, &gpio2));
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, alarm2);
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_line(&b, KVM_BOARD_LINE_POWER, &released, &gpio2));
}

static void test_decode_leds_polarity_and_null(void)
{
    TEST_ASSERT_EQUAL_UINT8(0u, kvm_board_logic_decode_leds(NULL, true));
    TEST_ASSERT_EQUAL_UINT8(0u, kvm_board_logic_decode_leds(NULL, false));

    const bool levels1[4] = { false, true, true, true };
    TEST_ASSERT_EQUAL_UINT8(0x01u, kvm_board_logic_decode_leds(levels1, true));
    TEST_ASSERT_EQUAL_UINT8(0x0Eu, kvm_board_logic_decode_leds(levels1, false));

    const bool levels2[4] = { true, false, true, false };
    TEST_ASSERT_EQUAL_UINT8(0x0Au, kvm_board_logic_decode_leds(levels2, true));
    TEST_ASSERT_EQUAL_UINT8(0x05u, kvm_board_logic_decode_leds(levels2, false));

    const bool all_low[4] = { false, false, false, false };
    TEST_ASSERT_EQUAL_UINT8(0x0Fu, kvm_board_logic_decode_leds(all_low, true));
    TEST_ASSERT_EQUAL_UINT8(0x00u, kvm_board_logic_decode_leds(all_low, false));
}

static uint32_t next_rng(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_fuzz_state_machine_invariants(void)
{
    kvm_board_logic_t b;
    kvm_board_logic_config_t cfg = make_valid_config();
    TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_init(&b, &cfg));

    uint32_t rng = 0x13579BDFu;
    uint64_t sim_now_us = 1000u;
    uint64_t max_seen_alarm = 0u;
    bool exp_active = false;
    kvm_board_line_t exp_line = KVM_BOARD_LINE_COUNT;
    uint64_t exp_token = 0u;
    uint64_t stale_tokens[8] = { 0 };
    size_t stale_idx = 0u;

    for (int step = 0; step < 10000; step++) {
        uint32_t r = next_rng(&rng);
        sim_now_us += (r & 0x3FFu);
        uint32_t op = (r >> 10) % 5u;

        if (op == 0u) {
            uint8_t ch = (uint8_t)(((r >> 14) % 6u)); /* includes invalid 0 and 5 */
            bool a0 = false, a1 = false;
            int rc = kvm_board_logic_begin_set_addr(&b, ch, &a0, &a1);
            if (!exp_active && ch >= 1u && ch <= 4u) {
                TEST_ASSERT_EQUAL_INT(0, rc);
                TEST_ASSERT_EQUAL_UINT8(ch, b.current_channel);
            } else {
                TEST_ASSERT_EQUAL_INT(-1, rc);
            }
        } else if (op == 1u) {
            kvm_board_line_t line = (kvm_board_line_t)((r >> 16) % (KVM_BOARD_LINE_COUNT + 1u));
            uint32_t req_ms = ((r >> 20) % 2u == 0u) ? 0u : (((r >> 21) % 7000u) + 1u);
            /* Occasionally test non-advancing/smaller now_us relative to last alarm. */
            uint64_t now_arg = ((r & 0x80000000u) != 0u) ? (sim_now_us / 2u) : sim_now_us;
            uint64_t base_us = 0u, alarm_us = 0u;
            int gpio = -1;
            int rc = kvm_board_logic_begin_assert(&b, line, req_ms, now_arg, &base_us, &alarm_us, &gpio);
            if (!exp_active && line < KVM_BOARD_LINE_COUNT) {
                TEST_ASSERT_EQUAL_INT(0, rc);
                TEST_ASSERT_TRUE(alarm_us > max_seen_alarm);
                max_seen_alarm = alarm_us;
                uint32_t cap = (line == KVM_BOARD_LINE_POWER) ? KVM_ATX_HARD_MAX_POWER_MS
                             : (line == KVM_BOARD_LINE_RESET) ? KVM_ATX_HARD_MAX_RESET_MS
                             : (line == KVM_BOARD_LINE_POWER_FORCE) ? KVM_ATX_HARD_MAX_FORCE_MS
                             : KVM_BOARD_DEFAULT_HARD_MAX_KVM_MS;
                uint64_t dur = alarm_us - base_us;
                TEST_ASSERT_GREATER_OR_EQUAL_UINT64(1000ULL, dur);
                TEST_ASSERT_LESS_OR_EQUAL_UINT64((uint64_t)cap * 1000ULL, dur);
                exp_active = true;
                exp_line = line;
                exp_token = alarm_us;
                stale_tokens[stale_idx++ % 8u] = alarm_us;
            } else {
                TEST_ASSERT_EQUAL_INT(-1, rc);
            }
        } else if (op == 2u) {
            kvm_board_line_t line = (kvm_board_line_t)((r >> 16) % (KVM_BOARD_LINE_COUNT + 1u));
            bool released = false;
            int gpio = -1;
            int rc = kvm_board_logic_release_line(&b, line, &released, &gpio);
            if (line >= KVM_BOARD_LINE_COUNT) {
                TEST_ASSERT_EQUAL_INT(-1, rc);
            } else {
                TEST_ASSERT_EQUAL_INT(0, rc);
                if (exp_active && line == exp_line) {
                    TEST_ASSERT_TRUE(released);
                    exp_active = false;
                    exp_line = KVM_BOARD_LINE_COUNT;
                    exp_token = 0u;
                } else {
                    TEST_ASSERT_FALSE(released);
                }
            }
        } else if (op == 3u) {
            /* Alternate stale token vs current token ISR */
            uint64_t cand = ((r >> 18) % 2u == 0u) ? exp_token : stale_tokens[(r >> 22) % 8u];
            int gpio = -1;
            bool fired = kvm_board_logic_on_timer_alarm(&b, cand, &gpio);
            if (exp_active && cand != 0u && cand == exp_token) {
                TEST_ASSERT_TRUE(fired);
                TEST_ASSERT_TRUE(gpio >= 0);
                exp_active = false;
                exp_line = KVM_BOARD_LINE_COUNT;
                exp_token = 0u;
            } else {
                TEST_ASSERT_FALSE(fired);
            }
        } else {
            int gpios[KVM_BOARD_NUM_RELEASE_PINS];
            for (size_t i = 0; i < KVM_BOARD_NUM_RELEASE_PINS; i++) {
                gpios[i] = -1;
            }
            TEST_ASSERT_EQUAL_INT(0, kvm_board_logic_release_all(&b, gpios));
            exp_active = false;
            exp_line = KVM_BOARD_LINE_COUNT;
            exp_token = 0u;
        }

        TEST_ASSERT_EQUAL(exp_active, b.has_active_line);
        TEST_ASSERT_EQUAL(exp_line, b.active_line);
        TEST_ASSERT_EQUAL_UINT64(exp_token, b.active_alarm_token);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_default_config_is_fail_closed);
    RUN_TEST(test_pin_validation_rejects_bad_pins_duplicates_and_reserved);
    RUN_TEST(test_optional_pc_led_config_and_prepare_read);
    RUN_TEST(test_caps_validation_and_hard_clamping);
    RUN_TEST(test_mutual_exclusion_addr_guard_and_shared_power_pin);
    RUN_TEST(test_monotonic_alarm_tokens_and_isr_races);
    RUN_TEST(test_decode_leds_polarity_and_null);
    RUN_TEST(test_fuzz_state_machine_invariants);
    return UNITY_END();
}
