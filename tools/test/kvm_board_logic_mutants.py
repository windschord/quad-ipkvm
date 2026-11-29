"""Mutants for components/kvm_board/kvm_board_logic.c, kvm_board_drv.c, and kvm_board_drv.h.
Consumed by tools/test/mutate_kvm_board_logic.py."""

LOGIC_FILE = "components/kvm_board/kvm_board_logic.c"
DRV_FILE = "components/kvm_board/kvm_board_drv.c"
DRV_HDR_FILE = "components/kvm_board/include/kvm_board_drv.h"


def M(mid, desc, *edits, file=LOGIC_FILE):
    return {"id": mid, "desc": desc, "file": file, "edits": list(edits)}


MUTANTS = [
    # ---- gpio_bit & clamp_cap_ms ----
    M("K01", "gpio_bit: allow negative gpio (< 0 removed)",
      ("    if (gpio < 0 || gpio > KVM_BOARD_GPIO_MAX) {",
       "    if (gpio > KVM_BOARD_GPIO_MAX) {")),
    M("K02", "gpio_bit: off-by-one reject gpio == 54 (>= instead of >)",
      ("    if (gpio < 0 || gpio > KVM_BOARD_GPIO_MAX) {",
       "    if (gpio < 0 || gpio >= KVM_BOARD_GPIO_MAX) {")),
    M("K03", "clamp_cap_ms: invert comparison (> to <)",
      ("    return (value > hard_max) ? hard_max : value;",
       "    return (value < hard_max) ? hard_max : value;")),
    M("K04", "clamp_cap_ms: off-by-one hard_max + 1",
      ("    return (value > hard_max) ? hard_max : value;",
       "    return (value > hard_max) ? (hard_max + 1u) : value;")),

    # ---- line_to_gpio / line_cap_ms ----
    M("K05", "line_to_gpio: POWER_FORCE returns e_reset instead of e_power",
      ("    if (line == KVM_BOARD_LINE_POWER || line == KVM_BOARD_LINE_POWER_FORCE) {\n        return pins->e_power;",
       "    if (line == KVM_BOARD_LINE_POWER) {\n        return pins->e_power;\n    }\n    if (line == KVM_BOARD_LINE_POWER_FORCE) {\n        return pins->e_reset;")),
    M("K06", "line_to_gpio: RESET returns kvm_btn[0] instead of e_reset",
      ("    if (line == KVM_BOARD_LINE_RESET) {\n        return pins->e_reset;",
       "    if (line == KVM_BOARD_LINE_RESET) {\n        return pins->kvm_btn[0];")),
    M("K07", "line_to_gpio: KVM_1..4 returns e_power instead of kvm_btn[line-KVM_1]",
      ("    if (line >= KVM_BOARD_LINE_KVM_1 && line <= KVM_BOARD_LINE_KVM_4) {\n        return pins->kvm_btn[(size_t)(line - KVM_BOARD_LINE_KVM_1)];",
       "    if (line >= KVM_BOARD_LINE_KVM_1 && line <= KVM_BOARD_LINE_KVM_4) {\n        return pins->e_power;")),
    M("K08", "line_cap_ms: POWER returns max_force_ms",
      ("    case KVM_BOARD_LINE_POWER:\n        return b->config.max_power_ms;",
       "    case KVM_BOARD_LINE_POWER:\n        return b->config.max_force_ms;")),
    M("K09", "line_cap_ms: RESET returns max_power_ms",
      ("    case KVM_BOARD_LINE_RESET:\n        return b->config.max_reset_ms;",
       "    case KVM_BOARD_LINE_RESET:\n        return b->config.max_power_ms;")),

    # ---- fixed_reserved_mask & output_forbidden_mask (Review #4 & #5) ----
    M("K10", "fixed_reserved: drop GPIO12 (ES8311)",
      ("        9, 10, 11, 12, 13,", "        9, 10, 11, 13,")),
    M("K11", "fixed_reserved: drop GPIO16,17 (TC358743 RESET/INT)",
      ("        16, 17,\n", "")),
    M("K12", "fixed_reserved: drop GPIO30 (RMII)",
      ("        28, 29, 30, 31,", "        28, 29, 31,")),
    M("K13", "fixed_reserved: drop GPIO35 (strap)",
      ("        34, 35, 36, 37, 38,", "        34, 36, 37, 38,")),
    M("K14", "fixed_reserved: drop GPIO41 (SDIO)",
      ("        39, 40, 41, 42, 43, 44,", "        39, 40, 42, 43, 44,")),
    M("K15", "fixed_reserved: drop GPIO45 (SD power switch)",
      ("        45,\n", "")),
    M("K16", "fixed_reserved: drop GPIO51 (RMII)",
      ("        49, 50, 51, 52,", "        49, 50, 52,")),
    M("K17", "output_forbidden: drop GPIO2 (JTAG)",
      ("    static const int k_caution[] = { 2, 3, 4, 5, 32, 33 };",
       "    static const int k_caution[] = { 3, 4, 5, 32, 33 };")),
    M("K18", "output_forbidden: drop GPIO33 (at-reset active)",
      ("    static const int k_caution[] = { 2, 3, 4, 5, 32, 33 };",
       "    static const int k_caution[] = { 2, 3, 4, 5, 32 };")),

    # ---- config_default & validate_pin & init ----
    M("K19", "config_default: led_active_low = false",
      ("    cfg->led_active_low = true;", "    cfg->led_active_low = false;")),
    M("K20", "config_default: allow_jtag_inputs = true",
      ("    cfg->allow_jtag_inputs = false;", "    cfg->allow_jtag_inputs = true;")),
    M("K21", "validate_pin: duplicate check removed",
      ("    if ((bit & (*seen_mask)) != 0u) {\n        return -1;\n    }\n", "")),
    M("K22", "validate_pin: omit *seen_mask |= bit",
      ("    *seen_mask |= bit;\n", "")),
    M("K23", "validate_pin: reserved_gpio_mask ignored",
      ("    uint64_t fixed = kvm_board_logic_fixed_reserved_mask() | cfg->reserved_gpio_mask;",
       "    uint64_t fixed = kvm_board_logic_fixed_reserved_mask();")),
    M("K24", "validate_pin: allow_jtag_inputs bypasses output check too",
      ("    if (is_output) {",
       "    if (is_output && !cfg->allow_jtag_inputs) {")),
    M("K25", "validate_pin: allow_jtag_inputs ignored for inputs",
      ("    } else if (!cfg->allow_jtag_inputs) {",
       "    } else if (true) {")),
    M("K26", "init: zero cap check removed",
      ("    if (cfg->max_power_ms == 0u || cfg->max_reset_ms == 0u ||\n        cfg->max_force_ms == 0u || cfg->max_kvm_ms == 0u) {\n        return -1;\n    }\n", "")),
    M("K27", "init: clamp_cap_ms skipped for max_power_ms",
      ("    b->config.max_power_ms = clamp_cap_ms(cfg->max_power_ms, KVM_ATX_HARD_MAX_POWER_MS);",
       "    b->config.max_power_ms = cfg->max_power_ms;")),
    M("K28", "init: clamp_cap_ms skipped for max_reset_ms",
      ("    b->config.max_reset_ms = clamp_cap_ms(cfg->max_reset_ms, KVM_ATX_HARD_MAX_RESET_MS);",
       "    b->config.max_reset_ms = cfg->max_reset_ms;")),
    M("K29", "init: clamp_cap_ms skipped for max_force_ms",
      ("    b->config.max_force_ms = clamp_cap_ms(cfg->max_force_ms, KVM_ATX_HARD_MAX_FORCE_MS);",
       "    b->config.max_force_ms = cfg->max_force_ms;")),
    M("K30", "init: clamp_cap_ms skipped for max_kvm_ms",
      ("    b->config.max_kvm_ms = clamp_cap_ms(cfg->max_kvm_ms, KVM_BOARD_HARD_MAX_KVM_CAP_MS);",
       "    b->config.max_kvm_ms = cfg->max_kvm_ms;")),

    # ---- channel_to_addr & begin_set_addr ----
    M("K31", "channel_to_addr: allow ch == 0",
      ("    if (ch < 1u || ch > KVM_BOARD_NUM_CHANNELS) {",
       "    if (ch > KVM_BOARD_NUM_CHANNELS) {")),
    M("K32", "channel_to_addr: swap a0 and a1 bits",
      ("        *out_a0 = (code & 0x01u) != 0u;\n    }\n    if (out_a1) {\n        *out_a1 = ((code >> 1) & 0x01u) != 0u;",
       "        *out_a0 = ((code >> 1) & 0x01u) != 0u;\n    }\n    if (out_a1) {\n        *out_a1 = (code & 0x01u) != 0u;")),
    M("K33", "begin_set_addr: allow while line is asserted",
      ("    if (!b || !b->initialized || b->has_active_line) {",
       "    if (!b || !b->initialized) {")),
    M("K34", "begin_set_addr: omit current_channel update",
      ("    b->current_channel = ch;\n", "")),

    # ---- begin_assert ----
    M("K35", "begin_assert: mutual exclusion b->has_active_line removed",
      ("    if (!b || !b->initialized || b->has_active_line || line >= KVM_BOARD_LINE_COUNT) {",
       "    if (!b || !b->initialized || line >= KVM_BOARD_LINE_COUNT) {")),
    M("K36", "begin_assert: allow requested_max_ms == 0 as 0 us",
      ("    uint32_t clamped_ms = (requested_max_ms == 0u || requested_max_ms > cap) ? cap : requested_max_ms;",
       "    uint32_t clamped_ms = (requested_max_ms > cap) ? cap : requested_max_ms;")),
    M("K37", "begin_assert: off-by-one allow requested_max_ms == cap + 1",
      ("    uint32_t clamped_ms = (requested_max_ms == 0u || requested_max_ms > cap) ? cap : requested_max_ms;",
       "    uint32_t clamped_ms = (requested_max_ms == 0u || requested_max_ms > (cap + 1u)) ? cap : requested_max_ms;")),
    M("K38", "begin_assert: base_us condition > inverted to >=",
      ("    uint64_t base_us = (now_us > b->last_alarm_us) ? now_us : (b->last_alarm_us + 1ULL);",
       "    uint64_t base_us = (now_us >= b->last_alarm_us) ? now_us : (b->last_alarm_us + 1ULL);")),
    M("K39", "begin_assert: base_us always uses b->last_alarm_us + 1",
      ("    uint64_t base_us = (now_us > b->last_alarm_us) ? now_us : (b->last_alarm_us + 1ULL);",
       "    uint64_t base_us = b->last_alarm_us + 1ULL;")),
    M("K40", "begin_assert: omit + 1ULL on advance past last_alarm_us",
      ("    uint64_t base_us = (now_us > b->last_alarm_us) ? now_us : (b->last_alarm_us + 1ULL);",
       "    uint64_t base_us = (now_us > b->last_alarm_us) ? now_us : b->last_alarm_us;")),
    M("K41", "begin_assert: overflow guard removed",
      ("    if (base_us > UINT64_MAX - duration_us) {\n        return -1;\n    }\n", "")),
    M("K42", "begin_assert: omit last_alarm_us update",
      ("    b->last_alarm_us = alarm_us;\n", "")),
    M("K43", "begin_assert: active_alarm_token wrong value (base_us)",
      ("    b->active_alarm_token = alarm_us;",
       "    b->active_alarm_token = base_us;")),

    # ---- release_line / on_timer_alarm / release_all / decode_leds ----
    M("K44", "release_line: release even when active_line != line (POWER vs FORCE)",
      ("    if (b->has_active_line && b->active_line == line) {",
       "    if (b->has_active_line) {")),
    M("K45", "release_line: omit b->has_active_line = false",
      ("        gpio = line_to_gpio(&b->config.pins, line);\n        b->has_active_line = false;",
       "        gpio = line_to_gpio(&b->config.pins, line);")),
    M("K46", "on_timer_alarm: skip alarm_value token match",
      ("    if (!b || !b->initialized || !b->has_active_line ||\n        b->active_alarm_token != alarm_value) {",
       "    if (!b || !b->initialized || !b->has_active_line) {")),
    M("K47", "on_timer_alarm: omit b->has_active_line = false",
      ("    int gpio = line_to_gpio(&b->config.pins, b->active_line);\n    b->has_active_line = false;",
       "    int gpio = line_to_gpio(&b->config.pins, b->active_line);")),
    M("K48", "release_all: omit b->active_alarm_token = 0u",
      ("    if (!b || !b->initialized) {\n        return -1;\n    }\n    b->has_active_line = false;\n    b->active_line = KVM_BOARD_LINE_COUNT;\n    b->active_alarm_token = 0u;",
       "    if (!b || !b->initialized) {\n        return -1;\n    }\n    b->has_active_line = false;\n    b->active_line = KVM_BOARD_LINE_COUNT;")),
    M("K49", "release_all: swap e_power and kvm_btn[0] in out_gpios",
      ("        out_gpios[0] = b->config.pins.e_power;\n        out_gpios[1] = b->config.pins.e_reset;\n        for (size_t i = 0u; i < KVM_BOARD_NUM_CHANNELS; i++) {\n            out_gpios[KVM_BOARD_NUM_ATX_ENABLE_LINES + i] = b->config.pins.kvm_btn[i];\n        }",
       "        out_gpios[0] = b->config.pins.kvm_btn[0];\n        out_gpios[1] = b->config.pins.e_reset;\n        for (size_t i = 0u; i < KVM_BOARD_NUM_CHANNELS; i++) {\n            out_gpios[KVM_BOARD_NUM_ATX_ENABLE_LINES + i] = (i == 0u) ? b->config.pins.e_power : b->config.pins.kvm_btn[i];\n        }")),
    M("K50", "decode_leds: invert active_low check",
      ("        bool lit = active_low ? !raw_levels[i] : raw_levels[i];",
       "        bool lit = active_low ? raw_levels[i] : !raw_levels[i];")),

    # ---- kvm_board_drv.c (orchestration & review regressions) ----
    M("D01", "drv_assert_line: drop pre-timer has_active_line guard (Review Major #1)",
      ("    if (!can_arm) {\n        drv_mutex_unlock(drv);\n        return -1;\n    }\n", ""),
      file=DRV_FILE),
    M("D02", "drv_eval_alarm: drop count_value < alarm_value check (Issue #142 M-2)",
      ("    if (!drv || !out_release_gpio || count_value < alarm_value) {",
       "    (void)count_value;\n    if (!drv || !out_release_gpio) {"),
      file=DRV_HDR_FILE),
    M("D03", "drv configure_output_pin_list: config output BEFORE preloading idle level",
      ("        if (io->gpio_set_level(io->ctx, gpios[i], idle_level) != 0) {\n"
       "            if (out_configured) {\n"
       "                *out_configured = configured;\n"
       "            }\n"
       "            return -1;\n"
       "        }\n"
       "        if (config_fn(io->ctx, gpios[i]) != 0) {",
       "        if (config_fn(io->ctx, gpios[i]) != 0) {"),
      file=DRV_FILE),
    M("D04", "drv_assert_line: skip drv_release_all_locked on timer_start failure",
      ("    if (err != 0) {\n        (void)drv_release_all_locked(drv);\n        drv_mutex_unlock(drv);\n        return -1;\n    }",
       "    if (err != 0) {\n        drv_mutex_unlock(drv);\n        return -1;\n    }"),
      file=DRV_FILE),
    M("D05", "drv_assert_line: drive GPIO Low even if timer ISR already fired (race)",
      ("    if (drv->ready && drv->logic.has_active_line && drv->logic.active_alarm_token == alarm_us) {\n"
       "        low_rc = drv->io.gpio_set_level(drv->io.ctx, gpio, 0);\n"
       "    }",
       "    if (drv->ready) {\n"
       "        low_rc = drv->io.gpio_set_level(drv->io.ctx, gpio, 0);\n"
       "    }"),
      file=DRV_FILE),
    M("D06", "drv_release_line: stop timer even when released == false (wrong line)",
      ("    if (released) {", "    if (rc == 0) {"),
      file=DRV_FILE),
    M("D07", "drv_read_led_mask: ignore negative gpio_get_level error",
      ("            if (lvl < 0) {\n                rc = -1;\n                break;\n            }",
       "            if (lvl < 0) {\n                lvl = 0;\n            }"),
      file=DRV_FILE),
    M("D08", "drv_deinit: skip drv_release_all_locked",
      ("    if (drv->ready) {\n        (void)drv_release_all_locked(drv);\n        drv_irq_lock(drv);",
       "    if (drv->ready) {\n        drv_irq_lock(drv);"),
      file=DRV_FILE),
    M("D09", "drv_init: accept half-populated mutex_lock/mutex_unlock pair",
      ("    if ((io->mutex_lock != NULL) != (io->mutex_unlock != NULL)) {\n        return false;\n    }\n", ""),
      file=DRV_FILE),
    M("D10", "drv_init: accept half-populated irq_lock/irq_unlock pair",
      ("    if ((io->irq_lock != NULL) != (io->irq_unlock != NULL)) {\n        return false;\n    }\n", ""),
      file=DRV_FILE),
    M("D11", "drv_stop_timer_locked: always stop even when !drv->timer_running (Issue #142 M-3)",
      ("    if (drv->timer_running) {\n        (void)drv->io.timer_stop(drv->io.ctx);\n        drv->timer_running = false;\n    }",
       "    (void)drv->io.timer_stop(drv->io.ctx);\n    drv->timer_running = false;"),
      file=DRV_FILE),
    M("D12", "hal_set_addr: omit current_channel rollback on A1 write failure (Issue #142 M-4)",
      ("                if (kvm_board_logic_channel_to_addr(prev_ch, &prev_a0, NULL) == 0 &&\n"
       "                    drv->io.gpio_set_level(drv->io.ctx, drv->logic.config.pins.a0,\n"
       "                                           prev_a0 ? 1 : 0) == 0) {\n"
       "                    drv->logic.current_channel = prev_ch;",
       "                if (kvm_board_logic_channel_to_addr(prev_ch, &prev_a0, NULL) == 0 &&\n"
       "                    drv->io.gpio_set_level(drv->io.ctx, drv->logic.config.pins.a0,\n"
       "                                           prev_a0 ? 1 : 0) == 0) {\n"
       "                    (void)prev_ch;"),
      file=DRV_FILE),
    M("D13", "hal_set_addr: omit A0 GPIO rollback on A1 write failure (Issue #142 M-4)",
      ("                if (kvm_board_logic_channel_to_addr(prev_ch, &prev_a0, NULL) == 0 &&\n"
       "                    drv->io.gpio_set_level(drv->io.ctx, drv->logic.config.pins.a0,\n"
       "                                           prev_a0 ? 1 : 0) == 0) {\n"
       "                    drv->logic.current_channel = prev_ch;\n"
       "                } else {\n"
       "                    /* Both A1 write and best-effort A0 rollback failed: mark channel unknown. */\n"
       "                    drv->logic.current_channel = KVM_BOARD_CH_UNKNOWN;\n"
       "                }",
       "                (void)prev_a0;\n"
       "                drv->logic.current_channel = prev_ch;"),
      file=DRV_FILE),
    M("D14", "hal_set_addr: keep prev_ch instead of KVM_BOARD_CH_UNKNOWN when A0 rollback fails",
      ("                    /* Both A1 write and best-effort A0 rollback failed: mark channel unknown. */\n"
       "                    drv->logic.current_channel = KVM_BOARD_CH_UNKNOWN;",
       "                    /* Both A1 write and best-effort A0 rollback failed: mark channel unknown. */\n"
       "                    drv->logic.current_channel = prev_ch;"),
      file=DRV_FILE),

    # ---- Stage 2: Open-drain KVM_BTN1..4, PC LED (74HC4052), and pull-up ----
    M("K51", "line_to_gpio: KVM_1..4 wrong index (always kvm_btn[0])",
      ("    if (line >= KVM_BOARD_LINE_KVM_1 && line <= KVM_BOARD_LINE_KVM_4) {\n        return pins->kvm_btn[(size_t)(line - KVM_BOARD_LINE_KVM_1)];",
       "    if (line >= KVM_BOARD_LINE_KVM_1 && line <= KVM_BOARD_LINE_KVM_4) {\n        return pins->kvm_btn[0];")),
    M("K52", "init: allow partial PC LED config (has_pwr != has_hdd removed)",
      ("    if (has_pwr != has_hdd) {\n        return -1;\n    }\n", "")),
    M("K53", "prepare_read_pc_led: BUSY check removed",
      ("    if (b->has_active_line) {\n        return KVM_BOARD_ERR_BUSY;\n    }\n", "")),
    M("K54", "decode_pc_led: invert active_high check",
      ("        *out_pwr = active_high ? raw_pwr : !raw_pwr;",
       "        *out_pwr = active_high ? !raw_pwr : raw_pwr;")),
    M("D15", "drv_init: configure kvm_btn push-pull instead of open-drain",
      ("    if (err == 0) {\n        err = configure_output_pin_list(io, io->gpio_config_output_od, kvm_btn_pins,",
       "    if (err == 0) {\n        err = configure_output_pin_list(io, io->gpio_config_output, kvm_btn_pins,"),
      file=DRV_FILE),
    M("D16", "hal_read_pc_led: omit delay_us settling wait",
      ("    /* Wait for 74HC4052 mux settling outside spinlock while mutex serializes HAL calls. */\n"
       "    drv->io.delay_us(drv->io.ctx, settle_us);",
       "    (void)settle_us;"),
      file=DRV_FILE),
    M("D17", "hal_read_pc_led: skip A0/A1 restore on read failure",
      ("    /* Always restore A0/A1 back to current_channel regardless of read outcome. */",
       "    if (raw_pwr < 0 || raw_hdd < 0) { drv_mutex_unlock(drv); return -1; }"),
      file=DRV_FILE),
    M("D18", "hal_read_pc_led: return -1 instead of KVM_BOARD_ERR_ADDR when A0/A1 restore fails",
      ("    if (!restore_ok) {\n        drv_irq_lock(drv);\n        drv->logic.current_channel = KVM_BOARD_CH_UNKNOWN;\n        drv_irq_unlock(drv);\n        drv_mutex_unlock(drv);\n        return KVM_BOARD_ERR_ADDR;\n    }",
       "    if (!restore_ok) {\n        drv_irq_lock(drv);\n        drv->logic.current_channel = KVM_BOARD_CH_UNKNOWN;\n        drv_irq_unlock(drv);\n        drv_mutex_unlock(drv);\n        return -1;\n    }"),
      file=DRV_FILE),
]
