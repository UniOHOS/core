/* SPDX-License-Identifier: Apache-2.0
 * control_napi.c - OpenHarmony N-API Module ("dijuncontrolnapi") v2.0.0
 * Non-blocking (< 5ms per config call), zero background threads/timers.
 */
#include "control_bridge.h"

#include <napi/native_api.h>
#include <stdint.h>
#include <string.h>

static uint32_t arg_u32(napi_env env, napi_value val, uint32_t def_val) {
    uint32_t out = def_val;
    if (napi_get_value_uint32(env, val, &out) != napi_ok) {
        int32_t s = 0;
        if (napi_get_value_int32(env, val, &s) == napi_ok && s >= 0) {
            out = (uint32_t)s;
        }
    }
    return out;
}

static int32_t arg_i32(napi_env env, napi_value val, int32_t def_val) {
    int32_t out = def_val;
    if (napi_get_value_int32(env, val, &out) != napi_ok) {
        return def_val;
    }
    return out;
}

static napi_value make_str(napi_env env, const char *s) {
    napi_value v = NULL;
    napi_create_string_utf8(env, s ? s : "", NAPI_AUTO_LENGTH, &v);
    return v;
}

static napi_value make_bool(napi_env env, int ok) {
    napi_value v = NULL;
    napi_get_boolean(env, ok ? true : false, &v);
    return v;
}

static napi_value js_get_state_json(napi_env env, napi_callback_info info) {
    (void)info;
    char buf[1536];
    if (ctrl_bridge_state_to_json(buf, sizeof(buf)) != 0) {
        return make_str(env, "{}");
    }
    return make_str(env, buf);
}

static napi_value js_set_group1(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value a[8] = {0};
    napi_get_cb_info(env, info, &argc, a, NULL, NULL);
    int rc = ctrl_bridge_set_group1_perf_display(
        (argc > 0) ? arg_u32(env, a[0], 1U) : 1U,
        (argc > 1) ? arg_u32(env, a[1], 0U) : 0U,
        (argc > 2) ? arg_u32(env, a[2], 0U) : 0U,
        (argc > 3) ? arg_u32(env, a[3], 1U) : 1U,
        (argc > 4) ? arg_u32(env, a[4], 0U) : 0U,
        (argc > 5) ? arg_u32(env, a[5], 1U) : 1U,
        (argc > 6) ? arg_u32(env, a[6], 0U) : 0U,
        (argc > 7) ? arg_u32(env, a[7], 2U) : 2U);
    return make_bool(env, rc == 0);
}

static napi_value js_set_group2(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value a[6] = {0};
    napi_get_cb_info(env, info, &argc, a, NULL, NULL);
    int rc = ctrl_bridge_set_group2_charging(
        (argc > 0) ? arg_u32(env, a[0], 80U) : 80U,
        (argc > 1) ? arg_u32(env, a[1], 1U)  : 1U,
        (argc > 2) ? arg_u32(env, a[2], 1U)  : 1U,
        (argc > 3) ? arg_u32(env, a[3], 90U) : 90U,
        (argc > 4) ? arg_u32(env, a[4], 1U)  : 1U,
        (argc > 5) ? arg_u32(env, a[5], 0U)  : 0U);
    return make_bool(env, rc == 0);
}

static napi_value js_set_group3(napi_env env, napi_callback_info info) {
    size_t argc = 10;
    napi_value a[10] = {0};
    napi_get_cb_info(env, info, &argc, a, NULL, NULL);
    int rc = ctrl_bridge_set_group3_haptics_audio(
        (argc > 0) ? arg_u32(env, a[0], 0U)  : 0U,
        (argc > 1) ? arg_u32(env, a[1], 52U) : 52U,
        (argc > 2) ? arg_u32(env, a[2], 46U) : 46U,
        (argc > 3) ? arg_u32(env, a[3], 58U) : 58U,
        (argc > 4) ? arg_u32(env, a[4], 60U) : 60U,
        (argc > 5) ? arg_i32(env, a[5], 0)   : 0,
        (argc > 6) ? arg_u32(env, a[6], 0U)  : 0U,
        (argc > 7) ? arg_u32(env, a[7], 1U)  : 1U,
        (argc > 8) ? arg_u32(env, a[8], 0U)  : 0U,
        (argc > 9) ? arg_u32(env, a[9], 0U)  : 0U);
    return make_bool(env, rc == 0);
}

static napi_value js_set_group4(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value a[8] = {0};
    napi_get_cb_info(env, info, &argc, a, NULL, NULL);
    int rc = ctrl_bridge_set_group4_sec_purity_comms(
        (argc > 0) ? arg_u32(env, a[0], 1U)   : 1U,
        (argc > 1) ? arg_u32(env, a[1], 1U)   : 1U,
        (argc > 2) ? arg_u32(env, a[2], 0x3FU): 0x3FU,
        (argc > 3) ? arg_u32(env, a[3], 0U)   : 0U,
        (argc > 4) ? arg_u32(env, a[4], 1U)   : 1U,
        (argc > 5) ? arg_u32(env, a[5], 0U)   : 0U,
        (argc > 6) ? arg_u32(env, a[6], 1U)   : 1U,
        (argc > 7) ? arg_u32(env, a[7], 0U)   : 0U);
    return make_bool(env, rc == 0);
}

static napi_value js_set_group5(napi_env env, napi_callback_info info) {
    size_t argc = 7;
    napi_value a[7] = {0};
    napi_get_cb_info(env, info, &argc, a, NULL, NULL);
    int rc = ctrl_bridge_set_group5_system_maint(
        (argc > 0) ? arg_u32(env, a[0], 1U) : 1U,
        (argc > 1) ? arg_u32(env, a[1], 0U) : 0U,
        (argc > 2) ? arg_u32(env, a[2], 0U) : 0U,
        (argc > 3) ? arg_u32(env, a[3], 0U) : 0U,
        (argc > 4) ? arg_u32(env, a[4], 0U) : 0U,
        (argc > 5) ? arg_u32(env, a[5], 0U) : 0U,
        (argc > 6) ? arg_u32(env, a[6], 0U) : 0U);
    return make_bool(env, rc == 0);
}

static napi_value js_arm_reboot_target(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {0};
    napi_get_cb_info(env, info, &argc, args, NULL, NULL);
    uint32_t mode = (argc >= 1) ? arg_u32(env, args[0], 1U) : 1U;
    char pkg[64] = "";
    if (argc >= 2) {
        size_t got = 0;
        napi_get_value_string_utf8(env, args[1], pkg, sizeof(pkg), &got);
    }
    char err[128] = "";
    int rc = ctrl_bridge_arm_reboot_target(mode, pkg, err, sizeof(err));
    return make_bool(env, rc == 0);
}

static napi_value js_install_package(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1] = {0};
    napi_get_cb_info(env, info, &argc, args, NULL, NULL);
    char uri[384] = "";
    if (argc >= 1) {
        size_t got = 0;
        napi_get_value_string_utf8(env, args[0], uri, sizeof(uri), &got);
    }
    char msg[256] = "";
    (void)ctrl_bridge_dispatch_package_install(uri, msg, sizeof(msg));
    return make_str(env, msg);
}

static napi_value init_module(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        { "getStateJson",     NULL, js_get_state_json,     NULL, NULL, NULL, napi_default, NULL },
        { "setGroup1",        NULL, js_set_group1,         NULL, NULL, NULL, napi_default, NULL },
        { "setGroup2",        NULL, js_set_group2,         NULL, NULL, NULL, napi_default, NULL },
        { "setGroup3",        NULL, js_set_group3,         NULL, NULL, NULL, napi_default, NULL },
        { "setGroup4",        NULL, js_set_group4,         NULL, NULL, NULL, napi_default, NULL },
        { "setGroup5",        NULL, js_set_group5,         NULL, NULL, NULL, napi_default, NULL },
        { "armRebootTarget",  NULL, js_arm_reboot_target,  NULL, NULL, NULL, napi_default, NULL },
        { "installPackage",   NULL, js_install_package,    NULL, NULL, NULL, napi_default, NULL },
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}

static napi_module g_dijun_control_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = NULL,
    .nm_register_func = init_module,
    .nm_modname = "dijuncontrolnapi",
    .nm_priv = NULL,
    .reserved = { 0 },
};

__attribute__((constructor)) static void register_dijun_control_napi(void) {
    napi_module_register(&g_dijun_control_module);
}
